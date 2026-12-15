#include "stdafx.h"

#include "NetplayLoop.h"
#include "NetplayWire.h"
#include <algorithm>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>

namespace
{
const double StallLimitMs = 7000;      // Slippi drops a peer after 7 s of stall
const double BootStallLimitMs = 60000; // both games loading and booting
// 3-4 players: the host drops a joiner who is silent or stuck this long, so
// the others are playing again before their own 7 s limit ends the game
const double GroupDropMs = 5000;
// A player coming back gets this long to load the game and catch up, and
// may be silent this long while loading, before the host gives up on it
const double RejoinLimitMs = 120000;
const double RejoinSilenceMs = 15000;
const uint64_t DroppedFillAhead = 30; // ticks of a dropped player's blank inputs known ahead
// 3-4 players: everyone waits this long for a joiner whose game stopped,
// then the host gives it blank inputs and the others play on. A short wait
// covers ordinary internet hiccups (the joiner's own presses then count).
const double FillAfterMs = 300;

// Ticks between desync checks. PJ64_NETPLAY_HASH_EVERY=1..30 (every player
// the same) checks more often, to find the first tick two games differ at.
static uint64_t HashInterval()
{
    static const uint64_t Interval = []() -> uint64_t {
        const char * Every = getenv("PJ64_NETPLAY_HASH_EVERY");
        int Value = Every != nullptr ? atoi(Every) : 0;
        return Value >= 1 && Value < (int)CNetplaySession::HashIntervalTicks ? (uint64_t)Value : (uint64_t)CNetplaySession::HashIntervalTicks;
    }();
    return Interval;
}

// PJ64_NETPLAY_DUMP_TICKS="3309,3312" (tests): every player writes the game
// state it checked at those ticks, like a desync dump, so two players'
// states can be compared byte by byte (up to 3 ticks are kept).
static bool DumpsTick(uint64_t Tick)
{
    static const std::vector<uint64_t> Ticks = []() {
        std::vector<uint64_t> List;
        const char * Text = getenv("PJ64_NETPLAY_DUMP_TICKS");
        while (Text != nullptr && *Text != '\0')
        {
            char * End = nullptr;
            uint64_t Value = strtoull(Text, &End, 10);
            if (End == Text)
            {
                break;
            }
            List.push_back(Value);
            Text = *End == ',' ? End + 1 : End;
        }
        return List;
    }();
    return std::find(Ticks.begin(), Ticks.end(), Tick) != Ticks.end();
}

const uint64_t FillLeadTicks = 4; // filled this far past what the host itself needs (the others run a tick or two apart)
const uint64_t CatchUpTicks = 6;  // joiner: this far behind the host, run unpaced until level
const double ResendWhileStalledUs = 8000;
const uint32_t TimeSyncInterval = 30; // ticks, SLIPPI_ONLINE_LOCKSTEP_INTERVAL
const uint64_t FastSyncTicks = 120;   // first 2 s: line up quickly

std::string Format(const char * Text, ...)
{
    char Buffer[512];
    va_list Args;
    va_start(Args, Text);
    vsnprintf(Buffer, sizeof(Buffer), Text, Args);
    va_end(Args);
    return Buffer;
}
} // namespace

CNetplayLoop::CNetplayLoop(INetplayMachine & Machine, const std::shared_ptr<CNetplaySession> & Session) :
    m_Machine(Machine),
    m_Session(Session),
    m_Inputs(Session->LocalPort(), Session->InputDelay(), Session->Players()),
    m_Ended(false),
    m_Unpaced(false),
    m_MaxRollback(Session->Players() > 2 ? CNetplaySession::MaxRollbackTicksGroup : CNetplaySession::MaxRollbackTicks),
    m_BootScriptEnd(0),
    m_BootShowing(false),
    m_Tick(0),
    m_LiveTick(0),
    m_SkipDraw(false),
    m_Ring((size_t)m_MaxRollback + 5),
    m_LastSnapshotTick(0),
    m_Peers(Session->PeerCount()),
    m_HeardInputs(false),
    m_ForwardPending(false),
    m_LastSendUs(0),
    m_PeriodUs(1000000.0 / 60.0),
    m_NextDeadlineUs(0),
    m_SlowdownUs(0),
    m_SyncStallTicks(0),
    m_StartedTick(0),
    m_StartedTickUs(0),
    m_LastAdvantage(0),
    m_NextHashTick(HashInterval()),
    m_LastHashTick(0),
    m_LastHash(0),
    m_Rollbacks(0),
    m_SkippedRollbacks(0),
    m_Snapshots(0),
    m_RollbackTicks(0),
    m_Stalls(0),
    m_HashesMatched(0),
    m_RollbacksThisSecond(0),
    m_ResimStartUs(0)
{
    for (size_t i = 0; i < m_Ring.size(); i++)
    {
        m_Ring[i].Tick = UINT64_MAX;
    }
    for (size_t i = 0; i < ReadSlots; i++)
    {
        m_ReadTick[i] = UINT64_MAX;
        m_Read[i] = -1;
    }
    for (size_t i = 0; i < PadSlots; i++)
    {
        m_PadTick[i] = UINT64_MAX;
        m_PadUs[i] = 0;
    }
    memset(m_LagHist, 0, sizeof(m_LagHist));
    const char * Present = getenv("PJ64_NETPLAY_PRESENT");
    if (Present != nullptr && strcmp(Present, "late") == 0)
    {
        m_ShowMode = Show_Late;
    }
    else if (Present != nullptr && strcmp(Present, "early") == 0)
    {
        m_ShowMode = Show_Early;
    }
    const char * TapHold = getenv("PJ64_NETPLAY_TAP_HOLD");
    m_TapHold = TapHold != nullptr && TapHold[0] == '1';
    for (size_t i = 0; i < m_Peers.size(); i++)
    {
        PEER & Peer = m_Peers[i];
        memset(Peer.Ack, 0, sizeof(Peer.Ack));
        Peer.Heard = false;
        Peer.Dropped = false;
        Peer.HeardUs = 0;
        Peer.InputUs = 0;
        memset(Peer.Samples, 0, sizeof(Peer.Samples));
        Peer.SampleCount = 0;
        Peer.Advantage = 0;
        Peer.MatchedTick = 0;
        m_Session->PeerLink(i).SetTimeoutMs(BootStallLimitMs);
    }
    Log("start,0,%u,%u,%u,%s vs %s", m_Session->InputDelay(), m_Session->Seed(), (unsigned)m_MaxRollback,
        m_Session->IsHost() ? "host" : "joiner", m_Session->PeerNickname().c_str());
    if (m_Session->Players() > 2)
    {
        Log("players,0,%d,%d,,players / local port", m_Session->Players(), m_Session->LocalPort());
        const char * Fill = getenv("PJ64_NETPLAY_FILL");
        m_HostFills = !(Fill != nullptr && Fill[0] == '0');
    }
    // PJ64_NETPLAY_BOOT_SKIP=0 or 1 overrides the lobby (tests). Every
    // player must agree: the lobby sets it from the shared game.
    bool BootSkip = m_Session->BootSkip();
    const char * Override = getenv("PJ64_NETPLAY_BOOT_SKIP");
    if (Override != nullptr && (Override[0] == '0' || Override[0] == '1'))
    {
        BootSkip = Override[0] == '1';
    }
    m_RejoinPending = m_Session->Rejoining() && !m_Session->IsHost();
    if (m_RejoinPending)
    {
        Log("rejoin,0,%d,,,port: coming back into a running game", m_Session->LocalPort() + 1);
    }
    if (BootSkip)
    {
        m_BootScriptEnd = StadiumBootScriptTicks;
        Log("bootscript,0,%llu,,,ticks pressed through to the mode menu, fast-forwarded", (unsigned long long)m_BootScriptEnd);
    }
}

uint32_t CNetplayLoop::BootScriptButtons(int Port, uint64_t Tick)
{
    // Pokemon Stadium 2 (US) from power-on, player 1's pad (ticks as the
    // game sees them; each press held 10 ticks). Mapped on the test PC:
    //   A     at 605: skip the intro movie
    //   Start at 907: title screen
    //   A     at 1076: Game Pak Check
    //   A     at 1171: "Please Select" -> White City (highlighted)
    // The White City mode menu is up at ~1365 and takes input from ~1445.
    // Each screen waits for its press, so a few ticks either way is fine.
    static const struct
    {
        uint64_t Tick;
        uint32_t Buttons;
    } Presses[] = {{605, 0x80}, {907, 0x10}, {1076, 0x80}, {1171, 0x80}};
    if (Port != 0)
    {
        return 0;
    }
    for (size_t i = 0; i < sizeof(Presses) / sizeof(Presses[0]); i++)
    {
        if (Tick >= Presses[i].Tick && Tick < Presses[i].Tick + 10)
        {
            return Presses[i].Buttons;
        }
    }
    return 0;
}

void CNetplayLoop::FillBootScript()
{
    // Every other player's script inputs are known already: confirm them
    // ahead (no prediction, no rollback, no waiting). Their own packets
    // carry the same values.
    for (int Port = 0; Port < m_Inputs.Players(); Port++)
    {
        if (!m_Inputs.IsRemotePort(Port))
        {
            continue;
        }
        uint64_t Limit = (std::min)(m_BootScriptEnd - 1, m_Tick + CNetplayInputs::RingSize / 4);
        for (uint64_t Tick = m_Inputs.RemoteConfirmed(Port) + 1; Tick <= Limit; Tick++)
        {
            m_Inputs.AddRemoteInput(Port, Tick, BootScriptButtons(Port, Tick));
        }
    }
}

void CNetplayLoop::Log(const char * Text, ...)
{
    char Buffer[512];
    va_list Args;
    va_start(Args, Text);
    vsnprintf(Buffer, sizeof(Buffer), Text, Args);
    va_end(Args);
    m_Machine.LogLine(Buffer);
}

