// Netplay tests: input bookkeeping, the UDP link, the lobby and save
// messages, and whole rollback sessions between two fake machines over
// localhost with simulated lag, jitter and packet loss.
//
// The fake machine works like Project64 does around the rollback hooks: the
// controller words are latched at the VI refresh (OnTickStart), the snapshot
// is taken at the safe point after it (OnTickEnd), and the frame's work runs
// after that using the latched words. If both machines end with the same
// history for every tick both have confirmed, rollback, prediction and the
// network code agree.
#include "NetplayDtls.h"
#include "NetplayInputs.h"
#include "NetplayLoop.h"
#include "NetplayMatch.h"
#include "NetplayRamPatch.h"
#include "NetplaySave.h"
#include "NetplaySession.h"
#include "NetplayWire.h"
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <deque>
#include <map>
#include <math.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

static int g_Failures = 0;

#define CHECK(Condition)                                            \
    do                                                              \
    {                                                               \
        if (!(Condition))                                           \
        {                                                           \
            printf("  FAILED line %d: %s\n", __LINE__, #Condition); \
            g_Failures++;                                           \
        }                                                           \
    } while (0)

// ---------------------------------------------------------------------------
// CNetplayInputs
// ---------------------------------------------------------------------------

static void TestInputs()
{
    printf("Inputs: delay, prediction, rollback point\n");
    CNetplayInputs Host(0, 2);
    uint32_t b[4];

    // Ticks 1 and 2 are blank on both sides
    CHECK(Host.LocalLatest() == 2);
    CHECK(Host.RemoteConfirmed() == 2);
    Host.InputsForTick(1, b);
    CHECK(b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0);

    // Local input on tick 1 is used on tick 3
    CHECK(Host.AddLocalInput(1, 0x8000) == 3);
    Host.InputsForTick(3, b);
    CHECK(b[0] == 0x8000);
    CHECK(b[1] == 0); // predicted: repeat the last remote input (blank)

    // Remote input for tick 3 matches the prediction: nothing to redo
    Host.AddRemoteInput(3, 0);
    CHECK(Host.TakeRollbackTick() == 0);
    CHECK(Host.RemoteConfirmed() == 3);

    // Tick 4 and 5 run predicted; the real input for 4 differs
    Host.AddLocalInput(2, 0);
    Host.AddLocalInput(3, 0);
    Host.InputsForTick(4, b);
    Host.InputsForTick(5, b);
    Host.AddRemoteInput(5, 0x1234); // out of order first
    CHECK(Host.RemoteConfirmed() == 3);
    Host.AddRemoteInput(4, 0x1234);
    CHECK(Host.RemoteConfirmed() == 5);
    CHECK(Host.TakeRollbackTick() == 4);
    CHECK(Host.TakeRollbackTick() == 0);

    // Re-running tick 4 now uses the real input
    Host.InputsForTick(4, b);
    CHECK(b[1] == 0x1234);
    // Tick 6 is predicted from the newest remote input
    Host.InputsForTick(6, b);
    CHECK(b[1] == 0x1234);

    // A contradicting duplicate is reported
    CHECK(Host.AddRemoteInput(4, 0x1234));
    CHECK(!Host.AddRemoteInput(4, 0x9999));

    // Joiner: local input goes to port 2
    CNetplayInputs Joiner(1, 0);
    CHECK(Joiner.LocalLatest() == 2);
    Joiner.AddLocalInput(1, 0x55); // warm-up tick: blank
    Joiner.AddLocalInput(2, 0x55);
    Joiner.AddLocalInput(3, 0x66);
    Joiner.InputsForTick(3, b);
    CHECK(b[1] == 0x66 && b[0] == 0);
}

// ---------------------------------------------------------------------------
// Wire format
// ---------------------------------------------------------------------------

static void TestTapHold()
{
    printf("Tap hold: a press shorter than the game's gap between controller reads still reaches it\n");
    // The game reads every other tick (even ticks here): a one-tick tap on
    // an odd tick would be missed. Held to two readings, every tap is seen.
    for (int Phase = 0; Phase < 2; Phase++)
    {
        uint8_t Held[16] = {0};
        uint64_t Added = 0;
        int Taps = 0, Seen = 0;
        bool SeenThis = false;
        for (int Tick = 0; Tick < 400; Tick++)
        {
            bool Tap = (Tick % 7) == 3; // pressed for this one reading
            uint32_t Pad = CNetplayLoop::HoldShortTaps(Tap ? 0x80u : 0u, 2, Held, Added);
            if (Tap)
            {
                Taps += 1;
                SeenThis = false;
            }
            if ((Tick % 2) == Phase && (Pad & 0x80) != 0 && !SeenThis)
            {
                SeenThis = true;
                Seen += 1;
            }
        }
        CHECK(Taps > 50 && Seen == Taps);
    }
    // A press that is long enough is left alone, and so is the stick
    uint8_t Held[16] = {0};
    uint64_t Added = 0;
    CHECK(CNetplayLoop::HoldShortTaps(0x12340080u, 2, Held, Added) == 0x12340080u);
    CHECK(CNetplayLoop::HoldShortTaps(0x56780080u, 2, Held, Added) == 0x56780080u);
    CHECK(CNetplayLoop::HoldShortTaps(0x00000000u, 2, Held, Added) == 0 && Added == 0);
    // With a read on every tick nothing is ever added
    CHECK(CNetplayLoop::HoldShortTaps(0x80u, 1, Held, Added) == 0x80u);
    CHECK(CNetplayLoop::HoldShortTaps(0, 1, Held, Added) == 0 && Added == 0);
    // Three ticks between reads: a one-tick tap is held for three
    CHECK(CNetplayLoop::HoldShortTaps(0x10u, 3, Held, Added) == 0x10u);
    CHECK(CNetplayLoop::HoldShortTaps(0, 3, Held, Added) == 0x10u);
    CHECK(CNetplayLoop::HoldShortTaps(0, 3, Held, Added) == 0x10u);
    CHECK(CNetplayLoop::HoldShortTaps(0, 3, Held, Added) == 0 && Added == 2);
}

static void TestWire()
{
    printf("Wire: input packets and player info round trip\n");
    {
        // A length near the top of size_t must not wrap around the bounds check
        const uint8_t Small[4] = {3, 'a', 'b', 'c'};
        CNetReader r(Small, sizeof(Small));
        uint8_t Out[4];
        CHECK(!r.Bytes(Out, (size_t)-2) && r.Bad());
        CNetReader s(Small, 3);
        CHECK(s.Str().empty() && s.Bad()); // says 3 bytes, has 2
    }
    NetplayInputPacket In;
    NetplayPortInputs Run;
    Run.Port = 1;
    Run.FirstTick = 1234567890123ULL;
    for (uint32_t i = 0; i < 10; i++)
    {
        Run.Inputs.push_back(0x01020304u * i);
    }
    In.Ports.push_back(Run);
    Run.Port = 3;
    Run.FirstTick = 77;
    Run.Inputs.assign(3, 0xABCD);
    In.Ports.push_back(Run);
    In.AckTick[0] = 42;
    In.AckTick[2] = 41;
    In.LiveTick = 99;
    In.PositionMilli = 98500;
    In.SentUs = 5555;
    In.HashTick = 90;
    In.Hash = 0xDEADBEEFCAFEF00DULL;
    std::vector<uint8_t> Data;
    CNetplaySession::EncodeInputPacket(In, Data);
    NetplayInputPacket Out;
    CHECK(CNetplaySession::DecodeInputPacket(Data, Out));
    CHECK(Out.Ports.size() == 2 && Out.Ports[0].Port == 1 && Out.Ports[0].FirstTick == In.Ports[0].FirstTick && Out.Ports[0].Inputs == In.Ports[0].Inputs);
    CHECK(Out.Ports[1].Port == 3 && Out.Ports[1].FirstTick == 77 && Out.Ports[1].Inputs == In.Ports[1].Inputs);
    CHECK(Out.AckTick[0] == 42 && Out.AckTick[1] == 0 && Out.AckTick[2] == 41 && Out.AckTick[3] == 0 && Out.LiveTick == 99 && Out.PositionMilli == 98500);
    CHECK(Out.HashTick == 90 && Out.Hash == In.Hash);
    Data.resize(Data.size() - 3);
    CHECK(!CNetplaySession::DecodeInputPacket(Data, Out));
    NetplayInputPacket Big;
    for (int Port = 0; Port < 3; Port++)
    {
        NetplayPortInputs Many;
        Many.Port = Port;
        Many.FirstTick = 1;
        Many.Inputs.assign(200, 0x12345678);
        Big.Ports.push_back(Many);
    }
    for (int Port = 0; Port < 4; Port++)
    {
        Big.AckTick[Port] = 1000;
    }
    CNetplaySession::EncodeInputPacket(Big, Data);
    CHECK(Data.size() <= (size_t)CNetplayLink::MaxPayload);
    CHECK(CNetplaySession::DecodeInputPacket(Data, Out) && Out.Ports.size() == 3 && Out.Ports[2].Inputs.size() == 80);

    NetplayPeerInfo Info;
    Info.Nickname = "Player64";
    Info.EmulatorVersion = "4.0.0";
    Info.GfxPlugin = "GFX\\GLideN64\\GLideN64.dll";
    Info.RomName = "Pokemon Stadium 2 (U)";
    Info.RomCrc1 = 0x03571182;
    Info.RomCrc2 = 0x892FD06D;
    NetplaySetting Setting;
    Setting.Key = "CounterFactor";
    Setting.Label = "Counter factor";
    Setting.Value = "2";
    Setting.Raw = 2;
    Info.Settings.push_back(Setting);
    Setting.Key = "RDRAMSize";
    Setting.Value = "8 MB";
    Setting.Raw = 0x800000;
    Info.Settings.push_back(Setting);
    CNetplaySession::EncodeInfo(Info, Data);
    NetplayPeerInfo Back;
    CHECK(CNetplaySession::DecodeInfo(Data, Back));
    CHECK(Back.Nickname == Info.Nickname && Back.GfxPlugin == Info.GfxPlugin && Back.RomCrc2 == Info.RomCrc2);
    CHECK(Back.Settings.size() == 2 && Back.Settings[0].Value == "2");
    // The stored values travel too (a joiner who accepts the host's settings
    // applies these), and a message without them still reads
    CHECK(Back.Settings[0].HasRaw && Back.Settings[0].Raw == 2 && Back.Settings[1].HasRaw && Back.Settings[1].Raw == 0x800000);
    Data.resize(Data.size() - 8);
    CHECK(CNetplaySession::DecodeInfo(Data, Back) && Back.Settings.size() == 2 && !Back.Settings[1].HasRaw && Back.Settings[1].Value == "8 MB");

    uint8_t Bytes[1000];
    for (int i = 0; i < 1000; i++)
    {
        Bytes[i] = (uint8_t)(i * 7);
    }
    uint64_t h1 = CNetplaySession::HashBytes(Bytes, sizeof(Bytes));
    Bytes[517] ^= 1;
    CHECK(h1 != CNetplaySession::HashBytes(Bytes, sizeof(Bytes)));
}

// ---------------------------------------------------------------------------
// Encryption (DTLS 1.2) on its own, with packets passed by hand
// ---------------------------------------------------------------------------

static void TestHints()
{
    printf("Inputs: hints heard straight from another joiner\n");
    // Joiner on port 1 of 3; port 2 is the other joiner
    CNetplayInputs In(1, 2, 3);
    uint32_t b[4];
    // Tick 5 runs on a guess (blank); the hint says 0x10: roll back to 5
    In.InputsForTick(5, b);
    CHECK(b[2] == 0);
    In.AddHint(2, 5, 0x10);
    CHECK(In.PendingRollbackTick() == 5);
    In.TakeRollbackTick();
    // The replay uses the hint, and later ticks repeat it
    In.InputsForTick(5, b);
    CHECK(b[2] == 0x10);
    In.InputsForTick(6, b);
    CHECK(b[2] == 0x10);
    // A hint doesn't confirm
    CHECK(In.RemoteConfirmed(2) == 2);
    CHECK(In.HintedThrough(2) == 2); // ticks 3 and 4 not heard yet
    In.AddHint(2, 3, 0);
    In.AddHint(2, 4, 0);
    CHECK(In.HintedThrough(2) == 5);
    // The host's copy agrees: no second rollback
    In.AddRemoteInput(2, 3, 0);
    In.AddRemoteInput(2, 4, 0);
    In.AddRemoteInput(2, 5, 0x10);
    CHECK(In.PendingRollbackTick() == 0);
    CHECK(In.RemoteConfirmed(2) == 5);
    // A hint the host's copy contradicts (a dropped player's blanks): the
    // host's copy wins and rolls back
    In.AddHint(2, 6, 0x10);
    In.AddRemoteInput(2, 6, 0);
    CHECK(In.PendingRollbackTick() == 6);
    In.TakeRollbackTick();
    In.InputsForTick(6, b);
    CHECK(b[2] == 0);
    // Hints for confirmed ticks are ignored
    In.AddHint(2, 6, 0x20);
    In.InputsForTick(6, b);
    CHECK(b[2] == 0 && In.PendingRollbackTick() == 0);

    // Sealed direct packets: open with the right key only, never tampered
    uint8_t Key[32], Other[32];
    for (int i = 0; i < 32; i++)
    {
        Key[i] = (uint8_t)i;
        Other[i] = (uint8_t)(i + 1);
    }
    std::vector<uint8_t> Plain(40, 0x5A), Packet, Out;
    CNetplayDtls::SealMesh(Key, 1, 2, 7, Plain, Packet);
    int From = 0, To = 0;
    uint64_t Seq = 0;
    CHECK(CNetplayDtls::MeshHeader(Packet.data(), Packet.size(), From, To, Seq) && From == 1 && To == 2 && Seq == 7);
    CHECK(CNetplayDtls::OpenMesh(Key, Packet.data(), Packet.size(), Out) && Out == Plain);
    CHECK(!CNetplayDtls::OpenMesh(Other, Packet.data(), Packet.size(), Out));
    Packet[20] ^= 1;
    CHECK(!CNetplayDtls::OpenMesh(Key, Packet.data(), Packet.size(), Out));
    Packet[20] ^= 1;
    Packet[1] = 3; // a forged sender
    CHECK(!CNetplayDtls::OpenMesh(Key, Packet.data(), Packet.size(), Out));
}

static void TestDtls()
{
    printf("DTLS: handshake with a lost packet, tampered and replayed packets\n");
    typedef std::deque<std::vector<uint8_t>> QUEUE;
    QUEUE ToServer, ToClient;
    CNetplayDtls Server, Client;
    std::string Error;
    CNetplayDtls::SENDER ServerSend = [&](const uint8_t * Data, size_t Size) { ToClient.push_back(std::vector<uint8_t>(Data, Data + Size)); };
    CHECK(Server.Start(CNetplayDtls::Role_Server, ServerSend, Error));
    CNetplayDtls::SENDER ClientSend = [&](const uint8_t * Data, size_t Size) { ToServer.push_back(std::vector<uint8_t>(Data, Data + Size)); };
    CHECK(Client.Start(CNetplayDtls::Role_Client, ClientSend, Error));
    std::vector<std::vector<uint8_t>> Plain;
    int Sent = 0;
    double End = CNetplayLink::NowUs() + 5000000;
    while (!(Server.Ready() && Client.Ready()) && !Server.Failed() && !Client.Failed() && CNetplayLink::NowUs() < End)
    {
        while (!ToServer.empty())
        {
            std::vector<uint8_t> Packet = ToServer.front();
            ToServer.pop_front();
            CHECK(CNetplayDtls::IsDtlsRecord(Packet.data(), Packet.size()));
            if (Sent++ == 1)
            {
                continue; // lost: DTLS must send it again
            }
            Server.Feed(Packet.data(), Packet.size(), Plain);
        }
        while (!ToClient.empty())
        {
            std::vector<uint8_t> Packet = ToClient.front();
            ToClient.pop_front();
            Client.Feed(Packet.data(), Packet.size(), Plain);
        }
        Server.Poll();
        Client.Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(Server.Ready() && Client.Ready());
    if (!Server.Ready() || !Client.Ready())
    {
        printf("  %s / %s\n", Server.Error().c_str(), Client.Error().c_str());
        return;
    }
    CHECK(Plain.empty());
    CHECK(Server.SecurityCode() == Client.SecurityCode() && Server.SecurityCode().size() == 14);
    CHECK(Server.PeerFingerprint() == Client.LocalFingerprint() && Client.PeerFingerprint() == Server.LocalFingerprint());
    CHECK(Server.LocalFingerprint() != Client.LocalFingerprint());
    printf("  %s, security code %s\n", Client.CipherSuite().c_str(), Client.SecurityCode().c_str());

    // Mbed TLS 3.6.8 can resend the client's last handshake flight after the
    // client is done; the server takes it without passing anything on
    while (!ToServer.empty())
    {
        Server.Feed(ToServer.front().data(), ToServer.front().size(), Plain);
        ToServer.pop_front();
    }
    CHECK(Plain.empty() && Server.Ready() && !Server.Failed());

    const uint8_t Message[] = {6, 1, 2, 3, 4, 0x80, 0x40};
    CHECK(Client.Send(Message, sizeof(Message)));
    CHECK(ToServer.size() == 1);
    std::vector<uint8_t> Packet = ToServer.front();
    ToServer.clear();
    CHECK(std::search(Packet.begin(), Packet.end(), Message, Message + sizeof(Message)) == Packet.end()); // not readable on the wire
    std::vector<uint8_t> Tampered = Packet;
    Tampered[Tampered.size() - 3] ^= 1;
    Server.Feed(Tampered.data(), Tampered.size(), Plain);
    CHECK(Plain.empty() && !Server.Failed());
    Server.Feed(Packet.data(), Packet.size(), Plain);
    Server.Feed(Packet.data(), Packet.size(), Plain); // replayed
    CHECK(Plain.size() == 1 && Plain[0] == std::vector<uint8_t>(Message, Message + sizeof(Message)));

    // A third party with its own handshake cannot talk to the server
    CNetplayDtls Stranger;
    QUEUE FromStranger;
    CNetplayDtls::SENDER StrangerSend = [&](const uint8_t * Data, size_t Size) { FromStranger.push_back(std::vector<uint8_t>(Data, Data + Size)); };
    CHECK(Stranger.Start(CNetplayDtls::Role_Client, StrangerSend, Error));
    Plain.clear();
    while (!FromStranger.empty())
    {
        Server.Feed(FromStranger.front().data(), FromStranger.front().size(), Plain);
        FromStranger.pop_front();
    }
    CHECK(Plain.empty() && Server.Ready());
}

// ---------------------------------------------------------------------------
// Lobby over localhost
// ---------------------------------------------------------------------------

static bool WaitEvent(CNetplaySession & Session, CNetplaySession::EventKind Kind, CNetplaySession::Event & Out, int TimeoutMs = 5000)
{
    double End = CNetplayLink::NowUs() + TimeoutMs * 1000.0;
    while (CNetplayLink::NowUs() < End)
    {
        while (Session.PollEvent(Out))
        {
            if (Out.Kind == Kind)
            {
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

struct SessionPair
{
    std::shared_ptr<CNetplaySession> Host;
    std::shared_ptr<CNetplaySession> Joiner;
};

static bool Connect(SessionPair & Pair, uint32_t Delay, double LagMs, double JitterMs, double LossPercent)
{
    Pair.Host.reset(new CNetplaySession(CNetplaySession::Role_Host));
    Pair.Joiner.reset(new CNetplaySession(CNetplaySession::Role_Joiner));
    if (!Pair.Host->Host(0))
    {
        printf("  host could not listen: %s\n", Pair.Host->Link().CloseReason().c_str());
        return false;
    }
    Pair.Host->Link().SetSimulation(LagMs, JitterMs, LossPercent);
    Pair.Joiner->Link().SetSimulation(LagMs, JitterMs, LossPercent);
    NetAddress Address;
    if (!NetParseAddress("127.0.0.1", Pair.Host->Link().LocalPort(), Address) || !Pair.Joiner->Join(Address))
    {
        return false;
    }
    CNetplaySession::Event e;
    if (!WaitEvent(*Pair.Joiner, CNetplaySession::Ev_Connected, e) || !WaitEvent(*Pair.Host, CNetplaySession::Ev_Connected, e))
    {
        printf("  did not connect\n");
        return false;
    }
    NetplayPeerInfo HostInfo, JoinerInfo;
    HostInfo.Nickname = "HostPlayer";
    JoinerInfo.Nickname = "JoinPlayer";
    Pair.Host->SendInfo(HostInfo);
    Pair.Joiner->SendInfo(JoinerInfo);
    if (!WaitEvent(*Pair.Host, CNetplaySession::Ev_PeerInfo, e) || e.Info.Nickname != "JoinPlayer")
    {
        return false;
    }
    if (!WaitEvent(*Pair.Joiner, CNetplaySession::Ev_PeerInfo, e) || e.Info.Nickname != "HostPlayer")
    {
        return false;
    }
    Pair.Joiner->SendReady(true);
    if (!WaitEvent(*Pair.Host, CNetplaySession::Ev_PeerReady, e) || !e.Flag)
    {
        return false;
    }
    Pair.Host->SendStart(Delay);
    if (!WaitEvent(*Pair.Joiner, CNetplaySession::Ev_Start, e) || e.Seed != Pair.Host->Seed() || e.Value != Delay)
    {
        return false;
    }
    return Pair.Joiner->Started() && Pair.Host->Started();
}

static void TestLinkAndLobby()
{
    printf("Link: connect, lobby messages, and a 128 KB save with 10%% loss\n");
    SessionPair Pair;
    CHECK(Connect(Pair, 2, 5, 5, 10));
    if (!Pair.Host || !Pair.Joiner->Started())
    {
        return;
    }
    std::string Code = Pair.Host->SlotLink(1)->SecurityCode();
    CHECK(Code.size() == 14 && Code == Pair.Joiner->Link().SecurityCode());
    CHECK(!Pair.Joiner->Link().CipherSuite().empty());
    // A 128 KB save, as Stadium 2's FlashRAM
    std::vector<uint8_t> Save(0x20000);
    for (size_t i = 0; i < Save.size(); i++)
    {
        Save[i] = (uint8_t)(i * 31 + (i >> 9));
    }
    Pair.Host->SendSave(Save);
    std::vector<uint8_t> Got;
    std::string Error;
    CHECK(Pair.Joiner->ReceiveSave(Got, 20000, Error));
    CHECK(Got == Save);
    if (!Error.empty())
    {
        printf("  %s\n", Error.c_str());
    }

    // Leaving is noticed (the game is running, so the link is closed)
    Pair.Joiner->Leave("test over");
    std::string Why;
    for (int i = 0; i < 300 && !Pair.Host->PeerClosed(Why); i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(Why.find("test over") != std::string::npos);
    CNetplaySession::Event e;

    // A second joiner is turned away once the game has started
    SessionPair Full;
    CHECK(Connect(Full, 2, 0, 0, 0));
    CNetplaySession Third(CNetplaySession::Role_Joiner);
    NetAddress Address;
    NetParseAddress("127.0.0.1", Full.Host->Link().LocalPort(), Address);
    Third.Join(Address);
    CHECK(WaitEvent(Third, CNetplaySession::Ev_Closed, e));
    CHECK(e.Text.find("full") != std::string::npos);

    // A host that takes one joiner only turns the second away in the lobby
    CNetplaySession Small(CNetplaySession::Role_Host);
    Small.SetMaxJoiners(1);
    CHECK(Small.Host(0));
    NetParseAddress("127.0.0.1", Small.Link().LocalPort(), Address);
    CNetplaySession First(CNetplaySession::Role_Joiner), Second(CNetplaySession::Role_Joiner);
    First.Join(Address);
    CHECK(WaitEvent(First, CNetplaySession::Ev_Connected, e));
    CHECK(WaitEvent(Small, CNetplaySession::Ev_Connected, e) && e.Slot == 1);
    Second.Join(Address);
    CHECK(WaitEvent(Second, CNetplaySession::Ev_Closed, e));
    CHECK(e.Text.find("full") != std::string::npos);
    // In the lobby, a joiner leaving frees the slot and the host stays
    First.Leave("changed my mind");
    CHECK(WaitEvent(Small, CNetplaySession::Ev_PeerLeft, e) && e.Slot == 1 && e.Text.find("changed my mind") != std::string::npos);
    CNetplaySession Again(CNetplaySession::Role_Joiner);
    Again.Join(Address);
    CHECK(WaitEvent(Again, CNetplaySession::Ev_Connected, e));
    CHECK(WaitEvent(Small, CNetplaySession::Ev_Connected, e) && e.Slot == 1);
    // The host removes a joiner: the joiner hears why, the slot opens again
    Small.Kick(1, "The host removed you from the lobby.");
    CHECK(WaitEvent(Again, CNetplaySession::Ev_Closed, e) && e.Text.find("The host removed you from the lobby.") != std::string::npos);
    CHECK(WaitEvent(Small, CNetplaySession::Ev_PeerLeft, e) && e.Slot == 1 && e.Text.find("removed you") != std::string::npos);
    CNetplaySession AfterKick(CNetplaySession::Role_Joiner);
    AfterKick.Join(Address);
    CHECK(WaitEvent(AfterKick, CNetplaySession::Ev_Connected, e));
    CHECK(WaitEvent(Small, CNetplaySession::Ev_Connected, e) && e.Slot == 1);

    // Nobody at the address
    CNetplaySession Nobody(CNetplaySession::Role_Joiner);
    NetParseAddress("127.0.0.1:9", 0, Address);
    Nobody.Join(Address);
    Nobody.Link().SetTimeoutMs(500);
    CHECK(WaitEvent(Nobody, CNetplaySession::Ev_Closed, e, 3000));
}

// ---------------------------------------------------------------------------
// Connect codes through the connect-code server
// ---------------------------------------------------------------------------

static std::string LoopbackAddress(uint16_t Port)
{
    return "127.0.0.1:" + std::to_string(Port);
}

// The server's limits against abuse must leave room for real players who
// share one internet address (a household, or a carrier's shared address)
static void TestServerLimits()
{
    printf("Connect-code server limits\n");
    CMatchServer Server;
    CHECK(Server.Open(0));
    NetAddress ServerAddress;
    NetParseAddress("127.0.0.1", Server.LocalPort(), ServerAddress);
    // One request, then the first answer's type and (after the version) text
    auto Ask = [&](CUdpSocket & Socket, uint8_t Type, const std::string & Code, std::string & Answer) -> int {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Type);
        w.U16(NetplayMatch::Version);
        w.Str(Code);
        if (Type != NetplayMatch::Pkt_LogRequest)
        {
            w.Str(std::string(64, 'a'));
            w.Str(std::string());
            w.U8(0);
        }
        Socket.SendTo(ServerAddress, Packet.data(), Packet.size());
        Server.Poll(50);
        uint8_t Buffer[1500];
        NetAddress From;
        int Got = Socket.Wait(200) ? Socket.RecvFrom(From, Buffer, sizeof(Buffer)) : -1;
        if (Got < 3)
        {
            return -1;
        }
        CNetReader r(Buffer, (size_t)Got);
        int Answered = r.U8();
        r.U16();
        Answer = r.Str();
        return Answered;
    };
    // More lobbies from one address than a household would open, up to the cap
    std::vector<CUdpSocket> Hosts(NetplayMatch::MaxLobbiesPerAddress + 1);
    std::vector<std::string> Codes;
    std::string Text;
    for (size_t i = 0; i < Hosts.size(); i++)
    {
        CHECK(Hosts[i].Open(0));
        int Answered = Ask(Hosts[i], NetplayMatch::Pkt_Register, std::string(), Text);
        if (i < NetplayMatch::MaxLobbiesPerAddress)
        {
            CHECK(Answered == NetplayMatch::Pkt_Registered && Text.size() == 9);
            Codes.push_back(Text);
        }
        else
        {
            CHECK(Answered == NetplayMatch::Pkt_Refused);
        }
    }
    CHECK(Server.HostCount() == NetplayMatch::MaxLobbiesPerAddress);
    // Lookups that find a lobby don't use up the wrong-guess limit: more
    // joins than that limit, all from one address, all introduced
    std::vector<CUdpSocket> Joiners(NetplayMatch::LookupsPerMinute + 10);
    int Found = 0;
    for (size_t i = 0; i < Joiners.size(); i++)
    {
        CHECK(Joiners[i].Open(0));
        Found += Ask(Joiners[i], NetplayMatch::Pkt_Lookup, Codes[i % Codes.size()], Text) == NetplayMatch::Pkt_Found ? 1 : 0;
    }
    CHECK(Found == (int)Joiners.size());
    CHECK(Server.RelayCount() == Joiners.size());
    // Relays per address are capped too: the rest of the joins are refused
    // as "full" without touching anyone else's
    std::vector<CUdpSocket> More(NetplayMatch::MaxRelaysPerAddress);
    int Full = 0;
    for (size_t i = 0; i < More.size(); i++)
    {
        CHECK(More[i].Open(0));
        (void)Ask(More[i], NetplayMatch::Pkt_Lookup, Codes[0], Text);
        Full += Text.find("full") != std::string::npos ? 1 : 0;
    }
    CHECK(Server.RelayCount() == NetplayMatch::MaxRelaysPerAddress);
    CHECK(Full == (int)(Joiners.size() + More.size()) - NetplayMatch::MaxRelaysPerAddress);
    // Wrong guesses still run out, and then even a right code is refused
    CUdpSocket Guesser;
    CHECK(Guesser.Open(0));
    int NotFound = 0;
    for (int i = 0; i < NetplayMatch::LookupsPerMinute; i++)
    {
        char Guess[16];
        snprintf(Guess, sizeof(Guess), "QQQQ-%04d", i);
        NotFound += Ask(Guesser, NetplayMatch::Pkt_Lookup, Guess, Text) == NetplayMatch::Pkt_NotFound ? 1 : 0;
    }
    CHECK(NotFound == NetplayMatch::LookupsPerMinute);
    CHECK(Ask(Guesser, NetplayMatch::Pkt_Lookup, "QQQQ-9999", Text) == NetplayMatch::Pkt_Refused && Text.find("Too many") != std::string::npos);
    CHECK(Ask(Guesser, NetplayMatch::Pkt_Lookup, Codes[0], Text) == NetplayMatch::Pkt_Refused);
    // Bug-report log requests are counted on their own
    CHECK(Ask(Guesser, NetplayMatch::Pkt_LogRequest, Codes[0], Text) == NetplayMatch::Pkt_LogLines && Text == Codes[0]);
}

static void TestConnectCode()
{
    printf("Connect code: host gets a code, joiner joins with it (directly, through the relay, with a hidden address), wrong codes and keys are refused\n");
    // Diagnostics log: addresses scrubbed, codes found
    CHECK(NetplayScrubAddresses("at 192.168.1.20:51064, 8.8.8.8 and 127.0.0.1") == "at <home network>:51064, <internet> and <this PC>");
    CHECK(NetplayScrubAddresses("version 4.0.0.6789 and 1.2.3.4.5 and v10.0.0.1") == "version 4.0.0.6789 and 1.2.3.4.5 and v10.0.0.1");
    CHECK(NetplayScrubAddresses("version Dev-4.0.0.133-acf8528") == "version Dev-4.0.0.133-acf8528");
    CHECK(NetplayScrubAddresses("(10.0.0.5)") == "(<home network>)");
    CHECK(NetplayScrubAddresses("100.70.1.2 0.0.0.1") == "<carrier NAT> <hidden>");
    std::vector<std::string> Found = NetplayMatch::FindCodes("code ABCD-1234, then WXYZ-0000, ABCD-1234 again; not XABCD-12345");
    CHECK(Found.size() == 2 && Found[0] == "WXYZ-0000" && Found[1] == "ABCD-1234");
    {
        // Always-written logs stay small: past the cap only the newest half,
        // from a whole line, is kept
        std::string Capped = "/tmp/netplay-test-capped-" + std::to_string((long)getpid()) + ".log";
        remove(Capped.c_str());
        for (int i = 0; i < 400; i++)
        {
            CHECK(NetplayAppendFile(Capped, "line " + std::to_string(i) + " xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\r\n", 4096));
        }
        FILE * File = fopen(Capped.c_str(), "rb");
        std::string Data;
        char Buffer[8192];
        size_t Got;
        while (File != nullptr && (Got = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
        {
            Data.append(Buffer, Got);
        }
        if (File != nullptr)
        {
            fclose(File);
        }
        CHECK(Data.size() <= 4096 + 64 && Data.size() > 1024);
        CHECK(Data.compare(0, 5, "line ") == 0);
        CHECK(Data.find("line 399 ") != std::string::npos);
        CHECK(Data.find("line 0 ") == std::string::npos);
        remove(Capped.c_str());
    }
    std::string LogPath = "/tmp/netplay-test-events-" + std::to_string((long)getpid()) + ".log";
    remove(LogPath.c_str());
    NetplayLogOpen(LogPath);

    CMatchServer Server;
    CHECK(Server.Open(0));
    std::atomic<bool> Stop(false);
    std::thread ServerThread([&]() {
        while (!Stop)
        {
            Server.Poll(5);
        }
    });
    NetAddress ServerAddress;
    NetParseAddress("127.0.0.1", Server.LocalPort(), ServerAddress);

    CNetplaySession Host(CNetplaySession::Role_Host);
    Host.SetMaxJoiners(1);
    CHECK(Host.HostWithCode(0, ServerAddress));
    std::string Code;
    for (int i = 0; i < 500 && Code.empty(); i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Code = Host.Link().ConnectCode();
    }
    CHECK(Code.size() == 9 && Code[4] == '-');
    printf("  code %s\n", Code.c_str());

    // A code nobody has
    CNetplaySession Lost(CNetplaySession::Role_Joiner);
    CHECK(Lost.Link().JoinWithCode(ServerAddress, Code == "ZZZZ-0000" ? "ZZZZ-0001" : "ZZZZ-0000"));
    CNetplaySession::Event e;
    CHECK(WaitEvent(Lost, CNetplaySession::Ev_Closed, e));
    CHECK(e.Text.find("No lobby") != std::string::npos);

    CNetplaySession Joiner(CNetplaySession::Role_Joiner);
    CHECK(Joiner.Link().JoinWithCode(ServerAddress, Code));
    CHECK(WaitEvent(Joiner, CNetplaySession::Ev_Connected, e));
    CHECK(WaitEvent(Host, CNetplaySession::Ev_Connected, e));
    CHECK(!Host.SlotLink(1)->SecurityCode().empty() && Host.SlotLink(1)->SecurityCode() == Joiner.Link().SecurityCode());
    // The lobby is full, so the code stops working
    for (int i = 0; i < 100 && Server.HostCount() != 0; i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(Server.HostCount() == 0);
    Joiner.Leave("test over");
    Host.Leave("test over");

    // Through the relay (as when routers block direct packets): the joiner
    // only talks to the server, which passes packets on
    setenv("PJ64_NETPLAY_FORCE_RELAY", "1", 1);
    CNetplaySession RelayJoiner(CNetplaySession::Role_Joiner);
    unsetenv("PJ64_NETPLAY_FORCE_RELAY");
    CNetplaySession RelayHost(CNetplaySession::Role_Host);
    CHECK(RelayHost.HostWithCode(0, ServerAddress));
    std::string RelayCode;
    for (int i = 0; i < 500 && RelayCode.empty(); i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        RelayCode = RelayHost.Link().ConnectCode();
    }
    CHECK(RelayJoiner.Link().JoinWithCode(ServerAddress, RelayCode));
    CHECK(WaitEvent(RelayJoiner, CNetplaySession::Ev_Connected, e));
    CHECK(WaitEvent(RelayHost, CNetplaySession::Ev_Connected, e));
    CHECK(RelayJoiner.Link().Relayed() && RelayHost.SlotLink(1)->Relayed());
    CHECK(!RelayHost.SlotLink(1)->SecurityCode().empty() && RelayHost.SlotLink(1)->SecurityCode() == RelayJoiner.Link().SecurityCode());
    NetplayPeerInfo Info;
    Info.Nickname = "ThroughRelay";
    RelayJoiner.SendInfo(Info);
    CHECK(WaitEvent(RelayHost, CNetplaySession::Ev_PeerInfo, e) && e.Info.Nickname == "ThroughRelay");
    CHECK(Server.RelayCount() >= 1);
    RelayJoiner.Leave("test over");
    CHECK(WaitEvent(RelayHost, CNetplaySession::Ev_PeerLeft, e));

    // "Hide my IP" on one side: the server shares no addresses, both go
    // through the relay, and neither link holds the other's real address
    for (int HideSide = 0; HideSide < 2; HideSide++)
    {
        CNetplaySession HideHost(CNetplaySession::Role_Host);
        HideHost.Link().SetHideAddress(HideSide == 0);
        CHECK(HideHost.HostWithCode(0, ServerAddress));
        std::string HideCode;
        for (int i = 0; i < 500 && HideCode.empty(); i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            HideCode = HideHost.Link().ConnectCode();
        }
        CNetplaySession HideJoiner(CNetplaySession::Role_Joiner);
        HideJoiner.Link().SetHideAddress(HideSide == 1);
        CHECK(HideJoiner.Link().JoinWithCode(ServerAddress, HideCode));
        CHECK(WaitEvent(HideJoiner, CNetplaySession::Ev_Connected, e));
        CHECK(WaitEvent(HideHost, CNetplaySession::Ev_Connected, e));
        CHECK(HideJoiner.Link().Relayed() && HideHost.SlotLink(1)->Relayed());
        CHECK(NetplayMatch::IsHiddenPeerAddress(HideHost.SlotLink(1)->PeerAddress()));
        CHECK(NetplayMatch::IsHiddenPeerAddress(HideJoiner.Link().PeerAddress()));
        CHECK(!HideHost.SlotLink(1)->SecurityCode().empty() && HideHost.SlotLink(1)->SecurityCode() == HideJoiner.Link().SecurityCode());
        Info.Nickname = "Hidden";
        HideJoiner.SendInfo(Info);
        CHECK(WaitEvent(HideHost, CNetplaySession::Ev_PeerInfo, e) && e.Info.Nickname == "Hidden");
        HideJoiner.Leave("test over");
        CHECK(WaitEvent(HideHost, CNetplaySession::Ev_PeerLeft, e));
    }

    // A server (or someone in between) that hands out the wrong key: the
    // joiner reaches the host but refuses it
    CNetplaySession Host2(CNetplaySession::Role_Host);
    CHECK(Host2.Host(0));
    CUdpSocket Fake;
    CHECK(Fake.Open(0));
    NetAddress FakeAddress;
    NetParseAddress("127.0.0.1", Fake.LocalPort(), FakeAddress);
    CNetplaySession Fooled(CNetplaySession::Role_Joiner);
    CHECK(Fooled.Link().JoinWithCode(FakeAddress, "ABCD-1234"));
    bool Answered = false;
    for (int i = 0; i < 300 && !Answered; i++)
    {
        uint8_t Buffer[1500];
        NetAddress From;
        Fake.Wait(10);
        int Got = Fake.RecvFrom(From, Buffer, sizeof(Buffer));
        if (Got > 0 && Buffer[0] == NetplayMatch::Pkt_Lookup)
        {
            std::vector<uint8_t> Packet;
            CNetWriter w(Packet);
            w.U8(NetplayMatch::Pkt_Found);
            w.U16(NetplayMatch::Version);
            w.Str("ABCD-1234");
            w.Str(LoopbackAddress(Host2.Link().LocalPort()));
            w.Str("");
            w.Str(std::string(64, 'A'));
            w.U32(0); // no relay
            Fake.SendTo(From, Packet.data(), Packet.size());
            Answered = true;
        }
    }
    CHECK(Answered);
    CHECK(WaitEvent(Fooled, CNetplaySession::Ev_Closed, e));
    CHECK(e.Text.find("Security check failed") != std::string::npos);

    // The server hands out what it logged about each code
    std::vector<std::string> Codes;
    Codes.push_back(Code);
    Codes.push_back(RelayCode);
    Codes.push_back("QQQQ-9999");
    std::string ServerLog = NetplayMatch::FetchServerLog(ServerAddress, Codes, 2000);
    CHECK(ServerLog.find("registered " + Code) != std::string::npos);
    CHECK(ServerLog.find("introduced a player to " + Code) != std::string::npos);
    CHECK(ServerLog.find("relay for " + RelayCode + " in use") != std::string::npos);
    CHECK(ServerLog.find("== QQQQ-9999 ==\n(nothing logged") != std::string::npos);
    CHECK(ServerLog.find("127.0.0.1") == std::string::npos);
    // Someone who joined once knows the host's code and key fingerprint;
    // that must not let them take the code over from another address
    {
        CNetplaySession Owner(CNetplaySession::Role_Host);
        CHECK(Owner.HostWithCode(0, ServerAddress));
        std::string OwnerCode;
        for (int i = 0; i < 500 && OwnerCode.empty(); i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            OwnerCode = Owner.Link().ConnectCode();
        }
        int Other = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in Bind = {};
        Bind.sin_family = AF_INET;
        Bind.sin_addr.s_addr = inet_addr("127.0.0.2"); // Linux answers on all of 127/8
        if (Other >= 0 && bind(Other, (sockaddr *)&Bind, sizeof(Bind)) == 0)
        {
            std::vector<uint8_t> Packet;
            CNetWriter w(Packet);
            w.U8(NetplayMatch::Pkt_Register);
            w.U16(NetplayMatch::Version);
            w.Str(OwnerCode);
            w.Str(Owner.Link().LocalFingerprint());
            w.Str("");
            sockaddr_in To = {};
            To.sin_family = AF_INET;
            To.sin_addr.s_addr = inet_addr("127.0.0.1");
            To.sin_port = htons(Server.LocalPort());
            sendto(Other, (const char *)Packet.data(), Packet.size(), 0, (sockaddr *)&To, sizeof(To));
            timeval Wait = {2, 0};
            setsockopt(Other, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Wait, sizeof(Wait));
            uint8_t Reply[1500];
            ssize_t Got = recv(Other, (char *)Reply, sizeof(Reply), 0);
            CHECK(Got > 3 && Reply[0] == NetplayMatch::Pkt_Registered);
            if (Got > 3)
            {
                CNetReader r(Reply, (size_t)Got);
                r.U8();
                r.U16();
                std::string Given = r.Str();
                CHECK(!r.Bad() && Given != OwnerCode); // a new lobby, not the owner's
            }
            // Joiners with the code still reach the owner
            CNetplaySession Friend(CNetplaySession::Role_Joiner);
            CHECK(Friend.Link().JoinWithCode(ServerAddress, OwnerCode));
            CHECK(WaitEvent(Friend, CNetplaySession::Ev_Connected, e));
            CHECK(WaitEvent(Owner, CNetplaySession::Ev_Connected, e));
            Friend.Leave("test over");
        }
        else
        {
            printf("  (skipped the takeover check: no second loopback address here)\n");
        }
        if (Other >= 0)
        {
            close(Other);
        }
        Owner.Leave("test over");
    }

    NetAddress Nobody;
    NetParseAddress("127.0.0.1", Fake.LocalPort(), Nobody);
    CHECK(NetplayMatch::FetchServerLog(Nobody, Codes, 300).find("(no answer") != std::string::npos);

    NetplayLogOpen("");
    FILE * LogFile = fopen(LogPath.c_str(), "rb");
    std::string Events;
    if (LogFile != nullptr)
    {
        char Buffer[4096];
        size_t Got;
        while ((Got = fread(Buffer, 1, sizeof(Buffer), LogFile)) > 0)
        {
            Events.append(Buffer, Got);
        }
        fclose(LogFile);
    }
    remove(LogPath.c_str());
    CHECK(Events.find("link: connect code " + Code) != std::string::npos);
    CHECK(Joiner.Link().MatchCode() == Code && Host.Link().MatchCode() == Code);
    CHECK(Events.find("link: connected (direct") != std::string::npos);
    CHECK(Events.find("link: connected (through the relay") != std::string::npos);
    CHECK(Events.find("UTC  link: closed while") != std::string::npos);
    CHECK(Events.find("127.0.0.1") == std::string::npos);
    if (g_Failures != 0 || getenv("NETPLAY_TEST_SHOW_LOGS") != nullptr)
    {
        printf("%s\n---\n%s\n", ServerLog.c_str(), Events.c_str());
    }

    Stop = true;
    ServerThread.join();
    std::vector<std::string> Log = Server.TakeLog();
    CHECK(!Log.empty());
}

// ---------------------------------------------------------------------------
// Whole sessions between two fake machines
// ---------------------------------------------------------------------------

class CFakeMachine :
    public INetplayMachine
{
public:
    CFakeMachine(const char * Name, uint32_t InputSeed) :
        m_Name(Name),
        m_InputSeed(InputSeed),
        m_LiveReads(0),
        m_PadRead(false),
        m_ResimCostUs(0),
        m_Style(0),
        m_Imports(0),
        m_Loop(nullptr)
    {
        m_State.Acc = 0x1234;
        memset(m_State.Latched, 0, sizeof(m_State.Latched));
        for (int i = 0; i < 64; i++)
        {
            m_State.Memory[i] = (uint32_t)i;
        }
    }

    struct STATE
    {
        uint64_t Acc;
        uint32_t Latched[4];
        uint32_t Memory[64];
    };

    bool SaveState(std::vector<uint8_t> & Data) override
    {
        Data.resize(sizeof(m_State));
        memcpy(Data.data(), &m_State, sizeof(m_State));
        return true;
    }
    bool LoadState(const std::vector<uint8_t> & Data) override
    {
        if (Data.size() != sizeof(m_State))
        {
            return false;
        }
        memcpy(&m_State, Data.data(), sizeof(m_State));
        return true;
    }
    uint64_t HashState(const std::vector<uint8_t> & Data) override
    {
        // Like Project64: the latched pads are left out
        size_t Latched = offsetof(STATE, Latched);
        size_t AfterLatched = Latched + sizeof(m_State.Latched);
        uint64_t Hash = CNetplaySession::HashBytes(Data.data(), Latched);
        return CNetplaySession::HashBytes(Data.data() + AfterLatched, Data.size() - AfterLatched, Hash);
    }
    void SetTickInputs(const uint32_t Buttons[4]) override
    {
        memcpy(m_State.Latched, Buttons, sizeof(m_State.Latched));
    }
    // For a returning player: the snapshot plus what a real machine adds
    // (here 300 KB that must arrive intact, and a value like the save type)
    bool ExportState(const std::vector<uint8_t> & Snapshot, std::vector<uint8_t> & Data, uint32_t & Extra) override
    {
        Data = Snapshot;
        for (uint32_t i = 0; i < 300000; i++)
        {
            Data.push_back((uint8_t)((i * 2654435761u) >> 24));
        }
        Extra = 0xABCD0004;
        return true;
    }
    bool ImportState(const std::vector<uint8_t> & Data, uint32_t Extra) override
    {
        if (Extra != 0xABCD0004 || Data.size() != sizeof(m_State) + 300000)
        {
            return false;
        }
        for (uint32_t i = 0; i < 300000; i++)
        {
            if (Data[sizeof(m_State) + i] != (uint8_t)((i * 2654435761u) >> 24))
            {
                return false;
            }
        }
        memcpy(&m_State, Data.data(), sizeof(m_State));
        m_Imports += 1;
        return true;
    }
    int TakePadRead() override
    {
        if (getenv("NETPLAY_TEST_NO_READ_SKIP") != nullptr)
        {
            return -1;
        }
        bool Read = m_PadRead;
        m_PadRead = false;
        return Read ? 1 : 0;
    }
    uint32_t ReadLocalController() override
    {
        // Held buttons that change every few ticks, like a person playing
        m_LiveReads += 1;
        if (m_Style == 1)
        {
            return 0; // idle: never touches the pad
        }
        if (m_Style == 2 || m_Style == 4)
        {
            // Mashing: something new on every read (4: the stick only)
            uint32_t m = (uint32_t)m_LiveReads * 2246822519u ^ m_InputSeed;
            m ^= m >> 15;
            m *= 2654435761u;
            return m_Style == 4 ? (m & 0xFFFF0000) : (m & 0xFFFF7FFF);
        }
        if (m_Style == 3)
        {
            // Holding: one change every two seconds or so
            uint32_t h = ((uint32_t)(m_LiveReads / 120) + 1) * 2654435761u ^ m_InputSeed;
            return h & 0x0000F0F0;
        }
        uint32_t Phase = (uint32_t)(m_LiveReads / (3 + m_InputSeed % 5));
        uint32_t x = (Phase + 1) * 2654435761u ^ m_InputSeed;
        x ^= x >> 13;
        x *= 0x5bd1e995;
        return (x & 7) == 0 ? 0 : (x & 0xFFFF7FFF);
    }
    bool StopRequested() override
    {
        return false;
    }
    void ShowStatus(const std::string & /*Text*/) override
    {
    }
    void SessionEnded(const std::string & Text) override
    {
        m_EndText = Text;
    }
    void LogLine(const std::string & Line) override
    {
        if (getenv("NETPLAY_TEST_VERBOSE") != nullptr)
        {
            printf("    [%s] %s\n", m_Name, Line.c_str());
        }
    }

    // What Project64 does around the hooks for one VI
    void RunOneTick()
    {
        uint32_t Buttons[4];
        // The frame the last tick made goes on screen: before the wait for
        // this tick (early or steady) or after it (late)
        if (m_Loop->ShowsEarly() && !m_Loop->NextFrameHidden())
        {
            m_Loop->WaitToShow();
            m_Loop->OnFrameShown(true);
        }
        m_Loop->OnTickStart(Buttons);
        if (!m_Loop->ShowsEarly() && !m_Loop->IsResimulating())
        {
            m_Loop->OnFrameShown(false);
        }
        if (m_ResimCostUs > 0)
        {
            // A Stadium 2 VI costs about 3.6 ms on the test PC, replayed or live
            std::this_thread::sleep_for(std::chrono::microseconds(m_ResimCostUs));
        }
        memcpy(m_State.Latched, Buttons, sizeof(Buttons));
        m_Loop->OnTickEnd();
        // The frame's work, after the snapshot. Like Stadium it reads the pads
        // on some VIs only (most of the time every other VI, sometimes not)
        if ((m_State.Acc >> 20) % 5 < 2)
        {
            m_PadRead = true;
            m_State.Acc = (m_State.Acc ^ m_State.Latched[0]) * 0x100000001B3ULL;
            m_State.Acc = (m_State.Acc ^ ((uint64_t)m_State.Latched[1] << 17)) * 0x100000001B3ULL;
            m_State.Acc = (m_State.Acc ^ ((uint64_t)m_State.Latched[2] << 29) ^ ((uint64_t)m_State.Latched[3] << 41)) * 0x100000001B3ULL;
        }
        else
        {
            m_State.Acc = (m_State.Acc + 0x9E3779B97F4A7C15ULL) * 0x100000001B3ULL;
        }
        m_State.Memory[m_State.Acc % 64] += (uint32_t)(m_State.Acc >> 40);
        m_History[m_Loop->Tick()] = m_State.Acc;
        m_Pads[m_Loop->Tick()] = m_State.Latched[2];
    }

    const char * m_Name;
    uint32_t m_InputSeed;
    uint64_t m_LiveReads;
    bool m_PadRead;
    int m_ResimCostUs;
    int m_Style; // 0 a person playing, 1 idle, 2 mashing, 3 holding, 4 stick wiggling
    int m_Imports;
    CNetplayLoop * m_Loop;
    STATE m_State;
    std::string m_EndText;
    std::map<uint64_t, uint64_t> m_History; // final timeline: tick -> state after its work
    std::map<uint64_t, uint32_t> m_Pads;    // final timeline: tick -> the third player's buttons
};

struct Scenario
{
    const char * Name;
    uint32_t Delay;
    double LagMs, JitterMs, LossPercent;
    uint64_t Ticks;
    bool Paced;
    // One player with bad internet: only the joiner's side is slow
    bool JoinerOnly;
    // Hiccups: every EverySec, packets stop for HoldMs then DropMs are lost
    double EverySec, HoldMs, DropMs;
};

// One player's side of a session: (joiner) receive the save, then run ticks
struct SIDE
{
    CFakeMachine * Machine;
    std::shared_ptr<CNetplaySession> Session;
    uint64_t Ticks;
    bool Paced;
    const std::vector<uint8_t> * ExpectedSave; // joiner only
    bool SaveOk;
    uint64_t Rollbacks;
    uint64_t HashesMatched;
    double Ahead;
    // Chaos runs
    uint64_t HitchEvery; // this player's game hangs HitchMs every so many ticks (0: never)
    int HitchMs;
    uint64_t QuitTick; // this player goes away at this tick (0: stays)
    int QuitKind;      // 1 leaves properly, 2 the PC dies (silence), 3 the game hangs (link alive),
                       // 4 internet gone for 3 s (plays on), 5 gone for 6.5 s (dropped)
    uint64_t Reached;
    uint64_t Stalls;
    uint64_t RollbackTicks;
    // Chaos: how many players have finished, and how many must. A player who
    // is done plays on until everyone is, so the slower ones still get its
    // last inputs (a real player doesn't vanish at the final tick)
    std::atomic<int> * Done;
    int DoneNeeded;
    uint64_t LateTicks;
    double FrozenMs, LongestGapMs;
    uint64_t RollbackCount;
    uint64_t Fills, CatchUps; // host fills for a frozen joiner; times this joiner caught up
    uint64_t Backs;           // times this joiner was told a dropped player plays again
};

static void PlaySide(SIDE * Side)
{
    if (Side->ExpectedSave != nullptr)
    {
        std::vector<uint8_t> Got;
        std::string Error;
        Side->SaveOk = Side->Session->ReceiveSave(Got, 10000, Error) && Got == *Side->ExpectedSave;
    }
    CNetplayLoop Loop(*Side->Machine, Side->Session);
    Loop.SetUnpaced(!Side->Paced);
    Side->Machine->m_Loop = &Loop;
    // A blackout ends on its own clock even while the game waits for inputs
    std::atomic<double> UnmuteAtUs(0);
    std::atomic<bool> WatchStop(false);
    std::thread Watch([&]() {
        while (!WatchStop)
        {
            double At = UnmuteAtUs;
            if (At > 1 && CNetplayLink::NowUs() >= At)
            {
                UnmuteAtUs = 1;
                Side->Session->Link().SetMute(false);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    // Time sync over the last 4 seconds (one hiccup period in the spike
    // tests): the value closest to even is kept, so a run that happens to
    // end just after a hiccup still shows whether it settled in between
    std::deque<double> Recent;
    uint64_t LastHitch = 0;
    bool Quit = false;
    double MuteEndUs = 0;
    while (Loop.LiveTick() < Side->Ticks && !Loop.Ended())
    {
        Side->Machine->RunOneTick();
        uint64_t Live = Loop.LiveTick();
        if (Side->HitchEvery != 0 && Live != LastHitch && Live % Side->HitchEvery == Side->HitchEvery / 2)
        {
            LastHitch = Live;
            std::this_thread::sleep_for(std::chrono::milliseconds(Side->HitchMs));
        }
        if (Side->QuitTick != 0 && Side->QuitKind >= 4)
        {
            // Blackout: the game keeps running, nothing gets in or out
            if (MuteEndUs == 0 && Live >= Side->QuitTick)
            {
                MuteEndUs = 1;
                Side->Session->Link().SetMute(true);
                UnmuteAtUs = CNetplayLink::NowUs() + (Side->QuitKind == 4 ? 3000000.0 : 6500000.0);
            }
        }
        else if (Side->QuitTick != 0 && Live >= Side->QuitTick && Loop.Tick() == Live)
        {
            Quit = true;
            if (Side->QuitKind == 1)
            {
                Loop.EndSession("left", "left the game");
            }
            else if (Side->QuitKind == 2)
            {
                Side->Session->Link().SetMute(true);
            }
            break;
        }
        Recent.push_back(Loop.AdvantageTicks());
        if (Recent.size() > 240)
        {
            Recent.pop_front();
        }
    }
    double Settled = Recent.empty() ? 0 : Recent[0];
    for (size_t i = 0; i < Recent.size(); i++)
    {
        Settled = fabs(Recent[i]) < fabs(Settled) ? Recent[i] : Settled;
    }
    printf("  %-6s  %llu rollbacks (%llu ticks re-run), %llu skipped (unread), %llu snapshots, %llu stalls, %llu hashes matched, settled ahead %.2f\n",
           Side->Machine->m_Name, (unsigned long long)Loop.Rollbacks(), (unsigned long long)Loop.RollbackTicks(),
           (unsigned long long)Loop.SkippedRollbacks(), (unsigned long long)Loop.Snapshots(), (unsigned long long)Loop.Stalls(),
           (unsigned long long)Loop.HashesMatched(), Settled);
    if (Loop.FramesShown() > 0)
    {
        printf("  %-6s  lag: controller to screen %.1f ms typical, %.1f ms slowest 5%%; %llu of %llu frames off pace, pace spread %.2f ms; %llu short taps held\n", Side->Machine->m_Name,
               Loop.PadToScreenMs(0.5), Loop.PadToScreenMs(0.95), (unsigned long long)Loop.UnevenFrames(), (unsigned long long)Loop.FramesShown(), Loop.FramePaceSpreadMs(),
               (unsigned long long)Loop.HeldTaps());
    }
    Side->Rollbacks = Loop.Rollbacks();
    Side->HashesMatched = Loop.HashesMatched();
    Side->Ahead = Settled;
    Side->Reached = Loop.LiveTick();
    Side->LateTicks = Loop.LateTicks();
    Side->FrozenMs = Loop.FrozenMs();
    Side->LongestGapMs = Loop.LongestGapMs();
    Side->RollbackCount = Loop.Rollbacks();
    Side->RollbackTicks = Loop.RollbackTicks();
    Side->Stalls = Loop.Stalls();
    Side->Fills = Loop.Fills();
    Side->CatchUps = Loop.CatchUps();
    Side->Backs = Loop.PlayersBack();
    if (Side->Done != nullptr && !Quit && !Loop.Ended())
    {
        *Side->Done += 1;
        while (*Side->Done < Side->DoneNeeded && !Loop.Ended() && Loop.LiveTick() < Side->Ticks + 3000)
        {
            Side->Machine->RunOneTick();
        }
    }
    WatchStop = true;
    Watch.join();
    if (Quit && Side->QuitKind != 1)
    {
        // Dead or hung: stays that way while the others play on
        std::this_thread::sleep_for(std::chrono::milliseconds(Side->QuitKind == 3 ? 9000 : 500));
    }
    Side->Machine->m_Loop = nullptr;
    // Stay reachable a little so the other side can finish its last ticks
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
}

static void RunScenario(const Scenario & s)
{
    printf("Session: %s (delay %u, lag %.0f ms %s, jitter %.0f, loss %.0f%%, %llu ticks%s)\n", s.Name, s.Delay, s.LagMs,
           s.JoinerOnly ? "into the joiner only" : "each way", s.JitterMs, s.LossPercent, (unsigned long long)s.Ticks, s.Paced ? ", real time" : "");
    if (s.EverySec > 0)
    {
        printf("  hiccup every %.0f s: %.0f ms frozen, then %.0f ms lost\n", s.EverySec, s.HoldMs, s.DropMs);
    }
    SessionPair Pair;
    if (!Connect(Pair, s.Delay, s.LagMs, s.JitterMs, s.LossPercent))
    {
        CHECK(!"connect");
        return;
    }
    if (s.JoinerOnly)
    {
        Pair.Host->Link().SetSimulation(0, 0, 0);
    }
    Pair.Joiner->Link().SetSpikes(s.EverySec, s.HoldMs, s.DropMs);
    if (!s.JoinerOnly)
    {
        Pair.Host->Link().SetSpikes(s.EverySec, s.HoldMs, s.DropMs);
    }

    CFakeMachine HostMachine("host", 0x1111), JoinMachine("joiner", 0x2222);
    if (s.Paced)
    {
        HostMachine.m_ResimCostUs = JoinMachine.m_ResimCostUs = 3600;
    }
    std::vector<uint8_t> Save(4096, 0xAB);
    SIDE Host = {&HostMachine, Pair.Host, s.Ticks, s.Paced, nullptr, true, 0, 0, 0};
    SIDE Joiner = {&JoinMachine, Pair.Joiner, s.Ticks, s.Paced, &Save, false, 0, 0, 0};
    Pair.Host->SendSave(Save);
    std::thread JoinThread(PlaySide, &Joiner);
    PlaySide(&Host);
    JoinThread.join();

    CHECK(Joiner.SaveOk);
    CHECK(Host.HashesMatched > 0 && Joiner.HashesMatched > 0);
    if (s.LagMs >= 20)
    {
        CHECK(Host.Rollbacks + Joiner.Rollbacks > 0); // lag this large must cause some
    }
    if (s.Paced)
    {
        // Settled again within the last 4 s: neither side stays far ahead
        // of the other
        CHECK(Host.Ahead > -3 && Host.Ahead < 3);
        CHECK(Joiner.Ahead > -3 && Joiner.Ahead < 3);
    }
    CHECK(HostMachine.m_EndText.empty());
    CHECK(JoinMachine.m_EndText.empty());
    if (!HostMachine.m_EndText.empty() || !JoinMachine.m_EndText.empty())
    {
        printf("  host ended: %s\n  joiner ended: %s\n", HostMachine.m_EndText.c_str(), JoinMachine.m_EndText.c_str());
    }
    // Every tick both ran must have the same result. The last few may be
    // predictions one side never got to correct, so stop 10 short of the end.
    uint64_t Compared = 0, Different = 0;
    for (uint64_t Tick = 1; Tick + 10 < s.Ticks; Tick++)
    {
        std::map<uint64_t, uint64_t>::iterator h = HostMachine.m_History.find(Tick), j = JoinMachine.m_History.find(Tick);
        if (h == HostMachine.m_History.end() || j == JoinMachine.m_History.end())
        {
            continue;
        }
        Compared++;
        if (h->second != j->second)
        {
            if (Different == 0)
            {
                printf("  first difference at tick %llu\n", (unsigned long long)Tick);
            }
            Different++;
        }
    }
    printf("  compared %llu ticks, %llu different\n", (unsigned long long)Compared, (unsigned long long)Different);
    CHECK(Compared + 12 >= s.Ticks);
    CHECK(Different == 0);
}

// ---------------------------------------------------------------------------
// 3 and 4 players: the host and two or three joiners
// ---------------------------------------------------------------------------

struct Group
{
    std::shared_ptr<CNetplaySession> Host;
    std::vector<std::shared_ptr<CNetplaySession>> Joiners;
    std::string Code; // the connect code, when a server is used
};

// Everyone joins by address (or by code through Server), sends info and
// Ready; the host starts. Lag is simulated on every receiving side.
static bool ConnectGroup(Group & g, int Players, uint32_t Delay, double LagMs, double JitterMs, double LossPercent, const NetAddress * Server = nullptr)
{
    g.Host.reset(new CNetplaySession(CNetplaySession::Role_Host));
    if (!(Server != nullptr ? g.Host->HostWithCode(0, *Server) : g.Host->Host(0)))
    {
        return false;
    }
    g.Host->Link().SetSimulation(LagMs, JitterMs, LossPercent);
    NetplayPeerInfo HostInfo;
    HostInfo.Nickname = "HostPlayer";
    g.Host->SendInfo(HostInfo);
    std::string Code;
    for (int i = 0; i < 500 && Server != nullptr && Code.empty(); i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Code = g.Host->Link().ConnectCode();
    }
    g.Code = Code;
    NetAddress Address;
    NetParseAddress("127.0.0.1", g.Host->Link().LocalPort(), Address);
    CNetplaySession::Event e;
    for (int j = 1; j < Players; j++)
    {
        // The third joiner goes through the relay when there is a server
        if (Server != nullptr && j == 3)
        {
            setenv("PJ64_NETPLAY_FORCE_RELAY", "1", 1);
        }
        std::shared_ptr<CNetplaySession> Joiner(new CNetplaySession(CNetplaySession::Role_Joiner));
        unsetenv("PJ64_NETPLAY_FORCE_RELAY");
        Joiner->Link().SetSimulation(LagMs, JitterMs, LossPercent);
        if (!(Server != nullptr ? Joiner->Link().JoinWithCode(*Server, Code) : Joiner->Join(Address)))
        {
            return false;
        }
        if (!WaitEvent(*Joiner, CNetplaySession::Ev_Connected, e) || !WaitEvent(*g.Host, CNetplaySession::Ev_Connected, e) || e.Slot != j)
        {
            printf("  joiner %d did not connect\n", j);
            return false;
        }
        NetplayPeerInfo Info;
        Info.Nickname = "Joiner" + std::to_string(j);
        Joiner->SendInfo(Info);
        if (!WaitEvent(*g.Host, CNetplaySession::Ev_PeerInfo, e) || e.Slot != j || e.Info.Nickname != Info.Nickname)
        {
            return false;
        }
        if (!WaitEvent(*Joiner, CNetplaySession::Ev_PeerInfo, e) || e.Info.Nickname != "HostPlayer")
        {
            return false;
        }
        Joiner->SendReady(true);
        if (!WaitEvent(*g.Host, CNetplaySession::Ev_PeerReady, e) || e.Slot != j || !e.Flag)
        {
            return false;
        }
        g.Joiners.push_back(Joiner);
    }
    // Every joiner's roster lists everyone, and marks itself
    for (size_t j = 0; j < g.Joiners.size(); j++)
    {
        bool Complete = false;
        for (int Wait = 0; Wait < 300 && !Complete; Wait++)
        {
            while (g.Joiners[j]->PollEvent(e))
            {
            }
            const std::vector<NetplayRosterEntry> & Roster = g.Joiners[j]->Roster();
            Complete = (int)Roster.size() == Players && Roster[j + 1].You && Roster[j + 1].Ready && Roster[0].Nickname == "HostPlayer";
            if (!Complete)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        if (!Complete)
        {
            printf("  joiner %d has no complete roster\n", (int)j + 1);
            return false;
        }
    }
    g.Host->SendStart(Delay);
    for (size_t j = 0; j < g.Joiners.size(); j++)
    {
        if (!WaitEvent(*g.Joiners[j], CNetplaySession::Ev_Start, e) || e.Seed != g.Host->Seed() || e.Value != Delay)
        {
            return false;
        }
        if (g.Joiners[j]->Players() != Players || g.Joiners[j]->LocalPort() != (int)j + 1 || g.Joiners[j]->PlayerName(0) != "HostPlayer" ||
            g.Joiners[j]->PlayerName(Players - 1) != "Joiner" + std::to_string(Players - 1))
        {
            printf("  joiner %d got the wrong players or port\n", (int)j + 1);
            return false;
        }
    }
    return g.Host->Players() == Players && (int)g.Host->PeerCount() == Players - 1;
}

static void RunGroupScenario(const char * Name, int Players, uint32_t Delay, double LagMs, double JitterMs, double LossPercent, uint64_t Ticks, bool Paced,
                             const NetAddress * Server = nullptr)
{
    printf("Session, %d players: %s (delay %u, lag %.0f ms into every player, jitter %.0f, loss %.0f%%, %llu ticks%s)\n", Players, Name, Delay, LagMs, JitterMs, LossPercent,
           (unsigned long long)Ticks, Paced ? ", real time" : "");
    Group g;
    if (!ConnectGroup(g, Players, Delay, LagMs, JitterMs, LossPercent, Server))
    {
        CHECK(!"connect group");
        return;
    }
    static const char * const Names[] = {"host", "P2", "P3", "P4"};
    std::vector<std::unique_ptr<CFakeMachine>> Machines;
    std::vector<SIDE> Sides(Players);
    std::vector<uint8_t> Save(4096, 0xCD);
    for (int p = 0; p < Players; p++)
    {
        Machines.emplace_back(new CFakeMachine(Names[p], 0x1111u * (p + 1)));
        if (Paced)
        {
            Machines[p]->m_ResimCostUs = 2400; // the 32-bit build on the test PC
        }
        SIDE Side = {Machines[p].get(), p == 0 ? g.Host : g.Joiners[p - 1], Ticks, Paced, p == 0 ? nullptr : &Save, true, 0, 0, 0};
        Sides[p] = Side;
    }
    g.Host->SendSave(Save);
    std::vector<std::thread> Threads;
    for (int p = 1; p < Players; p++)
    {
        Threads.emplace_back(PlaySide, &Sides[p]);
    }
    PlaySide(&Sides[0]);
    for (size_t i = 0; i < Threads.size(); i++)
    {
        Threads[i].join();
    }
    for (int p = 0; p < Players; p++)
    {
        CHECK(Sides[p].SaveOk);
        CHECK(Sides[p].HashesMatched > 0);
        CHECK(Machines[p]->m_EndText.empty());
        if (!Machines[p]->m_EndText.empty())
        {
            printf("  %s ended: %s\n", Names[p], Machines[p]->m_EndText.c_str());
        }
        if (Paced)
        {
            CHECK(Sides[p].Ahead > -3 && Sides[p].Ahead < 3);
        }
    }
    uint64_t Compared = 0, Different = 0;
    for (uint64_t Tick = 1; Tick + 18 < Ticks; Tick++)
    {
        std::map<uint64_t, uint64_t>::iterator h = Machines[0]->m_History.find(Tick);
        if (h == Machines[0]->m_History.end())
        {
            continue;
        }
        bool All = true, Same = true;
        for (int p = 1; p < Players; p++)
        {
            std::map<uint64_t, uint64_t>::iterator j = Machines[p]->m_History.find(Tick);
            All = All && j != Machines[p]->m_History.end();
            Same = Same && (j == Machines[p]->m_History.end() || j->second == h->second);
        }
        if (!All)
        {
            continue;
        }
        Compared++;
        if (!Same)
        {
            if (Different == 0)
            {
                printf("  first difference at tick %llu\n", (unsigned long long)Tick);
            }
            Different++;
        }
    }
    printf("  compared %llu ticks on all %d players, %llu different\n", (unsigned long long)Compared, Players, (unsigned long long)Different);
    CHECK(Compared + 20 >= Ticks);
    CHECK(Different == 0);
}

// ---------------------------------------------------------------------------
// Chaos: every player with a different connection, PC and way of playing
// ---------------------------------------------------------------------------

struct ChaosPlayer
{
    double LagMs, JitterMs, LossPercent; // into this player
    double EverySec, HoldMs, DropMs;     // hiccups
    int Style;                           // CFakeMachine::m_Style
    uint64_t HitchEvery;
    int HitchMs;
    uint64_t QuitTick;
    int QuitKind;
};

struct ChaosCase
{
    const char * Name;
    int Players;
    uint32_t Delay;
    uint64_t Ticks;
    bool Paced;
    ChaosPlayer P[4];
    int MaxStallPercent; // paced: most a surviving player may stall (percent of ticks)
    double MaxGapMs;     // paced: longest pause allowed for anyone whose own PC doesn't freeze (0: no check)
};

static void RunChaos(const ChaosCase & Case)
{
    // NETPLAY_TEST_DELAY=n: every chaos and fuzz case runs with that input
    // delay (the Stadium games play at 0)
    ChaosCase c = Case;
    if (getenv("NETPLAY_TEST_DELAY") != nullptr)
    {
        c.Delay = (uint32_t)atoi(getenv("NETPLAY_TEST_DELAY"));
    }
    printf("Chaos, %d players: %s (delay %u, %llu ticks%s)\n", c.Players, c.Name, c.Delay, (unsigned long long)c.Ticks, c.Paced ? ", real time" : "");
    Group g;
    if (!ConnectGroup(g, c.Players, c.Delay, 0, 0, 0))
    {
        CHECK(!"connect group");
        return;
    }
    static const char * const Names[] = {"host", "P2", "P3", "P4"};
    std::vector<std::unique_ptr<CFakeMachine>> Machines;
    std::vector<SIDE> Sides(c.Players);
    std::vector<uint8_t> Save(0x20000, 0x5A);
    bool HostQuits = c.P[0].QuitTick != 0;
    bool Gone[4] = {false, false, false, false};
    std::atomic<int> Done(0);
    int Staying = 0;
    for (int p = 0; p < c.Players; p++)
    {
        Staying += c.P[p].QuitTick != 0 && c.P[p].QuitKind != 4 ? 0 : 1;
    }
    for (int p = 0; p < c.Players; p++)
    {
        const ChaosPlayer & cp = c.P[p];
        Gone[p] = cp.QuitTick != 0 && cp.QuitKind != 4;
        CNetplayLink & Link = p == 0 ? g.Host->Link() : g.Joiners[p - 1]->Link();
        Link.SetSimulation(cp.LagMs, cp.JitterMs, cp.LossPercent);
        Link.SetSpikes(cp.EverySec, cp.HoldMs, cp.DropMs);
        Machines.emplace_back(new CFakeMachine(Names[p], 0x1111u * (p + 1)));
        Machines[p]->m_Style = cp.Style;
        if (c.Paced)
        {
            Machines[p]->m_ResimCostUs = 2400;
        }
        SIDE Side = {Machines[p].get(), p == 0 ? g.Host : g.Joiners[p - 1], c.Ticks, c.Paced, p == 0 ? nullptr : &Save, true, 0, 0, 0, cp.HitchEvery, cp.HitchMs, cp.QuitTick, cp.QuitKind, 0, 0, 0, &Done, 0, 0, 0, 0, 0};
        Sides[p] = Side;
        printf("  %-4s  lag %.0f+%.0f ms, loss %.0f%%, hiccup %.0f s/%.0f/%.0f ms, style %d, hitch %d ms every %llu%s\n", Names[p], cp.LagMs, cp.JitterMs, cp.LossPercent, cp.EverySec,
               cp.HoldMs, cp.DropMs, cp.Style, cp.HitchMs, (unsigned long long)cp.HitchEvery,
               cp.QuitTick == 0 ? "" : (cp.QuitKind == 1 ? ", leaves" : (cp.QuitKind == 2 ? ", PC dies" : (cp.QuitKind == 3 ? ", game hangs" : (cp.QuitKind == 4 ? ", internet gone 3 s" : ", internet gone 6.5 s")))));
    }
    for (int p = 0; p < c.Players; p++)
    {
        Sides[p].DoneNeeded = HostQuits ? 0 : Staying;
    }
    g.Host->SendSave(Save);
    std::vector<std::thread> Threads;
    for (int p = 1; p < c.Players; p++)
    {
        Threads.emplace_back(PlaySide, &Sides[p]);
    }
    PlaySide(&Sides[0]);
    for (size_t i = 0; i < Threads.size(); i++)
    {
        Threads[i].join();
    }
    if (c.Paced)
    {
        // What the players saw, per minute of play
        double Minutes = c.Ticks / 3600.0;
        double Late = 0, Frozen = 0, Longest = 0, Rollbacks = 0, Depth = 0, Stalls = 0;
        int n = 0;
        for (int p = 0; p < c.Players; p++)
        {
            if (Gone[p])
            {
                continue;
            }
            n++;
            Late += Sides[p].LateTicks;
            Frozen += Sides[p].FrozenMs;
            Longest = (std::max)(Longest, Sides[p].LongestGapMs);
            Rollbacks += Sides[p].RollbackCount;
            Depth += Sides[p].RollbackTicks;
            Stalls += Sides[p].Stalls;
        }
        n = n == 0 ? 1 : n;
        // Fairness: each player's own rollbacks (the host must not get off lighter)
        printf("  FAIR rollbacks per minute:");
        for (int p = 0; p < c.Players; p++)
        {
            printf(" %s %.0f (depth %.1f)", Names[p], Sides[p].RollbackCount / Minutes, Sides[p].RollbackCount > 0 ? (double)Sides[p].RollbackTicks / Sides[p].RollbackCount : 0.0);
        }
        printf("\n");
        printf("  SMOOTH per player per minute: %.1f hitches, %.0f ms lost (%.2f%%), longest gap %.0f ms, %.0f rollbacks (depth %.1f), %.1f pauses for inputs\n", Late / n / Minutes,
               Frozen / n / Minutes, Frozen / n / Minutes / 600.0, Longest, Rollbacks / n / Minutes, Rollbacks > 0 ? Depth / Rollbacks : 0.0, Stalls / n / Minutes);
    }
    if (Sides[0].Fills != 0)
    {
        printf("  host filled in for a frozen joiner %llu time(s); caught up:", (unsigned long long)Sides[0].Fills);
        for (int p = 1; p < c.Players; p++)
        {
            printf(" %s %llu", Names[p], (unsigned long long)Sides[p].CatchUps);
        }
        printf("\n");
    }
    int Survivors = 0;
    for (int p = 0; p < c.Players; p++)
    {
        Survivors += Gone[p] ? 0 : 1;
    }
    // Who must play to the end: everyone who stays, unless the host went (the
    // host is the hub) or only one player is left
    bool PlayOn = !HostQuits && Survivors >= 2;
    for (int p = 0; p < c.Players; p++)
    {
        CHECK(Sides[p].SaveOk);
        if (!Machines[p]->m_EndText.empty())
        {
            printf("  %s ended at tick %llu: %s\n", Names[p], (unsigned long long)Sides[p].Reached, Machines[p]->m_EndText.c_str());
        }
        if (Gone[p])
        {
            continue;
        }
        if (PlayOn)
        {
            // (ending on the very last tick is the others having finished)
            CHECK(Machines[p]->m_EndText.empty() || Sides[p].Reached >= c.Ticks);
            CHECK(Sides[p].Reached >= c.Ticks);
            CHECK(Sides[p].HashesMatched > 0);
            if (c.Paced && c.MaxStallPercent > 0)
            {
                CHECK(Sides[p].Stalls * 100 <= c.Ticks * (uint64_t)c.MaxStallPercent);
            }
            if (c.Paced && c.MaxGapMs > 0 && c.P[p].HitchMs < c.MaxGapMs)
            {
                CHECK(Sides[p].LongestGapMs <= c.MaxGapMs);
            }
        }
        else
        {
            CHECK(!Machines[p]->m_EndText.empty()); // told, not left waiting
        }
    }
    // Everyone who stayed has the same game, tick for tick; a player who
    // went counts up to shortly before they did
    uint64_t Compared = 0, Different = 0;
    uint64_t End = c.Ticks;
    for (int p = 0; p < c.Players; p++)
    {
        End = (std::min)(End, Sides[p].Reached);
    }
    for (uint64_t Tick = 1; Tick + 18 < c.Ticks; Tick++)
    {
        bool Same = true, Any = false;
        uint64_t Value = 0;
        int Have = 0;
        for (int p = 0; p < c.Players; p++)
        {
            if (Gone[p] && Tick + 40 >= c.P[p].QuitTick)
            {
                continue;
            }
            if (!PlayOn && Tick + 18 >= End)
            {
                continue;
            }
            std::map<uint64_t, uint64_t>::iterator j = Machines[p]->m_History.find(Tick);
            if (j == Machines[p]->m_History.end())
            {
                continue;
            }
            Have++;
            if (!Any)
            {
                Any = true;
                Value = j->second;
            }
            else if (j->second != Value)
            {
                Same = false;
            }
        }
        if (Have < 2)
        {
            continue;
        }
        Compared++;
        if (!Same)
        {
            if (Different == 0)
            {
                printf("  first difference at tick %llu\n", (unsigned long long)Tick);
            }
            Different++;
        }
    }
    printf("  compared %llu ticks, %llu different\n", (unsigned long long)Compared, (unsigned long long)Different);
    CHECK(Different == 0);
    if (PlayOn)
    {
        CHECK(Compared + 20 >= c.Ticks);
    }
}

static void TestChaos(bool Long, const char * Only = getenv("NETPLAY_TEST_ONLY"))
{
    const ChaosPlayer Good = {15, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const ChaosPlayer Wifi = {45, 25, 4, 5, 350, 200, 2, 0, 0, 0, 0};
    const ChaosPlayer Far = {110, 15, 2, 0, 0, 0, 3, 0, 0, 0, 0};
    const ChaosPlayer SlowPc = {25, 5, 1, 0, 0, 0, 4, 190, 220, 0, 0};
    const ChaosPlayer Awful = {90, 60, 15, 4, 500, 400, 2, 300, 150, 0, 0};
    const ChaosPlayer Idle = {30, 5, 1, 0, 0, 0, 1, 0, 0, 0, 0};
    ChaosPlayer Leaver = Good, Dies = Wifi, Hangs = Good, HostDies = Good;
    Leaver.QuitTick = 500;
    Leaver.QuitKind = 1;
    Dies.QuitTick = 420;
    Dies.QuitKind = 2;
    Hangs.QuitTick = 380;
    Hangs.QuitKind = 3;
    HostDies.QuitTick = 400;
    HostDies.QuitKind = 2;
    ChaosPlayer Blackout = Wifi, LongBlackout = Good, EarlyLeaver = Good;
    Blackout.QuitTick = 450;
    Blackout.QuitKind = 4;
    LongBlackout.QuitTick = 450;
    LongBlackout.QuitKind = 5;
    EarlyLeaver.QuitTick = 4;
    EarlyLeaver.QuitKind = 1;
    const ChaosPlayer BadHost = {122, 46, 11, 6, 312, 48, 2, 0, 0, 0, 0};
    const ChaosPlayer DiesQuiet = {0, 11, 1, 3, 59, 218, 1, 0, 0, 700, 2};
    const ChaosPlayer Wiggler = {0, 15, 5, 0, 0, 0, 4, 0, 0, 0, 0};
    // The game freezes 2 s once (tick 800), as a real PC did in a 4-player session
    const ChaosPlayer Freezer = {30, 3, 0, 0, 0, 0, 0, 1600, 2000, 0, 0};
    const ChaosPlayer Home = {30, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint64_t n = Long ? 6 : 1;
    const ChaosCase Cases[] = {
        {"everyone different, as fast as possible", 4, 2, 6000 * n, false, {Good, Wifi, Far, SlowPc}, 0},
        {"everyone mashing on awful links, no delay", 4, 0, 4000 * n, false, {Awful, Awful, Awful, Awful}, 0},
        {"three players, one far away", 3, 3, 4000 * n, false, {Wifi, Far, Idle}, 0},
        {"real time: mixed homes, delay 4", 4, 4, 1500 * n, true, {Good, Wifi, Far, SlowPc}, 25},
        {"real time: the host has the bad Wi-Fi and a slow PC", 4, 4, 1500 * n, true, {Awful, Good, Idle, Far}, 0},
        {"real time: a joiner leaves mid-match", 4, 3, 1200, true, {Good, Idle, Leaver, Far}, 0},
        {"real time: a joiner's PC dies mid-match", 4, 3, 1200, true, {Good, Good, Far, Dies}, 0},
        {"real time: a joiner's game hangs mid-match", 3, 3, 1200, true, {Good, Hangs, Wifi}, 0},
        {"real time: two joiners go, one after the other", 4, 3, 1500, true, {Good, Leaver, Good, Dies}, 0},
        {"real time: the host's PC dies", 4, 3, 100000, true, {HostDies, Good, Wifi, Far}, 0},
        {"real time: a joiner's internet is gone for 3 s", 4, 3, 1200, true, {Good, Far, Blackout, Idle}, 0},
        {"real time: a joiner's internet is gone for 6.5 s", 4, 3, 1500, true, {Good, Far, LongBlackout, Wifi}, 0},
        {"real time: a joiner leaves in the first ticks", 3, 2, 900, true, {Good, EarlyLeaver, Wifi}, 0},
        {"a joiner leaves, as fast as possible", 4, 2, 4000, false, {Wifi, Leaver, Far, SlowPc}, 0},
        // Found by fuzz seed 9: when the dead player was dropped, a healthy
        // joiner still catching up was dropped with it
        {"a joiner's PC dies while the host's own link is bad", 4, 5, 2500, false, {BadHost, DiesQuiet, Wiggler, SlowPc}, 0},
        // The host fills in the frozen joiner's inputs: the others pause well
        // under the 2 s, and the frozen game catches up afterwards
        {"real time: a joiner's PC freezes for 2 s", 4, 2, 1500, true, {Home, Home, Freezer, Home}, 0, 900},
        {"real time: a joiner's PC freezes for 2 s, three players", 3, 2, 1500, true, {Home, Freezer, Home}, 0, 900},
    };
    for (size_t i = 0; i < sizeof(Cases) / sizeof(Cases[0]); i++)
    {
        if (Only != nullptr && strstr(Cases[i].Name, Only) == nullptr && strstr("chaos", Only) == nullptr)
        {
            continue;
        }
        RunChaos(Cases[i]);
    }
}

// Smoothness benchmark: ordinary and mildly bad homes, real time. Prints what
// each player would notice; nothing is checked beyond the usual sync checks.
static void TestSmooth(int OnlyPlayers, uint32_t OnlyDelay, uint64_t Ticks)
{
    const ChaosPlayer Fibre = {12, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const ChaosPlayer Cable = {25, 5, 0.5, 0, 0, 0, 0, 0, 0, 0, 0};
    const ChaosPlayer Wifi = {35, 12, 2, 6, 120, 60, 0, 0, 0, 0, 0};
    const ChaosPlayer Away = {60, 8, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    const ChaosPlayer Home = {30, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    for (int Players = 2; Players <= 4; Players++)
    {
        for (uint32_t Delay = 2; Delay <= 6; Delay += 2)
        {
            if ((OnlyPlayers != 0 && Players != OnlyPlayers) || (OnlyDelay != 99 && Delay != OnlyDelay))
            {
                continue;
            }
            ChaosCase Good = {"smooth: everyone on good internet", Players, Delay, Ticks, true, {Fibre, Cable, Fibre, Cable}, 0};
            ChaosCase Mixed = {"smooth: one on Wi-Fi, one far away", Players, Delay, Ticks, true, {Cable, Wifi, Away, Fibre}, 0};
            ChaosCase AllWifi = {"smooth: everyone on Wi-Fi", Players, Delay, Ticks, true, {Wifi, Wifi, Wifi, Wifi}, 0};
            // Four homes about 60 ms (round trip) from the host, as in the
            // first real 4-player session
            ChaosCase Homes = {"smooth: four homes, 60 ms ping", Players, Delay, Ticks, true, {Home, Home, Home, Home}, 0};
            RunChaos(Homes);
            RunChaos(Good);
            RunChaos(Mixed);
            RunChaos(AllWifi);
        }
    }
}

// Random cases: players, delay, every link and every way of playing drawn
// from a seed; in some a joiner leaves or dies
static void TestChaosFuzz(uint32_t FirstSeed, int Count)
{
    for (int i = 0; i < Count; i++)
    {
        uint32_t Seed = FirstSeed + (uint32_t)i;
        uint32_t x = Seed * 2654435761u + 12345;
        auto Next = [&x](uint32_t Range) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            return x % Range;
        };
        ChaosCase c;
        memset(&c, 0, sizeof(c));
        char Name[64];
        snprintf(Name, sizeof(Name), "fuzz seed %u", Seed);
        c.Name = Name;
        c.Players = 2 + (int)Next(3);
        c.Delay = Next(7);
        c.Ticks = 1500 + Next(2500);
        c.Paced = false;
        for (int p = 0; p < c.Players; p++)
        {
            ChaosPlayer & cp = c.P[p];
            cp.LagMs = Next(4) == 0 ? 0 : Next(140);
            cp.JitterMs = Next(50);
            cp.LossPercent = Next(3) == 0 ? Next(20) : Next(4);
            if (Next(3) == 0)
            {
                cp.EverySec = 2 + Next(5);
                cp.HoldMs = Next(500);
                cp.DropMs = Next(400);
            }
            cp.Style = (int)Next(5);
            if (Next(4) == 0)
            {
                cp.HitchEvery = 100 + Next(400);
                cp.HitchMs = 20 + (int)Next(250);
            }
        }
        if (c.Players > 2 && Next(3) == 0)
        {
            ChaosPlayer & Quitter = c.P[1 + Next((uint32_t)c.Players - 1)];
            Quitter.QuitTick = 50 + Next((uint32_t)c.Ticks - 300);
            Quitter.QuitKind = 1 + (int)Next(2);
        }
        RunChaos(c);
    }
}

// Boot script (Stadium 2): the first ticks press player 1's pad through to
// the mode menu on every machine, fast-forwarded; then the players take over
static void TestBootScript()
{
    CHECK(CNetplayLoop::BootScriptButtons(0, 604) == 0 && CNetplayLoop::BootScriptButtons(0, 605) == 0x80 && CNetplayLoop::BootScriptButtons(0, 614) == 0x80 &&
          CNetplayLoop::BootScriptButtons(0, 615) == 0);
    CHECK(CNetplayLoop::BootScriptButtons(0, 910) == 0x10 && CNetplayLoop::BootScriptButtons(0, 1080) == 0x80 && CNetplayLoop::BootScriptButtons(0, 1175) == 0x80);
    CHECK(CNetplayLoop::BootScriptButtons(1, 605) == 0 && CNetplayLoop::BootScriptButtons(3, 910) == 0);
    setenv("PJ64_NETPLAY_BOOT_SKIP", "1", 1);
    std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
    // Real time: 1360 boot ticks would take 22.7 s at 60 per second
    RunGroupScenario("boot script, real time, 30 ms lag", 3, 2, 30, 5, 1, CNetplayLoop::StadiumBootScriptTicks + 300, true);
    double Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
    printf("  took %.1f s (300 ticks after the script are real time: 5 s)\n", Seconds);
    CHECK(Seconds < 15);
    unsetenv("PJ64_NETPLAY_BOOT_SKIP");
}

// 3 players, one of whom diverges: the host catches it and names them, and
// everyone's game ends
static void TestGroupDesync()
{
    printf("Session, 3 players: a joiner that diverges is caught and named\n");
    Group g;
    if (!ConnectGroup(g, 3, 2, 0, 0, 0))
    {
        CHECK(!"connect group");
        return;
    }
    CFakeMachine Host("host", 1), P2("P2", 2), P3("P3", 3);
    P3.m_State.Memory[7] = 1234;
    SIDE Sides[3] = {{&Host, g.Host, 600, false, nullptr, true, 0, 0, 0}, {&P2, g.Joiners[0], 600, false, nullptr, true, 0, 0, 0}, {&P3, g.Joiners[1], 600, false, nullptr, true, 0, 0, 0}};
    std::thread T2(PlaySide, &Sides[1]), T3(PlaySide, &Sides[2]);
    PlaySide(&Sides[0]);
    T2.join();
    T3.join();
    printf("  host: %s\n  P2: %s\n  P3: %s\n", Host.m_EndText.c_str(), P2.m_EndText.c_str(), P3.m_EndText.c_str());
    // Whoever notices first: the host names the joiner and the game ends for
    // everyone, or the joiner sees it, leaves, and the other two play on
    bool HostSaw = Host.m_EndText.find("Joiner2") != std::string::npos && Host.m_EndText.find("desync") != std::string::npos;
    bool JoinerSaw = P3.m_EndText.find("desync") != std::string::npos && Host.m_EndText.empty() && P2.m_EndText.empty();
    CHECK(HostSaw || JoinerSaw);
    CHECK(!P3.m_EndText.empty() && (JoinerSaw || !P2.m_EndText.empty()));
}

// 4 players through a connect code (one joiner through the relay): the
// code stays open until the lobby is full
static void TestGroupWithCode(bool Quick)
{
    CMatchServer Server;
    CHECK(Server.Open(0));
    std::atomic<bool> Stop(false);
    std::thread ServerThread([&]() {
        while (!Stop)
        {
            Server.Poll(5);
        }
    });
    NetAddress ServerAddress;
    NetParseAddress("127.0.0.1", Server.LocalPort(), ServerAddress);
    RunGroupScenario("connect code, one joiner through the relay", 4, 2, 20, 5, 1, Quick ? 900 : 1800, false, &ServerAddress);
    Stop = true;
    ServerThread.join();
}

static void TestDesyncDetected()
{
    printf("Session: a machine that diverges is caught by the hash check\n");
    SessionPair Pair;
    if (!Connect(Pair, 2, 0, 0, 0))
    {
        CHECK(!"connect");
        return;
    }
    CFakeMachine HostMachine("host", 1), JoinMachine("joiner", 2);
    JoinMachine.m_State.Memory[5] = 999; // different from the start
    SIDE Host = {&HostMachine, Pair.Host, 600, false, nullptr, true, 0, 0};
    SIDE Joiner = {&JoinMachine, Pair.Joiner, 600, false, nullptr, true, 0, 0};
    std::thread JoinThread(PlaySide, &Joiner);
    PlaySide(&Host);
    JoinThread.join();
    CHECK(HostMachine.m_EndText.find("desync") != std::string::npos || JoinMachine.m_EndText.find("desync") != std::string::npos);
    printf("  host: %s\n  joiner: %s\n", HostMachine.m_EndText.c_str(), JoinMachine.m_EndText.c_str());
}

// One player's game freezes mid-match (its link stays up). A frozen host:
// everyone else must end within the stall limit and name the host (it stops
// every joiner's inputs at once, so "whoever lags furthest" can't tell). A
// frozen joiner: the host drops it after 5 s and the others play on
static void TestGroupFreeze(int Frozen)
{
    const int Players = 3;
    printf("Session, %d players: %s freezes mid-match\n", Players, Frozen == 0 ? "the host" : "a joiner");
    Group g;
    if (!ConnectGroup(g, Players, 2, 5, 0, 0))
    {
        CHECK(!"connect group");
        return;
    }
    static const char * const Names[] = {"host", "P2", "P3"};
    std::vector<std::unique_ptr<CFakeMachine>> Machines;
    std::vector<SIDE> Sides(Players);
    for (int p = 0; p < Players; p++)
    {
        Machines.emplace_back(new CFakeMachine(Names[p], 0x1111u * (p + 1)));
        SIDE Side = {Machines[p].get(), p == 0 ? g.Host : g.Joiners[p - 1], Frozen == 0 ? 100000u : 800u, true, nullptr, true, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        Sides[p] = Side;
    }
    std::atomic<bool> Release(false);
    std::vector<std::thread> Threads;
    for (int p = 0; p < Players; p++)
    {
        Threads.emplace_back([&, p]() {
            if (p != Frozen)
            {
                PlaySide(&Sides[p]);
                return;
            }
            CNetplayLoop Loop(*Machines[p], Sides[p].Session);
            Machines[p]->m_Loop = &Loop;
            while (Loop.LiveTick() < 200 && !Loop.Ended())
            {
                Machines[p]->RunOneTick();
            }
            while (!Release)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20)); // hung, but the link still answers
            }
            Machines[p]->m_Loop = nullptr;
        });
    }
    for (int p = 0; p < Players; p++)
    {
        if (p != Frozen)
        {
            Threads[p].join();
        }
    }
    Release = true;
    Threads[Frozen].join();
    std::string Expected = Frozen == 0 ? "HostPlayer" : "Joiner" + std::to_string(Frozen);
    for (int p = 0; p < Players; p++)
    {
        if (p == Frozen)
        {
            continue;
        }
        printf("  %s: %s\n", Names[p], Frozen == 0 ? Machines[p]->m_EndText.c_str() : (Machines[p]->m_EndText.empty() ? "played on" : Machines[p]->m_EndText.c_str()));
        if (Frozen == 0)
        {
            CHECK(Machines[p]->m_EndText.find("nothing heard from " + Expected) != std::string::npos);
        }
        else
        {
            CHECK(Machines[p]->m_EndText.empty() && Sides[p].Reached >= 800);
        }
    }
}

static void TestDeadLinkEnds()
{
    // The connection goes away for good mid-game (every packet lost after the
    // first second): both sides must end with a message, not wait forever
    printf("Session: the connection dies mid-game\n");
    SessionPair Pair;
    if (!Connect(Pair, 2, 0, 0, 0))
    {
        CHECK(!"connect");
        return;
    }
    Pair.Host->Link().SetSpikes(1, 0, 1200);
    Pair.Joiner->Link().SetSpikes(1, 0, 1200);
    CFakeMachine HostMachine("host", 1), JoinMachine("joiner", 1);
    SIDE Host = {&HostMachine, Pair.Host, 100000000, true, nullptr, true, 0, 0};
    SIDE Joiner = {&JoinMachine, Pair.Joiner, 100000000, true, nullptr, true, 0, 0};
    std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
    std::thread JoinThread(PlaySide, &Joiner);
    PlaySide(&Host);
    JoinThread.join();
    double Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
    printf("  ended after %.1f s\n  host: %s\n  joiner: %s\n", Seconds, HostMachine.m_EndText.c_str(), JoinMachine.m_EndText.c_str());
    CHECK(!HostMachine.m_EndText.empty() && !JoinMachine.m_EndText.empty());
    CHECK(Seconds < 20);
}

// A returning player's session against a host that dropped it: turned away
// with a wrong token, a live player's token or another ROM; let in with its own
static bool TryRejoin(Group & g, const std::vector<uint8_t> & Token, uint32_t Crc, std::shared_ptr<CNetplaySession> & Out, size_t & Peer, std::string & Why)
{
    NetAddress Address;
    NetParseAddress("127.0.0.1", g.Host->Link().LocalPort(), Address);
    Out.reset(new CNetplaySession(CNetplaySession::Role_Joiner));
    Out->SetRejoin(Token, Crc, Crc);
    if (!Out->Join(Address))
    {
        Why = "no join";
        return false;
    }
    double End = CNetplayLink::NowUs() + 9000000;
    bool Accepted = false, Started = false;
    CNetplaySession::Event e;
    while (CNetplayLink::NowUs() < End)
    {
        Accepted = g.Host->PollRejoin(Peer) || Accepted;
        while (Out->PollEvent(e))
        {
            if (e.Kind == CNetplaySession::Ev_Start && e.Flag)
            {
                Started = true;
            }
            if (e.Kind == CNetplaySession::Ev_Closed)
            {
                Why = e.Text;
                return false;
            }
        }
        if (Accepted && Started)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    Why = "timeout";
    return false;
}

static void TestRejoinSession()
{
    printf("Rejoin: only the dropped player gets back in\n");
    Group g;
    if (!ConnectGroup(g, 4, 2, 0, 0, 0))
    {
        CHECK(!"connect group");
        return;
    }
    std::vector<uint8_t> Token2 = g.Joiners[0]->RejoinToken(), Token3 = g.Joiners[1]->RejoinToken();
    CHECK(Token2.size() == (size_t)CNetplaySession::RejoinTokenSize && Token3.size() == Token2.size() && Token2 != Token3);
    size_t Peer = 99;
    CHECK(!g.Host->PollRejoin(Peer)); // nobody is missing
    std::shared_ptr<CNetplaySession> Back;
    std::string Why;
    // Nobody dropped: even the right token finds no way in
    CHECK(!TryRejoin(g, Token2, 0, Back, Peer, Why));
    g.Host->DropPeer(0, "test: dropped");
    std::vector<uint8_t> Wrong(Token2);
    Wrong[5] ^= 0x40;
    CHECK(!TryRejoin(g, Wrong, 0, Back, Peer, Why));
    printf("  wrong token: %s\n", Why.c_str());
    CHECK(Why.find("only a player who dropped out") != std::string::npos);
    CHECK(!TryRejoin(g, Token3, 0, Back, Peer, Why)); // a player who is still in
    CHECK(Why.find("only a player who dropped out") != std::string::npos);
    CHECK(!TryRejoin(g, Token2, 7, Back, Peer, Why)); // right token, other ROM
    printf("  other ROM: %s\n", Why.c_str());
    CHECK(Why.find("ROM") != std::string::npos);
    CHECK(!TryRejoin(g, std::vector<uint8_t>(), 0, Back, Peer, Why));
    Peer = 99;
    bool In = TryRejoin(g, Token2, 0, Back, Peer, Why);
    CHECK(In);
    if (In)
    {
        CHECK(Peer == 0 && g.Host->PeerPort(0) == 1);
        CHECK(g.Host->PeerLink(0).GetState() == CNetplayLink::State_Connected);
        CHECK(Back->Players() == 4 && Back->LocalPort() == 1 && Back->Seed() == g.Host->Seed() && Back->InputDelay() == 2);
        CHECK(Back->PlayerName(0) == "HostPlayer" && Back->PlayerName(3) == "Joiner3");
        CHECK(Back->RejoinToken() == Token2);
        // Back in: the same token opens nothing a second time
        std::shared_ptr<CNetplaySession> Again;
        CHECK(!TryRejoin(g, Token2, 0, Again, Peer, Why));
    }
    else
    {
        printf("  not let back in: %s\n", Why.c_str());
    }
}

// A whole rejoin through the game loops: P3's PC dies, the host drops it and
// the others play on; a new program with P3's token comes back, is handed the
// running game and plays in step with everyone from then on.
// Kind 1: the first program that comes back goes silent as soon as it is let
// in; the host gives up on it without a word and the next try gets in.
// Kind 2: the returned player's PC dies again later, and comes back again.
// Kind 3: everyone joined with the connect code, and so does the return.
static void TestRejoinLoop(uint32_t Delay, int Kind = 0)
{
    const uint64_t Ticks = Kind == 0 || Kind == 3 ? 2400 : 3300;
    printf("Rejoin, 4 players in real time (delay %u): P3's PC dies, P3 comes back%s\n", Delay,
           Kind == 1 ? " (the first try goes silent while loading)" : (Kind == 2 ? ", dies again and comes back again" : (Kind == 3 ? " with the connect code" : "")));
    CMatchServer Server;
    std::atomic<bool> StopServer(false);
    NetAddress ServerAddress;
    std::thread ServerThread;
    if (Kind == 3)
    {
        CHECK(Server.Open(0));
        NetParseAddress("127.0.0.1", Server.LocalPort(), ServerAddress);
        ServerThread = std::thread([&]() {
            while (!StopServer)
            {
                Server.Poll(5);
            }
        });
    }
    struct StopAtEnd
    {
        std::atomic<bool> & Stop;
        std::thread & Thread;
        ~StopAtEnd()
        {
            Stop = true;
            if (Thread.joinable())
            {
                Thread.join();
            }
        }
    } StopAtEnd = {StopServer, ServerThread};
    Group g;
    if (!ConnectGroup(g, 4, Delay, 0, 0, 0, Kind == 3 ? &ServerAddress : nullptr))
    {
        CHECK(!"connect group");
        return;
    }
    std::string Code = g.Code; // the one the player still has from the lobby
    static const char * const Names[] = {"host", "P2", "P3", "P4", "P3back", "P3again"};
    const uint64_t QuitTick = 400, SecondQuit = 1300;
    const int Final = Kind == 2 ? 5 : 4; // who plays P3 at the end
    std::vector<uint8_t> Token = g.Joiners[1]->RejoinToken();
    std::vector<std::unique_ptr<CFakeMachine>> Machines;
    std::vector<SIDE> Sides(6);
    std::vector<uint8_t> Save(0x20000, 0x5A);
    std::atomic<int> Done(0);
    for (int p = 0; p < 6; p++)
    {
        Machines.emplace_back(new CFakeMachine(Names[p], 0x1111u * (p + 1)));
        Machines[p]->m_ResimCostUs = 2400;
        if (p < 4)
        {
            (p == 0 ? g.Host->Link() : g.Joiners[p - 1]->Link()).SetSimulation(20, 4, 1);
        }
        else
        {
            // A new program starts with nothing of the old one's game
            Machines[p]->m_State.Acc = 0xDEAD + p;
            Machines[p]->m_LiveReads = 5000 * p;
        }
        bool Dies = p == 2 || (p == 4 && Kind == 2);
        SIDE Side = {Machines[p].get(), p == 0 ? g.Host : (p < 4 ? g.Joiners[p - 1] : nullptr), Ticks, true, p == 0 || p >= 4 ? nullptr : &Save, true, 0, 0, 0, 0, 0, Dies ? (p == 2 ? QuitTick : SecondQuit) : 0, Dies ? 2 : 0, 0, 0, 0, &Done, 4, 0, 0, 0, 0, 0, 0};
        Sides[p] = Side;
    }
    g.Host->SendSave(Save);
    std::vector<std::thread> Threads;
    for (int p = 1; p < 4; p++)
    {
        Threads.emplace_back(PlaySide, &Sides[p]);
    }
    std::string Why;
    std::vector<std::shared_ptr<CNetplaySession>> Tried;
    // Knocks until the host lets P3's token in (it refuses while it still
    // counts P3 as playing)
    auto Come = [&](int MaxTries) -> std::shared_ptr<CNetplaySession> {
        NetAddress Address;
        NetParseAddress("127.0.0.1", g.Host->Link().LocalPort(), Address);
        for (int Try = 0; Try < MaxTries; Try++)
        {
            std::shared_ptr<CNetplaySession> Back(new CNetplaySession(CNetplaySession::Role_Joiner));
            Back->SetRejoin(Token, 0, 0);
            Back->Link().SetSimulation(20, 4, 1);
            if (!(Kind == 3 ? Back->Link().JoinWithCode(ServerAddress, Code) : Back->Join(Address)))
            {
                Why = "no join";
                break;
            }
            CNetplaySession::Event e;
            double End = CNetplayLink::NowUs() + 8000000;
            bool Closed = false;
            while (CNetplayLink::NowUs() < End && !Closed)
            {
                while (Back->PollEvent(e))
                {
                    if (e.Kind == CNetplaySession::Ev_Start && e.Flag)
                    {
                        return Back;
                    }
                    if (e.Kind == CNetplaySession::Ev_Closed)
                    {
                        Closed = true;
                        Why = e.Text;
                        if (getenv("NETPLAY_TEST_WHY") != nullptr)
                        {
                            printf("  try %d: %s\n", Try, Why.c_str());
                        }
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            Tried.push_back(Back);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        return std::shared_ptr<CNetplaySession>();
    };
    int Returns = 0;
    Threads.emplace_back([&]() {
        // Long enough for the host to have given up on the dead PC
        std::this_thread::sleep_for(std::chrono::milliseconds((int)(QuitTick * 1000 / 60) + 6500));
        if (Kind == 1)
        {
            std::shared_ptr<CNetplaySession> Silent = Come(20);
            if (Silent)
            {
                Silent->Link().SetMute(true);
                Tried.push_back(Silent);
                printf("  the first program back went silent\n");
            }
        }
        for (int p = 4; p <= Final; p++)
        {
            Sides[p].Session = Come(60);
            if (!Sides[p].Session)
            {
                break;
            }
            Returns++;
            PlaySide(&Sides[p]);
            std::this_thread::sleep_for(std::chrono::milliseconds(6000));
        }
        if (Returns != Final - 3)
        {
            Done += 1; // nobody waits for a player who never came
        }
    });
    PlaySide(&Sides[0]);
    for (size_t i = 0; i < Threads.size(); i++)
    {
        Threads[i].join();
    }
    CHECK(Returns == Final - 3);
    if (Returns != Final - 3)
    {
        printf("  P3 was not let back in: %s\n", Why.c_str());
    }
    for (int p = 0; p <= Final; p++)
    {
        if (!Machines[p]->m_EndText.empty())
        {
            printf("  %s ended at tick %llu: %s\n", Names[p], (unsigned long long)Sides[p].Reached, Machines[p]->m_EndText.c_str());
        }
        if (p == 2 || (p == 4 && Kind == 2))
        {
            continue;
        }
        printf("  %-7s reached %llu, longest pause %.0f ms, %llu hashes matched\n", Names[p], (unsigned long long)Sides[p].Reached, Sides[p].LongestGapMs, (unsigned long long)Sides[p].HashesMatched);
        CHECK(Sides[p].Reached >= Ticks);
        CHECK(Sides[p].HashesMatched > 0);
        CHECK(Machines[p]->m_EndText.empty() || Sides[p].Reached >= Ticks);
        if (p < 4)
        {
            // Nobody waits for the returning player: the only pause is the
            // short one when the PC died
            CHECK(Sides[p].LongestGapMs < 900);
        }
        if (p != 0)
        {
            // Told once per return that P3 plays again (the returned player too)
            CHECK(Sides[p].Backs == (uint64_t)(p < 4 ? Final - 3 : 1));
        }
    }
    uint64_t First = Machines[4]->m_History.empty() ? 0 : Machines[4]->m_History.begin()->first;
    uint64_t Last = Machines[Final]->m_History.empty() ? 0 : Machines[Final]->m_History.begin()->first;
    printf("  P3 back in the game from tick %llu", (unsigned long long)First);
    printf(Kind == 2 ? ", and again from tick %llu\n" : "\n", (unsigned long long)Last);
    CHECK(First > QuitTick && Last >= First);
    if (Returns == Final - 3 && Kind != 3)
    {
        // The returned player and the other joiners send each other their
        // inputs directly again (new keys)
        uint64_t FromP2 = Sides[Final].Session->MeshReceivedFrom(1), FromP4 = Sides[Final].Session->MeshReceivedFrom(3);
        uint64_t AtP2 = g.Joiners[0]->MeshReceivedFrom(2), AtP4 = g.Joiners[2]->MeshReceivedFrom(2);
        printf("  direct packets: P3 got %llu from P2 and %llu from P4; P2 got %llu and P4 got %llu from P3\n", (unsigned long long)FromP2, (unsigned long long)FromP4, (unsigned long long)AtP2,
               (unsigned long long)AtP4);
        CHECK(FromP2 > 300 && FromP4 > 300 && AtP2 > 300 && AtP4 > 300);
        CHECK(AtP2 < Ticks - Last + 200); // counted from the new link on
    }
    CHECK(Machines[4]->m_Imports == 1 && Machines[Final]->m_Imports == 1);
    uint64_t Compared = 0, Different = 0, WithBack = 0;
    for (uint64_t Tick = 1; Tick + 18 < Ticks; Tick++)
    {
        bool Same = true, Any = false;
        uint64_t Value = 0;
        int Have = 0;
        for (int p = 0; p <= Final; p++)
        {
            if ((p == 2 && Tick + 40 >= QuitTick) || (p == 4 && Kind == 2 && Tick + 40 >= SecondQuit))
            {
                continue;
            }
            std::map<uint64_t, uint64_t>::iterator j = Machines[p]->m_History.find(Tick);
            if (j == Machines[p]->m_History.end())
            {
                continue;
            }
            Have++;
            WithBack += p == Final ? 1 : 0;
            if (!Any)
            {
                Any = true;
                Value = j->second;
            }
            else if (j->second != Value)
            {
                Same = false;
            }
        }
        if (Have < 2)
        {
            continue;
        }
        Compared++;
        if (!Same)
        {
            if (Different == 0)
            {
                printf("  first difference at tick %llu\n", (unsigned long long)Tick);
            }
            Different++;
        }
    }
    printf("  compared %llu ticks (%llu with the returned player), %llu different\n", (unsigned long long)Compared, (unsigned long long)WithBack, (unsigned long long)Different);
    CHECK(Different == 0);
    CHECK(Compared + 20 >= Ticks);
    CHECK(Last != 0 && WithBack + Last + 20 >= Ticks);
    // Nobody's buttons while P3 was away; the returned player's count again
    // in everyone's game
    for (int p = 0; p <= Final; p++)
    {
        uint64_t Away = 0, Back = 0;
        for (std::map<uint64_t, uint32_t>::iterator j = Machines[p]->m_Pads.begin(); p != 2 && j != Machines[p]->m_Pads.end(); j++)
        {
            Away += j->first > QuitTick + 60 && j->first + 60 < First && j->second != 0 ? 1 : 0;
            Back += j->first > Last + 120 && j->second != 0 ? 1 : 0;
        }
        if (p != 2 && !(p == 4 && Kind == 2))
        {
            printf("  %-7s saw P3's buttons pressed on %llu ticks while away, %llu after the return\n", Names[p], (unsigned long long)Away, (unsigned long long)Back);
            CHECK(Away == 0 && Back > 200);
        }
    }
}

static uint32_t Fnv(const std::vector<uint8_t> & Data)
{
    uint32_t Hash = 0x811C9DC5u;
    for (size_t i = 0; i < Data.size(); i++)
    {
        Hash = (Hash ^ Data[i]) * 0x01000193u;
    }
    return Hash;
}

// Pokemon Puzzle League always starts unlocked (NetplaySave)
static void TestPrepareSave()
{
    printf("Save prepared per game\n");
    // Another game: untouched, whatever is in it
    std::vector<uint8_t> Other(NetplaySave::FlashSize, 0x5A), Before = Other;
    CHECK(!NetplayPrepareSave("POKEMON STADIUM 2", Other) && Other == Before);
    std::vector<uint8_t> None;
    CHECK(!NetplayPrepareSave("POKEMON STADIUM 2", None) && None.empty());

    // No save: the game's own fresh save, unlocked (the image proven on the
    // test PC in two-copy runs; its bytes are pinned by this hash)
    std::vector<uint8_t> Fresh;
    CHECK(NetplayPrepareSave("PUZZLE LEAGUE N64", Fresh));
    CHECK(Fresh.size() == NetplaySave::FlashSize && Fnv(Fresh) == 0xBC42F795u);
    CHECK(NetplaySave::PuzzleSlotInUse(Fresh, 0) && !NetplaySave::PuzzleSlotInUse(Fresh, 1));
    CHECK(Fresh[0x14] == 8 && Fresh[0x0C] == 1 && Fresh[0x3700] == 0xFF && Fresh[0x36FF] == 0);
    // Already unlocked: nothing to do; the header's padded name works too
    std::vector<uint8_t> Again = Fresh;
    CHECK(!NetplayPrepareSave("PUZZLE LEAGUE N64   ", Again) && Again == Fresh);
    // An erased chip, a short file and junk all count as no save
    std::vector<uint8_t> Erased(NetplaySave::FlashSize, 0xFF), Short(100, 0), Junk(NetplaySave::FlashSize, 0x5A);
    CHECK(NetplayPrepareSave("PUZZLE LEAGUE N64", Erased) && Erased == Fresh);
    CHECK(NetplayPrepareSave("PUZZLE LEAGUE N64", Short) && Short == Fresh);
    CHECK(NetplayPrepareSave("PUZZLE LEAGUE N64", Junk) && Junk == Fresh);

    // A locked save with records in two slots (the game saved twice): both
    // slots are unlocked and nothing else changes
    std::vector<uint8_t> Locked = Fresh;
    Locked[0x14] = 0;
    Locked[0x0C] = 0;
    Locked[0x900] = 0x77; // somebody's record
    memcpy(&Locked[0x4000], &Locked[0], NetplaySave::PuzzleDataSize);
    Locked[0x4000] = 2; // save count
    std::vector<uint8_t> Expect = Locked;
    Expect[0x14] = Expect[0x4014] = 8;
    Expect[0x0C] = Expect[0x400C] = 1;
    CHECK(NetplayPrepareSave("PUZZLE LEAGUE N64", Locked) && Locked == Expect);
    CHECK(NetplaySave::PuzzleSlotInUse(Locked, 1) && !NetplaySave::PuzzleSlotInUse(Locked, 2) && !NetplaySave::PuzzleSlotInUse(Locked, 8) && !NetplaySave::PuzzleSlotInUse(Locked, -1));
    // A file cut off inside slot 1: slot 0 is still unlocked, nothing is read past the end
    std::vector<uint8_t> Cut(Expect.begin(), Expect.begin() + 0x4020);
    Cut[0x14] = 0;
    CHECK(NetplayPrepareSave("PUZZLE LEAGUE N64", Cut) && Cut.size() == 0x4020 && Cut[0x14] == 8);
}

// A game's memory patch goes in once, only over the exact stock words (NetplayRamPatch)
struct PATCH_MEMORY
{
    std::map<uint32_t, uint32_t> Words;
    int Reads, Writes;
    uint32_t FailWriteAt;

    static bool Read(void * Context, uint32_t Address, uint32_t & Value)
    {
        PATCH_MEMORY * Memory = (PATCH_MEMORY *)Context;
        Memory->Reads++;
        std::map<uint32_t, uint32_t>::iterator Found = Memory->Words.find(Address);
        if (Found == Memory->Words.end())
        {
            return false;
        }
        Value = Found->second;
        return true;
    }
    static bool Write(void * Context, uint32_t Address, uint32_t Value)
    {
        PATCH_MEMORY * Memory = (PATCH_MEMORY *)Context;
        if (Address == Memory->FailWriteAt)
        {
            return false;
        }
        Memory->Writes++;
        Memory->Words[Address] = Value;
        return true;
    }
};

static void TestRamPatch()
{
    printf("Game memory patch\n");
    const NetplayRamPatch::Word Words[] = {{0x80001000, 0x11111111}, {0x80001004, 0x22222222}, {0x80200000, 0x33333333}};
    const uint32_t Stock[] = {0xAAAA0001, 0xAAAA0002, 0xAAAA0003};
    uint64_t Hash = NetplayRamPatch::HashStart();
    for (int i = 0; i < 3; i++)
    {
        Hash = NetplayRamPatch::HashWord(Hash, Stock[i]);
    }
    NetplayRamPatch::Patch Patch = {Words, 3, Hash, {0x80300000, 0x80123456}};
    CHECK(NetplayRamPatch::HashWord(NetplayRamPatch::HashStart(), 0x61626364) == 0xFC179F83EE0724DDULL); // FNV-1a of "abcd"

    // The game has not loaded its code yet: nothing is written
    PATCH_MEMORY Memory;
    Memory.Reads = Memory.Writes = 0;
    Memory.FailWriteAt = 0;
    Memory.Words[0x80300000] = 0x80123456;
    Memory.Words[0x80001000] = 0;
    Memory.Words[0x80001004] = 0;
    Memory.Words[0x80200000] = 0;
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_NotReady && Memory.Writes == 0);
    // All but one word stock (another build of the game): still nothing
    Memory.Words[0x80001000] = Stock[0];
    Memory.Words[0x80001004] = Stock[1];
    Memory.Words[0x80200000] = Stock[2] ^ 0x100;
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_NotReady && Memory.Writes == 0);
    // Stock code, but the game is not running yet (the boot code is still
    // checking what it loaded): still nothing
    Memory.Words[0x80200000] = Stock[2];
    Memory.Words[0x80300000] = 0;
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_NotReady && Memory.Writes == 0);
    // Running: it goes in, all of it
    Memory.Words[0x80300000] = 0x80123456;
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_Applied && Memory.Writes == 3);
    CHECK(Memory.Words[0x80001000] == 0x11111111 && Memory.Words[0x80001004] == 0x22222222 && Memory.Words[0x80200000] == 0x33333333);
    // After that each call is one read and no write
    Memory.Reads = 0;
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_Present && Memory.Reads == 1 && Memory.Writes == 3);
    // A rollback to before the patch: it goes in again
    Memory.Words[0x80001000] = Stock[0];
    Memory.Words[0x80001004] = Stock[1];
    Memory.Words[0x80200000] = Stock[2];
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_Applied && Memory.Writes == 6);
    // Memory that cannot be read (a word outside RDRAM): nothing happens
    PATCH_MEMORY Small;
    Small.Reads = Small.Writes = 0;
    Small.FailWriteAt = 0;
    Small.Words[0x80001000] = Stock[0];
    Small.Words[0x80001004] = Stock[1];
    Small.Words[0x80300000] = 0x80123456;
    CHECK(NetplayRamPatch::Apply(Patch, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Small) == NetplayRamPatch::Result_NotReady && Small.Writes == 0);
    NetplayRamPatch::Patch Empty = {nullptr, 0, 0, {0, 0}};
    CHECK(NetplayRamPatch::Apply(Empty, PATCH_MEMORY::Read, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_NotReady);
    CHECK(NetplayRamPatch::Apply(Patch, nullptr, PATCH_MEMORY::Write, &Memory) == NetplayRamPatch::Result_NotReady);

    // Which games have one, and that the shipped table is sane: word-aligned
    // KSEG0 addresses inside 4 MB, no address twice
    CHECK(NetplayRamPatch::ForGame("POKEMON STADIUM 2") == nullptr && NetplayRamPatch::ForGame("") == nullptr);
    CHECK(NetplayRamPatch::ForGame("PUZZLE LEAGUE N64 2") == nullptr && NetplayRamPatch::ForGame("PUZZLE LEAGUE") == nullptr);
    const NetplayRamPatch::Patch * Shipped = NetplayRamPatch::ForGame("PUZZLE LEAGUE N64");
    CHECK(Shipped != nullptr && Shipped == NetplayRamPatch::ForGame("PUZZLE LEAGUE N64   "));
    if (Shipped != nullptr)
    {
        std::map<uint32_t, int> Seen;
        bool Sane = Shipped->Count > 0 && Shipped->StockHash != 0 && (Shipped->Started.Address & 3) == 0 && Shipped->Started.Address >= 0x80000400 && Shipped->Started.Address < 0x80400000 && Shipped->Started.Value != 0;
        for (size_t i = 0; i < Shipped->Count; i++)
        {
            uint32_t Address = Shipped->Words[i].Address;
            Sane = Sane && (Address & 3) == 0 && Address >= 0x80000400 && Address < 0x80400000 && Seen[Address]++ == 0;
        }
        CHECK(Sane);
    }
}

int main(int argc, char ** argv)
{
    bool Quick = argc > 1 && strcmp(argv[1], "quick") == 0;
    setvbuf(stdout, nullptr, _IOLBF, 0); // results show as they come, also into a file
    if (argc > 1 && strcmp(argv[1], "patch") == 0)
    {
        // Just the game memory patch checks
        TestRamPatch();
        printf(g_Failures == 0 ? "Patch checks passed\n" : "%d patch check(s) FAILED\n", g_Failures);
        return g_Failures == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "save") == 0)
    {
        // Just the per-game save preparation (a second or so)
        TestPrepareSave();
        printf(g_Failures == 0 ? "Save checks passed\n" : "%d save check(s) FAILED\n", g_Failures);
        return g_Failures == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "smooth") == 0)
    {
        // "smooth [players] [delay] [ticks]": the smoothness benchmark
        setvbuf(stdout, nullptr, _IOLBF, 0);
        TestSmooth(argc > 2 ? atoi(argv[2]) : 0, argc > 3 ? (uint32_t)atoi(argv[3]) : 99, argc > 4 ? (uint64_t)atoi(argv[4]) : 1800);
        return g_Failures == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "rejoin") == 0)
    {
        // "rejoin [delay] [kind]": a dropped player comes back into the running game
        TestRejoinLoop(argc > 2 ? (uint32_t)atoi(argv[2]) : 0, argc > 3 ? atoi(argv[3]) : 0);
        printf(g_Failures == 0 ? "Rejoin run passed\n" : "%d rejoin check(s) FAILED\n", g_Failures);
        return g_Failures == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "fuzz") == 0)
    {
        // "fuzz [first seed] [count]": random chaos cases
        TestChaosFuzz(argc > 2 ? (uint32_t)atoi(argv[2]) : 1, argc > 3 ? atoi(argv[3]) : 10);
        printf(g_Failures == 0 ? "All fuzz runs passed\n" : "%d fuzz check(s) FAILED\n", g_Failures);
        return g_Failures == 0 ? 0 : 1;
    }
    if (argc > 1 && strncmp(argv[1], "chaos", 5) == 0)
    {
        // "chaos": the chaos runs only; "chaos-long": six times as long
        TestChaos(strcmp(argv[1], "chaos-long") == 0);
        printf(g_Failures == 0 ? "All chaos runs passed\n" : "%d chaos check(s) FAILED\n", g_Failures);
        return g_Failures == 0 ? 0 : 1;
    }
    TestInputs();
    TestPrepareSave();
    TestRamPatch();
    TestTapHold();
    TestHints();
    TestRejoinSession();
    TestWire();
    TestDtls();
    TestLinkAndLobby();
    TestConnectCode();
    TestServerLimits();
    TestDeadLinkEnds();
    const Scenario Scenarios[] = {
        {"LAN", 2, 1, 0, 0, 3000, false},
        {"no delay, 30 ms lag", 0, 30, 0, 0, 3000, false},
        {"default delay, 50 ms lag, jitter and loss", 2, 50, 15, 5, 3000, false},
        {"delay 1, 70 ms lag, 10% loss", 1, 70, 10, 10, 2000, false},
        {"real time, 40 ms lag", 2, 40, 8, 2, 600, true},
        {"real time, one player on bad Wi-Fi", 2, 80, 25, 5, 1200, true, true, 4, 300, 150},
        {"lag spikes both ways", 2, 30, 5, 1, 3000, false, false, 3, 250, 100},
        {"real time, lag spikes both ways", 2, 30, 5, 1, 1500, true, false, 5, 300, 150},
    };
    for (size_t i = 0; i < sizeof(Scenarios) / sizeof(Scenarios[0]); i++)
    {
        if (Quick && Scenarios[i].Paced)
        {
            continue;
        }
        // NETPLAY_TEST_ONLY="part of a session name": run just those
        const char * Only = getenv("NETPLAY_TEST_ONLY");
        if (Only != nullptr && strstr(Scenarios[i].Name, Only) == nullptr)
        {
            continue;
        }
        RunScenario(Scenarios[i]);
    }
    struct GroupCase
    {
        const char * Name;
        int Players;
        uint32_t Delay;
        double LagMs, JitterMs, LossPercent;
        uint64_t Ticks;
        bool Paced;
    };
    const GroupCase Groups[] = {
        {"LAN", 3, 2, 1, 0, 0, 2000, false},
        {"30 ms lag, jitter and loss", 4, 2, 30, 8, 3, 3000, false},
        {"no delay, 50 ms lag", 4, 0, 50, 5, 1, 2000, false},
        {"real time, 40 ms lag", 4, 2, 40, 8, 2, 900, true},
        {"real time, very bad links (80 ms, 10% loss), delay 6", 4, 6, 80, 30, 10, 1800, true},
    };
    for (size_t i = 0; i < sizeof(Groups) / sizeof(Groups[0]); i++)
    {
        const char * Only = getenv("NETPLAY_TEST_ONLY");
        if ((Quick && Groups[i].Paced) || (Only != nullptr && strstr(Groups[i].Name, Only) == nullptr && strstr("players", Only) == nullptr))
        {
            continue;
        }
        RunGroupScenario(Groups[i].Name, Groups[i].Players, Groups[i].Delay, Groups[i].LagMs, Groups[i].JitterMs, Groups[i].LossPercent, Groups[i].Ticks, Groups[i].Paced);
    }
    TestGroupWithCode(Quick);
    {
        const char * Only = getenv("NETPLAY_TEST_ONLY");
        if (Only == nullptr || strstr("boot script", Only) != nullptr)
        {
            TestBootScript();
        }
    }
    TestGroupDesync();
    TestGroupFreeze(0);
    TestGroupFreeze(2);
    if (!Quick && getenv("NETPLAY_TEST_ONLY") == nullptr)
    {
        // Two of the chaos cases; "netplay_test chaos" runs them all
        TestChaos(false, "PC dies mid-match");
        TestChaos(false, "two joiners go");
        TestChaos(false, "freezes for 2 s");
        TestRejoinLoop(0);
        TestRejoinLoop(2, 2);
    }
    TestDesyncDetected();
    printf(g_Failures == 0 ? "All netplay tests passed\n" : "%d netplay check(s) FAILED\n", g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
