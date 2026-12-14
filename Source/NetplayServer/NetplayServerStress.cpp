// Stress test for the connect-code server: many made-up players at once, in
// lobbies of mixed sizes, each speaking the server's real protocol. Hosts
// get codes, joiners look them up, and then every player sends game-sized
// packets through the server's relay (the heaviest case: as if no router
// let two players talk directly). Reports how many lobbies and joins
// worked, packets lost, and how long the relay took.
//
// Linux only (it can send from many 127.x.x.x addresses to look like many
// homes). Build: sh build.sh stress   Run: ./netplay-server-stress --help
#include "NetplayMatch.h"
#include "NetplayWire.h"
#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

using namespace NetplayMatch;

namespace
{
double NowUs()
{
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct OPTIONS
{
    std::string Server = "127.0.0.1";
    int Port = DefaultPort;
    int Players = 30;
    std::vector<int> Mix = {2, 3, 4};
    int Rate = 60;  // packets a second, each way, per host-joiner pair
    int Size = 160; // bytes of each relayed packet
    int Seconds = 60;
    // home: two players per address (two players in one home, the most the
    // server's per-address limits are sized for); player: one address
    // each; lobby: one address per lobby; one: every player from one
    // address (past 16 or so players the server refuses some, by design)
    std::string Addresses = "home";
    int ServerPid = 0;
};

struct PAIR
{
    int Host, Joiner; // player numbers
    uint32_t Token = 0;
    uint32_t NextSeq[2] = {0, 0}; // 0: host to joiner, 1: joiner to host
    uint64_t Sent[2] = {0, 0}, Got[2] = {0, 0}, Late[2] = {0, 0};
    double NextSendUs = 0;
};

struct PLAYER
{
    int Fd = -1;
    uint32_t Ip = 0; // host order
    int Lobby = 0;
    bool IsHost = false;
    std::string Fingerprint;
    // Host: its code; joiner: the code it looks up
    std::string Code;
    double LastAskUs = 0, FirstAskUs = 0, DoneUs = 0;
    bool Done = false;
    std::string Refused;
    int LogParts = -1;
    bool LogDone = false;
};

struct LOBBY
{
    int Size;
    int Host;
    std::vector<int> Players;
    std::vector<int> Pairs;
};

std::vector<double> g_LatencyUs;

void Send(PLAYER & Player, const sockaddr_in & To, const std::vector<uint8_t> & Packet)
{
    sendto(Player.Fd, Packet.data(), Packet.size(), 0, (const sockaddr *)&To, sizeof(To));
}

std::string MakeFingerprint(int i)
{
    char Text[65];
    for (int c = 0; c < 64; c++)
    {
        Text[c] = "0123456789abcdef"[(i * 7 + c * 13) & 15];
    }
    Text[64] = 0;
    return Text;
}

void Usage(const char * Name)
{
    printf("usage: %s [--server ADDR] [--port N] [--players N] [--mix 2,3,4] [--rate PKT_PER_S]\n"
           "          [--size BYTES] [--seconds N] [--addresses home|player|lobby|one] [--server-pid PID]\n"
           "Lobby sizes cycle through --mix until --players are placed (the last lobby may be smaller).\n"
           "--addresses: home = two players per address (default). All but 'one' need the server on this\n"
           "machine (127.x.x.x senders).\n",
           Name);
}

double CpuSeconds(int Pid)
{
    char Path[64];
    snprintf(Path, sizeof(Path), "/proc/%d/stat", Pid);
    FILE * File = fopen(Path, "r");
    if (File == nullptr)
    {
        return -1;
    }
    char Buffer[1024];
    size_t Got = fread(Buffer, 1, sizeof(Buffer) - 1, File);
    fclose(File);
    Buffer[Got] = 0;
    const char * p = strrchr(Buffer, ')');
    if (p == nullptr)
    {
        return -1;
    }
    unsigned long long UTime = 0, STime = 0;
    // Fields after the name: state is 3, utime 14, stime 15
    if (sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &UTime, &STime) != 2)
    {
        return -1;
    }
    return (double)(UTime + STime) / sysconf(_SC_CLK_TCK);
}
} // namespace

