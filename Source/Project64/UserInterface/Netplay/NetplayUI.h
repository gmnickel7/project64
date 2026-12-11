#pragma once
// Netplay lobby windows: start screen, settings, lobby room and the
// "Match host settings?" popup. Layout rules are in Netplay.rc2 and
// NetplayModel.h; strings are English only for now.

#include <Project64-core/N64System/Netplay/NetplaySession.h>
#include <Project64/UserInterface/Netplay/NetplayGames.h>
#include <Project64/UserInterface/Netplay/NetplayResource.h>
#include <Project64/UserInterface/Netplay/NetplayTheme.h>
#include <map>
#include <memory>

// Tooltips that show the full text of a control that may be cut off with "..."
class CNetplayTips
{
public:
    void Attach(HWND Dialog);
    void SetText(HWND Control, const std::string & Text);

private:
    CToolTipCtrl m_Tips;
};

// Draws a bitmap resource cropped to fill its box (never stretched out of
// shape), with smooth scaling.
class CNetplayPhoto :
    public CWindowImpl<CNetplayPhoto>
{
public:
    BEGIN_MSG_MAP(CNetplayPhoto)
    {
        MESSAGE_HANDLER(WM_PAINT, OnPaint);
        MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBackground);
    }
    END_MSG_MAP()

    void SetBitmap(UINT ResourceId)
    {
        m_ResourceId = ResourceId;
    }

private:
    LRESULT OnPaint(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL & bHandled);
    LRESULT OnEraseBackground(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL & /*bHandled*/)
    {
        return 1;
    }

    UINT m_ResourceId = 0;
};

class CNetplayStartScreen :
    public CDialogImpl<CNetplayStartScreen>
{
public:
    enum
    {
        IDD = IDD_Netplay_Start
    };

    BEGIN_MSG_MAP_EX(CNetplayStartScreen)
    {
        MSG_WM_INITDIALOG(OnInitDialog);
        COMMAND_ID_HANDLER_EX(IDC_NP_CHOOSE_FOLDER, OnChooseFolder);
        COMMAND_ID_HANDLER_EX(IDC_NP_OPEN_FILE, OnOpenFile);
        COMMAND_ID_HANDLER_EX(IDC_NP_HOST, OnHost);
        COMMAND_ID_HANDLER_EX(IDC_NP_JOIN, OnJoin);
        COMMAND_ID_HANDLER_EX(IDC_NP_REJOIN, OnRejoin);
        COMMAND_ID_HANDLER_EX(IDC_NP_SETTINGS, OnSettings);
        COMMAND_ID_HANDLER_EX(IDC_NP_SAVE_LOGS, OnSaveLogs);
        COMMAND_HANDLER_EX(IDC_NP_START_NICK, EN_CHANGE, OnNicknameChange);
        COMMAND_HANDLER_EX(IDC_NP_GAME_COMBO, CBN_SELCHANGE, OnGameChange);
        COMMAND_ID_HANDLER_EX(IDCANCEL, OnQuit);
        NOTIFY_HANDLER_EX(IDC_NP_START_STATUS, NM_CLICK, OnLinkClick);
        NOTIFY_HANDLER_EX(IDC_NP_START_STATUS, NM_RETURN, OnLinkClick);
    }
    END_MSG_MAP()

    // Shows the start screen until the player quits or a game should start.
    NetplayLaunch Run();

private:
    BOOL OnInitDialog(CWindow Focus, LPARAM InitParam);
    void OnChooseFolder(UINT Code, int Id, CWindow Control);
    void OnOpenFile(UINT Code, int Id, CWindow Control);
    void OnHost(UINT Code, int Id, CWindow Control);
    void OnJoin(UINT Code, int Id, CWindow Control);
    void OnRejoin(UINT Code, int Id, CWindow Control);
    void OnSettings(UINT Code, int Id, CWindow Control);
    void OnSaveLogs(UINT Code, int Id, CWindow Control);
    void OnNicknameChange(UINT Code, int Id, CWindow Control);
    void OnGameChange(UINT Code, int Id, CWindow Control);
    bool SaveNickname();
    bool EnsureControllerSetUp();
    void OnQuit(UINT Code, int Id, CWindow Control);
    LRESULT OnLinkClick(LPNMHDR Header);

    void RescanFolder();
    void FillGameList();
    void RememberSelectedGame();
    void UpdatePlayButtons();
    void LoadRememberedFile();
    void RefreshPlayingAs();
    void SetStatus(const std::string & Text);
    void ShowReportIssue(const std::string & What);
    const NetplayGameFile * SelectedGame();
    void RunLobby(bool IsHost, const std::string & Code);
    // The Rejoin button is there only while a match can be rejoined; the
    // controls below it move up when it is not
    void ShowRejoin(bool Show);
    bool m_RejoinShown = true;

    NetplayGameList m_FolderGames;
    bool m_HasSingleFile = false;
    NetplayGameFile m_SingleFile;
    NetplayLaunch m_Launch;
    bool m_FixingNickname = false;
    CNetplayTips m_Tips;
};

