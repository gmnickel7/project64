#include "stdafx.h"

#include "NetplayUI.h"
#include <Project64-core/N64System/Netplay/NetplayDriver.h>
#include <Project64-core/N64System/Netplay/NetplayMatch.h>
#include <Project64/Settings/UISettings.h>
#include <Project64/UserInterface/WTLControls/GetCWindowText.h>
#include <shlobj.h>
#include <time.h>

void CNetplayTips::Attach(HWND Dialog)
{
    if (m_Tips.m_hWnd == nullptr)
    {
        m_Tips.Create(Dialog, nullptr, nullptr, TTS_ALWAYSTIP | TTS_NOPREFIX);
        m_Tips.SetMaxTipWidth(600);
    }
}

void CNetplayTips::SetText(HWND Control, const std::string & Text)
{
    if (m_Tips.m_hWnd == nullptr || Control == nullptr)
    {
        return;
    }
    std::wstring Wide = stdstr(Text).ToUTF16();
    // With no tool id, CToolInfo makes the control itself the tool (TTF_IDISHWND)
    CToolInfo Info(TTF_SUBCLASS, Control, 0, nullptr, (LPWSTR)Wide.c_str());
    m_Tips.DelTool(&Info);
    if (!Text.empty())
    {
        m_Tips.AddTool(&Info);
    }
}

NetplayLaunch CNetplayStartScreen::Run()
{
    // The netplay windows use the link, tab, list and progress controls
    INITCOMMONCONTROLSEX Controls = {sizeof(Controls), ICC_LINK_CLASS | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&Controls);

    m_Launch = NetplayLaunch();
    DoModal(nullptr);
    return m_Launch;
}

// "Windows 10 Pro 22H2 (build 19045)", for logs
static std::string WindowsVersion()
{
    char Product[128] = {0}, Display[64] = {0}, Build[32] = {0};
    DWORD Size = sizeof(Product);
    const char * Key = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    RegGetValueA(HKEY_LOCAL_MACHINE, Key, "ProductName", RRF_RT_REG_SZ, nullptr, Product, &Size);
    Size = sizeof(Display);
    RegGetValueA(HKEY_LOCAL_MACHINE, Key, "DisplayVersion", RRF_RT_REG_SZ, nullptr, Display, &Size);
    Size = sizeof(Build);
    RegGetValueA(HKEY_LOCAL_MACHINE, Key, "CurrentBuild", RRF_RT_REG_SZ, nullptr, Build, &Size);
    // Windows 11 still calls itself Windows 10 here; build 22000 and up is 11
    std::string Name = Product;
    if (atoi(Build) >= 22000 && Name.compare(0, 10, "Windows 10") == 0)
    {
        Name.replace(0, 10, "Windows 11");
    }
    return stdstr_f("%s %s (build %s)", Name.empty() ? "Windows" : Name.c_str(), Display, Build);
}

