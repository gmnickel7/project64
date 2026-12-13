#include "stdafx.h"

#include "NetplayUI.h"
#include <Project64-core/N64System/Netplay/NetplayMatch.h>
#include <Project64/Settings/UISettings.h>
#include <algorithm>
#include <time.h>

enum
{
    NetTimerId = 1,
    NetTimerMs = 50,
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
    NetplayTheme::Apply(m_hWnd);
    m_Tips.Attach(m_hWnd);
    HICON Icon = LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_PJ64_Icon));
    SetIcon(Icon, TRUE);
    SetIcon(Icon, FALSE);
    NetplayMoveOffscreen(m_hWnd);
    NetplayLog("lobby: opened as %s, nickname %s, game %s", m_IsHost ? "host" : "joiner", NetplayNickname().c_str(), m_IsHost ? m_Game.DisplayName.c_str() : "(the host's)");

    HFONT Bold = NetplayTheme::Font(m_hWnd, NetplayTheme::Font_Bold);
    GetDlgItem(IDC_NP_LOBBY_TITLE).SetFont(Bold);
    GetDlgItem(IDC_NP_LOBBY_GAME_LABEL).SetFont(Bold);
    GetDlgItem(IDC_NP_LOBBY_SAVE_LABEL).SetFont(Bold);
    GetDlgItem(IDC_NP_LOBBY_CODE).SetFont(Bold);
    NetplayTheme::SetCardAccent(m_hWnd, IDC_NP_P1_GROUP, NetplayTheme::PlayerColour(0));
    NetplayTheme::SetCardAccent(m_hWnd, IDC_NP_P2_GROUP, NetplayTheme::PlayerColour(1));
    NetplayTheme::SetCardAccent(m_hWnd, IDC_NP_P3_GROUP, NetplayTheme::PlayerColour(2));
    NetplayTheme::SetCardAccent(m_hWnd, IDC_NP_P4_GROUP, NetplayTheme::PlayerColour(3));
    NetplayTheme::SetPrimary(m_hWnd, IDC_NP_LOBBY_START);
    const int MutedIds[] = {IDC_NP_LOBBY_TITLE, IDC_NP_LOBBY_GAME_LABEL, IDC_NP_LOBBY_SAVE_LABEL, IDC_NP_LOBBY_SECURE, IDC_NP_LOBBY_PING,
                            IDC_NP_LOBBY_PICTURE_LABEL, IDC_NP_LOBBY_DELAY_LABEL, IDC_NP_LOBBY_DELAY_SUFFIX, IDC_NP_P1_PAK, IDC_NP_P2_PAK, IDC_NP_P3_PAK, IDC_NP_P4_PAK};
    for (int Id : MutedIds)
    {
        NetplayTheme::SetTextColour(m_hWnd, Id, NetplayTheme::Colour_Muted);
    }
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_LOBBY_BANNER, NetplayTheme::Colour_AccentHot);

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

    // Each player's own choice: it only changes the picture
    CComboBox Picture(GetDlgItem(IDC_NP_LOBBY_PICTURE_COMBO));
    Picture.AddString(L"N64 resolution");
    Picture.AddString(L"Sharp");
    Picture.SetCurSel(UISettingsLoadBool(Netplay_NativeResolution) ? 0 : 1);
    m_Tips.SetText(Picture, "N64 resolution: no thin lines under menu buttons, a bit softer. Sharp: crisper, with thin lines under menu buttons.");

    const int Progress[Netplay::MaxPlayers] = {IDC_NP_P1_PROGRESS, IDC_NP_P2_PROGRESS, IDC_NP_P3_PROGRESS, IDC_NP_P4_PROGRESS};
    for (int p = 0; p < Netplay::MaxPlayers; p++)
    {
        CProgressBarCtrl(GetDlgItem(Progress[p])).SetRange(0, 100);
    }

    if (m_IsHost)
    {
        m_Local = NetplayLocalCompatInfo(m_Game);
        SetText(IDC_NP_LOBBY_GAME_NAME, m_Game.DisplayName);
        SetText(IDC_NP_LOBBY_ROM_CHECK, "ROM check: waiting for players");
    }
    else
    {
        SetText(IDC_NP_LOBBY_GAME_NAME, "Connecting...");
        SetText(IDC_NP_LOBBY_ROM_CHECK, "");
    }
    FillSaveList("sent when the game starts");
    StartNetwork();
    GetDlgItem(IDC_NP_LOBBY_CODE).SetWindowText(stdstr(m_Code).ToUTF16().c_str());

    // Tab goes through what a player uses most first: Ready, Start, the
    // controller and the settings, and Leave comes last
    static const int TabOrder[] = {IDC_NP_LOBBY_READY, IDC_NP_LOBBY_START, IDC_NP_LOBBY_CONTROLLER, IDC_NP_LOBBY_DELAY_COMBO, IDC_NP_LOBBY_PICTURE_COMBO,
                                   IDC_NP_LOBBY_SAVE_LIST, IDC_NP_LOBBY_CODE, IDC_NP_LOBBY_COPY, IDC_NP_LOBBY_LEAVE};
    for (size_t i = 1; i < sizeof(TabOrder) / sizeof(TabOrder[0]); i++)
    {
        GetDlgItem(TabOrder[i]).SetWindowPos(GetDlgItem(TabOrder[i - 1]), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    Layout();
    Refresh();
    SetTimer(NetTimerId, NetTimerMs);
    // (a joiner's Ready is still greyed out here, and focus would fall on the
    // address box and select its text)
    GetDlgItem(m_IsHost ? IDC_NP_LOBBY_COPY : IDC_NP_LOBBY_LEAVE).SetFocus();
    return FALSE;
}

void CNetplayLobbyDlg::OnDestroy()
{
    KillTimer(NetTimerId);
    if (m_Session && !m_Result.Play)
    {
        m_Session->Leave("left the lobby");
    }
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
    // A little room to grow, not more: everything fits at the smallest size,
    // and a much larger window only pulls the controls apart
    Info->ptMaxTrackSize.x = Min.Width() * 5 / 4;
    Info->ptMaxTrackSize.y = Min.Height() * 5 / 4;
}

void CNetplayLobbyDlg::OnSize(UINT /*Type*/, CSize /*Size*/)
{
    Layout();
}

// Sent to a joiner the host removes; the joiner shows it as is
static const char * const RemovedReason = "The host removed you from the lobby.";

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
    Place(m_hWnd, IDC_NP_LOBBY_SECURE, L.Secure);
    Place(m_hWnd, IDC_NP_LOBBY_PING, L.Ping);
    Place(m_hWnd, IDC_NP_LOBBY_LEAVE, L.Leave);
    Place(m_hWnd, IDC_NP_LOBBY_BANNER, L.Banner);
    const int Group[Netplay::MaxPlayers] = {IDC_NP_P1_GROUP, IDC_NP_P2_GROUP, IDC_NP_P3_GROUP, IDC_NP_P4_GROUP};
    const int Name[Netplay::MaxPlayers] = {IDC_NP_P1_NAME, IDC_NP_P2_NAME, IDC_NP_P3_NAME, IDC_NP_P4_NAME};
    const int Pak[Netplay::MaxPlayers] = {IDC_NP_P1_PAK, IDC_NP_P2_PAK, IDC_NP_P3_PAK, IDC_NP_P4_PAK};
    const int Status[Netplay::MaxPlayers] = {IDC_NP_P1_STATUS, IDC_NP_P2_STATUS, IDC_NP_P3_STATUS, IDC_NP_P4_STATUS};
    const int Progress[Netplay::MaxPlayers] = {IDC_NP_P1_PROGRESS, IDC_NP_P2_PROGRESS, IDC_NP_P3_PROGRESS, IDC_NP_P4_PROGRESS};
    for (int i = 0; i < Netplay::MaxPlayers; i++)
    {
        Place(m_hWnd, Group[i], L.Card[i]);
        Place(m_hWnd, Name[i], L.Name[i]);
        Place(m_hWnd, Pak[i], L.Pak[i]);
        Place(m_hWnd, Status[i], L.Status[i]);
        Place(m_hWnd, Progress[i], L.Progress[i]);
    }
    Place(m_hWnd, IDC_NP_LOBBY_GAME_LABEL, L.GameLabel);
    Place(m_hWnd, IDC_NP_LOBBY_GAME_NAME, L.GameName);
    Place(m_hWnd, IDC_NP_LOBBY_PICTURE_LABEL, L.PictureLabel);
    Place(m_hWnd, IDC_NP_LOBBY_PICTURE_COMBO, L.PictureCombo, u.Y(40));
    Place(m_hWnd, IDC_NP_LOBBY_ROM_CHECK, L.RomCheck);
    Place(m_hWnd, IDC_NP_LOBBY_SAVE_LABEL, L.SaveLabel);
    Place(m_hWnd, IDC_NP_LOBBY_SAVE_LIST, L.SaveList);
    Place(m_hWnd, IDC_NP_LOBBY_DELAY_LABEL, L.DelayLabel);
    // A combo box's height includes its drop-down list
    Place(m_hWnd, IDC_NP_LOBBY_DELAY_COMBO, L.DelayCombo, u.Y(100));
    Place(m_hWnd, IDC_NP_LOBBY_DELAY_SUFFIX, L.DelaySuffix);
    if (!m_IsHost)
    {
        // No Start button for a joiner: Ready takes the corner
        int Shift = L.Start.Left - L.Ready.Left;
        L.Controller.Left += Shift;
        L.Controller.Right += Shift;
        L.Ready.Left += Shift;
        L.Ready.Right += Shift;
    }
    Place(m_hWnd, IDC_NP_LOBBY_CONTROLLER, L.Controller);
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
    std::map<int, std::string>::iterator Known = m_Texts.find(IDC_NP_LOBBY_BANNER);
    if (Known == m_Texts.end() || Known->second != Text)
    {
        NetplayLog("lobby says: %s", Text.c_str());
    }
    SetText(IDC_NP_LOBBY_BANNER, Text);
}

