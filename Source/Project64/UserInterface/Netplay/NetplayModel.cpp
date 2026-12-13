#include "stdafx.h"

#include "NetplayModel.h"
#include <algorithm>
#include <ctype.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace Netplay
{

static std::string CrcText(uint32_t Crc1, uint32_t Crc2);

const char * const LockedGfxPlugin = "GFX\\GLideN64\\GLideN64.dll";
const char * const LockedGfxPluginName = "GLideN64";
const char * const ReportIssueUrl = "https://github.com/gmnickel7/project64-rollback-netplay/issues";

bool IsNicknameChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool IsValidNickname(const std::string & Nickname)
{
    if (Nickname.size() < (size_t)NicknameMinLength || Nickname.size() > (size_t)NicknameMaxLength)
    {
        return false;
    }
    for (size_t i = 0; i < Nickname.size(); i++)
    {
        if (!IsNicknameChar(Nickname[i]))
        {
            return false;
        }
    }
    return true;
}

std::string FilterNickname(const std::string & Text)
{
    std::string Result;
    for (size_t i = 0; i < Text.size() && Result.size() < (size_t)NicknameMaxLength; i++)
    {
        if (IsNicknameChar(Text[i]))
        {
            Result += Text[i];
        }
    }
    return Result;
}

std::string NormalizeConnectCode(const std::string & Text)
{
    std::string Letters, Digits;
    bool SeenDash = false;
    for (size_t i = 0; i < Text.size(); i++)
    {
        char c = Text[i];
        if (c == ' ' || c == '\t')
        {
            continue;
        }
        if (c == '-')
        {
            if (SeenDash || Letters.size() != 4)
            {
                return "";
            }
            SeenDash = true;
            continue;
        }
        if (Letters.size() < 4)
        {
            if (c >= 'a' && c <= 'z')
            {
                c = (char)(c - 'a' + 'A');
            }
            if (c < 'A' || c > 'Z')
            {
                return "";
            }
            Letters += c;
        }
        else
        {
            if (c < '0' || c > '9' || Digits.size() >= 4)
            {
                return "";
            }
            Digits += c;
        }
    }
    if (Letters.size() != 4 || Digits.size() != 4)
    {
        return "";
    }
    return Letters + "-" + Digits;
}

bool IsValidConnectCode(const std::string & Code)
{
    return !Code.empty() && NormalizeConnectCode(Code) == Code;
}

JoinTarget ParseJoinText(const std::string & Text)
{
    JoinTarget Target;
    std::string Code = NormalizeConnectCode(Text);
    if (!Code.empty())
    {
        Target.What = JoinTarget::ConnectCode;
        Target.Text = Code;
        return Target;
    }
    std::string Address;
    for (size_t i = 0; i < Text.size(); i++)
    {
        if (Text[i] != ' ' && Text[i] != '\t')
        {
            Address += Text[i];
        }
    }
    size_t Colon = Address.find(':');
    std::string Host = Address.substr(0, Colon);
    if (Host.empty() || Host.size() > 253 || Host[0] == '.' || Host[0] == '-')
    {
        return Target;
    }
    // An address has a dot (192.168.1.20, my-pc.local) or is localhost; a
    // mistyped code like PKMN-482 is neither
    std::string Lower = Host;
    for (size_t i = 0; i < Lower.size(); i++)
    {
        Lower[i] = (char)tolower((unsigned char)Lower[i]);
    }
    if (Host.find('.') == std::string::npos && Lower != "localhost")
    {
        return Target;
    }
    for (size_t i = 0; i < Host.size(); i++)
    {
        char c = Host[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-'))
        {
            return Target;
        }
    }
    if (Colon != std::string::npos)
    {
        std::string Port = Address.substr(Colon + 1);
        if (Port.empty() || Port.size() > 5 || Port.find_first_not_of("0123456789") != std::string::npos)
        {
            return Target;
        }
        long Value = atol(Port.c_str());
        if (Value < 1 || Value > 65535)
        {
            return Target;
        }
    }
    Target.What = JoinTarget::Address;
    Target.Text = Address;
    return Target;
}

static uint32_t ReadBigEndian32(const uint8_t * p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

bool ParseRomHeader(const uint8_t * Data, size_t Length, RomHeaderInfo & Info)
{
    if (Data == nullptr || Length < 0x40)
    {
        return false;
    }
    uint8_t Header[0x40];
    memcpy(Header, Data, sizeof(Header));

    // Convert to big endian (.z64) order
    if (Header[0] == 0x80 && Header[1] == 0x37)
    {
        // .z64, already big endian
    }
    else if (Header[0] == 0x37 && Header[1] == 0x80)
    {
        // .v64, 16-bit byte swapped
        for (size_t i = 0; i < sizeof(Header); i += 2)
        {
            uint8_t t = Header[i];
            Header[i] = Header[i + 1];
            Header[i + 1] = t;
        }
    }
    else if (Header[0] == 0x40 && Header[3] == 0x80)
    {
        // .n64, 32-bit little endian
        for (size_t i = 0; i < sizeof(Header); i += 4)
        {
            uint8_t t0 = Header[i], t1 = Header[i + 1];
            Header[i] = Header[i + 3];
            Header[i + 1] = Header[i + 2];
            Header[i + 2] = t1;
            Header[i + 3] = t0;
        }
    }
    else
    {
        return false;
    }

    Info.Crc1 = ReadBigEndian32(&Header[0x10]);
    Info.Crc2 = ReadBigEndian32(&Header[0x14]);
    Info.CountryCode = Header[0x3E];

    std::string Name;
    for (size_t i = 0x20; i < 0x34; i++)
    {
        char c = (char)Header[i];
        Name += (c >= 0x20 && c < 0x7F) ? c : ' ';
    }
    size_t End = Name.find_last_not_of(' ');
    Info.InternalName = End == std::string::npos ? "" : Name.substr(0, End + 1);
    return true;
}

StadiumGame ClassifyStadium(const std::string & InternalName)
{
    // Internal names from Project64.rdb. Note: the Japanese "POKEMON STADIUM 2"
    // is a different game from the US one; the lobby still matches ROMs
    // exactly by CRC, so this only affects which dropdown entry it lands in.
    if (InternalName == "POKEMON STADIUM 2" || InternalName == "POKEMON STADIUM G&S")
    {
        return Game_Stadium2;
    }
    if (InternalName == "POKEMON STADIUM")
    {
        return Game_Stadium1;
    }
    if (InternalName == "PUZZLE LEAGUE N64")
    {
        return Game_PuzzleLeague;
    }
    return Game_NotStadium;
}

bool IsNetplayGame(const RomHeaderInfo & Info)
{
    switch (ClassifyStadium(Info.InternalName))
    {
    case Game_Stadium2: return true;
    case Game_Stadium1: return Info.CountryCode != 'J';
    case Game_PuzzleLeague: return true;
    default: return false;
    }
}

const char * StadiumGameName(StadiumGame Game)
{
    switch (Game)
    {
    case Game_Stadium1: return "Pokemon Stadium";
    case Game_Stadium2: return "Pokemon Stadium 2";
    case Game_PuzzleLeague: return "Pokemon Puzzle League";
    default: return "";
    }
}

int MaxPlayersForGame(StadiumGame Game)
{
    return Game == Game_PuzzleLeague ? 2 : (int)MaxPlayers;
}

bool HasRomExtension(const std::string & FileName)
{
    static const char * Extensions[] = {".z64", ".n64", ".v64", ".rom", ".bin"};
    size_t Dot = FileName.find_last_of('.');
    if (Dot == std::string::npos)
    {
        return false;
    }
    std::string Ext = FileName.substr(Dot);
    for (size_t i = 0; i < Ext.size(); i++)
    {
        if (Ext[i] >= 'A' && Ext[i] <= 'Z')
        {
            Ext[i] = (char)(Ext[i] - 'A' + 'a');
        }
    }
    for (size_t i = 0; i < sizeof(Extensions) / sizeof(Extensions[0]); i++)
    {
        if (Ext == Extensions[i])
        {
            return true;
        }
    }
    return false;
}

static const char * RegionTag(uint8_t CountryCode)
{
    switch (CountryCode)
    {
    case 'E': return "U";
    case 'J': return "J";
    case 'P':
    case 'X':
    case 'Y': return "E";
    case 'D': return "G";
    case 'F': return "F";
    case 'I': return "I";
    case 'S': return "S";
    default: return "";
    }
}

std::string RomDisplayName(const RomHeaderInfo & Info)
{
    StadiumGame Game = ClassifyStadium(Info.InternalName);
    std::string Name = Game != Game_NotStadium ? StadiumGameName(Game) : Info.InternalName;
    if (Info.InternalName == "POKEMON STADIUM G&S")
    {
        Name = "Pokemon Stadium Kin Gin";
    }
    const char * Region = RegionTag(Info.CountryCode);
    if (Region[0] != '\0')
    {
        Name += std::string(" (") + Region + ")";
    }
    return Name;
}

std::string RomIniKey(const RomHeaderInfo & Info)
{
    static const char Hex[] = "0123456789ABCDEF";
    std::string Key = CrcText(Info.Crc1, Info.Crc2) + "-C:";
    if (Info.CountryCode >= 0x10)
    {
        Key += Hex[Info.CountryCode >> 4];
    }
    Key += Hex[Info.CountryCode & 0xF];
    return Key;
}

PickerStart ResolvePickerStart(const std::string & RememberedFolder, bool RememberedExists, const std::string & DocumentsFolder, bool DocumentsExists)
{
    PickerStart Start;
    if (!RememberedFolder.empty() && RememberedExists)
    {
        Start.Where = PickerStart::RememberedFolder;
        Start.Folder = RememberedFolder;
    }
    else if (!DocumentsFolder.empty() && DocumentsExists)
    {
        Start.Where = PickerStart::DocumentsFolder;
        Start.Folder = DocumentsFolder;
    }
    else
    {
        Start.Where = PickerStart::ReportIssue;
    }
    return Start;
}

std::string FolderOfFile(const std::string & FilePath)
{
    size_t Slash = FilePath.find_last_of("\\/");
    if (Slash == std::string::npos)
    {
        return "";
    }
    return FilePath.substr(0, Slash + 1);
}

static std::string CrcText(uint32_t Crc1, uint32_t Crc2)
{
    static const char Hex[] = "0123456789ABCDEF";
    std::string Text;
    uint32_t Parts[2] = {Crc1, Crc2};
    for (int p = 0; p < 2; p++)
    {
        if (p == 1)
        {
            Text += '-';
        }
        for (int Shift = 28; Shift >= 0; Shift -= 4)
        {
            Text += Hex[(Parts[p] >> Shift) & 0xF];
        }
    }
    return Text;
}

// ---------------------------------------------------------------------------
// GLideN64 frame buffer copies
// ---------------------------------------------------------------------------

const char * const GfxSyncKey = "GfxSync";
const char * const GfxSyncOk = "OK";

typedef std::map<std::string, std::map<std::string, std::string>> IniSections;

static std::string TrimText(const std::string & Text)
{
    size_t Start = Text.find_first_not_of(" \t\r\n");
    if (Start == std::string::npos)
    {
        return "";
    }
    size_t End = Text.find_last_not_of(" \t\r\n");
    return Text.substr(Start, End - Start + 1);
}

static IniSections ParseIni(const std::string & Text)
{
    IniSections Sections;
    std::string Section;
    size_t Pos = 0;
    while (Pos < Text.size())
    {
        size_t End = Text.find('\n', Pos);
        if (End == std::string::npos)
        {
            End = Text.size();
        }
        std::string Line = TrimText(Text.substr(Pos, End - Pos));
        Pos = End + 1;
        if (Line.empty() || Line[0] == ';' || Line[0] == '#')
        {
            continue;
        }
        if (Line[0] == '[' && Line[Line.size() - 1] == ']')
        {
            Section = Line.substr(1, Line.size() - 2);
            Sections[Section];
            continue;
        }
        size_t Equals = Line.find('=');
        if (Equals != std::string::npos)
        {
            Sections[Section][TrimText(Line.substr(0, Equals))] = TrimText(Line.substr(Equals + 1));
        }
    }
    return Sections;
}

static bool FindIniValue(const IniSections & Ini, const std::string & Section, const std::string & Key, std::string & Value)
{
    IniSections::const_iterator s = Ini.find(Section);
    if (s == Ini.end())
    {
        return false;
    }
    std::map<std::string, std::string>::const_iterator k = s->second.find(Key);
    if (k == s->second.end())
    {
        return false;
    }
    Value = k->second;
    return true;
}

// GLideN64 keeps settings as "group\key" inside a profile section ([User]).
// Files older than profiles have [group] sections with plain keys instead.
static void ReadGlidenValue(const IniSections & Ini, const std::string & Profile, const char * Group, const char * Key, int & Value)
{
    std::string Text;
    if (FindIniValue(Ini, Profile, std::string(Group) + "\\" + Key, Text) || FindIniValue(Ini, Group, Key, Text))
    {
        Value = atoi(Text.c_str());
    }
}

// How GLideN64 names a game's section in GLideN64.custom.ini: the header name
// in capitals, spaces as %20. Files saved by the Qt build also encode other
// symbols (& as %26), so both spellings are tried.
static std::string GlidenRomSection(const std::string & InternalName, bool EncodeAll)
{
    std::string Name;
    for (size_t i = 0; i < InternalName.size(); i++)
    {
        unsigned char c = (unsigned char)InternalName[i];
        if (c == ' ' || (EncodeAll && !isalnum(c) && c < 0x80 && c != '-' && c != '_' && c != '.' && c != '\''))
        {
            char Hex[4];
            snprintf(Hex, sizeof(Hex), "%%%02X", c);
            Name += Hex;
        }
        else
        {
            Name += (char)toupper(c);
        }
    }
    return Name;
}

std::string GlidenSyncProblem(const std::string & MainIni, const std::string & CustomIni, const std::string & InternalName)
{
    // Every GLideN64 setting that moves data between the graphics card and
    // N64 memory, with GLideN64's own defaults. All must be off: copies back
    // to RDRAM depend on the PC's GPU and timing, and "copy from RDRAM" turns
    // off the fill writes the game sees, so both players must have the same.
    struct COPY
    {
        const char * Key;
        const char * Label;
        int Value;
    } Copies[] = {
        {"copyToRDRAM", "Copy color buffer to RDRAM", 2},
        {"copyDepthToRDRAM", "Copy depth buffer to RDRAM", 2},
        {"copyAuxToRDRAM", "Copy auxiliary buffers to RDRAM", 0},
        {"copyFromRDRAM", "Copy color buffer from RDRAM", 0},
    };
    const size_t Count = sizeof(Copies) / sizeof(Copies[0]);
    int EnableCustom = 1;
    IniSections Main = ParseIni(MainIni);
    std::string Profile = "User";
    FindIniValue(Main, "General", "profile", Profile);
    ReadGlidenValue(Main, Profile, "generalEmulation", "enableCustomSettings", EnableCustom);
    for (size_t i = 0; i < Count; i++)
    {
        ReadGlidenValue(Main, Profile, "frameBufferEmulation", Copies[i].Key, Copies[i].Value);
    }

    if (EnableCustom != 0)
    {
        IniSections Custom = ParseIni(CustomIni);
        std::string Section = GlidenRomSection(InternalName, false);
        if (Custom.find(Section) == Custom.end())
        {
            Section = GlidenRomSection(InternalName, true);
        }
        for (size_t i = 0; i < Count; i++)
        {
            ReadGlidenValue(Custom, Section, "frameBufferEmulation", Copies[i].Key, Copies[i].Value);
        }
    }
    std::vector<std::string> On;
    for (size_t i = 0; i < Count; i++)
    {
        if (Copies[i].Value != 0)
        {
            On.push_back(std::string("\"") + Copies[i].Label + "\"");
        }
    }
    if (On.empty())
    {
        return "";
    }
    std::string Which;
    for (size_t i = 0; i < On.size(); i++)
    {
        Which += (i == 0 ? "" : (i + 1 == On.size() ? " and " : ", ")) + On[i];
    }
    return "GLideN64's " + Which + (On.size() == 1 ? " must" : " must all") + " be off for netplay (they make the two games drift apart). Turn them off in GLideN64's Frame buffer settings, or turn on its per-game settings.";
}

SyncedSetting GlidenSyncSetting(const std::string & Problem)
{
    SyncedSetting Setting;
    Setting.Key = GfxSyncKey;
    Setting.Label = "Graphics memory copies";
    Setting.Value = Problem.empty() ? GfxSyncOk : Problem;
    return Setting;
}

const char * const CpuBuildKey = "CpuBuild";

SyncedSetting CpuBuildSetting(bool Is64Bit, bool ForcedInterpreter)
{
    SyncedSetting Setting;
    Setting.Key = CpuBuildKey;
    Setting.Label = "Project64 build";
    Setting.Value = Is64Bit ? "64-bit" : "32-bit";
    if (ForcedInterpreter)
    {
        Setting.Value += ", interpreter only";
    }
    return Setting;
}

static const SyncedSetting * FindSetting(const CompatInfo & Info, const char * Key)
{
    for (size_t i = 0; i < Info.Settings.size(); i++)
    {
        if (Info.Settings[i].Key == Key)
        {
            return &Info.Settings[i];
        }
    }
    return nullptr;
}

CompatResult CheckCompatibility(const CompatInfo & Host, const CompatInfo & Joiner)
{
    CompatResult Result;
    const SyncedSetting * HostBuild = FindSetting(Host, CpuBuildKey);
    const SyncedSetting * JoinerBuild = FindSetting(Joiner, CpuBuildKey);
    if (HostBuild != nullptr && JoinerBuild != nullptr && HostBuild->Value != JoinerBuild->Value)
    {
        Result.Blockers.push_back("You need the same kind of Project64 build as the host: " + HostBuild->Value + " (you have " + JoinerBuild->Value + ").");
    }
    // GLideN64 copies are a per-PC problem the popup can't fix: each player
    // has to change their own graphics settings
    for (int Side = 0; Side < 2; Side++)
    {
        const CompatInfo & Info = Side == 0 ? Host : Joiner;
        for (size_t i = 0; i < Info.Settings.size(); i++)
        {
            if (Info.Settings[i].Key == GfxSyncKey && Info.Settings[i].Value != GfxSyncOk)
            {
                Result.Blockers.push_back((Side == 0 ? "Host: " : "Player 2: ") + Info.Settings[i].Value);
            }
        }
    }
    if (Host.RomCrc1 != Joiner.RomCrc1 || Host.RomCrc2 != Joiner.RomCrc2)
    {
        Result.Blockers.push_back("You need the same game file as the host: " + Host.RomName + " (" + CrcText(Host.RomCrc1, Host.RomCrc2) + ").");
    }
    if (Host.EmulatorVersion != Joiner.EmulatorVersion)
    {
        Result.Blockers.push_back("You need the same emulator version as the host: " + Host.EmulatorVersion + " (you have " + Joiner.EmulatorVersion + ").");
    }
    if (Host.GfxPlugin != Joiner.GfxPlugin)
    {
        Result.Blockers.push_back("You need the same graphics plugin as the host: " + Host.GfxPlugin + ".");
    }

    for (size_t h = 0; h < Host.Settings.size(); h++)
    {
        const SyncedSetting & HostSetting = Host.Settings[h];
        if (HostSetting.Key == GfxSyncKey || HostSetting.Key == CpuBuildKey)
        {
            continue; // handled above
        }
        std::string Yours = "(not set)";
        for (size_t j = 0; j < Joiner.Settings.size(); j++)
        {
            if (Joiner.Settings[j].Key == HostSetting.Key)
            {
                Yours = Joiner.Settings[j].Value;
                break;
            }
        }
        if (Yours != HostSetting.Value)
        {
            SettingChange Change;
            Change.Label = HostSetting.Label;
            Change.Yours = Yours;
            Change.Host = HostSetting.Value;
            Result.Changes.push_back(Change);
        }
    }
    return Result;
}

void SessionOverrides::Apply(const std::vector<SyncedSetting> & Host, std::vector<SyncedSetting> & Local)
{
    if (!m_Active)
    {
        m_Saved = Local;
        m_Active = true;
    }
    Local = Host;
}

void SessionOverrides::Restore(std::vector<SyncedSetting> & Local)
{
    if (!m_Active)
    {
        return;
    }
    Local = m_Saved;
    m_Saved.clear();
    m_Active = false;
}

GameTuning TuningFor(StadiumGame Game)
{
    GameTuning Tuning = {InputDelayDefault, 3};
    switch (Game)
    {
    case Game_Stadium1:
    case Game_Stadium2:
        // Measured on the test PC (two runs that differ by one press,
        // a screenshot of every tick): both games show a press 5 to 7 ticks
        // after reading it, never sooner than 5. A rollback of up to 4
        // ticks is therefore never seen, and on ordinary home links that
        // covers all of the network lag: no input delay, as on a console.
        Tuning.DelayFloor = 0;
        Tuning.RollbackFrames = 4;
        break;
    case Game_PuzzleLeague:
        // Not measured yet (how many ticks the game takes to show a press):
        // the default tuning until it is
        break;
    default:
        break;
    }
    return Tuning;
}

int SuggestedInputDelay(const std::vector<double> & JoinerPingsMs)
{
    return SuggestedInputDelay(JoinerPingsMs, TuningFor(Game_NotStadium));
}

int SuggestedInputDelay(const std::vector<double> & JoinerPingsMs, const GameTuning & Tuning)
{
    std::vector<double> Pings;
    for (size_t i = 0; i < JoinerPingsMs.size(); i++)
    {
        if (JoinerPingsMs[i] > 0)
        {
            Pings.push_back(JoinerPingsMs[i]);
        }
    }
    const int Floor = ClampInputDelay(Tuning.DelayFloor);
    if (Pings.empty())
    {
        return Floor;
    }
    std::sort(Pings.begin(), Pings.end());
    // The slowest one-way trip an input takes that matters for rollback:
    // host to joiner, or joiner to joiner, which goes straight between them
    // (estimated as the slower of the two links; the copy through the host
    // only confirms)
    double OneWayMs = Pings[Pings.size() - 1] / 2;
    // Delay is felt on every press, a short rollback mostly isn't: leave
    // the game's first frames of lag to rollback and only cover the rest
    // with delay (decided 2026-12-10: the lowest delay that stays smooth).
    int Frames = (int)(OneWayMs / (1000.0 / 60.0) + 0.5) + 1 - Tuning.RollbackFrames;
    if (Frames < Floor)
    {
        Frames = Floor;
    }
    // Capped low for the same reason. 3-4 players get one more: inputs
    // between joiners cross two links (their rollback window is longer too)
    int Cap = Pings.size() >= 2 ? 5 : 4;
    return Frames > Cap ? Cap : Frames;
}

int SettleAutoDelay(AutoDelayState & State, int Suggested, int Current, double NowMs)
{
    if (Suggested == Current)
    {
        State.Pending = -1;
        return Current;
    }
    if (Suggested != State.Pending)
    {
        State.Pending = Suggested;
        State.SinceMs = NowMs;
        return Current;
    }
    if (NowMs - State.SinceMs < AutoDelaySettleMs)
    {
        return Current;
    }
    State.Pending = -1;
    return Suggested;
}

int ClampInputDelay(int Frames)
{
    if (Frames < InputDelayMin)
    {
        return InputDelayMin;
    }
    if (Frames > InputDelayMax)
    {
        return InputDelayMax;
    }
    return Frames;
}

void CombineJoiners(const LobbyJoiner * Joiners, int Count, LobbyState & State)
{
    State.PeerPresent = false;
    State.CompatChecked = true;
    State.Blocked = false;
    State.PeerReady = true;
    for (int i = 0; i < Count; i++)
    {
        if (!Joiners[i].Present)
        {
            continue;
        }
        State.PeerPresent = true;
        State.CompatChecked = State.CompatChecked && Joiners[i].CompatChecked;
        State.Blocked = State.Blocked || Joiners[i].Blocked;
        State.PeerReady = State.PeerReady && Joiners[i].Ready;
    }
    if (!State.PeerPresent)
    {
        State.CompatChecked = false;
        State.PeerReady = false;
    }
}

bool CanToggleReady(const LobbyState & State)
{
    if (!State.PeerPresent || !State.CompatChecked || State.Blocked || State.Starting)
    {
        return false;
    }
    return State.Role == Role_Host || State.SettingsMatched;
}

bool CanStartGame(const LobbyState & State)
{
    return State.Role == Role_Host && CanToggleReady(State) && State.LocalReady && State.PeerReady;
}

const char * const ReadyButtonLongestLabel = "Cancel ready";

const char * ReadyButtonLabel(const LobbyState & State)
{
    if (State.Starting)
    {
        return "Syncing...";
    }
    return State.LocalReady ? "Cancel ready" : "Ready";
}

static LayoutRect MakeRect(int Left, int Top, int Width, int Height)
{
    LayoutRect r;
    r.Left = Left;
    r.Top = Top;
    r.Right = Left + Width;
    r.Bottom = Top + Height;
    return r;
}

LobbyLayout ComputeLobbyLayout(int ClientWidth, int ClientHeight, const DialogUnits & u)
{
    // Never lay out below the minimum size; the window refuses to shrink
    // further, so this only matters before the first WM_SIZE.
    int W = ClientWidth < u.X(LobbyMinWidthDlu) ? u.X(LobbyMinWidthDlu) : ClientWidth;
    int H = ClientHeight < u.Y(LobbyMinHeightDlu) ? u.Y(LobbyMinHeightDlu) : ClientHeight;

    const int MarginX = u.X(7), MarginY = u.Y(7), GapX = u.X(4), GapY = u.Y(4);
    const int TextH = u.Y(8), ButtonH = u.Y(14), TextOffset = u.Y(3);
    const int Left = MarginX, Right = W - MarginX;
    LobbyLayout L;

    // Header: Lobby [code][Copy] Encrypted, code 1B99-... Ping 38 ms [Leave]
    int y = MarginY;
    L.Title = MakeRect(Left, y + TextOffset, u.X(28), TextH);
    // Wide enough for the host's address, e.g. "192.168.100.200:51064"
    L.Code = MakeRect(L.Title.Right + GapX, y, u.X(100), ButtonH);
    L.Copy = MakeRect(L.Code.Right + GapX, y, u.X(40), ButtonH);
    L.Leave = MakeRect(Right - u.X(50), y, u.X(50), ButtonH);
    L.Ping = MakeRect(L.Leave.Left - GapX - u.X(80), y + TextOffset, u.X(80), TextH);
    // The security code both players see (the link is encrypted)
    L.Secure = MakeRect(L.Copy.Right + GapX, y + TextOffset, L.Ping.Left - GapX - (L.Copy.Right + GapX), TextH);
    y += ButtonH + GapY;

    // Banner row (errors, "you need file X"). Reserved even when empty so
    // nothing jumps when a message appears.
    L.Banner = MakeRect(Left, y, Right - Left, u.Y(10));
    y = L.Banner.Bottom + GapY;

    // Player cards, 2 x 2, each column 50/50
    const int CardW = (Right - Left - GapX) / 2;
    const int CardH = u.Y(54);
    for (int i = 0; i < MaxPlayers; i++)
    {
        int CardLeft = (i % 2) == 0 ? Left : Right - CardW;
        int CardTop = y + (i / 2) * (CardH + GapY);
        L.Card[i] = MakeRect(CardLeft, CardTop, CardW, CardH);
        int InLeft = CardLeft + u.X(8), InRight = CardLeft + CardW - u.X(8);
        int Row = CardTop + u.Y(12);
        L.Name[i] = MakeRect(InLeft, Row, InRight - InLeft, TextH);
        L.Pak[i] = MakeRect(InLeft, Row + u.Y(12), InRight - InLeft, TextH);
        L.Progress[i] = MakeRect(InRight - u.X(70), Row + u.Y(24), u.X(70), TextH);
        L.Status[i] = MakeRect(InLeft, Row + u.Y(24), L.Progress[i].Left - GapX - InLeft, TextH);
    }
    y += 2 * (CardH + GapY);

    // Game strip: GAME  Pokemon Stadium 2 (U)        ROM check: Match
    // (Picture: [N64 resolution v] sits left of the ROM check)
    L.GameLabel = MakeRect(Left, y + TextOffset, u.X(30), TextH);
    L.RomCheck = MakeRect(Right - u.X(130), y + TextOffset, u.X(130), TextH);
    L.PictureCombo = MakeRect(L.RomCheck.Left - GapX - u.X(100), y, u.X(100), ButtonH);
    L.PictureLabel = MakeRect(L.PictureCombo.Left - GapX - u.X(38), y + TextOffset, u.X(38), TextH);
    L.GameName = MakeRect(L.GameLabel.Right + GapX, y + TextOffset, L.PictureLabel.Left - GapX - (L.GameLabel.Right + GapX), TextH);
    y += ButtonH + GapY;

    // Footer, pinned to the bottom
    int FooterTop = H - MarginY - ButtonH;
    L.Start = MakeRect(Right - u.X(70), FooterTop, u.X(70), ButtonH);
    L.Ready = MakeRect(L.Start.Left - GapX - u.X(70), FooterTop, u.X(70), ButtonH);
    L.Controller = MakeRect(L.Ready.Left - GapX - u.X(70), FooterTop, u.X(70), ButtonH);
    L.DelayLabel = MakeRect(Left, FooterTop + TextOffset, u.X(62), TextH);
    L.DelayCombo = MakeRect(L.DelayLabel.Right + GapX, FooterTop, u.X(32), ButtonH);
    L.DelaySuffix = MakeRect(L.DelayCombo.Right + GapX, FooterTop + TextOffset, u.X(100), TextH);

    // Save sync fills what is left
    L.SaveLabel = MakeRect(Left, y, Right - Left, TextH);
    y = L.SaveLabel.Bottom + u.Y(2);
    L.SaveList = MakeRect(Left, y, Right - Left, FooterTop - GapY - y);
    return L;
}

std::vector<NamedRect> LobbyLeafControls(const LobbyLayout & L)
{
    std::vector<NamedRect> v;
    NamedRect Items[] = {
        {"Title", L.Title, -1},
        {"Code", L.Code, -1},
        {"Copy", L.Copy, -1},
        {"Secure", L.Secure, -1},
        {"Ping", L.Ping, -1},
        {"Leave", L.Leave, -1},
        {"Banner", L.Banner, -1},
        {"Name1", L.Name[0], 0},
        {"Pak1", L.Pak[0], 0},
        {"Status1", L.Status[0], 0},
        {"Progress1", L.Progress[0], 0},
        {"Name2", L.Name[1], 1},
        {"Pak2", L.Pak[1], 1},
        {"Status2", L.Status[1], 1},
        {"Progress2", L.Progress[1], 1},
        {"Name3", L.Name[2], 2},
        {"Pak3", L.Pak[2], 2},
        {"Status3", L.Status[2], 2},
        {"Progress3", L.Progress[2], 2},
        {"Name4", L.Name[3], 3},
        {"Pak4", L.Pak[3], 3},
        {"Status4", L.Status[3], 3},
        {"Progress4", L.Progress[3], 3},
        {"GameLabel", L.GameLabel, -1},
        {"GameName", L.GameName, -1},
        {"PictureLabel", L.PictureLabel, -1},
        {"PictureCombo", L.PictureCombo, -1},
        {"RomCheck", L.RomCheck, -1},
        {"SaveLabel", L.SaveLabel, -1},
        {"SaveList", L.SaveList, -1},
        {"DelayLabel", L.DelayLabel, -1},
        {"DelayCombo", L.DelayCombo, -1},
        {"DelaySuffix", L.DelaySuffix, -1},
        {"Controller", L.Controller, -1},
        {"Ready", L.Ready, -1},
        {"Start", L.Start, -1},
    };
    v.assign(Items, Items + sizeof(Items) / sizeof(Items[0]));
    return v;
}

std::string BytesToHex(const std::vector<uint8_t> & Bytes)
{
    static const char Digits[] = "0123456789abcdef";
    std::string Hex;
    for (size_t i = 0; i < Bytes.size(); i++)
    {
        Hex += Digits[Bytes[i] >> 4];
        Hex += Digits[Bytes[i] & 15];
    }
    return Hex;
}

bool HexToBytes(const std::string & Hex, std::vector<uint8_t> & Bytes)
{
    Bytes.clear();
    if (Hex.size() % 2 != 0)
    {
        return false;
    }
    for (size_t i = 0; i < Hex.size(); i += 2)
    {
        int Value = 0;
        for (size_t j = i; j < i + 2; j++)
        {
            char c = Hex[j];
            int Digit = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1));
            if (Digit < 0)
            {
                Bytes.clear();
                return false;
            }
            Value = Value * 16 + Digit;
        }
        Bytes.push_back((uint8_t)Value);
    }
    return true;
}

std::string FormatRejoinTicket(const RejoinTicket & Ticket)
{
    char Numbers[96];
    snprintf(Numbers, sizeof(Numbers), "crc=%08X-%08X\nsaved=%lld\n", (unsigned)Ticket.Crc1, (unsigned)Ticket.Crc2, (long long)Ticket.SavedAt);
    std::string Text = "rejoin=1\ntoken=" + Ticket.Token + "\njoin=" + Ticket.JoinText + "\nrom=" + Ticket.RomPath + "\n" + Numbers;
    for (size_t i = 0; i < Ticket.Settings.size(); i++)
    {
        const SyncedSetting & Setting = Ticket.Settings[i];
        if (!Setting.HasRaw || Setting.Key.empty() || Setting.Key.find_first_of("=:\r\n") != std::string::npos)
        {
            continue;
        }
        Text += "set=" + Setting.Key + ":" + std::to_string(Setting.Raw) + "\n";
    }
    return Text;
}

bool ParseRejoinTicket(const std::string & Text, RejoinTicket & Ticket)
{
    Ticket = RejoinTicket();
    bool Marked = false;
    size_t Pos = 0;
    while (Pos < Text.size())
    {
        size_t End = Text.find('\n', Pos);
        End = End == std::string::npos ? Text.size() : End;
        std::string Line = Text.substr(Pos, End - Pos);
        Pos = End + 1;
        while (!Line.empty() && (Line.back() == '\r' || Line.back() == ' '))
        {
            Line.pop_back();
        }
        size_t Equals = Line.find('=');
        if (Equals == std::string::npos)
        {
            continue;
        }
        std::string Key = Line.substr(0, Equals), Value = Line.substr(Equals + 1);
        if (Key == "rejoin")
        {
            Marked = Value == "1";
        }
        else if (Key == "token")
        {
            Ticket.Token = Value;
        }
        else if (Key == "join")
        {
            Ticket.JoinText = Value;
        }
        else if (Key == "rom")
        {
            Ticket.RomPath = Value;
        }
        else if (Key == "crc")
        {
            unsigned Crc1 = 0, Crc2 = 0;
            if (sscanf(Value.c_str(), "%8X-%8X", &Crc1, &Crc2) == 2)
            {
                Ticket.Crc1 = Crc1;
                Ticket.Crc2 = Crc2;
            }
        }
        else if (Key == "saved")
        {
            Ticket.SavedAt = strtoll(Value.c_str(), nullptr, 10);
        }
        else if (Key == "set" && Ticket.Settings.size() < 64)
        {
            size_t Colon = Value.find(':');
            if (Colon != std::string::npos && Colon != 0)
            {
                SyncedSetting Setting;
                Setting.Key = Value.substr(0, Colon);
                Setting.Raw = (uint32_t)strtoul(Value.c_str() + Colon + 1, nullptr, 10);
                Ticket.Settings.push_back(Setting);
            }
        }
    }
    // A token is 16 bytes; a ticket without one, or without a way back to
    // the host or the game, opens nothing
    std::vector<uint8_t> Token;
    return Marked && HexToBytes(Ticket.Token, Token) && Token.size() == 16 && ParseJoinText(Ticket.JoinText).What != JoinTarget::Invalid && !Ticket.RomPath.empty() &&
           (Ticket.Crc1 != 0 || Ticket.Crc2 != 0) && Ticket.SavedAt > 0;
}

bool RejoinTicketFresh(const RejoinTicket & Ticket, int64_t Now)
{
    return Now >= Ticket.SavedAt && Now - Ticket.SavedAt <= RejoinTicketMaxAgeSeconds;
}

} // namespace Netplay
