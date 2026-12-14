#pragma once
// The connect-code server ("matchmaking"), Slippi-style: the host asks it
// for a code like PKMN-4821, the joiner types the code, and the server tells
// each player the other's address and certificate fingerprint. Then both
// send packets straight at each other (UDP hole punching), and the netplay
// link checks that the DTLS certificate it got is the one the server named.
//
// The server never sees game traffic, only these small packets. It keeps
// nothing on disk: a host is forgotten 30 seconds after its last keepalive.
//
// When the two routers won't pass packets directly, the joiner falls back
// to the relay: link packets wrapped in Pkt_Relay go through the server,
// which passes them on unchanged (still DTLS-encrypted end to end).
//
// All packets start with a type byte (0x30-0x3F, apart from the link's own
// 1-10 and DTLS's 20-25) and MatchVersion.
#include "NetplaySocket.h"
#include <deque>
#include <map>
#include <random>
#include <stdint.h>
#include <string>
#include <time.h>
#include <vector>

namespace NetplayMatch
{
enum
{
    Version = 1,
    DefaultPort = 51065,
    // Host keepalive; also keeps the host's router mapping open
    KeepaliveMs = 5000,
    ForgetHostMs = 30000,
    // Per internet address per minute: wrong code guesses (lookups for a
    // code that isn't open, or not shaped like a code), lookups that found a
    // lobby, and bug-report log requests. Each is counted on its own, so
    // several players behind one home router (or a carrier's shared
    // address) can all join and fetch logs without using up each other's
    // tries; only wrong guesses are held to the low limit.
    LookupsPerMinute = 30,
    JoinsPerMinute = 120,
    LogRequestsPerMinute = 120,
    // Relays: forgotten after this long without traffic; at most this many
    // in all, and at most this many with a joiner at one internet address
    RelayIdleMs = 60000,
    MaxRelays = 1024,
    MaxRelaysPerAddress = 64,
    // A joiner that hears nothing from the host directly for this long also
    // tries through the relay
    RelayAfterMs = 2500,
    // Limits that keep a flood of made-up packets from filling the
    // server's memory: open lobbies in all, open lobbies per internet
    // address, and addresses whose guesses are counted. Per address is
    // high enough for a carrier that puts many homes behind one address
    // (carrier-grade NAT) to host a full server's worth of real lobbies.
    MaxLobbies = 1024,
    MaxLobbiesPerAddress = 32,
    MaxTrackedAddresses = 65536,
};

enum PacketType
{
    Pkt_Register = 0x30,   // host: Str Code (empty: new), Str Fingerprint, Str LocalAddress, [U8 Flags]
    Pkt_Registered = 0x31, // server: Str Code
    Pkt_Lookup = 0x32,     // joiner: Str Code, Str Fingerprint, Str LocalAddress, [U8 Flags]
    Pkt_Found = 0x33,      // server to joiner: Str Code, Str HostPublic, Str HostLocal, Str HostFingerprint, U32 RelayToken
    Pkt_NotFound = 0x34,   // server to joiner: Str Code, Str Reason
    Pkt_Incoming = 0x35,   // server to host: Str JoinerPublic, Str JoinerLocal, Str JoinerFingerprint, U32 RelayToken
    Pkt_Refused = 0x36,    // server: Str Reason (wrong version, too many guesses)
    Pkt_Unregister = 0x37, // host: Str Code (the lobby is full or closed)
    Pkt_Relay = 0x38,      // either player: U32 RelayToken, then a link packet; passed on to the other
    Pkt_LogRequest = 0x39, // player: Str Code (for a bug report)
    Pkt_LogLines = 0x3A,   // server: Str Code, U8 Part, U8 Parts, then lines to the end (newline separated)
};

// Register/Lookup flags (a trailing byte; older clients send none)
enum
{
    // "Hide my IP": the server shares no addresses for this match (either
    // player asking is enough), so the two only talk through the relay
    Flag_HideAddress = 0x01,
};

// A stand-in peer address for a player whose address is hidden: never sent
// to directly (all traffic goes through the relay). One per relay token, so
// two hidden joiners don't look alike.
inline NetAddress HiddenPeerAddress(uint32_t RelayToken)
{
    NetAddress Address;
    Address.Ip = 0x00000001; // 0.0.0.1, not routable
    Address.Port = (uint16_t)(1 + RelayToken % 65535);
    return Address;
}
inline bool IsHiddenPeerAddress(const NetAddress & Address)
{
    return Address.Ip == 0x00000001;
}

inline bool IsMatchPacket(const uint8_t * Data, size_t Size)
{
    return Size >= 3 && Data[0] >= 0x30 && Data[0] <= 0x3F;
}

// For a bug report: asks the server what it logged about these codes
// (newest lines, about 24 hours kept). Blocks up to WaitMs. Returns the
// lines, or a note saying why there are none.
std::string FetchServerLog(const NetAddress & Server, const std::vector<std::string> & Codes, int WaitMs);
// Every connect code (like ABCD-1234) in the text, newest last, no repeats
std::vector<std::string> FindCodes(const std::string & Text);
} // namespace NetplayMatch