void CNetplayLobbyDlg::FillSaveList(const char * Status)
{
    // Pokemon Stadium, Stadium 2 and Minigame Master 64 (built on Stadium 2)
    // are expected to use 128 KB FlashRAM
    // (guess, to confirm on a real save). Transfer Paks are not supported.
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
    // This player's own status line (a joiner's depends on the checks)
    std::string OwnStatus;
    if (m_IsHost)
    {
        OwnStatus = s.Starting ? "Status: Syncing saves" : (s.LocalReady ? "Status: Ready" : "Status: Not ready");
    }
    else if (!s.PeerPresent)
    {
        OwnStatus = "Status: Connecting";
    }
    else if (s.Blocked)
    {
        OwnStatus = "Status: Can't play (see message above)";
    }
    else if (!s.SettingsMatched)
    {
        OwnStatus = "Status: Matching host settings";
    }
    else if (s.Starting)
    {
        OwnStatus = "Status: Syncing saves";
    }
    else
    {
        OwnStatus = s.LocalReady ? "Status: Ready" : "Status: Not ready";
    }

    // One card per player, in player order: host first, then the joiners
    // as they will be numbered when the game starts
    struct CARD
    {
        std::string Name, Status;
        bool Used;
    };
    CARD Cards[Netplay::MaxPlayers];
    for (int i = 0; i < Netplay::MaxPlayers; i++)
    {
        Cards[i].Name = m_IsHost || s.PeerPresent ? "Open: waiting for a player..." : "";
        Cards[i].Status = "";
        Cards[i].Used = false;
    }
    if (m_IsHost)
    {
        Cards[0].Name = LocalName + " (you)";
        Cards[0].Status = OwnStatus;
        Cards[0].Used = true;
        std::vector<int> Slots = m_Session ? m_Session->ConnectedSlots() : std::vector<int>();
        for (size_t i = 0; i < Slots.size() && i + 1 < (size_t)Netplay::MaxPlayers; i++)
        {
            const JOINER & j = m_Joiners[Slots[i]];
            CARD & c = Cards[i + 1];
            c.Used = true;
            c.Name = j.HaveInfo ? j.Info.Nickname : "Connecting...";
            c.Status = !j.State.CompatChecked ? "Status: Checking their game" : (j.State.Blocked ? "Status: Can't play (see message above)" : (s.Starting ? "Status: Syncing saves" : (j.State.Ready ? "Status: Ready" : "Status: Not ready")));
        }
    }
    else if (!m_Roster.empty())
    {
        for (size_t i = 0; i < m_Roster.size() && i < (size_t)Netplay::MaxPlayers; i++)
        {
            const NetplayRosterEntry & e = m_Roster[i];
            CARD & c = Cards[i];
            c.Used = true;
            c.Name = e.You ? LocalName + " (you)" : (e.Nickname.empty() ? std::string("Connecting...") : e.Nickname);
            c.Status = e.You ? OwnStatus : (s.Starting ? "Status: Syncing saves" : (e.Ready ? "Status: Ready" : "Status: Not ready"));
        }
    }
    else
    {
        Cards[0].Used = true;
        Cards[0].Name = s.PeerPresent ? m_Peer.Nickname : "Connecting...";
        Cards[0].Status = s.Starting ? "Status: Syncing saves" : (s.PeerReady ? "Status: Ready" : "Status: Not ready");
        Cards[1].Used = true;
        Cards[1].Name = LocalName + " (you)";
        Cards[1].Status = OwnStatus;
    }
    const int Name[Netplay::MaxPlayers] = {IDC_NP_P1_NAME, IDC_NP_P2_NAME, IDC_NP_P3_NAME, IDC_NP_P4_NAME};
    const int Pak[Netplay::MaxPlayers] = {IDC_NP_P1_PAK, IDC_NP_P2_PAK, IDC_NP_P3_PAK, IDC_NP_P4_PAK};
    const int Status[Netplay::MaxPlayers] = {IDC_NP_P1_STATUS, IDC_NP_P2_STATUS, IDC_NP_P3_STATUS, IDC_NP_P4_STATUS};
    const int Progress[Netplay::MaxPlayers] = {IDC_NP_P1_PROGRESS, IDC_NP_P2_PROGRESS, IDC_NP_P3_PROGRESS, IDC_NP_P4_PROGRESS};
    for (int i = 0; i < Netplay::MaxPlayers; i++)
    {
        bool NameChanged = m_Texts[Name[i]] != Cards[i].Name;
        SetText(Name[i], Cards[i].Name);
        if (NameChanged && m_IsHost && i > 0 && Cards[i].Used)
        {
            m_Tips.SetText(GetDlgItem(Name[i]), Cards[i].Name + " (click the name to remove this player from the lobby)");
        }
        SetText(Pak[i], Cards[i].Used ? "Pak: none (rentals)" : "");
        SetText(Status[i], Cards[i].Status);
        // The save bar shows only while the game is starting
        CProgressBarCtrl(GetDlgItem(Progress[i])).SetPos(s.Starting && Cards[i].Used ? 100 : 0);
        GetDlgItem(Progress[i]).ShowWindow(s.Starting && Cards[i].Used ? SW_SHOWNA : SW_HIDE);
    }

    // Ping: the worst of this player's links. Security code: each link has
    // its own, so the host shows one only while a single player is here.
    double Rtt = 0;
    std::vector<double> JoinerPings;
    std::string Code;
    if (m_Session && s.PeerPresent)
    {
        std::vector<int> Slots = m_IsHost ? m_Session->ConnectedSlots() : std::vector<int>(1, 0);
        for (size_t i = 0; i < Slots.size(); i++)
        {
            CNetplayLink * Link = m_Session->SlotLink(Slots[i]);
            if (Link != nullptr)
            {
                Rtt = (std::max)(Rtt, Link->RttMs());
                JoinerPings.push_back(Link->RttMs());
                Code = Slots.size() == 1 ? Link->SecurityCode() : (Link->SecurityCode().empty() ? Code : std::string("*"));
            }
        }
    }
    // Both ends of a link see the same code; if the codes differ, someone
    // is in between
    SetText(IDC_NP_LOBBY_SECURE, Code.empty() ? std::string() : (Code == "*" ? std::string("Encrypted (a code per player)") : "Encrypted, code " + Code));
    SetText(IDC_NP_LOBBY_PING, Rtt > 0 ? std::string(stdstr_f("Ping %d ms", (int)(Rtt + 0.5))) : std::string());
    // (with its Alt+R shortcut)
    std::string ReadyLabel = Netplay::ReadyButtonLabel(s);
    SetButtonText(IDC_NP_LOBBY_READY, ReadyLabel == "Ready" ? "&Ready" : (ReadyLabel == "Cancel ready" ? "Cancel &ready" : ReadyLabel));
    GetDlgItem(IDC_NP_LOBBY_READY).EnableWindow(Netplay::CanToggleReady(s));
    GetDlgItem(IDC_NP_LOBBY_START).EnableWindow(Netplay::CanStartGame(s));
    GetDlgItem(IDC_NP_LOBBY_START).ShowWindow(m_IsHost ? SW_SHOW : SW_HIDE);
    GetDlgItem(IDC_NP_LOBBY_DELAY_COMBO).EnableWindow(m_IsHost && !s.Starting);
    GetDlgItem(IDC_NP_LOBBY_PICTURE_COMBO).EnableWindow(!s.Starting);
    // Automatic input delay: the host's delay follows the suggestion for the
    // measured pings (fewer rollbacks than a fixed 2 on slower links) until
    // the host picks a value by hand
    const int Suggested = Netplay::SuggestedInputDelay(JoinerPings, Netplay::TuningFor(m_Game.Game));
    const char * AutoOverride = getenv("PJ64_NETPLAY_DELAY_AUTO");
    const bool AutoDelay = m_IsHost && m_DelayAuto && NetplayAutoMode().empty() && !(AutoOverride != nullptr && AutoOverride[0] == '0');
    const int Settled = Netplay::SettleAutoDelay(m_AutoDelay, Suggested, m_InputDelay, (double)GetTickCount64());
    if (AutoDelay && !s.Starting && !JoinerPings.empty() && Settled != m_InputDelay)
    {
        m_InputDelay = Settled;
        NetplayLog("lobby: input delay set to %d from the players' pings", m_InputDelay);
        if (m_Session)
        {
            m_Session->SendInputDelay((uint32_t)m_InputDelay);
        }
    }
    // Never reset the input delay list while it is open: that made the
    // highlighted number jump back and forth under the mouse.
    CComboBox Delay(GetDlgItem(IDC_NP_LOBBY_DELAY_COMBO));
    if (!Delay.GetDroppedState() && Delay.GetCurSel() != m_InputDelay - Netplay::InputDelayMin)
    {
        Delay.SetCurSel(m_InputDelay - Netplay::InputDelayMin);
    }
    SetText(IDC_NP_LOBBY_DELAY_SUFFIX, m_IsHost ? (AutoDelay ? std::string("frames  (auto)") : std::string(stdstr_f("frames  (suggested %d)", Suggested))) : std::string("frames  (set by host)"));
}

