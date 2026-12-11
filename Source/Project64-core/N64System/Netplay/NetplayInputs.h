#pragma once
// Input bookkeeping for rollback with 2 to 4 players, free of emulator and
// network code so it can be unit tested (Netplay/Tests).
//
// Time is counted in VI ticks (60 Hz on NTSC), numbered from 1. A local input
// read on tick t is used on tick t + delay by both machines. A remote input
// that has not arrived is predicted by repeating the last one received
// (Slippi's rule). When the real input arrives and differs from what a tick
// already used, that tick is the rollback point.
//
// Run-ahead (only with delay 0): a local input read on tick t counts for
// tick t - RunAhead, which this machine has already run with a guess (the
// input before it, repeated). When the reading differs, that tick is a
// rollback point like a wrong guess for another player, so the frame shown
// right after the reading already has it RunAhead ticks into the game: the
// game's own lag between reading the pad and showing the result (two or more
// ticks in most N64 games) is hidden. Nothing visible is skipped as long as
// RunAhead is no more than that lag. The other players get the input for
// tick t - RunAhead like any other and roll back that much deeper.
//
// Port 0 is always the host (player 1); the joiners are ports 1 to
// Players - 1. Ports past the player count are unplugged and read as 0.
// Each remote port is predicted and confirmed on its own; a tick is final
// once every port's input for it has arrived.
#include <stdint.h>
#include <vector>

class CNetplayInputs
{
public:
    enum
    {
        RingSize = 1024, // ticks of input history kept (about 17 s)
        // The first ticks after power-on run with no input on both machines, so
        // the snapshot before tick 1 is never needed for a rollback
        WarmupTicks = 2,
    };

    enum
    {
        MaxPlayers = 4,
    };

    enum
    {
        MaxRunAhead = 4,
    };

    CNetplayInputs(int LocalPort, uint32_t InputDelay, int Players = 2, uint32_t RunAhead = 0);

    int LocalPort() const
    {
        return m_LocalPort;
    }
    int Players() const
    {
        return m_Players;
    }
    uint32_t InputDelay() const
    {
        return m_Delay;
    }

    uint32_t RunAhead() const
    {
        return m_RunAhead;
    }

    // Call once per new tick, in order (1, 2, 3...). Returns the tick the
    // input is for (Tick + delay, or Tick - run-ahead; 0: none, the tick
    // would be before the first).
    uint64_t AddLocalInput(uint64_t Tick, uint32_t Buttons);
    // Highest tick that has a local input
    uint64_t LocalLatest() const
    {
        return m_LocalLatest;
    }
    bool LocalInput(uint64_t Tick, uint32_t & Buttons) const;

    // A remote player's input for a tick (already delayed by that player).
    // Duplicates and inputs older than the ring are ignored. Returns false if
    // the input contradicts one received earlier for the same tick (a broken
    // peer) or the port is not a remote player's.
    bool AddRemoteInput(int Port, uint64_t Tick, uint32_t Buttons);
    // Two players: the other player's port
    bool AddRemoteInput(uint64_t Tick, uint32_t Buttons)
    {
        return AddRemoteInput(m_LocalPort == 0 ? 1 : 0, Tick, Buttons);
    }
    // A remote player's input heard straight from that player (3-4 players:
    // joiners send each other their inputs directly as well as through the
    // host). Only the host's copy confirms a tick; a hint is used in place of
    // a guess, and when a tick already ran with a different guess, that tick
    // is the rollback point at once (one hop sooner than the host's copy).
    // Ignored when the real input is already known.
    void AddHint(int Port, uint64_t Tick, uint32_t Buttons);
    // Newest tick of a port with an input known in a row from the confirmed
    // ones (real or hinted)
    uint64_t HintedThrough(int Port) const;

