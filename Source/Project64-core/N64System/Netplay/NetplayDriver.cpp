#include "stdafx.h"

#include "NetplayDriver.h"
#include <Common/path.h>
#include <Project64-core/N64System/Rollback/RollbackSyncTest.h>
#include <Project64-core/N64System/SaveType/FlashRam.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Plugin.h>
#include <Project64-core/Plugins/ControllerPlugin.h>
#include <algorithm>

#ifdef _WIN32
#include <Windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#endif

CNetplayDriver::CNetplayDriver(CN64System & System, const std::shared_ptr<CNetplaySession> & Session) :
    m_System(System),
    m_Session(Session),
    m_Log(nullptr),
    m_InputFile(nullptr),
    m_SaveReceived(true)
{
#ifdef _WIN32
    timeBeginPeriod(1); // 1 ms sleeps for pacing
#endif
    // Two copies on one PC (a localhost test) each get their own log
    CPath LogFile(g_Settings->LoadStringVal(Directory_Log).c_str(), m_Session->IsHost() ? "netplay-host.csv" : "netplay-joiner.csv");
    if (!LogFile.DirectoryExists())
    {
        LogFile.DirectoryCreate();
    }
    m_Log = fopen(LogFile, "w");
    LogLine("kind,tick,a,b,c,detail");

    // Unattended tests: this player's pad comes from an input recording
    // (the sync test's .pjri format: "PJRI", then 4 x uint32 per tick)
    const char * RecordPath = getenv("PJ64_NETPLAY_RECORD");
    if (RecordPath != nullptr && RecordPath[0] != '\0')
    {
        m_RecordPath = RecordPath;
        LogLine("record,0,,,," + m_RecordPath + " (written when the session ends; seed " + std::to_string(m_Session->Seed()) + ")");
    }
    const char * InputPath = getenv("PJ64_NETPLAY_INPUT");
    if (InputPath != nullptr && InputPath[0] != '\0')
    {
        m_InputFile = fopen(InputPath, "rb");
        char Magic[4] = {0};
        if (m_InputFile != nullptr && (fread(Magic, 1, 4, m_InputFile) != 4 || memcmp(Magic, "PJRI", 4) != 0))
        {
            fclose(m_InputFile);
            m_InputFile = nullptr;
        }
        LogLine(std::string("input-file,0,,,,") + (m_InputFile != nullptr ? "playing " : "cannot read ") + InputPath);
    }

    // Testing: "78F000-7FFFFF,..." (hex RDRAM addresses, inclusive) are left
    // out of the desync hash, e.g. frame buffers GLideN64 copies into
    const char * Skip = getenv("PJ64_NETPLAY_HASH_SKIP");
    for (const char * p = Skip; p != nullptr && *p != '\0';)
    {
        char * End = nullptr;
        unsigned long First = strtoul(p, &End, 16);
        if (End == p || *End != '-')
        {
            break;
        }
        p = End + 1;
        unsigned long Last = strtoul(p, &End, 16);
        if (End == p || Last < First)
        {
            break;
        }
        m_HashSkip.push_back(std::make_pair((uint32_t)First, (uint32_t)Last + 1));
        LogLine(stdstr_f("hash-skip,0,%X,%X,,RDRAM left out of the desync hash", (uint32_t)First, (uint32_t)Last));
        p = *End == ',' ? End + 1 : End;
    }

    std::string Code = m_Session->Link().SecurityCode();
    LogLine(Code.empty() ? std::string("secure,0,,,,NOT encrypted") : "secure,0,,,," + m_Session->Link().CipherSuite() + " security code " + Code + (m_Session->Link().Relayed() ? " (through the relay)" : ""));

    CControl_Plugin::SetNetplayLayout(true);
    m_Loop.reset(new CNetplayLoop(*this, m_Session));
    SyncSave();
}

