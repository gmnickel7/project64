#pragma once
// Where the time goes while re-simulating after a rollback (prototype instrumentation).
// All values are microseconds summed since the last Reset(); only the emulation thread
// writes them.
#include <stdint.h>

struct RollbackProfile
{
    double DlistUs;    // graphics plugin ProcessDList
    double AlistUs;    // audio lists (HLE in the audio plugin, or the RSP plugin)
    double RspOtherUs; // every other RSP task
    double SaveUs;     // snapshots taken while re-simulating
    double CompareUs;  // sync test comparison against the original snapshots
    uint32_t Dlists;
    uint32_t Alists;
    uint32_t SkippedDlists;

    void Reset()
    {
        DlistUs = AlistUs = RspOtherUs = SaveUs = CompareUs = 0;
        Dlists = Alists = SkippedDlists = 0;
    }
};

// Totals for the rollback in progress
extern RollbackProfile g_RollbackResimProfile;
// Live (not re-simulated) display lists, counted to check the skip-display-list shortcut:
// a live list that did not raise the DP interrupt means the shortcut would be wrong
extern uint32_t g_RollbackLiveDlists;
extern uint32_t g_RollbackLiveDlistsWithoutDp;

double RollbackNowUs();
