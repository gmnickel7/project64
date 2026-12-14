#!/bin/sh
# Installs the Rollback N64 connect-code server on a fresh Ubuntu or Debian
# server and keeps it running (systemd). Run as root, one line:
#   curl -fsSL https://raw.githubusercontent.com/gmnickel7/project64-rollback-netplay/netplay-v2-4p/Source/NetplayServer/install.sh | sudo sh
# Running it again updates the server to the latest code. After this, the
# server keeps itself up to date with no one logged in:
#  - Ubuntu security patches install every night (unattended-upgrades), and
#    the machine reboots at the quiet hour when a patch needs it.
#  - The server code is fetched from the same branch every night and on each
#    boot; it is rebuilt and restarted only when the code changed.
# Quiet hour: 11:00 UTC (3 AM Pacific in winter, 4 AM in summer). Change it
# with NETPLAY_QUIET_UTC=HH (whole hours, UTC).
set -e
Repo=${NETPLAY_REPO:-https://github.com/gmnickel7/project64-rollback-netplay.git}
Branch=${NETPLAY_BRANCH:-netplay-v2-4p}
Port=${NETPLAY_PORT:-51065}
Dir=/opt/rollback-n64
Quiet=${NETPLAY_QUIET_UTC:-11}
case "$Quiet" in [0-9]|[01][0-9]|2[0-3]) ;; *) echo "NETPLAY_QUIET_UTC must be an hour, 0-23" >&2; exit 1 ;; esac
Hour=${Quiet#0}
Quiet=$(printf '%02d' "$Hour")
# OS patches install 30 minutes before the quiet hour, code updates 30 after
PatchAt=$(printf '%02d:30' $(( (Hour + 23) % 24 )))

# Build tools, only when missing (a rerun doesn't touch apt). Waits up to
# 15 minutes for Ubuntu's automatic updates, which hold apt's lock after boot.
if ! command -v g++ >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1; then
    apt-get -o DPkg::Lock::Timeout=900 update -qq
    DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=900 install -y -qq g++ git ca-certificates >/dev/null
fi

# Automatic OS security patches (Ubuntu/Debian)
if ! dpkg -s unattended-upgrades >/dev/null 2>&1; then
    apt-get -o DPkg::Lock::Timeout=900 update -qq
    DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=900 install -y -qq unattended-upgrades >/dev/null
fi
cat > /etc/apt/apt.conf.d/20auto-upgrades <<'APT'
APT::Periodic::Update-Package-Lists "1";
APT::Periodic::Unattended-Upgrade "1";
APT::Periodic::AutocleanInterval "7";
APT
# Reboot time is the server's local time; convert from the quiet hour in UTC
RebootAt=$(date -d "$Quiet:00 UTC" +%H:%M 2>/dev/null || echo "$Quiet:00")
cat > /etc/apt/apt.conf.d/52rollback-n64-upgrades <<APT
// Written by the Rollback N64 server installer
Unattended-Upgrade::Automatic-Reboot "true";
Unattended-Upgrade::Automatic-Reboot-Time "$RebootAt";
Unattended-Upgrade::Remove-Unused-Kernel-Packages "true";
Unattended-Upgrade::Remove-Unused-Dependencies "true";
APT
# Install patches just before the quiet hour, not at Ubuntu's default time
# (06:00 server time, which is evening play time in the Americas)
mkdir -p /etc/systemd/system/apt-daily-upgrade.timer.d
cat > /etc/systemd/system/apt-daily-upgrade.timer.d/rollback-n64.conf <<UNIT
[Timer]
OnCalendar=
OnCalendar=*-*-* $PatchAt:00 UTC
RandomizedDelaySec=0
UNIT

# Only the files the server needs, not the whole emulator
rm -rf "$Dir/src"
mkdir -p "$Dir"
git clone -q --depth 1 --branch "$Branch" --filter=blob:none --sparse "$Repo" "$Dir/src"
cd "$Dir/src"
git sparse-checkout set Source/NetplayServer Source/Project64-core/N64System/Netplay
sh Source/NetplayServer/build.sh
install -m 755 Source/NetplayServer/netplay-server /usr/local/bin/rollback-n64-server

id rollback-n64 >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin rollback-n64
cat > /etc/systemd/system/rollback-n64-server.service <<UNIT
[Unit]
Description=Rollback N64 connect-code server
After=network-online.target

[Service]
ExecStart=/usr/local/bin/rollback-n64-server $Port
User=rollback-n64
Restart=always
RestartSec=2
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true

[Install]
WantedBy=multi-user.target
UNIT
# On each boot and every night, fetch the latest server code. Rebuild and
# restart only when it changed; a failed update (such as no network yet)
# keeps the installed server.
cat > /usr/local/bin/rollback-n64-update <<'UPDATE'
#!/bin/sh
cd /opt/rollback-n64/src || exit 0
Old=$(git rev-parse HEAD 2>/dev/null)
git fetch -q --depth 1 origin && git reset -q --hard FETCH_HEAD || exit 0
New=$(git rev-parse HEAD)
if [ "$Old" = "$New" ] && [ -x /usr/local/bin/rollback-n64-server ]; then
    echo "Server code unchanged ($New)"
    exit 0
fi
sh Source/NetplayServer/build.sh || exit 0
install -m 755 Source/NetplayServer/netplay-server /usr/local/bin/rollback-n64-server
echo "Server updated to $New"
# At boot the server isn't running yet and starts after this; otherwise restart it
if systemctl is-active --quiet rollback-n64-server; then
    systemctl --no-block restart rollback-n64-server
fi
exit 0
UPDATE
chmod 755 /usr/local/bin/rollback-n64-update
cat > /etc/systemd/system/rollback-n64-update.service <<UNIT
[Unit]
Description=Update the Rollback N64 connect-code server
Wants=network-online.target
After=network-online.target
Before=rollback-n64-server.service

[Service]
Type=oneshot
ExecStart=/usr/local/bin/rollback-n64-update
TimeoutStartSec=600

[Install]
WantedBy=multi-user.target
UNIT
cat > /etc/systemd/system/rollback-n64-update.timer <<UNIT
[Unit]
Description=Nightly update of the Rollback N64 connect-code server

[Timer]
OnCalendar=*-*-* $Quiet:30:00 UTC
Persistent=true

[Install]
WantedBy=timers.target
UNIT
systemctl daemon-reload
systemctl enable -q rollback-n64-update
systemctl enable -q --now rollback-n64-update.timer
systemctl restart apt-daily-upgrade.timer
systemctl enable -q rollback-n64-server
systemctl restart rollback-n64-server

# Oracle's Ubuntu images block incoming ports with iptables; open ours
if command -v iptables >/dev/null 2>&1 && ! iptables -C INPUT -p udp --dport "$Port" -j ACCEPT 2>/dev/null; then
    iptables -I INPUT 1 -p udp --dport "$Port" -j ACCEPT
    if command -v netfilter-persistent >/dev/null 2>&1; then
        netfilter-persistent save >/dev/null 2>&1 || true
    fi
fi

sleep 1
systemctl --no-pager --lines=3 status rollback-n64-server | head -n 5
Ip=$(curl -fsS4 --max-time 5 https://ifconfig.me 2>/dev/null || echo "this server's public IP")
echo
echo "Done. In Rollback N64, Settings > Netplay > connect-code server: $Ip"
echo "Security patches install nightly at $PatchAt UTC (reboot at $RebootAt server time if a patch needs it);"
echo "server code updates nightly at $Quiet:30 UTC and on every boot."
echo "Also allow UDP port $Port in your cloud provider's firewall (Oracle: the subnet's security list)."
