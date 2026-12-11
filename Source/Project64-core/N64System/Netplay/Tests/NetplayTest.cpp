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
#include "NetplaySession.h"
#include "NetplayWire.h"
#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    NetplayInputPacket In;
    In.FirstTick = 1234567890123ULL;
    for (uint32_t i = 0; i < 10; i++)
    {
        In.Inputs.push_back(0x01020304u * i);
    }
    In.AckTick = 42;
    In.LiveTick = 99;
    In.PositionMilli = 98500;
    In.SentUs = 5555;
    In.HashTick = 90;
    In.Hash = 0xDEADBEEFCAFEF00DULL;
    std::vector<uint8_t> Data;
    CNetplaySession::EncodeInputPacket(In, Data);
    NetplayInputPacket Out;
    CHECK(CNetplaySession::DecodeInputPacket(Data, Out));
    CHECK(Out.FirstTick == In.FirstTick && Out.Inputs == In.Inputs && Out.AckTick == 42 && Out.LiveTick == 99 && Out.PositionMilli == 98500);
    CHECK(Out.HashTick == 90 && Out.Hash == In.Hash);
    Data.resize(Data.size() - 3);
    CHECK(!CNetplaySession::DecodeInputPacket(Data, Out));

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
    std::string Code = Pair.Host->Link().SecurityCode();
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

    // Leaving is noticed
    Pair.Joiner->Leave("test over");
    CNetplaySession::Event e;
    CHECK(WaitEvent(*Pair.Host, CNetplaySession::Ev_Closed, e));
    CHECK(e.Text.find("test over") != std::string::npos);

    // A second joiner is turned away while the lobby is full
    SessionPair Full;
    CHECK(Connect(Full, 2, 0, 0, 0));
    CNetplaySession Third(CNetplaySession::Role_Joiner);
    NetAddress Address;
    NetParseAddress("127.0.0.1", Full.Host->Link().LocalPort(), Address);
    Third.Join(Address);
    CHECK(WaitEvent(Third, CNetplaySession::Ev_Closed, e));
    CHECK(e.Text.find("full") != std::string::npos);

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
    CHECK(Host.Link().HostWithCode(0, ServerAddress));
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
    CHECK(!Host.Link().SecurityCode().empty() && Host.Link().SecurityCode() == Joiner.Link().SecurityCode());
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
    CHECK(RelayHost.Link().HostWithCode(0, ServerAddress));
    std::string RelayCode;
    for (int i = 0; i < 500 && RelayCode.empty(); i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        RelayCode = RelayHost.Link().ConnectCode();
    }
    CHECK(RelayJoiner.Link().JoinWithCode(ServerAddress, RelayCode));
    CHECK(WaitEvent(RelayJoiner, CNetplaySession::Ev_Connected, e));
    CHECK(WaitEvent(RelayHost, CNetplaySession::Ev_Connected, e));
    CHECK(RelayJoiner.Link().Relayed() && RelayHost.Link().Relayed());
    CHECK(!RelayHost.Link().SecurityCode().empty() && RelayHost.Link().SecurityCode() == RelayJoiner.Link().SecurityCode());
    NetplayPeerInfo Info;
    Info.Nickname = "ThroughRelay";
    RelayJoiner.SendInfo(Info);
    CHECK(WaitEvent(RelayHost, CNetplaySession::Ev_PeerInfo, e) && e.Info.Nickname == "ThroughRelay");
    CHECK(Server.RelayCount() >= 1);
    RelayJoiner.Leave("test over");
    CHECK(WaitEvent(RelayHost, CNetplaySession::Ev_Closed, e));

    // "Hide my IP" on one side: the server shares no addresses, both go
    // through the relay, and neither link holds the other's real address
    for (int HideSide = 0; HideSide < 2; HideSide++)
    {
        CNetplaySession HideHost(CNetplaySession::Role_Host);
        HideHost.Link().SetHideAddress(HideSide == 0);
        CHECK(HideHost.Link().HostWithCode(0, ServerAddress));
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
        CHECK(HideJoiner.Link().Relayed() && HideHost.Link().Relayed());
        CHECK(NetplayMatch::IsHiddenPeerAddress(HideHost.Link().PeerAddress()));
        CHECK(NetplayMatch::IsHiddenPeerAddress(HideJoiner.Link().PeerAddress()));
        CHECK(!HideHost.Link().SecurityCode().empty() && HideHost.Link().SecurityCode() == HideJoiner.Link().SecurityCode());
        Info.Nickname = "Hidden";
        HideJoiner.SendInfo(Info);
        CHECK(WaitEvent(HideHost, CNetplaySession::Ev_PeerInfo, e) && e.Info.Nickname == "Hidden");
        HideJoiner.Leave("test over");
        CHECK(WaitEvent(HideHost, CNetplaySession::Ev_Closed, e));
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
        }
        else
        {
            m_State.Acc = (m_State.Acc + 0x9E3779B97F4A7C15ULL) * 0x100000001B3ULL;
        }
        m_State.Memory[m_State.Acc % 64] += (uint32_t)(m_State.Acc >> 40);
        m_History[m_Loop->Tick()] = m_State.Acc;
    }

    const char * m_Name;
    uint32_t m_InputSeed;
    uint64_t m_LiveReads;
    bool m_PadRead;
    int m_ResimCostUs;
    CNetplayLoop * m_Loop;
    STATE m_State;
    std::string m_EndText;
    std::map<uint64_t, uint64_t> m_History; // final timeline: tick -> state after its work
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
    // Time sync over the last 4 seconds (one hiccup period in the spike
    // tests): the value closest to even is kept, so a run that happens to
    // end just after a hiccup still shows whether it settled in between
    std::deque<double> Recent;
    while (Loop.LiveTick() < Side->Ticks && !Loop.Ended())
    {
        Side->Machine->RunOneTick();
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

int main(int argc, char ** argv)
{
    bool Quick = argc > 1 && strcmp(argv[1], "quick") == 0;
    TestInputs();
    TestTapHold();
    TestWire();
    TestDtls();
    TestLinkAndLobby();
    TestConnectCode();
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
    TestDesyncDetected();
    printf(g_Failures == 0 ? "All netplay tests passed\n" : "%d netplay check(s) FAILED\n", g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
