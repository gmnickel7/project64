# Rollback netplay for up to 4 players (v2)

Branch `netplay-v2-4p`, the main netplay line (it builds the public download; the old 2-player-only build is retired). Everything in `netplay.md` still holds; this file lists what changes with 3 or 4 players. With 2 players a game runs exactly as in the first version.

## Layout
- Star: the host is player 1 and the hub. Each joiner (players 2-4) has one link, to the host, which carries everything that must arrive (lobby, save, confirmed inputs).
- Direct joiner-to-joiner inputs (since the first real 4-player session, where joiners had 2-3 times the host's rollbacks): at the start the host sends each joiner the other joiners' addresses (as the host sees them) and one fresh 32-byte key per pair (`Msg_Mesh`, over the secure link). Each joiner then also sends its own newest inputs straight to the others from its link's socket, sealed with ChaCha20-Poly1305 (`CNetplayDtls::SealMesh`; packet type 0x40). These are hints: `CNetplayInputs::AddHint` uses them instead of a guess and rolls back at once when a tick already ran with a different guess, but only the host's forwarded copy confirms a tick. So a direct packet that is lost, blocked by a router or late costs nothing but its head start, a dropped player can't leave two games disagreeing, and the desync check is unchanged. Players who joined through the relay ("Hide my IP") get no direct links, so their address is never shared. `PJ64_NETPLAY_MESH=0` on the host turns it off. The log row `mesh` notes the first direct packet from each player.
- The host's links share its one UDP port. `CNetplayLink` has a hub mode: the hub owns the socket and the connect code and never connects itself; one child link per joiner slot (`AttachToHub`) gets the packets of its joiner (by address, relay token, or the joiner's session id for a hello down the other path). New hellos go to the first free slot; when none is free the joiner gets "This lobby is full." Every child uses the hub's DTLS key (`CNetplayDtls::PrepareLike`), so joiners see the fingerprint the connect-code server named.
- The connect-code server needs no change: it already introduces any number of joiners to one code. The hub keeps the code registered while a slot is free and gives it up when the lobby is full or the game starts (`SetCodeOpen`).

## Lobby
- `CNetplaySession` events carry `Slot` (host side: joiner slot 1-3). A joiner leaving the lobby is `Ev_PeerLeft`; the slot opens again and the other joiners stay. `SetMaxJoiners(1..3)` limits the lobby (default 3).
- The host sends its info, ready state and input delay to every joiner when they arrive, and a roster (`Msg_Roster`, `Ev_Roster` on joiners) whenever someone joins, leaves, names themselves or changes Ready.
- Start: joiners become players 2, 3, 4 in slot order. `Msg_Start` carries seed, input delay, player count, the joiner's own port and every player's nickname. Free slots close.
- Save: the host sends its frozen save to every joiner.
- Lobby window: four player cards in a 2 x 2 grid (host top left, then players 2-4 in the order they will play). The host checks each joiner on its own and can start once at least one joiner is here and everyone is ready (`Netplay::CombineJoiners`). Joiners see everyone from the host's roster. The connect code stays on screen while there is room. The host shows the worst ping of its links, and a security code only while one joiner is here (each link has its own). Test switch `PJ64_NETPLAY_PLAYERS=3|4`: an unattended host (`PJ64_NETPLAY_AUTO=host`) waits for that many players before it starts.
- Controllers: one plain controller per player (ports 1 to N), the rest unplugged (`CControl_Plugin::SetNetplayLayout(true, Players)`).

## Game loop
- `CNetplayInputs` predicts and confirms each remote port on its own; a tick is final once every port has arrived. A rollback starts at the earliest wrong guess over all ports.
- Input packets carry several ports (`NetplayPortInputs`) and an ack per port. A joiner sends its own port to the host; the host sends its own and every other joiner's confirmed inputs to each joiner, and forwards a joiner's inputs as soon as they arrive (not at its next tick).
- Stall: past 7 ticks beyond the slowest remote port. The message names whoever is slowest.
- Time sync: joiners time themselves against the host only; the host goes by the joiner it is furthest ahead of.
- Desync check: the host compares hashes with every joiner, each joiner with the host. A mismatch names the player.
- Logs: joiners in a 3-4 player game write `netplay-p2.csv` to `netplay-p4.csv`. The host's `timesync` rows add where it stands against each joiner (`P2 0.50 P3 -0.20 ...`). Every side logs `slowtick` when more than 150 ms passed between two tick starts (a hitch, replay or stall on that side), so a freeze can be traced to the side that caused it.
- First Windows run (test PC, 4 copies on one machine, 3 min, idle joiners): 0 desyncs, every hash matched. Two joiners briefly ran up to 8 ticks ahead of the host three times (worst stall 0.5 s); cause not yet known (one CPU for 4 emulators is the likely suspect). The logging above is there to find it.

