#pragma once
// One UDP connection between the host and the joiner.
//
// Two kinds of messages travel over it, as in the design doc's two channels:
//  - Reliable: delivered once, in order (lobby info, save data, start, quit).
//    Resent until acknowledged, at most 64 in flight.
//  - Unreliable: sent once, may be lost or reordered (input packets, which
//    repeat every unacknowledged input so a lost packet costs nothing).
//
// Guess: the design names ENet for this. A small built-in layer keeps the
// build free of a new library; it can be swapped for ENet without touching
// the rollback code, since only CNetplaySession uses this class.
//
// Everything after the first hello/welcome travels inside DTLS 1.2 (see
// NetplayDtls.h): the host is the DTLS server, the joiner the client. The
// link counts as connected only once that handshake is done.
//
// A background thread receives packets, acknowledges them, answers pings and
// resends, so the link stays alive while the game is loading or paused.
// All public methods are safe to call from any thread.
#include "NetplayDtls.h"
#include "NetplaySocket.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <stdint.h>
#include <string>
#include <thread>
#include <vector>

class CNetplayLink
{
public:
    enum State
    {
        State_Idle,
        State_Listening,  // host, waiting for a joiner
        State_Connecting, // joiner, saying hello until the host answers
        State_Securing,   // both, DTLS handshake under way
        State_Connected,
        State_Closed, // see CloseReason()
    };

    enum
    {
        ProtocolVersion = 2, // 2: encrypted
        MaxPayload = 1100,   // keeps every datagram under common path MTUs
    };

    CNetplayLink();
    ~CNetplayLink();

    bool Host(uint16_t Port);
    bool Join(const NetAddress & HostAddress);
    // True when packets go through the connect-code server's relay
    bool Relayed();
    // Through the connect-code server (NetplayMatch.h). The host still takes
    // direct joins by address; ConnectCode() is empty until the server
    // answers, and ServerProblem() says why when it can't.
    // PreferredCode asks the server for that code again (the lobby reopening
    // after Player 2 left); it hands out a new one if it is taken.
    bool HostWithCode(uint16_t Port, const NetAddress & Server, const std::string & PreferredCode = "");
    bool JoinWithCode(const NetAddress & Server, const std::string & Code);
    // "Hide my IP": with a connect code, neither player learns the other's
    // address; everything goes through the server's relay. Set before
    // HostWithCode/JoinWithCode. (Joining by address can't hide anything.)
    void SetHideAddress(bool Hide);
    std::string ConnectCode();
    // The code this match was made with (kept after connecting), empty for
    // a join by address
    std::string MatchCode();
    std::string ServerProblem();
    // The connect-code server this link used; false for a link by address
    bool ServerAddress(NetAddress & Out);
    // Sends a goodbye (best effort) and closes the socket
    void Close(const std::string & Reason);

    // ---- More than one joiner (4-player lobbies) ----
    // The host's lobby is a hub: one link that owns the UDP port (and the
    // connect code) and never connects itself, plus one child link per
    // joiner slot. The hub hands each child the packets of its joiner, so
    // every joiner reaches the same address and code, and the
    // connect-code server needs no change. A child is a normal connected
    // link for everything else.
    //
    // Makes this link a child of Hub (which must be listening, through
    // Host or HostWithCode) that waits for the next joiner. Close it before
    // the hub; a child that closes leaves the hub and other children alone.
    bool AttachToHub(CNetplayLink & Hub);
    // Hub: keep the connect code registered (true) or give it up when every
    // slot is taken or the game starts (false). Open by default.
    void SetCodeOpen(bool Open);
    bool IsHub();

    // Waits up to TimeoutMs for a message (reliable or unreliable) to be
    // waiting, or the link to close. Returns true if one is waiting.
    bool WaitForMessage(int TimeoutMs);