// Link messages speak of "the other player"; with three or four players the
// one meant is named instead
static std::string NameInText(std::string Text, const std::string & Name)
{
    if (Name.empty())
    {
        return Text;
    }
    static const char * const Generic[] = {"The other player", "the other player"};
    for (const char * Find : Generic)
    {
        size_t At = 0;
        while ((At = Text.find(Find, At)) != std::string::npos)
        {
            Text.replace(At, strlen(Find), Name);
            At += Name.size();
        }
    }
    return Text;
}

void CNetplayLoop::EndSession(const std::string & Message, const char * LeaveReason)
{
    if (m_Ended)
    {
        return;
    }
    m_Ended = true;
    Log("ended,%llu,%llu,%llu,%llu,%s", (unsigned long long)m_LiveTick, (unsigned long long)m_Rollbacks, (unsigned long long)m_RollbackTicks,
        (unsigned long long)m_Stalls, Message.c_str());
    Log("smooth,%llu,%llu,%.0f,%.0f,late ticks (over 33 ms since the one before) / ms lost to them / longest gap ms", (unsigned long long)m_LiveTick, (unsigned long long)m_LateTicks,
        m_FrozenMs, m_LongestGapMs);
    LogLag();
    m_Session->Leave(LeaveReason);
    m_Machine.SessionEnded(Message);
}

// ---------------------------------------------------------------------------
// Network
// ---------------------------------------------------------------------------

void CNetplayLoop::Receive()
{
    NetplayInputPacket Packet;
    size_t PeerIndex = 0;
    while (!m_Ended && m_Session->ReceiveInputPacket(PeerIndex, Packet))
    {
        if (PeerIndex >= m_Peers.size())
        {
            continue;
        }
        PEER & Peer = m_Peers[PeerIndex];
        if (Peer.Dropped)
        {
            continue; // out of the game: whatever was still on its way is ignored
        }
        int From = m_Session->PeerPort(PeerIndex);
        Peer.HeardUs = CNetplayLink::NowUs();
        if (!Peer.Heard)
        {
            Peer.Heard = true;
            m_Session->PeerLink(PeerIndex).SetTimeoutMs(m_Session->IsHost() && m_Peers.size() > 1 ? GroupDropMs : StallLimitMs);
            bool All = true;
            for (size_t i = 0; i < m_Peers.size(); i++)
            {
                All = All && (m_Peers[i].Heard || m_Peers[i].Dropped);
            }
            if (All && !m_HeardInputs)
            {
                m_HeardInputs = true;
                Log("connected,%llu,,,,first input packet", (unsigned long long)m_LiveTick);
            }
        }
        bool OwnGap = false; // joiner: the host's run of our own port didn't follow on (out of order)
        if (Peer.Filling && Packet.LiveTick > Peer.LiveSeen)
        {
            Peer.LiveSeen = Packet.LiveTick;
        }
        for (size_t p = 0; p < Packet.Ports.size(); p++)
        {
            const NetplayPortInputs & Run = Packet.Ports[p];
            // A joiner only sends its own inputs; the host sends everyone's
            // but the receiver's, and the receiver's own where the host
            // filled them in while its game was stopped
            if (!m_Session->IsHost() && Run.Port == m_Inputs.LocalPort() && m_HostFills)
            {
                uint64_t Base = (std::max)(m_OwnFromHost, m_Inputs.LocalConfirmed());
                if (Run.FirstTick > Base + 1)
                {
                    OwnGap = true; // a gap: wait for the host to resend from what we acknowledged
                    continue;
                }
                for (size_t i = 0; i < Run.Inputs.size(); i++)
                {
                    uint64_t Tick = Run.FirstTick + i;
                    if (Tick > m_Inputs.LocalLatest() + 1)
                    {
                        break;
                    }
                    m_Inputs.OverrideLocal(Tick, Run.Inputs[i], m_LiveTick);
                    m_OwnFromHost = (std::max)(m_OwnFromHost, Tick);
                }
                m_Inputs.SetLocalConfirmed(m_OwnFromHost);
                continue;
            }
            bool Allowed = m_Session->IsHost() ? Run.Port == From : (Run.Port != m_Inputs.LocalPort() && m_Inputs.IsRemotePort(Run.Port));
            if (!Allowed)
            {
                continue;
            }
            uint64_t Before = m_Inputs.RemoteConfirmed(Run.Port);
            for (size_t i = 0; i < Run.Inputs.size(); i++)
            {
                if (!m_Session->IsHost() && Run.FirstTick + i > m_Tick + CNetplayInputs::RingSize / 4)
                {
                    break; // far behind (rejoining): no further ahead than the history holds; the host sends it again
                }
                if (m_Session->IsHost() && Run.FirstTick + i <= Peer.FilledThrough)
                {
                    continue; // the host set this tick itself while the game was stopped
                }
                if (!m_Inputs.AddRemoteInput(Run.Port, Run.FirstTick + i, Run.Inputs[i]))
                {
                    EndSession(m_Session->Players() > 2 ? Format("Netplay ended: %s's game sent two different inputs for one moment.", m_Session->PlayerName(Run.Port).c_str())
                                                        : std::string("Netplay ended: the other player sent two different inputs for one moment."));
                    return;
                }
            }
            if (m_Inputs.RemoteConfirmed(Run.Port) != Before)
            {
                m_ForwardPending = true;
                if (Run.Port == From)
                {
                    Peer.InputUs = Peer.HeardUs;
                    if (Peer.Filling && m_Inputs.RemoteConfirmed(From) > Peer.FilledThrough)
                    {
                        // Its own inputs arrive ahead of the host's blanks again
                        EndFill(PeerIndex, Peer.HeardUs);
                    }
                }
            }
        }
        for (int Port = 0; Port < NetplayInputPacket::MaxPorts; Port++)
        {
            if (OwnGap && Port == m_Inputs.LocalPort())
            {
                continue; // its ack of our port may cover the run we skipped
            }
            if (Packet.AckTick[Port] > Peer.Ack[Port])
            {
                Peer.Ack[Port] = Packet.AckTick[Port];
            }
        }
        if (!m_Session->IsHost() && m_HostFills)
        {
            // The host has our inputs up to its ack: final from there back
            int Local = m_Inputs.LocalPort();
            m_Inputs.SetLocalConfirmed((std::min)(Peer.Ack[Local], m_Inputs.LocalLatest()));
        }
        if (Packet.HashTick > Peer.MatchedTick)
        {
            Peer.Hashes[Packet.HashTick] = Packet.Hash;
        }
        TimeSyncSample(PeerIndex, Packet);
    }
    ReceiveMesh();
    CheckPeers();
}

// Direct joiner-to-joiner packets: our own newest inputs (from what that
// player has acknowledged, at most MeshRunTicks) and how far we have theirs.
// They are hints only (CNetplayInputs::AddHint): the host's forwarded copy
// still confirms every tick.
namespace
{
const uint64_t MeshRunTicks = 32;
}

void CNetplayLoop::SendMesh()
{
    if (m_Session->IsHost() || m_Session->MeshPeerCount() == 0)
    {
        return;
    }
    uint64_t Latest = m_Inputs.LocalLatest();
    for (size_t i = 0; i < m_Session->MeshPeerCount(); i++)
    {
        int To = m_Session->MeshPeerPort(i);
        uint64_t First = m_MeshAck[To] + 1;
        if (Latest >= MeshRunTicks && First < Latest - MeshRunTicks + 1)
        {
            First = Latest - MeshRunTicks + 1;
        }
        std::vector<uint8_t> Plain;
        CNetWriter w(Plain);
        w.U8(1); // version
        w.U64(m_Inputs.HintedThrough(To));
        w.U64(m_LiveTick);
        w.U64(First);
        uint8_t Count = First <= Latest ? (uint8_t)(Latest - First + 1) : 0;
        w.U8(Count);
        for (uint8_t k = 0; k < Count; k++)
        {
            uint32_t Buttons = 0;
            m_Inputs.LocalInput(First + k, Buttons);
            w.U32(Buttons);
        }
        m_Session->SendMesh(i, Plain);
    }
}

void CNetplayLoop::ReceiveMesh()
{
    int From = 0;
    std::vector<uint8_t> Plain;
    while (!m_Ended && m_Session->ReceiveMesh(From, Plain))
    {
        if (!m_Inputs.IsRemotePort(From) || From == 0 || From >= NetplayInputPacket::MaxPorts)
        {
            continue;
        }
        CNetReader r(Plain);
        if (r.U8() != 1)
        {
            continue;
        }
        uint64_t Ack = r.U64();
        r.U64(); // their live tick (not used yet)
        uint64_t First = r.U64();
        uint8_t Count = r.U8();
        std::vector<uint32_t> Inputs(Count);
        for (uint8_t k = 0; k < Count; k++)
        {
            Inputs[k] = r.U32();
        }
        if (r.Bad())
        {
            continue;
        }
        m_MeshHints[From] += 1;
        if (!m_MeshLogged[From])
        {
            m_MeshLogged[From] = true;
            Log("mesh,%llu,%d,,,player: their inputs come straight from them too", (unsigned long long)m_LiveTick, From + 1);
        }
        if (Ack > m_MeshAck[From] && Ack <= m_Inputs.LocalLatest())
        {
            m_MeshAck[From] = Ack;
        }
        for (uint8_t k = 0; k < Count; k++)
        {
            m_Inputs.AddHint(From, First + k, Inputs[k]);
        }
    }
}

// ---------------------------------------------------------------------------
// Players going away
// ---------------------------------------------------------------------------

