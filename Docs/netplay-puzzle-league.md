# Pokemon Puzzle League in netplay (v2.1)

Built on `netplay-v2-4p` and kept in its own pull request until it has been run on a Windows PC. Everything in `netplay.md` and `netplay-4p.md` still holds.

## Decided
- Two players only (decided 2026-12-10). The lobby window is unchanged; the host's lobby takes one joiner (`Netplay::MaxPlayersForGame`, `CNetplaySession::SetMaxJoiners(1)`) and a second is told the lobby is full. No 3-4 player work for this game.

## What is in so far
- The game list offers it: internal name `PUZZLE LEAGUE N64` (`Game_PuzzleLeague`), shown as "Pokemon Puzzle League (U)". The US ROM is CRC `19C553A7-A70F4B52`; `Project64.rdb` already has it (32bit=1, RDRAM Size=8), and those settings are sent host to joiner like any game's.
- GLideN64 per-game: color and depth copies to RDRAM are turned off for `PUZZLE%20LEAGUE%20N64`, as the lobby's graphics check asks.
- No boot script: both players see the intro and press through it themselves.

## Not checked yet (needs a run on a Windows PC)
- Save type. Netplay only syncs the host's FlashRAM save. If the game saves another way, the joiner starts from its own (or no) save and the first hash check will say so.
- The picture with the frame buffer copies off (the game plays video clips).
- A two-copy synced run and an offline rollback test of a recording, as was done for Pokemon Stadium (see `netplay.md`).
