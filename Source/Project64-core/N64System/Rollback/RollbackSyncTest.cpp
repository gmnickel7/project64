#include "stdafx.h"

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
    return new CRollbackSyncTest(System, Interval, Depth, Log);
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
    m_TotalDesyncFrames(0)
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
    m_Frame += 1;
    INPUT & Input = InputSlot(m_Frame);
    if (m_ResimTarget != 0 && Input.Frame == m_Frame)
    {
        // Re-simulating: feed the input the original timeline saw
        memcpy(Buttons, Input.Buttons, sizeof(Input.Buttons));
    }
    else
    {
        Input.Frame = m_Frame;
        memcpy(Input.Buttons, Buttons, sizeof(Input.Buttons));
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
    m_SaveUsTotal += SaveUs;
    m_SaveUsMax = SaveUs > m_SaveUsMax ? SaveUs : m_SaveUsMax;
    m_SaveCount += 1;

    SNAPSHOT & Current = Slot(m_Frame);
    if (m_ResimTarget != 0)
    {
        if (Current.Frame == m_Frame && Current.Data != m_Scratch && ReportDesync(m_Frame, Current.Data, m_Scratch))
        {
            m_DesyncsThisRollback += 1;
            m_TotalDesyncFrames += 1;
        }
    }
    Current.Frame = m_Frame;
    Current.Data.swap(m_Scratch);

    if (m_ResimTarget != 0 && m_Frame >= m_ResimTarget)
    {
        double ResimMs = (NowUs() - m_ResimStartUs) / 1000.0;
        if (m_Log != nullptr)
        {
            fprintf(m_Log, "rollback,%llu,%u,,,%.0f,%u,%.2f,%.2f,%u,%u,\n", (unsigned long long)m_Frame, m_Depth, m_LoadUs,
                    m_LoadDirtyPages, ResimMs, ResimMs / m_Depth, m_DesyncsThisRollback,
                    CFlashRam::WritesSinceReset - m_FlashWritesAtRollback);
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
        m_ResimStartUs = NowUs();
        m_FlashWritesAtRollback = CFlashRam::WritesSinceReset;
        m_DesyncsThisRollback = 0;
        m_LoadDirtyPages = 0;
        if (!m_System.LoadStateFromBuffer(Target.Data, &m_LoadDirtyPages))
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
        fprintf(m_Log, "summary,%llu,%u,%.0f,%.0f,,,,,%llu,%u,%llu rollbacks; %u frames with EXL set; snapshot %u bytes\n",
                (unsigned long long)m_Frame, m_Depth, m_SaveUsTotal / m_SaveCount, m_SaveUsMax,
                (unsigned long long)m_TotalDesyncFrames, CFlashRam::WritesSinceReset, (unsigned long long)m_TotalRollbacks,
                m_ExceptionLevelFrames, (uint32_t)Slot(m_Frame).Data.size());
        fflush(m_Log);
    }
    m_SaveUsTotal = 0;
    m_SaveUsMax = 0;
    m_SaveCount = 0;
    m_ExceptionLevelFrames = 0;
}
