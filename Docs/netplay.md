# Rollback netplay (first version)

Two players, host = player 1, joiner = player 2, Pokemon Stadium 2 only.
Code: `Source/Project64-core/N64System/Netplay/`. Spec: the "Rollback Netplay for Project64: Design v1" doc.

## How a game runs
- Lobby (`CNetplayLobbyDlg`): the host listens on UDP `Settings > Netplay > Direct port` (51064) and shows its LAN address. The joiner types that address (`127.0.0.1:51064` on the same PC). Both exchange ROM, versions and settings, press Ready, the host presses Start.
- `Msg_Start` carries the host's random seed and input delay. Both load the game; `CN64System` sees `CNetplaySession::Active()` and creates `CNetplayDriver` instead of the sync test.
- Save: the host reads its `.fla` once (read only) and sends it. The joiner waits for it on the emulation thread before the game first reads the chip. Both run from that copy in memory; nothing is written to disk on either side.
- Controllers: ports 1 and 2 are forced to plain controllers with no pak, 3 and 4 unplugged, on both machines. Each player's own pad is their input plugin's controller 1.
- Every VI tick (`CNetplayLoop`): pace to 60 Hz (Project64's limiter is off), stall if more than 7 ticks past the newest remote input, read the pad, send all unacknowledged inputs, feed port words (remote predicted as "repeat last"). At the safe point: snapshot to a ring of 12, roll back and re-run on a misprediction, hash every 30th confirmed tick and compare.
- Read-skip: `CN64System::GetButtons` flags when the game reads the pads. A wrong guess for a tick the game never read is not rolled back (the latched pad words are a separate snapshot section, `buttons`, left out of the hash). A wrong guess for the current tick is swapped in place. Snapshots are taken only on ticks expected to read (same as two ticks ago), at least every other tick, and always on hash ticks; a rollback drops snapshots from the abandoned timeline. In the Linux tests this halves rollbacks and cuts snapshots by about 40%; `NETPLAY_TEST_NO_READ_SKIP=1` runs the tests without it.
- Time sync: Slippi's middle-third average of the "ticks ahead" samples every 30 ticks; stall up to 5 ticks early on, then 1 tick when far ahead, otherwise run 1% slow while more than 8 ms ahead.
- Ending: 7 s with no remote input (60 s while booting), the other player leaving, or a hash mismatch pauses the game with a message. Netplay never auto-pauses when the window loses focus. The end message starts with "Close this window to play again." Closing the game window after an online match starts the program again at the netplay start screen (the new copy waits for the old one to exit, via `PJ64_NETPLAY_WAIT_PID`); Quit on the start screen exits. Unattended runs (`PJ64_NETPLAY_AUTO`) just exit.

## Encryption

- After the plain hello/welcome exchange, everything goes through DTLS 1.2 (Mbed TLS 3.6.5, vendored in `Source/3rdParty/mbedtls`, used under GPL-2.0-or-later). The host is the DTLS server. Cipher suites: ECDHE-ECDSA with ChaCha20-Poly1305 or AES-128-GCM. Protocol version 2; older builds are turned away with "different netplay version".
- Each player makes a fresh P-256 key and self-signed certificate per session. There is no certificate authority yet: the lobby shows "Encrypted, code XXXX-XXXX-XXXX", made from both certificate fingerprints, and both players see the same code unless someone sits in between. The connect-code server will vouch for fingerprints later.
- Unencrypted packets other than hello/welcome/busy are ignored; tampered or replayed records are dropped by DTLS. The netplay CSV logs the cipher suite and code (`secure` line).
- A handshake that does not finish within the link timeout (10 s) closes the link.

## Connect codes

- Settings > Netplay > connect-code server (host name or IP, port 51065 by default). The default is the project's server on Oracle Cloud (146.235.193.237). Empty means play by address only.
- With a server set, the host's lobby shows a code like `PKMN-4821` once the server answers (the address still works too). The joiner types the code; the server tells each player the other's public and local address and certificate fingerprint, both send packets at each other (UDP hole punching), and after the DTLS handshake each side checks that the other's certificate is the one the server named.
- The code stops working when Player 2 connects or 30 s after the host's last keepalive (sent every 5 s). 30 code lookups per IP per minute.
- Server program: `Source/NetplayServer` (`sh build.sh`, then `./netplay-server [port]`). Linux or macOS, no disk or database; logs codes, never addresses. Protocol in `NetplayMatch.h`.
- Relay: if the joiner hears nothing directly from the host 2.5 s after the server named it, it also says hello through the server, which passes packets on unchanged (still DTLS end to end). Whichever path answers first is used for the whole session; the lobby log/CSV can tell via `CNetplayLink::Relayed()`. Relays are forgotten after 60 s without traffic, at most 256 at once. `PJ64_NETPLAY_FORCE_RELAY=1` on the joiner skips direct packets (tests).
- Hide my IP (Settings > Netplay, or `PJ64_NETPLAY_HIDE=1`): with a connect code, the player sends a flag with Register/Lookup and leaves out its local address. If either player asks, the server sends both players empty addresses, and both talk only through the relay (a stand-in peer address `0.0.0.1` stands for the other player inside the link). A hiding host also ignores direct hellos. Joining by address can't hide anything. Needs the updated server (rerun the install line); an older server still shares addresses, though a hiding player then sends nothing directly itself.
- Not yet: encryption between players and the server (the fingerprints it hands out are only as safe as the path to the server).

## Logs and test switches
- `Logs/netplay-host.csv` / `netplay-joiner.csv`: rollbacks, stalls, time sync, hash checks. A desync writes `netplay-desync-<side>-<tick>.bin` (the local snapshot).
- `PJ64_NETPLAY_SERVER=<host[:port]>`: connect-code server for this copy, overriding Settings > Netplay. With `PJ64_NETPLAY_AUTO=host` the host writes its code to `Logs/netplay-code.txt`; start the joiner with `PJ64_NETPLAY_AUTO=join:<code>`.
- `PJ64_NETPLAY_RECORD=<file.pjri>`: writes every tick's final inputs (both players) when the session ends; the CSV `record` line gives the seed. Replay it offline with `PJ64_ROLLBACK_INPUT_PLAY=<file>` and `PJ64_ROLLBACK_SEED=<seed>`.
- `PJ64_NETPLAY_SEED=<number>` (host): fixed power-on seed, so a recorded run takes the same path every time.
- GLideN64 frame buffer findings (Stadium 2, Eager Eevee minigame): the noisy background stays noisy with every copy setting, and is identical on both players, so it is not a copy problem. Color copies to RDRAM only touch the two 640x480 frame buffers (0x6D3F80, 0x76A000) and do not change game logic, but they roughly double replay cost; aux and depth copies do change the game's path; blue-noise dithering makes copies differ between players. So netplay requires copyToRDRAM, copyDepthToRDRAM, copyAuxToRDRAM and copyFromRDRAM all 0 (lobby check `GfxSync`).
- Root cause of that noise: the x86 recompiler's 32-bit mode (rdb `32bit=1`) wrote back only the low word of each register. A block ending on the last word of a 4 KB page runs its delay slot on the interpreter, whose `SRA` reads the full 64-bit register, so stale high words corrupted the game's JPEG decode. The recompiler now writes sign or zero high words on write-back in 32-bit mode too. With that fix, `32bit=1` gives the same game path and results as `32bit=0` on the test PC (10.6-min run, 0 desyncs, clean background) and replays frames about 7-10% faster. Stadium 2 now uses `32bit=1` again.
- `PJ64_NETPLAY_SIM=lag,jitter,loss` (ms, ms, %): simulate a bad connection on received packets, e.g. `40,8,2` on one PC.
- `PJ64_NETPLAY_AUTO=host` or `join:127.0.0.1:51064`: unattended runs; both press Ready and the host Starts by itself.
- `PJ64_NETPLAY_INPUT=file.pjri`: play a sync-test recording as this player's pad.

- `PJ64_NETPLAY_SIM="lag,jitter,loss,every,hold,drop"`: the last three add hiccups (every `every` s, incoming packets freeze for `hold` ms then arrive at once, then `drop` ms of packets are lost). Set it on one copy only to test one player with bad internet.
- Lobby blocks Play when either player's GLideN64 would copy frame buffers into RDRAM for the game (copyToRDRAM / copyDepthToRDRAM, after GLideN64.custom.ini when per-game settings are on). Sent as the synced setting `GfxSync`; read from the ini files next to the GLideN64 DLL.
- Time sync stays Slippi-like (fast catch-up only in the first 2 s). A 10 s fast phase was tried: with lag in one direction only it made the host stall ~900 times in 20 s, because the "ticks ahead" estimate (RTT/2 each way) is biased there. So the joiner may wait a few seconds during boot when it starts ahead.
- Snapshots: none for re-run ticks older than the newest confirmed remote input (a rollback can never start there); hash ticks and the confirmed tick itself are always kept.
- Known: with lag in one direction only, time sync (which assumes RTT/2 each way) puts most of the rollbacks on the host side. Total rollbacks are fine; it is just uneven.

- Both players need the same kind of build (synced setting `CpuBuild`: 32-bit, or 64-bit interpreter only). On the test PC the 32-bit recompiler and the x64 interpreter play the same recording differently (lag frames and random numbers differ), so mixing them would desync at once. The 64-bit recompiler stops at boot in Stadium 2 (unfinished upstream), which is why x64 builds force the interpreter.
- Speed (test PC, Stadium 2): a replayed VI costs about 3.6 ms on the x64 interpreter and about 2.4 ms on the 32-bit x86 recompiler with GLideN64 (CPU 1.19 ms instead of 2.62). A 10-minute two-copy run on the 32-bit build (30 ms lag): 0 desyncs, resim avg 4.4-5.0 ms, max 11 ms.
- `PJ64_PROFILE_BLOCKS=file`: opt-in profiler of the recompiler's lookup dispatcher (not hit when Stadium 2 runs on the interpreter or the validating dispatcher).

## Packaging
`Source\Script\package_netplay.cmd` (double-click, or run from a Developer prompt) builds the 32-bit Release app and GLideN64, then writes `Package\Project64-Netplay.zip`: Project64.exe, a player guide ("Read me.txt", from `Docs\netplay-readme.txt`), Config and Lang files, GLideN64 with its per-game ini, Project64-Audio, Project64-RSP and Project64-Input (N-Rage if Project64-Input did not build). A first-run `Config\Project64.cfg` picks English (so the stock welcome screen is skipped), GLideN64 and that input plugin. Players unzip it anywhere and start Project64.exe, which opens the netplay start screen.

## Tests without Windows
`sh Source/Project64-core/N64System/Netplay/Tests/run_tests.sh` builds the netplay files with g++ and runs: input bookkeeping, wire format, the UDP link with loss, and whole sessions between two deterministic fake machines over localhost with simulated lag, jitter and loss (unpaced and real time). It checks both machines end with identical history and that a diverging machine is caught as a desync.

## Guesses and gaps
- Transport is a small built-in reliable/unreliable layer over UDP, not ENet (keeps the build free of a new library; swappable).
- Time sync: the player ahead runs 1% slow and the player behind 1% fast (as Slippi). In the Linux real-time test with lag into one side only, both sides now settle near even (the fast side used to sit about 1.3 ticks ahead). On the test PC (100 ms one way) the gap stayed about 1.4 ticks either way, because the one-way lag skews the estimate, with total rollback work about the same; the gain is for real clock drift.
- Not yet tested between two homes on different networks (all runs so far: two copies on the test PC, direct or through the cloud relay).
