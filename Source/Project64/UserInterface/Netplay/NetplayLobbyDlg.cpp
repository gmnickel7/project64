#include "stdafx.h"

#include "NetplayUI.h"
#include <Project64/Settings/UISettings.h>

enum
{
    StubTimerId = 1,
    StubTimerMs = 250,
};

CNetplayLobbyDlg::CNetplayLobbyDlg(bool IsHost, const NetplayGameFile & Game, const NetplayGameList & Games, const std::string & JoinCode) :
    m_IsHost(IsHost),
    m_Game(Game),
    m_HaveGame(IsHost),
    m_Games(Games),
    m_Code(JoinCode),
    m_InputDelay(Netplay::ClampInputDelay((int)UISettingsLoadDword(Netplay_InputDelay)))
{
    m_State.Role = IsHost ? Netplay::Role_Host : Netplay::Role_Joiner;
}

Netplay::DialogUnits CNetplayLobbyDlg::Units()
{
    CRect Base(0, 0, 4, 8);
    MapDialogRect(&Base);
    Netplay::DialogUnits Units = {Base.Width(), Base.Height()};
    return Units;
}

BOOL CNetplayLobbyDlg::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    m_Tips.Attach(m_hWnd);
    HICON Icon = LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_PJ64_Icon));
    SetIcon(Icon, TRUE);
    SetIcon(Icon, FALSE);

    LOGFONT LogFont = {0};
    CFontHandle(GetFont()).GetLogFont(&LogFont);
    LogFont.lfWeight = FW_BOLD;
    m_BoldFont.CreateFontIndirect(&LogFont);
    GetDlgItem(IDC_NP_LOBBY_TITLE).SetFont(m_BoldFont);
    GetDlgItem(IDC_NP_LOBBY_GAME_LABEL).SetFont(m_BoldFont);
    GetDlgItem(IDC_NP_LOBBY_SAVE_LABEL).SetFont(m_BoldFont);

    CListViewCtrl Saves(GetDlgItem(IDC_NP_LOBBY_SAVE_LIST));
    Saves.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
    Saves.InsertColumn(0, L"Save", LVCFMT_LEFT, 100);
    Saves.InsertColumn(1, L"Size", LVCFMT_LEFT, 60);
    Saves.InsertColumn(2, L"Status", LVCFMT_LEFT, 100);

    CComboBox Delay(GetDlgItem(IDC_NP_LOBBY_DELAY_COMBO));
    for (int i = Netplay::InputDelayMin; i <= Netplay::InputDelayMax; i++)
    {
        Delay.AddString(stdstr_f("%d", i).ToUTF16().c_str());
    }
    Delay.SetCurSel(m_InputDelay - Netplay::InputDelayMin);
    Delay.EnableWindow(m_IsHost);

    for (int p = 0; p < 2; p++)
    {
        CProgressBarCtrl(GetDlgItem(p == 0 ? IDC_NP_P1_PROGRESS : IDC_NP_P2_PROGRESS)).SetRange(0, 100);
    }

    if (m_IsHost)
    {
        // Until the connect-code server exists the code is made up locally
        srand(GetTickCount());
        m_Code = stdstr_f("PKMN-%04d", rand() % 10000);
        m_Local = NetplayLocalCompatInfo(m_Game);
        SetText(IDC_NP_LOBBY_GAME_NAME, m_Game.DisplayName);
        SetText(IDC_NP_LOBBY_ROM_CHECK, "ROM check: waiting for Player 2");
    }
    else
    {
        SetText(IDC_NP_LOBBY_GAME_NAME, "Connecting...");
        SetText(IDC_NP_LOBBY_ROM_CHECK, "");
    }
    GetDlgItem(IDC_NP_LOBBY_CODE).SetWindowText(stdstr(m_Code).ToUTF16().c_str());
    SetBanner("Networking is not built yet: the other player in this lobby is pretend, so the screens can be tried on one PC.");
    FillSaveList("waiting");

    Layout();
    Refresh();
    SetTimer(StubTimerId, StubTimerMs);
    GetDlgItem(m_IsHost ? IDC_NP_LOBBY_COPY : IDC_NP_LOBBY_READY).SetFocus();
    return FALSE;
}

