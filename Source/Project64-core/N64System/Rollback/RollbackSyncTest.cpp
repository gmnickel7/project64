#include "stdafx.h"

#include "RollbackProfile.h"
#include "RollbackSyncTest.h"
#include <Project64-core/N64System/SaveType/FlashRam.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Notification.h>
#include <chrono>
#include <stdlib.h>
#include <string.h>

CRollbackSyncTest * CRollbackSyncTest::CreateFromEnvironment(CN64System & System)
{
    const char * Spec = getenv("PJ64_ROLLBACK_SYNCTEST");
    if (Spec == nullptr || Spec[0] == '\0')
    {
        return nullptr;
    }
    unsigned int Interval = 60, Depth = 7;
    if (sscanf(Spec, "%u,%u", &Interval, &Depth) < 1 || Interval < 2 || Depth < 1 || Depth >= Interval)
    {
        Interval = 60;
        Depth = 7;
    }
    const char * LogPath = getenv("PJ64_ROLLBACK_LOG");
    FILE * Log = fopen(LogPath != nullptr && LogPath[0] != '\0' ? LogPath : "rollback_synctest.csv", "w");
    if (Log != nullptr)
    {
        fprintf(Log, "kind,frame,depth,save_us_avg,save_us_max,load_us,dirty_pages,resim_ms,resim_ms_per_frame,desync_frames,flash_writes,detail\n");
        fflush(Log);
    }
    CRollbackSyncTest * Test = new CRollbackSyncTest(System, Interval, Depth, Log);
    // PJ64_ROLLBACK_STOP_FRAME=N: treat the input recording as ending at frame N (short runs)
    const char * StopFrame = getenv("PJ64_ROLLBACK_STOP_FRAME");
    Test->m_StopFrame = StopFrame != nullptr ? strtoull(StopFrame, nullptr, 10) : 0;

    // Input recording / playback, so a play session can be re-run (and rolled back) unattended.
    // File: "PJRI" magic, then 4 x uint32 buttons per frame.
    const char * PlayPath = getenv("PJ64_ROLLBACK_INPUT_PLAY");
    const char * RecordPath = getenv("PJ64_ROLLBACK_INPUT_RECORD");
    if (PlayPath != nullptr && PlayPath[0] != '\0')
    {
        Test->m_InputPlay = fopen(PlayPath, "rb");
        char Magic[4] = {0};
        if (Test->m_InputPlay == nullptr || fread(Magic, 1, 4, Test->m_InputPlay) != 4 || memcmp(Magic, "PJRI", 4) != 0)
        {
            Test->LogLine("error,0,0,,,,,,,,,cannot read input recording");
            if (Test->m_InputPlay != nullptr)
            {
                fclose(Test->m_InputPlay);
                Test->m_InputPlay = nullptr;
            }
        }
    }
    else if (RecordPath != nullptr && RecordPath[0] != '\0')
    {
        Test->m_InputRecord = fopen(RecordPath, "wb");
        if (Test->m_InputRecord != nullptr)
        {
            fwrite("PJRI", 1, 4, Test->m_InputRecord);
        }
    }
    return Test;
}

void CRollbackSyncTest::LogLine(const char * Line)
{
    if (m_Log != nullptr)
    {
        fprintf(m_Log, "%s\n", Line);
        fflush(m_Log);
    }
}

void CRollbackSyncTest::LiveInput(uint32_t Buttons[4])
{
    if (m_InputPlay != nullptr)
    {
        uint32_t Recorded[4];
        if ((m_StopFrame == 0 || m_Frame < m_StopFrame) && fread(Recorded, sizeof(Recorded), 1, m_InputPlay) == 1)
        {
            memcpy(Buttons, Recorded, sizeof(Recorded));
        }
        else
        {
            LogLine(stdstr_f("input-end,%llu,,,,,,,,,,end of input recording", (unsigned long long)m_Frame).c_str());
            fclose(m_InputPlay);
            m_InputPlay = nullptr;
            m_InputEnded = true;
        }
    }
    if (m_InputEnded)
    {
        memset(Buttons, 0, sizeof(uint32_t) * 4);
    }
    if (m_InputRecord != nullptr)
    {
        fwrite(Buttons, sizeof(uint32_t) * 4, 1, m_InputRecord);
        if ((m_Frame % 60) == 0)
        {
            fflush(m_InputRecord);
        }
    }
}