    State GetState();
    std::string CloseReason();
    NetAddress PeerAddress();
    uint16_t LocalPort();
    // Smoothed round trip in milliseconds, 0 until measured
    double RttMs();
    // Milliseconds since anything arrived from the peer
    double SilentMs();
    // The secure connection, once connected: both players see the same
    // code, and can compare it to know nobody sits in between
    std::string SecurityCode();
    std::string PeerFingerprint();
    // Our own key's fingerprint (what the connect-code server hands out)
    std::string LocalFingerprint();
    std::string CipherSuite();

    // Silence longer than this closes the link ("connection lost")
    void SetTimeoutMs(double Ms);

    void SendReliable(const std::vector<uint8_t> & Message);
    bool PopReliable(std::vector<uint8_t> & Message);
    // How many reliable messages are not yet acknowledged
    size_t ReliablePending();

    void SendUnreliable(const std::vector<uint8_t> & Message);
    bool PopUnreliable(std::vector<uint8_t> & Message);

    // Joiner, 3-4 players: direct packets to and from the other joiners on
    // this link's socket (so their routers already know the port the host
    // told them). Sealed and opened by the session (CNetplayDtls::SealMesh);
    // the link only moves them. Off until the host sends the other
    // joiners' addresses.
    void SetMeshOpen(bool Open);
    void SendMesh(const NetAddress & To, const std::vector<uint8_t> & Packet);
    bool PopMesh(std::vector<uint8_t> & Packet);

    // Testing a bad connection on one PC: every packet this side receives is
    // held back LagMs plus up to JitterMs (so packets can arrive out of order),
    // and LossPercent of them are dropped. Also read from the environment
    // variable PJ64_NETPLAY_SIM="lag,jitter,loss[,every,hold,drop]", e.g.
    // "40,10,2" or "40,10,2,8,300,150".
    void SetSimulation(double LagMs, double JitterMs, double LossPercent);
    // Bad moments, like Wi-Fi hiccups: every EverySec seconds, packets stop
    // for HoldMs and then all arrive at once, then for DropMs more they are
    // lost. 0 turns it off.
    void SetSpikes(double EverySec, double HoldMs, double DropMs);
    // Tests: a PC that crashed or lost its internet for good. Nothing is
    // sent or received from here on (a hub mutes its children too).
    void SetMute(bool Mute);
    bool Muted() const;

    // Microseconds on a steady clock, the same clock every netplay timer uses
    static double NowUs();

private:
    CNetplayLink(const CNetplayLink &);
    CNetplayLink & operator=(const CNetplayLink &);

    enum PacketType
    {
        Pkt_Hello = 1,
        Pkt_Welcome = 2,
        Pkt_Busy = 3,
        Pkt_Reliable = 4,
        Pkt_Ack = 5,
        Pkt_Unreliable = 6,
        Pkt_Ping = 7,
        Pkt_Pong = 8,
        Pkt_Bye = 9,
        Pkt_Punch = 10, // opens the sender's router for the peer; ignored
    };

    struct OUTGOING
    {
        std::vector<uint8_t> Packet;
        double LastSentUs;
        uint32_t Sends;
    };

    void ThreadMain();
    void WaitForPackets();
    // Hub: hands a packet to the child that owns it (or a free one); true
    // when handled here
    bool DispatchToChild(const NetAddress & From, const uint8_t * Data, size_t Size);
    void Inject(const NetAddress & From, const uint8_t * Data, size_t Size);
    void Start();
    void Stop();
    void PollLocked(double Now);
    void HandlePacket(const NetAddress & From, const uint8_t * Data, size_t Size);
    void HandleDecrypted(const uint8_t * Data, size_t Size);
    void StartSecuring(const NetAddress & Peer, CNetplayDtls::Role Role);
    void SendDatagram(const uint8_t * Data, size_t Size);
    void SendDatagramTo(const NetAddress & To, const uint8_t * Data, size_t Size);
    void SendViaRelay(const uint8_t * Data, size_t Size);
    void HandleServer(const uint8_t * Data, size_t Size);
    void PollServer(double Now);
    std::string LocalAddress();
    bool CheckPeerFingerprint();

