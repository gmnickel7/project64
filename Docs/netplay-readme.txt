Rollback N64 - play N64 games online with up to 4 players
==========================================================

Games you can play
- Pokemon Stadium (any release except the Japanese one)
- Pokemon Stadium 2
- Pokemon Puzzle League (2 players only)
- Minigame Master 64 (current build)
Everyone in a match needs the exact same ROM file. The lobby tells you if
someone's is different.
Pokemon Puzzle League always starts with every trainer unlocked. Your own
save file is never changed.

Setting up (once)
1. Download Project64-Netplay.zip:
   https://github.com/gmnickel7/project64-rollback-netplay/releases/download/netplay-latest/Project64-Netplay.zip
2. Right-click the zip, choose Extract All, and open the extracted folder.
   Don't run Project64.exe from inside the zip.
3. Start Project64.exe. If Windows says "Windows protected your PC", click
   "More info", then "Run anyway". (The app isn't code-signed, so Windows
   doesn't recognise it yet.)
4. Type a nickname: 3 to 16 letters and digits, no spaces.
5. Click "Choose games folder..." (or "Open game file...") and pick your
   ROM (.z64, .n64 or .v64; zipped ROMs don't work). It is remembered for
   next time.
6. The first time you Host or Join, the controller window opens. Set each
   button, then save and close it. You can change it later in Settings.
7. If Windows asks whether Project64 may use the network, click
   "Allow access".

Playing
1. One player clicks Host. The lobby shows a connect code like PKMN-4821.
   Click Copy and send it to your friends.
2. Everyone else clicks Join and types the code.
3. Everyone clicks Ready, then the host clicks "Start game".
The host is always Player 1. Everyone else becomes Player 2, 3 or 4 in the
order they joined.

Tips
- The player with the best, steadiest internet should host.
- Input delay is picked for you from everyone's ping. The host can change
  it in the lobby. Lower feels snappier; raise it by 1 if the game feels
  jumpy.
- The game starts in full screen. Switching to a window during a match
  (Alt+Enter or Esc) pauses everyone for a moment, so it's best left alone.
- Settings has your controller, sound and video setup. Sound settings
  only change your own sound.
- If a player other than the host drops out, the match keeps going. That
  player can click "Rejoin the match you dropped from" on the start screen
  to get back in while the match is still running. If the host drops out,
  the match ends.

If something goes wrong
You may see "Netplay ended" with a reason, for example a player stopped
responding or the games "went out of sync (desync)". Lots of stuttering or
a lobby that never connects are also worth reporting.

To report it, close the game, then click "Save logs for a bug report" on
the start screen. It saves a zip file on your Desktop. Ask every player to
do the same, then attach the zip files and a short note on what happened
to an issue at:
https://github.com/gmnickel7/project64-rollback-netplay/issues
