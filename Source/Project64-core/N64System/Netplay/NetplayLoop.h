#pragma once
// The GGPO/Slippi style rollback loop, written against a small machine
// interface so the same code runs Project64 (CNetplayDriver) and the
// deterministic fake machine in the tests.
//
// Every live tick (VI refresh), OnTickStart:
//  1. Wait for this tick's start time (our own pacing, so time sync can slow
//     us down precisely; Project64's speed limiter is off).
//  2. If we are more than 7 ticks past the other player's newest input, stall
//     here until it arrives (7 s, or 60 s while both games boot).
//  3. Read our controller, queue it for tick + input delay, send every input
//     the other side has not acknowledged. With more than two players the
//     host also passes on every joiner's inputs to the other joiners (star
//     layout: joiners only talk to the host), as soon as they arrive.
//  4. Return the four controller words for this tick: host = port 1,
//     joiners = ports 2 to 4, remote ones real or predicted.
// At the safe point after each tick, OnTickEnd:
//  5. Snapshot the machine into a ring of 10.
//  6. If a remote input arrived that differs from what an earlier tick used,
//     load the snapshot before that tick and re-run up to now without drawing
//     or sound (the machine checks IsResimulating()).
//  7. Every 30 ticks whose inputs are final for every player, hash the
//     snapshot and compare with the hashes of the players we talk to (the
//     host checks every joiner, each joiner checks the host).
#include "NetplayInputs.h"
#include "NetplaySession.h"
#include <future>
#include <map>
#include <math.h>
#include <memory>
#include <string>
#include <vector>

class INetplayMachine
{
public:
    virtual ~INetplayMachine()
    {
    }
    virtual bool SaveState(std::vector<uint8_t> & Data) = 0;
    virtual bool LoadState(const std::vector<uint8_t> & Data) = 0;
    // Hash of the parts of a snapshot both machines must agree on
    virtual uint64_t HashState(const std::vector<uint8_t> & Data) = 0;
    // The local player's controller, read now
    virtual uint32_t ReadLocalController() = 0;
    // Replaces the controller words the machine latched for the current tick
    // (after loading a snapshot, or when a correction arrives before the
    // game used them)
    virtual void SetTickInputs(const uint32_t Buttons[4]) = 0;
    // Whether the game read the controllers since the last call: 1 yes, 0 no,
    // -1 the machine can't tell (then every misprediction rolls back).
    virtual int TakePadRead()
    {
        return -1;
    }
    // Called at the start of every live tick (Project64: re-applies the
    // netplay controller layout in case the plugin was reconfigured)
    virtual void PrepareLiveTick()
    {
    }
    // A player rejoining a running game. The host turns one of its
    // snapshots into what goes over the wire (Extra: one value of the
    // machine's own that a snapshot lacks); the returning player's machine,
    // which never ran those ticks, becomes that game.
    // ExportState runs on a helper thread while the game goes on: it may
    // only read Snapshot and values that no longer change.
    virtual bool ExportState(const std::vector<uint8_t> & Snapshot, std::vector<uint8_t> & Data, uint32_t & Extra)
    {
        Data = Snapshot;
        Extra = 0;
        return true;
    }
    virtual bool ImportState(const std::vector<uint8_t> & Data, uint32_t /*Extra*/)
    {
        return LoadState(Data);
    }
    // The emulator is shutting down: stop waiting
    virtual bool StopRequested() = 0;
    virtual void ShowStatus(const std::string & Text) = 0;
    // The session is over (left, lost or desynced): show it and pause
    virtual void SessionEnded(const std::string & Text) = 0;
    virtual void LogLine(const std::string & Line) = 0;
    // Called when a desync is found, with the local snapshot of that tick
    virtual void DumpDesync(uint64_t /*Tick*/, const std::vector<uint8_t> & /*Snapshot*/)
    {
    }
};

class CNetplayLoop
{
public:
    CNetplayLoop(INetplayMachine & Machine, const std::shared_ptr<CNetplaySession> & Session);

