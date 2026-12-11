#pragma once
// A netplay session for 2 to 4 players: the host (player 1) and up to three
// joiners (players 2-4). The connections, the lobby messages, the host's
// save, and the per-tick input packets. No emulator code here (see
// NetplayDriver for that), so the whole session can be tested on any
// platform.
//
// Star layout: every joiner has one link, to the host. The host's links
// share its one UDP port (CNetplayLink hub and children), and the host
// passes every player's inputs on to the others (CNetplayLoop does that
// from its own input bookkeeping). With two players this is exactly the
// first version's one link.
//
// Life of a session:
//  1. Lobby: host listens, joiners connect (each gets the next free slot).
//     Everyone sends their PeerInfo (ROM, versions, settings) and Ready to
//     the host; the host sends its own to every joiner plus a roster of who
//     is in the lobby. The host may change the input delay.
//  2. Host presses Start: Msg_Start carries the random seed, input delay,
//     player count, the joiner's own port and every player's nickname.
//     Joiners are numbered in slot order (players 2, 3, 4). All lobbies
//     close and every player loads the game.
//  3. Game boot: the host reads its save file once and sends it to every
//     joiner; each joiner waits for it before its game starts. All run from
//     that frozen copy in memory and nothing is written back to disk.
//  4. Every tick: input packets (unreliable) carry every input the other
//     side has not acknowledged, plus timing and desync-check hashes.
//  5. Two players: anyone leaving, or 7 s of silence, ends the session.
//     Three or four: a joiner who leaves, goes silent or hangs for 5 s is
//     dropped by the host and the others play on with that controller left
//     alone (Msg_PlayerLeft tells them who went). The host going ends it
//     for everyone: it is the hub.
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
    // The value as Project64 stores it, for a joiner who takes over the
    // host's settings (HasRaw false: from a build that didn't send it)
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

// The inputs of one port in an input packet
struct NetplayPortInputs
{
    int Port = 0;
    uint64_t FirstTick = 0;       // tick of Inputs[0]
    std::vector<uint32_t> Inputs; // FirstTick onwards
};

// One input packet, as sent every tick. A joiner sends its own port; the
// host sends its own and every other joiner's (all but the receiver's).
struct NetplayInputPacket
{
    enum
    {
        MaxPorts = 4,
    };
    std::vector<NetplayPortInputs> Ports;
    uint64_t AckTick[MaxPorts] = {0, 0, 0, 0}; // the sender has each port's inputs up to this tick
    uint64_t LiveTick = 0;                     // the newest tick the sender has started
    uint64_t PositionMilli = 0;                // where the sender is, in 1/1000 ticks (0 = not started)
    double SentUs = 0;                         // the sender's clock (only used for loss stats)
    uint64_t HashTick = 0;                     // 0 = no hash yet
    uint64_t Hash = 0;                         // state hash of HashTick, confirmed inputs only
};

// Who is in the lobby, as the host tells the joiners
struct NetplayRosterEntry
{
    int Player = 1; // 1 = host, then 2, 3, 4 in joining order
    std::string Nickname;
    bool Ready = false;
    bool You = false; // the joiner this roster was sent to
};

class CNetplaySession
{
public:
    enum Role
    {
        Role_Host,
        Role_Joiner,
    };

    // Events carry Slot: on the host, which joiner (1 to 3, the joiner's
    // slot in the lobby); on a joiner, 0 (the host).
    enum EventKind
    {
        Ev_Connected,  // a player is here (Info not known yet)
        Ev_PeerInfo,   // Info
        Ev_PeerReady,  // Flag
        Ev_InputDelay, // Value (from the host)
        Ev_Start,      // the host started the game: Value = input delay, Seed (Flag: rejoined a running game)
        Ev_Closed,     // the session is over; Text says why
        Ev_PeerLeft,   // host: a joiner left the lobby (the others stay); Text says why
        Ev_Roster,     // joiner: who is in the lobby now (Roster)
    };

    struct Event
    {
        EventKind Kind = Ev_Closed;
        int Slot = 0;
        NetplayPeerInfo Info;
        bool Flag = false;
        uint32_t Value = 0;
        uint32_t Seed = 0;
        std::string Text;
        std::vector<NetplayRosterEntry> Roster;
    };