int main(int argc, char ** argv)
{
    OPTIONS o;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        const char * v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (a == "--help" || v == nullptr)
        {
            Usage(argv[0]);
            return a == "--help" ? 0 : 2;
        }
        i++;
        if (a == "--server")
            o.Server = v;
        else if (a == "--port")
            o.Port = atoi(v);
        else if (a == "--players")
            o.Players = atoi(v);
        else if (a == "--rate")
            o.Rate = atoi(v);
        else if (a == "--size")
            o.Size = std::max(32, std::min(1200, atoi(v)));
        else if (a == "--seconds")
            o.Seconds = atoi(v);
        else if (a == "--addresses")
            o.Addresses = v;
        else if (a == "--server-pid")
            o.ServerPid = atoi(v);
        else if (a == "--mix")
        {
            o.Mix.clear();
            for (const char * p = v; *p != 0;)
            {
                int n = atoi(p);
                if (n >= 2 && n <= 4)
                {
                    o.Mix.push_back(n);
                }
                const char * Comma = strchr(p, ',');
                p = Comma != nullptr ? Comma + 1 : p + strlen(p);
            }
        }
        else
        {
            Usage(argv[0]);
            return 2;
        }
    }
    if (o.Mix.empty() || o.Players < 2 || o.Rate < 0)
    {
        Usage(argv[0]);
        return 2;
    }
    sockaddr_in Server;
    memset(&Server, 0, sizeof(Server));
    Server.sin_family = AF_INET;
    Server.sin_port = htons((uint16_t)o.Port);
    if (inet_pton(AF_INET, o.Server.c_str(), &Server.sin_addr) != 1)
    {
        fprintf(stderr, "--server must be an IPv4 address\n");
        return 2;
    }

    // Lobbies and players
    std::vector<LOBBY> Lobbies;
    std::vector<PLAYER> Players;
    std::vector<PAIR> Pairs;
    for (int Placed = 0, m = 0; Placed < o.Players; m++)
    {
        int Size = std::min(o.Mix[m % o.Mix.size()], o.Players - Placed);
        if (Size < 2)
        {
            // One left over: add to the previous lobby if it has room
            if (!Lobbies.empty() && Lobbies.back().Size < 4)
            {
                Lobbies.back().Size++;
                Placed++;
                continue;
            }
            break;
        }
        LOBBY Lobby;
        Lobby.Size = Size;
        Lobby.Host = -1;
        Lobbies.push_back(Lobby);
        Placed += Size;
    }
    for (size_t l = 0; l < Lobbies.size(); l++)
    {
        for (int s = 0; s < Lobbies[l].Size; s++)
        {
            PLAYER Player;
            Player.Lobby = (int)l;
            Player.IsHost = s == 0;
            Player.Fingerprint = MakeFingerprint((int)Players.size());
            int n = (int)Players.size();
            if (o.Addresses == "one")
                Player.Ip = 0;
            else if (o.Addresses == "home")
                Player.Ip = 0x7F000000u | (uint32_t)(10 + (n / 2) / 250) << 8 | (uint32_t)(1 + (n / 2) % 250);
            else if (o.Addresses == "player")
                Player.Ip = 0x7F000000u | (uint32_t)(10 + n / 250) << 8 | (uint32_t)(1 + n % 250);
            else
                Player.Ip = 0x7F000000u | (uint32_t)(10 + l / 250) << 8 | (uint32_t)(1 + l % 250);
            if (s == 0)
            {
                Lobbies[l].Host = n;
            }
            else
            {
                PAIR Pair;
                Pair.Host = Lobbies[l].Host;
                Pair.Joiner = n;
                Lobbies[l].Pairs.push_back((int)Pairs.size());
                Pairs.push_back(Pair);
            }
            Lobbies[l].Players.push_back(n);
            Players.push_back(Player);
        }
    }
    for (size_t i = 0; i < Players.size(); i++)
    {
        PLAYER & Player = Players[i];
        Player.Fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in Local;
        memset(&Local, 0, sizeof(Local));
        Local.sin_family = AF_INET;
        Local.sin_addr.s_addr = htonl(Player.Ip == 0 ? INADDR_ANY : Player.Ip);
        if (Player.Fd < 0 || bind(Player.Fd, (const sockaddr *)&Local, sizeof(Local)) != 0)
        {
            fprintf(stderr, "could not open a socket for player %d: %s\n", (int)i, strerror(errno));
            return 1;
        }
        fcntl(Player.Fd, F_SETFL, fcntl(Player.Fd, F_GETFL, 0) | O_NONBLOCK);
        int Buffer = 1 << 20;
        setsockopt(Player.Fd, SOL_SOCKET, SO_RCVBUF, &Buffer, sizeof(Buffer));
        setsockopt(Player.Fd, SOL_SOCKET, SO_SNDBUF, &Buffer, sizeof(Buffer));
    }
    int Sizes[5] = {0, 0, 0, 0, 0};
    for (size_t l = 0; l < Lobbies.size(); l++)
    {
        Sizes[Lobbies[l].Size]++;
    }
    printf("%d players in %d lobbies (%d of 2, %d of 3, %d of 4), addresses: %s; relay %d packets/s each way per pair, %d bytes, %d s\n", (int)Players.size(),
           (int)Lobbies.size(), Sizes[2], Sizes[3], Sizes[4], o.Addresses.c_str(), o.Rate, o.Size, o.Seconds);
    fflush(stdout);

    std::vector<pollfd> Polls(Players.size());
    for (size_t i = 0; i < Players.size(); i++)
    {
        Polls[i].fd = Players[i].Fd;
        Polls[i].events = POLLIN;
    }
    double Start = NowUs();
    double TrafficStart = 0, TrafficEnd = 0, End = 0;
    double LastKeepaliveUs = Start, LastReportUs = Start;
    int Phase = 0; // 0: hosts register, 1: joiners look up, 2: relay traffic, 3: log requests, 4: done
    double PhaseStart = Start;
    uint8_t Buffer[2048];
    double CpuStart = o.ServerPid > 0 ? CpuSeconds(o.ServerPid) : -1, CpuAtTraffic = -1, CpuAtTrafficEnd = -1;
    uint64_t RelayBytesSent = 0;
    int Failures = 0;

    for (;;)
    {
        double Now = NowUs();
        // Hosts: register until they have a code, then keep alive
        for (size_t i = 0; i < Players.size(); i++)
        {
            PLAYER & Player = Players[i];
            bool Keepalive = Player.IsHost && Player.Done && Now - LastKeepaliveUs >= KeepaliveMs * 1000.0;
            if (Player.IsHost && ((!Player.Done && Now - Player.LastAskUs >= 1000000.0) || Keepalive) && Player.Refused.empty())
            {
                if (Player.FirstAskUs == 0)
                {
                    Player.FirstAskUs = Now;
                }
                Player.LastAskUs = Now;
                std::vector<uint8_t> Packet;
                CNetWriter w(Packet);
                w.U8(Pkt_Register);
                w.U16(Version);
                w.Str(Player.Code);
                w.Str(Player.Fingerprint);
                w.Str(std::string());
                w.U8(Flag_HideAddress); // relay only: the heaviest case
                Send(Player, Server, Packet);
            }
            if (Phase >= 1 && !Player.IsHost && !Player.Done && Player.Refused.empty() && Now - Player.LastAskUs >= 1000000.0)
            {
                if (Player.FirstAskUs == 0)
                {
                    Player.FirstAskUs = Now;
                }
                Player.LastAskUs = Now;
                Player.Code = Players[Lobbies[Player.Lobby].Host].Code;
                std::vector<uint8_t> Packet;
                CNetWriter w(Packet);
                w.U8(Pkt_Lookup);
                w.U16(Version);
                w.Str(Player.Code);
                w.Str(Player.Fingerprint);
                w.Str(std::string());
                w.U8(Flag_HideAddress);
                Send(Player, Server, Packet);
            }
            if (Phase == 3 && !Player.LogDone && Now - Player.LastAskUs >= 1000000.0)
            {
                Player.LastAskUs = Now;
                std::vector<uint8_t> Packet;
                CNetWriter w(Packet);
                w.U8(Pkt_LogRequest);
                w.U16(Version);
                w.Str(Players[Lobbies[Player.Lobby].Host].Code);
                Send(Player, Server, Packet);
            }
        }
        if (Now - LastKeepaliveUs >= KeepaliveMs * 1000.0)
        {
            LastKeepaliveUs = Now;
        }
        // Relay traffic, paced per pair
        if (Phase == 2 && o.Rate > 0)
        {
            double Step = 1000000.0 / o.Rate;
            for (size_t p = 0; p < Pairs.size(); p++)
            {
                PAIR & Pair = Pairs[p];
                if (Pair.Token == 0)
                {
                    continue;
                }
                if (Pair.NextSendUs == 0)
                {
                    Pair.NextSendUs = Now + Step * p / Pairs.size();
                }
                // Catch up at most a few packets after a slow loop
                for (int Burst = 0; Burst < 4 && Pair.NextSendUs <= Now; Burst++)
                {
                    Pair.NextSendUs += Step;
                    for (int Dir = 0; Dir < 2; Dir++)
                    {
                        std::vector<uint8_t> Packet;
                        CNetWriter w(Packet);
                        w.U8(Pkt_Relay);
                        w.U16(Version);
                        w.U32(Pair.Token);
                        w.U8((uint8_t)Dir);
                        w.U32(Pair.NextSeq[Dir]++);
                        w.U64((uint64_t)Now);
                        Packet.resize(o.Size, 0x5A);
                        Send(Players[Dir == 0 ? Pair.Host : Pair.Joiner], Server, Packet);
                        Pair.Sent[Dir]++;
                        RelayBytesSent += Packet.size();
                    }
                }
                if (Pair.NextSendUs < Now - 100000)
                {
                    Pair.NextSendUs = Now; // fell far behind: skip rather than burst
                }
            }
        }

        poll(Polls.data(), Polls.size(), Phase == 2 ? 1 : 20);
        Now = NowUs();
        for (size_t i = 0; i < Players.size(); i++)
        {
            PLAYER & Player = Players[i];
            for (;;)
            {
                ssize_t Got = recv(Player.Fd, Buffer, sizeof(Buffer), 0);
                if (Got < 0)
                {
                    break;
                }
                CNetReader r(Buffer, (size_t)Got);
                uint8_t Type = r.U8();
                r.U16();
                if (Type == Pkt_Registered)
                {
                    std::string Code = r.Str();
                    if (!Player.Done)
                    {
                        Player.Done = true;
                        Player.DoneUs = Now;
                        Player.Code = Code;
                    }
                }
                else if (Type == Pkt_Refused)
                {
                    Player.Refused = r.Str();
                }
                else if (Type == Pkt_NotFound)
                {
                    r.Str();
                    Player.Refused = "not found: " + r.Str();
                }
                else if (Type == Pkt_Found && !Player.Done)
                {
                    r.Str();
                    r.Str();
                    r.Str();
                    r.Str();
                    uint32_t Token = r.U32();
                    for (size_t p = 0; p < Pairs.size(); p++)
                    {
                        if (Pairs[p].Joiner == (int)i)
                        {
                            Pairs[p].Token = Token;
                        }
                    }
                    Player.Done = true;
                    Player.DoneUs = Now;
                }
                else if (Type == Pkt_Relay)
                {
                    uint32_t Token = r.U32();
                    uint8_t Dir = r.U8();
                    r.U32();
                    uint64_t SentUs = r.U64();
                    if (r.Bad() || Dir > 1)
                    {
                        continue;
                    }
                    for (size_t p = 0; p < Pairs.size(); p++)
                    {
                        PAIR & Pair = Pairs[p];
                        if (Pair.Token == Token && (Dir == 0 ? Pair.Joiner : Pair.Host) == (int)i)
                        {
                            Pair.Got[Dir]++;
                            double Latency = Now - (double)SentUs;
                            Pair.Late[Dir] += Latency > 50000 ? 1 : 0;
                            if (g_LatencyUs.size() < 20000000)
                            {
                                g_LatencyUs.push_back(Latency);
                            }
                        }
                    }
                }
                else if (Type == Pkt_LogLines)
                {
                    r.Str();
                    r.U8();
                    uint8_t Parts = r.U8();
                    if (!r.Bad())
                    {
                        Player.LogParts = Parts;
                        Player.LogDone = true;
                    }
                }
            }
        }

        // Phases
        int HostsDone = 0, HostsAll = 0, JoinersDone = 0, JoinersAll = 0, Stuck = 0, LogsDone = 0;
        for (size_t i = 0; i < Players.size(); i++)
        {
            (Players[i].IsHost ? HostsAll : JoinersAll)++;
            (Players[i].IsHost ? HostsDone : JoinersDone) += Players[i].Done ? 1 : 0;
            Stuck += Players[i].Refused.empty() ? 0 : 1;
            LogsDone += Players[i].LogDone ? 1 : 0;
        }
        if (Phase == 0 && (HostsDone + Stuck >= HostsAll || Now - PhaseStart > 15000000.0))
        {
            printf("hosts: %d of %d got a code in %.2f s\n", HostsDone, HostsAll, (Now - PhaseStart) / 1e6);
            Phase = 1;
            PhaseStart = Now;
        }
        else if (Phase == 1 && (JoinersDone + Stuck >= JoinersAll || Now - PhaseStart > 15000000.0))
        {
            printf("joiners: %d of %d found their lobby in %.2f s\n", JoinersDone, JoinersAll, (Now - PhaseStart) / 1e6);
            Failures += HostsAll - HostsDone + JoinersAll - JoinersDone;
            Phase = 2;
            PhaseStart = TrafficStart = Now;
            CpuAtTraffic = o.ServerPid > 0 ? CpuSeconds(o.ServerPid) : -1;
            fflush(stdout);
        }
        else if (Phase == 2 && Now - PhaseStart > o.Seconds * 1e6)
        {
            TrafficEnd = Now;
            CpuAtTrafficEnd = o.ServerPid > 0 ? CpuSeconds(o.ServerPid) : -1;
            Phase = 3;
            PhaseStart = Now;
            for (size_t i = 0; i < Players.size(); i++)
            {
                Players[i].LastAskUs = 0;
            }
        }
        else if (Phase == 3 && (LogsDone >= (int)Players.size() || Now - PhaseStart > 10000000.0))
        {
            printf("bug-report log requests: %d of %d answered\n", LogsDone, (int)Players.size());
            Failures += (int)Players.size() - LogsDone;
            End = Now;
            break;
        }
        if (Phase == 2 && Now - LastReportUs >= 10000000.0)
        {
            LastReportUs = Now;
            uint64_t Sent = 0, Got = 0;
            for (size_t p = 0; p < Pairs.size(); p++)
            {
                Sent += Pairs[p].Sent[0] + Pairs[p].Sent[1];
                Got += Pairs[p].Got[0] + Pairs[p].Got[1];
            }
            printf("  %3.0f s: %llu relayed packets sent, %llu arrived\n", (Now - TrafficStart) / 1e6, (unsigned long long)Sent, (unsigned long long)Got);
            fflush(stdout);
        }
    }
    // Packets still in flight at the end
    double Drain = NowUs();
    (void)Drain;

    uint64_t Sent = 0, Got = 0, Late = 0;
    int DeadPairs = 0;
    for (size_t p = 0; p < Pairs.size(); p++)
    {
        for (int Dir = 0; Dir < 2; Dir++)
        {
            Sent += Pairs[p].Sent[Dir];
            Got += Pairs[p].Got[Dir];
            Late += Pairs[p].Late[Dir];
        }
        DeadPairs += Pairs[p].Token == 0 || Pairs[p].Got[0] == 0 || Pairs[p].Got[1] == 0 ? 1 : 0;
    }
    double Seconds = (TrafficEnd - TrafficStart) / 1e6;
    std::sort(g_LatencyUs.begin(), g_LatencyUs.end());
    auto Pct = [](double q) {
        return g_LatencyUs.empty() ? 0.0 : g_LatencyUs[std::min(g_LatencyUs.size() - 1, (size_t)(q * g_LatencyUs.size()))] / 1000.0;
    };
    double Loss = Sent == 0 ? 0 : 100.0 * (double)(Sent - std::min(Sent, Got)) / (double)Sent;
    printf("relay: %d pairs (%d with no traffic both ways), %llu packets sent, %llu arrived (%.3f%% lost), %llu over 50 ms\n", (int)Pairs.size(), DeadPairs,
           (unsigned long long)Sent, (unsigned long long)Got, Loss, (unsigned long long)Late);
    printf("relay load: %.0f packets/s into the server and out again, %.2f Mbit/s each way\n", Sent / std::max(Seconds, 0.001),
           RelayBytesSent * 8.0 / 1e6 / std::max(Seconds, 0.001));
    printf("relay time through the server (ms): median %.2f, 99%% %.2f, 99.9%% %.2f, worst %.2f\n", Pct(0.5), Pct(0.99), Pct(0.999),
           g_LatencyUs.empty() ? 0.0 : g_LatencyUs.back() / 1000.0);
    if (CpuAtTraffic >= 0 && CpuAtTrafficEnd >= 0)
    {
        printf("server CPU during relay traffic: %.1f%% of one core (%.2f s over %.1f s)\n", 100.0 * (CpuAtTrafficEnd - CpuAtTraffic) / std::max(Seconds, 0.001),
               CpuAtTrafficEnd - CpuAtTraffic, Seconds);
    }
    (void)CpuStart;
    (void)End;
    int Refused = 0;
    for (size_t i = 0; i < Players.size(); i++)
    {
        if (!Players[i].Refused.empty())
        {
            if (Refused++ < 5)
            {
                printf("player %d (%s) refused: %s\n", (int)i, Players[i].IsHost ? "host" : "joiner", Players[i].Refused.c_str());
            }
        }
    }
    Failures += DeadPairs + Refused;
    bool Pass = Failures == 0 && Loss < 0.5;
    printf("%s\n", Pass ? "PASS" : "FAIL");
    return Pass ? 0 : 1;
}