    // Also true through a fast-forwarded boot script, except while every
    // 6th frame is shown: no sound is sent then (with "Sync audio" the audio
    // plugin would hold the game to real time) and most frames aren't drawn
    bool IsResimulating() const
    {
        return m_Tick < m_LiveTick || m_SkipDraw || (m_LiveTick < m_BootScriptEnd && !m_BootShowing) || (m_CatchingUp && !m_CatchUpShowing) || m_RejoinPending;
    }
    // Whether the frame the machine has just finished (the one on screen at
    // the coming VI refresh) is to be left undrawn: asked before OnTickStart
    // when frames are shown ahead of the wait for the tick (ShowsEarly)
    bool NextFrameHidden() const;
    // Frames are shown once the machine has made them, before the wait for
    // the next tick, instead of after it: the picture for a button press is
    // on screen most of a tick sooner. PJ64_NETPLAY_PRESENT picks how:
    //   steady (default): a little after the frame is ready, at an even
    //          pace (WaitToShow), so a tick that took longer (a replay)
    //          doesn't show as a hiccup
    //   early: the moment it is ready
    //   late:  the old order, after the wait for the next tick (to compare)
    bool ShowsEarly() const
    {
        return m_ShowMode != Show_Late;
    }
    // Steady: waits until the frame's place in the even pace
    void WaitToShow();
    // The machine has put a frame on screen. BeforeTickStart: called ahead
    // of OnTickStart (ShowsEarly), so the frame is the current tick's;
    // otherwise it is the tick before's.
    void OnFrameShown(bool BeforeTickStart);
    // At each VI refresh; fills the four controller words for the tick
    void OnTickStart(uint32_t Buttons[4]);
    // At the safe point after it
    void OnTickEnd();

    // Ends the session with a message (also used when the save didn't arrive)
    // LeaveReason is what the other players are told
    void EndSession(const std::string & Message, const char * LeaveReason = "the game ended");
    bool Ended() const
    {
        return m_Ended;
    }

    // Players dropped from a 3-4 player game so far (host)
    int DroppedPlayers() const
    {
        return m_DroppedPlayers;
    }

    // Stats, for logs and tests
    uint64_t Tick() const
    {
        return m_Tick;
    }
    uint64_t LiveTick() const
    {
        return m_LiveTick;
    }
    uint64_t Rollbacks() const
    {
        return m_Rollbacks;
    }
    // Mispredictions on ticks where the game never read the pad: no rollback
    // Live ticks on which each port's buttons (as used for that tick) were
    // not all released; for checking a player's pad reaches the game
    uint64_t PressedTicks(int Port) const
    {
        return Port >= 0 && Port < 4 ? m_PressedTicks[Port] : 0;
    }
    uint64_t SkippedRollbacks() const
    {
        return m_SkippedRollbacks;
    }
    uint64_t Snapshots() const
    {
        return m_Snapshots;
    }
    uint64_t RollbackTicks() const
    {
        return m_RollbackTicks;
    }
    uint64_t Stalls() const
    {
        return m_Stalls;
    }
    uint64_t Fills() const
    {
        return m_Fills;
    }
    uint64_t Rejoins() const
    {
        return m_Rejoins;
    }
    uint64_t PlayersBack() const
    {
        return m_PlayersBack;
    }
    uint64_t CatchUps() const
    {
        return m_CatchUps;
    }
    // Smoothness, as the player sees it: a live tick that started more than
    // two tick periods after the one before (a pause for inputs, a long
    // replay or a hitch), how much time those cost beyond one period each,
    // and the longest
    uint64_t LateTicks() const
    {
        return m_LateTicks;
    }
    double FrozenMs() const
    {
        return m_FrozenMs;
    }
    double LongestGapMs() const
    {
        return m_LongestGapMs;
    }
    // Lag as the player feels it: ms from reading the controller to the
    // frame made with that reading being on screen (input delay included).
    // Percentile 0.5 = typical, 0.95 = the slow ones. 0 with no frames.
    double PadToScreenMs(double Percentile) const;
    double PadToScreenAvgMs() const
    {
        return m_LagCount != 0 ? m_LagSumMs / (double)m_LagCount : 0;
    }
    uint64_t FramesShown() const
    {
        return m_LagCount;
    }
    // Frames shown more than a tick and a half after the one before
    uint64_t UnevenFrames() const
    {
        return m_UnevenFrames;
    }
    double FramePaceSpreadMs() const
    {
        double Mean = m_ShownGaps != 0 ? m_ShownGapSum / (double)m_ShownGaps : 0;
        double Var = m_ShownGaps != 0 ? m_ShownGapSquares / (double)m_ShownGaps - Mean * Mean : 0;
        return Var > 0 ? sqrt(Var) : 0;
    }
    uint64_t HeldTaps() const
    {
        return m_HeldTaps;
    }
    // Writes the "lag" log row (totals so far)
    void LogLag();
    uint64_t HashesMatched() const
    {
        return m_HashesMatched;
    }
    // Joiner, 3-4 players: direct packets received from that player's port
    uint64_t MeshPackets(int Port) const
    {
        return Port >= 0 && Port < NetplayInputPacket::MaxPorts ? m_MeshHints[Port] : 0;
    }
    uint64_t ConfirmedTick() const
    {
        return m_Inputs.Confirmed();
    }
    // Where this side is, in ticks (for time sync)
    double Position(double NowUs) const;
    double AdvantageTicks() const
    {
        return m_LastAdvantage;
    }