## A player goes away mid-game
- A joiner who leaves, whose connection dies, or whose game hangs no longer ends the game for the others. The host drops them: a closed link at once, a link silent for 5 s (`GroupDropMs`), or a joiner everyone has waited 5 s for (link up, no inputs: a hung game). 5 s keeps it ahead of the joiners' own 7 s limit.
- The dropped player's last input that reached the host stands; every later tick is a blank pad. The host fills those in as that port's confirmed inputs (30 ticks ahead) and forwards them like any other, so no new input wire format is needed and every game agrees on the tick the controller went quiet. The controller stays plugged in.
- `Msg_PlayerLeft` (reliable, host to the remaining joiners) names the port, for the status line and the log (`player-left`). The dropped player's own game ends with "the game went on without you".
- The host skips a dropped player in time sync and the desync check. When the last joiner goes, or the host itself, the game ends as before.

## A dropped player comes back (3-4 players)

A joiner whose game crashed or whose connection went away can get back into the same running match, as the same player. Nobody else can take that place.

- When the match starts, the host gives every joiner a secret 16-byte token (in `Msg_Start`). The joiner keeps it in `Config/netplay-rejoin` with the connect code or address, the game file and the host's settings it took over. The file is never logged and is ignored after two hours.
- The start screen then shows **Rejoin the match you dropped from**. It connects to the host again and sends the token (`Msg_Rejoin`). The host listens only while a player is missing, and only the missing player's token (compared in constant time) and the same ROM get in; anyone else is refused. The button keeps knocking for up to 30 seconds, because the host needs about 5 seconds to give up on the old connection.
- The host sends the game as it was at the newest tick all players agreed on (`Msg_StateBegin/Chunk/End`): the snapshot, packed on a helper thread, in small pieces between the input packets, so nobody's game waits for it. The returning player's emulator loads it, checks its hash against the host's, and replays the inputs since then at full speed.
- Meanwhile the host keeps that controller blank, exactly as while the player was away. Once the returning game runs close behind the others, the player's own buttons count again from an agreed tick, everyone is told (`Msg_PlayerBack`), and the returned player and the other joiners get fresh keys to send each other inputs directly (`Msg_MeshPeer`).
- A returning player who goes silent for 15 seconds or is not caught up after 2 minutes is dropped again without a message to the others, and may try again.
- Not covered: 2-player matches, the host (the host leaving ends the match), and the last remaining joiner.
- Known flaw (picture only): what the game drew once into an off-screen image before the return is missing on the returned player's screen until the game draws it again. Seen on the test PC in Pokemon Stadium 2: the two portrait boxes of a running battle are grey for the returned player. Those images live only in the graphics card of each PC (GLideN64 frame buffer emulation with copies to RDRAM off, which netplay needs), so the host cannot send them. The games themselves match (all hashes agree). Loading a saved state in normal Project64 has the same effect.
- Tests: `netplay_test rejoin [delay] [kind]` (0 comes back, 1 first try goes silent, 2 dies again and comes back again, 3 with the connect code). Unattended on Windows: `PJ64_NETPLAY_AUTO=rejoin` presses the button.

