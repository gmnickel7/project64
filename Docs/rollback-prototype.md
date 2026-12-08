# Rollback prototype: in-memory savestates and a sync test

This branch checks whether Project64 can snapshot and restore the whole machine fast
enough, and deterministically enough, for rollback netplay. Target games: Pokémon
Stadium and Pokémon Stadium 2.

## What changed

- `CN64System::SaveStateToBuffer` / `LoadStateFromBuffer` (`N64System/N64SystemRollback.cpp`)
  write and read a raw snapshot in RAM. No zip, no file, no `Reset()`, no plugin
  close/reopen.
- On load, RDRAM is compared page by page (4 KB) and only changed pages are copied
  back. Compiled code in those pages is dropped with `ClearRecompCode_Phys`, so the
  recompiler cache stays warm. The stock `LoadState` calls `Reset()`, which throws
  the whole cache away; doing that every rollback would mean recompiling the game
  several times a second.
- The snapshot carries state the `.pj` format leaves out: pipeline and delay-slot
  state, LL bit, CP0/CP2 latches, interrupt mirrors, the COP0 random generator, the
  latched controller buttons, data and instruction cache lines, the AI and VI
  handlers' internal counters, and the FlashRAM command state.
- `CRollbackSyncTest` (`N64System/Rollback/`) is a GGPO-style sync test. When
  `PJ64_ROLLBACK_SYNCTEST=N,K` is set, every frame is snapshotted, and every N frames
  the emulator rolls back K frames and replays them with the recorded input. Each
  replayed frame is compared byte for byte with the original. A mismatch is a
  desync, and the log names the section that differs (`cpu`, `timers`,
  `mmu-hidden`, `rdram` and so on).
- While the sync test is on, controller input is latched once per VI (as with
  "update controller on refresh"), because rollback needs one input value per frame.

## Size and cost

| Game | RDRAM (from Project64.rdb) | Snapshot |
| --- | --- | --- |
| Pokémon Stadium (U) | 4 MB (default for known ROMs) | about 4.2 MB |
| Pokémon Stadium 2 (U) | 8 MB (`RDRAM Size=8`) | about 8.4 MB |

A model benchmark (plain `memcpy` of an 8.4 MB buffer, on a 2.1 GHz cloud Xeon) took
about 1.0 ms to save and 0.9 ms to restore. A desktop CPU should be faster. A frame
at 60 Hz is 16.7 ms, so copying state is not the bottleneck. A ring of 10 snapshots
for Stadium 2 is about 84 MB.

The real cost of a rollback is re-running K frames inside one frame's time. Rolling
back 7 frames means emulating 8 frames in 16.7 ms, about 2 ms each, including the
RSP and video plugin work. The sync test measures exactly this
(`resim_ms_per_frame`).

### Frames here are VIs, not game frames

The prototype counts one "frame" per VI interrupt, which is 60 per second on NTSC
regardless of the game. Pokémon Stadium 1 and 2 run their game logic and rendering
at about 30 FPS, so one game frame spans 2 VIs. This matters in three ways:

- The time budget is still 16.7 ms per VI, but K=7 VIs is only about 3.5 Stadium
  game frames (about 117 ms of network latency covered). Covering the same latency
  as a 60 FPS game needs the same K in VIs.
- Every other VI the game does little more than wait, so re-simulating a VI is
  cheaper than re-simulating a 60 FPS game frame. Expect `resim_ms_per_frame` to
  alternate between cheap and expensive VIs.
- Stadium may read the controller only once per game frame (every 2 VIs). Input
  changes on the in-between VI would then not matter, so a later version can
  predict and roll back per game frame instead of per VI.

## How to run it (Windows, Visual Studio 2022)

1. Open `Project64.sln`, select `Release | x64` (or Win32), and build.
2. In a terminal:
   ```
   set PJ64_ROLLBACK_SYNCTEST=60,7
   set PJ64_ROLLBACK_LOG=%USERPROFILE%\Desktop\stadium2_synctest.csv
   bin\x64\Release\Project64.exe
   ```