    // Tests: run without waiting for real time between ticks
    void SetUnpaced(bool Unpaced)
    {
        m_Unpaced = Unpaced;
    }

    // Boot script (Pokemon Stadium 2, US): until BootScriptEnd() every
    // player's controller is the script below on every machine, so all
    // inputs are known in advance; those ticks run fast-forwarded (no
    // pacing, most frames not drawn) and the players take over at the
    // White City mode menu. 0: no script.
    uint64_t BootScriptEnd() const
    {
        return m_BootScriptEnd;
    }
    static uint32_t BootScriptButtons(int Port, uint64_t Tick);
    // One controller reading: every button (low 16 bits) that was let go
    // after fewer than MinHold readings stays pressed until it has been
    // down for MinHold of them. HeldTicks: readings each button has been
    // down; Held counts the readings added.
    static uint32_t HoldShortTaps(uint32_t Pad, uint32_t MinHold, uint8_t HeldTicks[16], uint64_t & Held);
    enum
    {
        StadiumBootScriptTicks = 1360,
    };

private:
    CNetplayLoop();
    CNetplayLoop(const CNetplayLoop &);
    CNetplayLoop & operator=(const CNetplayLoop &);

    enum
    {
        TimeSamples = 30,
        ReadSlots = 64,
    };

    struct SNAPSHOT
    {
        uint64_t Tick;
        std::vector<uint8_t> Data;
    };

    SNAPSHOT * FindSnapshot(uint64_t Tick);
    SNAPSHOT * NewestSnapshotAtOrBefore(uint64_t Tick);
    bool ShouldSnapshot(uint64_t Tick);
    // -1 unknown, 0 the game didn't read the pad during the tick, 1 it did
    int PadRead(uint64_t Tick) const;
    void RecordPadRead(uint64_t Tick, int Read);

    // Everything we know about one peer link (host: one per joiner)
    struct PEER
    {
        uint64_t Ack[NetplayInputPacket::MaxPorts]; // the peer has each port's inputs up to here
        bool Heard;                                 // any input packet received yet
        bool Dropped;                               // host, 3-4 players: out of the game, the others play on
        double HeardUs;                             // when the last input packet came
        double InputUs;                             // when this player's newest input came (or play resumed after a drop)
        bool Filling = false;                       // host, 3-4 players: its game stopped, the host gives it blank inputs
        uint64_t FilledThrough = 0;                 // host: newest tick of this player's the host set itself
        double FillSinceUs = 0;
        uint64_t LiveSeen = 0;       // host, while filling: newest tick its game reported running
        bool RejoinWaiting = false;  // host: dropped, connected again, the game not sent yet
        bool Rejoining = false;      // host: back in, catching up (filled like a stopped game)
        uint64_t LastOwnInput = 0;   // host: last tick with this player's own input before it was dropped
        double Samples[TimeSamples]; // ticks we are ahead (negative: behind)
        uint32_t SampleCount;
        double Advantage;
        std::map<uint64_t, uint64_t> Hashes; // the peer's desync-check hashes
        uint64_t MatchedTick;                // newest hash tick already matched (it is resent)
    };

