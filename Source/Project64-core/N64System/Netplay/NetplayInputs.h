#pragma once
// Input bookkeeping for 2-player rollback, free of emulator and network code
// so it can be unit tested (Netplay/Tests).
//
// Time is counted in VI ticks (60 Hz on NTSC), numbered from 1. A local input
// read on tick t is used on tick t + delay by both machines. A remote input
// that has not arrived is predicted by repeating the last one received
// (Slippi's rule). When the real input arrives and differs from what a tick
// already used, that tick is the rollback point.
//
// Port 0 is always the host (player 1) and port 1 the joiner (player 2);
// ports 2 and 3 are unplugged and read as 0.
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

    CNetplayInputs(int LocalPort, uint32_t InputDelay);

    int LocalPort() const
    {
        return m_LocalPort;
    }
    uint32_t InputDelay() const
    {
        return m_Delay;
    }

    // Call once per new tick, in order (1, 2, 3...). Returns the tick the
    // input is for (Tick + delay).
    uint64_t AddLocalInput(uint64_t Tick, uint32_t Buttons);
    // Highest tick that has a local input
    uint64_t LocalLatest() const
    {
        return m_LocalLatest;
    }
    bool LocalInput(uint64_t Tick, uint32_t & Buttons) const;

    // A remote input for a tick (already delayed by the sender). Duplicates and
    // inputs older than the ring are ignored. Returns false if the input
    // contradicts one received earlier for the same tick (a broken peer).
    bool AddRemoteInput(uint64_t Tick, uint32_t Buttons);
    // Highest tick T such that every remote input up to T has arrived
    uint64_t RemoteConfirmed() const
    {
        return m_RemoteConfirmed;
    }
    // Ticks whose inputs are final for both players
    uint64_t Confirmed() const
    {
        return m_RemoteConfirmed < m_LocalLatest ? m_RemoteConfirmed : m_LocalLatest;
    }

    // The four controller words for a tick, real or predicted, in port order.
    // Remembers what was used for the remote player so a later correction can
    // be detected.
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

    uint32_t PredictRemote(uint64_t Tick) const;
    bool FindRemote(uint64_t Tick, uint32_t & Buttons) const;

    int m_LocalPort;
    uint32_t m_Delay;
    uint64_t m_LocalLatest;
    uint64_t m_RemoteConfirmed;
    uint64_t m_RollbackFrom;
    uint64_t m_Mispredictions;
    std::vector<SLOT> m_Local;
    std::vector<SLOT> m_Remote;
    std::vector<SLOT> m_UsedRemote; // what each simulated tick used for the remote port
    std::vector<uint64_t> m_MispredictedTicks;
};