BOOL CNetplayStartScreen::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    NetplayTheme::Apply(m_hWnd);
    m_Tips.Attach(m_hWnd);
    GetDlgItem(IDC_NP_TITLE).SetFont(NetplayTheme::Font(m_hWnd, NetplayTheme::Font_Title));
    GetDlgItem(IDC_NP_HOST).SetFont(NetplayTheme::Font(m_hWnd, NetplayTheme::Font_Heading));
    GetDlgItem(IDC_NP_JOIN).SetFont(NetplayTheme::Font(m_hWnd, NetplayTheme::Font_Heading));
    NetplayTheme::SetPrimary(m_hWnd, IDC_NP_HOST);
    NetplayTheme::SetPrimary(m_hWnd, IDC_NP_JOIN);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_SUBTITLE, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_PLAYING_AS, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_START_NICK_HINT, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_GAME_LABEL, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_FOLDER_LABEL, NetplayTheme::Colour_Muted);

    HICON Icon = LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_PJ64_Icon));
    SetIcon(Icon, TRUE);
    SetIcon(Icon, FALSE);

    NetplayMoveOffscreen(m_hWnd);
    // The log first: the plugin and GLideN64 changes below are written to it
    static bool LogOpened = false;
    if (!LogOpened)
    {
        LogOpened = true;
        NetplayOpenEventLog(stdstr_f("version %s, %s, %s", VER_FILE_VERSION_STR, sizeof(void *) == 8 ? "64-bit" : "32-bit", WindowsVersion().c_str()));
    }
    NetplayApplyLockedGfxPlugin();
    RefreshPlayingAs();
    LoadRememberedFile();
    RescanFolder();

    // A match this player dropped out of that may still be running
    Netplay::RejoinTicket Ticket;
    bool CanRejoin = NetplayLoadRejoinTicket(Ticket);
    ShowRejoin(CanRejoin);
    if (CanRejoin)
    {
        m_Tips.SetText(GetDlgItem(IDC_NP_REJOIN), "Goes back into the match you were in, as the same player, if it is still running. Only you can take your place.");
    }

    std::string Auto = NetplayAutoMode();
    if (Auto == "host" || Auto.compare(0, 5, "join:") == 0)
    {
        PostMessage(WM_COMMAND, MAKEWPARAM(Auto == "host" ? IDC_NP_HOST : IDC_NP_JOIN, BN_CLICKED), 0);
    }
    else if (Auto == "rejoin" && CanRejoin)
    {
        PostMessage(WM_COMMAND, MAKEWPARAM(IDC_NP_REJOIN, BN_CLICKED), 0);
    }
    // Start on the button the player most likely wants, not in the nickname
    // box with its text selected
    GetDlgItem(CanRejoin ? IDC_NP_REJOIN : (SelectedGame() != nullptr ? IDC_NP_HOST : IDC_NP_CHOOSE_FOLDER)).SetFocus();
    return FALSE;
}