class CNetplayJoinDlg :
    public CDialogImpl<CNetplayJoinDlg>
{
public:
    enum
    {
        IDD = IDD_Netplay_Join
    };

    BEGIN_MSG_MAP_EX(CNetplayJoinDlg)
    {
        MSG_WM_INITDIALOG(OnInitDialog);
        COMMAND_ID_HANDLER_EX(IDOK, OnOk);
        COMMAND_ID_HANDLER_EX(IDCANCEL, OnCancel);
    }
    END_MSG_MAP()

    std::string Code;

private:
    BOOL OnInitDialog(CWindow Focus, LPARAM InitParam);
    void OnOk(UINT Code, int Id, CWindow Control);
    void OnCancel(UINT Code, int Id, CWindow Control);
};

// One tab of the settings window. Buttons and edits on the page are handled
// by the settings window itself.
template <int PageId>
class CNetplaySettingsPage :
    public CDialogImpl<CNetplaySettingsPage<PageId>>
{
public:
    enum
    {
        IDD = PageId
    };

    BEGIN_MSG_MAP(CNetplaySettingsPage)
    {
        MESSAGE_HANDLER(WM_COMMAND, OnForward);
        MESSAGE_HANDLER(WM_NOTIFY, OnForward);
    }
    END_MSG_MAP()

private:
    LRESULT OnForward(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL & /*bHandled*/)
    {
        return ::SendMessage(this->GetParent(), uMsg, wParam, lParam);
    }
};

class CNetplaySettingsDlg :
    public CDialogImpl<CNetplaySettingsDlg>
{
public:
    enum
    {
        IDD = IDD_Netplay_Settings
    };

    // InLobby: the audio plugin and video options may change; set false
    // during a match (guess: changing them mid-match can stall emulation).
    explicit CNetplaySettingsDlg(bool AllowVideoChanges = true) :
        m_AllowVideoChanges(AllowVideoChanges)
    {
    }

    BEGIN_MSG_MAP_EX(CNetplaySettingsDlg)
    {
        MSG_WM_INITDIALOG(OnInitDialog);
        MSG_WM_DESTROY(OnDestroy);
        NOTIFY_HANDLER_EX(IDC_NP_SETTINGS_TABS, TCN_SELCHANGE, OnTabChange);
        COMMAND_ID_HANDLER_EX(IDC_NP_CONTROLS_CONFIG, OnConfigController);
        COMMAND_ID_HANDLER_EX(IDC_NP_AUDIO_CONFIG, OnConfigAudio);
        COMMAND_ID_HANDLER_EX(IDC_NP_VIDEO_CONFIG, OnConfigVideo);
        COMMAND_HANDLER_EX(IDC_NP_NICK_EDIT, EN_CHANGE, OnNicknameChange);
        COMMAND_ID_HANDLER_EX(IDOK, OnOk);
        COMMAND_ID_HANDLER_EX(IDCANCEL, OnCancel);
    }
    END_MSG_MAP()

private:
    BOOL OnInitDialog(CWindow Focus, LPARAM InitParam);
    void OnDestroy();
    LRESULT OnTabChange(LPNMHDR Header);
    void OnConfigController(UINT Code, int Id, CWindow Control);
    void OnConfigAudio(UINT Code, int Id, CWindow Control);
    void OnConfigVideo(UINT Code, int Id, CWindow Control);
    void OnNicknameChange(UINT Code, int Id, CWindow Control);
    void OnOk(UINT Code, int Id, CWindow Control);
    void OnCancel(UINT Code, int Id, CWindow Control);

    void ShowPage(int Index);
    std::string PluginName(PLUGIN_TYPE Type);

    bool m_AllowVideoChanges;
    bool m_FixingNickname = false;
    CNetplaySettingsPage<IDD_Netplay_Page_Controls> m_Controls;
    CNetplaySettingsPage<IDD_Netplay_Page_Audio> m_Audio;
    CNetplaySettingsPage<IDD_Netplay_Page_Video> m_Video;
    CNetplaySettingsPage<IDD_Netplay_Page_Netplay> m_Netplay;
    HWND m_Pages[4] = {};
};