    enum
    {
        MaxRollbackTicks = 7, // Slippi's ROLLBACK_MAX_FRAMES
        // 3-4 players: joiner-to-joiner inputs take two hops (through the
        // host), so the window is longer. Linux, 4 players, 80 ms + 10%
        // loss into everyone, delay 6: stalls ~155 -> ~5 per player at 10.
        // 14 since the smoothness benchmark (netplay_test smooth): 4
        // players on Wi-Fi with 120 ms hiccups, delay 2, paused for inputs
        // 8 times a minute at 10 and not at all at 14.
        MaxRollbackTicksGroup = 14,
        HashIntervalTicks = 30,
        SaveChunkSize = 1024,
        MaxPlayers = 4,
        MaxJoiners = MaxPlayers - 1,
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
    // The main link: on the host the hub that owns the port and the connect
    // code (each joiner has its own link, see PeerLink); on a joiner the link
    // to the host
    CNetplayLink & Link()
    {
        return m_Link;
    }

    bool Host(uint16_t Port);
    bool HostWithCode(uint16_t Port, const NetAddress & Server, const std::string & PreferredCode = "");
    bool Join(const NetAddress & HostAddress);
    void Leave(const std::string & Reason);
    // Host: how many players may join (1 to 3; default 3, so up to 4
    // players). Set before Host.
    void SetMaxJoiners(int Joiners);

    // ---- Lobby (one thread, usually the lobby window's timer) ----
    bool PollEvent(Event & Out);
    // Host: to every joiner, now and when one connects later
    void SendInfo(const NetplayPeerInfo & Info);
    void SendReady(bool Ready);
    void SendInputDelay(uint32_t Ticks);
    // Host only: picks the random seed and tells the joiners to start
    void SendStart(uint32_t InputDelay);
    // Host: the slots (1 to 3) with a connected joiner, in player order
    std::vector<int> ConnectedSlots();
    // Host: a joiner's link by slot (nullptr if none); joiner: slot 0 is the
    // link to the host
    CNetplayLink * SlotLink(int Slot);
    // Host: drops one joiner from the lobby (the others stay)
    void Kick(int Slot, const std::string & Reason);
    // Joiner: the latest roster from the host
    const std::vector<NetplayRosterEntry> & Roster() const
    {
        return m_Roster;
    }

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
    // Set by the lobby on every player when the game has a boot script
    // (Pokemon Stadium 2, US): the first ticks press through the intro to
    // the mode menu, the same on every machine, and run fast-forwarded
    void SetBootSkip(bool On)
    {
        m_BootSkip = On;
    }
    bool BootSkip() const
    {
        return m_BootSkip;
    }
    // The other player's nickname; with more than two players, everyone
    // else's, joined with ", "
    std::string PeerNickname() const;

    // ---- Game (the emulation thread), valid once started ----
    // Players in the game (2 to 4) and this player's port (0 = host)
    int Players() const
    {
        return m_Players;
    }
    int LocalPort() const
    {
        return m_LocalPort;
    }
    std::string PlayerName(int Port) const;
    // The links this player talks to in the game: the host has one per
    // joiner, a joiner one (the host)
    size_t PeerCount() const
    {
        return m_GamePeers.size();
    }
    CNetplayLink & PeerLink(size_t Peer)
    {
        return *m_GamePeers[Peer].Link;
    }
    // The port of the player at the other end of a peer link
    int PeerPort(size_t Peer) const
    {
        return m_GamePeers[Peer].Port;
    }
    // Waits up to TimeoutMs for a message from any peer
    bool WaitForMessage(int TimeoutMs);
    // A peer link that closed (the session is over), and why
    bool PeerClosed(std::string & Why);
    // One peer link: closed, and why
    bool PeerLinkClosed(size_t Peer, std::string & Why);
    // Host, 3-4 players: a joiner is out of the game (left, lost or hung)
    // and the others play on. Closes that joiner's link (it is told Reason)
    // and tells the remaining joiners who went.
    // (Tell false: the others were told already, a rejoin attempt failed)
    void DropPeer(size_t Peer, const std::string & Reason, bool Tell = true);
    // Joiner: a player the host said is out of the game (port), once each
    bool TakePlayerLeft(int & Port);
    // Host: a dropped player has caught up and plays again; everyone is told.
    // Joiner: TakePlayerBack gives the port (its own for the one who returned)
    void SendPlayerBack(size_t Peer);
    bool TakePlayerBack(int & Port);