void CNetplayStartScreen::ShowRejoin(bool Show)
{
    if (Show == m_RejoinShown)
    {
        return;
    }
    m_RejoinShown = Show;
    // The button's row (16 high plus the gap of 4, in dialog units)
    RECT Row = {0, 0, 0, 20};
    MapDialogRect(&Row);
    int Move = Show ? Row.bottom : -Row.bottom;
    static const int Below[] = {IDC_NP_START_STATUS, IDC_NP_SETTINGS, IDC_NP_SAVE_LOGS, IDCANCEL};
    for (size_t i = 0; i < sizeof(Below) / sizeof(Below[0]); i++)
    {
        CWindow Control = GetDlgItem(Below[i]);
        RECT Rect;
        Control.GetWindowRect(&Rect);
        ScreenToClient(&Rect);
        Control.SetWindowPos(nullptr, Rect.left, Rect.top + Move, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RECT Window;
    GetWindowRect(&Window);
    SetWindowPos(nullptr, 0, 0, Window.right - Window.left, Window.bottom - Window.top + Move, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    GetDlgItem(IDC_NP_REJOIN).ShowWindow(Show ? SW_SHOWNA : SW_HIDE);
    Invalidate();
}

void CNetplayStartScreen::RefreshPlayingAs()
{
    m_FixingNickname = true;
    CEdit Nick(GetDlgItem(IDC_NP_START_NICK));
    Nick.LimitText(Netplay::NicknameMaxLength);
    Nick.SetWindowText(stdstr(NetplayNickname()).ToUTF16().c_str());
    m_FixingNickname = false;
}

void CNetplayStartScreen::OnNicknameChange(UINT /*Code*/, int /*Id*/, CWindow Control)
{
    // Only letters and digits get in, as they are typed
    if (m_FixingNickname)
    {
        return;
    }
    std::string Typed = GetCWindowText(Control);
    std::string Filtered = Netplay::FilterNickname(Typed);
    if (Filtered != Typed)
    {
        m_FixingNickname = true;
        CEdit Edit(Control);
        int Start = 0, End = 0;
        Edit.GetSel(Start, End);
        int Caret = End - (int)(Typed.size() - Filtered.size());
        Edit.SetWindowText(stdstr(Filtered).ToUTF16().c_str());
        Edit.SetSel(Caret < 0 ? 0 : Caret, Caret < 0 ? 0 : Caret);
        MessageBeep(MB_OK);
        m_FixingNickname = false;
    }
    bool Valid = Netplay::IsValidNickname(Filtered);
    GetDlgItem(IDC_NP_START_NICK_HINT).SetWindowText(Valid || Filtered.empty() ? L"3 to 16 letters (A-Z) and digits (0-9)." : L"Needs 3 to 16 letters or digits.");
    // (a name that is typed but too short stands out; an empty box just shows the rule)
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_START_NICK_HINT, Valid || Filtered.empty() ? NetplayTheme::Colour_Muted : NetplayTheme::Colour_Warning);
    if (Valid)
    {
        // Through NetplaySetNickname, so the copy kept for this run changes
        // too; otherwise Settings and the box itself bring the old name back
        NetplaySetNickname(Filtered);
    }
}

bool CNetplayStartScreen::SaveNickname()
{
    std::string Nickname = Netplay::FilterNickname(GetCWindowText(GetDlgItem(IDC_NP_START_NICK)));
    if (!Netplay::IsValidNickname(Nickname))
    {
        SetStatus("Set a nickname first: 3 to 16 letters (A-Z) or digits (0-9).");
        GetDlgItem(IDC_NP_START_NICK).SetFocus();
        return false;
    }
    NetplaySetNickname(Nickname);
    return true;
}

void CNetplayStartScreen::SetStatus(const std::string & Text)
{
    // With nothing to report, the space says how a match starts
    static const char * const Idle = "Host opens a lobby and gives you a connect code to send to your friends. Join takes a friend's code. Up to 4 players, everyone with the same game file.";
    // (quieter than a real message, so a problem stands out when one shows)
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_START_STATUS, Text.empty() ? NetplayTheme::Colour_Muted : NetplayTheme::Colour_Count);
    GetDlgItem(IDC_NP_START_STATUS).SetWindowText(stdstr(Text.empty() ? std::string(Idle) : Text).ToUTF16().c_str());
}

void CNetplayStartScreen::ShowReportIssue(const std::string & What)
{
    SetStatus(What + " Please report an issue on <a href=\"" + Netplay::ReportIssueUrl + "\">our GitHub issues page</a>.");
}

void CNetplayStartScreen::RescanFolder()
{
    std::string Folder = UISettingsLoadStringVal(Netplay_GameDir);
    CWindow FolderText = GetDlgItem(IDC_NP_FOLDER_PATH);
    if (Folder.empty())
    {
        FolderText.SetWindowText(L"(none chosen)");
        m_Tips.SetText(FolderText, "");
        m_FolderGames.clear();
        SetStatus(std::string("Choose your games folder, or open a game file, to pick ") + Netplay::NetplayGameNames + ".");
    }
    else if (!NetplayFolderExists(Folder))
    {
        FolderText.SetWindowText(stdstr(Folder).ToUTF16().c_str());
        m_Tips.SetText(FolderText, Folder);
        m_FolderGames.clear();
        SetStatus("Your games folder was not found. Choose it again, or open a game file.");
    }
    else
    {
        FolderText.SetWindowText(stdstr(Folder).ToUTF16().c_str());
        m_Tips.SetText(FolderText, Folder);
        m_FolderGames = NetplayScanGameFolder(Folder);
        SetStatus(m_FolderGames.empty() ? std::string("No ") + Netplay::NetplayGameNames + " game was found in your games folder." : "");
    }
    FillGameList();
}

void CNetplayStartScreen::FillGameList()
{
    CComboBox Combo(GetDlgItem(IDC_NP_GAME_COMBO));
    Combo.ResetContent();
    // The last game picked comes back if its file is unchanged (same hash);
    // otherwise the first game found is picked.
    std::string LastGame = UISettingsLoadStringVal(Netplay_LastGameFile);
    int Select = 0;
    if (m_HasSingleFile)
    {
        Combo.SetItemData(Combo.AddString(stdstr(m_SingleFile.DisplayName + "  (opened file)").ToUTF16().c_str()), (DWORD_PTR)-1);
    }
    for (size_t i = 0; i < m_FolderGames.size(); i++)
    {
        int Index = Combo.AddString(stdstr(m_FolderGames[i].DisplayName).ToUTF16().c_str());
        Combo.SetItemData(Index, (DWORD_PTR)i);
        if (!m_HasSingleFile && _stricmp(m_FolderGames[i].Path.c_str(), LastGame.c_str()) == 0 &&
            NetplayGameFileHash(LastGame) == UISettingsLoadStringVal(Netplay_LastGameHash))
        {
            Select = Index;
        }
    }
    Combo.SetCurSel(Combo.GetCount() > 0 ? Select : -1);
    Combo.EnableWindow(Combo.GetCount() > 0);
    RememberSelectedGame();
    UpdatePlayButtons();
}

void CNetplayStartScreen::LoadRememberedFile()
{
    // A game opened as a single file comes back next launch if it is still
    // there and unchanged
    std::string Path = UISettingsLoadStringVal(Netplay_LastOpenedFile);
    NetplayGameFile Game;
    if (Path.empty() || _stricmp(Path.c_str(), UISettingsLoadStringVal(Netplay_LastGameFile).c_str()) != 0 ||
        !NetplayReadGameFile(Path, Game) || !NetplayIsOfferedGame(Game) ||
        NetplayGameFileHash(Path) != UISettingsLoadStringVal(Netplay_LastGameHash))
    {
        if (!Path.empty())
        {
            NetplayLog("start: the last opened game file is gone or changed, not loading it");
            UISettingsSaveString(Netplay_LastOpenedFile, "");
        }
        return;
    }
    m_SingleFile = Game;
    m_HasSingleFile = true;
}

void CNetplayStartScreen::RememberSelectedGame()
{
    const NetplayGameFile * Game = SelectedGame();
    if (Game == nullptr)
    {
        return;
    }
    if (_stricmp(Game->Path.c_str(), UISettingsLoadStringVal(Netplay_LastGameFile).c_str()) != 0 ||
        UISettingsLoadStringVal(Netplay_LastGameHash).empty())
    {
        UISettingsSaveString(Netplay_LastGameFile, Game->Path);
        UISettingsSaveString(Netplay_LastGameHash, NetplayGameFileHash(Game->Path));
    }
    UISettingsSaveString(Netplay_LastOpenedFile, Game == &m_SingleFile ? Game->Path : "");
}

void CNetplayStartScreen::UpdatePlayButtons()
{
    // No hosting or joining without a game picked
    bool HaveGame = SelectedGame() != nullptr;
    GetDlgItem(IDC_NP_HOST).EnableWindow(HaveGame);
    GetDlgItem(IDC_NP_JOIN).EnableWindow(HaveGame);
}

void CNetplayStartScreen::OnGameChange(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    RememberSelectedGame();
    UpdatePlayButtons();
}

const NetplayGameFile * CNetplayStartScreen::SelectedGame()
{
    CComboBox Combo(GetDlgItem(IDC_NP_GAME_COMBO));
    int Index = Combo.GetCurSel();
    if (Index < 0)
    {
        return nullptr;
    }
    DWORD_PTR Data = Combo.GetItemData(Index);
    if (Data == (DWORD_PTR)-1)
    {
        return m_HasSingleFile ? &m_SingleFile : nullptr;
    }
    return Data < m_FolderGames.size() ? &m_FolderGames[Data] : nullptr;
}

void CNetplayStartScreen::OnChooseFolder(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    std::string Current = UISettingsLoadStringVal(Netplay_GameDir);
    std::string Start = NetplayFolderExists(Current) ? Current : NetplayDocumentsFolder();
    std::string Chosen;
    switch (NetplayPickFolder(m_hWnd, Start, Chosen))
    {
    case NetplayPick_Chosen:
        UISettingsSaveString(Netplay_GameDir, Chosen);
        RescanFolder();
        break;
    case NetplayPick_Failed:
        ShowReportIssue("The folder picker could not be opened.");
        break;
    default:
        break;
    }
}

void CNetplayStartScreen::OnOpenFile(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    std::string Remembered = UISettingsLoadStringVal(Netplay_LastFileDir);
    std::string Documents = NetplayDocumentsFolder();
    Netplay::PickerStart Start = Netplay::ResolvePickerStart(Remembered, NetplayFolderExists(Remembered), Documents, NetplayFolderExists(Documents));
    if (Start.Where == Netplay::PickerStart::ReportIssue)
    {
        ShowReportIssue("The file picker could not find a folder to start in.");
        return;
    }

    std::string Chosen;
    NetplayPickResult Result = NetplayPickFile(m_hWnd, Start.Folder, Chosen);
    if (Result == NetplayPick_Failed && Start.Where == Netplay::PickerStart::RememberedFolder)
    {
        // The remembered folder could not be opened: fall back to Documents
        Start = Netplay::ResolvePickerStart("", false, Documents, NetplayFolderExists(Documents));
        Result = Start.Where == Netplay::PickerStart::ReportIssue ? NetplayPick_Failed : NetplayPickFile(m_hWnd, Start.Folder, Chosen);
    }
    if (Result == NetplayPick_Failed)
    {
        ShowReportIssue("The file picker could not be opened.");
        return;
    }
    if (Result != NetplayPick_Chosen)
    {
        return;
    }

    // Its folder is where the file picker starts next time
    UISettingsSaveString(Netplay_LastFileDir, Netplay::FolderOfFile(Chosen));
    NetplayGameFile Game;
    if (!NetplayReadGameFile(Chosen, Game))
    {
        SetStatus("That file is not an N64 game Project64 can read.");
        return;
    }
    if (!Netplay::IsNetplayGame(Game.Header))
    {
        SetStatus("That game is " + Game.DisplayName + ". Netplay supports Pokemon Stadium (not the Japanese 1998 one), Pokemon Stadium 2, Pokemon Puzzle League and Minigame Master 64.");
        return;
    }
    if (!NetplayIsOfferedGame(Game))
    {
        SetStatus("That file is not the " + Game.DisplayName + " version netplay supports (version 1), or it is damaged.");
        return;
    }
    m_SingleFile = Game;
    m_HasSingleFile = true;
    SetStatus("");
    FillGameList();
}

LRESULT CNetplayStartScreen::OnLinkClick(LPNMHDR Header)
{
    PNMLINK Link = (PNMLINK)Header;
    ShellExecuteW(m_hWnd, L"open", Link->item.szUrl, nullptr, nullptr, SW_SHOWNORMAL);
    return 0;
}

void CNetplayStartScreen::RunLobby(bool IsHost, const std::string & Code)
{
    const NetplayGameFile * Selected = SelectedGame();
    NetplayGameFile Game;
    if (Selected != nullptr)
    {
        Game = *Selected;
    }
    NetplayGameList AllGames = m_FolderGames;
    if (m_HasSingleFile)
    {
        AllGames.insert(AllGames.begin(), m_SingleFile);
    }

    ShowWindow(SW_HIDE);
    CNetplayLobbyDlg Lobby(IsHost, Game, AllGames, Code);
    Lobby.DoModal(m_hWnd);
    NetplayLaunch Result = Lobby.Result();
    if (Result.Play)
    {
        m_Launch = Result;
        EndDialog(IDOK);
        return;
    }
    // Why the lobby closed by itself (host left, code not found), if it did
    SetStatus(Lobby.LeaveMessage());
    if (NetplayTestOffscreen())
    {
        ShowWindow(SW_SHOWNOACTIVATE);
        return;
    }
    ShowWindow(SW_SHOW);
    SetForegroundWindow(m_hWnd);
}

bool CNetplayStartScreen::EnsureControllerSetUp()
{
    // The first time, open the controller setup before a match: an unmapped
    // controller can't play. Test runs use recorded inputs.
    if (UISettingsLoadBool(Netplay_ControllerSetUp) || !NetplayAutoMode().empty())
    {
        return true;
    }
    MessageBox(L"Set up your controller before your first match.\n\nThe controller window opens next: plug in your controller, set each button, then save and close it. You can change it later in Settings.",
               L"Rollback N64", MB_OK | MB_ICONINFORMATION);
    g_Plugins->ConfigPlugin(m_hWnd, PLUGIN_TYPE_CONTROLLER);
    UISettingsSaveBool(Netplay_ControllerSetUp, true);
    NetplayLog("start: controller setup opened before the first match");
    return true;
}

void CNetplayStartScreen::OnHost(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (!SaveNickname())
    {
        return;
    }
    if (SelectedGame() == nullptr)
    {
        SetStatus("Pick a game first: choose your games folder or open a game file.");
        return;
    }
    if (!EnsureControllerSetUp())
    {
        return;
    }
    RunLobby(true, "");
}

void CNetplayStartScreen::OnJoin(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (!SaveNickname())
    {
        return;
    }
    if (SelectedGame() == nullptr)
    {
        SetStatus("Pick a game first: choose your games folder or open a game file.");
        return;
    }
    if (!EnsureControllerSetUp())
    {
        return;
    }
    std::string Auto = NetplayAutoMode();
    if (Auto.compare(0, 5, "join:") == 0)
    {
        RunLobby(false, Auto.substr(5));
        return;
    }
    CNetplayJoinDlg Join;
    if (Join.DoModal(m_hWnd) != IDOK)
    {
        return;
    }
    RunLobby(false, Join.Code);
}

void CNetplayStartScreen::OnRejoin(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    Netplay::RejoinTicket Ticket;
    NetplayGameFile Game;
    std::vector<uint8_t> Token;
    if (!NetplayLoadRejoinTicket(Ticket) || !Netplay::HexToBytes(Ticket.Token, Token))
    {
        ShowRejoin(false);
        SetStatus("That match can't be rejoined any more (it started over two hours ago, or its game file is gone).");
        return;
    }
    if (!NetplayReadGameFile(Ticket.RomPath, Game) || Game.Header.Crc1 != Ticket.Crc1 || Game.Header.Crc2 != Ticket.Crc2)
    {
        SetStatus("The game file of that match changed or can't be read, so it can't be rejoined.");
        return;
    }
    if (!EnsureControllerSetUp())
    {
        return;
    }
    Netplay::JoinTarget Target = Netplay::ParseJoinText(Ticket.JoinText);
    uint32_t PortSetting = UISettingsLoadDword(Netplay_DirectPort);
    uint16_t Port = PortSetting >= 1024 && PortSetting <= 65535 ? (uint16_t)PortSetting : (uint16_t)Netplay::DirectPortDefault;
    const char * ServerOverride = getenv("PJ64_NETPLAY_SERVER");
    std::string ServerText = ServerOverride != nullptr ? std::string(ServerOverride) : UISettingsLoadStringVal(Netplay_ServerAddress);
    const char * HideOverride = getenv("PJ64_NETPLAY_HIDE");
    bool Hide = UISettingsLoadBool(Netplay_HideAddress) || (HideOverride != nullptr && HideOverride[0] == '1');
    NetAddress Server, Address;
    if (Target.What == Netplay::JoinTarget::ConnectCode ? (ServerText.empty() || !NetParseAddress(ServerText, NetplayMatch::DefaultPort, Server)) : !NetParseAddress(Target.Text, Port, Address))
    {
        SetStatus("Can't rejoin: the way to the host (connect-code server or address) isn't set any more.");
        return;
    }

    // The host lets this player back in once it has given up on the old
    // connection (about 5 seconds after it went quiet): knock until then
    NetplayLog("start: rejoining the match");
    SetStatus("Rejoining your match...");
    EnableWindow(FALSE);
    HCURSOR OldCursor = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    std::shared_ptr<CNetplaySession> Session;
    std::string Problem = "the host did not answer. The match may be over.";
    bool In = false, GiveUp = false;
    DWORD Started = GetTickCount();
    while (!In && !GiveUp && GetTickCount() - Started < 30000)
    {
        Session.reset(new CNetplaySession(CNetplaySession::Role_Joiner));
        Session->Link().SetHideAddress(Hide);
        Session->SetRejoin(Token, Ticket.Crc1, Ticket.Crc2);
        if (!(Target.What == Netplay::JoinTarget::ConnectCode ? Session->Link().JoinWithCode(Server, Target.Text) : Session->Join(Address)))
        {
            Problem = Session->Link().CloseReason();
            break;
        }
        bool Closed = false;
        DWORD TryStarted = GetTickCount();
        while (!In && !Closed && GetTickCount() - TryStarted < 12000)
        {
            CNetplaySession::Event Event;
            while (Session->PollEvent(Event))
            {
                if (Event.Kind == CNetplaySession::Ev_Start && Event.Flag)
                {
                    In = true;
                }
                else if (Event.Kind == CNetplaySession::Ev_Closed)
                {
                    Closed = true;
                    Problem = Event.Text;
                }
            }
            // The window keeps painting while this waits
            MSG Message;
            while (PeekMessage(&Message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&Message);
                DispatchMessage(&Message);
            }
            Sleep(10);
        }
        if (!In)
        {
            // "Still playing" is the host not having noticed the drop yet;
            // anything else (other ROM, match over) will not change
            GiveUp = Closed && Problem.find("only a player who dropped out") == std::string::npos;
            Session->Leave("rejoin attempt ended");
            Session.reset();
            if (!GiveUp)
            {
                Sleep(1500);
            }
        }
    }
    SetCursor(OldCursor);
    EnableWindow(TRUE);
    if (!In)
    {
        NetplayLog("start: rejoin failed: %s", Problem.c_str());
        SetStatus("Could not rejoin: " + Problem);
        return;
    }
    // Same preparation as leaving the lobby for the game: the host's
    // settings this player had taken over, and the boot script switch
    if (!Ticket.Settings.empty())
    {
        NetplayApplySessionSettings(Game, Ticket.Settings);
    }
    Session->SetBootSkip(Game.Game == Netplay::Game_Stadium2 && Game.Header.CountryCode == 'E');
    Ticket.SavedAt = (int64_t)time(nullptr);
    NetplaySaveRejoinTicket(Ticket);
    NetplayLog("start: back in the match as player %d", Session->LocalPort() + 1);
    CNetplaySession::SetActive(Session);
    m_Launch.Play = true;
    m_Launch.IsHost = false;
    m_Launch.RomPath = Game.Path;
    EndDialog(IDOK);
}

void CNetplayStartScreen::OnSettings(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    CNetplaySettingsDlg Settings;
    Settings.DoModal(m_hWnd);
    RefreshPlayingAs();
}

void CNetplayStartScreen::OnSaveLogs(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    // A zip on the Desktop the player can send: netplay logs, what the
    // connect-code server saw, and the netplay settings. No addresses.
    wchar_t Desktop[MAX_PATH] = {0};
    std::string Folder;
    // Test switch: save there instead, without opening Explorer
    const char * TestFolder = getenv("PJ64_NETPLAY_REPORT_DIR");
    if (TestFolder != nullptr && TestFolder[0] != '\0')
    {
        Folder = TestFolder;
    }
    else if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, SHGFP_TYPE_CURRENT, Desktop)))
    {
        Folder = stdstr().FromUTF16(Desktop);
    }
    if (Folder.empty())
    {
        Folder = g_Settings->LoadStringVal(Directory_Log);
    }
    if (Folder.back() != '\\')
    {
        Folder += '\\';
    }
    const char * Override = getenv("PJ64_NETPLAY_SERVER");
    std::string Server = Override != nullptr ? std::string(Override) : UISettingsLoadStringVal(Netplay_ServerAddress);
    std::string Info = stdstr_f("Version %s (%s)\r\nWindows: %s\r\nNickname: %s\r\nInput delay setting: %u\r\nHide my address: %s\r\nDirect port: %u\r\nConnect-code server set: %s\r\n",
                                VER_FILE_VERSION_STR, sizeof(void *) == 8 ? "64-bit" : "32-bit", WindowsVersion().c_str(), NetplayNickname().c_str(),
                                UISettingsLoadDword(Netplay_InputDelay), UISettingsLoadBool(Netplay_HideAddress) ? "on" : "off", UISettingsLoadDword(Netplay_DirectPort),
                                Server.empty() ? "no" : "yes");
    SetStatus("Saving logs (asking the connect-code server for its side too)...");
    HCURSOR OldCursor = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    std::string Error;
    std::string Zip = NetplaySaveBugReport(Folder, Server, Info, Error);
    SetCursor(OldCursor);
    if (Zip.empty())
    {
        SetStatus("Could not save the logs: " + Error);
        return;
    }
    bool OnDesktop = TestFolder == nullptr || TestFolder[0] == '\0';
    SetStatus("Saved " + CPath(Zip).GetNameExtension() + (OnDesktop ? " on your Desktop" : " in " + Folder) + ". Send that file with a note on what went wrong.");
    if (TestFolder != nullptr && TestFolder[0] != '\0')
    {
        return;
    }
    // Show it in Explorer, selected
    std::wstring Args = L"/select,\"" + stdstr(Zip).ToUTF16() + L"\"";
    ShellExecuteW(m_hWnd, L"open", L"explorer.exe", Args.c_str(), nullptr, SW_SHOWNORMAL);
}