bool CNetplayLoop::CanDrop(size_t Peer) const
{
    // Only the host can (it is the hub), and only while another joiner stays
    if (!m_Session->IsHost() || Peer >= m_Peers.size() || m_Peers[Peer].Dropped)
    {
        return false;
    }
    for (size_t i = 0; i < m_Peers.size(); i++)
    {
        if (i != Peer && !m_Peers[i].Dropped)
        {
            return true;
        }
    }
    return false;
}

void CNetplayLoop::CheckPeers()
{
    if (m_Session->IsHost() && m_Peers.size() > 1 && m_HostFills && !m_Ended)
    {
        // A dropped player connecting again
        size_t Back = 0;
        if (m_DroppedPlayers != 0 && m_Session->PollRejoin(Back) && Back < m_Peers.size())
        {
            m_Peers[Back].RejoinWaiting = true;
        }
        for (size_t i = 0; i < m_Peers.size(); i++)
        {
            if (!m_Peers[i].RejoinWaiting)
            {
                continue;
            }
            std::string Why;
            if (m_Session->PeerLinkClosed(i, Why))
            {
                m_Peers[i].RejoinWaiting = false;
                if (m_ExportRunning && m_ExportPeer == i)
                {
                    m_ExportJob.wait();
                    m_ExportRunning = false;
                }
                m_Session->DropPeer(i, Why, false); // gone again before the game was sent: keep listening
            }
            else
            {
                StartRejoin(i);
            }
        }
        m_Session->SendStateChunks();
    }
    for (size_t i = 0; i < m_Peers.size() && !m_Ended; i++)
    {
        std::string Why;
        if (m_Peers[i].Dropped || !m_Session->PeerLinkClosed(i, Why))
        {
            continue;
        }
        if (CanDrop(i))
        {
            // (one who was still on the way back in was never announced)
            DropPeer(i, Why, "", !m_Peers[i].Rejoining);
        }
        else
        {
            bool Group = m_Session->Players() > 2;
            std::string Text = "Netplay ended. " + NameInText(Why, Group ? m_Session->PlayerName(m_Session->PeerPort(i)) : std::string());
            static const char Left[] = "The other player left: ";
            bool PlayedOn = !m_Session->IsHost() && Group && (Why.find("went on without you") != std::string::npos || Why.find("rejoining took too long") != std::string::npos);
            if (PlayedOn && Why.compare(0, sizeof(Left) - 1, Left) == 0)
            {
                // The host put this player out and the others play on: it
                // did not leave, so say what happened instead
                std::string What = Why.substr(sizeof(Left) - 1);
                What[0] = (char)toupper((unsigned char)What[0]);
                Text = "Netplay ended. " + What + ". Rejoin on the start screen brings you back while the match runs.";
            }
            else if (!m_Session->IsHost() && Group && Why.find("Connection lost") != std::string::npos)
            {
                // The host drops a joiner it hasn't heard from for 5 s and
                // closes that link, so its goodbye may never get here
                Text += " If your game or internet stopped for a few seconds, the others played on without you; Rejoin on the start screen brings you back while the match runs.";
            }
            EndSession(Text);
        }
    }
    // Joiner: the host says who went
    int Port = 0;
    while (!m_Ended && m_Session->TakePlayerLeft(Port))
    {
        Log("player-left,%llu,%d,,,player: %s is out of the game, their controller is left alone from here", (unsigned long long)m_LiveTick, Port + 1, m_Session->PlayerName(Port).c_str());
        m_WaitShown = true;
        m_NoticeUntilUs = CNetplayLink::NowUs() + NoticeMs * 1000; // long enough to read
        m_Machine.ShowStatus(Format("Netplay: %s left the game. Play goes on without them.", m_Session->PlayerName(Port).c_str()));
    }
    while (!m_Ended && m_Session->TakePlayerBack(Port))
    {
        bool Me = Port == m_Session->LocalPort();
        Log("player-back,%llu,%d,,,player: %s plays again", (unsigned long long)m_LiveTick, Port + 1, m_Session->PlayerName(Port).c_str());
        m_PlayersBack += 1;
        m_WaitShown = true;
        m_NoticeUntilUs = CNetplayLink::NowUs() + NoticeMs * 1000; // long enough to read
        m_Machine.ShowStatus(Me ? std::string("Netplay: you are back in the game.") : Format("Netplay: %s is back in the game.", m_Session->PlayerName(Port).c_str()));
    }
}

void CNetplayLoop::DropPeer(size_t PeerIndex, const std::string & Why, const std::string & TellThem, bool TellOthers)
{
    PEER & Peer = m_Peers[PeerIndex];
    int Port = m_Session->PeerPort(PeerIndex);
    Peer.Dropped = true;
    bool WasRejoining = Peer.Rejoining;
    Peer.Rejoining = false;
    Peer.Filling = WasRejoining ? false : Peer.Filling;
    Peer.LastOwnInput = m_Inputs.RemoteConfirmed(Port);
    Peer.SampleCount = 0;
    Peer.Advantage = 0;
    Peer.Hashes.clear();
    m_DroppedPlayers += 1;
    // The player's last input that arrived stands; every tick after it is a
    // blank pad. The other joiners get those like any forwarded input, so
    // every game agrees on the tick the controller went quiet.
    Log("player-left,%llu,%d,%llu,,player / last tick with their input: %s (%s)", (unsigned long long)m_LiveTick, Port + 1, (unsigned long long)m_Inputs.RemoteConfirmed(Port), m_Session->PlayerName(Port).c_str(), Why.c_str());
    m_Session->DropPeer(PeerIndex, TellThem.empty() ? std::string("the game went on without you") : TellThem, TellOthers);
    FillDropped();
    // Everyone was held up by this player: the others get the full time
    // again before anyone thinks they are stuck too
    double Now = CNetplayLink::NowUs();
    bool All = true;
    for (size_t i = 0; i < m_Peers.size(); i++)
    {
        All = All && (m_Peers[i].Heard || m_Peers[i].Dropped);
        m_Peers[i].InputUs = Now;
    }
    m_HeardInputs = m_HeardInputs || All;
    m_ForwardPending = true;
    m_WaitShown = true;
    m_NoticeUntilUs = CNetplayLink::NowUs() + NoticeMs * 1000; // long enough to read
    m_Machine.ShowStatus(Format(WasRejoining ? "Netplay: %s could not rejoin. Play goes on without them." : "Netplay: %s left the game. Play goes on without them.", m_Session->PlayerName(Port).c_str()));
}

void CNetplayLoop::FillDropped()
{
    for (size_t i = 0; i < m_Peers.size(); i++)
    {
        if (!m_Peers[i].Dropped)
        {
            continue;
        }
        int Port = m_Session->PeerPort(i);
        for (uint64_t Tick = m_Inputs.RemoteConfirmed(Port) + 1; Tick <= m_LiveTick + DroppedFillAhead; Tick++)
        {
            m_Inputs.AddRemoteInput(Port, Tick, 0);
        }
    }
}

void CNetplayLoop::StartFilling(size_t PeerIndex)
{
    PEER & Peer = m_Peers[PeerIndex];
    Peer.Filling = true;
    Peer.FillSinceUs = CNetplayLink::NowUs();
    Peer.LiveSeen = 0;
    m_Fills += 1;
    int Port = m_Session->PeerPort(PeerIndex);
    Log("fill,%llu,%d,%llu,,player / last tick with their input: %s's game stopped; blank inputs until it runs again", (unsigned long long)m_LiveTick, Port + 1,
        (unsigned long long)m_Inputs.RemoteConfirmed(Port), m_Session->PlayerName(Port).c_str());
}

void CNetplayLoop::FillFrozen()
{
    if (!m_HostFills || !m_Session->IsHost())
    {
        return;
    }
    double Now = CNetplayLink::NowUs();
    for (size_t i = 0; i < m_Peers.size(); i++)
    {
        PEER & Peer = m_Peers[i];
        if (!Peer.Filling || Peer.Dropped)
        {
            continue;
        }
        if (Peer.Rejoining)
        {
            // Loading the game and catching up takes a while; give up when
            // it takes too long or falls further behind than the input
            // history reaches
            bool TooFar = m_LiveTick > Peer.Ack[0] + CNetplayInputs::RingSize - 600;
            if ((Now - Peer.FillSinceUs > RejoinLimitMs * 1000.0 || TooFar) && CanDrop(i))
            {
                Peer.Filling = false;
                Peer.Rejoining = false;
                DropPeer(i, "did not catch up after rejoining", "rejoining took too long; you can try again", false);
                continue;
            }
        }
        else if (Now - (std::max)(Peer.InputUs, Peer.FillSinceUs - FillAfterMs * 1000.0) > GroupDropMs * 1000.0 && CanDrop(i))
        {
            // Still nothing of its own after 5 s: out of the game
            Peer.Filling = false;
            DropPeer(i, "no inputs for 5 seconds", "the game went on without you: your game stopped answering");
            continue;
        }
        int Port = m_Session->PeerPort(i);
        if (Peer.LiveSeen != 0 && Peer.LiveSeen + m_MaxRollback >= Peer.FilledThrough)
        {
            // Its game runs close behind the blanks again (it caught up, or
            // its link was only slow): stop here; its own inputs count from
            // the next tick on and the host waits for them as usual
            EndFill(i, Now);
            continue;
        }
        // Just enough for everyone to keep playing: the tick the host needs
        // now plus a few for the joiners, who run a tick or two apart
        uint64_t Through = m_Tick + FillLeadTicks > m_MaxRollback ? m_Tick + FillLeadTicks - m_MaxRollback : 0;
        for (uint64_t Tick = m_Inputs.RemoteConfirmed(Port) + 1; Tick <= Through; Tick++)
        {
            m_Inputs.AddRemoteInput(Port, Tick, 0);
            Peer.FilledThrough = Tick;
            m_ForwardPending = true;
        }
    }
}