    // ---- A dropped player rejoins (3-4 players) ----
    // At the start the host gives every joiner a random token of its own.
    // While a player is dropped the host listens again (and opens its
    // connect code again); the only one let in is whoever shows the token
    // of a dropped port and has the same ROM. That player's first message
    // must be the token: anything else, or 5 s of silence, is turned away
    // and the host goes on listening.
    enum
    {
        RejoinTokenSize = 16,
    };
    // Joiner: the token the host gave this player (empty before the start)
    const std::vector<uint8_t> & RejoinToken() const
    {
        return m_RejoinToken;
    }
    // Returning player, before Join or Link().JoinWithCode: this session
    // asks to take its old port back instead of entering a lobby. The
    // host's answer arrives as Ev_Start with Flag set (the game is
    // running), or the link closes with the reason.
    void SetRejoin(const std::vector<uint8_t> & Token, uint32_t RomCrc1, uint32_t RomCrc2);
    bool Rejoining() const
    {
        return m_Rejoining;
    }
    // Host, from the game loop: looks after the listening link. True once
    // when a dropped player is back: Peer is its entry again, with a new
    // link (PeerLink(Peer)).
    bool PollRejoin(size_t & Peer);
    // The game itself for the returning player: a snapshot of tick Tick (as
    // the machine exports it), its desync-check hash, the four controller
    // words of that tick and a value of the machine's own (Extra).
    // Host: queues it for that peer; SendStateChunks, called every tick,
    // hands it to the link a little at a time so the input packets of the
    // running game are not held up. StateSendPending: not all handed over.
    void BeginStateSend(size_t Peer, uint64_t Tick, uint64_t Hash, const uint32_t Words[4], uint32_t Extra, const std::vector<uint8_t> & Data);
    void SendStateChunks();
    bool StateSendPending(size_t Peer) const;
    // Returning player: waits for it (Progress, if given, is called with
    // the percentage as it arrives). False on timeout or a closed link.
    bool ReceiveState(uint64_t & Tick, uint64_t & Hash, uint32_t Words[4], uint32_t & Extra, std::vector<uint8_t> & Data, int TimeoutMs, std::string & Error, void (*Progress)(void *, int) = nullptr,
                      void * Context = nullptr);

    // Host: sends its frozen save to every joiner. An empty image means "no
    // save yet".
    void SendSave(const std::vector<uint8_t> & Image);
    // Joiner: waits for the host's save. False on timeout or a closed link.
    bool ReceiveSave(std::vector<uint8_t> & Image, int TimeoutMs, std::string & Error);

    // ---- Direct links between joiners (3-4 players) ----
    // At the start the host gives each pair of joiners the other's address
    // and a shared key (Msg_Mesh). A joiner then sends its own inputs
    // straight to the others as well, so they hear them one hop sooner;
    // only the copy forwarded by the host confirms a tick (see
    // CNetplayInputs::AddHint), so a lost or blocked direct packet costs
    // nothing but that head start. Players who joined through the relay
    // ("Hide my IP") get no direct links. PJ64_NETPLAY_MESH=0 on the host
    // turns it off.
    size_t MeshPeerCount() const
    {
        return m_Mesh.size();
    }
    int MeshPeerPort(size_t Index) const
    {
        return m_Mesh[Index].Port;
    }
    // Packets that arrived from that player so far
    uint64_t MeshPeerPackets(size_t Index) const
    {
        return m_Mesh[Index].Received;
    }
    void SendMesh(size_t Index, const std::vector<uint8_t> & Plain);
    // Next direct packet from another joiner (already opened and checked)
    bool ReceiveMesh(int & FromPort, std::vector<uint8_t> & Plain);
    // Direct packets that arrived from that player (since their link was set up)
    uint64_t MeshReceivedFrom(int Port) const
    {
        for (size_t i = 0; i < m_Mesh.size(); i++)
        {
            if (m_Mesh[i].Port == Port)
            {
                return m_Mesh[i].Received;
            }
        }
        return 0;
    }

    void SendInputPacket(size_t Peer, const NetplayInputPacket & Packet);
    // Next input packet waiting from any peer, if any. Also handles reliable
    // messages (a goodbye closes that link).
    bool ReceiveInputPacket(size_t & Peer, NetplayInputPacket & Packet);

    // The session the next game start uses (set by the lobby, read by the
    // emulator core). Holding a shared_ptr keeps it alive for the game.
    static void SetActive(const std::shared_ptr<CNetplaySession> & Session);
    static std::shared_ptr<CNetplaySession> Active();

