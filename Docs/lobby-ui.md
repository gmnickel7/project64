# Netplay lobby UI (first version)

Code: `Source/Project64/UserInterface/Netplay/`. Spec: the "host lobby and save sync design (v1)" doc.

## What it does
- With no game on the command line, Project64 opens the netplay start screen (Host, Join, Settings) instead of the ROM browser. A game on the command line still starts directly, so the rollback test launchers behave as before.
- Games folder (remembered, scanned each launch for Pokemon Stadium 2; Stadium 1 is off until the app works well, see `Netplay::IsNetplayGame`) or Open game file (file not remembered, its folder is). Missing folder falls back to Documents, then to a "report an issue" link.
- Nickname box on the start screen (A-Z/0-9, 3-16 chars). Settings tabs: Controls, Audio, Video (graphics plugin locked to GLideN64, see `Netplay::LockedGfxPlugin`), Netplay.
- Lobby window laid out by `Netplay::ComputeLobbyLayout`, so controls never overlap at any size or DPI.
- Compatibility check and the "Match host settings?" popup. Accepting writes the host's values into the joiner's settings for that game; the joiner's own values are kept in `[Netplay] Restore Game Settings` and put back when they leave the lobby, when the game closes, or on the next launch after a crash.
- The game window has no menu bar during netplay (keyboard shortcuts still work).

## Stubbed / not done yet
- Networking is real now (see `Docs/netplay.md`), by address only: the host's lobby shows `LAN-IP:port`, the joiner types it. Connect codes are recognised but need the matchmaking server, which doesn't exist yet.
- The save list rows show status text only; the save itself is sent when the game boots, not from the lobby.
- `puppy.bmp` is the CC0 Wikimedia Commons photo "Fawn and white Welsh Corgi puppy" (Pixabay 3389729), cropped to 240x240 by `Tools/make_puppy_bitmap.py`. CC0 needs no attribution; credited here anyway.
- Strings are English only.

## Checks that run without Windows
- `Tests/NetplayModelTest.cpp`: `g++ -std=c++14 -I. ../NetplayModel.cpp NetplayModelTest.cpp && ./a.out`
- `Tests/check_dialog_layout.py`: overlap, containment and text-fit checks on `Netplay.rc2`.