static Netplay::CompatInfo FromPeerInfo(const NetplayPeerInfo & Info)
{
    Netplay::CompatInfo Compat;
    Compat.Nickname = Info.Nickname;
    Compat.EmulatorVersion = Info.EmulatorVersion;
    Compat.GfxPlugin = Info.GfxPlugin;
    Compat.RomCrc1 = Info.RomCrc1;
    Compat.RomCrc2 = Info.RomCrc2;
    Compat.RomName = Info.RomName;
    for (size_t i = 0; i < Info.Settings.size(); i++)
    {
        Netplay::SyncedSetting Setting;
        Setting.Key = Info.Settings[i].Key;
        Setting.Label = Info.Settings[i].Label;
        Setting.Value = Info.Settings[i].Value;
        Setting.Raw = Info.Settings[i].Raw;
        Setting.HasRaw = Info.Settings[i].HasRaw;
        Compat.Settings.push_back(Setting);
    }
    return Compat;
}

static NetplayPeerInfo ToPeerInfo(const Netplay::CompatInfo & Compat)
{
    NetplayPeerInfo Info;
    Info.Nickname = Compat.Nickname;
    Info.EmulatorVersion = Compat.EmulatorVersion;
    Info.GfxPlugin = Compat.GfxPlugin;
    Info.RomCrc1 = Compat.RomCrc1;
    Info.RomCrc2 = Compat.RomCrc2;
    Info.RomName = Compat.RomName;
    for (size_t i = 0; i < Compat.Settings.size(); i++)
    {
        NetplaySetting Setting;
        Setting.Key = Compat.Settings[i].Key;
        Setting.Label = Compat.Settings[i].Label;
        Setting.Value = Compat.Settings[i].Value;
        Setting.Raw = Compat.Settings[i].Raw;
        Setting.HasRaw = true;
        Info.Settings.push_back(Setting);
    }
    return Info;
}

