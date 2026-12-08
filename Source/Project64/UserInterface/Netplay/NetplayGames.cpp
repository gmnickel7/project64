#include "stdafx.h"

#include "NetplayGames.h"
#include <Project64/Settings/UISettings.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>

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
        if (NetplayReadGameFile(Base + stdstr().FromUTF16(FindData.cFileName), Game) && Netplay::IsNetplayGame(Game.Game))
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

std::string NetplayNickname()
{
    std::string Nickname = Netplay::FilterNickname(UISettingsLoadStringVal(Netplay_Nickname));
    if (!Netplay::IsValidNickname(Nickname))
    {
        Nickname = stdstr_f("Player%04u", (unsigned)(GetTickCount() % 10000));
        UISettingsSaveString(Netplay_Nickname, Nickname);
    }
    return Nickname;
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

static std::string OnOff(bool Value)
{
    return Value ? "On" : "Off";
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

    // Read this game's settings without running it, the way Project64 does
    // for a temporarily loaded game (Game_TempLoaded stops plugins reloading).
    // Unverified: needs checking on a Windows build that the values match
    // what the game uses once it is running.
    bool WasTempLoaded = g_Settings->LoadBool(Game_TempLoaded);
    std::string OldKey = g_Settings->LoadStringVal(Game_IniKey);
    g_Settings->SaveBool(Game_TempLoaded, true);
    g_Settings->SaveString(Game_IniKey, Netplay::RomIniKey(Game.Header));

    struct
    {
        const char * Key;
        const char * Label;
        std::string Value;
    } Items[] = {
        {"CpuType", "CPU core", CpuTypeName(g_Settings->LoadDword(Game_CpuType))},
        {"CounterFactor", "Counter factor", stdstr_f("%u", g_Settings->LoadDword(Game_CounterFactor))},
        {"RDRamSize", "Memory size", stdstr_f("%u MB", g_Settings->LoadDword(Game_RDRamSize) / 0x100000)},
        {"32Bit", "32-bit engine", OnOff(g_Settings->LoadBool(Game_32Bit))},
        {"DelaySI", "Delay SI", g_Settings->LoadDword(Game_DelaySI) == 0 ? std::string("Off") : stdstr_f("%u", g_Settings->LoadDword(Game_DelaySI))},
        {"FixedAudio", "Fixed audio timing", OnOff(g_Settings->LoadBool(Game_FixedAudio))},
        {"SyncViaAudio", "Sync using audio", OnOff(g_Settings->LoadBool(Game_SyncViaAudio))},
        {"ViRefreshRate", "Vertical interrupts per frame", stdstr_f("%u", g_Settings->LoadDword(Game_ViRefreshRate))},
        {"AiCountPerBytes", "Audio counts per byte", stdstr_f("%u", g_Settings->LoadDword(Game_AiCountPerBytes))},
    };
    for (size_t i = 0; i < sizeof(Items) / sizeof(Items[0]); i++)
    {
        Netplay::SyncedSetting Setting;
        Setting.Key = Items[i].Key;
        Setting.Label = Items[i].Label;
        Setting.Value = Items[i].Value;
        Info.Settings.push_back(Setting);
    }

    g_Settings->SaveString(Game_IniKey, OldKey);
    g_Settings->SaveBool(Game_TempLoaded, WasTempLoaded);
    return Info;
}

void NetplayApplyLockedGfxPlugin()
{
    if (g_Settings->LoadStringVal(Plugin_GFX_Current) != Netplay::LockedGfxPlugin)
    {
        g_Settings->SaveString(Plugin_GFX_Default, Netplay::LockedGfxPlugin);
        g_Settings->SaveString(Plugin_GFX_Current, Netplay::LockedGfxPlugin);
    }
}

std::string NetplayAutoMode()
{
    const char * Value = getenv("PJ64_NETPLAY_AUTO");
    return Value != nullptr ? std::string(Value) : std::string();
}