class CMatchServer
{
public:
    CMatchServer();

    bool Open(uint16_t Port);
    uint16_t LocalPort() const;
    const std::string & LastError() const;
    // Handles waiting packets and forgets silent hosts; waits up to WaitMs
    // for the first packet
    void Poll(int WaitMs);

    size_t HostCount() const;
    size_t RelayCount() const;
    // Log lines ("2026-01-02 03:04:05 UTC  registered ABCD-1234"), for the
    // server's console; addresses are not logged. The newest lines about
    // each code are also kept in memory for players' bug reports.
    std::vector<std::string> TakeLog();

private:
    CMatchServer(const CMatchServer &);
    CMatchServer & operator=(const CMatchServer &);

    struct HOST
    {
        NetAddress Public;
        std::string Local;
        std::string Fingerprint;
        bool Hide;
        double LastUs;
    };
    struct RELAY
    {
        NetAddress Host, Joiner;
        std::string Code;
        double LastUs;
        double FirstUsedUs;
        uint64_t ToJoiner, ToHost; // packets passed on
        uint64_t Bytes;
    };
    // Events in the current one-minute window
    struct RATE
    {
        double WindowStartUs;
        uint32_t Count;
    };
    struct GUESSES
    {
        RATE Misses, Joins, LogRequests;
        double LastVersionLogUs;
    };

    void Handle(const NetAddress & From, const uint8_t * Data, size_t Size, double Now);
    void Send(const NetAddress & To, const std::vector<uint8_t> & Packet);
    void Refuse(const NetAddress & To, const std::string & Reason);
    void Log(const std::string & Code, const std::string & Text);
    void EndRelay(const RELAY & Relay, const char * Why, double Now);
    void SendLog(const NetAddress & To, const std::string & Code);
    std::string NewCode();
    bool RoomForLobby(const NetAddress & From) const;
    bool RoomForRelay(const NetAddress & Joiner) const;
    // Counts one event; false once the window already holds Limit
    static bool Allow(RATE & Rate, uint32_t Limit, double Now);
    // True while the window already holds Limit (the next one is refused)
    static bool OverLimit(const RATE & Rate, uint32_t Limit, double Now);
    // Null when too many addresses are being counted already
    GUESSES * GuessesFor(uint32_t Ip);

    CUdpSocket m_Socket;
    std::map<std::string, HOST> m_Hosts;
    std::map<uint32_t, GUESSES> m_Guesses;
    std::map<uint32_t, RELAY> m_Relays;
    // The system's secure random source: codes and relay tokens must not be
    // predictable from earlier ones
    std::random_device m_Random;
    std::vector<std::string> m_Log;
    // Code, stamped line, wall-clock time
    struct HISTORY
    {
        std::string Code, Line;
        time_t When;
    };
    std::deque<HISTORY> m_History;
    double m_LastSweepUs;
};