    void Receive();
    void ReceiveMesh();
    void SendMesh();
    void SendInputs();
    void ForwardIfNeeded();
    bool WaitForRemote();
    std::string WaitingFor(double Now) const;
    void Pace();
    void TimeSyncSample(size_t Peer, const NetplayInputPacket & Packet);
    void TimeSyncUpdate();
    void HashConfirmedTicks();
    void CompareHashes();
    void ShowStatus();
    void Log(const char * Format, ...);
    void FillBootScript();
    // A dropped player coming back (3-4 players). Host: once its link is up
    // again it gets the game at the last checked tick and every input since,
    // and its port is filled with blanks, like a joiner whose game stopped,
    // until its game has caught up. Returning player: its first tick waits
    // for that game and becomes it.
    void StartRejoin(size_t Peer);
    void EndFill(size_t Peer, double Now);
    void TakeOverRunningGame();
    static bool RejoinProgress(void * Context, int Percent);
    bool m_RejoinPending = false; // returning player: the game hasn't arrived yet
    int m_RejoinPercent = -1;
    uint64_t m_Rejoins = 0;
    uint64_t m_PlayersBack = 0; // joiner: times the host said a player plays again
    // Host: the game being packed for a returning player (the job last, so
    // it is waited for before what it uses goes away)
    bool m_ExportRunning = false;
    size_t m_ExportPeer = 0;
    uint64_t m_ExportTick = 0, m_ExportHash = 0;
    uint32_t m_ExportWords[4] = {0, 0, 0, 0}, m_ExportExtra = 0;
    std::vector<uint8_t> m_ExportSnapshot, m_ExportData;
    std::future<bool> m_ExportJob;
    // Host, 3-4 players: a joiner who leaves, loses the connection or hangs
    // is dropped and the others play on with that controller left alone
    bool CanDrop(size_t Peer) const;
    void DropPeer(size_t Peer, const std::string & Why, const std::string & TellThem, bool TellOthers = true);
    void FillDropped();
    void CheckPeers();
    // Host, 3-4 players: a joiner everyone has waited FillAfterMs for gets
    // blank inputs from the host (FillFrozen) instead of holding up the
    // others; it catches up when its game runs again (joiner: CatchingUp)
    void StartFilling(size_t Peer);
    void FillFrozen();
    bool MustWait() const;
    bool BehindHost() const;

    INetplayMachine & m_Machine;
    std::shared_ptr<CNetplaySession> m_Session;
    CNetplayInputs m_Inputs;
    bool m_Ended;
    bool m_Unpaced;
    uint64_t m_MaxRollback;        // MaxRollbackTicks, or MaxRollbackTicksGroup with 3-4 players
    uint64_t m_BootScriptEnd;      // first tick the players' own controllers count (0: no script)
    bool m_BootShowing;            // boot script: this frame is drawn (until the tick's safe point)
    bool m_HostFills = false;      // 3-4 players: the host fills in a frozen joiner's inputs (PJ64_NETPLAY_FILL=0: off)
    bool m_CatchingUp = false;     // joiner: behind the host after its game stopped; runs unpaced
    bool m_CatchUpShowing = false; // catching up: this frame is drawn and heard (until the tick's safe point)
    enum ShowMode
    {
        Show_Late,
        Show_Early,
        Show_Steady,
    };
    ShowMode m_ShowMode = Show_Steady;
    double m_ShowOffsetUs = 0; // steady: frames go up this long after their tick started
    // A press shorter than the game's gap between two controller reads
    // (Stadium reads every other tick) is held until a read has seen it
    bool m_TapHold = true;
    uint8_t m_HeldTicks[16] = {0};
    uint32_t ProtectTaps(uint32_t Pad);
    uint64_t m_OwnFromHost = 0; // joiner: own inputs the host has sent back, in a row