## A joiner's game stops for a moment (3-4 players)
- A hitch, a full-screen switch or a controller being plugged in can stop one PC for a second or two. Everyone used to wait for it. Now, once the host has waited 300 ms (`FillAfterMs`) on that one joiner (and only when it is the only one holding things up), the host gives that joiner's port blank inputs, just enough for everyone to keep playing (`FillFrozen`), and forwards them as usual. The others see one short pause instead of the whole freeze.
- The host also sends those blanks back to the frozen joiner as the final word on its own port (`OverrideLocal`). On a joiner in a 3-4 player game, its own input for a tick is only final once the host has it (`LocalConfirmed`), and it never runs more than a rollback window past that, so a replaced input can always be rolled back. The host ignores the joiner's own copies of filled ticks. Only the host's copy ever confirms a tick, so all games stay identical.
- When the joiner runs again it is behind the host; more than delay + 6 ticks behind, it runs unpaced with 1 frame in 6 drawn until it is level (`catchup` / `catchup-done` rows). Filling ends once its reported tick is within a rollback window of the blanks (`fill-end`). After 5 s with no inputs of its own it is dropped as before.
- A filled run of a joiner's own port can be cut short by the per-packet input cap; the host's ack of that port is then capped to what the packet really carries.
- Logged as `fill` / `fill-end` on the host. `PJ64_NETPLAY_FILL=0` turns it off. Linux test: `netplay_test chaos` case "a joiner's PC freezes for 2 s" (others' longest pause must stay under 900 ms; with filling off they wait the full 2 s).

## Smoothness
- Every side counts what the player notices: live ticks that start more than two periods after the one before (`LateTicks`), the time those cost (`FrozenMs`) and the longest gap. They are in the log's `smooth` row at the end of a game.
- `netplay_test smooth [players] [delay] [ticks]` runs real-time games in ordinary homes (good internet; one player on Wi-Fi and one far away; everyone on Wi-Fi with 120 ms hiccups) and prints hitches, time lost, rollbacks and pauses per player per minute. One-minute runs, 4 players, delay 2, everyone on Wi-Fi: about 8 pauses for inputs a minute with a 10-tick window, none with 14; so `MaxRollbackTicksGroup` is 14. Delay 4 instead of 2 roughly halves the rollbacks there (about 930 to 500 a minute), and on good internet takes them from about 350 to under 10.
- The lobby sets the input delay itself: the host's delay follows `SuggestedInputDelay` (from the joiners' pings) until the host picks a value by hand ("frames (auto)"). Delay is felt on every press and a short rollback mostly isn't, so the suggestion is the lowest that stays smooth: the first frames of lag are left to rollback (three, or what the game's own lag hides, see "Lag a player feels"), and it never goes above 4 (5 with 3-4 players). The slowest path counted is the slowest player's ping halved (joiners reach each other directly). A new suggestion only takes over once it has held for 4 s (`SettleAutoDelay`; one slow ping used to flip it between 2 and 3). Most homes get the lowest value for the game (0 for the Stadium games, 2 otherwise). Unattended test hosts (`PJ64_NETPLAY_AUTO`) and `PJ64_NETPLAY_DELAY_AUTO=0` keep the saved delay.

## Lag a player feels

- Measured, not guessed: the `lag` log row (each minute and at the end) gives the time from reading the pad to the frame for that tick being on screen (typical, 95th percentile, worst, and how even the frame pace was); the `timing` row gives the time spent showing a frame and handing sound to the audio plugin.
- Frames are shown as soon as the machine has made them, before the wait for the next tick, at an even pace (`PJ64_NETPLAY_PRESENT=steady`, the default; `early` shows at once but unevenly, `late` is the old behaviour). The audio plugin never holds the game up in netplay (core setting `NetplayActive`): sound goes into a small queue at its own rate (pitch never changes); to keep the queue near its aim, up to 3 ms of a piece is cut out or repeated with a 2 ms blend (`PJ64_NETPLAY_AUDIO=sync` is the old behaviour, `PJ64_NETPLAY_AUDIO_LOG=file` logs the queue). Test PC, 4 players, about 60 ms pings, both Stadium games: 50.5 ms before, 39 ms after at delay 2, 23 ms at delay 1, 7 ms at delay 0, the same for host and joiners, 0 desyncs.
- Test switch `PJ64_NETPLAY_TAP_HOLD=1`: a press shorter than the gap between two of the game's pad reads is held until the game has read it. Off by default, because a console would miss such a tap too.
- Per-game settings (`Netplay::TuningFor`): a game takes some ticks from reading the pad to showing the first frame that reacts. Measured with `PJ64_NETPLAY_SHOTS="folder|first tick|last tick"` (a screenshot of every tick; two runs that differ by one press): 5 to 7 ticks in both Stadium games. A rollback shorter than that is never seen, so for these games the automatic input delay leaves 4 ticks of network lag to rollback and has no floor: ordinary home links play at delay 0, as on a console. Other games keep 3 ticks and a floor of 2 until measured.
- Rule (owner's decision): netplay only removes the lag and stutter it adds itself. Nothing may make a game respond differently than on a console, so there is no run-ahead (a player's own press counting for ticks that already ran was built, measured and taken out again).