void CNetplayLoop::EndFill(size_t PeerIndex, double Now)
{
    PEER & Peer = m_Peers[PeerIndex];
    int Port = m_Session->PeerPort(PeerIndex);
    Peer.Filling = false;
    Peer.SampleCount = 0;
    Log("fill-end,%llu,%d,%.0f,,player / ms filled in: their game runs again", (unsigned long long)m_LiveTick, Port + 1, (Now - Peer.FillSinceUs) / 1000.0);
    if (Peer.Rejoining)
    {
        Peer.Rejoining = false;
        m_Session->PeerLink(PeerIndex).SetTimeoutMs(GroupDropMs);
        m_Session->SendPlayerBack(PeerIndex);
        Log("rejoin-done,%llu,%d,%llu,%.0f,player / first tick with their own inputs again / ms it took: %s is back", (unsigned long long)m_LiveTick, Port + 1,
            (unsigned long long)Peer.FilledThrough + 1, (Now - Peer.FillSinceUs) / 1000.0, m_Session->PlayerName(Port).c_str());
        m_WaitShown = true;
        m_NoticeUntilUs = CNetplayLink::NowUs() + NoticeMs * 1000; // long enough to read
        m_Machine.ShowStatus(Format("Netplay: %s is back in the game.", m_Session->PlayerName(Port).c_str()));
    }
}

void CNetplayLoop::StartRejoin(size_t PeerIndex)
{
    PEER & Peer = m_Peers[PeerIndex];
    int Port = m_Session->PeerPort(PeerIndex);
    // The newest tick every player's inputs are final for and whose snapshot
    // was checked: nothing of the returning player's own is in or after it
    uint64_t Tick = m_LastHashTick;
    if (Tick == 0 || Tick < m_BootScriptEnd || Tick <= Peer.LastOwnInput || m_LastHashedSnapshot.empty())
    {
        return; // not yet: asked again next tick
    }
    uint32_t Words[4] = {0, 0, 0, 0};
    for (int p = 0; p < m_Inputs.Players(); p++)
    {
        m_Inputs.KnownInput(p, Tick, Words[p]);
    }
    double Now = CNetplayLink::NowUs();
    if (!m_ExportRunning)
    {
        // Packing the game takes tens of milliseconds for a real console:
        // done beside the game, so the host's own frames keep their pace
        // like everyone else's
        m_ExportRunning = true;
        m_ExportPeer = PeerIndex;
        m_ExportTick = Tick;
        m_ExportHash = m_LastHash;
        memcpy(m_ExportWords, Words, sizeof(Words));
        m_ExportSnapshot = m_LastHashedSnapshot;
        m_ExportData.clear();
        m_ExportExtra = 0;
        m_ExportJob = std::async(std::launch::async, [this]() { return m_Machine.ExportState(m_ExportSnapshot, m_ExportData, m_ExportExtra); });
        return;
    }
    if (m_ExportPeer != PeerIndex || m_ExportJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return; // asked again next tick
    }
    m_ExportRunning = false;
    Peer.RejoinWaiting = false;
    Tick = m_ExportTick;
    memcpy(Words, m_ExportWords, sizeof(Words));
    std::vector<uint8_t> Data;
    Data.swap(m_ExportData);
    uint32_t Extra = m_ExportExtra;
    std::vector<uint8_t>().swap(m_ExportSnapshot);
    if (!m_ExportJob.get())
    {
        m_Session->DropPeer(PeerIndex, "the host could not hand the game over", false);
        return;
    }
    m_Session->BeginStateSend(PeerIndex, Tick, m_ExportHash, Words, Extra, Data);
    Peer.Dropped = false;
    Peer.Rejoining = true;
    Peer.Filling = true;
    Peer.FillSinceUs = Now;
    Peer.LiveSeen = 0;
    Peer.FilledThrough = m_Inputs.RemoteConfirmed(Port);
    for (int p = 0; p < NetplayInputPacket::MaxPorts; p++)
    {
        Peer.Ack[p] = Tick;
    }
    Peer.HeardUs = Now;
    Peer.InputUs = Now;
    Peer.SampleCount = 0;
    Peer.Advantage = 0;
    Peer.Hashes.clear();
    Peer.MatchedTick = Tick;
    m_DroppedPlayers -= 1;
    m_Rejoins += 1;
    m_Session->PeerLink(PeerIndex).SetTimeoutMs(RejoinSilenceMs);
    Log("rejoin,%llu,%d,%llu,%u,player / tick of the game they get / bytes: %s is coming back", (unsigned long long)m_LiveTick, Port + 1, (unsigned long long)Tick, (unsigned)Data.size(),
        m_Session->PlayerName(Port).c_str());
    m_WaitShown = true;
    m_NoticeUntilUs = CNetplayLink::NowUs() + NoticeMs * 1000; // long enough to read
    m_Machine.ShowStatus(Format("Netplay: %s is rejoining.", m_Session->PlayerName(Port).c_str()));
}

bool CNetplayLoop::RejoinProgress(void * Context, int Percent)
{
    // Called every few milliseconds while the game arrives; false stops the
    // wait (the player is closing the emulator)
    CNetplayLoop * Loop = (CNetplayLoop *)Context;
    if (Percent != Loop->m_RejoinPercent)
    {
        Loop->m_RejoinPercent = Percent;
        Loop->m_Machine.ShowStatus(Format("Netplay: rejoining, receiving the game %d%%", Percent));
    }
    return !Loop->m_Machine.StopRequested();
}

void CNetplayLoop::TakeOverRunningGame()
{
    uint64_t Tick = 0, Hash = 0;
    uint32_t Words[4] = {0, 0, 0, 0}, Extra = 0;
    std::vector<uint8_t> Data;
    std::string Error;
    double StartUs = CNetplayLink::NowUs();
    m_Machine.ShowStatus("Netplay: rejoining, waiting for the host...");
    if (!m_Session->ReceiveState(Tick, Hash, Words, Extra, Data, (int)RejoinLimitMs, Error, &CNetplayLoop::RejoinProgress, this))
    {
        m_RejoinPending = false;
        EndSession("Netplay ended. Rejoining did not work: " + Error);
        return;
    }
    double GotUs = CNetplayLink::NowUs();
    m_RejoinPending = false;
    if (!m_Machine.ImportState(Data, Extra))
    {
        EndSession("Netplay ended. Rejoining did not work: the game from the host could not be loaded (different settings?).");
        return;
    }
    m_Machine.SetTickInputs(Words);
    for (size_t i = 0; i < m_Ring.size(); i++)
    {
        m_Ring[i].Tick = UINT64_MAX;
    }
    // Our own snapshot of it (the host's buffer carries the host's
    // bookkeeping), which must be the game the host checked
    m_Machine.SaveState(m_Scratch);
    m_Ring[0].Tick = Tick;
    m_Ring[0].Data.swap(m_Scratch);
    if (m_Machine.HashState(m_Ring[0].Data) != Hash)
    {
        EndSession("Netplay ended. Rejoining did not work: the game that arrived is not the one the host is playing.");
        return;
    }
    m_Tick = m_LiveTick = m_LastSnapshotTick = Tick;
    m_Inputs.StartAt(Tick, Words);
    m_NextHashTick = (Tick / HashInterval() + 1) * HashInterval();
    m_LastHashTick = Tick;
    m_LastHash = Hash;
    m_LastHashedSnapshot = m_Ring[0].Data;
    m_LocalHashes.clear();
    m_LocalHashes[Tick] = Hash;
    m_OwnFromHost = Tick;
    for (size_t i = 0; i < ReadSlots; i++)
    {
        m_ReadTick[i] = UINT64_MAX;
        m_Read[i] = -1;
    }
    m_Machine.TakePadRead();
    for (size_t p = 0; p < m_Peers.size(); p++)
    {
        for (int Port = 0; Port < NetplayInputPacket::MaxPorts; Port++)
        {
            m_Peers[p].Ack[Port] = Tick;
        }
        m_Peers[p].SampleCount = 0;
        m_Peers[p].Hashes.clear();
        m_Peers[p].MatchedTick = Tick;
    }
    m_StartedTick = 0;
    m_NextDeadlineUs = 0;
    m_Rejoins += 1;
    Log("rejoin-loaded,%llu,%.0f,%.0f,%u,tick of the game / ms receiving / ms loading / bytes", (unsigned long long)Tick, (GotUs - StartUs) / 1000.0, (CNetplayLink::NowUs() - GotUs) / 1000.0,
        (unsigned)m_Ring[0].Data.size());
    m_WaitShown = true;
    m_Machine.ShowStatus("Netplay: rejoining, catching up...");
}

bool CNetplayLoop::BehindHost() const
{
    // The host's inputs arrive about as soon as it plays them: when they
    // are this far ahead of us, our game stopped and the others went on
    return !m_Session->IsHost() && m_Inputs.RemoteConfirmed(0) > m_LiveTick + m_Inputs.InputDelay() + CatchUpTicks;
}