    // Highest tick T such that every remote input (all remote players) up to
    // T has arrived
    uint64_t RemoteConfirmed() const;
    // The same for one port (the local port: LocalLatest)
    uint64_t RemoteConfirmed(int Port) const;
    // The remote port whose inputs lag furthest behind (-1 with no remote)
    int SlowestRemotePort() const;
    // Ticks whose inputs are final for every player
    uint64_t Confirmed() const
    {
        uint64_t Remote = RemoteConfirmed();
        uint64_t Local = LocalConfirmed();
        return Remote < Local ? Remote : Local;
    }

    // ---- The host fills in a frozen joiner's inputs (3-4 players) ----
    // When one joiner's game stops (a hitch, a full-screen switch, a
    // controller being plugged in), the host doesn't make everyone wait: it
    // gives that joiner blank inputs for the ticks it missed, and the joiner
    // catches up when it comes back. So on a joiner, its own input for a
    // tick is only final once the host has it (or has set it).
    // Joiner: own inputs are final up to here (from the host's ack or the
    // host's own copy of our port). Until set, the local inputs count.
    void SetLocalConfirmed(uint64_t Tick)
    {
        m_LocalConfirmedSet = true;
        if (Tick > m_LocalConfirmed)
        {
            m_LocalConfirmed = Tick;
        }
    }
    uint64_t LocalConfirmed() const
    {
        return !m_LocalConfirmedSet ? m_LocalLatest : (m_LocalConfirmed < m_LocalLatest ? m_LocalConfirmed : m_LocalLatest);
    }
    // Joiner: the host's word on our own input for a tick. Replaces our own
    // (and fills ticks we never read, while frozen); a tick that already
    // ran with a different input (LiveTick and before) is the rollback point.
    // Ticks must come in order from at most LocalLatest() + 1.
    void OverrideLocal(uint64_t Tick, uint32_t Buttons, uint64_t LiveTick);
    // A real (not predicted) input of any port, local or remote
    bool KnownInput(int Port, uint64_t Tick, uint32_t & Buttons) const;
    bool IsRemotePort(int Port) const
    {
        return Port >= 0 && Port < m_Players && Port != m_LocalPort;
    }

    // The four controller words for a tick, real or predicted, in port order.
    // Remembers what was used for each remote player so a later correction
    // can be detected.
    void InputsForTick(uint64_t Tick, uint32_t Buttons[4]);

    // Earliest tick that ran with a wrong prediction since the last call, or 0
    uint64_t TakeRollbackTick();
    // Every tick that ran with a wrong prediction since the last call, oldest
    // first (also clears what TakeRollbackTick returns)
    void TakeMispredictedTicks(std::vector<uint64_t> & Ticks);
    uint64_t PendingRollbackTick() const
    {
        return m_RollbackFrom;
    }

    // Stats
    uint64_t Mispredictions() const
    {
        return m_Mispredictions;
    }

private:
    struct SLOT
    {
        uint64_t Tick;
        uint32_t Buttons;
    };

    uint32_t PredictRemote(int Port, uint64_t Tick) const;
    bool FindRemote(int Port, uint64_t Tick, uint32_t & Buttons) const;
    bool FindHint(int Port, uint64_t Tick, uint32_t & Buttons) const;
    void CheckUsed(int Port, uint64_t Tick, uint32_t Buttons);
    void Mispredicted(uint64_t Tick);

    int m_LocalPort;
    int m_Players;
    uint32_t m_Delay;
    uint32_t m_RunAhead;
    uint64_t m_LocalLatest;
    uint64_t m_LocalConfirmed = 0;
    bool m_LocalConfirmedSet = false;
    uint64_t m_RemoteConfirmed[MaxPlayers]; // per port; the local port's is unused
    uint64_t m_RollbackFrom;
    uint64_t m_Mispredictions;
    std::vector<SLOT> m_Local;
    std::vector<SLOT> m_UsedLocal; // run-ahead: what each simulated tick used for the local port
    std::vector<SLOT> m_Remote[MaxPlayers];
    std::vector<SLOT> m_UsedRemote[MaxPlayers]; // what each simulated tick used for each remote port
    std::vector<SLOT> m_Hint[MaxPlayers];       // inputs heard straight from that player (not yet confirmed)
    std::vector<uint64_t> m_MispredictedTicks;
};