## Tests without Windows
`run_tests.sh` adds 3 and 4 player sessions (by address, through a connect code with one joiner on the relay, real time with 40 ms lag) and a diverging joiner. All end with identical history on every player.

`netplay_test chaos` (or `chaos-long`, six times the length) runs only the chaos cases: every player gets a different connection (lag, jitter, loss, hiccups), PC (hitches) and way of playing (idle, mashing, holding, stick wiggling), and in some a joiner leaves, its PC dies (`CNetplayLink::SetMute`), its game hangs, two joiners go one after the other, or the host dies. The players who stay must finish with identical history.

## Known costs and next steps
- Before the direct links, joiner-to-joiner inputs took two hops (through the host), so joiners rolled back far more than the host. `netplay_test smooth 4 2` (real time, rollbacks per minute; host / joiners): four homes at 60 ms ping 86 / 790-1020 before, 80 / 78-600 after; everyone on good internet 40 / 350-550 before, 0-40 for everyone after; everyone on Wi-Fi 646 / 950-1060 (depth 3.6) before, 544-702 for everyone (depth 1.5) after.
- The host removes a joiner by clicking their name on a player card (Yes/No question). The joiner goes back to the start screen with "The host removed you from the lobby." and the slot opens again.

## Minigame Master 64

- A homebrew built on Pokemon Stadium 2 (header name `MINIGAME MASTER 64`, CRC 9568FAB7-465128B5, 64 MB). Netplay offers exactly one file, version 1: SHA-256 `a002b63766e2bb13cd6c8d1c50df95ec4121a091d8e158c4182ca399bf18748b` (SHA-1 `d9aded7da0cd052e4af07743e70b1974bbb8dd98`), checked over the whole file in .z64 byte order (`NetplayIsOfferedGame`; a .v64 or .n64 copy of the same file passes). Any other build of it is refused on the start screen. The ROM is not part of this repository.
- Settings: its `Project64.rdb` entry copies Stadium 2 (U). GLideN64 has no entry for it, so the app writes one (`NetplayApplyPictureSetting`): all four frame buffer copies off, plus the lobby's Picture choice. If a player turned GLideN64's per-game settings off, the app turns them back on, for every netplay game.
- 2 to 4 players. No boot script (that is Stadium 2 US only). Save: the host's FlashRAM, as in Stadium 2.

## Boot script (Pokemon Stadium 2, US)
- Every player's game presses player 1's pad through the boot to the White City mode menu (A at tick 605 skips the intro, Start at 907, A at 1076 on the Game Pak Check, A at 1171 picks White City; each held 10 ticks). Mapped from a recording on the test PC.
- The script's inputs are known everywhere, so ticks 1-1359 need no prediction: they run unpaced and draw 1 frame in 6. Time sync restarts at tick 1360, when the players' controllers take over.
- The lobby turns it on when the game is Stadium 2 with country code E. `PJ64_NETPLAY_BOOT_SKIP=0` or `1` overrides (tests). The pad is still read during the script, so input recordings stay in step.

## Full screen
- Matches start in full screen (`Netplay_FullScreen`, "Start matches in full screen" on the settings' Video tab, on by default; never for test copies with `PJ64_NETPLAY_OFFSCREEN` or `PJ64_NETPLAY_AUTO`). Switching during a match makes that PC hitch, which held up every player in the first real session. When the match ends the game goes back to a window so the player can read why and close it.

## Controllers
- Project64-Input no longer closes and reopens every controller when Windows reports any device change (it reports many, for any USB or Bluetooth device, several per controller). Only pads that went away are closed and only new ones opened, so a controller dropping out no longer freezes that PC (and with it every player) for a moment.
- Steam Controller: with Steam's desktop layout, Steam turns the pad into keyboard keys before Project64 sees it. The settings' Controls tab says how to fix it (add Project64.exe as a non-Steam game with a gamepad layout, or turn off Steam Input for the pad).