static uint16_t DirectPort()
{
    uint32_t Port = UISettingsLoadDword(Netplay_DirectPort);
    return Port >= 1024 && Port <= 65535 ? (uint16_t)Port : (uint16_t)Netplay::DirectPortDefault;
}

// The connect-code server from Settings > Netplay; false when none is set
static bool ServerAddress(NetAddress & Address)
{
    // Test switch: PJ64_NETPLAY_SERVER overrides the setting
    const char * Override = getenv("PJ64_NETPLAY_SERVER");
    std::string Text = Override != nullptr ? std::string(Override) : UISettingsLoadStringVal(Netplay_ServerAddress);
    return !Text.empty() && NetParseAddress(Text, NetplayMatch::DefaultPort, Address);
}

void CNetplayLobbyDlg::StartNetwork()
{
    // The host gets a connect code when a server is set and can always be
    // joined by address too; the joiner's box takes either.
    uint16_t Port = DirectPort();
    NetAddress Server;
    bool HaveServer = ServerAddress(Server);
    // "Hide my IP" (test switch PJ64_NETPLAY_HIDE=1 turns it on too)
    const char * HideOverride = getenv("PJ64_NETPLAY_HIDE");
    bool Hide = UISettingsLoadBool(Netplay_HideAddress) || (HideOverride != nullptr && HideOverride[0] == '1');
    if (m_IsHost)
    {
        m_Session.reset(new CNetplaySession(CNetplaySession::Role_Host));
        // A two-player game (Pokemon Puzzle League) takes one joiner; a
        // second is told the lobby is full
        m_Session->SetMaxJoiners(Netplay::MaxPlayersForGame(m_Game.Game) - 1);
        m_Session->Link().SetHideAddress(Hide);
        m_ServerNote.clear();
        // Reopening after Player 2 left keeps the same code, if the server
        // still has it free
        std::string KeepCode = Netplay::NormalizeConnectCode(m_Code);
        if (!(HaveServer ? m_Session->HostWithCode(Port, Server, KeepCode) : m_Session->Host(Port)))
        {
            m_NetworkFailed = true;
            m_Code = "-";
            SetBanner(stdstr_f("Can't host: port %u is busy or blocked. Pick another Direct port in Settings > Netplay.", Port));
            return;
        }
        std::vector<std::string> Addresses = NetLocalAddresses();
        m_Code = stdstr_f("%s:%u", Addresses.empty() ? "127.0.0.1" : Addresses[0].c_str(), Port);
        m_DirectAddress = m_Code;
        if (HaveServer)
        {
            SetBanner(stdstr_f("Getting a connect code... Players can also join with your address above (on this PC: 127.0.0.1:%u).", Port));
            return;
        }
        SetBanner(stdstr_f("Send the other players your address above. On this same PC use 127.0.0.1:%u. Over the internet, UDP port %u must be forwarded to this PC.", Port, Port));
        return;
    }

    Netplay::JoinTarget Target = Netplay::ParseJoinText(m_Code);
    m_Session.reset(new CNetplaySession(CNetplaySession::Role_Joiner));
    m_Session->Link().SetHideAddress(Hide);
    if (Target.What == Netplay::JoinTarget::ConnectCode)
    {
        if (!HaveServer)
        {
            m_NetworkFailed = true;
            ReturnToStart("Connect codes need a connect-code server in Settings > Netplay. Join with the address in the host's lobby instead.");
            return;
        }
        if (!m_Session->Link().JoinWithCode(Server, Target.Text))
        {
            m_NetworkFailed = true;
            ReturnToStart(m_Session->Link().CloseReason());
            return;
        }
        m_Code = Target.Text;
        SetBanner("Looking up " + m_Code + "...");
        return;
    }
    NetAddress Address;
    if (Target.What != Netplay::JoinTarget::Address || !NetParseAddress(Target.Text, Port, Address))
    {
        m_NetworkFailed = true;
        ReturnToStart("Couldn't find that address. Check it against the host's lobby and join again.");
        return;
    }
    if (!m_Session->Join(Address))
    {
        m_NetworkFailed = true;
        ReturnToStart(m_Session->Link().CloseReason());
        return;
    }
    m_Code = Address.ToString();
    SetBanner("Connecting to " + m_Code + "...");
}

