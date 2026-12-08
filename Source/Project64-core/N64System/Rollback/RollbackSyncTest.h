#pragma once
// Rollback sync test (prototype).
//
// Enabled with the environment variable PJ64_ROLLBACK_SYNCTEST=<N>,<K>, for example "60,7".
// Every frame the whole machine is snapshotted into RAM. Every N frames the emulator
// loads the snapshot from K frames ago and re-runs those K frames with the recorded
// input, which is exactly the work a real rollback does. Each re-simulated frame's
// snapshot is compared byte for byte with the original, so any state that is not
// captured or any non-determinism shows up as a desync naming the section that
// differs. Timings go to a CSV (PJ64_ROLLBACK_LOG, default rollback_synctest.csv).
#include <stdint.h>
#include <stdio.h>
#include <vector>

#include <Project64-core/N64System/N64System.h>
#include <Project64-core/N64System/Rollback/RollbackDriver.h>
#include <Project64-core/N64System/Rollback/RollbackProfile.h>

// Snapshot section holding values that only plugin threads write; never compared
extern const char * const RollbackIgnoredSection;
// Snapshot section holding the latched pad words (netplay doesn't hash it)
extern const char * const RollbackButtonsSection;

class CRollbackSyncTest :
    public CRollbackDriver
{
public:
    static CRollbackSyncTest * CreateFromEnvironment(CN64System & System);
    ~CRollbackSyncTest();

    // True while replaying the frames before the current one after a rollback. The
    // last replayed frame is the current frame, which is shown and paced normally.
    bool IsResimulating() const override
    {
        return m_ResimTarget != 0 && m_Frame < m_ResimTarget;
    }

    // Called at every VI refresh, after the controller plugin was polled
    void OnViRefresh(uint32_t Buttons[4]) override;
    // Called from CSystemEvents at the next safe point after OnViRefresh
    void OnSafePoint() override;
    // Called at the end of a VI refresh, after the frame was shown and paced
    void OnFrameShown() override;

private:
    CRollbackSyncTest(CN64System & System, uint32_t Interval, uint32_t Depth, FILE * Log);
    CRollbackSyncTest();
    CRollbackSyncTest(const CRollbackSyncTest &);
    CRollbackSyncTest & operator=(const CRollbackSyncTest &);

    struct SNAPSHOT
    {
        uint64_t Frame;
        std::vector<uint8_t> Data;
    };
    struct INPUT
    {
        uint64_t Frame;
        uint32_t Buttons[4];
    };

    SNAPSHOT & Slot(uint64_t Frame);
    INPUT & InputSlot(uint64_t Frame);
    bool ReportDesync(uint64_t Frame, const std::vector<uint8_t> & Expected, const std::vector<uint8_t> & Actual);
    void WriteSummary();
    void LogLine(const char * Line);
    void LiveInput(uint32_t Buttons[4]);
    static uint64_t Hash(const std::vector<uint8_t> & Data, size_t Start, size_t End);
    static double NowUs();

    CN64System & m_System;
    const uint32_t m_Interval;
    const uint32_t m_Depth;
    FILE * m_Log;

    std::vector<SNAPSHOT> m_Ring;
    std::vector<INPUT> m_Inputs;
    std::vector<uint8_t> m_Scratch;
    ROLLBACK_SECTIONS m_Sections;

    uint64_t m_Frame;
    uint64_t m_ResimTarget; // 0 when not re-simulating
    uint64_t m_LastRollbackFrame;
    double m_ResimStartUs;
    double m_LoadUs;
    uint32_t m_LoadDirtyPages;
    uint32_t m_FlashWritesAtRollback;
    uint32_t m_DesyncsThisRollback;

    // Running stats, flushed every 600 frames
    double m_SaveUsTotal;
    double m_SaveUsMax;
    uint32_t m_SaveCount;
    uint32_t m_ExceptionLevelFrames;
    uint64_t m_TotalRollbacks;
    uint64_t m_TotalDesyncFrames;

    // PJ64_ROLLBACK_INPUT_PLAY / PJ64_ROLLBACK_INPUT_RECORD (live timeline only)
    FILE * m_InputPlay;
    FILE * m_InputRecord;
    bool m_InputEnded;
    uint64_t m_StopFrame;     // PJ64_ROLLBACK_STOP_FRAME, 0 = whole recording
    uint32_t m_LoadCodePages; // dirty pages on load that held compiled code

    // Live frame timing (see OnViRefresh)
    double m_LiveResumeUs;
    RollbackProfile m_LiveAtResume;
    RollbackProfile m_LiveMeasured;
};
