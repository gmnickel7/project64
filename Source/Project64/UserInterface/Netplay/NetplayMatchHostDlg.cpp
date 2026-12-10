#include "stdafx.h"

#include "NetplayUI.h"

LRESULT CNetplayPhoto::OnPaint(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL & /*bHandled*/)
{
    CPaintDC dc(m_hWnd);
    CRect Box;
    GetClientRect(&Box);
    dc.FillSolidRect(&Box, NetplayTheme::Get(NetplayTheme::Colour_Background));

    CBitmap Bitmap = (HBITMAP)::LoadImage(ModuleHelper::GetResourceInstance(), MAKEINTRESOURCE(m_ResourceId), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
    if (Bitmap.IsNull())
    {
        return 0;
    }
    BITMAP Info = {0};
    Bitmap.GetBitmap(&Info);
    if (Info.bmWidth <= 0 || Info.bmHeight <= 0 || Box.Width() <= 0 || Box.Height() <= 0)
    {
        return 0;
    }

    // Crop the photo to the box's shape (cover), so it fills the box without
    // being squashed and never spills outside it.
    int SrcW = Info.bmWidth, SrcH = Info.bmHeight;
    if ((int64_t)SrcW * Box.Height() > (int64_t)SrcH * Box.Width())
    {
        SrcW = (int)((int64_t)SrcH * Box.Width() / Box.Height());
    }
    else
    {
        SrcH = (int)((int64_t)SrcW * Box.Height() / Box.Width());
    }
    int SrcX = (Info.bmWidth - SrcW) / 2, SrcY = (Info.bmHeight - SrcH) / 2;

    CDC Memory;
    Memory.CreateCompatibleDC(dc);
    HBITMAP Old = Memory.SelectBitmap(Bitmap);
    dc.SetStretchBltMode(HALFTONE);
    ::SetBrushOrgEx(dc, 0, 0, nullptr);
    dc.StretchBlt(Box.left, Box.top, Box.Width(), Box.Height(), Memory, SrcX, SrcY, SrcW, SrcH, SRCCOPY);
    Memory.SelectBitmap(Old);
    return 0;
}

BOOL CNetplayMatchHostDlg::OnInitDialog(CWindow /*Focus*/, LPARAM /*InitParam*/)
{
    NetplayTheme::Apply(m_hWnd);
    NetplayTheme::SetTextColour(m_hWnd, IDC_NP_MATCH_NOTE, NetplayTheme::Colour_Muted);
    m_Photo.SubclassWindow(GetDlgItem(IDC_NP_MATCH_PHOTO));
    m_Photo.SetBitmap(IDB_NETPLAY_PUPPY);

    std::string Intro = m_HostName + "'s game uses different settings. These will change so your game matches:";
    GetDlgItem(IDC_NP_MATCH_INTRO).SetWindowText(stdstr(Intro).ToUTF16().c_str());

    CListViewCtrl List(GetDlgItem(IDC_NP_MATCH_LIST));
    List.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP | LVS_EX_LABELTIP);
    // Columns share the list's width; long values end in "..." and show in full on hover
    CRect Client;
    List.GetClientRect(&Client);
    int Scroll = ::GetSystemMetrics(SM_CXVSCROLL);
    int Width = Client.Width() - Scroll;
    List.InsertColumn(0, L"Setting", LVCFMT_LEFT, Width * 44 / 100);
    List.InsertColumn(1, L"Yours", LVCFMT_LEFT, Width * 28 / 100);
    List.InsertColumn(2, L"Host", LVCFMT_LEFT, Width - Width * 44 / 100 - Width * 28 / 100);
    for (size_t i = 0; i < m_Changes.size(); i++)
    {
        int Row = List.InsertItem((int)i, stdstr(m_Changes[i].Label).ToUTF16().c_str());
        List.SetItemText(Row, 1, stdstr(m_Changes[i].Yours).ToUTF16().c_str());
        List.SetItemText(Row, 2, stdstr(m_Changes[i].Host).ToUTF16().c_str());
    }
    GetDlgItem(IDC_NP_MATCH_ACCEPT).SetFocus();
    return FALSE;
}

LRESULT CNetplayMatchHostDlg::OnGetInfoTip(LPNMHDR Header)
{
    NMLVGETINFOTIP * Tip = (NMLVGETINFOTIP *)Header;
    if (Tip->iItem < 0 || (size_t)Tip->iItem >= m_Changes.size() || Tip->pszText == nullptr || Tip->cchTextMax <= 0)
    {
        return 0;
    }
    const Netplay::SettingChange & Change = m_Changes[Tip->iItem];
    std::wstring Text = stdstr(Change.Label + ": yours " + Change.Yours + ", host " + Change.Host).ToUTF16();
    wcsncpy(Tip->pszText, Text.c_str(), Tip->cchTextMax - 1);
    Tip->pszText[Tip->cchTextMax - 1] = 0;
    return 0;
}

void CNetplayMatchHostDlg::OnAccept(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    EndDialog(IDOK);
}

void CNetplayMatchHostDlg::OnLeave(UINT /*Code*/, int /*Id*/, CWindow /*Control*/)
{
    EndDialog(IDCANCEL);
}
