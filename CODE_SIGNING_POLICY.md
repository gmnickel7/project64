# Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

This policy covers the Windows downloads of **Project64 Netplay** (also called Rollback N64), the online rollback netplay build of Project64 published from this repository:

- 2-player build: [Project64-Netplay.zip](https://github.com/gmnickel7/project64/releases/download/netplay-latest/Project64-Netplay.zip) (release `netplay-latest`, built from the `rollback-prototype` branch)
- Up to 4 players (test build): [Project64-Netplay.zip](https://github.com/gmnickel7/project64/releases/download/netplay-v2-latest/Project64-Netplay.zip) (release `netplay-v2-latest`, built from the `netplay-v2-4p` branch)

This repository is a [GitHub fork](https://github.com/project64/project64) of Project64. The netplay code (lobby, rollback, connect-code server and the networking around them) is maintained here. Everything else comes from upstream Project64 and keeps its own license and credits.

## What gets signed

- Only `Project64.exe`, built from this repository's source by the GitHub Actions workflow [`.github/workflows/netplay-package.yml`](.github/workflows/netplay-package.yml) on GitHub-hosted runners.
- Nothing built on a personal computer is ever signed.
- Third-party binaries in the download (GLideN64, the audio, RSP and input plugins) stay unsigned.
- Every signing request is approved by hand before it is signed. Pull request builds are never signed.

## Team roles

| Role | Members |
| --- | --- |
| Committers and authors | [gmnickel7](https://github.com/gmnickel7) |
| Reviewers | [gmnickel7](https://github.com/gmnickel7) |
| Approvers | [gmnickel7](https://github.com/gmnickel7) |

Changes from anyone outside the team arrive as pull requests and are reviewed before they are merged. All team members use multi-factor authentication on GitHub and SignPath.

## Privacy policy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

What it sends, and only when you ask for it:

- **Hosting or joining a match.** When you click Host or Join, the app contacts the project's connect-code server to swap the two players' internet addresses, then talks directly to the other player (or through the server's relay if a direct link fails). It sends your nickname, the connect code, controller inputs, game settings needed for the compatibility check, and the host's save data for the game being played. The connect-code server keeps nothing on disk; its log lines hold the time and the connect code, never player addresses.
- **Bug reports.** "Save logs for a bug report" writes a zip to your Desktop. To include the server's side, it asks the connect-code server for its log lines about your recent connect codes. Nothing is uploaded; you choose whether to share the zip.
- **Upstream Project64 support code.** Only if you open Project64's support window and request or enter a support code does the app contact pj64-emu.com. See the [Project64 website](https://www.pj64-emu.com/) for its policy.
- **Discord Rich Presence.** If that option is turned on and Discord is running, the app tells the local Discord client which game is playing. Discord's handling is covered by the [Discord privacy policy](https://discord.com/privacy).

Logs written to the `Logs` folder next to `Project64.exe` stay on your computer.
