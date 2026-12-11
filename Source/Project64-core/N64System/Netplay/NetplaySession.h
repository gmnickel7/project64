#pragma once
// A netplay session between the host (player 1) and the joiner (player 2):
// the connection, the lobby messages, the host's save, and the per-tick input
// packets. No emulator code here (see NetplayDriver for that), so the whole
// session can be tested on any platform.
//
// Life of a session:
//  1. Lobby: host listens, joiner connects. Both send their PeerInfo (ROM,
//     versions, settings) and Ready. The host may change the input delay.
//  2. Host presses Start: Msg_Start carries the random seed and input delay.
//     Both lobbies close and both load the game.
//  3. Game boot: the host reads its save file once and sends it; the joiner
//     waits for it before its game starts. Both run from that frozen copy in
//     memory and nothing is written back to disk.
//  4. Every tick: input packets (unreliable) carry every local input the
//     other side has not acknowledged, plus timing and desync-check hashes.
//  5. Either side leaving, or 7 s of silence, ends the session.
#include "NetplayLink.h"
#include <memory>
#include <stdint.h>
#include <string>
#include <vector>

struct NetplaySetting
{
    std::string Key;
    std::string Label;
    std::string Value;
    // Value as Project64 stores it, so a joiner can apply the host's
    // settings (HasRaw false: from a build that didn't send it)
    uint32_t Raw = 0;
    bool HasRaw = false;
};

struct NetplayPeerInfo
{
    std::string Nickname;
    std::string EmulatorVersion;
    std::string GfxPlugin;
    std::string RomName;
    uint32_t RomCrc1 = 0;
    uint32_t RomCrc2 = 0;
    std::vector<NetplaySetting> Settings;
};

// One input packet, as sent every tick
struct NetplayInputPacket
{
    uint64_t FirstTick = 0;       // tick of Inputs[0]
    std::vector<uint32_t> Inputs; // the sender's inputs, FirstTick onwards
    uint64_t AckTick = 0;         // the sender has all of our inputs up to this tick
    uint64_t LiveTick = 0;        // the newest tick the sender has started
    uint64_t PositionMilli = 0;   // where the sender is, in 1/1000 ticks (0 = not started)
    double SentUs = 0;            // the sender's clock (only used for loss stats)
    uint64_t HashTick = 0;        // 0 = no hash yet
    uint64_t Hash = 0;            // state hash of HashTick, confirmed inputs only
};

class CNetplaySession
{
public:
    enum Role
    {
        Role_Host,
        Role_Joiner,
    };

    enum EventKind
    {
        Ev_Connected,  // the other player is here (Info not known yet)
        Ev_PeerInfo,   // Info
        Ev_PeerReady,  // Flag
        Ev_InputDelay, // Value (from the host)
        Ev_Start,      // the host started the game: Value = input delay, Seed
        Ev_Closed,     // Text says why
    };

    struct Event
    {
        EventKind Kind = Ev_Closed;
        NetplayPeerInfo Info;
        bool Flag = false;
        uint32_t Value = 0;
        uint32_t Seed = 0;
        std::string Text;
    };

    enum
    {
        MaxRollbackTicks = 7, // Slippi's ROLLBACK_MAX_FRAMES
        HashIntervalTicks = 30,
        SaveChunkSize = 1024,
    };

    explicit CNetplaySession(Role SessionRole);
    ~CNetplaySession();

    Role GetRole() const
    {
        return m_Role;
    }
    bool IsHost() const
    {
        return m_Role == Role_Host;
    }
    CNetplayLink & Link()
    {
        return m_Link;
    }

    bool Host(uint16_t Port);
    bool Join(const NetAddress & HostAddress);
    void Leave(const std::string & Reason);

    // ---- Lobby (one thread, usually the lobby window's timer) ----
    bool PollEvent(Event & Out);
    void SendInfo(const NetplayPeerInfo & Info);
    void SendReady(bool Ready);
    void SendInputDelay(uint32_t Ticks);
    // Host only: picks the random seed and tells the joiner to start
    void SendStart(uint32_t InputDelay);

    // Valid once started (host: after SendStart; joiner: after Ev_Start)
    bool Started() const
    {
        return m_Started;
    }
    uint32_t Seed() const
    {
        return m_Seed;
    }
    uint32_t InputDelay() const
    {
        return m_InputDelay;
    }
    const std::string & PeerNickname() const
    {
        return m_PeerNickname;
    }

    // ---- Game (the emulation thread) ----
    // Host: sends its frozen save. An empty image means "no save yet".
    void SendSave(const std::vector<uint8_t> & Image);
    // Joiner: waits for the host's save. False on timeout or a closed link.
    bool ReceiveSave(std::vector<uint8_t> & Image, int TimeoutMs, std::string & Error);

    void SendInputPacket(const NetplayInputPacket & Packet);
    // Next input packet waiting, if any. Also handles reliable messages
    // (a goodbye closes the link).
    bool ReceiveInputPacket(NetplayInputPacket & Packet);

    // The session the next game start uses (set by the lobby, read by the
    // emulator core). Holding a shared_ptr keeps it alive for the game.
    static void SetActive(const std::shared_ptr<CNetplaySession> & Session);
    static std::shared_ptr<CNetplaySession> Active();

    // Wire format, public for the tests
    static void EncodeInputPacket(const NetplayInputPacket & Packet, std::vector<uint8_t> & Out);
    static bool DecodeInputPacket(const std::vector<uint8_t> & Data, NetplayInputPacket & Packet);
    static void EncodeInfo(const NetplayPeerInfo & Info, std::vector<uint8_t> & Out);
    static bool DecodeInfo(const std::vector<uint8_t> & Data, NetplayPeerInfo & Info);
    static uint64_t HashBytes(const uint8_t * Data, size_t Size, uint64_t Seed = 0);

private:
    CNetplaySession(const CNetplaySession &);
    CNetplaySession & operator=(const CNetplaySession &);

    enum MessageType
    {
        Msg_Info = 1,
        Msg_Ready = 2,
        Msg_InputDelay = 3,
        Msg_Start = 4,
        Msg_SaveBegin = 5,
        Msg_SaveChunk = 6,
        Msg_SaveEnd = 7,
        Msg_Input = 8, // unreliable
    };

    void HandleGameReliable(const std::vector<uint8_t> & Message);

    Role m_Role;
    CNetplayLink m_Link;
    bool m_SentConnected;
    bool m_SentClosed;
    bool m_Started;
    uint32_t m_Seed;
    uint32_t m_InputDelay;
    std::string m_PeerNickname;

    // Save transfer (joiner side)
    bool m_SaveBegun;
    bool m_SaveDone;
    uint32_t m_SaveSize;
    uint64_t m_SaveHash;
    std::vector<uint8_t> m_SaveImage;
};