    // Timeline
    uint64_t m_Tick;              // tick being run now (lower than m_LiveTick while re-simulating)
    uint64_t m_LiveTick;          // newest tick ever started
    bool m_SkipDraw;              // the live tick is being re-run after a rollback: already shown
    std::vector<SNAPSHOT> m_Ring; // newest snapshots, oldest overwritten first
    uint64_t m_LastSnapshotTick;
    std::vector<uint8_t> m_Scratch;
    std::vector<uint64_t> m_Mispredicted;
    uint64_t m_ReadTick[ReadSlots];
    int8_t m_Read[ReadSlots];

    // Network
    std::vector<PEER> m_Peers;
    bool m_HeardInputs;    // input packets received from every peer (false while booting)
    bool m_ForwardPending; // host: inputs arrived that the other joiners don't have yet
    int m_DroppedPlayers = 0;
    // Joiner, 3-4 players: direct links to the other joiners, by port
    uint64_t m_MeshAck[NetplayInputPacket::MaxPorts] = {0, 0, 0, 0};   // that player has our inputs up to here
    uint64_t m_MeshHints[NetplayInputPacket::MaxPorts] = {0, 0, 0, 0}; // direct packets received from that player
    bool m_MeshLogged[NetplayInputPacket::MaxPorts] = {false, false, false, false};
    double m_LastSendUs;

    // Pacing and time sync
    double m_PeriodUs;
    double m_NextDeadlineUs;
    double m_SlowdownUs; // added to each tick's period (+1% while ahead, -1% while behind)
    uint32_t m_SyncStallTicks;
    uint64_t m_StartedTick; // newest live tick that got past pacing and stalls
    double m_StartedTickUs;
    double m_LastAdvantage;

    // Desync check
    uint64_t m_NextHashTick;
    uint64_t m_LastHashTick;
    uint64_t m_LastHash;
    std::map<uint64_t, uint64_t> m_LocalHashes;
    std::vector<uint8_t> m_LastHashedSnapshot;

    // Stats
    uint64_t m_Rollbacks;
    uint64_t m_SkippedRollbacks;
    uint64_t m_PressedTicks[4] = {0, 0, 0, 0};
    uint64_t m_Snapshots;
    uint64_t m_RollbackTicks;
    uint64_t m_Stalls;
    uint64_t m_Fills = 0;    // host: times a frozen joiner got blank inputs
    uint64_t m_CatchUps = 0; // joiner: times this game caught up after stopping
    uint64_t m_LateTicks = 0;
    double m_FrozenMs = 0;
    double m_LongestGapMs = 0;
    enum
    {
        PadSlots = 64,
        LagBins = 400, // half-ms steps, the last bin holds everything slower
    };
    double m_PadUs[PadSlots]; // when each live tick read the local controller
    uint64_t m_PadTick[PadSlots];
    uint32_t m_LagHist[LagBins];
    uint64_t m_LagCount = 0;
    double m_LagSumMs = 0;
    double m_LagMaxMs = 0;
    double m_LastShownUs = 0;
    uint64_t m_UnevenFrames = 0;
    double m_ShownGapSum = 0, m_ShownGapSquares = 0; // ms between frames shown
    uint64_t m_ShownGaps = 0;
    uint64_t m_HeldTaps = 0;
    uint64_t m_HashesMatched;
    uint32_t m_RollbacksThisSecond;
    bool m_WaitShown = true; // a startup or "waiting for..." message is on screen
    enum
    {
        NoticeMs = 4000
    }; // a "player left / is back" line stays this long
    double m_NoticeUntilUs = 0;
    double m_ResimStartUs;
};