void CNetplayLobbyDlg::SendLocalInfo()
{
    if (m_Session)
    {
        m_Session->SendInfo(ToPeerInfo(m_Local));
    }
}

void CNetplayLobbyDlg::PeerConnected(int Slot)
{
    if (m_IsHost)
    {
        m_Joiners[Slot] = JOINER();
        m_Joiners[Slot].State.Present = true;
        CombineJoiners();
        SetBanner("A player joined. Checking their game and settings...");
        SendLocalInfo();
    }
    else
    {
        m_State.PeerPresent = true;
        SetBanner("Connected. Checking the host's game and settings...");
    }
}

void CNetplayLobbyDlg::CombineJoiners()
{
    Netplay::LobbyJoiner Joiners[Netplay::MaxPlayers - 1];
    for (int Slot = 1; Slot < Netplay::MaxPlayers; Slot++)
    {
        Joiners[Slot - 1] = m_Joiners[Slot].State;
    }
    Netplay::CombineJoiners(Joiners, Netplay::MaxPlayers - 1, m_State);
    bool AllRoms = true, Any = false;
    for (int Slot = 1; Slot < Netplay::MaxPlayers; Slot++)
    {
        if (m_Joiners[Slot].State.Present && m_Joiners[Slot].HaveInfo)
        {
            Any = true;
            AllRoms = AllRoms && m_Joiners[Slot].RomMatches;
        }
    }
    SetText(IDC_NP_LOBBY_ROM_CHECK, !Any ? "ROM check: waiting for players" : (AllRoms ? "ROM check: match" : "ROM check: does not match"));
}

void CNetplayLobbyDlg::JoinerLeft(int Slot, const std::string & Reason)
{
    if (Slot < 1 || Slot >= Netplay::MaxPlayers)
    {
        return;
    }
    std::string Name = m_Joiners[Slot].HaveInfo ? m_Joiners[Slot].Info.Nickname : std::string("A player");
    m_Joiners[Slot] = JOINER();
    CombineJoiners();
    // A full lobby gets a new connect code now, and that banner comes a
    // moment later: it leads with this note so the host still sees who went
    m_LeftNote = Reason.find(RemovedReason) != std::string::npos ? "You removed " + Name + ". " : (Reason.find("left the lobby") != std::string::npos ? Name + " left. " : Name + " is gone (" + Reason + "). ");
    m_LeftNoteAt = ::GetTickCount();
    SetBanner(m_LeftNote + "Their spot is open again.");
}

void CNetplayLobbyDlg::PeerInfoArrived(int Slot, const NetplayPeerInfo & Info)
{
    Netplay::CompatInfo Peer = FromPeerInfo(Info);
    {
        std::string Settings;
        for (size_t i = 0; i < Peer.Settings.size(); i++)
        {
            Settings += (i == 0 ? "" : ", ") + Peer.Settings[i].Key + "=" + Peer.Settings[i].Value;
        }
        std::string Line = stdstr_f("lobby: %s %s, version %s, graphics %s, game %s (%08X-%08X), settings: %s", m_IsHost ? "joiner" : "host", Peer.Nickname.c_str(), Peer.EmulatorVersion.c_str(),
                                    Peer.GfxPlugin.c_str(), Peer.RomName.c_str(), Peer.RomCrc1, Peer.RomCrc2, Settings.c_str());
        // Players send their info again whenever someone joins; log it once
        int Index = Slot >= 0 && Slot < Netplay::MaxPlayers ? Slot : 0;
        if (m_LoggedInfo[Index] != Line)
        {
            m_LoggedInfo[Index] = Line;
            NetplayLog("%s", Line.c_str());
        }
    }
    if (m_IsHost)
    {
        if (Slot >= 1 && Slot < Netplay::MaxPlayers)
        {
            m_Joiners[Slot].Info = Peer;
            m_Joiners[Slot].HaveInfo = true;
            CheckJoiner(Slot);
        }
        return;
    }
    m_Peer = Peer;

    // The joiner plays the host's game: find it among this player's games by
    // the ROM's checksums
    m_HaveGame = false;
    for (size_t i = 0; i < m_Games.size(); i++)
    {
        if (m_Games[i].Header.Crc1 == m_Peer.RomCrc1 && m_Games[i].Header.Crc2 == m_Peer.RomCrc2)
        {
            m_Game = m_Games[i];
            m_HaveGame = true;
            break;
        }
    }
    if (m_HaveGame)
    {
        m_Local = NetplayLocalCompatInfo(m_Game);
        SetText(IDC_NP_LOBBY_GAME_NAME, m_Game.DisplayName);
    }
    else
    {
        // Tell the host too, so both see why the game can't start
        NetplayGameFile None;
        None.Header.Crc1 = 0;
        None.Header.Crc2 = 0;
        None.Header.CountryCode = 0;
        None.Game = Netplay::Game_NotStadium;
        m_Local = NetplayLocalCompatInfo(None);
        m_Local.RomName = "";
        SetText(IDC_NP_LOBBY_GAME_NAME, m_Peer.RomName);
    }
    SendLocalInfo();
    RunCompatibilityCheck();
    if (!m_HaveGame)
    {
        SetBanner("You need the host's game file (" + m_Peer.RomName + "): open it from the start screen with Open game file, then join again.");
    }
}

