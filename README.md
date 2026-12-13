<p align="center">
  <img src="./Docs/img/icon.png" alt="logo" width="200" />
</p>

# Project64

> **This fork adds online rollback netplay (Project64 Netplay, also called Rollback N64).**
> It is a fork of [project64/project64](https://github.com/project64/project64); everything below this box is upstream Project64's own README.
>
> - **What it does:** up to four players play Pokemon Stadium, Pokemon Stadium 2 and the homebrew Minigame Master 64 online, with rollback netcode. Players type a connect code to find each other; the host is player 1.
> - **Download (Windows, 32-bit):** [Project64-Netplay.zip](https://github.com/gmnickel7/project64-rollback-netplay/releases/download/netplay-latest/Project64-Netplay.zip), up to 4 players (a game can allow fewer). Unzip, start `Project64.exe` and read `Read me.txt`.
> - **Source:** branch `netplay-v2-4p` (up to 4 players; the old 2-player-only branch `rollback-prototype` is retired). Netplay docs: [Docs/netplay.md](Docs/netplay.md).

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

---

Project64 is a free and open-source emulator for the Nintendo 64 and Nintendo 64 Disk Drive written in C++ currently only for Windows (planned support for other platforms in the future).

  * [Features](#features)
  * [Screenshot](#screenshot)
  * [Installation](#installation)
  * [Supported requirements](#supported-requirements)
  * [Support](#support)
  * [Changelog](#changelog)
  * [Dependencies](#dependencies)
  * [Contributing](#contributing)
  * [Maintainers and contributors](#maintainers-and-contributors)
  * [Links](#links)
  * [License](#license)

## Features

- Development and debugging tools
- Save/load states
- Fullscreen
- Controller support
- Great language support
- Support for many popular N64 emulator plugins

## Screenshot

<p align="center">
  <img src="./Docs/img/screen.png" alt="screenshot" width="400" />
</p>

## Installation

Installer for the latest stable releases are available [here](https://www.pj64-emu.com/windows-downloads).

Download nightly builds [here](https://www.pj64-emu.com/nightly-builds).

AppVeyor (Windows x86/x64): [![Build status](https://ci.appveyor.com/api/projects/status/sbtwyhaexslyhgx3?svg=true
)](https://ci.appveyor.com/project/project64/project64/branch/develop)

*Side note: 64-bit builds are considered experimental and aren't currently supported*

## Supported requirements

* Operating system
  * 64-bit Windows 10 and 11
* CPU
  * 1GHz or faster Intel or AMD processor with at least SSE2 support
* RAM
  * 2GB or more
* Graphics card
  * DirectX 8 capable (Jabo's Direct3D8)
  * OpenGL 3.3 capable (Project64 Video)
  * OpenGL 3.3 capable (GLideN64)
  * OpenGL 3.3 capable (Angrylion's RDP Plus)
  * Vulkan 1.1 capable (Parallel-RDP)

<sub>Intel integrated graphics can have issues that are not present with Nvidia and AMD GPU's even when the requirements are met. Outdated drivers can also cause issues, so please update them!</sub>

## Support

For support, we ask all users read our [support document](./Docs/SUPPORT.md). Read this ***before*** opening issues.

Please join our [Discord server](https://discord.gg/Cg3zquF) for support, questions, etc.

## Changelog

If you would like to see a changelog that is available [here](./Docs/CHANGELOG.md).

## Dependencies

- [Duktape](https://duktape.org/): MIT license
- [7-Zip](https://7-zip.org/): LGPL+unRAR license
- [zlib](https://zlib.net/): zlib license
- [libpng](http://libpng.org/pub/png/libpng.html): libpng license
- [discord-rpc](https://github.com/discord/discord-rpc): MIT license
- DirectX: Copyright (C) Microsoft
- [Windows Template Library](https://wtl.sourceforge.io/): Common Public License

## Contributing

Contributions are always welcome!

If you want to contribute to this project, please click [here](https://github.com/project64/project64/blob/develop/Docs/BUILDING.md) to get more information on how to set up a local build environment.

See the [contributing](./.github/CONTRIBUTING.md) file for ways to get started.

## Maintainers and contributors

- [@Project64](https://www.github.com/project64) - Zilmar - current maintainer
- Jabo - Previous contributor
- Smiff - Previous contributor
- Gent - Previous contributor

Also see the list of [community contributors](https://github.com/project64/project64/contributors).

## Links
- [Website](https://pj64-emu.com)
- [Discord](https://discord.gg/Cg3zquF)

## License

![GitHub](https://img.shields.io/github/license/project64/project64)

Please see the [license](./license.md) for more details.