uint64_t CRollbackSyncTest::Hash(const std::vector<uint8_t> & Data, size_t Start, size_t End)
{
    // FNV-1a over 64-bit words; only used to compare two runs of the same recording
    uint64_t h = 1469598103934665603ULL;
    size_t i = Start;
    for (; i + 8 <= End; i += 8)
    {
        uint64_t Word;
        memcpy(&Word, Data.data() + i, sizeof(Word));
        h = (h ^ Word) * 1099511628211ULL;
    }
    for (; i < End; i++)
    {
        h = (h ^ Data[i]) * 1099511628211ULL;
    }
    return h;
}

CRollbackSyncTest::CRollbackSyncTest(CN64System & System, uint32_t Interval, uint32_t Depth, FILE * Log) :
    m_System(System),
    m_Interval(Interval),
    m_Depth(Depth),
    m_Log(Log),
    m_Ring(Depth + 2),
    m_Inputs(Depth + 2),
    m_Frame(0),
    m_ResimTarget(0),
    m_LastRollbackFrame(0),
    m_ResimStartUs(0),
    m_LoadUs(0),
    m_LoadDirtyPages(0),
    m_FlashWritesAtRollback(0),
    m_DesyncsThisRollback(0),
    m_SaveUsTotal(0),
    m_SaveUsMax(0),
    m_SaveCount(0),
    m_ExceptionLevelFrames(0),
    m_TotalRollbacks(0),
    m_TotalDesyncFrames(0),
    m_InputPlay(nullptr),
    m_InputRecord(nullptr),
    m_InputEnded(false),
    m_StopFrame(0),
    m_LoadCodePages(0),
    m_LiveResumeUs(0),
    m_LiveAtResume(),
    m_LiveMeasured()
{
    for (size_t i = 0; i < m_Ring.size(); i++)
    {
        m_Ring[i].Frame = UINT64_MAX;
        m_Inputs[i].Frame = UINT64_MAX;
    }
}

CRollbackSyncTest::~CRollbackSyncTest()
{
    if (m_Log != nullptr)
    {
        WriteSummary();
        fclose(m_Log);
    }
    if (m_InputPlay != nullptr)
    {
        fclose(m_InputPlay);
    }
    if (m_InputRecord != nullptr)
    {
        fclose(m_InputRecord);
    }
}

