# Running the connect-code server

The server is a small UDP program (`Source/NetplayServer`). It introduces players to each other (each lobby costs a few hundred bytes every 5 seconds) and relays game packets only for pairs whose routers block direct packets, so a free VM is plenty: see "How many players" below.

## Oracle Cloud Always Free (no SSH needed)

1. Sign up for Oracle Cloud's free tier (a card is needed for identity checks; Always Free resources are not billed).
2. Compute > Instances > Create instance.
   - Image: Ubuntu (latest LTS). Shape: VM.Standard.E2.1.Micro (marked "Always Free").
   - Networking: create a new virtual cloud network with a public subnet, and keep "Assign a public IPv4 address" on.
   - Advanced options > Management > Initialization script > Paste cloud-init script:

     ```
     #!/bin/sh
     curl -fsSL https://raw.githubusercontent.com/gmnickel7/project64-rollback-netplay/netplay-v2-4p/Source/NetplayServer/install.sh | sh
     ```
   - Create. The script builds and starts the server a few minutes after the instance boots.
3. Networking > Virtual cloud networks > (the new network) > Security > the default security list > Add ingress rule: source CIDR `0.0.0.0/0`, IP protocol UDP, destination port `51065`.
4. Copy the instance's public IP address into Rollback N64: Settings > Netplay > connect-code server.

To update the server later, reboot the instance (Compute > Instances > the instance > Reboot): on each boot it fetches and builds the latest server from the branch before starting it. Servers installed before this was added need the `curl ... | sudo sh` line run once on the server (over SSH), or the instance recreated.

Caveat: Oracle can reclaim Always Free instances that stay nearly idle for 7 days (CPU, network and memory under 20%), which this server will be. Upgrading the account to Pay As You Go is reported to stop that while Always Free resources stay free; check Oracle's current terms.

## Any other Linux server

Ubuntu or Debian, as root: `curl -fsSL https://raw.githubusercontent.com/gmnickel7/project64-rollback-netplay/netplay-v2-4p/Source/NetplayServer/install.sh | sh`, then allow UDP port 51065 in the provider's firewall. `NETPLAY_PORT=... ` before `sh` picks another port.

The server keeps nothing on disk and logs only codes, never player addresses (`journalctl -u rollback-n64-server`). Each line has the UTC time and the code: registered, joiner introduced (and whether both share an internet address), relay in use and its traffic when it ends, lookups for unknown codes, refusals. Players' "Save logs for a bug report" zips ask the server for its lines about their recent codes, so the server's side comes with every report; to read it on the server itself: `sudo journalctl -u rollback-n64-server --since today > server-log.txt`.

## Windows, for local tests

`msbuild Source\NetplayServer\NetplayServer.vcxproj /p:Configuration=Release /p:Platform=Win32 /p:SolutionDir=<repo root>\` builds `netplay-server.exe` (a console window; Ctrl+C stops it). Point both copies at `127.0.0.1` in Settings > Netplay.

## How many players

Measured 2026-12-14 on a one-core Oracle Always Free VM (VM.Standard.A1.Flex, 1 OCPU), with every player relayed through the server (the heaviest case; normally most pairs connect directly and cost the server nothing during play):

| Players | Lobbies | Relayed traffic | Lost | Relay time (median / worst) | Server CPU |
| --- | --- | --- | --- | --- | --- |
| 30, mixed 2/3/4 | 10 | 2,400 packets/s, 3 Mbit/s each way | 0 of 143,998 | 0.06 / 3.4 ms | 2.7% of a core |
| 30, all behind one address | 10 | same | 0 of 72,000 | 3.1 ms worst | 2.5% |
| 30, double rate, 300-byte packets | 8 | 12.7 Mbit/s each way | 0 of 158,396 | 5.0 ms worst | 4.2% |
| 120, mixed | 40 | 9,600 packets/s | 0 of 287,996 | 0.23 / 8.3 ms | 9.3% |

To repeat it on a server: `sh Source/NetplayServer/build.sh stress`, start `./netplay-server 51066` (a port not open to the internet), then `./netplay-server-stress --port 51066 --players 30 --server-pid <pid>` (`--help` lists the options: lobby mix, packet rate and size, and whether players share addresses).

Limits against abuse, per internet address (`NetplayMatch.h`): 32 open lobbies, 64 relays, 30 wrong code guesses a minute, 120 joins a minute, 120 bug-report log requests a minute; in all, 1024 lobbies and 1024 relays. Joins that find a lobby don't use up the wrong-guess limit, so many players behind one address (a household, or a carrier that shares addresses) can play at once.