void CNetplayLoop::SendInputs()
{
    int Players = m_Inputs.Players();
    int Local = m_Inputs.LocalPort();
    double Now = CNetplayLink::NowUs();
    for (size_t PeerIndex = 0; PeerIndex < m_Peers.size(); PeerIndex++)
    {
        PEER & Peer = m_Peers[PeerIndex];
        if (Peer.Dropped)
        {
            continue;
        }
        int To = m_Session->PeerPort(PeerIndex);
        NetplayInputPacket Packet;
        uint64_t OwnSentThrough = 0; // host: the filled-in run of the joiner's own port ends here
        for (int Port = 0; Port < Players; Port++)
        {
            // Our own inputs to everyone; the host also passes on each
            // joiner's to the others
            if (Port == To && m_Session->IsHost() && Peer.FilledThrough > Peer.Ack[To])
            {
                // The joiner's own inputs where the host filled them in, from
                // what it has acknowledged, in order (it can't skip any)
                NetplayPortInputs Own;
                Own.Port = To;
                Own.FirstTick = Peer.Ack[To] + 1;
                uint64_t Last = (std::min)(Peer.FilledThrough, Own.FirstTick + 119);
                for (uint64_t Tick = Own.FirstTick; Tick <= Last; Tick++)
                {
                    uint32_t Buttons = 0;
                    m_Inputs.KnownInput(To, Tick, Buttons);
                    Own.Inputs.push_back(Buttons);
                }
                Packet.Ports.push_back(Own);
                OwnSentThrough = Last;
                continue;
            }
            if (Port == To || (Port != Local && !m_Session->IsHost()))
            {
                continue;
            }
            uint64_t Latest = m_Inputs.RemoteConfirmed(Port); // the local port: LocalLatest
            uint64_t First = Peer.Ack[Port] + 1;
            if (m_HostFills && Latest >= First + 120)
            {
                // A joiner whose game stopped catches up from where it is,
                // 120 ticks a packet (each packet moves its ack on)
                Latest = First + 119;
            }
            else if (Latest >= 120 && First < Latest - 119)
            {
                First = Latest - 119; // the peer is far behind; it stalls until it catches up
            }
            NetplayPortInputs Run;
            Run.Port = Port;
            Run.FirstTick = First;
            for (uint64_t Tick = First; Tick <= Latest; Tick++)
            {
                uint32_t Buttons = 0;
                m_Inputs.KnownInput(Port, Tick, Buttons);
                Run.Inputs.push_back(Buttons);
            }
            if (Port == Local || !Run.Inputs.empty())
            {
                Packet.Ports.push_back(Run);
            }
        }
        if (OwnSentThrough != 0)
        {
            // What the packet really carries of that run (a packet with
            // several runs holds fewer inputs of each)
            size_t PerPort = CNetplaySession::InputsPerPort(Packet.Ports.size());
            uint64_t OwnFirst = Peer.Ack[To] + 1;
            if (OwnSentThrough >= OwnFirst + PerPort)
            {
                OwnSentThrough = OwnFirst + PerPort - 1;
            }
        }
        for (int Port = 0; Port < Players && Port < NetplayInputPacket::MaxPorts; Port++)
        {
            Packet.AckTick[Port] = m_Inputs.IsRemotePort(Port) ? m_Inputs.RemoteConfirmed(Port) : 0;
            if (Port == Local && !m_Session->IsHost() && m_HostFills)
            {
                Packet.AckTick[Port] = m_Inputs.LocalConfirmed(); // own inputs the host's word is known for
            }
            if (Port == To && OwnSentThrough != 0 && OwnSentThrough < Peer.FilledThrough && Packet.AckTick[Port] > OwnSentThrough)
            {
                // The joiner takes our ack of its port as final: never past
                // the filled-in ticks it has been sent
                Packet.AckTick[Port] = OwnSentThrough;
            }
        }
        Packet.LiveTick = m_LiveTick;
        Packet.SentUs = Now;
        Packet.PositionMilli = (uint64_t)(Position(Packet.SentUs) * 1000.0);
        Packet.HashTick = m_LastHashTick;
        Packet.Hash = m_LastHash;
        m_Session->SendInputPacket(PeerIndex, Packet);
    }
    SendMesh();
    m_LastSendUs = Now;
    m_ForwardPending = false;
}

void CNetplayLoop::ForwardIfNeeded()
{
    // Host with more than one joiner: a joiner's inputs go on to the others
    // at once rather than at our next tick
    if (m_ForwardPending && m_Session->IsHost() && m_Peers.size() > 1 && !m_Ended)
    {
        SendInputs();
    }
}

// The player we wait for: with two players the other one. With more, a link
// that has gone quiet names its player (a joiner's only link is the host's,
// and a silent host freezes every joiner's inputs alike), else whoever's
// inputs lag furthest behind
std::string CNetplayLoop::WaitingFor(double Now) const
{
    if (m_Session->Players() <= 2)
    {
        return m_Session->PeerNickname();
    }
    size_t Quiet = m_Peers.size();
    for (size_t i = 0; i < m_Peers.size(); i++)
    {
        if (m_Peers[i].Heard && !m_Peers[i].Dropped && Now - m_Peers[i].HeardUs > 1000000 && (Quiet == m_Peers.size() || m_Peers[i].HeardUs < m_Peers[Quiet].HeardUs))
        {
            Quiet = i;
        }
    }
    return m_Session->PlayerName(Quiet < m_Peers.size() ? m_Session->PeerPort(Quiet) : m_Inputs.SlowestRemotePort());
}

bool CNetplayLoop::MustWait() const
{
    if (m_Tick > m_Inputs.RemoteConfirmed() + m_MaxRollback)
    {
        return true;
    }
    // Joiner, 3-4 players: the host may still replace our own inputs (if it
    // thinks our game stopped), so never run further past what it has of
    // ours than a rollback can undo
    return m_HostFills && !m_Session->IsHost() && m_Tick > m_Inputs.LocalConfirmed() + m_MaxRollback;
}

bool CNetplayLoop::WaitForRemote()
{
    if (!MustWait())
    {
        return true;
    }
    m_Stalls += 1;
    double StartUs = CNetplayLink::NowUs();
    bool Shown = false;
    while (MustWait())
    {
        if (m_Ended || m_Machine.StopRequested())
        {
            return false;
        }
        m_Session->WaitForMessage(2);
        int DroppedBefore = m_DroppedPlayers;
        Receive();
        double Now = CNetplayLink::NowUs();
        if (m_DroppedPlayers != DroppedBefore)
        {
            StartUs = Now; // a player was dropped: the wait for the others starts over
        }
        if (Now - m_LastSendUs >= ResendWhileStalledUs)
        {
            SendInputs();
        }
        else
        {
            ForwardIfNeeded();
        }
        double WaitedMs = (Now - StartUs) / 1000.0;
        std::string Who = WaitingFor(Now);
        if (!Shown && WaitedMs > 1000)
        {
            Shown = true;
            m_WaitShown = true;
            m_NoticeUntilUs = 0; // goes as soon as play goes on
            m_Machine.ShowStatus(m_HeardInputs ? Format("Netplay: waiting for %s...", Who.c_str()) : Format("Netplay: waiting for %s's game to start...", Who.c_str()));
        }
        // While booting (or just after a fast-forwarded boot script, when a
        // slower machine is still catching up) the long limit applies
        bool Booting = !m_HeardInputs || (m_BootScriptEnd != 0 && m_LiveTick < m_BootScriptEnd + 600);
        if (m_HostFills && m_Session->IsHost() && m_HeardInputs && m_LiveTick > m_BootScriptEnd && WaitedMs > FillAfterMs)
        {
            // 3-4 players: the joiner everyone waits for gets blank inputs
            // from the host and the others play on
            // Only when that one joiner holds everyone up: when several
            // do, the trouble is more likely the host's own (and nobody
            // would be left to play on)
            int Blocking = -1, Blockers = 0, Playing = 0;
            for (size_t i = 0; i < m_Peers.size(); i++)
            {
                if (m_Peers[i].Dropped || m_Peers[i].Filling)
                {
                    continue;
                }
                Playing += 1;
                if (m_Tick > m_Inputs.RemoteConfirmed(m_Session->PeerPort(i)) + m_MaxRollback)
                {
                    Blocking = (int)i;
                    Blockers += 1;
                }
            }
            if (Blockers == 1 && Playing >= 2)
            {
                StartFilling((size_t)Blocking);
                FillFrozen();
                continue;
            }
        }
        if (!Booting && WaitedMs > GroupDropMs && m_Session->IsHost() && m_Peers.size() > 1)
        {
            // 3-4 players: the joiner everyone is waiting for is dropped
            // (its link is up but no inputs come: a hung game) and the
            // others play on
            int Slow = m_Inputs.SlowestRemotePort();
            size_t Stuck = m_Peers.size();
            for (size_t i = 0; i < m_Peers.size(); i++)
            {
                if (m_Session->PeerPort(i) == Slow)
                {
                    Stuck = i;
                }
            }
            if (CanDrop(Stuck) && Now - m_Peers[Stuck].InputUs > GroupDropMs * 1000.0)
            {
                DropPeer(Stuck, Format("no inputs for %d seconds", (int)(WaitedMs / 1000)), "the game went on without you: your game stopped answering");
                StartUs = CNetplayLink::NowUs();
                continue;
            }
        }
        if (WaitedMs > (Booting ? BootStallLimitMs : StallLimitMs))
        {
            EndSession(Format("Netplay ended: nothing heard from %s for %d seconds.", Who.c_str(), (int)(WaitedMs / 1000)));
            return false;
        }
    }
    double StallMs = (CNetplayLink::NowUs() - StartUs) / 1000.0;
    if (StallMs > 1)
    {
        Log("stall,%llu,%.1f,%llu,,ms waited / remote confirmed", (unsigned long long)m_Tick, StallMs, (unsigned long long)m_Inputs.RemoteConfirmed());
    }
    // Don't race to make up the lost time: the next tick comes a full period
    // after this one starts. (Running it at once put a side that was ahead
    // straight back against the rollback limit, so it waited on every tick
    // and time sync could never pull it back.)
    m_NextDeadlineUs = (std::max)(m_NextDeadlineUs, CNetplayLink::NowUs() + m_PeriodUs + m_SlowdownUs);
    return true;
}

// ---------------------------------------------------------------------------
// Pacing and time sync (Slippi's rules, in 60 Hz ticks)
// ---------------------------------------------------------------------------