double CRollbackSyncTest::NowUs()
{
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

CRollbackSyncTest::SNAPSHOT & CRollbackSyncTest::Slot(uint64_t Frame)
{
    return m_Ring[(size_t)(Frame % m_Ring.size())];
}

CRollbackSyncTest::INPUT & CRollbackSyncTest::InputSlot(uint64_t Frame)
{
    return m_Inputs[(size_t)(Frame % m_Inputs.size())];
}

void CRollbackSyncTest::OnViRefresh(uint32_t Buttons[4])
{
    // A live frame's emulation cost, for comparison with replayed frames: the time since the
    // previous live frame was shown, minus RSP work and the snapshot measured on their own
    if (m_LiveResumeUs != 0)
    {
        const RollbackProfile & Now = g_RollbackLiveProfile;
        double PartsUs = (Now.DlistUs - m_LiveAtResume.DlistUs) + (Now.AlistUs - m_LiveAtResume.AlistUs) +
                         (Now.RspOtherUs - m_LiveAtResume.RspOtherUs) + (Now.SaveUs - m_LiveAtResume.SaveUs);
        m_LiveMeasured.DlistUs += Now.DlistUs - m_LiveAtResume.DlistUs;
        m_LiveMeasured.AlistUs += Now.AlistUs - m_LiveAtResume.AlistUs;
        m_LiveMeasured.RspOtherUs += Now.RspOtherUs - m_LiveAtResume.RspOtherUs;
        m_LiveMeasured.SaveUs += Now.SaveUs - m_LiveAtResume.SaveUs;
        m_LiveMeasured.EmuUs += (NowUs() - m_LiveResumeUs) - PartsUs;
        m_LiveMeasured.Frames += 1;
        m_LiveResumeUs = 0;
    }
    m_Frame += 1;
    INPUT & Input = InputSlot(m_Frame);
    if (m_ResimTarget != 0 && Input.Frame == m_Frame)
    {
        // Re-simulating: feed the input the original timeline saw
        memcpy(Buttons, Input.Buttons, sizeof(Input.Buttons));
    }
    else
    {
        LiveInput(Buttons);
        Input.Frame = m_Frame;
        memcpy(Input.Buttons, Buttons, sizeof(Input.Buttons));
    }
}

void CRollbackSyncTest::OnFrameShown()
{
    // Start timing the next live frame, unless this frame was replayed
    if (!IsResimulating() && m_ResimTarget == 0)
    {
        m_LiveAtResume = g_RollbackLiveProfile;
        m_LiveResumeUs = NowUs();
    }
}

void CRollbackSyncTest::OnSafePoint()
{
    if (m_System.m_Reg.STATUS_REGISTER.ExceptionLevel != 0)
    {
        m_ExceptionLevelFrames += 1;
    }

    double t0 = NowUs();
    m_System.SaveStateToBuffer(m_Scratch, m_Sections.empty() ? &m_Sections : nullptr);
    double SaveUs = NowUs() - t0;
    if (m_ResimTarget != 0)
    {
        g_RollbackResimProfile.SaveUs += SaveUs;
    }
    else
    {
        g_RollbackLiveProfile.SaveUs += SaveUs;
    }
    m_SaveUsTotal += SaveUs;
    m_SaveUsMax = SaveUs > m_SaveUsMax ? SaveUs : m_SaveUsMax;
    m_SaveCount += 1;

    SNAPSHOT & Current = Slot(m_Frame);
    if (m_ResimTarget != 0)
    {
        double c0 = NowUs();
        if (Current.Frame == m_Frame && Current.Data != m_Scratch && ReportDesync(m_Frame, Current.Data, m_Scratch))
        {
            m_DesyncsThisRollback += 1;
            m_TotalDesyncFrames += 1;
        }
        g_RollbackResimProfile.CompareUs += NowUs() - c0;
    }
    Current.Frame = m_Frame;
    Current.Data.swap(m_Scratch);

    // PJ64_ROLLBACK_EXPORT="file|frame": that frame's snapshot goes to a file.
    // PJ64_ROLLBACK_IMPORT="file": another run of the same recording loads it
    // at its first frame and carries on from the exported frame. The "hash"
    // rows of both runs must then agree: the proof that a copy of the game
    // which never ran the earlier frames can take a running match over (a
    // netplay player rejoining).
    static const char * const Export = getenv("PJ64_ROLLBACK_EXPORT");
    static const char * const Import = getenv("PJ64_ROLLBACK_IMPORT");
    if (Export != nullptr && m_ResimTarget == 0)
    {
        std::string Spec = Export;
        size_t Bar = Spec.find('|');
        if (Bar != std::string::npos && strtoull(Spec.c_str() + Bar + 1, nullptr, 10) == m_Frame)
        {
            FILE * File = fopen(Spec.substr(0, Bar).c_str(), "wb");
            if (File != nullptr)
            {
                uint64_t Frame = m_Frame;
                uint32_t SaveUsing = (uint32_t)m_System.m_SaveUsing;
                fwrite("PJRX", 1, 4, File);
                fwrite(&Frame, sizeof(Frame), 1, File);
                fwrite(&SaveUsing, sizeof(SaveUsing), 1, File);
                fwrite(Current.Data.data(), 1, Current.Data.size(), File);
                fclose(File);
                LogLine(stdstr_f("export,%llu,,,,,,,,,,%u bytes, save chip %u", (unsigned long long)m_Frame, (unsigned)Current.Data.size(), SaveUsing).c_str());
            }
        }
    }
    if (Import != nullptr && m_Frame == 1 && m_ResimTarget == 0)
    {
        FILE * File = fopen(Import, "rb");
        char Magic[4] = {0};
        uint64_t Frame = 0;
        uint32_t SaveUsing = 0;
        bool Ok = File != nullptr && fread(Magic, 1, 4, File) == 4 && memcmp(Magic, "PJRX", 4) == 0 && fread(&Frame, sizeof(Frame), 1, File) == 1 && fread(&SaveUsing, sizeof(SaveUsing), 1, File) == 1;
        std::vector<uint8_t> Data;
        if (Ok)
        {
            uint8_t Chunk[65536];
            size_t Got = 0;
            while ((Got = fread(Chunk, 1, sizeof(Chunk), File)) > 0)
            {
                Data.insert(Data.end(), Chunk, Chunk + Got);
            }
            double l0 = NowUs();
            Ok = m_System.LoadStateFromOtherMachine(Data, SaveUsing);
            LogLine(stdstr_f("import,%llu,%.2f,,,,,,,,,%s: %u bytes, save chip %u; ms to load", (unsigned long long)Frame, (NowUs() - l0) / 1000.0, Ok ? "loaded" : "FAILED", (unsigned)Data.size(), SaveUsing).c_str());
        }
        else
        {
            LogLine("error,0,0,,,,,,,,,cannot read the exported snapshot");
        }
        if (File != nullptr)
        {
            fclose(File);
        }
        if (Ok)
        {
            // Carry on as that frame: nothing from before it is kept, and the
            // recording continues with the frame after it
            for (size_t i = 0; i < m_Ring.size(); i++)
            {
                m_Ring[i].Frame = UINT64_MAX;
                m_Inputs[i].Frame = UINT64_MAX;
            }
            m_Frame = Frame;
            m_LastRollbackFrame = Frame;
            if (m_InputPlay != nullptr)
            {
                fseek(m_InputPlay, 4 + (long)(Frame * sizeof(uint32_t) * 4), SEEK_SET);
            }
            return;
        }
    }

    // Whole-machine hash every 300 live frames, to check two runs of one recording match
    if (m_ResimTarget == 0 && (m_InputPlay != nullptr || m_InputRecord != nullptr || m_InputEnded) && (m_Frame % 300) == 0)
    {
        // Per-section hashes; the ignored section (audio plugin thread state) is left out
        std::string Detail;
        uint64_t Total = 1469598103934665603ULL;
        for (size_t s = 0; s < m_Sections.size(); s++)
        {
            if (strcmp(m_Sections[s].Name, RollbackIgnoredSection) == 0)
            {
                continue;
            }
            size_t Start = m_Sections[s].Offset;
            size_t End = s + 1 < m_Sections.size() ? m_Sections[s + 1].Offset : Current.Data.size();
            uint64_t h = Hash(Current.Data, Start, End);
            Total = (Total ^ h) * 1099511628211ULL;
            Detail += stdstr_f(" %s=%016llX", m_Sections[s].Name, (unsigned long long)h);
        }
        LogLine(stdstr_f("hash,%llu,,,,,,,,,,%016llX%s", (unsigned long long)m_Frame, (unsigned long long)Total, Detail.c_str()).c_str());
    }

    if (m_ResimTarget != 0 && m_Frame >= m_ResimTarget)
    {
        double ResimMs = (NowUs() - m_ResimStartUs) / 1000.0;
        if (m_Log != nullptr)
        {
            // detail: milliseconds per part of the re-simulation; "emu" is everything else
            // (CPU, timers, interrupts). The comparison only exists in this test.
            const RollbackProfile & P = g_RollbackResimProfile;
            double EmuMs = ResimMs - m_LoadUs / 1000.0 - (P.DlistUs + P.AlistUs + P.RspOtherUs + P.SaveUs + P.CompareUs) / 1000.0;
            fprintf(m_Log, "rollback,%llu,%u,,,%.0f,%u,%.2f,%.2f,%u,%u,dlist=%.2f(%u) alist=%.2f(%u) rsp=%.2f save=%.2f cmp=%.2f emu=%.2f codepages=%u\n",
                    (unsigned long long)m_Frame, m_Depth, m_LoadUs, m_LoadDirtyPages, ResimMs, ResimMs / m_Depth, m_DesyncsThisRollback,
                    CFlashRam::WritesSinceReset - m_FlashWritesAtRollback, P.DlistUs / 1000.0, P.Dlists, P.AlistUs / 1000.0,
                    P.Alists, P.RspOtherUs / 1000.0, P.SaveUs / 1000.0, P.CompareUs / 1000.0, EmuMs, m_LoadCodePages);
            fflush(m_Log);
        }
        m_ResimTarget = 0;
    }

    if (m_SaveCount >= 600)
    {
        WriteSummary();
    }

    // m_LastRollbackFrame: after re-simulating up to frame N the counter is back at N,
    // and without this check the test would roll back at N again, forever
    if (m_ResimTarget == 0 && m_Frame > m_LastRollbackFrame && m_Frame > m_Depth + 1 && (m_Frame % m_Interval) == 0)
    {
        m_LastRollbackFrame = m_Frame;
        SNAPSHOT & Target = Slot(m_Frame - m_Depth);
        if (Target.Frame != m_Frame - m_Depth)
        {
            return;
        }
        g_RollbackResimProfile.Reset();
        m_LiveResumeUs = 0;
        m_ResimStartUs = NowUs();
        m_FlashWritesAtRollback = CFlashRam::WritesSinceReset;
        m_DesyncsThisRollback = 0;
        m_LoadDirtyPages = 0;
        m_LoadCodePages = 0;
        if (!m_System.LoadStateFromBuffer(Target.Data, &m_LoadDirtyPages, &m_LoadCodePages))
        {
            if (m_Log != nullptr)
            {
                fprintf(m_Log, "error,%llu,%u,,,,,,,,,load failed\n", (unsigned long long)m_Frame, m_Depth);
                fflush(m_Log);
            }
            return;
        }
        m_LoadUs = NowUs() - m_ResimStartUs;
        m_ResimTarget = m_Frame;
        m_Frame -= m_Depth;
        m_TotalRollbacks += 1;
    }
}

bool CRollbackSyncTest::ReportDesync(uint64_t Frame, const std::vector<uint8_t> & Expected, const std::vector<uint8_t> & Actual)
{
    if (Expected.size() != Actual.size() || m_Sections.empty())
    {
        if (m_Log != nullptr)
        {
            fprintf(m_Log, "desync,%llu,%u,,,,,,,,,snapshot size %u vs %u\n", (unsigned long long)Frame, m_Depth, (uint32_t)Expected.size(), (uint32_t)Actual.size());
            fflush(m_Log);
        }
        return true;
    }

    // One entry per differing section: name, bytes that differ, first and last offset
    std::string Detail;
    const char * FirstSection = nullptr;
    for (size_t s = 0; s < m_Sections.size(); s++)
    {
        size_t Start = m_Sections[s].Offset;
        size_t End = s + 1 < m_Sections.size() ? m_Sections[s + 1].Offset : Expected.size();
        if (strcmp(m_Sections[s].Name, RollbackIgnoredSection) == 0)
        {
            continue;
        }
        uint32_t DiffBytes = 0;
        size_t First = 0, Last = 0;
        for (size_t i = Start; i < End; i++)
        {
            if (Expected[i] != Actual[i])
            {
                if (DiffBytes == 0)
                {
                    First = i;
                }
                Last = i;
                DiffBytes += 1;
            }
        }
        if (DiffBytes == 0)
        {
            continue;
        }
        if (FirstSection == nullptr)
        {
            FirstSection = m_Sections[s].Name;
        }
        Detail += stdstr_f("%s%s: %u bytes at +0x%X..+0x%X", Detail.empty() ? "" : "; ", m_Sections[s].Name, DiffBytes,
                           (uint32_t)(First - Start), (uint32_t)(Last - Start));
    }
    if (FirstSection == nullptr)
    {
        return false; // only plugin-owned values differed
    }
    if (m_Log != nullptr)
    {
        fprintf(m_Log, "desync,%llu,%u,,,,,,,,,%s\n", (unsigned long long)Frame, m_Depth, Detail.c_str());
        fflush(m_Log);
    }
    if (m_TotalDesyncFrames == 0)
    {
        g_Notify->DisplayMessage(5, stdstr_f("Rollback sync test: desync at frame %llu in %s", (unsigned long long)Frame, FirstSection).c_str());
    }
    return true;
}

void CRollbackSyncTest::WriteSummary()
{
    if (m_Log != nullptr && m_SaveCount > 0)
    {
        const RollbackProfile & L = m_LiveMeasured;
        double n = L.Frames != 0 ? L.Frames : 1;
        fprintf(m_Log, "summary,%llu,%u,%.0f,%.0f,,,,,%llu,%u,%llu rollbacks; %u frames with EXL set; snapshot %u bytes; live per frame over %u frames: dlist=%.2f alist=%.2f rsp=%.2f save=%.2f emu=%.2f\n",
                (unsigned long long)m_Frame, m_Depth, m_SaveUsTotal / m_SaveCount, m_SaveUsMax,
                (unsigned long long)m_TotalDesyncFrames, CFlashRam::WritesSinceReset, (unsigned long long)m_TotalRollbacks,
                m_ExceptionLevelFrames, (uint32_t)Slot(m_Frame).Data.size(), L.Frames, L.DlistUs / n / 1000.0,
                L.AlistUs / n / 1000.0, L.RspOtherUs / n / 1000.0, L.SaveUs / n / 1000.0, L.EmuUs / n / 1000.0);
        fflush(m_Log);
    }
    m_LiveMeasured.Reset();
    m_SaveUsTotal = 0;
    m_SaveUsMax = 0;
    m_SaveCount = 0;
    m_ExceptionLevelFrames = 0;
}
