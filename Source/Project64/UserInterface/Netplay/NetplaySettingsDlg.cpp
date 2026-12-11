#include "stdafx.h"

#include "NetplayUI.h"
#include <Project64/Settings/UISettings.h>
#include <Project64/UserInterface/WTLControls/GetCWindowText.h>
#include <uxtheme.h>

#pragma comment(lib, "uxtheme.lib")

// "Audio plugin: Name", without saying "plugin" twice when the plugin's own
// name already does ("Project64 audio plugin: Dev-4.0")
static std::string PluginLabel(const char * Label, const std::string & Name)
{
    std::string Lower = Name;
    for (char & c : Lower)
    {
        c = (char)tolower((unsigned char)c);
    }
    return Lower.find("plugin") != std::string::npos ? Name : Label + Name;
}

BOOL CNetplaySettingsDlg::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    NetplayTheme::Apply(m_hWnd);
    CTabCtrl Tabs(GetDlgItem(IDC_NP_SETTINGS_TABS));
    const wchar_t * Names[] = {L"Controls", L"Audio", L"Video", L"Netplay"};
    for (int i = 0; i < 4; i++)
    {
        Tabs.InsertItem(i, Names[i]);
    }

    m_Pages[0] = m_Controls.Create(m_hWnd);
    m_Pages[1] = m_Audio.Create(m_hWnd);
    m_Pages[2] = m_Video.Create(m_hWnd);
    m_Pages[3] = m_Netplay.Create(m_hWnd);

    // Place every page inside the tab's display area
    CRect Area;
    Tabs.GetWindowRect(&Area);
    ScreenToClient(&Area);
    Tabs.AdjustRect(FALSE, &Area);
    for (int i = 0; i < 4; i++)
    {
        NetplayTheme::Apply(m_Pages[i], true);
        ::SetWindowPos(m_Pages[i], Tabs, Area.left, Area.top, Area.Width(), Area.Height(), SWP_NOACTIVATE);
    }

    // Controls
    m_Controls.GetDlgItem(IDC_NP_CONTROLS_PLUGIN).SetWindowText(stdstr(PluginLabel("Controller plugin: ", PluginName(PLUGIN_TYPE_CONTROLLER))).ToUTF16().c_str());

    // Audio
    m_Audio.GetDlgItem(IDC_NP_AUDIO_PLUGIN).SetWindowText(stdstr(PluginLabel("Audio plugin: ", PluginName(PLUGIN_TYPE_AUDIO))).ToUTF16().c_str());

    // Video: the plugin itself is locked so both players match
    std::string VideoText = std::string("Graphics plugin: ") + Netplay::LockedGfxPluginName + ". All players use the same graphics plugin, so it can't be changed here.";
    m_Video.GetDlgItem(IDC_NP_VIDEO_PLUGIN).SetWindowText(stdstr(VideoText).ToUTF16().c_str());
    m_Video.GetDlgItem(IDC_NP_VIDEO_CONFIG).EnableWindow(m_AllowVideoChanges);
    CButton(m_Video.GetDlgItem(IDC_NP_VIDEO_FULLSCREEN)).SetCheck(UISettingsLoadBool(Netplay_FullScreen) ? BST_CHECKED : BST_UNCHECKED);

    // Longer than a resource string may be (256 characters), so set here
    m_Controls.GetDlgItem(IDC_NP_CONTROLS_STEAM_INFO)
        .SetWindowText(L"Steam Controller: if a button maps to a keyboard key (Up arrow, Enter...), Steam is turning the pad into keys. In Steam, use Games > Add a Non-Steam Game to add "
                       L"Project64.exe, start it from Steam and pick a gamepad layout. Or turn off Steam Input for that pad in Steam's controller settings.");

    // Netplay
    CEdit Nick(m_Netplay.GetDlgItem(IDC_NP_NICK_EDIT));
    Nick.LimitText(Netplay::NicknameMaxLength);
    Nick.SetWindowText(stdstr(NetplayNickname()).ToUTF16().c_str());

    CComboBox Delay(m_Netplay.GetDlgItem(IDC_NP_DELAY_COMBO_S));
    for (int i = Netplay::InputDelayMin; i <= Netplay::InputDelayMax; i++)
    {
        Delay.AddString(stdstr_f("%d", i).ToUTF16().c_str());
    }
    Delay.SetCurSel(Netplay::ClampInputDelay((int)UISettingsLoadDword(Netplay_InputDelay)) - Netplay::InputDelayMin);

    m_Netplay.GetDlgItem(IDC_NP_SERVER_EDIT).SetWindowText(stdstr(UISettingsLoadStringVal(Netplay_ServerAddress)).ToUTF16().c_str());
    CEdit Port(m_Netplay.GetDlgItem(IDC_NP_PORT_EDIT));
    Port.LimitText(5);
    Port.SetWindowText(stdstr_f("%u", UISettingsLoadDword(Netplay_DirectPort)).ToUTF16().c_str());
    CButton(m_Netplay.GetDlgItem(IDC_NP_HIDE_IP)).SetCheck(UISettingsLoadBool(Netplay_HideAddress) ? BST_CHECKED : BST_UNCHECKED);

    const int MutedIds[] = {IDC_NP_NICK_HINT, IDC_NP_DELAY_HINT_S, IDC_NP_SERVER_HINT, IDC_NP_HIDE_IP_HINT};
    for (int Id : MutedIds)
    {
        NetplayTheme::SetTextColour(m_Netplay, Id, NetplayTheme::Colour_Muted);
    }
    NetplayTheme::SetTextColour(m_Controls, IDC_NP_CONTROLS_PAK_INFO, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_Controls, IDC_NP_CONTROLS_STEAM_INFO, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_Audio, IDC_NP_AUDIO_INFO, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_Video, IDC_NP_VIDEO_INFO, NetplayTheme::Colour_Muted);
    NetplayTheme::SetTextColour(m_Video, IDC_NP_VIDEO_FULLSCREEN_HINT, NetplayTheme::Colour_Muted);

    ShowPage(0);
    return TRUE;
}

