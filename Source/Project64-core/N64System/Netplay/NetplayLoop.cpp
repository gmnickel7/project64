#include "stdafx.h"

#include "NetplayLoop.h"
#include <algorithm>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <thread>

namespace
{
const double StallLimitMs = 7000;      // Slippi drops a peer after 7 s of stall
const double BootStallLimitMs = 60000; // both games loading and booting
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
    m_Inputs(Session->IsHost() ? 0 : 1, Session->InputDelay()),
    m_Ended(false),
    m_Unpaced(false),
    m_Tick(0),
    m_LiveTick(0),
    m_SkipDraw(false),
    m_Ring(SnapshotSlots),
    m_LastSnapshotTick(0),
    m_PeerAck(0),
    m_HeardInputs(false),
    m_LastSendUs(0),
    m_PeriodUs(1000000.0 / 60.0),
    m_NextDeadlineUs(0),
    m_SlowdownUs(0),
    m_SyncStallTicks(0),
    m_StartedTick(0),
    m_StartedTickUs(0),
    m_SampleCount(0),
    m_LastAdvantage(0),
    m_NextHashTick(CNetplaySession::HashIntervalTicks),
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
    memset(m_AdvantageSamples, 0, sizeof(m_AdvantageSamples));
    m_Session->Link().SetTimeoutMs(BootStallLimitMs);
    Log("start,0,%u,%u,%u,%s vs %s", m_Session->InputDelay(), m_Session->Seed(), (unsigned)CNetplaySession::MaxRollbackTicks,
        m_Session->IsHost() ? "host" : "joiner", m_Session->PeerNickname().c_str());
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

void CNetplayLoop::EndSession(const std::string & Message)
{
    if (m_Ended)
    {
        return;
    }
    m_Ended = true;
    Log("ended,%llu,%llu,%llu,%llu,%s", (unsigned long long)m_LiveTick, (unsigned long long)m_Rollbacks, (unsigned long long)m_RollbackTicks,
        (unsigned long long)m_Stalls, Message.c_str());
    LogLag();
    m_Session->Leave("the game ended");
    m_Machine.SessionEnded(Message);
}

// ---------------------------------------------------------------------------
// Network
// ---------------------------------------------------------------------------

void CNetplayLoop::Receive()
{
    NetplayInputPacket Packet;
    while (!m_Ended && m_Session->ReceiveInputPacket(Packet))
    {
        if (!m_HeardInputs)
        {
            m_HeardInputs = true;
            m_Session->Link().SetTimeoutMs(StallLimitMs);
            Log("connected,%llu,,,,first input packet", (unsigned long long)m_LiveTick);
        }
        for (size_t i = 0; i < Packet.Inputs.size(); i++)
        {
            if (!m_Inputs.AddRemoteInput(Packet.FirstTick + i, Packet.Inputs[i]))
            {
                EndSession("Netplay ended: the other player sent two different inputs for one moment.");
                return;
            }
        }
        if (Packet.AckTick > m_PeerAck)
        {
            m_PeerAck = Packet.AckTick;
        }
        if (Packet.HashTick != 0)
        {
            m_RemoteHashes[Packet.HashTick] = Packet.Hash;
        }
        TimeSyncSample(Packet);
    }
    if (!m_Ended && m_Session->Link().GetState() == CNetplayLink::State_Closed)
    {
        EndSession("Netplay ended. " + m_Session->Link().CloseReason());
    }
}

void CNetplayLoop::SendInputs()
{
    NetplayInputPacket Packet;
    uint64_t Latest = m_Inputs.LocalLatest();
    uint64_t First = m_PeerAck + 1;
    if (Latest >= 120 && First < Latest - 119)
    {
        First = Latest - 119; // the peer is far behind; it stalls until it catches up
    }
    Packet.FirstTick = First;
    for (uint64_t Tick = First; Tick <= Latest; Tick++)
    {
        uint32_t Buttons = 0;
        m_Inputs.LocalInput(Tick, Buttons);
        Packet.Inputs.push_back(Buttons);
    }
    Packet.AckTick = m_Inputs.RemoteConfirmed();
    Packet.LiveTick = m_LiveTick;
    Packet.SentUs = CNetplayLink::NowUs();
    Packet.PositionMilli = (uint64_t)(Position(Packet.SentUs) * 1000.0);
    Packet.HashTick = m_LastHashTick;
    Packet.Hash = m_LastHash;
    m_Session->SendInputPacket(Packet);
    m_LastSendUs = Packet.SentUs;
}

bool CNetplayLoop::WaitForRemote()
{
    if (m_Tick <= m_Inputs.RemoteConfirmed() + CNetplaySession::MaxRollbackTicks)
    {
        return true;
    }
    m_Stalls += 1;
    double StartUs = CNetplayLink::NowUs();
    bool Shown = false;
    while (m_Tick > m_Inputs.RemoteConfirmed() + CNetplaySession::MaxRollbackTicks)
    {
        if (m_Ended || m_Machine.StopRequested())
        {
            return false;
        }
        m_Session->Link().WaitForMessage(2);
        Receive();
        double Now = CNetplayLink::NowUs();
        if (Now - m_LastSendUs >= ResendWhileStalledUs)
        {
            SendInputs();
        }
        double WaitedMs = (Now - StartUs) / 1000.0;
        if (!Shown && WaitedMs > 1000)
        {
            Shown = true;
            m_WaitShown = true;
            const char * Who = m_Session->PeerNickname().c_str();
            m_Machine.ShowStatus(m_HeardInputs ? Format("Netplay: waiting for %s...", Who) : Format("Netplay: waiting for %s's game to start...", Who));
        }
        if (WaitedMs > (m_HeardInputs ? StallLimitMs : BootStallLimitMs))
        {
            EndSession(Format("Netplay ended: nothing heard from %s for %d seconds.", m_Session->PeerNickname().c_str(), (int)(WaitedMs / 1000)));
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
            m_Session->Link().WaitForMessage(1);
            Receive();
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

void CNetplayLoop::TimeSyncSample(const NetplayInputPacket & Packet)
{
    if (m_StartedTick == 0 || Packet.PositionMilli == 0)
    {
        return;
    }
    // Where each of us is right now, in ticks. The packet left the other side
    // half a round trip ago (guess: the same lag both ways).
    double Now = CNetplayLink::NowUs();
    double OurPos = Position(Now);
    double TheirPos = Packet.PositionMilli / 1000.0 + (m_Session->Link().RttMs() * 500.0) / m_PeriodUs;
    m_AdvantageSamples[m_SampleCount % TimeSamples] = OurPos - TheirPos;
    m_SampleCount += 1;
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
    if (m_SampleCount < TimeSamples / 2)
    {
        return;
    }
    // Middle third of the sorted samples, as Slippi does, to ignore jitter
    uint32_t Count = m_SampleCount < (uint32_t)TimeSamples ? m_SampleCount : (uint32_t)TimeSamples;
    double Sorted[TimeSamples];
    memcpy(Sorted, m_AdvantageSamples, sizeof(double) * Count);
    std::sort(Sorted, Sorted + Count);
    double Sum = 0;
    uint32_t Used = 0;
    for (uint32_t i = Count / 3; i < Count - Count / 3; i++)
    {
        Sum += Sorted[i];
        Used += 1;
    }
    double AheadTicks = Used > 0 ? Sum / Used : 0;
    double AheadUs = AheadTicks * m_PeriodUs;
    m_LastAdvantage = AheadTicks;

    m_SlowdownUs = 0;
    if (m_LiveTick < FastSyncTicks)
    {
        if (AheadUs > 10000)
        {
            m_SyncStallTicks = (uint32_t)(std::min)(5.0, (std::max)(1.0, AheadTicks));
        }
    }
    else if (AheadUs > 2 * m_PeriodUs + 10000)
    {
        m_SyncStallTicks = 1;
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
        Log("timesync,%llu,%.2f,%u,%.0f,ticks ahead / stall ticks / slowdown us", (unsigned long long)m_LiveTick, AheadTicks, m_SyncStallTicks, m_SlowdownUs);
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
    if ((Tick % CNetplaySession::HashIntervalTicks) == 0 || Tick < 3)
    {
        return true;
    }
    // A correction can only be for a tick after the newest confirmed remote
    // input, so a rollback never has to start before that tick. Re-run ticks
    // older than it (most of a rollback) don't need a snapshot; the
    // confirmed tick itself always gets one.
    uint64_t Confirmed = m_Inputs.RemoteConfirmed();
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
    // to the next tick: a replay, or the live tick again (already shown)
    return m_Tick + 1 <= m_LiveTick;
}

void CNetplayLoop::OnFrameShown(bool BeforeTickStart)
{
    // The frame is the work of the newest tick the machine finished; that
    // tick used the controller reading taken input-delay ticks before it
    uint64_t FrameTick = BeforeTickStart ? m_LiveTick : (m_LiveTick > 0 ? m_LiveTick - 1 : 0);
    if (m_Unpaced || m_Ended || FrameTick <= m_Inputs.InputDelay())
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
    if (m_ShowMode != Show_Steady || m_Unpaced || m_Ended || m_StartedTick != m_LiveTick)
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
            m_Session->Link().WaitForMessage(1);
            Receive();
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

    m_Machine.PrepareLiveTick();
    Pace();
    Receive();
    if (!WaitForRemote())
    {
        m_Inputs.InputsForTick(m_Tick, Buttons);
        return;
    }
    m_StartedTick = m_LiveTick;
    m_StartedTickUs = CNetplayLink::NowUs();

    // Read the controller after waiting, so the input is as fresh as it can be
    uint32_t Pad = m_Machine.ReadLocalController();
    if (m_TapHold)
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

    if ((m_LiveTick % TimeSyncInterval) == 0)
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
            From = Tick;
            break;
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
        if (Target == nullptr || Target->Tick + CNetplaySession::MaxRollbackTicks + 4 < From)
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
        m_NextHashTick += CNetplaySession::HashIntervalTicks;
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
    }
}

void CNetplayLoop::CompareHashes()
{
    for (std::map<uint64_t, uint64_t>::iterator Remote = m_RemoteHashes.begin(); Remote != m_RemoteHashes.end();)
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
            Log("desync,%llu,%016llX,%016llX,,local / remote hash", (unsigned long long)Tick, (unsigned long long)Local->second, (unsigned long long)Remote->second);
            if (Tick == m_LastHashTick && !m_LastHashedSnapshot.empty())
            {
                m_Machine.DumpDesync(Tick, m_LastHashedSnapshot);
            }
            EndSession("Netplay ended: the two games went out of sync (desync). Details are in the netplay log.");
            return;
        }
        Log("hash-ok,%llu,%016llX,,,", (unsigned long long)Remote->first, (unsigned long long)Remote->second);
        m_HashesMatched += 1;
        m_LocalHashes.erase(Local);
        m_RemoteHashes.erase(Remote++);
    }
    // Forget hashes too old to ever be matched
    while (m_LocalHashes.size() > 16)
    {
        m_LocalHashes.erase(m_LocalHashes.begin());
    }
    while (m_RemoteHashes.size() > 16)
    {
        m_RemoteHashes.erase(m_RemoteHashes.begin());
    }
}

void CNetplayLoop::ShowStatus()
{
    // Nothing on screen while playing (fullscreen shows status text over the
    // game); ping, delay and rollbacks go to the netplay log. Only a
    // "waiting for..." message is cleared once play goes on.
    m_RollbacksThisSecond = 0;
    if (m_WaitShown)
    {
        m_WaitShown = false;
        m_Machine.ShowStatus("");
    }
}