void CNetplayLobbyDlg::OnDestroy()
{
    KillTimer(StubTimerId);
    // The joiner's own settings come back when they leave. If the game is
    // starting they stay until the game closes (main.cpp restores them).
    m_Overrides.Restore(m_Local.Settings);
    if (!m_Result.Play)
    {
        NetplayRestoreSessionSettings();
    }
    SetMsgHandled(FALSE);
}

void CNetplayLobbyDlg::OnGetMinMaxInfo(LPMINMAXINFO Info)
{
    if (m_hWnd == nullptr)
    {
        return;
    }
    Netplay::DialogUnits u = Units();
    CRect Min(0, 0, u.X(Netplay::LobbyMinWidthDlu), u.Y(Netplay::LobbyMinHeightDlu));
    AdjustWindowRectEx(&Min, GetStyle(), FALSE, GetExStyle());
    Info->ptMinTrackSize.x = Min.Width();
    Info->ptMinTrackSize.y = Min.Height();
}

void CNetplayLobbyDlg::OnSize(UINT /*Type*/, CSize /*Size*/)
{
    Layout();
}

static void Place(HWND Dialog, int Id, const Netplay::LayoutRect & r, int ExtraHeight = 0)
{
    ::SetWindowPos(::GetDlgItem(Dialog, Id), nullptr, r.Left, r.Top, r.Width(), r.Height() + ExtraHeight, SWP_NOZORDER | SWP_NOACTIVATE);
}

void CNetplayLobbyDlg::Layout()
{
    if (GetDlgItem(IDC_NP_LOBBY_SAVE_LIST).m_hWnd == nullptr)
    {
        return;
    }
    CRect Client;
    GetClientRect(&Client);
    Netplay::DialogUnits u = Units();
    Netplay::LobbyLayout L = Netplay::ComputeLobbyLayout(Client.Width(), Client.Height(), u);

    Place(m_hWnd, IDC_NP_LOBBY_TITLE, L.Title);
    Place(m_hWnd, IDC_NP_LOBBY_CODE, L.Code);
    Place(m_hWnd, IDC_NP_LOBBY_COPY, L.Copy);
    Place(m_hWnd, IDC_NP_LOBBY_PING, L.Ping);
    Place(m_hWnd, IDC_NP_LOBBY_LEAVE, L.Leave);
    Place(m_hWnd, IDC_NP_LOBBY_BANNER, L.Banner);
    const int Group[2] = {IDC_NP_P1_GROUP, IDC_NP_P2_GROUP}, Name[2] = {IDC_NP_P1_NAME, IDC_NP_P2_NAME}, Pak[2] = {IDC_NP_P1_PAK, IDC_NP_P2_PAK};
    const int Status[2] = {IDC_NP_P1_STATUS, IDC_NP_P2_STATUS}, Progress[2] = {IDC_NP_P1_PROGRESS, IDC_NP_P2_PROGRESS};
    for (int i = 0; i < 2; i++)
    {
        Place(m_hWnd, Group[i], L.Card[i]);
        Place(m_hWnd, Name[i], L.Name[i]);
        Place(m_hWnd, Pak[i], L.Pak[i]);
        Place(m_hWnd, Status[i], L.Status[i]);
        Place(m_hWnd, Progress[i], L.Progress[i]);
    }
    Place(m_hWnd, IDC_NP_LOBBY_GAME_LABEL, L.GameLabel);
    Place(m_hWnd, IDC_NP_LOBBY_GAME_NAME, L.GameName);
    Place(m_hWnd, IDC_NP_LOBBY_ROM_CHECK, L.RomCheck);
    Place(m_hWnd, IDC_NP_LOBBY_SAVE_LABEL, L.SaveLabel);
    Place(m_hWnd, IDC_NP_LOBBY_SAVE_LIST, L.SaveList);
    Place(m_hWnd, IDC_NP_LOBBY_DELAY_LABEL, L.DelayLabel);
    // A combo box's height includes its drop-down list
    Place(m_hWnd, IDC_NP_LOBBY_DELAY_COMBO, L.DelayCombo, u.Y(100));
    Place(m_hWnd, IDC_NP_LOBBY_DELAY_SUFFIX, L.DelaySuffix);
    Place(m_hWnd, IDC_NP_LOBBY_READY, L.Ready);
    Place(m_hWnd, IDC_NP_LOBBY_START, L.Start);

    // Save list columns share its width
    CListViewCtrl Saves(GetDlgItem(IDC_NP_LOBBY_SAVE_LIST));
    CRect ListClient;
    Saves.GetClientRect(&ListClient);
    int Width = ListClient.Width() - ::GetSystemMetrics(SM_CXVSCROLL);
    Saves.SetColumnWidth(0, Width * 45 / 100);
    Saves.SetColumnWidth(1, Width * 15 / 100);
    Saves.SetColumnWidth(2, Width - Width * 45 / 100 - Width * 15 / 100);
    Invalidate();
}