void CNetplayLoop::Pace()
{
    if (m_Unpaced)
    {
        return;
    }
    if (m_HostFills && BehindHost())
    {
        // Our game stopped and the host filled in for us: run as fast as
        // this PC can (most frames not drawn) until we are level again
        if (!m_CatchingUp)
        {
            m_CatchingUp = true;
            m_CatchUps += 1;
            Log("catchup,%llu,%llu,,,ticks behind the host: this game stopped, catching up", (unsigned long long)m_LiveTick,
                (unsigned long long)(m_Inputs.RemoteConfirmed(0) - m_LiveTick - m_Inputs.InputDelay()));
        }
        m_NextDeadlineUs = 0;
        return;
    }
    if (m_CatchingUp)
    {
        m_CatchingUp = false;
        for (size_t p = 0; p < m_Peers.size(); p++)
        {
            m_Peers[p].SampleCount = 0; // timing taken while catching up means nothing
        }
        Log("catchup-done,%llu,,,,level with the host again", (unsigned long long)m_LiveTick);
        m_NextDeadlineUs = 0;
    }
    double Now = CNetplayLink::NowUs();
    if (m_NextDeadlineUs == 0)
    {
        m_NextDeadlineUs = Now;
    }
    double Target = m_NextDeadlineUs;
    while (Now < Target && !m_Ended && !m_Machine.StopRequested())
    {
        if (Target - Now > 2500)
        {
            m_Session->WaitForMessage(1);
            Receive();
            ForwardIfNeeded();
        }
        else
        {
            std::this_thread::yield();
        }
        Now = CNetplayLink::NowUs();
    }
    if (Now - Target > 4 * m_PeriodUs)
    {
        Target = Now; // far behind (a long replay or a hitch): don't burst to catch up
    }
    double Period = m_PeriodUs + m_SlowdownUs;
    if (m_SyncStallTicks > 0)
    {
        Period += m_PeriodUs;
        m_SyncStallTicks -= 1;
    }
    m_NextDeadlineUs = Target + Period;
}

void CNetplayLoop::TimeSyncSample(size_t PeerIndex, const NetplayInputPacket & Packet)
{
    if (m_StartedTick == 0 || Packet.PositionMilli == 0)
    {
        return;
    }
    // Where each of us is right now, in ticks. The packet left the other side
    // half a round trip ago (guess: the same lag both ways).
    PEER & Peer = m_Peers[PeerIndex];
    double Now = CNetplayLink::NowUs();
    double OurPos = Position(Now);
    double TheirPos = Packet.PositionMilli / 1000.0 + (m_Session->PeerLink(PeerIndex).RttMs() * 500.0) / m_PeriodUs;
    Peer.Samples[Peer.SampleCount % TimeSamples] = OurPos - TheirPos;
    Peer.SampleCount += 1;
}

double CNetplayLoop::Position(double NowUs) const
{
    // The last tick started plus how far into it we are, at most one tick:
    // a side waiting for inputs is not moving, however long it waits.
    // (Counting the wait made a waiting side look further and further ahead,
    // so time sync stalled it even more and it stayed stuck at the limit.)
    if (m_StartedTick == 0)
    {
        return 0;
    }
    double Into = (NowUs - m_StartedTickUs) / m_PeriodUs;
    return (double)m_StartedTick + (std::min)(1.0, (std::max)(0.0, Into));
}

void CNetplayLoop::TimeSyncUpdate()
{
    // Each peer: the middle third of the sorted samples, as Slippi does, to
    // ignore jitter. Joiners only time themselves against the host. With
    // several joiners the host aims for the middle of them all: halfway
    // between the one it is furthest ahead of and the one furthest ahead of
    // it. (Going by the slowest alone kept the host slowing for a laggy
    // joiner while the healthy ones, also slowing, stayed ~2 ticks ahead of
    // it for good, predicting the host's inputs all the time.)
    bool Any = false;
    double AheadTicks = 0;
    double LeastAhead = 0;
    for (size_t p = 0; p < m_Peers.size(); p++)
    {
        PEER & Peer = m_Peers[p];
        if (Peer.Dropped || Peer.Filling || Peer.SampleCount < TimeSamples / 2)
        {
            continue;
        }
        uint32_t Count = Peer.SampleCount < (uint32_t)TimeSamples ? Peer.SampleCount : (uint32_t)TimeSamples;
        double Sorted[TimeSamples];
        memcpy(Sorted, Peer.Samples, sizeof(double) * Count);
        std::sort(Sorted, Sorted + Count);
        double Sum = 0;
        uint32_t Used = 0;
        for (uint32_t i = Count / 3; i < Count - Count / 3; i++)
        {
            Sum += Sorted[i];
            Used += 1;
        }
        Peer.Advantage = Used > 0 ? Sum / Used : 0;
        if (!Any || Peer.Advantage > AheadTicks)
        {
            AheadTicks = Peer.Advantage;
        }
        if (!Any || Peer.Advantage < LeastAhead)
        {
            LeastAhead = Peer.Advantage;
        }
        Any = true;
    }
    if (!Any)
    {
        return;
    }
    if (LeastAhead < 0 && AheadTicks > 0)
    {
        AheadTicks = (AheadTicks + LeastAhead) / 2;
    }
    double AheadUs = AheadTicks * m_PeriodUs;
    m_LastAdvantage = AheadTicks;

    m_SlowdownUs = 0;
    if (m_LiveTick < m_BootScriptEnd + FastSyncTicks)
    {
        if (AheadUs > 10000)
        {
            m_SyncStallTicks = (uint32_t)(std::min)(5.0, (std::max)(1.0, AheadTicks));
        }
    }
    else if (AheadUs > 2 * m_PeriodUs + 10000)
    {
        // Far ahead: wait out most of the gap now. One tick per check (every
        // 30 ticks) never closed a 5-tick gap between hiccups 8 s apart
        m_SyncStallTicks = (uint32_t)(std::min)(4.0, (std::max)(1.0, AheadTicks - 2));
    }
    else if (AheadUs > 8000)
    {
        // Ahead: run 1% slow until the next check
        m_SlowdownUs = m_PeriodUs * 0.01;
    }
    else if (AheadUs < -8000)
    {
        // Behind: run 1% fast until the next check, as Slippi does, so both
        // sides close the gap and the one ahead stalls less often
        m_SlowdownUs = -m_PeriodUs * 0.01;
    }
    if (m_SyncStallTicks > 0 || m_SlowdownUs != 0)
    {
        // With several joiners the host adds where it stands against each
        std::string Each;
        for (size_t p = 0; p < m_Peers.size() && m_Peers.size() > 1; p++)
        {
            Each += Format(" P%d %.2f", m_Session->PeerPort(p) + 1, m_Peers[p].Advantage);
        }
        Log("timesync,%llu,%.2f,%u,%.0f,ticks ahead / stall ticks / slowdown us%s", (unsigned long long)m_LiveTick, AheadTicks, m_SyncStallTicks, m_SlowdownUs, Each.c_str());
    }
}

// ---------------------------------------------------------------------------
// Snapshots and pad reads
// ---------------------------------------------------------------------------

int CNetplayLoop::PadRead(uint64_t Tick) const
{
    return m_ReadTick[Tick % ReadSlots] == Tick ? m_Read[Tick % ReadSlots] : -1;
}

void CNetplayLoop::RecordPadRead(uint64_t Tick, int Read)
{
    m_ReadTick[Tick % ReadSlots] = Tick;
    m_Read[Tick % ReadSlots] = (int8_t)Read;
}

CNetplayLoop::SNAPSHOT * CNetplayLoop::FindSnapshot(uint64_t Tick)
{
    for (size_t i = 0; i < m_Ring.size(); i++)
    {
        if (m_Ring[i].Tick == Tick)
        {
            return &m_Ring[i];
        }
    }
    return nullptr;
}

CNetplayLoop::SNAPSHOT * CNetplayLoop::NewestSnapshotAtOrBefore(uint64_t Tick)
{
    SNAPSHOT * Best = nullptr;
    for (size_t i = 0; i < m_Ring.size(); i++)
    {
        if (m_Ring[i].Tick <= Tick && m_Ring[i].Tick != UINT64_MAX && (Best == nullptr || m_Ring[i].Tick > Best->Tick))
        {
            Best = &m_Ring[i];
        }
    }
    return Best;
}

bool CNetplayLoop::ShouldSnapshot(uint64_t Tick)
{
    // A rollback only ever has to start from a tick where the game read the
    // pad, so snapshot those. Stadium reads every other VI, so the guess is
    // "same as two ticks ago". Never go more than two ticks without one, and
    // always keep the ticks the desync check hashes.
    if ((Tick % HashInterval()) == 0 || Tick < 3)
    {
        return true;
    }
    // A correction can only be for a tick after the newest confirmed remote
    // input, so a rollback never has to start before that tick. Re-run ticks
    // older than it (most of a rollback) don't need a snapshot; the
    // confirmed tick itself always gets one.
    uint64_t Confirmed = (std::min)(m_Inputs.RemoteConfirmed(), m_Inputs.LocalConfirmed());
    if (Tick == Confirmed)
    {
        return true;
    }
    if (Tick < Confirmed)
    {
        return false;
    }
    if (Tick - m_LastSnapshotTick >= 2)
    {
        return true;
    }
    return PadRead(Tick - 2) != 0;
}

// ---------------------------------------------------------------------------
// Lag as the player feels it
// ---------------------------------------------------------------------------

bool CNetplayLoop::NextFrameHidden() const
{
    // The same answer IsResimulating() gives once OnTickStart has moved on
    // to the next tick
    uint64_t Next = m_Tick + 1;
    if (Next <= m_LiveTick)
    {
        return true; // a replay, or the live tick again (already shown)
    }
    if (m_Ended)
    {
        return false;
    }
    if (Next < m_BootScriptEnd)
    {
        return (Next % 6) != 0;
    }
    return m_CatchingUp && (Next % 6) != 0;
}

