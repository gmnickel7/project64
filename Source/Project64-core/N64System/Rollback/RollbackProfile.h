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
    double EmuUs;      // live frames only: everything else between two VI refreshes
    uint32_t Dlists;
    uint32_t Alists;
    uint32_t Frames; // live frames only: frames measured in EmuUs
    // Netplay, live frames: time inside the graphics plugin's UpdateScreen
    // (waits for the display with vsync on) and inside the audio plugin's
    // AiLenChanged (waits while its buffer is full with "Sync audio")
    double PresentUs;
    double AudioWaitUs;
    double AudioWaitMaxUs;
    uint32_t Presents;
    uint32_t AudioCalls;

    void Reset()
    {
        DlistUs = AlistUs = RspOtherUs = SaveUs = CompareUs = EmuUs = 0;
        Dlists = Alists = Frames = 0;
        PresentUs = AudioWaitUs = AudioWaitMaxUs = 0;
        Presents = AudioCalls = 0;
    }
};

// Totals for the rollback in progress
extern RollbackProfile g_RollbackResimProfile;
// Totals for live frames since the last sync test summary, to compare a live frame's
// emulation cost with a replayed one
extern RollbackProfile g_RollbackLiveProfile;

double RollbackNowUs();
