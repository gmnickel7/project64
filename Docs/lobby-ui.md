# Netplay lobby UI (first version)

Code: `Source/Project64/UserInterface/Netplay/`. Spec: the "host lobby and save sync design (v1)" doc.

## What it does
- With no game on the command line, Project64 opens the netplay start screen (Host, Join, Settings) instead of the ROM browser. A game on the command line still starts directly, so the rollback test launchers behave as before.
- Games folder (remembered, scanned each launch for Pokemon Stadium 2; Stadium 1 is off until the app works well, see `Netplay::IsNetplayGame`) or Open game file (file not remembered, its folder is). Missing folder falls back to Documents, then to a "report an issue" link.
- Settings tabs: Controls, Audio, Video (graphics plugin locked, see `Netplay::LockedGfxPlugin`), Netplay (nickname A-Z/0-9, 3-16 chars, input delay, server address, direct port).
- Lobby window laid out by `Netplay::ComputeLobbyLayout`, so controls never overlap at any size or DPI.
- Compatibility check and the "Match host settings?" popup; joiner's own values come back on leave.

## Stubbed / not done yet
- Networking: the other player is pretend (`CNetplayLobbyDlg::StubTick`). Connect codes are made up locally.
- Host settings are recorded on the joiner but not yet pushed into the emulator (needs a session settings layer in core).
- Save sync rows and progress are cosmetic; no bytes are sent.
- The game window still has Project64's menu bar.
- `puppy.bmp` is a placeholder; run `Tools/make_puppy_bitmap.py corgi.jpg` with the CC0 Commons photo.
- Strings are English only.

## Checks that run without Windows
- `Tests/NetplayModelTest.cpp`: `g++ -std=c++14 -I. ../NetplayModel.cpp NetplayModelTest.cpp && ./a.out`
- `Tests/check_dialog_layout.py`: overlap, containment and text-fit checks on `Netplay.rc2`.
