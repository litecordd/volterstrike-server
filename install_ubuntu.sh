#!/usr/bin/env bash
# =====================================================================================
#  VOLTER STRIKE - always-on server for everybody (VPS with Ubuntu 22.04 / 24.04 or Debian 12)
#
#  1) copy the whole VolterStrike_Server folder to the VPS (WinSCP / scp)
#  2) on the VPS:   cd VolterStrike_Server/deploy
#                   sudo bash install_ubuntu.sh                    -> http://IP:8080
#                   sudo bash install_ubuntu.sh play.example.ru    -> + https://play.example.ru
#     (the domain must already point to the VPS IP - a free one: duckdns.org)
#
#  The server then runs 24/7, starts by itself after a reboot and restarts if it ever crashes.
#  Your PC can be switched off.
# =====================================================================================
set -e
DOMAIN="${1:-}"
PORT=8080
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/.." && pwd)"
DIR=/opt/volterstrike

if [ "$(id -u)" != "0" ]; then echo "Run as root:  sudo bash install_ubuntu.sh $DOMAIN"; exit 1; fi
[ -f "$SRC/vs_server.c" ] || { echo "vs_server.c not found in $SRC"; exit 1; }

echo "== 1/5  packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -y
apt-get install -y gcc libc6-dev ufw curl python3 ca-certificates

echo "== 2/5  build the server"
id -u volter >/dev/null 2>&1 || useradd --system --home-dir "$DIR" --shell /usr/sbin/nologin volter
mkdir -p "$DIR/data"
install -m 644 "$SRC/vs_server.c" "$DIR/vs_server.c"
[ -f "$SRC/VolterStrike.html" ] && install -m 644 "$SRC/VolterStrike.html" "$DIR/VolterStrike.html"
gcc -O2 -o "$DIR/vs_server" "$DIR/vs_server.c"
# accounts from an older install or from your PC (put accounts.txt next to vs_server.c to move them)
[ -f "$SRC/accounts.txt" ] && [ ! -f "$DIR/data/accounts.txt" ] && cp "$SRC/accounts.txt" "$DIR/data/"

if [ -n "$DOMAIN" ]; then ADDR="https://$DOMAIN"; else
  IP=$(curl -4 -s -m 5 https://api.ipify.org || hostname -I | awk '{print $1}')
  ADDR="http://$IP:$PORT"
fi
# the browser version served by the VPS and the Yandex archive both point to this server
if [ -f "$DIR/VolterStrike.html" ]; then
  sed -i "s|window.VS_DEFAULT_SERVER = \"[^\"]*\";|window.VS_DEFAULT_SERVER = \"$ADDR\";|" "$DIR/VolterStrike.html"
  if [ -n "$DOMAIN" ]; then
    tmp_html=$(mktemp); cp "$SRC/VolterStrike.html" "$tmp_html"
    python3 "$HERE/make_yandex.py" "$tmp_html" "$ADDR" "$DIR/VolterStrike_Yandex.zip" && rm -f "$tmp_html"
  fi
fi
chown -R volter:volter "$DIR"

echo "== 3/5  systemd service (24/7, autostart, auto-restart)"
cat > /etc/systemd/system/volterstrike.service <<UNIT
[Unit]
Description=Volter Strike game server
After=network-online.target
Wants=network-online.target

[Service]
User=volter
Group=volter
WorkingDirectory=$DIR
ExecStart=$DIR/vs_server --public --port $PORT --data $DIR/data
Restart=always
RestartSec=3
LimitNOFILE=4096
NoNewPrivileges=true
ProtectSystem=full
ProtectHome=true
PrivateTmp=true

[Install]
WantedBy=multi-user.target
UNIT
systemctl daemon-reload
systemctl enable volterstrike >/dev/null
systemctl restart volterstrike

echo "== 4/5  firewall"
ufw allow OpenSSH >/dev/null
ufw allow $PORT/tcp >/dev/null
if [ -n "$DOMAIN" ]; then ufw allow 80/tcp >/dev/null; ufw allow 443/tcp >/dev/null; fi
ufw --force enable >/dev/null

if [ -n "$DOMAIN" ]; then
  echo "== 5/5  HTTPS for $DOMAIN (Caddy, free Let's Encrypt certificate)"
  if ! command -v caddy >/dev/null 2>&1; then
    apt-get install -y debian-keyring debian-archive-keyring apt-transport-https gnupg
    curl -1sLf 'https://dl.cloudsmith.io/public/caddy/stable/gpg.key' | gpg --dearmor --yes -o /usr/share/keyrings/caddy-stable-archive-keyring.gpg
    curl -1sLf 'https://dl.cloudsmith.io/public/caddy/stable/debian.deb.txt' > /etc/apt/sources.list.d/caddy-stable.list
    chmod o+r /usr/share/keyrings/caddy-stable-archive-keyring.gpg /etc/apt/sources.list.d/caddy-stable.list
    apt-get update -y
    apt-get install -y caddy
  fi
  cat > /etc/caddy/Caddyfile <<CADDY
$DOMAIN {
    encode gzip
    reverse_proxy 127.0.0.1:$PORT
}
CADDY
  systemctl enable caddy >/dev/null
  systemctl restart caddy
else
  echo "== 5/5  no domain given - HTTPS skipped (needed for Yandex Games: run again with a domain)"
fi

sleep 1
if curl -s -m 3 "http://127.0.0.1:$PORT/api/ping" | grep -q vs; then OK="RUNNING"; else OK="NOT ANSWERING - see: journalctl -u volterstrike -n 50"; fi
HOSTPART=${ADDR#*://}; HOSTPART=${HOSTPART%%/*}
EXEADDR="$HOSTPART"
cat <<DONE

=====================================================================
  VOLTER STRIKE SERVER: $OK
=====================================================================
  Browser version for everybody:   $ADDR
  Windows / macOS:   put this line into server.txt next to the game:
                     $EXEADDR
DONE
if [ -n "$DOMAIN" ]; then cat <<DONE
  Yandex Games archive (server already inside):
                     $ADDR/VolterStrike_Yandex.zip
DONE
fi
cat <<DONE

  Log:       journalctl -u volterstrike -f
  Restart:   systemctl restart volterstrike
  Stop:      systemctl stop volterstrike
  Accounts:  $DIR/data/accounts.txt
  Update:    copy the new folder and run this script again (accounts stay)
=====================================================================
DONE
