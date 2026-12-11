#pragma once
// Connects a netplay session to the running emulator: CN64System calls the
// CRollbackDriver hooks, and the rollback loop (CNetplayLoop) does the work
// through the INetplayMachine calls implemented here.
//
// Also handles what happens once per game: the host's save is read and sent
// (the joiner waits for it), both machines get the same controller layout
// (ports 1 and 2 plain controllers, no paks), and everything is undone when
// the game closes.
#include "NetplayLoop.h"
#include <Project64-core/N64System/N64System.h>
#include <Project64-core/N64System/Rollback/RollbackDriver.h>
#include <Project64-core/N64System/Rollback/RollbackProfile.h>
#include <stdio.h>

// Diagnostics for bug reports from real matches (no IP addresses kept),
// always written as things happen in the Logs folder next to Project64.exe,
// so nothing depends on the player clicking anything:
// Logs/netplay-events.log (what happened, with UTC times), the last
// matches' detailed logs in Logs/netplay-history (a match cut off by a
// crash is kept too), and Logs/netplay-server.log (what the connect-code
// server saw of each match, fetched 15 s in and when it ends). Each is size-capped.
// Opens the events log; call once when the app starts.
void NetplayOpenEventLog(const std::string & AppInfo);
// Zips the netplay logs, what the connect-code server logged about the
// recent codes (Server may be empty) and Info into Folder. Returns the
// zip's path, or empty with Error.
std::string NetplaySaveBugReport(const std::string & Folder, const std::string & Server, const std::string & Info, std::string & Error);

class CNetplayDriver :
    public CRollbackDriver,
    private INetplayMachine
{
public:
    CNetplayDriver(CN64System & System, const std::shared_ptr<CNetplaySession> & Session);
    ~CNetplayDriver();

    bool IsResimulating() const override
    {
        return m_Loop->IsResimulating();
    }
    void OnViRefresh(uint32_t Buttons[4]) override;
    void OnSafePoint() override;
    bool PacesFrames() const override
    {
        return true;
    }
    bool ShowsFrameEarly() const override
    {
        return m_Loop->ShowsEarly();
    }
    bool NextFrameHidden() const override
    {
        return m_Loop->NextFrameHidden();
    }
    void WaitToPresent() override;
    void OnFramePresented(bool BeforeViRefresh) override
    {
        m_Loop->OnFrameShown(BeforeViRefresh);
    }

private:
    CNetplayDriver();
    CNetplayDriver(const CNetplayDriver &);
    CNetplayDriver & operator=(const CNetplayDriver &);

    // INetplayMachine
    bool SaveState(std::vector<uint8_t> & Data) override;
    bool LoadState(const std::vector<uint8_t> & Data) override;
    uint64_t HashState(const std::vector<uint8_t> & Data) override;
    bool ExportState(const std::vector<uint8_t> & Snapshot, std::vector<uint8_t> & Data, uint32_t & Extra) override;
    bool ImportState(const std::vector<uint8_t> & Data, uint32_t Extra) override;
    uint32_t ReadLocalController() override;
    void SetTickInputs(const uint32_t Buttons[4]) override;
    int TakePadRead() override;
    void PrepareLiveTick() override;
    bool StopRequested() override;
    void ShowStatus(const std::string & Text) override;
    void SessionEnded(const std::string & Text) override;
    void LogLine(const std::string & Line) override;
    void RescueUnfinishedLog(const char * Path);
    void FetchServerSide(bool MatchStarting);
    void DumpDesync(uint64_t Tick, const std::vector<uint8_t> & Snapshot) override;

    void SyncSave();
    void WaitForSave();
    static void WaitForSaveCallback(void * Context);

    CN64System & m_System;
    std::shared_ptr<CNetplaySession> m_Session;
    std::unique_ptr<CNetplayLoop> m_Loop;
    ROLLBACK_SECTIONS m_Sections;
    FILE * m_Log;
    FILE * m_InputFile; // PJ64_NETPLAY_INPUT: play a recording as this player's pad
    // PJ64_NETPLAY_RECORD: every tick's final inputs (both players), written
    // as a PJRI recording when the session ends, for offline replays
    std::string m_RecordPath;
    std::vector<uint32_t> m_Played; // 4 words per tick, tick 1 first
    void RecordPlayed(uint64_t Tick, const uint32_t Buttons[4]);
    std::string m_FailMessage;
    bool m_SaveReceived; // joiner: the host's save is in (or failed)
    // RDRAM byte ranges [first, end) left out of the desync hash
    // (PJ64_NETPLAY_HASH_SKIP, for testing frame buffer copies)
    std::vector<std::pair<uint32_t, uint32_t>> m_HashSkip;
    // A once-a-minute summary in the events log
    uint64_t m_SummaryTick, m_SummaryRollbacks, m_SummaryStalls, m_SummaryRollbackTicks;
    // PJ64_NETPLAY_SHOTS="folder|first tick|last tick": the graphics plugin
    // saves a screenshot of every frame shown for those ticks (to measure
    // how many ticks a game takes to show a button press)
    std::string m_ShotFolder;
    uint64_t m_ShotFirst, m_ShotLast;
    RollbackProfile m_TimingLast; // g_RollbackLiveProfile at the last "timing" row
    void LogTiming(uint64_t Live);
    void KeepMatchLog();
    std::string LogName() const;
    bool AnyRelayed();
    double WorstRttMs();
};