void CNetplayLoop::OnFrameShown(bool BeforeTickStart)
{
    // The frame is the work of the newest tick the machine finished; that
    // tick used the controller reading taken input-delay ticks before it
    uint64_t FrameTick = BeforeTickStart ? m_LiveTick : (m_LiveTick > 0 ? m_LiveTick - 1 : 0);
    if (m_Unpaced || m_Ended || FrameTick <= m_BootScriptEnd + m_Inputs.InputDelay() || m_CatchingUp)
    {
        m_LastShownUs = 0;
        return;
    }
    double Now = CNetplayLink::NowUs();
    uint64_t PadTick = FrameTick - m_Inputs.InputDelay();
    if (m_PadTick[PadTick % PadSlots] == PadTick)
    {
        double Ms = (Now - m_PadUs[PadTick % PadSlots]) / 1000.0;
        size_t Bin = Ms <= 0 ? 0 : (size_t)(Ms * 2.0);
        m_LagHist[Bin < (size_t)LagBins ? Bin : (size_t)LagBins - 1] += 1;
        m_LagCount += 1;
        m_LagSumMs += Ms;
        m_LagMaxMs = (std::max)(m_LagMaxMs, Ms);
    }
    if (m_LastShownUs != 0)
    {
        double GapMs = (Now - m_LastShownUs) / 1000.0;
        if (GapMs < 100)
        {
            m_ShownGapSum += GapMs;
            m_ShownGapSquares += GapMs * GapMs;
            m_ShownGaps += 1;
        }
        // More than 5 ms off the even pace either way
        if (fabs(GapMs * 1000.0 - m_PeriodUs) > 5000)
        {
            m_UnevenFrames += 1;
        }
    }
    m_LastShownUs = Now;
}

void CNetplayLoop::WaitToShow()
{
    // Called when the live tick's frame is ready. How long that takes after
    // the tick started varies (a replay first, a heavy scene), so frames
    // shown at once would come unevenly. They go up a fixed time after
    // their tick started instead: as long as the slow frames lately took
    // (followed at once, at most 12 ms), easing back down when frames come
    // quicker again.
    if (m_ShowMode != Show_Steady || m_Unpaced || m_Ended || m_CatchingUp || m_LiveTick < m_BootScriptEnd || m_StartedTick != m_LiveTick)
    {
        return;
    }
    double Now = CNetplayLink::NowUs();
    double ReadyUs = Now - m_StartedTickUs;
    const double MostUs = 12000;
    if (ReadyUs > m_ShowOffsetUs)
    {
        m_ShowOffsetUs = (std::min)(ReadyUs, MostUs);
    }
    else
    {
        m_ShowOffsetUs -= (m_ShowOffsetUs - ReadyUs) * 0.02;
    }
    double Target = m_StartedTickUs + m_ShowOffsetUs;
    while (Now < Target && !m_Ended && !m_Machine.StopRequested())
    {
        if (Target - Now > 2500)
        {
            m_Session->WaitForMessage(1);
            Receive();
            ForwardIfNeeded();
        }
        else
        {
            std::this_thread::yield();
        }
        Now = CNetplayLink::NowUs();
    }
}

double CNetplayLoop::PadToScreenMs(double Percentile) const
{
    if (m_LagCount == 0)
    {
        return 0;
    }
    uint64_t Want = (uint64_t)(Percentile * (double)m_LagCount), Seen = 0;
    for (size_t i = 0; i < (size_t)LagBins; i++)
    {
        Seen += m_LagHist[i];
        if (Seen > Want)
        {
            return (double)(i + 1) / 2.0;
        }
    }
    return (double)LagBins / 2.0;
}

void CNetplayLoop::LogLag()
{
    double GapMean = m_ShownGaps != 0 ? m_ShownGapSum / (double)m_ShownGaps : 0;
    double GapSpread = m_ShownGaps != 0 ? sqrt((std::max)(0.0, m_ShownGapSquares / (double)m_ShownGaps - GapMean * GapMean)) : 0;
    Log("lag,%llu,%.1f,%.1f,%.1f,ms from reading the controller to its frame on screen: typical / slowest 5%% / average; worst %.0f; frames %llu; uneven frames (over 5 ms off pace) %llu; frame pace spread %.2f ms; short taps held %llu; delay %u; frames shown %s",
        (unsigned long long)m_LiveTick, PadToScreenMs(0.5), PadToScreenMs(0.95), PadToScreenAvgMs(), m_LagMaxMs, (unsigned long long)m_LagCount, (unsigned long long)m_UnevenFrames, GapSpread,
        (unsigned long long)m_HeldTaps, m_Inputs.InputDelay(), m_ShowMode == Show_Late ? "late" : (m_ShowMode == Show_Early ? "early" : "steady"));
}

uint32_t CNetplayLoop::ProtectTaps(uint32_t Pad)
{
    // How often the game reads the controllers, from the last ticks: every
    // tick (menus of some games), every 2nd (30 frames a second) or 3rd. A
    // button pressed for fewer ticks than that can fall between two reads
    // and never reach the game; it is held until one read has seen it.
    // (Buttons are the low 16 bits; the stick is left as it is.)
    uint32_t Known = 0, Reads = 0;
    for (uint64_t Back = 1; Back <= 12 && Back < m_Tick; Back++)
    {
        int Read = PadRead(m_Tick - Back);
        if (Read >= 0)
        {
            Known += 1;
            Reads += Read != 0 ? 1 : 0;
        }
    }
    uint32_t MinHold = 1;
    if (Known >= 6 && Reads > 0)
    {
        MinHold = (Known + Reads / 2) / Reads;
        MinHold = MinHold > 4 ? 4 : (MinHold < 1 ? 1 : MinHold);
    }
    return HoldShortTaps(Pad, MinHold, m_HeldTicks, m_HeldTaps);
}

uint32_t CNetplayLoop::HoldShortTaps(uint32_t Pad, uint32_t MinHold, uint8_t HeldTicks[16], uint64_t & Held)
{
    for (int Bit = 0; Bit < 16; Bit++)
    {
        uint32_t Mask = 1u << Bit;
        if ((Pad & Mask) != 0)
        {
            HeldTicks[Bit] = HeldTicks[Bit] < 250 ? HeldTicks[Bit] + 1 : 250;
        }
        else if (HeldTicks[Bit] != 0 && HeldTicks[Bit] < MinHold)
        {
            Pad |= Mask;
            HeldTicks[Bit] += 1;
            Held += 1;
        }
        else
        {
            HeldTicks[Bit] = 0;
        }
    }
    return Pad;
}

// ---------------------------------------------------------------------------
// The two hooks
// ---------------------------------------------------------------------------

void CNetplayLoop::OnTickStart(uint32_t Buttons[4])
{
    // Everything the machine ran since the last VI belonged to the previous tick
    if (m_Tick > 0)
    {
        RecordPadRead(m_Tick, m_Machine.TakePadRead());
    }
    m_Tick += 1;
    if (m_Tick <= m_LiveTick)
    {
        // Re-running a tick after a rollback, with the inputs known now
        m_SkipDraw = m_Tick == m_LiveTick;
        m_Inputs.InputsForTick(m_Tick, Buttons);
        return;
    }

    m_LiveTick = m_Tick;
    if (m_Ended)
    {
        // The session is over (the game is paused): keep the machine fed
        m_Inputs.InputsForTick(m_Tick, Buttons);
        return;
    }
    if (m_RejoinPending)
    {
        // Rejoining: this machine's own first tick means nothing; at its
        // safe point (OnTickEnd) the running game takes its place
        Buttons[0] = Buttons[1] = Buttons[2] = Buttons[3] = 0;
        return;
    }

    m_Machine.PrepareLiveTick();
    bool Booting = m_LiveTick < m_BootScriptEnd;
    if (Booting)
    {
        // Boot script: everyone's inputs are known, so run as fast as this
        // machine can: no sound, and only every 6th frame drawn (see
        // IsResimulating). The VI hook draws right after this returns.
        FillBootScript();
        m_BootShowing = (m_LiveTick % 6) == 0;
    }
    else
    {
        Pace();
    }
    m_CatchUpShowing = m_CatchingUp && (m_LiveTick % 6) == 0;
    if (m_LiveTick == m_BootScriptEnd && m_BootScriptEnd != 0)
    {
        // Players take over: time sync starts afresh (samples taken while
        // fast-forwarding mean nothing)
        for (size_t p = 0; p < m_Peers.size(); p++)
        {
            m_Peers[p].SampleCount = 0;
        }
        m_NextDeadlineUs = 0;
        Log("bootscript-done,%llu,,,,players' controllers count from here", (unsigned long long)m_LiveTick);
    }
    Receive();
    if (m_DroppedPlayers != 0)
    {
        FillDropped();
    }
    FillFrozen();
    if (!WaitForRemote())
    {
        m_Inputs.InputsForTick(m_Tick, Buttons);
        return;
    }
    double StartUs = CNetplayLink::NowUs();
    if (m_StartedTick != 0 && StartUs - m_StartedTickUs > 150000)
    {
        // A long gap since the last tick started (a hitch in this game, a
        // replay or a stall): logged so a freeze can be traced to one side
        Log("slowtick,%llu,%.1f,,,ms since the last tick started", (unsigned long long)m_LiveTick, (StartUs - m_StartedTickUs) / 1000.0);
    }
    if (m_StartedTick != 0 && !Booting && !m_Unpaced)
    {
        double GapUs = StartUs - m_StartedTickUs;
        if (GapUs > 2 * m_PeriodUs)
        {
            m_LateTicks += 1;
            m_FrozenMs += (GapUs - m_PeriodUs) / 1000.0;
        }
        if (GapUs / 1000.0 > m_LongestGapMs)
        {
            m_LongestGapMs = GapUs / 1000.0;
        }
    }
    m_StartedTick = m_LiveTick;
    m_StartedTickUs = StartUs;

    // Read the controller after waiting, so the input is as fresh as it can be
    // (always read: a test recording stays in step through the boot script)
    uint32_t Pad = m_Machine.ReadLocalController();
    if (m_Tick + m_Inputs.InputDelay() < m_BootScriptEnd)
    {
        Pad = BootScriptButtons(m_Inputs.LocalPort(), m_Tick + m_Inputs.InputDelay());
    }
    else if (m_TapHold)
    {
        Pad = ProtectTaps(Pad);
    }
    m_PadTick[m_Tick % PadSlots] = m_Tick;
    m_PadUs[m_Tick % PadSlots] = CNetplayLink::NowUs();
    m_Inputs.AddLocalInput(m_Tick, Pad);
    SendInputs();
    m_Inputs.InputsForTick(m_Tick, Buttons);
    for (int Port = 0; Port < 4; Port++)
    {
        m_PressedTicks[Port] += Buttons[Port] != 0 ? 1 : 0;
    }

    if ((m_LiveTick % TimeSyncInterval) == 0 && !Booting)
    {
        TimeSyncUpdate();
    }
    if ((m_LiveTick % 60) == 0)
    {
        ShowStatus();
    }
}

