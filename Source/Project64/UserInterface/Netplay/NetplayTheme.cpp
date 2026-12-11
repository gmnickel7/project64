#include "stdafx.h"

#include "NetplayTheme.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <map>
#include <set>
#include <string>
#include <uxtheme.h>

#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")

namespace
{
const UINT_PTR SubclassId = 0x4E505448; // "NPTH"

const COLORREF Palette[NetplayTheme::Colour_Count] = {
    RGB(15, 20, 34),    // Background  #0F1422
    RGB(24, 32, 52),    // Surface     #182034
    RGB(41, 53, 82),    // Border      #293552
    RGB(10, 15, 27),    // Input       #0A0F1B
    RGB(55, 70, 104),   // InputBorder #374668
    RGB(230, 235, 245), // Text        #E6EBF5
    RGB(139, 152, 179), // Muted       #8B98B3
    RGB(59, 130, 246),  // Accent      #3B82F6
    RGB(96, 155, 255),  // AccentHot   #609BFF
    RGB(37, 99, 235),   // AccentDown  #2563EB
    RGB(36, 48, 76),    // Button      #24304C
    RGB(47, 62, 96),    // ButtonHot   #2F3E60
    RGB(29, 39, 62),    // ButtonDown  #1D273E
    RGB(110, 122, 150), // Disabled    #6E7A96
    RGB(26, 33, 50),    // DisabledFill #1A2132
    RGB(251, 191, 36),  // Warning     #FBBF24
    RGB(74, 222, 128),  // Good        #4ADE80
    RGB(248, 113, 113), // Bad         #F87171
};

const COLORREF Players[4] = {
    RGB(59, 130, 246), // blue (Player 1, as in Pokemon Stadium 2)
    RGB(34, 197, 94),  // green (Player 2, as in Pokemon Stadium 2)
    RGB(234, 179, 8),  // yellow (Player 3, guess)
    RGB(239, 68, 68),  // red (Player 4, guess)
};

struct DialogState
{
    bool Page = false;
    HFONT Fonts[4] = {};
    std::set<int> Primary;
    std::map<int, COLORREF> TextColours;
    std::map<int, COLORREF> CardAccents;
};

HBRUSH SolidBrush(COLORREF Colour)
{
    // A handful of colours for the life of the program; never freed
    static std::map<COLORREF, HBRUSH> Brushes;
    std::map<COLORREF, HBRUSH>::iterator Found = Brushes.find(Colour);
    if (Found != Brushes.end())
    {
        return Found->second;
    }
    HBRUSH Brush = ::CreateSolidBrush(Colour);
    Brushes[Colour] = Brush;
    return Brush;
}

bool IsClass(HWND Window, const wchar_t * Name)
{
    wchar_t Class[64] = {0};
    ::GetClassNameW(Window, Class, 64);
    return _wcsicmp(Class, Name) == 0;
}

bool IsGroupBox(HWND Window)
{
    return IsClass(Window, L"Button") && (::GetWindowLongW(Window, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX;
}

DialogState * StateOf(HWND Dialog);

// Dialog units to pixels (the layouts are in dialog units, so this keeps
// borders and corners in step with the font and DPI)
int DluX(HWND Dialog, int X)
{
    RECT r = {0, 0, X, 0};
    ::MapDialogRect(Dialog, &r);
    return r.right;
}

int DluY(HWND Dialog, int Y)
{
    RECT r = {0, 0, 0, Y};
    ::MapDialogRect(Dialog, &r);
    return r.bottom;
}

RECT ChildRect(HWND Dialog, HWND Child)
{
    RECT r;
    ::GetWindowRect(Child, &r);
    ::MapWindowPoints(nullptr, Dialog, (POINT *)&r, 2);
    return r;
}

std::wstring WindowText(HWND Window)
{
    int Length = ::GetWindowTextLengthW(Window);
    std::wstring Text(Length + 1, L'\0');
    ::GetWindowTextW(Window, &Text[0], Length + 1);
    Text.resize(Length);
    return Text;
}

void FillRounded(HDC dc, const RECT & r, int Radius, COLORREF Fill, COLORREF Edge)
{
    HPEN Pen = ::CreatePen(PS_SOLID, 1, Edge);
    HGDIOBJ OldPen = ::SelectObject(dc, Pen);
    HGDIOBJ OldBrush = ::SelectObject(dc, SolidBrush(Fill));
    ::RoundRect(dc, r.left, r.top, r.right, r.bottom, Radius, Radius);
    ::SelectObject(dc, OldBrush);
    ::SelectObject(dc, OldPen);
    ::DeleteObject(Pen);
}

void OutlineRounded(HDC dc, const RECT & r, int Radius, COLORREF Edge)
{
    HPEN Pen = ::CreatePen(PS_SOLID, 1, Edge);
    HGDIOBJ OldPen = ::SelectObject(dc, Pen);
    HGDIOBJ OldBrush = ::SelectObject(dc, ::GetStockObject(NULL_BRUSH));
    ::RoundRect(dc, r.left, r.top, r.right, r.bottom, Radius, Radius);
    ::SelectObject(dc, OldBrush);
    ::SelectObject(dc, OldPen);
    ::DeleteObject(Pen);
}

void DrawTextIn(HDC dc, const std::wstring & Text, RECT r, HFONT Font, COLORREF Colour, UINT Format)
{
    HGDIOBJ OldFont = ::SelectObject(dc, Font);
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, Colour);
    ::DrawTextW(dc, Text.c_str(), (int)Text.size(), &r, Format);
    ::SelectObject(dc, OldFont);
}

// Corner radius for buttons, inputs and cards
int Radius(HWND Dialog)
{
    return DluY(Dialog, 4);
}

// Cards: every visible group box of the dialog, drawn behind its controls
void PaintBackground(HWND Dialog, HDC dc)
{
    DialogState * State = StateOf(Dialog);
    RECT Client;
    ::GetClientRect(Dialog, &Client);
    ::FillRect(dc, &Client, SolidBrush(NetplayTheme::Get(State != nullptr && State->Page ? NetplayTheme::Colour_Surface : NetplayTheme::Colour_Background)));

    HFONT Caption = NetplayTheme::Font(Dialog, NetplayTheme::Font_Bold);
    for (HWND Child = ::GetWindow(Dialog, GW_CHILD); Child != nullptr; Child = ::GetWindow(Child, GW_HWNDNEXT))
    {
        if (!IsGroupBox(Child) || !::IsWindowVisible(Child))
        {
            continue;
        }
        RECT Card = ChildRect(Dialog, Child);
        int CornerRadius = Radius(Dialog) * 2;
        FillRounded(dc, Card, CornerRadius, NetplayTheme::Get(NetplayTheme::Colour_Surface), NetplayTheme::Get(NetplayTheme::Colour_Border));

        COLORREF CaptionColour = NetplayTheme::Get(NetplayTheme::Colour_Muted);
        int Id = ::GetDlgCtrlID(Child);
        if (State != nullptr && State->CardAccents.count(Id) != 0)
        {
            // Accent strip down the left edge, clipped to the card's corners
            CaptionColour = State->CardAccents[Id];
            HRGN Clip = ::CreateRoundRectRgn(Card.left, Card.top, Card.right + 1, Card.bottom + 1, CornerRadius, CornerRadius);
            ::SelectClipRgn(dc, Clip);
            RECT Strip = {Card.left, Card.top, Card.left + DluX(Dialog, 2), Card.bottom};
            ::FillRect(dc, &Strip, SolidBrush(CaptionColour));
            ::SelectClipRgn(dc, nullptr);
            ::DeleteObject(Clip);
        }
        std::wstring Text = WindowText(Child);
        if (!Text.empty())
        {
            RECT TextBox = {Card.left + DluX(Dialog, 8), Card.top + DluY(Dialog, 2), Card.right - DluX(Dialog, 8), Card.top + DluY(Dialog, 11)};
            DrawTextIn(dc, Text, TextBox, Caption, CaptionColour, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
}

COLORREF BackgroundBehind(HWND Control)
{
    HWND Dialog = ::GetParent(Control);
    RECT r = ChildRect(Dialog, Control);
    POINT Centre = {(r.left + r.right) / 2, (r.top + r.bottom) / 2};
    return NetplayTheme::BackgroundAt(Dialog, Centre);
}

bool IsPrimary(HWND Button)
{
    DialogState * State = StateOf(::GetParent(Button));
    return State != nullptr && State->Primary.count(::GetDlgCtrlID(Button)) != 0;
}

LRESULT DrawPushButton(NMCUSTOMDRAW * Draw)
{
    HWND Button = Draw->hdr.hwndFrom;
    HWND Dialog = ::GetParent(Button);
    HDC dc = Draw->hdc;
    RECT r = Draw->rc;
    bool Disabled = (Draw->uItemState & CDIS_DISABLED) != 0;
    bool Pressed = (Draw->uItemState & CDIS_SELECTED) != 0;
    bool Hot = (Draw->uItemState & CDIS_HOT) != 0;
    bool Primary = IsPrimary(Button);

    ::FillRect(dc, &r, SolidBrush(BackgroundBehind(Button)));
    COLORREF Fill, Edge, Text = NetplayTheme::Get(NetplayTheme::Colour_Text);
    if (Disabled)
    {
        Fill = NetplayTheme::Get(NetplayTheme::Colour_DisabledFill);
        Edge = NetplayTheme::Get(NetplayTheme::Colour_Border);
        Text = NetplayTheme::Get(NetplayTheme::Colour_Disabled);
    }
    else if (Primary)
    {
        Fill = NetplayTheme::Get(Pressed ? NetplayTheme::Colour_AccentDown : Hot ? NetplayTheme::Colour_AccentHot
                                                                                 : NetplayTheme::Colour_Accent);
        Edge = Fill;
        Text = RGB(255, 255, 255);
    }
    else
    {
        Fill = NetplayTheme::Get(Pressed ? NetplayTheme::Colour_ButtonDown : Hot ? NetplayTheme::Colour_ButtonHot
                                                                                 : NetplayTheme::Colour_Button);
        Edge = NetplayTheme::Get(Hot ? NetplayTheme::Colour_InputBorder : NetplayTheme::Colour_Border);
    }
    FillRounded(dc, r, Radius(Dialog), Fill, Edge);

    bool Cues = (Draw->uItemState & CDIS_SHOWKEYBOARDCUES) != 0;
    if ((Draw->uItemState & CDIS_FOCUS) != 0 && Cues && !Disabled)
    {
        RECT Ring = r;
        ::InflateRect(&Ring, -2, -2);
        OutlineRounded(dc, Ring, Radius(Dialog), Primary ? RGB(255, 255, 255) : NetplayTheme::Get(NetplayTheme::Colour_AccentHot));
    }
    RECT TextBox = r;
    ::InflateRect(&TextBox, -DluX(Dialog, 2), 0);
    if (Pressed)
    {
        ::OffsetRect(&TextBox, 0, 1);
    }
    HFONT Font = (HFONT)::SendMessageW(Button, WM_GETFONT, 0, 0);
    DrawTextIn(dc, WindowText(Button), TextBox, Font, Text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | (Cues ? 0 : DT_HIDEPREFIX));
    return CDRF_SKIPDEFAULT;
}

LRESULT DrawCheckBox(NMCUSTOMDRAW * Draw, bool Radio)
{
    HWND Button = Draw->hdr.hwndFrom;
    HWND Dialog = ::GetParent(Button);
    HDC dc = Draw->hdc;
    RECT r = Draw->rc;
    bool Disabled = (Draw->uItemState & CDIS_DISABLED) != 0;
    bool Hot = (Draw->uItemState & CDIS_HOT) != 0;
    bool Checked = ::SendMessageW(Button, BM_GETCHECK, 0, 0) == BST_CHECKED;

    ::FillRect(dc, &r, SolidBrush(BackgroundBehind(Button)));
    int Size = DluY(Dialog, 8);
    if (Size > r.bottom - r.top)
    {
        Size = r.bottom - r.top;
    }
    RECT Box = {r.left, r.top + (r.bottom - r.top - Size) / 2, r.left + Size, 0};
    Box.bottom = Box.top + Size;
    COLORREF Fill = NetplayTheme::Get(Checked && !Disabled ? NetplayTheme::Colour_Accent : NetplayTheme::Colour_Input);
    COLORREF Edge = NetplayTheme::Get(Disabled ? NetplayTheme::Colour_Border : Checked ? NetplayTheme::Colour_Accent
                                                                           : Hot       ? NetplayTheme::Colour_AccentHot
                                                                                       : NetplayTheme::Colour_InputBorder);
    FillRounded(dc, Box, Radio ? Size : Size / 3, Fill, Edge);
    if (Checked)
    {
        COLORREF Mark = Disabled ? NetplayTheme::Get(NetplayTheme::Colour_Disabled) : RGB(255, 255, 255);
        if (Radio)
        {
            RECT Dot = Box;
            ::InflateRect(&Dot, -Size / 3, -Size / 3);
            FillRounded(dc, Dot, Size, Mark, Mark);
        }
        else
        {
            int Width = Size / 7 < 2 ? 2 : Size / 7;
            HPEN Pen = ::CreatePen(PS_SOLID, Width, Mark);
            HGDIOBJ OldPen = ::SelectObject(dc, Pen);
            POINT Tick[3] = {
                {Box.left + Size * 22 / 100, Box.top + Size * 52 / 100},
                {Box.left + Size * 42 / 100, Box.top + Size * 72 / 100},
                {Box.left + Size * 78 / 100, Box.top + Size * 30 / 100},
            };
            ::Polyline(dc, Tick, 3);
            ::SelectObject(dc, OldPen);
            ::DeleteObject(Pen);
        }
    }
    bool Cues = (Draw->uItemState & CDIS_SHOWKEYBOARDCUES) != 0;
    if ((Draw->uItemState & CDIS_FOCUS) != 0 && Cues)
    {
        RECT Ring = Box;
        ::InflateRect(&Ring, 2, 2);
        OutlineRounded(dc, Ring, Radio ? Size : Size / 2, NetplayTheme::Get(NetplayTheme::Colour_AccentHot));
    }
    RECT TextBox = {Box.right + Size / 2 + 2, r.top, r.right, r.bottom};
    HFONT Font = (HFONT)::SendMessageW(Button, WM_GETFONT, 0, 0);
    DrawTextIn(dc, WindowText(Button), TextBox, Font, NetplayTheme::Get(Disabled ? NetplayTheme::Colour_Disabled : NetplayTheme::Colour_Text), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | (Cues ? 0 : DT_HIDEPREFIX));
    return CDRF_SKIPDEFAULT;
}

LRESULT CustomDrawButton(NMCUSTOMDRAW * Draw)
{
    if (Draw->dwDrawStage != CDDS_PREPAINT)
    {
        return CDRF_DODEFAULT;
    }
    switch (::GetWindowLongW(Draw->hdr.hwndFrom, GWL_STYLE) & BS_TYPEMASK)
    {
    case BS_PUSHBUTTON:
    case BS_DEFPUSHBUTTON:
        return DrawPushButton(Draw);
    case BS_CHECKBOX:
    case BS_AUTOCHECKBOX:
    case BS_3STATE:
    case BS_AUTO3STATE:
        return DrawCheckBox(Draw, false);
    case BS_RADIOBUTTON:
    case BS_AUTORADIOBUTTON:
        return DrawCheckBox(Draw, true);
    }
    return CDRF_DODEFAULT;
}

HBRUSH ColourStatic(HWND Dialog, HDC dc, HWND Control)
{
    if (IsClass(Control, L"Edit"))
    {
        // Read-only and disabled edits ask with WM_CTLCOLORSTATIC
        COLORREF Input = NetplayTheme::Get(NetplayTheme::Colour_Input);
        ::SetBkColor(dc, Input);
        ::SetTextColor(dc, NetplayTheme::Get(::IsWindowEnabled(Control) ? NetplayTheme::Colour_Text : NetplayTheme::Colour_Disabled));
        return SolidBrush(Input);
    }
    COLORREF Back = BackgroundBehind(Control);
    COLORREF Text = NetplayTheme::Get(NetplayTheme::Colour_Text);
    DialogState * State = StateOf(Dialog);
    int Id = ::GetDlgCtrlID(Control);
    if (State != nullptr && State->TextColours.count(Id) != 0)
    {
        Text = State->TextColours[Id];
    }
    if (!::IsWindowEnabled(Control))
    {
        Text = NetplayTheme::Get(NetplayTheme::Colour_Disabled);
    }
    ::SetBkColor(dc, Back);
    ::SetTextColor(dc, Text);
    return SolidBrush(Back);
}

void RedrawParentArea(HWND Control)
{
    HWND Dialog = ::GetParent(Control);
    RECT r = ChildRect(Dialog, Control);
    ::RedrawWindow(Dialog, &r, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

LRESULT CALLBACK DialogProc(HWND Window, UINT Msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*Id*/, DWORD_PTR Data)
{
    DialogState * State = (DialogState *)Data;
    switch (Msg)
    {
    case WM_ERASEBKGND:
        PaintBackground(Window, (HDC)wParam);
        return 1;
    case WM_CTLCOLORDLG:
        return (LRESULT)SolidBrush(NetplayTheme::Get(State->Page ? NetplayTheme::Colour_Surface : NetplayTheme::Colour_Background));
    case WM_CTLCOLORSTATIC:
        return (LRESULT)ColourStatic(Window, (HDC)wParam, (HWND)lParam);
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        ::SetBkColor((HDC)wParam, NetplayTheme::Get(NetplayTheme::Colour_Input));
        ::SetTextColor((HDC)wParam, NetplayTheme::Get(NetplayTheme::Colour_Text));
        return (LRESULT)SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Input));
    case WM_CTLCOLORBTN:
        return (LRESULT)SolidBrush(BackgroundBehind((HWND)lParam));
    case WM_NOTIFY:
    {
        NMHDR * Header = (NMHDR *)lParam;
        if (Header->code == NM_CUSTOMDRAW && IsClass(Header->hwndFrom, L"Button"))
        {
            return CustomDrawButton((NMCUSTOMDRAW *)lParam);
        }
        break;
    }
    case WM_COMMAND:
        if (lParam != 0 && IsClass((HWND)lParam, L"ComboBox"))
        {
            // The combo box paints parts of itself outside WM_PAINT
            ::InvalidateRect((HWND)lParam, nullptr, FALSE);
        }
        break;
    case WM_SIZE:
    {
        LRESULT Result = ::DefSubclassProc(Window, Msg, wParam, lParam);
        // Cards follow their group boxes, which a layout may have moved
        ::RedrawWindow(Window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        return Result;
    }
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(Window, DialogProc, SubclassId);
        for (int i = 0; i < 4; i++)
        {
            if (State->Fonts[i] != nullptr)
            {
                ::DeleteObject(State->Fonts[i]);
            }
        }
        delete State;
        break;
    }
    return ::DefSubclassProc(Window, Msg, wParam, lParam);
}

DialogState * StateOf(HWND Dialog)
{
    DWORD_PTR Data = 0;
    if (Dialog == nullptr || !::GetWindowSubclass(Dialog, DialogProc, SubclassId, &Data))
    {
        return nullptr;
    }
    return (DialogState *)Data;
}

// Group boxes draw nothing themselves; the dialog draws them as cards
LRESULT CALLBACK GroupBoxProc(HWND Window, UINT Msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*Id*/, DWORD_PTR /*Data*/)
{
    switch (Msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT Paint;
        ::BeginPaint(Window, &Paint);
        ::EndPaint(Window, &Paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETTEXT:
    case WM_ENABLE:
    case WM_WINDOWPOSCHANGED:
    {
        LRESULT Result = ::DefSubclassProc(Window, Msg, wParam, lParam);
        RedrawParentArea(Window);
        return Result;
    }
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(Window, GroupBoxProc, SubclassId);
        break;
    }
    return ::DefSubclassProc(Window, Msg, wParam, lParam);
}

// Edits, lists and progress bars: let Windows draw the frame (and any
// scroll bars), then recolour the outer border
void PaintFrame(HWND Window)
{
    LONG ExStyle = ::GetWindowLongW(Window, GWL_EXSTYLE);
    LONG Style = ::GetWindowLongW(Window, GWL_STYLE);
    if ((ExStyle & (WS_EX_CLIENTEDGE | WS_EX_STATICEDGE)) == 0 && (Style & WS_BORDER) == 0)
    {
        return;
    }
    HDC dc = ::GetWindowDC(Window);
    RECT r;
    ::GetWindowRect(Window, &r);
    ::OffsetRect(&r, -r.left, -r.top);
    bool Focused = ::GetFocus() == Window && IsClass(Window, L"Edit");
    // Progress bars blend into their card: the track is the border colour
    bool Progress = IsClass(Window, L"msctls_progress32");
    COLORREF Edge = NetplayTheme::Get(!::IsWindowEnabled(Window) || Progress ? NetplayTheme::Colour_Border : Focused ? NetplayTheme::Colour_Accent
                                                                                                                     : NetplayTheme::Colour_InputBorder);
    ::FrameRect(dc, &r, SolidBrush(Edge));
    if ((ExStyle & WS_EX_CLIENTEDGE) != 0)
    {
        ::InflateRect(&r, -1, -1);
        ::FrameRect(dc, &r, SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Input)));
    }
    ::ReleaseDC(Window, dc);
}

LRESULT CALLBACK FrameProc(HWND Window, UINT Msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*Id*/, DWORD_PTR /*Data*/)
{
    switch (Msg)
    {
    case WM_NCPAINT:
    {
        LRESULT Result = ::DefSubclassProc(Window, Msg, wParam, lParam);
        PaintFrame(Window);
        return Result;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    {
        LRESULT Result = ::DefSubclassProc(Window, Msg, wParam, lParam);
        ::RedrawWindow(Window, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
        return Result;
    }
    case WM_NOTIFY:
    {
        // List view header: dark, with muted captions
        NMHDR * Header = (NMHDR *)lParam;
        HWND ListHeader = IsClass(Window, L"SysListView32") ? (HWND)::SendMessageW(Window, LVM_GETHEADER, 0, 0) : nullptr;
        if (Header->code == NM_CUSTOMDRAW && Header->hwndFrom == ListHeader && ListHeader != nullptr)
        {
            NMCUSTOMDRAW * Draw = (NMCUSTOMDRAW *)lParam;
            HBRUSH Surface = SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Surface));
            if (Draw->dwDrawStage == CDDS_PREPAINT || Draw->dwDrawStage == CDDS_POSTPAINT)
            {
                // Fill the space to the right of the last column
                RECT Client;
                ::GetClientRect(ListHeader, &Client);
                int Count = (int)::SendMessageW(ListHeader, HDM_GETITEMCOUNT, 0, 0);
                RECT Last = {0};
                if (Count > 0)
                {
                    ::SendMessageW(ListHeader, HDM_GETITEMRECT, Count - 1, (LPARAM)&Last);
                    Client.left = Last.right;
                }
                ::FillRect(Draw->hdc, &Client, Surface);
                return Draw->dwDrawStage == CDDS_PREPAINT ? (CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT) : CDRF_DODEFAULT;
            }
            if (Draw->dwDrawStage == CDDS_ITEMPREPAINT)
            {
                RECT r = Draw->rc;
                ::FillRect(Draw->hdc, &r, Surface);
                RECT Line = {r.right - 1, r.top + 3, r.right, r.bottom - 3};
                ::FillRect(Draw->hdc, &Line, SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Border)));
                wchar_t Text[128] = {0};
                HDITEMW Item = {0};
                Item.mask = HDI_TEXT;
                Item.pszText = Text;
                Item.cchTextMax = 128;
                ::SendMessageW(ListHeader, HDM_GETITEMW, Draw->dwItemSpec, (LPARAM)&Item);
                ::InflateRect(&r, -6, 0);
                HFONT Font = (HFONT)::SendMessageW(ListHeader, WM_GETFONT, 0, 0);
                DrawTextIn(Draw->hdc, Text, r, Font, NetplayTheme::Get(NetplayTheme::Colour_Muted), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                return CDRF_SKIPDEFAULT;
            }
        }
        break;
    }
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(Window, FrameProc, SubclassId);
        break;
    }
    return ::DefSubclassProc(Window, Msg, wParam, lParam);
}

// Drop-down combo boxes, painted flat with a chevron
LRESULT CALLBACK ComboProc(HWND Window, UINT Msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*Id*/, DWORD_PTR /*Data*/)
{
    switch (Msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT Paint;
        HDC dc = ::BeginPaint(Window, &Paint);
        HWND Dialog = ::GetParent(Window);
        RECT r;
        ::GetClientRect(Window, &r);
        ::FillRect(dc, &r, SolidBrush(BackgroundBehind(Window)));

        bool Enabled = ::IsWindowEnabled(Window) != FALSE;
        bool Active = ::GetFocus() == Window || ::SendMessageW(Window, CB_GETDROPPEDSTATE, 0, 0) != 0;
        COLORREF Edge = NetplayTheme::Get(!Enabled ? NetplayTheme::Colour_Border : Active ? NetplayTheme::Colour_Accent
                                                                                          : NetplayTheme::Colour_InputBorder);
        FillRounded(dc, r, Radius(Dialog), NetplayTheme::Get(Enabled ? NetplayTheme::Colour_Input : NetplayTheme::Colour_DisabledFill), Edge);

        int Arrow = r.bottom - r.top;
        int Selected = (int)::SendMessageW(Window, CB_GETCURSEL, 0, 0);
        if (Selected >= 0)
        {
            int Length = (int)::SendMessageW(Window, CB_GETLBTEXTLEN, Selected, 0);
            if (Length > 0)
            {
                std::wstring Text(Length + 1, L'\0');
                ::SendMessageW(Window, CB_GETLBTEXT, Selected, (LPARAM)&Text[0]);
                Text.resize(Length);
                RECT TextBox = {r.left + DluX(Dialog, 3), r.top, r.right - Arrow, r.bottom};
                HFONT Font = (HFONT)::SendMessageW(Window, WM_GETFONT, 0, 0);
                DrawTextIn(dc, Text, TextBox, Font, NetplayTheme::Get(Enabled ? NetplayTheme::Colour_Text : NetplayTheme::Colour_Disabled), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }
        }
        // Chevron
        int Cx = r.right - Arrow / 2, Cy = (r.top + r.bottom) / 2, Half = Arrow / 7 < 3 ? 3 : Arrow / 7;
        HPEN Pen = ::CreatePen(PS_SOLID, Half / 2 < 1 ? 1 : Half / 2, NetplayTheme::Get(Enabled ? NetplayTheme::Colour_Muted : NetplayTheme::Colour_Disabled));
        HGDIOBJ OldPen = ::SelectObject(dc, Pen);
        POINT Chevron[3] = {{Cx - Half, Cy - Half / 2}, {Cx, Cy + Half / 2}, {Cx + Half, Cy - Half / 2}};
        ::Polyline(dc, Chevron, 3);
        ::SelectObject(dc, OldPen);
        ::DeleteObject(Pen);
        ::EndPaint(Window, &Paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    case WM_KEYDOWN:
    case WM_MOUSEWHEEL:
    case CB_SETCURSEL:
    case CB_RESETCONTENT:
    case CB_SHOWDROPDOWN:
    {
        LRESULT Result = ::DefSubclassProc(Window, Msg, wParam, lParam);
        ::InvalidateRect(Window, nullptr, FALSE);
        return Result;
    }
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(Window, ComboProc, SubclassId);
        break;
    }
    return ::DefSubclassProc(Window, Msg, wParam, lParam);
}

// Tabs: a strip of flat tabs over a card-coloured panel
LRESULT CALLBACK TabProc(HWND Window, UINT Msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*Id*/, DWORD_PTR /*Data*/)
{
    switch (Msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT Paint;
        HDC dc = ::BeginPaint(Window, &Paint);
        RECT Client;
        ::GetClientRect(Window, &Client);
        ::FillRect(dc, &Client, SolidBrush(BackgroundBehind(Window)));

        RECT Panel = Client;
        ::SendMessageW(Window, TCM_ADJUSTRECT, FALSE, (LPARAM)&Panel);
        ::InflateRect(&Panel, 1, 1);
        ::FillRect(dc, &Panel, SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Surface)));
        ::FrameRect(dc, &Panel, SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Border)));

        HFONT Font = (HFONT)::SendMessageW(Window, WM_GETFONT, 0, 0);
        int Selected = (int)::SendMessageW(Window, TCM_GETCURSEL, 0, 0);
        int Count = (int)::SendMessageW(Window, TCM_GETITEMCOUNT, 0, 0);
        for (int i = 0; i < Count; i++)
        {
            RECT Item;
            ::SendMessageW(Window, TCM_GETITEMRECT, i, (LPARAM)&Item);
            wchar_t Text[64] = {0};
            TCITEMW Info = {0};
            Info.mask = TCIF_TEXT;
            Info.pszText = Text;
            Info.cchTextMax = 64;
            ::SendMessageW(Window, TCM_GETITEMW, i, (LPARAM)&Info);
            if (i == Selected)
            {
                RECT Tab = {Item.left, Item.top, Item.right, Panel.top + 1};
                ::FillRect(dc, &Tab, SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Surface)));
                RECT Line = {Item.left, Item.top, Item.right, Item.top + 2};
                ::FillRect(dc, &Line, SolidBrush(NetplayTheme::Get(NetplayTheme::Colour_Accent)));
            }
            DrawTextIn(dc, Text, Item, Font, NetplayTheme::Get(i == Selected ? NetplayTheme::Colour_Text : NetplayTheme::Colour_Muted), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        ::EndPaint(Window, &Paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(Window, TabProc, SubclassId);
        break;
    }
    return ::DefSubclassProc(Window, Msg, wParam, lParam);
}

// Links use the text colour from WM_CTLCOLORSTATIC (underlined), since the
// default link blue is hard to read on dark blue
void RecolourLinks(HWND Link)
{
    for (int i = 0; i < 32; i++)
    {
        LITEM Item = {0};
        Item.mask = LIF_ITEMINDEX | LIF_STATE;
        Item.iLink = i;
        Item.state = LIS_DEFAULTCOLORS;
        Item.stateMask = LIS_DEFAULTCOLORS;
        if (!::SendMessageW(Link, LM_SETITEM, 0, (LPARAM)&Item))
        {
            break;
        }
    }
}

LRESULT CALLBACK LinkProc(HWND Window, UINT Msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*Id*/, DWORD_PTR /*Data*/)
{
    switch (Msg)
    {
    case WM_SETTEXT:
    {
        LRESULT Result = ::DefSubclassProc(Window, Msg, wParam, lParam);
        RecolourLinks(Window);
        return Result;
    }
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(Window, LinkProc, SubclassId);
        break;
    }
    return ::DefSubclassProc(Window, Msg, wParam, lParam);
}

HFONT MakeFont(const LOGFONTW & Base, int Percent, int Weight)
{
    LOGFONTW Font = Base;
    Font.lfHeight = Base.lfHeight * Percent / 100;
    Font.lfWidth = 0;
    Font.lfWeight = Weight;
    Font.lfItalic = FALSE;
    Font.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(Font.lfFaceName, L"Segoe UI");
    return ::CreateFontIndirectW(&Font);
}

void DarkTitleBar(HWND Window)
{
    BOOL Dark = TRUE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (Windows 10 20H1+), 19 before that
    if (FAILED(::DwmSetWindowAttribute(Window, 20, &Dark, sizeof(Dark))))
    {
        ::DwmSetWindowAttribute(Window, 19, &Dark, sizeof(Dark));
    }
    // Windows 11: caption in the window colour (34 border, 35 caption, 36 text)
    COLORREF Caption = NetplayTheme::Get(NetplayTheme::Colour_Background);
    COLORREF Border = NetplayTheme::Get(NetplayTheme::Colour_Border);
    COLORREF Text = NetplayTheme::Get(NetplayTheme::Colour_Text);
    ::DwmSetWindowAttribute(Window, 34, &Border, sizeof(Border));
    ::DwmSetWindowAttribute(Window, 35, &Caption, sizeof(Caption));
    ::DwmSetWindowAttribute(Window, 36, &Text, sizeof(Text));
}
} // namespace

COLORREF NetplayTheme::Get(Colour Which)
{
    return Which >= 0 && Which < Colour_Count ? Palette[Which] : Palette[Colour_Text];
}

COLORREF NetplayTheme::PlayerColour(int Player)
{
    return Players[(Player % 4 + 4) % 4];
}

void NetplayTheme::Apply(HWND Dialog, bool Page)
{
    if (Dialog == nullptr || StateOf(Dialog) != nullptr)
    {
        return;
    }
    DialogState * State = new DialogState;
    State->Page = Page;

    LOGFONTW Base = {0};
    HFONT DialogFont = (HFONT)::SendMessageW(Dialog, WM_GETFONT, 0, 0);
    if (DialogFont == nullptr || ::GetObjectW(DialogFont, sizeof(Base), &Base) == 0)
    {
        ::GetObjectW(::GetStockObject(DEFAULT_GUI_FONT), sizeof(Base), &Base);
    }
    // Same height as the dialog font: Segoe UI is no wider than MS Shell
    // Dlg at that size, so text that fit before still fits.
    State->Fonts[Font_Body] = MakeFont(Base, 100, FW_NORMAL);
    State->Fonts[Font_Bold] = MakeFont(Base, 100, FW_SEMIBOLD);
    State->Fonts[Font_Heading] = MakeFont(Base, 150, FW_SEMIBOLD);
    State->Fonts[Font_Title] = MakeFont(Base, 190, FW_SEMIBOLD);
    ::SetWindowSubclass(Dialog, DialogProc, SubclassId, (DWORD_PTR)State);

    for (HWND Child = ::GetWindow(Dialog, GW_CHILD); Child != nullptr; Child = ::GetWindow(Child, GW_HWNDNEXT))
    {
        // Child dialogs (settings pages) get their own Apply
        wchar_t Class[64] = {0};
        ::GetClassNameW(Child, Class, 64);
        if (wcscmp(Class, L"#32770") == 0)
        {
            continue;
        }
        ::SendMessageW(Child, WM_SETFONT, (WPARAM)State->Fonts[Font_Body], FALSE);
        if (IsClass(Child, L"Button") && (::GetWindowLongW(Child, GWL_STYLE) & BS_TYPEMASK) == BS_DEFPUSHBUTTON)
        {
            // The template's default button stays the accent one; the
            // BS_DEFPUSHBUTTON style itself moves with the focus
            State->Primary.insert(::GetDlgCtrlID(Child));
        }
        if (IsGroupBox(Child))
        {
            ::SetWindowSubclass(Child, GroupBoxProc, SubclassId, 0);
        }
        else if (_wcsicmp(Class, L"Edit") == 0)
        {
            ::SetWindowSubclass(Child, FrameProc, SubclassId, 0);
        }
        else if (_wcsicmp(Class, L"ComboBox") == 0)
        {
            ::SetWindowSubclass(Child, ComboProc, SubclassId, 0);
        }
        else if (_wcsicmp(Class, L"SysListView32") == 0)
        {
            ::SetWindowTheme(Child, L"DarkMode_Explorer", nullptr);
            // Dark filler right of the last column (custom draw covers the rest)
            ::SetWindowTheme((HWND)::SendMessageW(Child, LVM_GETHEADER, 0, 0), L"DarkMode_ItemsView", nullptr);
            ::SendMessageW(Child, LVM_SETBKCOLOR, 0, Get(Colour_Input));
            ::SendMessageW(Child, LVM_SETTEXTBKCOLOR, 0, Get(Colour_Input));
            ::SendMessageW(Child, LVM_SETTEXTCOLOR, 0, Get(Colour_Text));
            ::SetWindowSubclass(Child, FrameProc, SubclassId, 0);
        }
        else if (_wcsicmp(Class, L"SysTabControl32") == 0)
        {
            // The settings pages sit on top of the tab; never paint over them
            ::SetWindowLongW(Child, GWL_STYLE, ::GetWindowLongW(Child, GWL_STYLE) | WS_CLIPSIBLINGS);
            ::SetWindowSubclass(Child, TabProc, SubclassId, 0);
        }
        else if (_wcsicmp(Class, L"msctls_progress32") == 0)
        {
            ::SetWindowTheme(Child, L"", L"");
            ::SendMessageW(Child, PBM_SETBARCOLOR, 0, Get(Colour_Accent));
            ::SendMessageW(Child, PBM_SETBKCOLOR, 0, Get(Colour_Border));
            ::SetWindowSubclass(Child, FrameProc, SubclassId, 0);
        }
        else if (_wcsicmp(Class, L"SysLink") == 0)
        {
            RecolourLinks(Child);
            ::SetWindowSubclass(Child, LinkProc, SubclassId, 0);
        }
    }
    if ((::GetWindowLongW(Dialog, GWL_STYLE) & WS_CHILD) == 0)
    {
        DarkTitleBar(Dialog);
    }
    ::InvalidateRect(Dialog, nullptr, TRUE);
}

HFONT NetplayTheme::Font(HWND Dialog, FontKind Kind)
{
    DialogState * State = StateOf(Dialog);
    if (State == nullptr || Kind < Font_Body || Kind > Font_Title)
    {
        return (HFONT)::SendMessageW(Dialog, WM_GETFONT, 0, 0);
    }
    return State->Fonts[Kind];
}

void NetplayTheme::SetPrimary(HWND Dialog, int ControlId, bool Primary)
{
    DialogState * State = StateOf(Dialog);
    if (State == nullptr)
    {
        return;
    }
    if (Primary)
    {
        State->Primary.insert(ControlId);
    }
    else
    {
        State->Primary.erase(ControlId);
    }
    ::InvalidateRect(::GetDlgItem(Dialog, ControlId), nullptr, TRUE);
}

void NetplayTheme::SetTextColour(HWND Dialog, int ControlId, Colour Which)
{
    DialogState * State = StateOf(Dialog);
    if (State == nullptr)
    {
        return;
    }
    if (Which == Colour_Count)
    {
        State->TextColours.erase(ControlId);
    }
    else
    {
        State->TextColours[ControlId] = Get(Which);
    }
    ::InvalidateRect(::GetDlgItem(Dialog, ControlId), nullptr, TRUE);
}

void NetplayTheme::SetTextColour(HWND Dialog, int ControlId, COLORREF Rgb)
{
    DialogState * State = StateOf(Dialog);
    if (State == nullptr)
    {
        return;
    }
    State->TextColours[ControlId] = Rgb;
    ::InvalidateRect(::GetDlgItem(Dialog, ControlId), nullptr, TRUE);
}

void NetplayTheme::SetCardAccent(HWND Dialog, int GroupBoxId, COLORREF Rgb)
{
    DialogState * State = StateOf(Dialog);
    if (State == nullptr)
    {
        return;
    }
    State->CardAccents[GroupBoxId] = Rgb;
    Repaint(Dialog);
}

void NetplayTheme::Repaint(HWND Dialog)
{
    ::RedrawWindow(Dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

COLORREF NetplayTheme::BackgroundAt(HWND Dialog, POINT ClientPoint)
{
    DialogState * State = StateOf(Dialog);
    if (State == nullptr)
    {
        return ::GetSysColor(COLOR_3DFACE);
    }
    if (State->Page)
    {
        return Get(Colour_Surface);
    }
    for (HWND Child = ::GetWindow(Dialog, GW_CHILD); Child != nullptr; Child = ::GetWindow(Child, GW_HWNDNEXT))
    {
        if (IsGroupBox(Child) && ::IsWindowVisible(Child))
        {
            RECT Card = ChildRect(Dialog, Child);
            if (::PtInRect(&Card, ClientPoint))
            {
                return Get(Colour_Surface);
            }
        }
    }
    return Get(Colour_Background);
}
