<p align="center">
  <img src="./Docs/img/icon.png" alt="logo" width="160" />
</p>

# Rollback N64

Online play for N64 games with rollback netcode, for 2 to 4 players. It is a fork of [Project64](https://github.com/project64/project64), trimmed down to one job: get friends into a lobby and playing together with as little lag as possible.

**[Download Project64-Netplay.zip](https://github.com/gmnickel7/project64-rollback-netplay/releases/download/netplay-latest/Project64-Netplay.zip)** (Windows). Unzip it, start `Project64.exe`, and read `Read me.txt` inside for a step-by-step guide.

## Credits and support

This netplay fork only exists because of the projects and research below. If you enjoy it, please support them.

| Project | What it gave us | Support it |
| --- | --- | --- |
| [Project64](https://github.com/project64/project64) | The N64 emulator this fork is built on | [Support Project64](https://pj64-emu.com/support-project64.html) |
| [Project Slippi](https://github.com/project-slippi) | The model for our rollback netcode, connect codes and lobby | [Donate to Slippi](https://slippi.gg/donate) |
| [Dolphin](https://github.com/dolphin-emu/dolphin) | The emulator Slippi is built on, and a great example of emulator netplay | [dolphin-emu.org](https://dolphin-emu.org) |

Research papers used as reference:

- Yérom-David Bromberg, Jérémie Decouchant, Manon Sourisseau and François Taïani. [*Formalizing Rollback Netcodes for Robust and Real-Time Client-Server Architectures*](https://drops.dagstuhl.de/storage/00lipics/lipics-vol361-opodis2025/LIPIcs.OPODIS.2025.11/LIPIcs.OPODIS.2025.11.pdf). OPODIS 2025, LIPIcs vol. 361, article 11. [doi:10.4230/LIPIcs.OPODIS.2025.11](https://doi.org/10.4230/LIPIcs.OPODIS.2025.11)
- Lior Diler, Sami Dalil and Marion Mota. [*Hybrid Prediction for Games' Rollback Netcode*](https://dl.acm.org/doi/fullHtml/10.1145/3532719.3543199). SIGGRAPH '22 Posters, ACM, 2022. [doi:10.1145/3532719.3543199](https://doi.org/10.1145/3532719.3543199)

## What it does

- **Opens straight into the lobby.** No emulator menus: type a nickname, pick your ROM, then Host or Join.
- **Connect codes.** The host gets a code like `PKMN-4821` to send to friends. Joining by address works too.
- **2 to 4 players.** The host is always Player 1; everyone else becomes Player 2, 3 or 4 in the order they joined.
- **Rollback netcode.** Your own button presses show up right away, and the game quietly corrects itself when a friend's input arrives late. Input delay is picked automatically from everyone's ping, and the host can change it. Every player gets the same delay.
- **Checks before you play.** The lobby makes sure everyone has the exact same ROM and a matching version of the app.
- **Encrypted.** Match traffic is encrypted, and the lobby shows a code both sides can compare.
- **Rejoin.** If a player drops out, the match keeps going and they can rejoin from the start screen.
- **Settings that matter.** Controller, sound and video setup are in Settings. Graphics use the GLideN64 plugin, set up for you.
- **Bug reports in one click.** "Save logs for a bug report" on the start screen saves a zip to your Desktop. Logs are also written to the `Logs` folder next to `Project64.exe`.

## Supported games

Only these games are offered, and every player needs the same file:

| Game | Players |
| --- | --- |
| Pokemon Stadium 2 | 2 to 4 |
| Pokemon Stadium (any release except the Japanese one) | 2 to 4 |
| Pokemon Puzzle League | 2 only |
| Minigame Master 64 (current build only, checked by exact file) | 2 to 4 |

## Requirements

- Windows 10 or 11
- A graphics card with OpenGL 3.3 (for GLideN64)
- A controller (or keyboard)
- Your own copy of a supported game. No ROMs are included or provided.

## Problems and feedback

Report bugs on the [issues page](https://github.com/gmnickel7/project64-rollback-netplay/issues). Please attach the zip from "Save logs for a bug report" from every player in the match.

## For developers

- Netplay design and code notes: [Docs/netplay.md](Docs/netplay.md) and [Docs/netplay-4p.md](Docs/netplay-4p.md)
- Lobby UI: [Docs/lobby-ui.md](Docs/lobby-ui.md)
- Connect-code server: [Docs/connect-code-server.md](Docs/connect-code-server.md)
- Building: [Docs/BUILDING.md](Docs/BUILDING.md) (upstream Project64), then `Source\Script\package_netplay.cmd` makes the zip. The netplay app is a 32-bit build.
- Main branch: `netplay-v2-4p`.

Third-party code used by this app: [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [GLideN64](https://github.com/gonetz/GLideN64), [Duktape](https://duktape.org/), [7-Zip](https://7-zip.org/), [zlib](https://zlib.net/), [libpng](http://libpng.org/pub/png/libpng.html), [discord-rpc](https://github.com/discord/discord-rpc), [Windows Template Library](https://wtl.sourceforge.io/) and DirectX headers, each under its own license.

## License

Like Project64, this fork is free software under the GNU General Public License, version 2. See [license.md](./license.md). Project64 is made by Zilmar and the [Project64 contributors](https://github.com/project64/project64/graphs/contributors); this fork is not an official Project64 release.