void CNetplayLobbyDlg::SetText(int Id, const std::string & Text)
{
    // Only touch a control when its text really changes: the lobby refreshes
    // several times a second and rewriting text makes it flicker.
    std::map<int, std::string>::iterator Known = m_Texts.find(Id);
    if (Known != m_Texts.end() && Known->second == Text)
    {
        return;
    }
    m_Texts[Id] = Text;
    CWindow Control = GetDlgItem(Id);
    Control.SetWindowText(stdstr(Text).ToUTF16().c_str());
    m_Tips.SetText(Control, Text);
}

void CNetplayLobbyDlg::SetButtonText(int Id, const std::string & Text)
{
    std::map<int, std::string>::iterator Known = m_Texts.find(Id);
    if (Known != m_Texts.end() && Known->second == Text)
    {
        return;
    }
    m_Texts[Id] = Text;
    GetDlgItem(Id).SetWindowText(stdstr(Text).ToUTF16().c_str());
}

void CNetplayLobbyDlg::SetBanner(const std::string & Text)
{
    SetText(IDC_NP_LOBBY_BANNER, Text);
}

void CNetplayLobbyDlg::FillSaveList(const char * Status)
{
    // Pokemon Stadium 2 is expected to use 128 KB FlashRAM (guess,
    // to confirm on a real save). Transfer Paks are off in v1.
    CListViewCtrl Saves(GetDlgItem(IDC_NP_LOBBY_SAVE_LIST));
    Saves.DeleteAllItems();
    int Row = Saves.InsertItem(0, L"FlashRAM (host's cartridge save)");
    Saves.SetItemText(Row, 1, L"128 KB");
    Saves.SetItemText(Row, 2, stdstr(Status).ToUTF16().c_str());
}

void CNetplayLobbyDlg::Refresh()
{
    const Netplay::LobbyState & s = m_State;
    std::string LocalName = NetplayNickname();
    std::string PeerName = s.PeerPresent ? m_Peer.Nickname : "Waiting for player...";
    std::string HostName = m_IsHost ? LocalName : (s.PeerPresent ? m_Peer.Nickname : "Connecting...");
    std::string JoinName = m_IsHost ? PeerName : LocalName;
    SetText(IDC_NP_P1_NAME, HostName);
    SetText(IDC_NP_P2_NAME, JoinName);
    SetText(IDC_NP_P1_PAK, "Pak: none (rentals)");
    SetText(IDC_NP_P2_PAK, "Pak: none (rentals)");

    bool HostReady = m_IsHost ? s.LocalReady : s.PeerReady;
    bool JoinReady = m_IsHost ? s.PeerReady : s.LocalReady;
    std::string HostStatus = s.Starting ? "Status: Syncing saves" : (HostReady ? "Status: Ready" : "Status: Not ready");
    std::string JoinStatus;
    if (!s.PeerPresent)
    {
        JoinStatus = m_IsHost ? "Status: Waiting" : "Status: Connecting";
    }
    else if (s.Blocked)
    {
        JoinStatus = "Status: Can't play (see message above)";
    }
    else if (!m_IsHost && !s.SettingsMatched)
    {
        JoinStatus = "Status: Matching host settings";
    }
    else if (s.Starting)
    {
        JoinStatus = "Status: Syncing saves";
    }
    else
    {
        JoinStatus = JoinReady ? "Status: Ready" : "Status: Not ready";
    }
    SetText(IDC_NP_P1_STATUS, HostStatus);
    SetText(IDC_NP_P2_STATUS, JoinStatus);

    int Progress = s.Starting ? m_SyncPercent : 0;
    CProgressBarCtrl(GetDlgItem(IDC_NP_P1_PROGRESS)).SetPos(s.Starting ? 100 : 0);
    CProgressBarCtrl(GetDlgItem(IDC_NP_P2_PROGRESS)).SetPos(Progress);

    SetText(IDC_NP_LOBBY_PING, s.PeerPresent ? std::string(stdstr_f("Ping %d ms", 30 + (m_StubTicks * 7) % 12)) : std::string("Ping -"));
    SetButtonText(IDC_NP_LOBBY_READY, Netplay::ReadyButtonLabel(s));
    GetDlgItem(IDC_NP_LOBBY_READY).EnableWindow(Netplay::CanToggleReady(s));
    GetDlgItem(IDC_NP_LOBBY_START).EnableWindow(Netplay::CanStartGame(s));
    GetDlgItem(IDC_NP_LOBBY_START).ShowWindow(m_IsHost ? SW_SHOW : SW_HIDE);
    GetDlgItem(IDC_NP_LOBBY_DELAY_COMBO).EnableWindow(m_IsHost && !s.Starting);
    // Never reset the input delay list while it is open: that made the
    // highlighted number jump back and forth under the mouse.
    CComboBox Delay(GetDlgItem(IDC_NP_LOBBY_DELAY_COMBO));
    if (!Delay.GetDroppedState() && Delay.GetCurSel() != m_InputDelay - Netplay::InputDelayMin)
    {
        Delay.SetCurSel(m_InputDelay - Netplay::InputDelayMin);
    }
    SetText(IDC_NP_LOBBY_DELAY_SUFFIX, m_IsHost ? std::string(stdstr_f("frames  (suggested %d)", Netplay::InputDelayDefault)) : std::string("frames  (set by host)"));
}