void CNetplayLoop::OnTickEnd()
{
    m_SkipDraw = false;
    m_BootShowing = false;
    m_CatchUpShowing = false;
    if (m_RejoinPending && !m_Ended)
    {
        TakeOverRunningGame();
        return;
    }
    double SaveStartUs = CNetplayLink::NowUs();
    if (ShouldSnapshot(m_Tick))
    {
        // Replace the oldest snapshot (or one of this tick from an earlier timeline)
        SNAPSHOT * Slot = FindSnapshot(m_Tick);
        if (Slot == nullptr)
        {
            size_t Oldest = 0;
            for (size_t i = 1; i < m_Ring.size(); i++)
            {
                if (m_Ring[i].Tick == UINT64_MAX || (m_Ring[Oldest].Tick != UINT64_MAX && m_Ring[i].Tick < m_Ring[Oldest].Tick))
                {
                    Oldest = i;
                }
            }
            Slot = &m_Ring[Oldest];
        }
        m_Machine.SaveState(m_Scratch);
        Slot->Tick = m_Tick;
        Slot->Data.swap(m_Scratch);
        m_LastSnapshotTick = m_Tick;
        m_Snapshots += 1;
    }

    if (m_Tick < m_LiveTick)
    {
        return; // still re-simulating
    }
    if (m_ResimStartUs != 0)
    {
        Log("resim-done,%llu,%.2f,,,ms", (unsigned long long)m_Tick, (CNetplayLink::NowUs() - m_ResimStartUs) / 1000.0);
        m_ResimStartUs = 0;
    }
    if (m_Ended)
    {
        return;
    }

    Receive();
    // Which corrected ticks matter: one the game read the pad on (or might
    // have), or this tick, whose input the game hasn't used yet
    m_Inputs.TakeMispredictedTicks(m_Mispredicted);
    uint64_t From = 0;
    bool FixThisTick = false;
    for (size_t i = 0; i < m_Mispredicted.size(); i++)
    {
        uint64_t Tick = m_Mispredicted[i];
        if (Tick == m_Tick)
        {
            FixThisTick = true;
        }
        else if (Tick < m_Tick && PadRead(Tick) != 0)
        {
            // The earliest one (a correction of our own port from the host
            // can come after other ports' later ones)
            From = From == 0 || Tick < From ? Tick : From;
        }
        else if (Tick < m_Tick)
        {
            m_SkippedRollbacks += 1;
        }
    }
    uint32_t Buttons[4];
    if (From != 0)
    {
        // Load the newest snapshot at or before that tick, put the corrected
        // input in place and run forward again to now
        SNAPSHOT * Target = NewestSnapshotAtOrBefore(From);
        if (Target == nullptr || Target->Tick + m_MaxRollback + 4 < From)
        {
            Log("late-correction,%llu,%llu,,,tick now / tick to correct: no snapshot that old is kept", (unsigned long long)m_LiveTick, (unsigned long long)From);
            EndSession("Netplay ended: the connection fell too far behind to keep the games the same. Details are in the netplay log.");
            return;
        }
        m_ResimStartUs = SaveStartUs;
        if (!m_Machine.LoadState(Target->Data))
        {
            EndSession("Netplay ended: the game could not be rewound (a rollback failed to load). Details are in the netplay log.");
            return;
        }
        uint64_t Depth = m_Tick - Target->Tick;
        Log("rollback,%llu,%llu,%llu,%llu,now / to tick / depth / first wrong tick", (unsigned long long)m_Tick, (unsigned long long)Target->Tick,
            (unsigned long long)Depth, (unsigned long long)From);
        m_Rollbacks += 1;
        m_RollbackTicks += Depth;
        m_RollbacksThisSecond += 1;
        m_Tick = Target->Tick;
        m_LastSnapshotTick = m_Tick;
        // Snapshots after the target belong to the timeline being thrown away.
        // The replay doesn't re-take all of them (it snapshots only some
        // ticks), so drop them all.
        for (size_t i = 0; i < m_Ring.size(); i++)
        {
            if (m_Ring[i].Tick != UINT64_MAX && m_Ring[i].Tick > m_Tick)
            {
                m_Ring[i].Tick = UINT64_MAX;
            }
        }
        m_Inputs.InputsForTick(m_Tick, Buttons);
        m_Machine.SetTickInputs(Buttons);
        m_Machine.TakePadRead(); // reads from here on belong to the replay
        return;
    }
    if (FixThisTick)
    {
        // The game hasn't run this tick yet: just swap in the real input
        m_Inputs.InputsForTick(m_Tick, Buttons);
        m_Machine.SetTickInputs(Buttons);
        SNAPSHOT * Current = FindSnapshot(m_Tick);
        if (Current != nullptr)
        {
            m_Machine.SaveState(Current->Data);
        }
    }
    HashConfirmedTicks();
    CompareHashes();
}

// ---------------------------------------------------------------------------
// Desync check
// ---------------------------------------------------------------------------

void CNetplayLoop::HashConfirmedTicks()
{
    uint64_t Confirmed = m_Inputs.Confirmed();
    while (m_NextHashTick <= Confirmed && m_NextHashTick <= m_Tick)
    {
        uint64_t Tick = m_NextHashTick;
        m_NextHashTick += HashInterval();
        SNAPSHOT * Snap = FindSnapshot(Tick);
        if (Snap == nullptr)
        {
            continue; // already out of the ring: skip this check
        }
        uint64_t Hash = m_Machine.HashState(Snap->Data);
        m_LocalHashes[Tick] = Hash;
        m_LastHashTick = Tick;
        m_LastHash = Hash;
        m_LastHashedSnapshot = Snap->Data;
        if (DumpsTick(Tick))
        {
            Log("dump,%llu,%016llX,,,state written for comparing (PJ64_NETPLAY_DUMP_TICKS)", (unsigned long long)Tick, (unsigned long long)Hash);
            m_Machine.DumpDesync(Tick, Snap->Data);
        }
    }
}

void CNetplayLoop::CompareHashes()
{
    for (size_t p = 0; p < m_Peers.size() && !m_Ended; p++)
    {
        if (m_Peers[p].Dropped)
        {
            continue;
        }
        std::map<uint64_t, uint64_t> & RemoteHashes = m_Peers[p].Hashes;
        for (std::map<uint64_t, uint64_t>::iterator Remote = RemoteHashes.begin(); Remote != RemoteHashes.end();)
        {
            std::map<uint64_t, uint64_t>::iterator Local = m_LocalHashes.find(Remote->first);
            if (Local == m_LocalHashes.end())
            {
                ++Remote;
                continue;
            }
            if (Local->second != Remote->second)
            {
                uint64_t Tick = Remote->first;
                Log("desync,%llu,%016llX,%016llX,%d,local / remote hash / remote port", (unsigned long long)Tick, (unsigned long long)Local->second, (unsigned long long)Remote->second,
                    m_Session->PeerPort(p));
                if (Tick == m_LastHashTick && !m_LastHashedSnapshot.empty())
                {
                    m_Machine.DumpDesync(Tick, m_LastHashedSnapshot);
                }
                if (m_Session->Players() > 2)
                {
                    EndSession(Format("Netplay ended: this game and %s's went out of sync (desync). Details are in the netplay log.", m_Session->PlayerName(m_Session->PeerPort(p)).c_str()),
                               "the games went out of sync (desync)");
                }
                else
                {
                    EndSession("Netplay ended: the two games went out of sync (desync). Details are in the netplay log.",
                               "the games went out of sync (desync)");
                }
                return;
            }
            Log("hash-ok,%llu,%016llX,%d,,remote port", (unsigned long long)Remote->first, (unsigned long long)Remote->second, m_Session->PeerPort(p));
            m_HashesMatched += 1;
            m_Peers[p].MatchedTick = (std::max)(m_Peers[p].MatchedTick, Remote->first);
            RemoteHashes.erase(Remote++);
        }
        // Forget hashes too old to ever be matched
        while (RemoteHashes.size() > 16)
        {
            RemoteHashes.erase(RemoteHashes.begin());
        }
    }
    while (m_LocalHashes.size() > 16)
    {
        m_LocalHashes.erase(m_LocalHashes.begin());
    }
}

void CNetplayLoop::ShowStatus()
{
    // Nothing on screen while playing (fullscreen shows status text over the
    // game); ping, delay and rollbacks go to the netplay log. Only a
    // "waiting for..." message is cleared once play goes on.
    m_RollbacksThisSecond = 0;
    if (m_WaitShown && CNetplayLink::NowUs() >= m_NoticeUntilUs)
    {
        m_WaitShown = false;
        m_Machine.ShowStatus("");
    }
}