3. Load the game, play for a few minutes, close Project64. Then repeat with `30,7`
   (more rollbacks) and `60,12` (deeper rollbacks).

Settings to use for the first run: default recompiler, the default RSP plugin, and
the default video plugin. Then repeat with the interpreter CPU core, which shows
whether a desync comes from the recompiler.

## Benchmark plan for Stadium 1 and 2

Run each scenario for about 3 minutes with `60,7`, then once with `30,12`:

1. Title screen and menus (cheap baseline).
2. Stadium battle with rental Pokémon, both controllers in use.
3. A real-time mini-game (Stadium 1: Clefairy Says / Rock Harden; Stadium 2: Gutsy
   Golbat / Eager Eevee), since these are where rollback matters most.
4. Gym Leader Castle loading screens (large RDRAM changes, overlay code loads).
5. Stadium 2 only: an event that reads a Game Boy cart through the Transfer Pak.

What to read from the CSV:

- `summary` rows: `save_us_avg` and `save_us_max` (cost of the per-frame snapshot).
- `rollback` rows: `load_us`, `dirty_pages` (how much RDRAM changed in K frames),
  `resim_ms_per_frame` (must stay well under 16.7 / (K+1) ms), and `desync_frames`.
- `desync` rows: which section differed first. Any desync means some state is not
  captured or is non-deterministic, and has to be fixed before netplay.

Pass criteria for moving on to netcode: zero desyncs across all scenarios,
`save_us_avg` under 2 ms, and `resim_ms_per_frame` under 2 ms at K=7 (all in VIs;
K=7 is about 3.5 Stadium game frames). Also run `60,14` once, which covers about
7 Stadium game frames, to see how deep rollbacks can go.

## Known gaps (expected to show up)

- **Plugin state.** The RSP, video and audio plugins keep their own state outside
  the snapshot. With HLE graphics most of it is rebuilt from RDRAM each frame, but
  framebuffer emulation and the RSP plugin's own registers may not be. Audio already
  queued is replayed during re-simulation; netplay will need to mute or skip audio
  while re-simulating.
- **Save memory is file-backed.** FlashRAM, SRAM, EEPROM and mempak contents are read
  from and written to disk directly. A write inside a rollback window is not undone
  (the CSV counts FlashRAM writes). Netplay needs these held in memory, which also
  fits the plan to send the host's save to player 2 and never touch player 2's disk.
- **Transfer Pak.** Project64 has one global Transfer Pak (`static transferpak tpak`),
  so only one Game Boy cart for all controllers. Its bank registers and cart RAM are
  not in the snapshot, and the Game Boy real-time clock (Gold, Silver, Crystal) reads
  the wall clock with `time(nullptr)`, which differs between two PCs. Stadium 2 with
  carts needs the clock pinned and the cart state captured.
- **Random seed.** `g_BaseSystem` is created with `time(nullptr)` as the seed for the
  COP0 random generator. Both peers must start with the same seed.
- **Threaded RSP.** If the RSP runs on its own thread, timing between threads can
  differ between runs. Netplay should force it synchronous.
- **TLB rebuild.** `LoadStateFromBuffer` calls `m_TLB.Reset(false)` like the stock
  loader. Stadium does not lean on the TLB much, but its cost shows up in `load_us`.

## Results so far (Stadium 2, 2026-12-08)

- Snapshot save and load: about 0.5 ms each on the test PC.
- First play-test: 14% of rollbacks desynced, and replays took about 17 ms per frame.
- Cause of the desyncs: the RSP ran on its own thread, so its RDRAM writes landed at
  host-dependent times. With rollback active the RSP now runs on the emulation thread
  (`CRSP_Plugin::MultiThreaded`). FlashRAM is also held in memory and included in every
  snapshot, and the .fla file is never written while rollback is in use.
- Replayed frames are no longer drawn, sent to the audio plugin, or paced by the speed
  limiter. That brought re-simulation to about 4 to 5 ms per frame (goal: about 2 ms).
- After the fixes: 0 desyncs in 293 rollbacks (K=7 and K=14), title and attract screens.
