#pragma once
// Windows side of the netplay lobby: finding game files, the folder and file
// pickers, and collecting this player's settings for the compatibility check.

#include <Project64/UserInterface/Netplay/NetplayModel.h>
#include <string>
#include <vector>

struct NetplayGameFile
{
    std::string Path;
    std::string DisplayName;
    Netplay::RomHeaderInfo Header;
    Netplay::StadiumGame Game;
};

typedef std::vector<NetplayGameFile> NetplayGameList;

struct NetplayLaunch
{
    bool Play = false;
    bool IsHost = true;
    std::string RomPath;
};

bool NetplayReadGameFile(const std::string & Path, NetplayGameFile & Game);
// A hash of the whole file (64-bit FNV-1a plus its size), "" if it can't be read
std::string NetplayGameFileHash(const std::string & Path);
// Whether netplay offers this game file: its header is on the list
// (Netplay::IsNetplayGame), and for a game let in by one exact file
// (Minigame Master 64) the whole file has the known SHA-256. That check reads
// the file once and is remembered until the file changes.
bool NetplayIsOfferedGame(const NetplayGameFile & Game);
// Lists the netplay games in a folder (not its subfolders, guess).
NetplayGameList NetplayScanGameFolder(const std::string & Folder);
bool NetplayFolderExists(const std::string & Folder);
std::string NetplayDocumentsFolder();

enum NetplayPickResult
{
    NetplayPick_Chosen,
    NetplayPick_Cancelled,
    NetplayPick_Failed, // The picker could not be opened at all
};

NetplayPickResult NetplayPickFolder(HWND Parent, const std::string & StartFolder, std::string & Chosen);
NetplayPickResult NetplayPickFile(HWND Parent, const std::string & StartFolder, std::string & Chosen);

// Nickname from Settings > Netplay. Makes one up (Player1234) the first time.
std::string NetplayNickname();
// Saves the nickname; it is also kept in memory, so it holds for this run
// even when the settings file can't be written
void NetplaySetNickname(const std::string & Nickname);
// Empty when Project64 can save settings and logs in its folder; otherwise
// what the player should do (for example: unzip it first)
std::string NetplayFolderProblem();
Netplay::CompatInfo NetplayLocalCompatInfo(const NetplayGameFile & Game);
// Joiner: puts the host's values into this game's settings for the online
// session, remembering the joiner's own values (kept on disk until restored).
void NetplayApplySessionSettings(const NetplayGameFile & Game, const std::vector<Netplay::SyncedSetting> & Host);
// Puts the joiner's own values back. Safe to call any time; also run at
// startup in case Project64 closed mid-session.
void NetplayRestoreSessionSettings();
// Puts the locked graphics plugin in place for both players.
void NetplayApplyLockedGfxPlugin();
// Writes GLideN64's per-game settings for the netplay games: the lobby's
// Picture choice, and frame buffer copies off where GLideN64's own entry
// leaves them on or has no entry. Also turns GLideN64's per-game settings
// back on when a player had them off, since those entries do nothing then.
void NetplayApplyPictureSetting();

// Rejoin: the ticket a joiner keeps while a match with 3 or 4 players runs
// (Config folder, file netplay-rejoin; its contents are never logged).
// Load gives it only while it is fresh and its game file is still there.
void NetplaySaveRejoinTicket(const Netplay::RejoinTicket & Ticket);
bool NetplayLoadRejoinTicket(Netplay::RejoinTicket & Ticket);
void NetplayForgetRejoinTicket();

// Unattended test runs (two copies on one PC): the environment variable
// PJ64_NETPLAY_AUTO="host" hosts with the remembered game, "join:ADDRESS"
// joins, and both press Ready and the host presses Start by themselves.
// "rejoin" presses the start screen's Rejoin button. Empty when not set.
std::string NetplayAutoMode();
// Test switch PJ64_NETPLAY_OFFSCREEN=1: every netplay window (start screen,
// lobby, game) opens far off-screen and never takes focus, so test runs on a
// PC someone is using stay out of sight. Window positions are not saved.
bool NetplayTestOffscreen();
// A netplay match is starting and this player wants it in full screen
// (Netplay_FullScreen, on by default; never for unattended test copies)
bool NetplayStartsFullScreen();
// Moves a window off-screen when that switch is on
void NetplayMoveOffscreen(HWND Window);
