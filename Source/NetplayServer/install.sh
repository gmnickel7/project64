#!/bin/sh
# Installs the Rollback N64 connect-code server on a fresh Ubuntu or Debian
# server and keeps it running (systemd). Run as root, one line:
#   curl -fsSL https://raw.githubusercontent.com/gmnickel7/project64-rollback-netplay/netplay-v2-4p/Source/NetplayServer/install.sh | sudo sh
# Running it again updates the server to the latest code. After this, a
# reboot also updates it (from the same branch) before the server starts.
set -e
Repo=${NETPLAY_REPO:-https://github.com/gmnickel7/project64-rollback-netplay.git}
Branch=${NETPLAY_BRANCH:-netplay-v2-4p}
Port=${NETPLAY_PORT:-51065}
Dir=/opt/rollback-n64

# Build tools, only when missing (a rerun doesn't touch apt). Waits up to
# 15 minutes for Ubuntu's automatic updates, which hold apt's lock after boot.
if ! command -v g++ >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1; then
    apt-get -o DPkg::Lock::Timeout=900 update -qq
    DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=900 install -y -qq g++ git ca-certificates >/dev/null
fi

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
# On each boot, fetch and build the latest server first (a failed update,
# such as no network yet, keeps the installed one)
cat > /usr/local/bin/rollback-n64-update <<'UPDATE'
#!/bin/sh
cd /opt/rollback-n64/src || exit 0
git fetch -q --depth 1 origin && git reset -q --hard FETCH_HEAD || exit 0
sh Source/NetplayServer/build.sh && install -m 755 Source/NetplayServer/netplay-server /usr/local/bin/rollback-n64-server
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
systemctl daemon-reload
systemctl enable -q rollback-n64-update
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
echo "Also allow UDP port $Port in your cloud provider's firewall (Oracle: the subnet's security list)."