void CNetplayLobbyDlg::PeerLeft(const std::string & Reason)
{
    bool WasConnected = m_State.PeerPresent;
    m_State = Netplay::LobbyState();
    m_State.Role = m_IsHost ? Netplay::Role_Host : Netplay::Role_Joiner;
    m_Overrides.Restore(m_Local.Settings);
    SetText(IDC_NP_LOBBY_ROM_CHECK, m_IsHost ? "ROM check: waiting for players" : "");
    for (int Slot = 0; Slot < Netplay::MaxPlayers; Slot++)
    {
        m_Joiners[Slot] = JOINER();
    }
    m_Roster.clear();
    m_NetworkFailed = true;
    if (!m_IsHost)
    {
        // Player 2 goes back to the start screen by itself
        if (Reason.find(RemovedReason) != std::string::npos)
        {
            ReturnToStart(RemovedReason);
            return;
        }
        ReturnToStart(WasConnected ? "The host left the lobby (" + Reason + ")" : "Couldn't join: " + Reason);
        return;
    }
    SetBanner("Disconnected: " + Reason + " Leave, then join again.");
}

void CNetplayLobbyDlg::ReturnToStart(const std::string & Message)
{
    if (!m_LeaveMessage.empty())
    {
        return;
    }
    NetplayLog("lobby: back to the start screen: %s", Message.c_str());
    m_LeaveMessage = Message;
    m_Result = NetplayLaunch();
    EndDialog(IDCANCEL);
}

