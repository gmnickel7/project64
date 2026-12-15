# Pokemon Puzzle League in netplay (v2.1)

Built on `netplay-v2-4p` and kept in its own pull request until it has been run on a Windows PC. Everything in `netplay.md` and `netplay-4p.md` still holds.

## Decided
- Two players only (decided 2026-12-10). The lobby window is unchanged; the host's lobby takes one joiner (`Netplay::MaxPlayersForGame`, `CNetplaySession::SetMaxJoiners(1)`) and a second is told the lobby is full. No 3-4 player work for this game.

## What is in so far
- The game list offers it: internal name `PUZZLE LEAGUE N64` (`Game_PuzzleLeague`), shown as "Pokemon Puzzle League (U)". The US ROM is CRC `19C553A7-A70F4B52`; `Project64.rdb` already has it (32bit=1, RDRAM Size=8), and those settings are sent host to joiner like any game's.
- GLideN64 per-game: color and depth copies to RDRAM are turned off for `PUZZLE%20LEAGUE%20N64`, as the lobby's graphics check asks.
- No boot script: both players see the intro and press through it themselves.

## First run on the test PC (2026-12-10, 32532b5)
- Two off-screen copies, 30 ms lag, delay 2, idle pads, 3 minutes: the lobby accepted the game on both, 356 hash checks matched on each side, 0 desyncs, 0 stalls. A third copy was told the lobby is full.
- Idle pads mean no rollbacks happened, and the host had no save (0 bytes synced), so rollback under real input and the save type are still open.

## Automated checks on the test PC (2026-12-13, 333151d)
- Scripted pads (`PJ64_NETPLAY_INPUT`, one recording per player) take both copies from boot into a 2P VS match and then move and swap with different fixed-seed inputs. 150 s at 30 ms simulated lag, delay 2: 299 hash checks matched on each side, 0 desyncs, 0 stalls; rollbacks about one tick deep (3 at most).
- Audio in that run: no resampling, only cuts or repeats of 3 ms or less (about 250 ms in total over 135 s).
- Save type: 1 Mbit FlashRAM (`PUZZLE LEAGUE N64.fla`), the kind netplay syncs. The game formats a blank chip on first boot. Host with that save, joiner with none: 131072 bytes sent and received, hash checks matched.
- The game's own lag: a cursor move and a block swap both show 4 ticks after the tick they apply to (three probes, always 4), and the pad is read every tick. So `TuningFor(Game_PuzzleLeague)` leaves 3 ticks to rollback and has no delay floor.
- Testing note: GLideN64 in this tree writes empty screenshot files (libpng header and library versions differ); the screenshot runs used a test-only plugin build.

## Always unlocked (decided 2026-12-13)
A netplay match always starts with everything unlocked, whatever save the host has.
- What a fresh save locks in 2P: five trainers on Select Trainer show as "?". Modes and levels are all open.
- How the game stores it: the 1 Mbit FlashRAM has eight slots of 0x4000 bytes; the game writes the next slot on each save and loads the one with the highest count. A slot starts with a header of 32-bit words: count at +0x00, magic `0xABCDEF00` at +0x10, unlock flags at +0x14 (8 = the five trainers are there; the game also sets +0x0C to 1 when it saves an unlock). The header has no checksum.
- What netplay does (`NetplayPrepareSave` in `NetplaySave.cpp`, called by the host before the save is sent): every slot with the magic gets +0x0C = 1 and +0x14 = 8. A host with no save, or one the game would not load, gets the game's own freshly formatted save with those two set (rebuilt in code; the test pins its bytes). Only the copy in memory changes, so the host's file stays as it was, and the joiner receives the prepared copy like any save.
- Checked on the test PC with save files prepared by hand the same way: both copies show every trainer, hash checks match.
- Checked again with this code (69f3413), two copies: host with no save, host with a locked save, host with a two-slot save. Each time every trainer is there on both copies, all hash checks match, and the host's file is byte for byte what it was (or still absent).
- The game's own code for this (both pads hold Z + L + R on Select Trainer) also works over netplay, and is not needed any more.

## Known flaw, left as it is (decided 2026-12-13)
With GLideN64's color copy to RDRAM off (as the lobby asks), the transitions out of Game Settings and out of Select Trainer show a frame of the intro video for about a second: the game builds those transitions from a picture it expects in RDRAM. Matches are not affected, and both players see the same thing.
- Tested on the test PC: `copyToRDRAM=1` with `rdramImageDitheringMode=0` fixes both transitions (`copyToRDRAM=2` changes what the game does and desyncs). The copied pixels then have to be left out of the desync hash: RDRAM 271180-28F17F, 351000-36CFFF, 385EC0-3AB6BF and 3B5000-3FFFFF in 2P VS (2D); other modes may use more. With that, a host with the copy on and a joiner with it off stayed in sync.
- Not taken, because it costs smoothness (about 1 ms a frame, less even frame pacing, slower rollback replays) and is only proven in one mode.

## Not checked yet
- How it feels with two people playing.
