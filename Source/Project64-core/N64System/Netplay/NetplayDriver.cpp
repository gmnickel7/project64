#include "stdafx.h"

#include "NetplayDriver.h"
#include "NetplayMatch.h"
#include "NetplaySave.h"
#include <Common/path.h>
#include <Project64-core/3rdParty/zip.h>
#include <Project64-core/N64System/N64Rom.h>
#include <Project64-core/N64System/Rollback/RollbackSyncTest.h>
#include <Project64-core/N64System/SaveType/FlashRam.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Plugin.h>
#include <Project64-core/Plugins/ControllerPlugin.h>
#include <algorithm>
#include <chrono>
#include <thread>
#include <time.h>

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
    m_SaveReceived(true),
    m_SummaryTick(0),
    m_SummaryRollbacks(0),
    m_SummaryStalls(0),
    m_SummaryRollbackTicks(0)
{
    m_TimingLast = g_RollbackLiveProfile;
    m_ShotFirst = m_ShotLast = 0;
    const char * Shots = getenv("PJ64_NETPLAY_SHOTS");
    if (Shots != nullptr)
    {
        std::string Text(Shots);
        size_t A = Text.find('|'), B = A == std::string::npos ? A : Text.find('|', A + 1);
        if (B != std::string::npos)
        {
            m_ShotFolder = Text.substr(0, A);
            m_ShotFirst = strtoull(Text.substr(A + 1, B - A - 1).c_str(), nullptr, 10);
            m_ShotLast = strtoull(Text.substr(B + 1).c_str(), nullptr, 10);
        }
    }
#ifdef _WIN32
    timeBeginPeriod(1); // 1 ms sleeps for pacing
#endif
    // Two copies on one PC (a localhost test) each get their own log
    CPath LogFile(g_Settings->LoadStringVal(Directory_Log).c_str(), LogName().c_str());
    if (!LogFile.DirectoryExists())
    {
        LogFile.DirectoryCreate();
    }
    RescueUnfinishedLog(LogFile);
    m_Log = fopen(LogFile, "w");
    LogLine("kind,tick,a,b,c,detail");
    {
        time_t Now = time(nullptr);
        char Stamp[32];
        strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", gmtime(&Now));
        std::string Code = m_Session->Link().MatchCode();
        LogLine(stdstr_f("info,0,,,,%s UTC; version %s; %s; code %s; other player %s; %s; %d players, port %d", Stamp, VER_FILE_VERSION_STR, m_Session->IsHost() ? "host" : "joiner",
                         Code.empty() ? "none (joined by address)" : Code.c_str(), m_Session->PeerNickname().c_str(), AnyRelayed() ? "through the relay" : "direct",
                         m_Session->Players(), m_Session->LocalPort() + 1));
        NetplayLog("game: starting as %s against %s (code %s, input delay %u, %s, ping %.0f ms, %d players)", m_Session->IsHost() ? "host" : "joiner", m_Session->PeerNickname().c_str(),
                   Code.empty() ? "none" : Code.c_str(), m_Session->InputDelay(), AnyRelayed() ? "through the relay" : "direct", WorstRttMs(), m_Session->Players());
    }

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

    for (size_t Peer = 0; Peer < m_Session->PeerCount(); Peer++)
    {
        CNetplayLink & Link = m_Session->PeerLink(Peer);
        std::string Code = Link.SecurityCode();
        std::string Who = m_Session->Players() > 2 ? " with player " + std::to_string(m_Session->PeerPort(Peer) + 1) : std::string();
        LogLine(Code.empty() ? "secure,0,,,,NOT encrypted" + Who : "secure,0,,,," + Link.CipherSuite() + " security code " + Code + (Link.Relayed() ? " (through the relay)" : "") + Who);
    }

    // The audio plugin plays netplay sound without ever holding the game up
    g_Settings->SaveBool(Setting_NetplayActive, true);
    CControl_Plugin::SetNetplayLayout(true, m_Session->Players());
    m_Loop.reset(new CNetplayLoop(*this, m_Session));
    FetchServerSide(true);
    SyncSave();
}