void CNetplayLobbyDlg::PeerArrived()
{
    m_State.PeerPresent = true;
    if (m_IsHost)
    {
        // Pretend joiner with the same game and settings as the host
        m_Peer = m_Local;
        m_Peer.Nickname = "TestJoiner";
        RunCompatibilityCheck();
        return;
    }

    // Pretend host. The joiner's game is found in their folder by the host's
    // ROM; the stub host plays the Stadium 2 copy this player has.
    if (m_Games.empty())
    {
        m_State.Blocked = true;
        m_State.CompatChecked = true;
        SetText(IDC_NP_LOBBY_GAME_NAME, "Pokemon Stadium 2 (U)");
        SetBanner("You need the host's game file: open it from the start screen with Open game file, then join again.");
        return;
    }
    m_Game = m_Games[0];
    m_HaveGame = true;
    m_Local = NetplayLocalCompatInfo(m_Game);
    m_Peer = m_Local;
    m_Peer.Nickname = "TestHost";
    // Make one setting differ so the "Match host settings?" popup shows
    for (size_t i = 0; i < m_Peer.Settings.size(); i++)
    {
        if (m_Peer.Settings[i].Key == "CounterFactor")
        {
            m_Peer.Settings[i].Value = m_Peer.Settings[i].Value == "1" ? "2" : "1";
        }
    }
    SetText(IDC_NP_LOBBY_GAME_NAME, m_Game.DisplayName);
    RunCompatibilityCheck();
}

void CNetplayLobbyDlg::RunCompatibilityCheck()
{
    const Netplay::CompatInfo & Host = m_IsHost ? m_Local : m_Peer;
    const Netplay::CompatInfo & Joiner = m_IsHost ? m_Peer : m_Local;
    // The host re-checks the joiner's nickname: a changed client could send anything
    if (m_IsHost && !Netplay::IsValidNickname(m_Peer.Nickname))
    {
        m_Peer.Nickname = Netplay::FilterNickname(m_Peer.Nickname);
        if (!Netplay::IsValidNickname(m_Peer.Nickname))
        {
            m_Peer.Nickname = "Player2";
        }
    }
    Netplay::CompatResult Result = Netplay::CheckCompatibility(Host, Joiner);
    m_State.CompatChecked = true;
    m_State.Blocked = !Result.CanPlay();
    if (m_State.Blocked)
    {
        std::string Text = Result.Blockers[0];
        for (size_t i = 1; i < Result.Blockers.size(); i++)
        {
            Text += " " + Result.Blockers[i];
        }
        SetBanner(Text);
        SetText(IDC_NP_LOBBY_ROM_CHECK, "ROM check: does not match");
        Refresh();
        return;
    }
    SetText(IDC_NP_LOBBY_ROM_CHECK, "ROM check: match");

    if (m_IsHost || !Result.NeedsMatchPopup())
    {
        m_State.SettingsMatched = true;
        Refresh();
        return;
    }

    Refresh();
    // Pause the pretend connection while the popup is open
    KillTimer(StubTimerId);
    CNetplayMatchHostDlg Popup(Host.Nickname, Result.Changes);
    if (Popup.DoModal(m_hWnd) != IDOK)
    {
        OnLeave(0, IDC_NP_LOBBY_LEAVE, nullptr);
        return;
    }
    SetTimer(StubTimerId, StubTimerMs);
    // Session only: the joiner's own values come back when they leave the
    // lobby or the game closes.
    NetplayApplySessionSettings(m_Game, m_Peer.Settings);
    m_Overrides.Apply(m_Peer.Settings, m_Local.Settings);
    m_State.SettingsMatched = true;
    Refresh();
}