    // Wire format, public for the tests
    static void EncodeInputPacket(const NetplayInputPacket & Packet, std::vector<uint8_t> & Out);
    // Most inputs of one port that a packet with this many port runs carries
    // (the rest of a longer run is left out)
    static size_t InputsPerPort(size_t PortCount);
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
        Msg_Input = 8,       // unreliable
        Msg_Roster = 9,      // host to joiners
        Msg_PlayerLeft = 10, // host to joiners, in the game: a player is out, the rest play on
        Msg_Mesh = 11,       // host to joiners, at the start: the other joiners' addresses and keys
        // A dropped player coming back (3-4 players):
        Msg_Rejoin = 12,       // the returning player's first message: its token and ROM
        Msg_RejoinAccept = 13, // host: what Msg_Start said (the game state follows from the game loop)
        Msg_StateBegin = 14,   // host to the returning player: the whole game at one tick
        Msg_StateChunk = 15,
        Msg_StateEnd = 16,
        Msg_PlayerBack = 17, // host to everyone, in the game: a dropped player plays again
        Msg_MeshPeer = 18,   // host to a joiner, in the game: the direct link to one player is new (they came back)
    };

    struct MESH_PEER
    {
        int Port = 0;
        NetAddress Address;
        uint8_t Key[32] = {0};
        uint64_t SendSeq = 0;
        uint64_t Received = 0;
    };
    void SendMeshInfo();
    void SendMeshFor(size_t Peer); // a returned player's direct links, with new keys
    void WriteStart(std::vector<uint8_t> & Message, uint8_t Type, size_t Peer);

    struct SLOT
    {
        std::unique_ptr<CNetplayLink> Link;
        bool SentConnected = false;
        bool Gone = false; // left; reopened by the next poll while in the lobby
        std::string Nickname;
        bool Ready = false;
    };
    struct GAME_PEER
    {
        CNetplayLink * Link;
        int Port;
        bool Dropped; // host: out of the game for now (may rejoin)
    };

    void HandleGameReliable(const std::vector<uint8_t> & Message);
    void OpenSlots();
    void SendToJoiners(const std::vector<uint8_t> & Message);
    void SendRoster();
    void UpdateCodeOpen();
    bool PollHostEvent(Event & Out);
    bool PollJoinerEvent(Event & Out);

    Role m_Role;
    CNetplayLink m_Link;       // host: the hub
    std::vector<SLOT> m_Slots; // host: index 0 unused, 1 to MaxJoiners
    int m_MaxJoiners;
    bool m_SlotsOpen;
    bool m_SentConnected;
    bool m_SentClosed;
    bool m_Started;
    uint32_t m_Seed;
    uint32_t m_InputDelay;
    bool m_BootSkip = false;
    bool m_LocalReady;
    bool m_HaveLocalInfo;
    NetplayPeerInfo m_LocalInfo;
    std::string m_HostNickname; // joiner
    std::vector<NetplayRosterEntry> m_Roster;

    // Game
    int m_Players;
    int m_LocalPort;
    std::vector<std::string> m_PlayerNames; // by port
    std::vector<GAME_PEER> m_GamePeers;
    size_t m_NextPeer;              // round robin for ReceiveInputPacket
    std::vector<int> m_PlayersLeft; // joiner: ports from Msg_PlayerLeft not yet taken
    std::vector<int> m_PlayersBack; // joiner: ports from Msg_PlayerBack not yet taken
    std::vector<MESH_PEER> m_Mesh;  // joiner: direct links to the other joiners

    // Rejoin
    std::vector<std::vector<uint8_t>> m_Tokens; // host: by port (index 0 unused)
    std::vector<uint8_t> m_RejoinToken;         // joiner: its own
    bool m_Rejoining = false;                   // returning player's session
    bool m_SentRejoin = false;
    uint32_t m_RejoinCrc1 = 0, m_RejoinCrc2 = 0;
    std::unique_ptr<CNetplayLink> m_RejoinLink;               // host: listening for a returning player
    double m_RejoinSinceUs = 0;                               // host: when that link connected
    std::vector<std::unique_ptr<CNetplayLink>> m_RejoinLinks; // host: links of players who came back

    struct STATE_SEND
    {
        size_t Peer = 0;
        std::vector<uint8_t> Data;
        size_t Offset = 0;
        bool EndSent = false;
    };
    std::vector<STATE_SEND> m_StateSends;           // host
    bool m_StateBegun = false, m_StateDone = false; // returning player
    uint64_t m_StateTick = 0, m_StateHash = 0, m_StateBytesHash = 0;
    uint32_t m_StateWords[4] = {0, 0, 0, 0};
    uint32_t m_StateExtra = 0;
    size_t m_StateGot = 0;
    std::vector<uint8_t> m_StateImage;

    // Save transfer (joiner side)
    bool m_SaveBegun;
    bool m_SaveDone;
    uint32_t m_SaveSize;
    uint64_t m_SaveHash;
    std::vector<uint8_t> m_SaveImage;
};
