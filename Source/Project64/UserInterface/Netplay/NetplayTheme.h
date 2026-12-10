#pragma once
// Dark blue look for the netplay windows (start screen, lobby, settings,
// popups). One call per window, NetplayTheme::Apply, from OnInitDialog:
// it colours the window and every control in it, so a new dialog or a new
// lobby layout (more player cards) picks it up without extra code.
//
// What it does to the controls of a themed window:
// - Group boxes become rounded "cards" (drawn by the window, behind the
//   controls inside them). A hidden group box draws no card.
// - Push buttons and check boxes are drawn flat (custom draw). Default
//   buttons and buttons passed to SetPrimary are filled with the accent.
// - Edits, combo boxes, list views, tabs, progress bars and links get
//   dark colours; fonts become Segoe UI at the dialog font's size, so
//   dialog-unit layouts and their text-fit checks stay valid.
// - The title bar is dark where Windows supports it (10 20H1 and later).

#include <windows.h>

namespace NetplayTheme
{
enum Colour
{
    Colour_Background, // window
    Colour_Surface,    // cards, settings pages, selected tab
    Colour_Border,     // card and panel outlines
    Colour_Input,      // edits, combo boxes, lists
    Colour_InputBorder,
    Colour_Text,
    Colour_Muted,  // hints and secondary labels
    Colour_Accent, // primary buttons, focus, checked boxes
    Colour_AccentHot,
    Colour_AccentDown,
    Colour_Button,
    Colour_ButtonHot,
    Colour_ButtonDown,
    Colour_Disabled,     // disabled text
    Colour_DisabledFill, // disabled button fill
    Colour_Warning,
    Colour_Good,
    Colour_Bad,
    Colour_Count
};

enum FontKind
{
    Font_Body,    // Segoe UI, dialog font size
    Font_Bold,    // Segoe UI Semibold, dialog font size
    Font_Heading, // Segoe UI Semibold, 150%
    Font_Title,   // Segoe UI Semibold, 190%
};

// Player colours for cards, by player index (0-3): blue and green for
// players 1 and 2 as in Pokemon Stadium 2, then yellow and red (guess).
COLORREF PlayerColour(int Player);
COLORREF Get(Colour Which);

// Theme a dialog and its controls. Page: a child dialog drawn on a card
// (settings tab pages), filled with the surface colour.
void Apply(HWND Dialog, bool Page = false);

// Fonts owned by the themed dialog (valid until it is destroyed)
HFONT Font(HWND Dialog, FontKind Kind);

// Filled with the accent colour, like a default button
void SetPrimary(HWND Dialog, int ControlId, bool Primary = true);
// Text colour for one static/label (Colour_Count = back to normal text)
void SetTextColour(HWND Dialog, int ControlId, Colour Which);
void SetTextColour(HWND Dialog, int ControlId, COLORREF Rgb);
// Coloured strip and caption for a group box card (e.g. PlayerColour(0))
void SetCardAccent(HWND Dialog, int GroupBoxId, COLORREF Rgb);
// Redraw cards and controls after moving controls outside WM_SIZE
void Repaint(HWND Dialog);
// Colour behind a point of the dialog's client area (card or window)
COLORREF BackgroundAt(HWND Dialog, POINT ClientPoint);
} // namespace NetplayTheme
