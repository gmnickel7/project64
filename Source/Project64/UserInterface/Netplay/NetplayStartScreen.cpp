#include "stdafx.h"

#include "NetplayUI.h"
#include <Project64/Settings/UISettings.h>
#include <Project64/UserInterface/WTLControls/GetCWindowText.h>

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

static void CreateScaledFont(CFont & Font, HWND Dialog, int Percent, bool Bold)
{
    LOGFONT LogFont = {0};
    CFontHandle(CWindow(Dialog).GetFont()).GetLogFont(&LogFont);
    LogFont.lfHeight = LogFont.lfHeight * Percent / 100;
    LogFont.lfWeight = Bold ? FW_BOLD : FW_NORMAL;
    Font.CreateFontIndirect(&LogFont);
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

BOOL CNetplayStartScreen::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    m_Tips.Attach(m_hWnd);
    CreateScaledFont(m_TitleFont, m_hWnd, 180, true);
    CreateScaledFont(m_BigButtonFont, m_hWnd, 150, true);
    GetDlgItem(IDC_NP_TITLE).SetFont(m_TitleFont);
    GetDlgItem(IDC_NP_HOST).SetFont(m_BigButtonFont);
    GetDlgItem(IDC_NP_JOIN).SetFont(m_BigButtonFont);

    HICON Icon = LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_PJ64_Icon));
    SetIcon(Icon, TRUE);
    SetIcon(Icon, FALSE);

    NetplayApplyLockedGfxPlugin();
    RefreshPlayingAs();
    RescanFolder();

    std::string Auto = NetplayAutoMode();
    if (Auto == "host" || Auto.compare(0, 5, "join:") == 0)
    {
        PostMessage(WM_COMMAND, MAKEWPARAM(Auto == "host" ? IDC_NP_HOST : IDC_NP_JOIN, BN_CLICKED), 0);
    }
    return TRUE;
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
    GetDlgItem(IDC_NP_START_NICK_HINT).SetWindowText(Valid ? L"3 to 16 letters (A-Z) and digits (0-9)." : L"Needs 3 to 16 letters or digits.");
    if (Valid)
    {
        UISettingsSaveString(Netplay_Nickname, Filtered);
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
    UISettingsSaveString(Netplay_Nickname, Nickname);
    return true;
}

void CNetplayStartScreen::SetStatus(const std::string & Text)
{
    GetDlgItem(IDC_NP_START_STATUS).SetWindowText(stdstr(Text).ToUTF16().c_str());
}

void CNetplayStartScreen::ShowReportIssue(const std::string & What)
{
    SetStatus(What + " Please report an issue at <a href=\"" + Netplay::ReportIssueUrl + "\">github.com/gmnickel7/project64/issues</a>.");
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
        SetStatus("Choose your games folder, or open a game file, to pick Pokemon Stadium 2.");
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
        SetStatus(m_FolderGames.empty() ? "No Pokemon Stadium 2 game was found in your games folder." : "");
    }
    FillGameList();
}

void CNetplayStartScreen::FillGameList()
{
    CComboBox Combo(GetDlgItem(IDC_NP_GAME_COMBO));
    Combo.ResetContent();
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
        if (!m_HasSingleFile && _stricmp(m_FolderGames[i].Path.c_str(), LastGame.c_str()) == 0)
        {
            Select = Index;
        }
    }
    Combo.SetCurSel(Combo.GetCount() > 0 ? Select : -1);
    Combo.EnableWindow(Combo.GetCount() > 0);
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

    // The file itself is not remembered, only the folder it came from
    UISettingsSaveString(Netplay_LastFileDir, Netplay::FolderOfFile(Chosen));
    NetplayGameFile Game;
    if (!NetplayReadGameFile(Chosen, Game))
    {
        SetStatus("That file is not an N64 game Project64 can read.");
        return;
    }
    if (!Netplay::IsNetplayGame(Game.Game))
    {
        SetStatus("That game is " + Game.DisplayName + ". Netplay supports Pokemon Stadium 2 for now.");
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
        if (Selected != &m_SingleFile)
        {
            UISettingsSaveString(Netplay_LastGameFile, Game.Path);
        }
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
    ShowWindow(SW_SHOW);
    SetForegroundWindow(m_hWnd);
}

void CNetplayStartScreen::OnHost(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (!SaveNickname())
    {
        return;
    }
    if (SelectedGame() == nullptr)
    {
        SetStatus("Pick Pokemon Stadium 2 first: choose your games folder or open a game file.");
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

void CNetplayStartScreen::OnSettings(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    CNetplaySettingsDlg Settings;
    Settings.DoModal(m_hWnd);
    RefreshPlayingAs();
}

void CNetplayStartScreen::OnQuit(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    m_Launch = NetplayLaunch();
    EndDialog(IDCANCEL);
}

BOOL CNetplayJoinDlg::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    CEdit(GetDlgItem(IDC_NP_JOIN_CODE)).LimitText(64);
    GetDlgItem(IDC_NP_JOIN_CODE).SetFocus();
    return FALSE;
}

void CNetplayJoinDlg::OnOk(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    std::string Typed = GetCWindowText(GetDlgItem(IDC_NP_JOIN_CODE));
    // An address now; connect codes once the matchmaking server exists
    Netplay::JoinTarget Target = Netplay::ParseJoinText(Typed);
    if (Target.What == Netplay::JoinTarget::Invalid)
    {
        GetDlgItem(IDC_NP_JOIN_HINT).SetWindowText(L"That isn't an address, like 192.168.1.20:51064.");
        GetDlgItem(IDC_NP_JOIN_CODE).SetFocus();
        return;
    }
    Code = Target.Text;
    EndDialog(IDOK);
}

void CNetplayJoinDlg::OnCancel(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    EndDialog(IDCANCEL);
}