CNetplayDriver::~CNetplayDriver()
{
    LogLine(stdstr_f("closed,%llu,%llu,%llu,%llu,live tick / rollbacks / rolled back ticks / stalls", (unsigned long long)m_Loop->LiveTick(),
                     (unsigned long long)m_Loop->Rollbacks(), (unsigned long long)m_Loop->RollbackTicks(), (unsigned long long)m_Loop->Stalls()));
    LogLine(stdstr_f("stats,%llu,%llu,%llu,,skipped rollbacks (game didn't read the pad) / snapshots taken / live tick", (unsigned long long)m_Loop->SkippedRollbacks(),
                     (unsigned long long)m_Loop->Snapshots(), (unsigned long long)m_Loop->LiveTick()));
    m_Loop.reset();
    m_Session->Leave("left the game");
    CNetplaySession::SetActive(std::shared_ptr<CNetplaySession>());
    CControl_Plugin::SetNetplayLayout(false);
    CFlashRam::SetNetplayImage(nullptr);
#ifdef _WIN32
    timeEndPeriod(1);
#endif
    if (m_Log != nullptr)
    {
        fclose(m_Log);
    }
    if (m_InputFile != nullptr)
    {
        fclose(m_InputFile);
    }
    if (!m_RecordPath.empty())
    {
        FILE * Record = fopen(m_RecordPath.c_str(), "wb");
        if (Record != nullptr)
        {
            fwrite("PJRI", 1, 4, Record);
            if (!m_Played.empty())
            {
                fwrite(m_Played.data(), sizeof(uint32_t), m_Played.size(), Record);
            }
            fclose(Record);
        }
    }
}

void CNetplayDriver::SyncSave()
{
    // The host's save is read once, here, and both players run from this copy
    // in memory. Nothing is ever written back to disk on either side.
    std::vector<uint8_t> Image;
    if (m_Session->IsHost())
    {
        if (!CFlashRam::ReadSaveFile(Image))
        {
            Image.clear(); // no save yet: both start with an erased chip
        }
        m_Session->SendSave(Image);
        LogLine(stdstr_f("save,0,%u,,,bytes sent", (unsigned)Image.size()));
    }
    else
    {
        // Received on the emulation thread (first tick, or the game's first
        // read of the chip if that comes sooner), so the window never hangs
        m_SaveReceived = false;
        CFlashRam::SetNetplayImagePending(&CNetplayDriver::WaitForSaveCallback, this);
        return;
    }
    CFlashRam::SetNetplayImage(&Image);
}

void CNetplayDriver::WaitForSaveCallback(void * Context)
{
    ((CNetplayDriver *)Context)->WaitForSave();
}

void CNetplayDriver::WaitForSave()
{
    if (m_SaveReceived)
    {
        return;
    }
    m_SaveReceived = true;
    g_Notify->DisplayMessage(0, "Netplay: receiving the host's save...");
    std::vector<uint8_t> Image;
    std::string Error;
    if (!m_Session->ReceiveSave(Image, 60000, Error))
    {
        m_FailMessage = "Netplay could not start: " + Error;
        LogLine("save,0,,,,failed: " + Error);
        Image.clear();
    }
    else
    {
        LogLine(stdstr_f("save,0,%u,,,bytes received", (unsigned)Image.size()));
    }
    CFlashRam::SetNetplayImage(&Image);
}

void CNetplayDriver::OnViRefresh(uint32_t Buttons[4])
{
    WaitForSave();
    if (!m_FailMessage.empty() && !m_Loop->Ended())
    {
        m_Loop->EndSession(m_FailMessage); // the host's save never arrived
    }
    m_Loop->OnTickStart(Buttons);
    RecordPlayed(m_Loop->Tick(), Buttons);
}

void CNetplayDriver::OnSafePoint()
{
    m_Loop->OnTickEnd();
}

bool CNetplayDriver::SaveState(std::vector<uint8_t> & Data)
{
    return m_System.SaveStateToBuffer(Data, m_Sections.empty() ? &m_Sections : nullptr);
}

bool CNetplayDriver::LoadState(const std::vector<uint8_t> & Data)
{
    return m_System.LoadStateFromBuffer(Data);
}

