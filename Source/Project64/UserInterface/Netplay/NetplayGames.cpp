#include "stdafx.h"

#include "NetplayGames.h"
#include <Project64-core/N64System/Netplay/NetplaySession.h>
#include <Project64-core/N64System/Netplay/NetplaySocket.h>
#include <Project64/Settings/UISettings.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <vector>

bool NetplayTestOffscreen()
{
    const char * Value = getenv("PJ64_NETPLAY_OFFSCREEN");
    return Value != nullptr && Value[0] == '1';
}

bool NetplayStartsFullScreen()
{
    std::shared_ptr<CNetplaySession> Session = CNetplaySession::Active();
    if (!Session || !Session->Started() || NetplayTestOffscreen() || !NetplayAutoMode().empty())
    {
        return false;
    }
    return UISettingsLoadBool(Netplay_FullScreen);
}

void NetplayMoveOffscreen(HWND Window)
{
    if (NetplayTestOffscreen() && Window != nullptr)
    {
        SetWindowPos(Window, HWND_BOTTOM, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

bool NetplayReadGameFile(const std::string & Path, NetplayGameFile & Game)
{
    // Only plain ROM files for now; zipped games are not looked inside (guess:
    // add 7z/zip if players keep their Stadium copies zipped).
    if (!Netplay::HasRomExtension(Path))
    {
        return false;
    }
    FILE * File = _wfopen(stdstr(Path).ToUTF16().c_str(), L"rb");
    if (File == nullptr)
    {
        return false;
    }
    uint8_t Header[0x40];
    size_t Read = fread(Header, 1, sizeof(Header), File);
    fclose(File);

    Netplay::RomHeaderInfo Info;
    if (!Netplay::ParseRomHeader(Header, Read, Info))
    {
        return false;
    }
    Game.Path = Path;
    Game.Header = Info;
    Game.Game = Netplay::ClassifyStadium(Info.InternalName);
    Game.DisplayName = Netplay::RomDisplayName(Info);
    return true;
}

std::string NetplayGameFileHash(const std::string & Path)
{
    FILE * File = _wfopen(stdstr(Path).ToUTF16().c_str(), L"rb");
    if (File == nullptr)
    {
        return "";
    }
    uint64_t Hash = 14695981039346656037ULL, Size = 0;
    std::vector<uint8_t> Buffer(1 << 20);
    size_t Read;
    while ((Read = fread(Buffer.data(), 1, Buffer.size(), File)) > 0)
    {
        for (size_t i = 0; i < Read; i++)
        {
            Hash = (Hash ^ Buffer[i]) * 1099511628211ULL;
        }
        Size += Read;
    }
    fclose(File);
    return stdstr_f("%016llX-%llu", (unsigned long long)Hash, (unsigned long long)Size);
}

static std::string FileSha256Z64(const std::string & Path)
{
    FILE * File = _wfopen(stdstr(Path).ToUTF16().c_str(), L"rb");
    if (File == nullptr)
    {
        return "";
    }
    Netplay::Sha256 Hash;
    Netplay::RomByteOrder Order = Netplay::RomOrder_Unknown;
    std::vector<uint8_t> Buffer(1 << 20);
    size_t Read;
    bool First = true;
    while ((Read = fread(Buffer.data(), 1, Buffer.size(), File)) > 0)
    {
        if (First)
        {
            Order = Netplay::DetectRomByteOrder(Buffer.data(), Read);
            First = false;
        }
        Netplay::RomToZ64Order(Buffer.data(), Read, Order);
        Hash.Update(Buffer.data(), Read);
    }
    fclose(File);
    return Hash.HexDigest();
}

bool NetplayIsOfferedGame(const NetplayGameFile & Game)
{
    if (!Netplay::IsNetplayGame(Game.Header))
    {
        return false;
    }
    const char * Sha256 = Netplay::FileSha256ForGame(Game.Game);
    if (Sha256 == nullptr)
    {
        return true;
    }
    // The folder is scanned again whenever the start screen comes back:
    // only read the whole file again when it changed
    WIN32_FILE_ATTRIBUTE_DATA Data;
    if (!GetFileAttributesExW(stdstr(Game.Path).ToUTF16().c_str(), GetFileExInfoStandard, &Data))
    {
        return false;
    }
    std::string Stamp = stdstr_f("%s|%u:%u|%u:%u", Game.Path.c_str(), (unsigned)Data.nFileSizeHigh, (unsigned)Data.nFileSizeLow, (unsigned)Data.ftLastWriteTime.dwHighDateTime, (unsigned)Data.ftLastWriteTime.dwLowDateTime);
    static std::string s_Stamp;
    static bool s_Match = false;
    if (Stamp != s_Stamp)
    {
        std::string Hash = FileSha256Z64(Game.Path);
        s_Match = Hash == Sha256;
        s_Stamp = Stamp;
        NetplayLog("games: %s %s the known file (SHA-256 %s)", Game.DisplayName.c_str(), s_Match ? "is" : "is NOT", Hash.c_str());
    }
    return s_Match;
}

static std::string WithTrailingSlash(const std::string & Folder)
{
    if (Folder.empty() || Folder[Folder.size() - 1] == '\\' || Folder[Folder.size() - 1] == '/')
    {
        return Folder;
    }
    return Folder + "\\";
}

NetplayGameList NetplayScanGameFolder(const std::string & Folder)
{
    NetplayGameList Games;
    if (Folder.empty())
    {
        return Games;
    }
    std::string Base = WithTrailingSlash(Folder);
    WIN32_FIND_DATAW FindData;
    HANDLE Find = FindFirstFileW(stdstr(Base + "*").ToUTF16().c_str(), &FindData);
    if (Find == INVALID_HANDLE_VALUE)
    {
        return Games;
    }
    do
    {
        if ((FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            continue;
        }
        NetplayGameFile Game;
        if (NetplayReadGameFile(Base + stdstr().FromUTF16(FindData.cFileName), Game) && NetplayIsOfferedGame(Game))
        {
            Games.push_back(Game);
        }
    } while (FindNextFileW(Find, &FindData));
    FindClose(Find);
    return Games;
}

bool NetplayFolderExists(const std::string & Folder)
{
    if (Folder.empty())
    {
        return false;
    }
    DWORD Attributes = GetFileAttributesW(stdstr(Folder).ToUTF16().c_str());
    return Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string NetplayDocumentsFolder()
{
    std::string Result;
    PWSTR Path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &Path)) && Path != nullptr)
    {
        Result = WithTrailingSlash(stdstr().FromUTF16(Path));
    }
    CoTaskMemFree(Path);
    return Result;
}

static NetplayPickResult RunPicker(HWND Parent, const std::string & StartFolder, bool PickFolder, std::string & Chosen)
{
    CComPtr<IFileOpenDialog> Dialog;
    if (FAILED(Dialog.CoCreateInstance(CLSID_FileOpenDialog)))
    {
        return NetplayPick_Failed;
    }
    DWORD Options = 0;
    Dialog->GetOptions(&Options);
    Options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    if (PickFolder)
    {
        Options |= FOS_PICKFOLDERS;
        Dialog->SetTitle(L"Choose your games folder");
    }
    else
    {
        Options |= FOS_FILEMUSTEXIST;
        COMDLG_FILTERSPEC Filter[] = {
            {L"N64 games (*.z64, *.n64, *.v64)", L"*.z64;*.n64;*.v64;*.rom;*.bin"},
            {L"All files (*.*)", L"*.*"},
        };
        Dialog->SetFileTypes(2, Filter);
        Dialog->SetTitle(L"Open a game file");
    }
    Dialog->SetOptions(Options);

    if (!StartFolder.empty())
    {
        CComPtr<IShellItem> Folder;
        if (FAILED(SHCreateItemFromParsingName(stdstr(StartFolder).ToUTF16().c_str(), nullptr, IID_PPV_ARGS(&Folder))))
        {
            return NetplayPick_Failed;
        }
        Dialog->SetFolder(Folder);
    }

    HRESULT Result = Dialog->Show(Parent);
    if (Result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
    {
        return NetplayPick_Cancelled;
    }
    if (FAILED(Result))
    {
        return NetplayPick_Failed;
    }
    CComPtr<IShellItem> Item;
    PWSTR Path = nullptr;
    if (FAILED(Dialog->GetResult(&Item)) || FAILED(Item->GetDisplayName(SIGDN_FILESYSPATH, &Path)) || Path == nullptr)
    {
        return NetplayPick_Failed;
    }
    Chosen = stdstr().FromUTF16(Path);
    CoTaskMemFree(Path);
    return NetplayPick_Chosen;
}

NetplayPickResult NetplayPickFolder(HWND Parent, const std::string & StartFolder, std::string & Chosen)
{
    return RunPicker(Parent, StartFolder, true, Chosen);
}

NetplayPickResult NetplayPickFile(HWND Parent, const std::string & StartFolder, std::string & Chosen)
{
    return RunPicker(Parent, StartFolder, false, Chosen);
}

static std::string g_NicknameThisRun;

std::string NetplayNickname()
{
    if (Netplay::IsValidNickname(g_NicknameThisRun))
    {
        return g_NicknameThisRun;
    }
    std::string Nickname = Netplay::FilterNickname(UISettingsLoadStringVal(Netplay_Nickname));
    if (!Netplay::IsValidNickname(Nickname))
    {
        Nickname = stdstr_f("Player%04u", (unsigned)(GetTickCount() % 10000));
        UISettingsSaveString(Netplay_Nickname, Nickname);
    }
    // Kept for this run: if the settings file can't be written, a made-up
    // name would otherwise change on every call
    g_NicknameThisRun = Nickname;
    return Nickname;
}

void NetplaySetNickname(const std::string & Nickname)
{
    g_NicknameThisRun = Nickname;
    UISettingsSaveString(Netplay_Nickname, Nickname);
}

std::string NetplayFolderProblem()
{
    CPath Here(CPath::MODULE_DIRECTORY);
    std::string Folder = Here;
    std::string Lower = Folder;
    for (size_t i = 0; i < Lower.size(); i++)
    {
        Lower[i] = (char)tolower((unsigned char)Lower[i]);
    }
    // Started from inside the zip: Windows runs it from a temporary copy
    bool InsideZip = Lower.find("\\temp\\") != std::string::npos && (Lower.find(".zip") != std::string::npos || Lower.find("\\temp1_") != std::string::npos);
    CPath Config(g_Settings->LoadStringVal(SupportFile_SettingsDirectory).c_str(), "netplay-write-test.tmp");
    if (!Config.DirectoryExists())
    {
        Config.DirectoryCreate();
    }
    FILE * Test = fopen(Config, "w");
    bool Writable = Test != nullptr && fputs("test", Test) >= 0;
    if (Test != nullptr)
    {
        Writable = fclose(Test) == 0 && Writable;
        Config.Delete();
    }
    if (InsideZip)
    {
        return "Project64 is running from inside the zip file, so it can't save your nickname, controller or logs. Close it, right-click Project64-Netplay.zip, choose Extract All, and start Project64.exe from the extracted folder.";
    }
    if (!Writable)
    {
        return "Project64 can't save files in its folder (" + Folder + "), so your nickname, controller and logs won't be kept. Move the Project64-Netplay folder to Documents and start it from there.";
    }
    return std::string();
}

static std::string CpuTypeName(uint32_t Type)
{
    switch (Type)
    {
    case CPU_Interpreter: return "Interpreter";
    case CPU_Recompiler: return "Recompiler";
    case CPU_SyncCores: return "Sync cores";
    default: return "Default";
    }
}

// The per-game settings that must match between players. Values are read and
// written through the game's own settings section, the way Project64 edits
// settings for a game that is not running (Game_TempLoaded stops plugins
// reloading). Unverified until checked on a Windows build: that the values
// match what the game uses once it is running.
struct NetplayGameSetting
{
    const char * Key;
    const char * Label;
    SettingID Id;
    bool IsBool;
};

static const NetplayGameSetting g_NetplayGameSettings[] = {
    {"CpuType", "CPU core", Game_CpuType, false},
    {"CounterFactor", "Counter factor", Game_CounterFactor, false},
    {"RDRamSize", "Memory size", Game_RDRamSize, false},
    {"32Bit", "32-bit engine", Game_32Bit, true},
    {"DelaySI", "Delay SI", Game_DelaySI, false},
    {"FixedAudio", "Fixed audio timing", Game_FixedAudio, true},
    {"SyncViaAudio", "Sync using audio", Game_SyncViaAudio, true},
    {"ViRefreshRate", "Vertical interrupts per frame", Game_ViRefreshRate, false},
    {"AiCountPerBytes", "Audio counts per byte", Game_AiCountPerBytes, false},
};

static std::string DisplayValue(const NetplayGameSetting & Setting, uint32_t Raw)
{
    if (Setting.IsBool)
    {
        return Raw != 0 ? "On" : "Off";
    }
    if (Setting.Id == Game_CpuType)
    {
        return CpuTypeName(Raw);
    }
    if (Setting.Id == Game_RDRamSize)
    {
        return stdstr_f("%u MB", Raw / 0x100000);
    }
    if (Setting.Id == Game_DelaySI && Raw == 0)
    {
        return "Off";
    }
    return stdstr_f("%u", Raw);
}

static uint32_t LoadGameSetting(const NetplayGameSetting & Setting)
{
    return Setting.IsBool ? (g_Settings->LoadBool(Setting.Id) ? 1u : 0u) : g_Settings->LoadDword(Setting.Id);
}

static void SaveGameSetting(const NetplayGameSetting & Setting, uint32_t Raw)
{
    // Saving a value equal to the game's default removes the override, so
    // restoring never leaves a stray per-game setting behind.
    if (Setting.IsBool)
    {
        g_Settings->SaveBool(Setting.Id, Raw != 0);
    }
    else
    {
        g_Settings->SaveDword(Setting.Id, Raw);
    }
}

static const NetplayGameSetting * FindGameSetting(const std::string & Key)
{
    for (size_t i = 0; i < sizeof(g_NetplayGameSettings) / sizeof(g_NetplayGameSettings[0]); i++)
    {
        if (Key == g_NetplayGameSettings[i].Key)
        {
            return &g_NetplayGameSettings[i];
        }
    }
    return nullptr;
}

// Points the game settings at one game while it is in scope
class CNetplayGameKey
{
public:
    explicit CNetplayGameKey(const std::string & IniKey) :
        m_WasTempLoaded(g_Settings->LoadBool(Game_TempLoaded)),
        m_OldKey(g_Settings->LoadStringVal(Game_IniKey))
    {
        g_Settings->SaveBool(Game_TempLoaded, true);
        g_Settings->SaveString(Game_IniKey, IniKey);
    }
    ~CNetplayGameKey()
    {
        g_Settings->SaveString(Game_IniKey, m_OldKey);
        g_Settings->SaveBool(Game_TempLoaded, m_WasTempLoaded);
    }

private:
    CNetplayGameKey(const CNetplayGameKey &);
    CNetplayGameKey & operator=(const CNetplayGameKey &);

    bool m_WasTempLoaded;
    std::string m_OldKey;
};

static std::string ReadTextFile(const std::string & Path)
{
    std::string Text;
    FILE * File = _wfopen(stdstr(Path).ToUTF16().c_str(), L"rb");
    if (File == nullptr)
    {
        return Text;
    }
    char Buffer[4096];
    size_t Read;
    while ((Read = fread(Buffer, 1, sizeof(Buffer), File)) > 0 && Text.size() < 4 * 1024 * 1024)
    {
        Text.append(Buffer, Read);
    }
    fclose(File);
    return Text;
}

// GLideN64 (zilmar-spec build) keeps both ini files next to its DLL
static std::string GlidenFolder()
{
    CPath PluginDir(CPath(g_Settings->LoadStringVal(Directory_Plugin)).NormalizePath(CPath(CPath::MODULE_DIRECTORY)));
    CPath Dll((const char *)PluginDir, Netplay::LockedGfxPlugin);
    std::string Folder = Dll.GetDriveDirectory();
    if (!Folder.empty() && Folder[Folder.size() - 1] != '\\')
    {
        Folder += '\\';
    }
    return Folder;
}

static std::string LocalGlidenSyncProblem(const NetplayGameFile & Game)
{
    // Testing frame buffer copies on purpose (with PJ64_NETPLAY_HASH_SKIP)
    const char * Allow = getenv("PJ64_NETPLAY_ALLOW_GFX_COPY");
    if (Allow != nullptr && Allow[0] == '1')
    {
        return "";
    }
    std::string Folder = GlidenFolder();
    return Netplay::GlidenSyncProblem(ReadTextFile(Folder + "GLideN64.ini"), ReadTextFile(Folder + "GLideN64.custom.ini"), Game.Header.InternalName);
}

Netplay::CompatInfo NetplayLocalCompatInfo(const NetplayGameFile & Game)
{
    Netplay::CompatInfo Info;
    Info.Nickname = NetplayNickname();
    Info.EmulatorVersion = VER_FILE_VERSION_STR;
    Info.GfxPlugin = g_Settings->LoadStringVal(Plugin_GFX_Current);
    Info.RomCrc1 = Game.Header.Crc1;
    Info.RomCrc2 = Game.Header.Crc2;
    Info.RomName = Game.DisplayName;

    CNetplayGameKey Key(Netplay::RomIniKey(Game.Header));
    for (size_t i = 0; i < sizeof(g_NetplayGameSettings) / sizeof(g_NetplayGameSettings[0]); i++)
    {
        Netplay::SyncedSetting Setting;
        Setting.Key = g_NetplayGameSettings[i].Key;
        Setting.Label = g_NetplayGameSettings[i].Label;
        Setting.Raw = LoadGameSetting(g_NetplayGameSettings[i]);
        Setting.Value = DisplayValue(g_NetplayGameSettings[i], Setting.Raw);
        Info.Settings.push_back(Setting);
    }
    Info.Settings.push_back(Netplay::GlidenSyncSetting(LocalGlidenSyncProblem(Game)));
    Info.Settings.push_back(Netplay::CpuBuildSetting(sizeof(void *) == 8, g_Settings->LoadBool(Setting_ForceInterpreterCPU)));
    return Info;
}

void NetplayApplySessionSettings(const NetplayGameFile & Game, const std::vector<Netplay::SyncedSetting> & Host)
{
    // Only one set of session changes at a time
    NetplayRestoreSessionSettings();

    std::string IniKey = Netplay::RomIniKey(Game.Header);
    CNetplayGameKey Key(IniKey);
    std::string Restore;
    for (size_t i = 0; i < Host.size(); i++)
    {
        const NetplayGameSetting * Setting = FindGameSetting(Host[i].Key);
        if (Setting == nullptr || !Host[i].HasRaw)
        {
            continue;
        }
        uint32_t Current = LoadGameSetting(*Setting);
        if (Current == Host[i].Raw)
        {
            continue;
        }
        Restore += stdstr_f("%s=%u;", Setting->Key, Current);
        SaveGameSetting(*Setting, Host[i].Raw);
    }
    // Written to disk at once, so the joiner's own values come back on the
    // next launch even if Project64 closes unexpectedly mid-session.
    UISettingsSaveString(Netplay_RestoreSettings, Restore.empty() ? "" : IniKey + "|" + Restore);
}

void NetplayRestoreSessionSettings()
{
    std::string Restore = UISettingsLoadStringVal(Netplay_RestoreSettings);
    if (Restore.empty())
    {
        return;
    }
    size_t Bar = Restore.find('|');
    if (Bar != std::string::npos)
    {
        CNetplayGameKey Key(Restore.substr(0, Bar));
        size_t Pos = Bar + 1;
        while (Pos < Restore.size())
        {
            size_t End = Restore.find(';', Pos);
            if (End == std::string::npos)
            {
                End = Restore.size();
            }
            std::string Item = Restore.substr(Pos, End - Pos);
            size_t Equals = Item.find('=');
            if (Equals != std::string::npos)
            {
                const NetplayGameSetting * Setting = FindGameSetting(Item.substr(0, Equals));
                if (Setting != nullptr)
                {
                    SaveGameSetting(*Setting, (uint32_t)strtoul(Item.c_str() + Equals + 1, nullptr, 10));
                }
            }
            Pos = End + 1;
        }
    }
    UISettingsSaveString(Netplay_RestoreSettings, "");
}

void NetplayApplyLockedGfxPlugin()
{
    if (g_Settings->LoadStringVal(Plugin_GFX_Current) != Netplay::LockedGfxPlugin)
    {
        g_Settings->SaveString(Plugin_GFX_Default, Netplay::LockedGfxPlugin);
        g_Settings->SaveString(Plugin_GFX_Current, Netplay::LockedGfxPlugin);
    }
    // Project64-Input (SDL) finds Xbox and other game controllers by itself;
    // N-Rage doesn't. A copy that ended up on N-Rage goes back to it.
    const char * StandardInput = "Input\\Project64-Input.dll";
    std::string Input = g_Settings->LoadStringVal(Plugin_CONT_Current);
    std::string Lower = Input;
    for (size_t i = 0; i < Lower.size(); i++)
    {
        Lower[i] = (char)tolower((unsigned char)Lower[i]);
    }
    CPath PluginDir(CPath(g_Settings->LoadStringVal(Directory_Plugin)).NormalizePath(CPath(CPath::MODULE_DIRECTORY)));
    if (Lower.find("nrage") != std::string::npos && CPath((const char *)PluginDir, StandardInput).Exists())
    {
        g_Settings->SaveString(Plugin_CONT_Current, StandardInput);
        NetplayLog("start: controller plugin switched from %s to %s", Input.c_str(), StandardInput);
    }
    NetplayApplyPictureSetting();
}

void NetplayApplyPictureSetting()
{
    // GLideN64's per-game settings for the netplay games, kept in the
    // GLideN64.custom.ini shipped next to the plugin.
    //
    // Picture: Stadium 2 draws its menu buttons from strips; above the N64's
    // own resolution GLideN64 leaves a 1-pixel dark seam under each one (none
    // of its texrect fixes help, checked 2026-12-10). Rendering at N64
    // resolution removes it but is softer. Each player picks (lobby
    // "Picture"); it only changes the picture, not the game, so the players
    // needn't match. The same choice is used for Stadium 1.
    //
    // Frame buffer copies: GLideN64's own entry for Stadium 1 only turns off
    // depth copies, and the lobby (GfxSync) blocks netplay while color copies
    // are on, so they are turned off here, as GLideN64 already does for
    // Stadium 2.
    //
    // Minigame Master 64 is built on Stadium 2 and GLideN64 has no entry for
    // it: it gets the same settings as GLideN64's own Stadium 2 entry.
    std::string Folder = GlidenFolder();
    std::string CustomIni = Folder + "GLideN64.custom.ini";
    if (!CPath(CustomIni).Exists())
    {
        return;
    }
    struct VALUE
    {
        const char * Section;
        const char * Key;
        const char * Want;
    };
    const char * Picture = UISettingsLoadBool(Netplay_NativeResolution) ? "1" : "0";
    const VALUE Values[] = {
        {"POKEMON%20STADIUM%202", "frameBufferEmulation\\nativeResFactor", Picture},
        {"POKEMON%20STADIUM", "frameBufferEmulation\\nativeResFactor", Picture},
        {"POKEMON%20STADIUM", "frameBufferEmulation\\copyToRDRAM", "0"},
        {"POKEMON%20STADIUM", "frameBufferEmulation\\copyDepthToRDRAM", "0"},
        // v2.1, Pokemon Puzzle League: the lobby (GfxSync) needs the copies
        // off. Not yet checked on a PC that the picture is right without them.
        {"PUZZLE%20LEAGUE%20N64", "frameBufferEmulation\\copyToRDRAM", "0"},
        {"PUZZLE%20LEAGUE%20N64", "frameBufferEmulation\\copyDepthToRDRAM", "0"},
        {"MINIGAME%20MASTER%2064", "Good_Name", "Minigame Master 64"},
        {"MINIGAME%20MASTER%2064", "frameBufferEmulation\\nativeResFactor", Picture},
        {"MINIGAME%20MASTER%2064", "frameBufferEmulation\\copyToRDRAM", "0"},
        {"MINIGAME%20MASTER%2064", "frameBufferEmulation\\copyDepthToRDRAM", "0"},
        {"MINIGAME%20MASTER%2064", "frameBufferEmulation\\copyAuxToRDRAM", "0"},
        {"MINIGAME%20MASTER%2064", "frameBufferEmulation\\copyFromRDRAM", "0"},
    };
    for (size_t i = 0; i < sizeof(Values) / sizeof(Values[0]); i++)
    {
        char Value[64] = {0};
        GetPrivateProfileStringA(Values[i].Section, Values[i].Key, "", Value, sizeof(Value), CustomIni.c_str());
        if (strcmp(Value, Values[i].Want) != 0 && WritePrivateProfileStringA(Values[i].Section, Values[i].Key, Values[i].Want, CustomIni.c_str()))
        {
            NetplayLog("GLideN64 per-game: [%s] %s=%s", Values[i].Section, Values[i].Key, Values[i].Want);
        }
    }

    // The entries above only count while GLideN64's "Use per-game settings"
    // is on (its default). A player who turned it off would be stopped by
    // the lobby's graphics check, so it is put back on. GLideN64.ini only
    // exists once the plugin has saved its settings; without the file the
    // default (on) applies.
    std::string MainIni = Folder + "GLideN64.ini";
    if (CPath(MainIni).Exists())
    {
        char Profile[128] = {0}, Value[16] = {0};
        GetPrivateProfileStringA("General", "profile", "User", Profile, sizeof(Profile), MainIni.c_str());
        const char * Key = "generalEmulation\\enableCustomSettings";
        GetPrivateProfileStringA(Profile, Key, "1", Value, sizeof(Value), MainIni.c_str());
        if (atoi(Value) == 0 && WritePrivateProfileStringA(Profile, Key, "1", MainIni.c_str()))
        {
            NetplayLog("GLideN64: per-game settings were off, turned back on ([%s] %s=1)", Profile, Key);
        }
    }
}

static std::string RejoinTicketPath()
{
    return (std::string)CPath(g_Settings->LoadStringVal(SupportFile_SettingsDirectory).c_str(), "netplay-rejoin");
}

void NetplaySaveRejoinTicket(const Netplay::RejoinTicket & Ticket)
{
    FILE * File = fopen(RejoinTicketPath().c_str(), "wb");
    if (File == nullptr)
    {
        NetplayLog("rejoin: the ticket could not be saved");
        return;
    }
    std::string Text = Netplay::FormatRejoinTicket(Ticket);
    fwrite(Text.data(), 1, Text.size(), File);
    fclose(File);
}

bool NetplayLoadRejoinTicket(Netplay::RejoinTicket & Ticket)
{
    FILE * File = fopen(RejoinTicketPath().c_str(), "rb");
    if (File == nullptr)
    {
        return false;
    }
    std::string Text;
    char Buffer[4096];
    size_t Got = 0;
    while (Text.size() < 65536 && (Got = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
    {
        Text.append(Buffer, Got);
    }
    fclose(File);
    if (!Netplay::ParseRejoinTicket(Text, Ticket) || !Netplay::RejoinTicketFresh(Ticket, (int64_t)time(nullptr)))
    {
        // Broken or too old: the match it was for is over
        NetplayForgetRejoinTicket();
        return false;
    }
    return CPath(Ticket.RomPath).Exists();
}

void NetplayForgetRejoinTicket()
{
    remove(RejoinTicketPath().c_str());
}

std::string NetplayAutoMode()
{
    const char * Value = getenv("PJ64_NETPLAY_AUTO");
    return Value != nullptr ? std::string(Value) : std::string();
}
