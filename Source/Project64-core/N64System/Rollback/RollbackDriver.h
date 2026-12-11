#pragma once
// What drives rollback for a running game: the local sync test
// (CRollbackSyncTest) or a netplay session (CNetplayDriver). CN64System calls
// these at each VI refresh and at the safe point that follows it.
#include <stdint.h>

class CRollbackDriver
{
public:
    virtual ~CRollbackDriver()
    {
    }

    // True while replaying ticks that were already run once: nothing is drawn,
    // no audio is sent to the plugin, and the speed limiter does not wait
    virtual bool IsResimulating() const = 0;
    // Called at every VI refresh, after the controller plugin was polled.
    // The driver may change the four controller words.
    virtual void OnViRefresh(uint32_t Buttons[4]) = 0;
    // Called from CSystemEvents at the next safe point after OnViRefresh
    virtual void OnSafePoint() = 0;
    // Called at the end of a VI refresh, after the frame was shown and paced
    virtual void OnFrameShown()
    {
    }
    // True when the frame the game has just finished is to be put on screen
    // at the start of the VI refresh, before OnViRefresh (which waits for
    // the next tick's time): netplay, so a button press shows sooner
    virtual bool ShowsFrameEarly() const
    {
        return false;
    }
    // With ShowsFrameEarly: whether that frame is left undrawn (a replay)
    virtual bool NextFrameHidden() const
    {
        return false;
    }
    // With ShowsFrameEarly, just before a frame is put on screen: the driver
    // may wait a moment so frames come at an even pace
    virtual void WaitToPresent()
    {
    }
    // A frame was put on screen (BeforeViRefresh: ahead of OnViRefresh)
    virtual void OnFramePresented(bool /*BeforeViRefresh*/)
    {
    }
    // True when the driver paces live ticks itself (netplay), so Project64's
    // own speed limiter must not wait as well
    virtual bool PacesFrames() const
    {
        return false;
    }
};