void CNetplayLobbyDlg::OnPlayerNameClick(UINT /*Code*/, int Id, CWindow /*Control*/)
{
    // Host: click a joiner's name to remove them (one who can't play, say
    // with the wrong game, would otherwise block Start until they leave)
    if (!m_IsHost || !m_Session || m_State.Starting || m_PopupOpen)
    {
        return;
    }
    const int Name[Netplay::MaxPlayers] = {IDC_NP_P1_NAME, IDC_NP_P2_NAME, IDC_NP_P3_NAME, IDC_NP_P4_NAME};
    int Card = 0;
    while (Card < Netplay::MaxPlayers && Name[Card] != Id)
    {
        Card++;
    }
    std::vector<int> Slots = m_Session->ConnectedSlots();
    if (Card < 1 || Card >= Netplay::MaxPlayers || (size_t)Card > Slots.size())
    {
        return;
    }
    int Slot = Slots[Card - 1];
    const JOINER & j = m_Joiners[Slot];
    std::string Who = j.HaveInfo && !j.Info.Nickname.empty() ? j.Info.Nickname : std::string("this player");
    m_PopupOpen = true;
    int Answer = MessageBox(stdstr("Remove " + Who + " from the lobby?\n\nThey go back to their start screen and can join again.").ToUTF16().c_str(), L"Rollback N64",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
    m_PopupOpen = false;
    // The lobby may have changed while the question was open
    if (Answer != IDYES || m_State.Starting || !m_Session)
    {
        return;
    }
    Slots = m_Session->ConnectedSlots();
    if (std::find(Slots.begin(), Slots.end(), Slot) == Slots.end())
    {
        return;
    }
    NetplayLog("lobby: host removed the player in slot %d", Slot);
    m_Session->Kick(Slot, RemovedReason);
}

void CNetplayLobbyDlg::OnController(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    // Lobby events wait while the controller window is open (the link stays up)
    m_PopupOpen = true;
    g_Plugins->ConfigPlugin(m_hWnd, PLUGIN_TYPE_CONTROLLER);
    m_PopupOpen = false;
    UISettingsSaveBool(Netplay_ControllerSetUp, true);
    NetplayLog("lobby: controller setup opened");
}

void CNetplayLobbyDlg::ShowConnectCode()
{
    if (!m_IsHost || !m_Session || m_NetworkFailed)
    {
        return;
    }
    // The code keeps working until the lobby is full (then it is empty and
    // the last one stays on screen)
    std::string Code = m_Session->Link().ConnectCode();
    if (!Code.empty() && Code != m_Code)
    {
        m_Code = Code;
        GetDlgItem(IDC_NP_LOBBY_CODE).SetWindowText(stdstr(m_Code).ToUTF16().c_str());
        if (!NetplayAutoMode().empty())
        {
            // Unattended test runs start the joiner with this code
            CPath CodeFile(g_Settings->LoadStringVal(Directory_Log).c_str(), "netplay-code.txt");
            if (!CodeFile.DirectoryExists())
            {
                CodeFile.DirectoryCreate();
            }
            FILE * File = fopen(CodeFile, "w");
            if (File != nullptr)
            {
                fprintf(File, "%s\n", m_Code.c_str());
                fclose(File);
            }
        }
        std::string Left = !m_LeftNote.empty() && ::GetTickCount() - m_LeftNoteAt < 5000 ? m_LeftNote : std::string();
        m_LeftNote.clear();
        SetBanner(Left + (Netplay::MaxPlayersForGame(m_Game.Game) == 2 ? "Send the other player the code " : "Send the other players (up to 3) the code ") + m_Code + ". (Someone on your own home network can also use " + m_DirectAddress + ".)");
    }
    std::string Problem = m_Session->Link().ServerProblem();
    if (!Problem.empty() && Problem != m_ServerNote)
    {
        m_ServerNote = Problem;
        SetBanner(Problem + " (" + m_DirectAddress + ")");
    }
}

void CNetplayLobbyDlg::NetTick()
{
    if (!m_Session || m_PopupOpen || m_Result.Play)
    {
        return;
    }
    ShowConnectCode();
    CNetplaySession::Event Event;
    while (!m_PopupOpen && !m_Result.Play && m_Session && m_Session->PollEvent(Event))
    {
        switch (Event.Kind)
        {
        case CNetplaySession::Ev_Connected:
            PeerConnected(Event.Slot);
            break;
        case CNetplaySession::Ev_PeerInfo:
            PeerInfoArrived(Event.Slot, Event.Info);
            if (m_IsHost && m_Session)
            {
                // A player who joined later hasn't heard the input delay yet
                m_Session->SendInputDelay((uint32_t)m_InputDelay);
            }
            break;
        case CNetplaySession::Ev_PeerReady:
            if (m_IsHost && Event.Slot >= 1 && Event.Slot < Netplay::MaxPlayers)
            {
                m_Joiners[Event.Slot].State.Ready = Event.Flag;
                CombineJoiners();
            }
            else if (!m_IsHost)
            {
                m_State.PeerReady = Event.Flag;
            }
            ReadyBanner();
            break;
        case CNetplaySession::Ev_InputDelay:
            m_InputDelay = Netplay::ClampInputDelay((int)Event.Value);
            break;
        case CNetplaySession::Ev_Start:
            if (!m_IsHost && m_HaveGame && !m_State.Blocked && m_State.SettingsMatched)
            {
                m_InputDelay = Netplay::ClampInputDelay((int)Event.Value);
                Launch();
                return;
            }
            m_Session->Leave("this player can't start this game");
            break;
        case CNetplaySession::Ev_Closed:
            if (m_State.PeerPresent || !m_NetworkFailed)
            {
                PeerLeft(Event.Text);
            }
            break;
        case CNetplaySession::Ev_PeerLeft:
            JoinerLeft(Event.Slot, Event.Text);
            break;
        case CNetplaySession::Ev_Roster:
            m_Roster = Event.Roster;
            break;
        }
    }
    if (!NetplayAutoMode().empty() && m_Session && !m_Result.Play)
    {
        // Unattended test run: press Ready, and Start as the host
        if (Netplay::CanToggleReady(m_State) && !m_State.LocalReady)
        {
            OnReady(0, IDC_NP_LOBBY_READY, nullptr);
        }
        // PJ64_NETPLAY_PLAYERS=3 or 4: the host waits for that many players
        if (Netplay::CanStartGame(m_State) && (!m_IsHost || (int)m_Session->ConnectedSlots().size() + 1 >= AutoPlayers()))
        {
            OnStart(0, IDC_NP_LOBBY_START, nullptr);
            return;
        }
    }
    Refresh();
}

int CNetplayLobbyDlg::AutoPlayers()
{
    const char * Players = getenv("PJ64_NETPLAY_PLAYERS");
    int Count = Players != nullptr ? atoi(Players) : 2;
    return Count < 2 ? 2 : (Count > Netplay::MaxPlayers ? (int)Netplay::MaxPlayers : Count);
}

void CNetplayLobbyDlg::CheckJoiner(int Slot)
{
    // The host checks each joiner against itself. A joiner whose settings
    // differ is offered the host's on their own side; only ROM and version
    // problems block.
    JOINER & j = m_Joiners[Slot];
    // A changed client could send anything as a nickname
    if (!Netplay::IsValidNickname(j.Info.Nickname))
    {
        j.Info.Nickname = Netplay::FilterNickname(j.Info.Nickname);
        if (!Netplay::IsValidNickname(j.Info.Nickname))
        {
            j.Info.Nickname = "Player" + std::to_string(Slot + 1);
        }
    }
    Netplay::CompatResult Result = Netplay::CheckCompatibility(m_Local, j.Info);
    j.State.CompatChecked = true;
    j.State.Blocked = !Result.CanPlay();
    j.RomMatches = m_Local.RomCrc1 == j.Info.RomCrc1 && m_Local.RomCrc2 == j.Info.RomCrc2;
    CombineJoiners();
    if (j.State.Blocked)
    {
        std::string Text = j.Info.Nickname + ": " + Result.Blockers[0];
        for (size_t i = 1; i < Result.Blockers.size(); i++)
        {
            Text += " " + Result.Blockers[i];
        }
        SetBanner(Text);
    }
    else
    {
        SetBanner(j.Info.Nickname + " joined. Press Ready, then Start when everyone is ready.");
    }
    Refresh();
}

void CNetplayLobbyDlg::RunCompatibilityCheck()
{
    // Joiner: this player against the host
    const Netplay::CompatInfo & Host = m_Peer;
    const Netplay::CompatInfo & Joiner = m_Local;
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
        if (Joiner.RomCrc1 == 0 && Joiner.RomCrc2 == 0)
        {
            // An older Player 2 build joined with no game picked: every other
            // check is meaningless then
            Text = m_IsHost ? "A player has no game picked. They need to leave, pick a game on their start screen, then join again."
                            : "Pick a game on the start screen first: leave, pick it, then join again.";
        }
        SetBanner(Text);
        bool RomMatches = Host.RomCrc1 == Joiner.RomCrc1 && Host.RomCrc2 == Joiner.RomCrc2;
        SetText(IDC_NP_LOBBY_ROM_CHECK, RomMatches ? "ROM check: match" : "ROM check: does not match");
        Refresh();
        return;
    }
    SetText(IDC_NP_LOBBY_ROM_CHECK, "ROM check: match");
    SetBanner("Ready to play. Press Ready; the host starts the game.");

    if (!Result.NeedsMatchPopup())
    {
        m_State.SettingsMatched = true;
        Refresh();
        return;
    }

    Refresh();
    // Network events wait while the popup is open (the link itself stays up)
    m_PopupOpen = true;
    CNetplayMatchHostDlg Popup(Host.Nickname, Result.Changes);
    INT_PTR Answer = Popup.DoModal(m_hWnd);
    m_PopupOpen = false;
    NetplayLog("lobby: %s the host's settings (%u changes)", Answer == IDOK ? "accepted" : "declined", (unsigned)Result.Changes.size());
    if (Answer != IDOK)
    {
        OnLeave(0, IDC_NP_LOBBY_LEAVE, nullptr);
        return;
    }
    // Session only: the joiner's own values come back when they leave the
    // lobby or the game closes.
    NetplayApplySessionSettings(m_Game, m_Peer.Settings);
    m_Overrides.Apply(m_Peer.Settings, m_Local.Settings);
    m_State.SettingsMatched = true;
    Refresh();
}