void CNetplayLobbyDlg::StubTick()
{
    m_StubTicks++;
    Netplay::LobbyState & s = m_State;
    if (!s.PeerPresent && m_StubTicks == (m_IsHost ? 12 : 6))
    {
        PeerArrived();
    }
    else if (m_IsHost && s.PeerPresent && !s.PeerReady && !s.Blocked && m_StubTicks > 20)
    {
        s.PeerReady = true; // Pretend joiner presses Ready
    }
    else if (!m_IsHost && s.PeerPresent && s.SettingsMatched && !s.PeerReady)
    {
        s.PeerReady = true; // Pretend host is ready
    }
    else if (!m_IsHost && s.LocalReady && s.PeerReady && !s.Starting)
    {
        BeginStart(); // Pretend host presses Start
        return;
    }

    if (s.Starting)
    {
        m_SyncPercent += 25;
        FillSaveList(m_SyncPercent >= 100 ? "sent, verified" : "sending...");
        if (m_SyncPercent >= 100)
        {
            KillTimer(StubTimerId);
            m_Result.Play = true;
            m_Result.IsHost = m_IsHost;
            m_Result.RomPath = m_Game.Path;
            EndDialog(IDOK);
            return;
        }
    }
    Refresh();
}

void CNetplayLobbyDlg::OnTimer(UINT_PTR Id)
{
    if (Id == StubTimerId)
    {
        StubTick();
    }
    else
    {
        SetMsgHandled(FALSE);
    }
}

void CNetplayLobbyDlg::BeginStart()
{
    // The host's save is locked from this moment; nothing writes to it
    // during the online session.
    m_State.Starting = true;
    m_SyncPercent = 0;
    FillSaveList("locked, sending...");
    Refresh();
}

void CNetplayLobbyDlg::OnCopy(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (!OpenClipboard())
    {
        return;
    }
    EmptyClipboard();
    std::wstring Code = stdstr(m_Code).ToUTF16();
    HGLOBAL Memory = GlobalAlloc(GMEM_MOVEABLE, (Code.size() + 1) * sizeof(wchar_t));
    if (Memory != nullptr)
    {
        memcpy(GlobalLock(Memory), Code.c_str(), (Code.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(Memory);
        if (SetClipboardData(CF_UNICODETEXT, Memory) == nullptr)
        {
            GlobalFree(Memory);
        }
    }
    CloseClipboard();
}

void CNetplayLobbyDlg::OnLeave(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    m_Result = NetplayLaunch();
    EndDialog(IDCANCEL);
}

void CNetplayLobbyDlg::OnReady(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (!Netplay::CanToggleReady(m_State))
    {
        return;
    }
    m_State.LocalReady = !m_State.LocalReady;
    Refresh();
}

void CNetplayLobbyDlg::OnStart(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (Netplay::CanStartGame(m_State))
    {
        BeginStart();
    }
}

void CNetplayLobbyDlg::OnDelayChange(UINT /*Code*/, int /*Id*/, CWindow Control)
{
    if (!m_IsHost)
    {
        return;
    }
    m_InputDelay = Netplay::ClampInputDelay(CComboBox(Control).GetCurSel() + Netplay::InputDelayMin);
    Refresh();
}