class CNetplayMatchHostDlg :
    public CDialogImpl<CNetplayMatchHostDlg>
{
public:
    enum
    {
        IDD = IDD_Netplay_MatchHost
    };

    CNetplayMatchHostDlg(const std::string & HostName, const std::vector<Netplay::SettingChange> & Changes) :
        m_HostName(HostName), m_Changes(Changes)
    {
    }

    BEGIN_MSG_MAP_EX(CNetplayMatchHostDlg)
    {
        MSG_WM_INITDIALOG(OnInitDialog);
        NOTIFY_HANDLER_EX(IDC_NP_MATCH_LIST, LVN_GETINFOTIP, OnGetInfoTip);
        COMMAND_ID_HANDLER_EX(IDC_NP_MATCH_ACCEPT, OnAccept);
        COMMAND_ID_HANDLER_EX(IDC_NP_MATCH_LEAVE, OnLeave);
        COMMAND_ID_HANDLER_EX(IDCANCEL, OnLeave);
    }
    END_MSG_MAP()

private:
    BOOL OnInitDialog(CWindow Focus, LPARAM InitParam);
    LRESULT OnGetInfoTip(LPNMHDR Header);
    void OnAccept(UINT Code, int Id, CWindow Control);
    void OnLeave(UINT Code, int Id, CWindow Control);

    std::string m_HostName;
    std::vector<Netplay::SettingChange> m_Changes;
    CNetplayPhoto m_Photo;
};