void CNetplaySettingsDlg::OnDestroy()
{
    for (int i = 0; i < 4; i++)
    {
        if (m_Pages[i] != nullptr && ::IsWindow(m_Pages[i]))
        {
            ::DestroyWindow(m_Pages[i]);
        }
        m_Pages[i] = nullptr;
    }
    SetMsgHandled(FALSE);
}

void CNetplaySettingsDlg::ShowPage(int Index)
{
    for (int i = 0; i < 4; i++)
    {
        ::ShowWindow(m_Pages[i], i == Index ? SW_SHOW : SW_HIDE);
    }
}

LRESULT CNetplaySettingsDlg::OnTabChange(LPNMHDR /*Header*/)
{
    ShowPage(CTabCtrl(GetDlgItem(IDC_NP_SETTINGS_TABS)).GetCurSel());
    return 0;
}

std::string CNetplaySettingsDlg::PluginName(PLUGIN_TYPE Type)
{
    CPlugin * Plugin = nullptr;
    if (g_Plugins != nullptr)
    {
        switch (Type)
        {
        case PLUGIN_TYPE_CONTROLLER: Plugin = g_Plugins->Control(); break;
        case PLUGIN_TYPE_AUDIO: Plugin = g_Plugins->Audio(); break;
        case PLUGIN_TYPE_VIDEO: Plugin = g_Plugins->Gfx(); break;
        default: break;
        }
    }
    if (Plugin == nullptr)
    {
        return "(not loaded)";
    }
    return Plugin->PluginName();
}

void CNetplaySettingsDlg::OnConfigController(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    g_Plugins->ConfigPlugin(m_hWnd, PLUGIN_TYPE_CONTROLLER);
    UISettingsSaveBool(Netplay_ControllerSetUp, true);
}

void CNetplaySettingsDlg::OnConfigAudio(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    g_Plugins->ConfigPlugin(m_hWnd, PLUGIN_TYPE_AUDIO);
}

void CNetplaySettingsDlg::OnConfigVideo(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    if (m_AllowVideoChanges)
    {
        g_Plugins->ConfigPlugin(m_hWnd, PLUGIN_TYPE_VIDEO);
    }
}

void CNetplaySettingsDlg::OnNicknameChange(UINT /*Code*/, int /*Id*/, CWindow Control)
{
    // Reject anything but letters and digits as it is typed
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
        int Removed = (int)(Typed.size() - Filtered.size());
        Edit.SetWindowText(stdstr(Filtered).ToUTF16().c_str());
        int Caret = End - Removed < 0 ? 0 : End - Removed;
        Edit.SetSel(Caret, Caret);
        MessageBeep(MB_OK);
        m_FixingNickname = false;
    }
    m_Netplay.GetDlgItem(IDC_NP_NICK_HINT).SetWindowText(Netplay::IsValidNickname(Filtered) || Filtered.empty() ? L"3 to 16 letters (A-Z) and digits (0-9)." : L"Needs 3 to 16 letters or digits.");
    NetplayTheme::SetTextColour(m_Netplay, IDC_NP_NICK_HINT, Netplay::IsValidNickname(Filtered) || Filtered.empty() ? NetplayTheme::Colour_Muted : NetplayTheme::Colour_Warning);
}

void CNetplaySettingsDlg::OnOk(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    std::string Nickname = Netplay::FilterNickname(GetCWindowText(m_Netplay.GetDlgItem(IDC_NP_NICK_EDIT)));
    if (!Netplay::IsValidNickname(Nickname))
    {
        CTabCtrl(GetDlgItem(IDC_NP_SETTINGS_TABS)).SetCurSel(3);
        ShowPage(3);
        m_Netplay.GetDlgItem(IDC_NP_NICK_EDIT).SetFocus();
        m_Netplay.GetDlgItem(IDC_NP_NICK_HINT).SetWindowText(L"Needs 3 to 16 letters or digits.");
        NetplayTheme::SetTextColour(m_Netplay, IDC_NP_NICK_HINT, NetplayTheme::Colour_Warning);
        return;
    }
    NetplaySetNickname(Nickname);

    int Delay = CComboBox(m_Netplay.GetDlgItem(IDC_NP_DELAY_COMBO_S)).GetCurSel();
    UISettingsSaveDword(Netplay_InputDelay, (uint32_t)Netplay::ClampInputDelay(Delay + Netplay::InputDelayMin));

    UISettingsSaveString(Netplay_ServerAddress, GetCWindowText(m_Netplay.GetDlgItem(IDC_NP_SERVER_EDIT)));
    uint32_t Port = (uint32_t)atoi(GetCWindowText(m_Netplay.GetDlgItem(IDC_NP_PORT_EDIT)).c_str());
    if (Port == 0 || Port > 65535)
    {
        Port = Netplay::DirectPortDefault;
    }
    UISettingsSaveDword(Netplay_DirectPort, Port);
    UISettingsSaveBool(Netplay_HideAddress, CButton(m_Netplay.GetDlgItem(IDC_NP_HIDE_IP)).GetCheck() == BST_CHECKED);
    UISettingsSaveBool(Netplay_FullScreen, CButton(m_Video.GetDlgItem(IDC_NP_VIDEO_FULLSCREEN)).GetCheck() == BST_CHECKED);
    EndDialog(IDOK);
}

void CNetplaySettingsDlg::OnCancel(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    EndDialog(IDCANCEL);
}
