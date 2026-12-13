# Pokemon Puzzle League in netplay (v2.1)

Built on `netplay-v2-4p` and kept in its own pull request until it has been run on a Windows PC. Everything in `netplay.md` and `netplay-4p.md` still holds.

## Decided
- Two players only (decided 2026-12-10). The lobby window is unchanged; the host's lobby takes one joiner (`Netplay::MaxPlayersForGame`, `CNetplaySession::SetMaxJoiners(1)`) and a second is told the lobby is full. No 3-4 player work for this game.

## What is in so far
- The game list offers it: internal name `PUZZLE LEAGUE N64` (`Game_PuzzleLeague`), shown as "Pokemon Puzzle League (U)". The US ROM is CRC `19C553A7-A70F4B52`; `Project64.rdb` already has it (32bit=1, RDRAM Size=8), and those settings are sent host to joiner like any game's.
- GLideN64 per-game: color and depth copies to RDRAM are turned off for `PUZZLE%20LEAGUE%20N64`, as the lobby's graphics check asks.
- No boot script: both players see the intro and press through it themselves.

## First run on the test PC (2026-12-10, 0876c90)
- Two off-screen copies, 30 ms lag, delay 2, idle pads, 3 minutes: the lobby accepted the game on both, 356 hash checks matched on each side, 0 desyncs, 0 stalls. A third copy was told the lobby is full.
- Idle pads mean no rollbacks happened, and the host had no save (0 bytes synced), so rollback under real input and the save type are still open.

## Automated checks on the test PC (2026-12-13, 3ada194)
- Scripted pads (`PJ64_NETPLAY_INPUT`, one recording per player) take both copies from boot into a 2P VS match and then move and swap with different fixed-seed inputs. 150 s at 30 ms simulated lag, delay 2: 299 hash checks matched on each side, 0 desyncs, 0 stalls; rollbacks about one tick deep (3 at most).
- Audio in that run: no resampling, only cuts or repeats of 3 ms or less (about 250 ms in total over 135 s).
- Save type: 1 Mbit FlashRAM (`PUZZLE LEAGUE N64.fla`), the kind netplay syncs. The game formats a blank chip on first boot. Host with that save, joiner with none: 131072 bytes sent and received, hash checks matched.
- The game's own lag: a cursor move and a block swap both show 4 ticks after the tick they apply to (three probes, always 4), and the pad is read every tick. So `TuningFor(Game_PuzzleLeague)` leaves 3 ticks to rollback and has no delay floor.
- Testing note: GLideN64 in this tree writes empty screenshot files (libpng header and library versions differ); the screenshot runs used a test-only plugin build.

## Not checked yet
- How it feels with two people playing.