uint64_t CNetplayDriver::HashState(const std::vector<uint8_t> & Data)
{
    // Every section except values only the audio plugin's own thread writes,
    // and the latched pads: a wrong guess for a VI the game didn't read is
    // never rolled back, so it can stay in a snapshot without changing the game
    uint64_t Hash = 0;
    for (size_t s = 0; s < m_Sections.size(); s++)
    {
        if (strcmp(m_Sections[s].Name, RollbackIgnoredSection) == 0 ||
            strcmp(m_Sections[s].Name, RollbackButtonsSection) == 0)
        {
            continue;
        }
        size_t Start = m_Sections[s].Offset;
        size_t End = s + 1 < m_Sections.size() ? m_Sections[s + 1].Offset : Data.size();
        if (Start >= End || End > Data.size())
        {
            continue;
        }
        if (!m_HashSkip.empty() && strcmp(m_Sections[s].Name, "rdram") == 0)
        {
            // Hash around the skipped ranges (sorted not required: each
            // byte is kept unless some range covers it)
            size_t Pos = Start;
            while (Pos < End)
            {
                size_t Next = End;
                bool Skipped = false;
                for (size_t r = 0; r < m_HashSkip.size(); r++)
                {
                    size_t First = Start + m_HashSkip[r].first, Last = Start + m_HashSkip[r].second;
                    if (First <= Pos && Pos < Last)
                    {
                        Next = (std::min)(Last, End);
                        Skipped = true;
                        break;
                    }
                    if (First > Pos && First < Next)
                    {
                        Next = First;
                    }
                }
                if (!Skipped)
                {
                    Hash = CNetplaySession::HashBytes(Data.data() + Pos, Next - Pos, Hash);
                }
                Pos = Next;
            }
            continue;
        }
        Hash = CNetplaySession::HashBytes(Data.data() + Start, End - Start, Hash);
    }
    return Hash;
}

void CNetplayDriver::SetTickInputs(const uint32_t Buttons[4])
{
    memcpy(m_System.m_Buttons, Buttons, sizeof(m_System.m_Buttons));
    if (m_Loop)
    {
        RecordPlayed(m_Loop->Tick(), Buttons);
    }
}

void CNetplayDriver::RecordPlayed(uint64_t Tick, const uint32_t Buttons[4])
{
    if (m_RecordPath.empty() || Tick == 0 || Tick > 10000000)
    {
        return;
    }
    // A replay after a rollback overwrites what the tick had before
    size_t At = (size_t)(Tick - 1) * 4;
    if (m_Played.size() < At + 4)
    {
        m_Played.resize(At + 4, 0);
    }
    memcpy(&m_Played[At], Buttons, sizeof(uint32_t) * 4);
}

int CNetplayDriver::TakePadRead()
{
    bool Read = m_System.m_RollbackPadRead;
    m_System.m_RollbackPadRead = false;
    return Read ? 1 : 0;
}

uint32_t CNetplayDriver::ReadLocalController()
{
    if (m_InputFile != nullptr)
    {
        uint32_t Recorded[4] = {0};
        if (fread(Recorded, sizeof(Recorded), 1, m_InputFile) != 1)
        {
            return 0; // past the end: no buttons
        }
        return Recorded[0];
    }
    // The local player's pad is always the plugin's controller 1, whichever
    // port it plays on
    CControl_Plugin::fnGetKeys GetKeys = m_System.m_Plugins->Control()->GetKeys;
    if (GetKeys == nullptr)
    {
        return 0;
    }
    BUTTONS Keys;
    memset(&Keys, 0, sizeof(Keys));
    GetKeys(0, &Keys);
    return Keys.Value;
}

void CNetplayDriver::PrepareLiveTick()
{
    m_System.m_Plugins->Control()->ApplyNetplayLayout();
}

bool CNetplayDriver::StopRequested()
{
    return m_System.m_EndEmulation;
}

void CNetplayDriver::ShowStatus(const std::string & Text)
{
    g_Notify->DisplayMessage(0, Text.c_str());
}

void CNetplayDriver::SessionEnded(const std::string & Text)
{
    // The status bar cuts long text, so the instruction comes first
    std::string Message = "Close this window to play again. " + Text;
    g_Notify->DisplayMessage(0, Message.c_str());
    // An online game can't go on alone: pause it, and the player closes it.
    // The pause shows this message instead of "CPU paused".
    m_System.m_PauseMessage = Message;
    m_System.ExternalEvent(SysEvent_PauseCPU_FromMenu);
}

void CNetplayDriver::LogLine(const std::string & Line)
{
    if (m_Log != nullptr)
    {
        fprintf(m_Log, "%s\n", Line.c_str());
        fflush(m_Log);
    }
}

void CNetplayDriver::DumpDesync(uint64_t Tick, const std::vector<uint8_t> & Snapshot)
{
    CPath Dump(g_Settings->LoadStringVal(Directory_Log).c_str(), stdstr_f("netplay-desync-%s-%llu.bin", m_Session->IsHost() ? "host" : "joiner", (unsigned long long)Tick).c_str());
    FILE * File = fopen(Dump, "wb");
    if (File != nullptr)
    {
        fwrite(Snapshot.data(), 1, Snapshot.size(), File);
        fclose(File);
    }
}
