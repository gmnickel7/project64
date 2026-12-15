#pragma once
// Netplay lobby logic that does not depend on Windows, so it can be unit tested
// on any platform (see Source/Project64/UserInterface/Netplay/Tests).

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace Netplay
{

// ---------------------------------------------------------------------------
// Fixed choices
// ---------------------------------------------------------------------------

// Graphics plugin both players must use: GLideN64 (decided 2026-12-08). To
// switch to Project64-Video change these two constants.
extern const char * const LockedGfxPlugin;
extern const char * const LockedGfxPluginName;

extern const char * const ReportIssueUrl;

enum
{
    NicknameMinLength = 3,
    NicknameMaxLength = 16,
    InputDelayMin = 0,
    InputDelayMax = 8,
    InputDelayDefault = 2, // Guess: tuned once the rollback core is measured
    DirectPortDefault = 51064,
    MaxPlayers = 4, // host + 3 joiners (v2)
};

// ---------------------------------------------------------------------------
// Nicknames: letters A-Z, a-z and digits 0-9 only, 3 to 16 characters
// ---------------------------------------------------------------------------

bool IsNicknameChar(char c);
bool IsValidNickname(const std::string & Nickname);
// Drops every character that is not allowed and cuts the result to the
// maximum length. Used while typing and on anything received from the network.
std::string FilterNickname(const std::string & Text);

// ---------------------------------------------------------------------------
// Connect codes, e.g. PKMN-4821 (guess on the exact format until the
// connect-code server exists: four letters, a dash, four digits)
// ---------------------------------------------------------------------------

// Upper-cases, removes spaces and adds the dash if it was left out.
// Returns an empty string if the text cannot be a connect code.
std::string NormalizeConnectCode(const std::string & Text);
bool IsValidConnectCode(const std::string & Code);

// What the joiner typed: a connect code, or the host's address while there
// is no connect-code server ("192.168.1.20", "192.168.1.20:51064",
// "localhost", "my-pc.local:51064").
struct JoinTarget
{
    enum Kind
    {
        Invalid,
        ConnectCode,
        Address,
    };
    Kind What = Invalid;
    std::string Text; // normalized code, or the address as typed without spaces
};
JoinTarget ParseJoinText(const std::string & Text);

// ---------------------------------------------------------------------------
// ROM files
// ---------------------------------------------------------------------------

enum StadiumGame
{
    Game_NotStadium = 0,
    Game_Stadium1 = 1,
    Game_Stadium2 = 2,
    // v2.1: Pokemon Puzzle League ("PUZZLE LEAGUE N64"). Not a Stadium game;
    // it shares this list because the list is "the games netplay offers".
    // Two players only (see MaxPlayersForGame).
    Game_PuzzleLeague = 3,
    // Minigame Master 64 (current build), a homebrew built on Pokemon Stadium 2.
    // Not a Stadium game; it shares this list because the list is "the games
    // netplay offers". Only the one known file is let in: see
    // MinigameMasterSha256.
    Game_MinigameMaster = 4,
};

struct RomHeaderInfo
{
    uint32_t Crc1;
    uint32_t Crc2;
    uint8_t CountryCode;
    std::string InternalName;
};

// Reads the 64 byte N64 header in any byte order (.z64, .v64, .n64).
bool ParseRomHeader(const uint8_t * Data, size_t Length, RomHeaderInfo & Info);
StadiumGame ClassifyStadium(const std::string & InternalName);
// Games netplay offers: Pokemon Stadium 2, and since v1.5 Pokemon Stadium
// (aimed at its minigames). The Japanese "POKEMON STADIUM" (1998) is left out:
// it saves to SRAM, and netplay only syncs the host's FlashRAM save.
// Minigame Master 64 is let in by its exact header (name, CRCs, country);
// the whole file must then also match FileSha256ForGame.
bool IsNetplayGame(const RomHeaderInfo & Info);
// Games let in by one exact file: the SHA-256 (lower-case hex) the whole
// file must have, in .z64 byte order. Null for the games that are matched by
// their header alone.
const char * FileSha256ForGame(StadiumGame Game);
// Minigame Master 64, supported build: 67,108,864 bytes,
// SHA-1 fca680e5828a8a56158de45a8be270f3947e14e8
extern const char * const MinigameMasterSha256;
// The games netplay offers, for messages: "Pokemon Stadium, Pokemon Stadium 2,
// Pokemon Puzzle League or Minigame Master 64"
extern const char * const NetplayGameNames;

// SHA-256 of a file read in pieces
class Sha256
{
public:
    Sha256();
    void Update(const uint8_t * Data, size_t Length);
    // Lower-case hex; call once, after the last Update
    std::string HexDigest();

private:
    void Block(const uint8_t * Data);

    uint32_t m_State[8];
    uint8_t m_Buffer[64];
    size_t m_Buffered;
    uint64_t m_Length;
};

// Byte order of a ROM file from its first four bytes
enum RomByteOrder
{
    RomOrder_Unknown,
    RomOrder_Z64, // big endian, as on the cartridge
    RomOrder_V64, // every two bytes swapped
    RomOrder_N64, // every four bytes reversed
};
RomByteOrder DetectRomByteOrder(const uint8_t * Data, size_t Length);
// Turns a piece of a ROM file into .z64 order in place. The piece must start
// at a multiple of 4 in the file; bytes past the last multiple of 4 are left.
void RomToZ64Order(uint8_t * Data, size_t Length, RomByteOrder Order);
const char * StadiumGameName(StadiumGame Game);
// How many players a netplay game takes: 4, except Pokemon Puzzle League,
// which is a two-player game (the host's lobby takes one joiner)
int MaxPlayersForGame(StadiumGame Game);
bool HasRomExtension(const std::string & FileName);
// "Pokemon Stadium 2 (U)" style name from the header, for the game dropdown.
std::string RomDisplayName(const RomHeaderInfo & Info);
// Section name in Project64.rdb and the game settings, "CRC1-CRC2-C:XX".
std::string RomIniKey(const RomHeaderInfo & Info);

// Where the "Open game file" picker starts.
struct PickerStart
{
    enum Kind
    {
        RememberedFolder,
        DocumentsFolder,
        ReportIssue,
    };
    Kind Where;
    std::string Folder;
};

PickerStart ResolvePickerStart(const std::string & RememberedFolder, bool RememberedExists, const std::string & DocumentsFolder, bool DocumentsExists);

// Folder that holds a file path ("C:\Games\a.z64" -> "C:\Games\").
std::string FolderOfFile(const std::string & FilePath);

// ---------------------------------------------------------------------------
// Compatibility check
// ---------------------------------------------------------------------------

struct SyncedSetting
{
    std::string Key;    // Stable id sent over the network, e.g. "CounterFactor"
    std::string Label;  // Shown to the player, e.g. "Counter factor"
    std::string Value;  // Display value, e.g. "2"
    uint32_t Raw = 0;   // Value as Project64 stores it, used to apply it
    bool HasRaw = true; // false: the other player's build didn't send Raw
};

struct CompatInfo
{
    std::string Nickname;
    std::string EmulatorVersion;
    std::string GfxPlugin;
    uint32_t RomCrc1;
    uint32_t RomCrc2;
    std::string RomName;
    std::vector<SyncedSetting> Settings;
};

struct SettingChange
{
    std::string Label;
    std::string Yours;
    std::string Host;
};

struct CompatResult
{
    // Problems the "Match host settings?" popup cannot fix (ROM, emulator
    // version). Each entry is one line for the lobby banner.
    std::vector<std::string> Blockers;
    // Settings that will change on the joiner if they accept the popup.
    std::vector<SettingChange> Changes;

    bool CanPlay() const
    {
        return Blockers.empty();
    }
    bool NeedsMatchPopup() const
    {
        return Blockers.empty() && !Changes.empty();
    }
};

CompatResult CheckCompatibility(const CompatInfo & Host, const CompatInfo & Joiner);

// GLideN64 can copy what it drew back into N64 memory (copyToRDRAM,
// copyDepthToRDRAM, copyAuxToRDRAM). That depends on the PC's graphics card
// and timing, so it makes the two games drift apart; copyFromRDRAM changes
// which fills reach N64 memory. Netplay needs all four off for the game. Each
// player checks their own GLideN64.ini / GLideN64.custom.ini (the text of the
// files; empty if missing) and sends the answer as the synced setting below,
// so the other side can show it too.
extern const char * const GfxSyncKey; // SyncedSetting::Key
extern const char * const GfxSyncOk;  // SyncedSetting::Value when it is safe
// Empty when safe, otherwise one sentence for the lobby banner.
std::string GlidenSyncProblem(const std::string & MainIni, const std::string & CustomIni, const std::string & InternalName);
SyncedSetting GlidenSyncSetting(const std::string & Problem);

// Which CPU cores this build can run: "32-bit", "64-bit" or "64-bit,
// interpreter only" (Project64 forces the interpreter on x64). The 32-bit
// recompiler and the interpreter count CPU time differently, so the same
// inputs lead the game somewhere else: both players need the same kind of
// build. The game's own CPU core setting is matched by the popup as usual.
extern const char * const CpuBuildKey;
SyncedSetting CpuBuildSetting(bool Is64Bit, bool ForcedInterpreter);

// Keeps the joiner's own values so they come back when the joiner leaves.
class SessionOverrides
{
public:
    void Apply(const std::vector<SyncedSetting> & Host, std::vector<SyncedSetting> & Local);
    void Restore(std::vector<SyncedSetting> & Local);
    bool Active() const
    {
        return m_Active;
    }

private:
    bool m_Active = false;
    std::vector<SyncedSetting> m_Saved;
};

int ClampInputDelay(int Frames);
// The input delay the lobby picks (or suggests, once the host has chosen by
// hand) for the measured pings. Based on the slowest path an input takes:
// host to joiner, or joiner to joiner (sent straight between them, taken
// as the slower of their two pings). Delay is felt on every
// press, so only the lag beyond three frames (left to rollback) is covered:
// one-way time in 60 Hz frames, plus one, minus three; never below the
// default, at most 4 (5 with 3-4 players). No pings yet: the default.
int SuggestedInputDelay(const std::vector<double> & JoinerPingsMs);

// Netcode settings that depend on the game. A game needs a few ticks from
// reading the controller to showing the first frame that reacts (its own
// lag, measured per game with PJ64_NETPLAY_SHOTS). A rollback shorter than
// that is never seen, because no frame showing the wrong guess was drawn
// yet, so that much of the network lag is left to rollback and only the
// rest is covered with input delay. Netplay only takes its own lag away:
// nothing here makes a game react differently than it does on a console.
struct GameTuning
{
    int DelayFloor;     // the lowest delay the automatic choice picks
    int RollbackFrames; // network lag, in ticks, left to rollback
};
GameTuning TuningFor(StadiumGame Game);
int SuggestedInputDelay(const std::vector<double> & JoinerPingsMs, const GameTuning & Tuning);

// The automatic delay follows SuggestedInputDelay, but a change only counts
// once the new suggestion has held for AutoDelaySettleMs (pings move by a few
// ms all the time; one slow ping made the lobby flip between 2 and 3 several
// times a second). Returns the delay to use now.
struct AutoDelayState
{
    int Pending = -1;   // a suggestion that differs from the current delay
    double SinceMs = 0; // when it first appeared
};
enum
{
    AutoDelaySettleMs = 4000,
};
int SettleAutoDelay(AutoDelayState & State, int Suggested, int Current, double NowMs);

// ---------------------------------------------------------------------------
// Lobby state: which buttons are enabled and what the player cards say
// ---------------------------------------------------------------------------

enum LobbyRole
{
    Role_Host,
    Role_Joiner,
};

struct LobbyState
{
    LobbyRole Role = Role_Host;
    bool PeerPresent = false;
    bool CompatChecked = false;
    bool Blocked = false;         // ROM or emulator mismatch
    bool SettingsMatched = false; // Joiner accepted "Match host settings?" (or nothing differed)
    bool LocalReady = false;
    bool PeerReady = false;
    bool Starting = false; // Host pressed Start, saves are syncing
};

// The host's view of one joiner (v2: up to three)
struct LobbyJoiner
{
    bool Present = false;
    bool CompatChecked = false;
    bool Blocked = false;
    bool Ready = false;
};
// The host's LobbyState from its joiners: someone is here, every joiner here
// has been checked, none is blocked, and all of them are ready. The host can
// start once at least one joiner is here and everyone is ready.
void CombineJoiners(const LobbyJoiner * Joiners, int Count, LobbyState & State);
bool CanToggleReady(const LobbyState & State);
bool CanStartGame(const LobbyState & State);
// The Ready button is sized for the longest of these so the layout never moves.
const char * ReadyButtonLabel(const LobbyState & State);
extern const char * const ReadyButtonLongestLabel;

// ---------------------------------------------------------------------------
// Lobby window layout. Everything is placed in its own slot from dialog units,
// so no control can sit on top of another at any window size or DPI. Tested in
// Tests/NetplayModelTest.cpp.
// ---------------------------------------------------------------------------

struct LayoutRect
{
    int Left = 0, Top = 0, Right = 0, Bottom = 0;
    int Width() const
    {
        return Right - Left;
    }
    int Height() const
    {
        return Bottom - Top;
    }
};

// Pixels for 4 horizontal and 8 vertical dialog units, as MapDialogRect gives
// them for the rectangle (0, 0, 4, 8). At 100% scaling this is about 6 x 13.
struct DialogUnits
{
    int BaseX;
    int BaseY;
    int X(int Dlu) const
    {
        return (Dlu * BaseX) / 4;
    }
    int Y(int Dlu) const
    {
        return (Dlu * BaseY) / 8;
    }
};

enum
{
    LobbyMinWidthDlu = 500,
    LobbyMinHeightDlu = 300,
};

struct LobbyLayout
{
    // Header
    LayoutRect Title, Code, Copy, Secure, Ping, Leave;
    // Message banner, its own row under the header
    LayoutRect Banner;
    // Player cards in a 2 x 2 grid: index 0 = port 1 (host, top left),
    // 1 = port 2 (top right), 2 = port 3 (bottom left), 3 = port 4
    LayoutRect Card[MaxPlayers], Name[MaxPlayers], Pak[MaxPlayers], Status[MaxPlayers], Progress[MaxPlayers];
    // Game strip
    LayoutRect GameLabel, GameName, PictureLabel, PictureCombo, RomCheck;
    // Save sync region, the only one that grows
    LayoutRect SaveLabel, SaveList;
    // Footer
    LayoutRect DelayLabel, DelayCombo, DelaySuffix, Controller, Ready, Start;
};

LobbyLayout ComputeLobbyLayout(int ClientWidth, int ClientHeight, const DialogUnits & Units);

struct NamedRect
{
    const char * Name;
    LayoutRect Rect;
    int Container; // -1 = dialog, 0 to 3 = inside Card[n]
};
// Every control that holds content (cards themselves excluded), for checks.
std::vector<NamedRect> LobbyLeafControls(const LobbyLayout & Layout);

// ---------------------------------------------------------------------------
// Rejoin
// ---------------------------------------------------------------------------

// What a joiner keeps on disk while a match with 3 or 4 players runs, to get
// back into it after a crash or a lost connection: the host lets in only the
// player whose token this is.
struct RejoinTicket
{
    std::string Token;    // hex, from the host at the start of the match
    std::string JoinText; // the connect code or address the lobby was joined with
    std::string RomPath;
    uint32_t Crc1 = 0, Crc2 = 0;
    int64_t SavedAt = 0;                 // seconds (time())
    std::vector<SyncedSetting> Settings; // the host's settings this player took over (Key and Raw)
};
enum
{
    RejoinTicketMaxAgeSeconds = 2 * 60 * 60,
};
std::string FormatRejoinTicket(const RejoinTicket & Ticket);
bool ParseRejoinTicket(const std::string & Text, RejoinTicket & Ticket);
// Not older than two hours (and not from the future)
bool RejoinTicketFresh(const RejoinTicket & Ticket, int64_t Now);
std::string BytesToHex(const std::vector<uint8_t> & Bytes);
bool HexToBytes(const std::string & Hex, std::vector<uint8_t> & Bytes);

} // namespace Netplay