class CNetplayLobbyDlg :
    public CDialogImpl<CNetplayLobbyDlg>
{
public:
    enum
    {
        IDD = IDD_Netplay_Lobby
    };

    // Host: Game is the game they picked. Joiner: Games is every game this
    // player has, so the host's game can be found automatically.
    CNetplayLobbyDlg(bool IsHost, const NetplayGameFile & Game, const NetplayGameList & Games, const std::string & JoinCode);

    BEGIN_MSG_MAP_EX(CNetplayLobbyDlg)
    {
        MSG_WM_INITDIALOG(OnInitDialog);
        MSG_WM_SIZE(OnSize);
        MSG_WM_GETMINMAXINFO(OnGetMinMaxInfo);
        MSG_WM_TIMER(OnTimer);
        MSG_WM_DESTROY(OnDestroy);
        COMMAND_ID_HANDLER_EX(IDC_NP_LOBBY_COPY, OnCopy);
        COMMAND_ID_HANDLER_EX(IDC_NP_LOBBY_LEAVE, OnLeave);
        COMMAND_ID_HANDLER_EX(IDCANCEL, OnLeave);
        COMMAND_ID_HANDLER_EX(IDC_NP_LOBBY_READY, OnReady);
        COMMAND_ID_HANDLER_EX(IDC_NP_LOBBY_START, OnStart);
        COMMAND_ID_HANDLER_EX(IDC_NP_LOBBY_CONTROLLER, OnController);
        COMMAND_HANDLER_EX(IDC_NP_P2_NAME, STN_CLICKED, OnPlayerNameClick);
        COMMAND_HANDLER_EX(IDC_NP_P3_NAME, STN_CLICKED, OnPlayerNameClick);
        COMMAND_HANDLER_EX(IDC_NP_P4_NAME, STN_CLICKED, OnPlayerNameClick);
        COMMAND_HANDLER_EX(IDC_NP_LOBBY_DELAY_COMBO, CBN_SELCHANGE, OnDelayChange);
        COMMAND_HANDLER_EX(IDC_NP_LOBBY_PICTURE_COMBO, CBN_SELCHANGE, OnPictureChange);
    }
    END_MSG_MAP()

    NetplayLaunch Result() const
    {
        return m_Result;
    }
    // Set when the lobby closed by itself, for the start screen to show
    const std::string & LeaveMessage() const
    {
        return m_LeaveMessage;
    }

private:
    BOOL OnInitDialog(CWindow Focus, LPARAM InitParam);
    void OnSize(UINT Type, CSize Size);
    void OnGetMinMaxInfo(LPMINMAXINFO Info);
    void OnTimer(UINT_PTR Id);
    void OnDestroy();
    void OnCopy(UINT Code, int Id, CWindow Control);
    void OnLeave(UINT Code, int Id, CWindow Control);
    void OnReady(UINT Code, int Id, CWindow Control);
    void OnStart(UINT Code, int Id, CWindow Control);
    void ReadyBanner();
    void OnController(UINT Code, int Id, CWindow Control);
    void OnPlayerNameClick(UINT Code, int Id, CWindow Control);
    void ReturnToStart(const std::string & Message);
    void OnDelayChange(UINT Code, int Id, CWindow Control);
    void OnPictureChange(UINT Code, int Id, CWindow Control);

    Netplay::DialogUnits Units();
    void Layout();
    void SetText(int Id, const std::string & Text);
    void SetBanner(const std::string & Text);
    void SetButtonText(int Id, const std::string & Text);
    void Refresh();
    void FillSaveList(const char * Status);
    void StartNetwork();
    void NetTick();
    void PeerConnected(int Slot);
    void PeerInfoArrived(int Slot, const NetplayPeerInfo & Info);
    void PeerLeft(const std::string & Reason);
    void JoinerLeft(int Slot, const std::string & Reason);
    void SendLocalInfo();
    void RunCompatibilityCheck();
    void CheckJoiner(int Slot);
    void CombineJoiners();
    int AutoPlayers();
    void Launch();
    void ShowConnectCode();

    bool m_IsHost;
    NetplayGameFile m_Game;
    bool m_HaveGame;
    NetplayGameList m_Games;
    std::string m_Code;
    std::string m_DirectAddress; // host: shown until the server gives a code
    std::string m_ServerNote;    // host: last connect-code problem shown
    Netplay::LobbyState m_State;
    Netplay::CompatInfo m_Local;
    Netplay::CompatInfo m_Peer; // joiner: the host
    // Host: each joiner by lobby slot (1 to 3; 0 unused)
    struct JOINER
    {
        Netplay::LobbyJoiner State;
        Netplay::CompatInfo Info;
        bool HaveInfo = false;
        bool RomMatches = true;
    };
    JOINER m_Joiners[Netplay::MaxPlayers];
    // Joiner: who is in the lobby, from the host
    std::vector<NetplayRosterEntry> m_Roster;
    Netplay::SessionOverrides m_Overrides;
    int m_InputDelay;
    // Host: the input delay follows the suggestion from the joiners' pings
    // until the host picks a value by hand (off in unattended test runs, or
    // with PJ64_NETPLAY_DELAY_AUTO=0)
    bool m_DelayAuto = true;
    // Host: the automatic delay only moves once a new suggestion has held
    // for a few seconds (one slow ping made it flip between 2 and 3)
    Netplay::AutoDelayState m_AutoDelay;
    // The last settings line logged per player, so a resent one isn't
    // logged again
    std::string m_LoggedInfo[Netplay::MaxPlayers];
    std::shared_ptr<CNetplaySession> m_Session;
    bool m_NetworkFailed = false;
    bool m_PopupOpen = false;
    NetplayLaunch m_Result;
    std::string m_LeaveMessage;
    std::string m_LeftNote; // "X left. ", shown with the next lobby banner
    DWORD m_LeftNoteAt = 0; // (only when that banner follows within a few seconds)
    CNetplayTips m_Tips;
    std::map<int, std::string> m_Texts;
};
