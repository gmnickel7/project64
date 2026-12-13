Rollback N64 - online Pokemon Stadium, Stadium 2 and Minigame Master 64, up to 4 players
====================================================================

Getting started
1. Unzip this folder anywhere (for example your Documents folder): right-click
   the zip, Extract All. Don't start Project64.exe from inside the zip.
2. Start Project64.exe. It opens the netplay start screen.
3. Type a nickname (3 to 16 letters or digits).
4. Click "Choose games folder..." and pick the folder with your Pokemon
   Stadium, Pokemon Stadium 2 or Minigame Master 64 (version 1) ROM (.z64, .n64
   or .v64; zipped ROMs are not read), or use
   "Open game file...". Both players need the same ROM.
5. Set up your controller: the first time you Host or Join, the controller
   window opens. Set each button, then save and close it. Change it later
   in Settings > Controls.

Playing
- One player clicks Host. After a moment the lobby shows a connect code
  like PKMN-4821. Send that code to the other player.
- The other player clicks Join and types the code.
- Both press Ready, then the host presses "Start game".
- The lobby shows a security code (for example "Encrypted, code
  3063-085A-65FF"). If you want to be sure nobody is in between, check that
  both of you see the same code.

Good to know
- The first time you Host or Join, Windows may ask whether Project64 may
  use the network. Click "Allow access".
- Both players need the same version of the game (for example both the US
  release). The lobby says so if they differ.
- Up to 4 can play: the host is Player 1, and the others become Players 2,
  3 and 4 in the order they joined. Everyone uses the same code. The host
  can start as soon as everyone in the lobby is ready. The host's save file
  is used for the match and is never changed by playing online.
- With 3 or 4 players the host's lobby shows each player's link separately,
  so it shows a security code only while one other player is there.
- Pokemon Stadium 2 (US) skips its intro: every player's game goes straight
  to the White City menu, where you pick a mode.
- The player with the steadiest internet should host: everyone's buttons
  pass through the host.
- Settings > Netplay has "Hide my IP address from the other player". With it
  on, the match goes through the connect-code server instead of straight
  between you, which adds a little lag.
- If the connect-code server can't be reached, the host's lobby also shows
  an address the other player can type instead of a code (over the
  internet, the host's UDP port 51064 must then be forwarded).
- Both players use the GLideN64 graphics plugin; it is set up already.

Problems
If something goes wrong, close the game window, then click "Save logs for
a bug report" on the start screen. It puts a zip file on your Desktop with
what happened on your side and on the connect-code server (no IP
addresses). Both players should do this, then send the zip files with a
short note to the host, or attach them to an issue at
https://github.com/gmnickel7/project64-rollback-netplay/issues