void CNetplayLobbyDlg::OnTimer(UINT_PTR Id)
{
    if (Id == NetTimerId)
    {
        NetTick();
    }
    else
    {
        SetMsgHandled(FALSE);
    }
}

void CNetplayLobbyDlg::Launch()
{
    // Both lobbies close and both players load the game. The emulator picks
    // the session up from here (CNetplaySession::Active) when the game boots.
    m_State.Starting = true;
    NetplayLog("lobby: starting the game (input delay %d)", m_InputDelay);
    FillSaveList(m_IsHost ? "sending when the game boots" : "receiving when the game boots");
    Refresh();
    KillTimer(NetTimerId);
    // Pokemon Stadium 2 (US): every player's game presses through the intro
    // to the White City mode menu, fast-forwarded (the ROM check made sure
    // everyone has this same game, so all agree)
    bool BootSkip = m_Game.Game == Netplay::Game_Stadium2 && m_Game.Header.CountryCode == 'E';
    m_Session->SetBootSkip(BootSkip);
    NetplayLog("lobby: boot script to the mode menu %s", BootSkip ? "on" : "off (not Pokemon Stadium 2 US)");
    CNetplaySession::SetActive(m_Session);
    if (!m_IsHost && m_Session->Players() > 2 && m_Session->RejoinToken().size() == (size_t)CNetplaySession::RejoinTokenSize)
    {
        // The way back in after a crash or a lost connection: the start
        // screen offers it for two hours
        Netplay::RejoinTicket Ticket;
        Ticket.Token = Netplay::BytesToHex(m_Session->RejoinToken());
        Ticket.JoinText = m_Code;
        Ticket.RomPath = m_Game.Path;
        Ticket.Crc1 = m_Game.Header.Crc1;
        Ticket.Crc2 = m_Game.Header.Crc2;
        Ticket.SavedAt = (int64_t)time(nullptr);
        if (m_Overrides.Active())
        {
            Ticket.Settings = m_Peer.Settings;
        }
        NetplaySaveRejoinTicket(Ticket);
        NetplayLog("lobby: rejoin ticket saved");
    }
    else
    {
        NetplayForgetRejoinTicket(); // an older match's ticket opens nothing now
    }
    m_Result.Play = true;
    m_Result.IsHost = m_IsHost;
    m_Result.RomPath = m_Game.Path;
    EndDialog(IDOK);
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

void CNetplayLobbyDlg::OnLeave(UINT /*Code*/, int Id, CWindow /*Control*/)
{
    if (Id == IDCANCEL && (::GetKeyState(VK_ESCAPE) & 0x8000) != 0)
    {
        return; // a stray Esc doesn't throw anyone out of the lobby; Leave and the X do
    }
    NetplayLog("lobby: left");
    m_Result = NetplayLaunch();
    EndDialog(IDCANCEL);
}

void CNetplayLobbyDlg::OnReady(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (!Netplay::CanToggleReady(m_State) || !m_Session)
    {
        return;
    }
    m_State.LocalReady = !m_State.LocalReady;
    m_Session->SendReady(m_State.LocalReady);
    ReadyBanner();
    Refresh();
}

void CNetplayLobbyDlg::ReadyBanner()
{
    // What to do next, once everyone here can play
    if (!Netplay::CanToggleReady(m_State))
    {
        return;
    }
    if (m_IsHost)
    {
        SetBanner(Netplay::CanStartGame(m_State) ? "Everyone is ready. Press Start." : (m_State.LocalReady ? "Waiting for the other players to press Ready." : (m_State.PeerReady ? "Everyone else is ready. Press Ready, then Start." : "Press Ready, then Start when everyone is ready.")));
    }
    else
    {
        SetBanner(m_State.LocalReady ? "You are ready. The host starts the game." : "Ready to play. Press Ready; the host starts the game.");
    }
}

void CNetplayLobbyDlg::OnStart(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (Netplay::CanStartGame(m_State) && m_Session)
    {
        // The host's save is locked from this moment: it is read once when the
        // game boots, sent to every joiner, and nothing is written back to it
        m_Session->SendStart((uint32_t)m_InputDelay);
        Launch();
    }
}

void CNetplayLobbyDlg::OnPictureChange(UINT /*Code*/, int /*Id*/, CWindow Control)
{
    UISettingsSaveBool(Netplay_NativeResolution, CComboBox(Control).GetCurSel() == 0);
    NetplayApplyPictureSetting();
}

void CNetplayLobbyDlg::OnDelayChange(UINT /*Code*/, int /*Id*/, CWindow Control)
{
    if (!m_IsHost)
    {
        return;
    }
    m_InputDelay = Netplay::ClampInputDelay(CComboBox(Control).GetCurSel() + Netplay::InputDelayMin);
    m_DelayAuto = false; // picked by hand: stays until the lobby closes
    UISettingsSaveDword(Netplay_InputDelay, (uint32_t)m_InputDelay);
    if (m_Session)
    {
        m_Session->SendInputDelay((uint32_t)m_InputDelay);
    }
    Refresh();
}