void CNetplayStartScreen::OnQuit(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if ((::GetKeyState(VK_ESCAPE) & 0x8000) != 0)
    {
        return; // a stray Esc doesn't close the app; Quit and the X do
    }
    m_Launch = NetplayLaunch();
    EndDialog(IDCANCEL);
}

BOOL CNetplayJoinDlg::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    NetplayTheme::Apply(m_hWnd);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_JOIN_HINT, NetplayTheme::Colour_Warning);
    CEdit(GetDlgItem(IDC_NP_JOIN_CODE)).LimitText(64);
    GetDlgItem(IDC_NP_JOIN_CODE).SetFocus();
    return FALSE;
}

void CNetplayJoinDlg::OnOk(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    std::string Typed = GetCWindowText(GetDlgItem(IDC_NP_JOIN_CODE));
    // A connect code or the host's address
    Netplay::JoinTarget Target = Netplay::ParseJoinText(Typed);
    if (Target.What == Netplay::JoinTarget::Invalid)
    {
        GetDlgItem(IDC_NP_JOIN_HINT).SetWindowText(L"That isn't a code or an address. Codes look like PKMN-4821.");
        GetDlgItem(IDC_NP_JOIN_CODE).SetFocus();
        return;
    }
    NetAddress Address;
    if (Target.What == Netplay::JoinTarget::Address && NetParseAddress(Target.Text, Netplay::DirectPortDefault, Address) &&
        strcmp(NetAddressKind(Address), "home network") == 0)
    {
        // 192.168.x.x and the like only reach PCs in the same home
        int Answer = MessageBox(L"That is a home network address. It only works when you and the host are on the same home network (same Wi-Fi or router).\n\nFrom another home, use the host's connect code instead (like PKMN-4821).\n\nJoin this address anyway?",
                                L"Rollback N64", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (Answer != IDYES)
        {
            GetDlgItem(IDC_NP_JOIN_CODE).SetFocus();
            return;
        }
    }
    Code = Target.Text;
    EndDialog(IDOK);
}

void CNetplayJoinDlg::OnCancel(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    EndDialog(IDCANCEL);
}