    struct INTRODUCED
    {
        std::vector<NetAddress> Addresses; // public, then local
        std::string Fingerprint;
        uint32_t RelayToken;
        double SinceUs;
    };
    void SendRaw(const std::vector<uint8_t> & Packet);
    void ReplyTo(const NetAddress & From, const std::vector<uint8_t> & Packet);
    void SendControl(uint8_t Type, uint32_t Value = 0);
    void Connected(const NetAddress & Peer);
    void CloseLocked(const std::string & Reason, bool SayBye);
    void FillWindow(double Now);

    std::recursive_mutex m_Lock;
    std::condition_variable_any m_Arrived;
    std::thread m_Thread;
    std::atomic<bool> m_StopThread;
    CUdpSocket m_Socket;
    CUdpSocket * m_Sock;                    // m_Socket, or a child's hub's socket
    CNetplayLink * m_Hub;                   // set for a child link
    std::vector<CNetplayLink *> m_Children; // hub: one per joiner slot
    bool m_CodeOpen;
    State m_State;
    std::string m_CloseReason;
    NetAddress m_Peer;
    uint32_t m_SessionId; // chosen by the joiner, echoed by the host
    std::unique_ptr<CNetplayDtls> m_Dtls;
    std::string m_ExpectedFingerprint; // from the connect-code server
    double m_SecuringSinceUs;

    // Connect-code server
    bool m_UseServer;
    NetAddress m_Server;
    std::string m_Code;
    std::string m_ServerProblem;
    double m_LastServerUs;
    double m_ServerAskedUs;
    bool m_Registered;
    std::vector<INTRODUCED> m_Introduced; // host: joiners the server named
    std::vector<NetAddress> m_Candidates; // joiner: the host's addresses
    // Relay through the server (NetplayMatch.h), when direct packets don't
    // get through
    uint32_t m_RelayToken;
    bool m_Relay;       // this connection goes through the relay
    bool m_InRelay;     // the packet being handled came through the relay
    bool m_ForceRelay;  // test switch PJ64_NETPLAY_FORCE_RELAY=1
    bool m_HideAddress; // "Hide my IP" (this player's choice)
    bool m_RelayOnly;   // joiner: no direct packets to the host at all
    double m_FoundUs;   // joiner: when the server named the host
    bool m_TriedRelay;  // joiner: logged the first hello through the relay
    // Link health for the diagnostics log
    double m_LastHealthUs;
    double m_LongestSilenceUs;
    uint32_t m_Resends;
    double m_LastPunchUs;
    double m_LastHeardUs;
    double m_LastHelloUs;
    double m_LastPingUs;
    double m_RttMs;
    double m_TimeoutMs;

    // Reliable channel
    uint32_t m_NextSendSeq;
    uint32_t m_NextRecvSeq;
    std::deque<std::vector<uint8_t>> m_SendQueue; // waiting for room in the window
    std::map<uint32_t, OUTGOING> m_InFlight;
    std::map<uint32_t, std::vector<uint8_t>> m_OutOfOrder;
    std::deque<std::vector<uint8_t>> m_ReliableIn;
    std::deque<std::vector<uint8_t>> m_UnreliableIn;
    bool m_MeshOpen = false;
    std::deque<std::vector<uint8_t>> m_MeshIn;

    // Simulated bad connection (receive side)
    double m_SimLagMs;
    double m_SimJitterMs;
    double m_SimLossPercent;
    uint32_t m_SimRandom;
    double m_SpikeEveryUs;
    double m_SpikeHoldUs;
    double m_SpikeDropUs;
    double m_SimStartUs;
    std::atomic<bool> m_SimMute;
    std::multimap<double, std::pair<NetAddress, std::vector<uint8_t>>> m_SimHeld;
};