CNetplayDriver::~CNetplayDriver()
{
    LogLine(stdstr_f("closed,%llu,%llu,%llu,%llu,live tick / rollbacks / rolled back ticks / stalls", (unsigned long long)m_Loop->LiveTick(),
                     (unsigned long long)m_Loop->Rollbacks(), (unsigned long long)m_Loop->RollbackTicks(), (unsigned long long)m_Loop->Stalls()));
    LogLine(stdstr_f("stats,%llu,%llu,%llu,,skipped rollbacks (game didn't read the pad) / snapshots taken / live tick", (unsigned long long)m_Loop->SkippedRollbacks(),
                     (unsigned long long)m_Loop->Snapshots(), (unsigned long long)m_Loop->LiveTick()));
    LogLine(stdstr_f("pads,%llu,%llu,%llu,%llu,live ticks with any button held or stick moved: port 1 / 2 / 3 (port 4 %llu; this PC plays port %d)",
                     (unsigned long long)m_Loop->LiveTick(), (unsigned long long)m_Loop->PressedTicks(0), (unsigned long long)m_Loop->PressedTicks(1),
                     (unsigned long long)m_Loop->PressedTicks(2), (unsigned long long)m_Loop->PressedTicks(3), m_Session->LocalPort() + 1));
    // Every player gets the lag and timing rows, also one who closes the
    // game (the loop only writes the lag row when the session ends by itself)
    LogTiming(m_Loop->LiveTick());
    if (!m_Loop->Ended())
    {
        m_Loop->LogLag();
        LogLine(stdstr_f("smooth,%llu,%llu,%.0f,%.0f,late ticks (over 33 ms since the one before) / ms lost to them / longest gap ms", (unsigned long long)m_Loop->LiveTick(),
                         (unsigned long long)m_Loop->LateTicks(), m_Loop->FrozenMs(), m_Loop->LongestGapMs()));
    }
    m_Loop.reset();
    m_Session->Leave("left the game");
    CNetplaySession::SetActive(std::shared_ptr<CNetplaySession>());
    CControl_Plugin::SetNetplayLayout(false);
    g_Settings->SaveBool(Setting_NetplayActive, false);
    CFlashRam::SetNetplayImage(nullptr);
#ifdef _WIN32
    timeEndPeriod(1);
#endif
    if (m_Log != nullptr)
    {
        fclose(m_Log);
        m_Log = nullptr;
        KeepMatchLog();
    }
    FetchServerSide(false);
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
    if (m_Session->Rejoining() && !m_Session->IsHost())
    {
        // Coming back into a running match: the save chip's contents arrive
        // inside the game's state, so nothing is waited for here
        m_SaveReceived = true;
        CFlashRam::SetNetplayImage(&Image);
        LogLine("save,0,0,,,rejoining: the save comes with the game's state");
        return;
    }
    if (m_Session->IsHost())
    {
        if (!CFlashRam::ReadSaveFile(Image))
        {
            Image.clear(); // no save yet: both start with an erased chip
        }
        // Per game: Pokemon Puzzle League always starts with everything
        // unlocked. Only this copy changes, never the host's file.
        if (g_Rom != nullptr && NetplayPrepareSave(g_Rom->GetRomName(), Image))
        {
            LogLine(stdstr_f("save,0,%u,,,prepared for netplay: everything unlocked", (unsigned)Image.size()));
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

    // Once a minute: how the match is going, for the events log
    uint64_t Live = m_Loop->LiveTick();
    if (Live >= m_SummaryTick + 3600 && !m_Loop->IsResimulating())
    {
        NetplayLog("game: minute %llu: %llu rollbacks (%llu ticks re-run), %llu stalls, ping %.0f ms", (unsigned long long)(Live / 3600),
                   (unsigned long long)(m_Loop->Rollbacks() - m_SummaryRollbacks), (unsigned long long)(m_Loop->RollbackTicks() - m_SummaryRollbackTicks),
                   (unsigned long long)(m_Loop->Stalls() - m_SummaryStalls), WorstRttMs());
        // Lag as the player feels it, and where a tick's time goes
        m_Loop->LogLag();
        LogTiming(Live);
        m_SummaryTick = Live;
        m_SummaryRollbacks = m_Loop->Rollbacks();
        m_SummaryRollbackTicks = m_Loop->RollbackTicks();
        m_SummaryStalls = m_Loop->Stalls();
    }
}

void CNetplayDriver::WaitToPresent()
{
    m_Loop->WaitToShow();
    uint64_t Live = m_Loop->LiveTick();
    if (!m_ShotFolder.empty() && Live >= m_ShotFirst && Live <= m_ShotLast && m_System.m_Plugins->Gfx()->CaptureScreen != nullptr)
    {
        LogLine(stdstr_f("shot,%llu,,,,screenshot of this tick's frame", (unsigned long long)Live));
        m_System.m_Plugins->Gfx()->CaptureScreen(m_ShotFolder.c_str());
    }
}

void CNetplayDriver::LogTiming(uint64_t Live)
{
    // Since the last row: average ms the graphics plugin took to put a frame
    // on screen (with vsync on it waits for the display), and how long the
    // audio plugin held the game up each time it was handed sound
    const RollbackProfile & Now = g_RollbackLiveProfile;
    uint32_t Presents = Now.Presents - m_TimingLast.Presents, AudioCalls = Now.AudioCalls - m_TimingLast.AudioCalls;
    LogLine(stdstr_f("timing,%llu,%.2f,%.2f,%.1f,ms per frame shown / ms per sound hand-over / longest sound hand-over ms (frames %u, sound hand-overs %u)", (unsigned long long)Live,
                     Presents != 0 ? (Now.PresentUs - m_TimingLast.PresentUs) / 1000.0 / Presents : 0.0, AudioCalls != 0 ? (Now.AudioWaitUs - m_TimingLast.AudioWaitUs) / 1000.0 / AudioCalls : 0.0,
                     Now.AudioWaitMaxUs / 1000.0, Presents, AudioCalls));
    m_TimingLast = Now;
    g_RollbackLiveProfile.AudioWaitMaxUs = 0;
    m_TimingLast.AudioWaitMaxUs = 0;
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

bool CNetplayDriver::ExportState(const std::vector<uint8_t> & Snapshot, std::vector<uint8_t> & Data, uint32_t & Extra)
{
    // For a player coming back: the snapshot, packed (most of the console's
    // memory compresses to a fraction), and the save chip the game settled
    // on, which a machine that never ran the earlier ticks can't know.
    // (On a helper thread: nothing here touches the running game.)
    Extra = (uint32_t)m_System.m_SaveUsing;
    uLongf Packed = compressBound((uLong)Snapshot.size());
    Data.resize(4 + Packed);
    uint32_t Size = (uint32_t)Snapshot.size();
    memcpy(Data.data(), &Size, 4);
    if (Snapshot.empty() || compress2(Data.data() + 4, &Packed, Snapshot.data(), (uLong)Snapshot.size(), 1) != Z_OK)
    {
        Data.clear();
        return false;
    }
    Data.resize(4 + Packed);
    return true;
}

bool CNetplayDriver::ImportState(const std::vector<uint8_t> & Data, uint32_t Extra)
{
    // The size comes from the other PC: never trusted beyond what a console
    // with the expansion pak can need
    uint32_t Size = 0;
    if (Data.size() < 5)
    {
        return false;
    }
    memcpy(&Size, Data.data(), 4);
    if (Size == 0 || Size > 32 * 1024 * 1024 || (Extra > (uint32_t)SaveChip_FlashRam && Extra != (uint32_t)SaveChip_Auto))
    {
        return false;
    }
    std::vector<uint8_t> Snapshot(Size);
    uLongf Got = Size;
    if (uncompress(Snapshot.data(), &Got, Data.data() + 4, (uLong)(Data.size() - 4)) != Z_OK || Got != Size)
    {
        return false;
    }
    LogLine(stdstr_f("rejoin-import,0,%u,%u,%u,snapshot bytes / packed bytes / save type", (unsigned)Size, (unsigned)Data.size() - 4, Extra));
    return m_System.LoadStateFromOtherMachine(Snapshot, Extra);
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
    // Full screen has no window to close and hides the status bar
    g_Notify->ExitFullScreen();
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
    // The important ones go to the events log too; stalls only when a
    // player would notice (a quarter second or more)
    static const char * const Kinds[] = {"start,", "connected,", "ended,", "desync,", "save,", "secure,", "closed,", "stats,", "player-left,", "smooth,"};
    bool Keep = false;
    for (size_t i = 0; i < sizeof(Kinds) / sizeof(Kinds[0]) && !Keep; i++)
    {
        Keep = Line.compare(0, strlen(Kinds[i]), Kinds[i]) == 0;
    }
    // A hitch on this PC of a quarter second or more (who froze everyone)
    if (!Keep && (Line.compare(0, 6, "stall,") == 0 || Line.compare(0, 9, "slowtick,") == 0))
    {
        size_t Comma = Line.find(',', Line.find(',') + 1);
        Keep = Comma != std::string::npos && atof(Line.c_str() + Comma + 1) >= 250.0;
    }
    if (Keep)
    {
        NetplayLog("game: %s", Line.c_str());
    }
}

// Keeps only the newest Count files matching Pattern (names sort by time)
static void KeepNewest(const std::string & Folder, const char * Pattern, size_t Count)
{
    std::vector<std::string> Found;
    CPath Search(Folder.c_str(), Pattern);
    if (Search.FindFirst())
    {
        do
        {
            Found.push_back(Search.GetNameExtension());
        } while (Search.FindNext());
    }
    std::sort(Found.begin(), Found.end());
    for (size_t i = 0; i + Count < Found.size(); i++)
    {
        CPath(Folder.c_str(), Found[i].c_str()).Delete();
    }
}

void CNetplayDriver::RescueUnfinishedLog(const char * Path)
{
    // A match that never closed (the app crashed or was ended from Task
    // Manager) left its detailed log without a "closed" line and was never
    // copied to netplay-history. Keep it before this match overwrites it.
    std::string Data;
    FILE * File = fopen(Path, "rb");
    if (File == nullptr)
    {
        return;
    }
    char Buffer[16384];
    size_t Got;
    while ((Got = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
    {
        Data.append(Buffer, Got);
    }
    fclose(File);
    if (Data.empty() || Data.find("\nclosed,") != std::string::npos)
    {
        return;
    }
    CPath History(g_Settings->LoadStringVal(Directory_Log).c_str(), "");
    History.AppendDirectory("netplay-history");
    if (!History.DirectoryExists())
    {
        History.DirectoryCreate();
    }
    time_t Now = time(nullptr);
    char Stamp[32];
    strftime(Stamp, sizeof(Stamp), "%Y%m%d-%H%M%S", gmtime(&Now));
    // Named by when that match started and its code, from its first lines
    size_t Info = Data.find("\ninfo,0,,,,");
    if (Info != std::string::npos && Data.size() > Info + 30)
    {
        std::string Started = Data.substr(Info + 11, 19); // "2026-01-02 03:04:05"
        if (Started.size() == 19 && Started[4] == '-' && Started[13] == ':')
        {
            snprintf(Stamp, sizeof(Stamp), "%.4s%.2s%.2s-%.2s%.2s%.2s", Started.c_str(), Started.c_str() + 5, Started.c_str() + 8, Started.c_str() + 11, Started.c_str() + 14, Started.c_str() + 17);
        }
    }
    std::vector<std::string> Codes = NetplayMatch::FindCodes(Data.substr(0, 4096));
    CPath Copy(History.GetDriveDirectory(), stdstr_f("%s-%s-%s-unfinished.csv", Stamp, Codes.empty() ? "address" : Codes[0].c_str(), LogName().substr(8, LogName().size() - 12).c_str()).c_str());
    CPath(Path).CopyTo(Copy);
    KeepNewest(History.GetDriveDirectory(), "*.csv", 10);
    NetplayLog("game: the last match's log was cut off (app closed?), kept as netplay-history/%s", Copy.GetNameExtension().c_str());
}

static void SaveServerSide(const NetAddress & Server, const std::string & Code, const std::string & Path, const char * When, int WaitMs)
{
    std::vector<std::string> Codes(1, Code);
    std::string Answer = NetplayScrubAddresses(NetplayMatch::FetchServerLog(Server, Codes, WaitMs));
    time_t Now = time(nullptr);
    char Stamp[32];
    strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", gmtime(&Now));
    std::string Text = std::string("---- ") + Stamp + " UTC, " + When + " a match with code " + Code + "\r\n" + Answer;
    if (Text.back() != '\n')
    {
        Text += "\r\n";
    }
    NetplayAppendFile(Path, Text, 512 * 1024);
}

void CNetplayDriver::FetchServerSide(bool MatchStarting)
{
    // What the connect-code server logged about this match (how the players
    // were introduced, direct or relay), saved in Logs/netplay-server.log
    // because the server only keeps it for a while. Asked twice: in the
    // background 15 s into the match (so a crash still leaves it), and when
    // the match ends. The window closing ends the match and the app right
    // after, so that second ask waits here, briefly (the server normally
    // answers within a ping).
    NetAddress Server;
    std::string Code = m_Session->Link().MatchCode();
    if (Code.empty() || !m_Session->Link().ServerAddress(Server))
    {
        return;
    }
    std::string Path = (const char *)CPath(g_Settings->LoadStringVal(Directory_Log).c_str(), "netplay-server.log");
    if (MatchStarting)
    {
        std::thread([Server, Code, Path]() {
            std::this_thread::sleep_for(std::chrono::seconds(15));
            SaveServerSide(Server, Code, Path, "15 s into", 3000);
        }).detach();
    }
    else
    {
        SaveServerSide(Server, Code, Path, "after", 1500);
    }
}

void CNetplayDriver::KeepMatchLog()
{
    // A copy of this match's log in Logs/netplay-history, newest 10 kept
    std::string LogDir = g_Settings->LoadStringVal(Directory_Log);
    CPath Current(LogDir.c_str(), LogName().c_str());
    CPath History(LogDir.c_str(), "");
    History.AppendDirectory("netplay-history");
    if (!History.DirectoryExists())
    {
        History.DirectoryCreate();
    }
    time_t Now = time(nullptr);
    char Stamp[32];
    strftime(Stamp, sizeof(Stamp), "%Y%m%d-%H%M%S", gmtime(&Now));
    std::string Code = m_Session->Link().MatchCode();
    std::string Side = m_Session->IsHost() ? "host" : (m_Session->Players() > 2 ? "p" + std::to_string(m_Session->LocalPort() + 1) : "joiner");
    CPath Copy(History.GetDriveDirectory(), stdstr_f("%s-%s-%s%s.csv", Stamp, Code.empty() ? "address" : Code.c_str(), Side.c_str(), AnyRelayed() ? "-relay" : "").c_str());
    Current.CopyTo(Copy);

    KeepNewest(History.GetDriveDirectory(), "*.csv", 10);
    NetplayLog("game: detailed log kept as netplay-history/%s", Copy.GetNameExtension().c_str());
}

void NetplayOpenEventLog(const std::string & AppInfo)
{
    CPath Path(g_Settings->LoadStringVal(Directory_Log).c_str(), "netplay-events.log");
    if (!Path.DirectoryExists())
    {
        Path.DirectoryCreate();
    }
    NetplayLogOpen((const char *)Path);
    NetplayLog("---- app started: %s", AppInfo.c_str());
}

static bool ReadWholeFile(const char * Path, std::string & Out)
{
    FILE * File = fopen(Path, "rb");
    if (File == nullptr)
    {
        return false;
    }
    char Buffer[16384];
    size_t Got;
    while ((Got = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
    {
        Out.append(Buffer, Got);
    }
    fclose(File);
    return true;
}

static void ZipAdd(zipFile Zip, const std::string & Name, const std::string & Data)
{
    zip_fileinfo Info;
    memset(&Info, 0, sizeof(Info));
    time_t Now = time(nullptr);
    struct tm * Local = localtime(&Now);
    if (Local != nullptr)
    {
        Info.tmz_date.tm_sec = Local->tm_sec;
        Info.tmz_date.tm_min = Local->tm_min;
        Info.tmz_date.tm_hour = Local->tm_hour;
        Info.tmz_date.tm_mday = Local->tm_mday;
        Info.tmz_date.tm_mon = Local->tm_mon;
        Info.tmz_date.tm_year = Local->tm_year + 1900;
    }
    zipOpenNewFileInZip(Zip, Name.c_str(), &Info, nullptr, 0, nullptr, 0, nullptr, Z_DEFLATED, Z_DEFAULT_COMPRESSION);
    if (!Data.empty())
    {
        zipWriteInFileInZip(Zip, Data.data(), (unsigned)Data.size());
    }
    zipCloseFileInZip(Zip);
}

std::string NetplaySaveBugReport(const std::string & Folder, const std::string & Server, const std::string & Info, std::string & Error)
{
    std::string LogDir = g_Settings->LoadStringVal(Directory_Log);
    NetplayLog("bug report: saving logs");

    std::string Events;
    ReadWholeFile(CPath(LogDir.c_str(), "netplay-events.log"), Events);

    // What the server logged about the last few codes
    std::string ServerLog;
    std::vector<std::string> Codes = NetplayMatch::FindCodes(Events);
    if (Codes.size() > 6)
    {
        Codes.erase(Codes.begin(), Codes.end() - 6);
    }
    NetAddress ServerAddress;
    if (Server.empty() || !NetParseAddress(Server, NetplayMatch::DefaultPort, ServerAddress))
    {
        ServerLog = "No connect-code server set.\r\n";
    }
    else
    {
        ServerLog = NetplayMatch::FetchServerLog(ServerAddress, Codes, 2500);
    }

    time_t Now = time(nullptr);
    char Stamp[32], Name[64];
    strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", gmtime(&Now));
    strftime(Name, sizeof(Name), "Rollback-N64-logs-%Y%m%d-%H%M%S.zip", localtime(&Now));
    CPath ZipPath(Folder.c_str(), Name);
    zipFile Zip = zipOpen(ZipPath, 0);
    if (Zip == nullptr)
    {
        Error = "Could not create " + std::string((const char *)ZipPath);
        return std::string();
    }
    ZipAdd(Zip, "info.txt", "Saved " + std::string(Stamp) + " UTC\r\n" + Info);
    ZipAdd(Zip, "netplay-events.log", Events);
    ZipAdd(Zip, "server-log.txt", NetplayScrubAddresses(ServerLog));
    std::string SavedServerLog;
    if (ReadWholeFile(CPath(LogDir.c_str(), "netplay-server.log"), SavedServerLog))
    {
        ZipAdd(Zip, "netplay-server.log", SavedServerLog);
    }

    // The last matches' detailed logs, plus the current ones
    CPath History(LogDir.c_str(), "*.csv");
    History.AppendDirectory("netplay-history");
    if (History.FindFirst())
    {
        do
        {
            std::string Data;
            if (ReadWholeFile(History, Data))
            {
                ZipAdd(Zip, "netplay-history/" + History.GetNameExtension(), NetplayScrubAddresses(Data));
            }
        } while (History.FindNext());
    }
    const char * Current[] = {"netplay-host.csv", "netplay-joiner.csv", "netplay-p2.csv", "netplay-p3.csv", "netplay-p4.csv"};
    for (size_t i = 0; i < sizeof(Current) / sizeof(Current[0]); i++)
    {
        std::string Data;
        if (ReadWholeFile(CPath(LogDir.c_str(), Current[i]), Data))
        {
            ZipAdd(Zip, Current[i], NetplayScrubAddresses(Data));
        }
    }
    zipClose(Zip, nullptr);
    NetplayLog("bug report: saved %s (%u server codes asked)", Name, (unsigned)Codes.size());
    return (const char *)ZipPath;
}

void CNetplayDriver::DumpDesync(uint64_t Tick, const std::vector<uint8_t> & Snapshot)
{
    // Named by UTC time so the newest sort last; each side (copies on one
    // PC share the folder) is kept apart
    std::string Side = LogName().substr(8, LogName().size() - 12);
    time_t Now = time(nullptr);
    char Stamp[32];
    strftime(Stamp, sizeof(Stamp), "%Y%m%d-%H%M%S", gmtime(&Now));
    CPath Dump(g_Settings->LoadStringVal(Directory_Log).c_str(), stdstr_f("netplay-desync-%s-%s-%llu.bin", Side.c_str(), Stamp, (unsigned long long)Tick).c_str());
    FILE * File = fopen(Dump, "wb");
    if (File != nullptr)
    {
        fwrite(Snapshot.data(), 1, Snapshot.size(), File);
        fclose(File);
    }
    // Each dump is the size of a savestate: keep only the newest few
    KeepNewest(g_Settings->LoadStringVal(Directory_Log), stdstr_f("netplay-desync-%s-*.bin", Side.c_str()).c_str(), 3);
}

std::string CNetplayDriver::LogName() const
{
    // Copies on one PC (a localhost test) each get their own log; joiners
    // in a 3 or 4 player game by port (netplay-p3.csv)
    if (m_Session->IsHost())
    {
        return "netplay-host.csv";
    }
    return m_Session->Players() > 2 ? "netplay-p" + std::to_string(m_Session->LocalPort() + 1) + ".csv" : "netplay-joiner.csv";
}

bool CNetplayDriver::AnyRelayed()
{
    for (size_t Peer = 0; Peer < m_Session->PeerCount(); Peer++)
    {
        if (m_Session->PeerLink(Peer).Relayed())
        {
            return true;
        }
    }
    return false;
}

double CNetplayDriver::WorstRttMs()
{
    double Worst = 0;
    for (size_t Peer = 0; Peer < m_Session->PeerCount(); Peer++)
    {
        double Rtt = m_Session->PeerLink(Peer).RttMs();
        Worst = Rtt > Worst ? Rtt : Worst;
    }
    return Worst;
}
