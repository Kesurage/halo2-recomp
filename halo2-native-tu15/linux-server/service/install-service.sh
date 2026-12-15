#!/bin/sh
# Installs the Halo 2 Recomp dedicated server as a headless service: systemd where it runs, else SysV init.
# Run as root from the server folder (h2server, halo2_import, halo2_mappack, patches/, webui/, service/):
#
#   sudo ./service/install-service.sh [--dir /srv/halo2] [--user halo2] [--name "My Halo 2 Server"]
#                                     [--iso /path/Halo2.iso] [--mappack-iso /path/MapPack.iso] [--no-start]
#                                     [--init systemd|sysv] [--no-firewall] [--lcd]
#   sudo ./service/install-service.sh --uninstall      (keeps the install folder: game files, settings, profiles)
#
# Puts the program in /opt/h2server, makes the user and the install folder, writes /etc/default/h2server (only
# when there is none yet: an update keeps your settings), opens UDP 30740 (System Link) and TCP 8080 (web page) when
# ufw or firewalld is on, and enables and starts the service.
set -e
DIR=/srv/halo2 USER_NAME=halo2 NAME= ISO= MPISO= START=1 UNINSTALL=0 INIT= FIREWALL=1 LCD=0
while [ $# -gt 0 ]; do
    case "$1" in
        --dir) DIR=$2; shift ;;
        --user) USER_NAME=$2; shift ;;
        --name) NAME=$2; shift ;;
        --iso) ISO=$2; shift ;;
        --mappack-iso) MPISO=$2; shift ;;
        --no-start) START=0 ;;
        --no-firewall) FIREWALL=0 ;;           # leave ufw / firewalld alone
        --lcd) LCD=1 ;;                         # Raspberry Pi: a Waveshare 1.3inch LCD HAT shows the server's status
        --init) INIT=$2; shift ;;              # systemd or sysv (default: systemd if it is running)
        --uninstall) UNINSTALL=1 ;;
        -h|--help) sed -n '2,14p' "$0"; exit 0 ;;
        *) echo "unknown option: $1 (--help)"; exit 2 ;;
    esac
    shift
done
[ "$(id -u)" = 0 ] || { echo "Run this as root (sudo)."; exit 1; }
SRC=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
OPT=/opt/h2server
if [ -z "$INIT" ]; then if [ -d /run/systemd/system ]; then INIT=systemd; else INIT=sysv; fi; fi
case "$INIT" in systemd|sysv) ;; *) echo "--init: systemd or sysv"; exit 2 ;; esac

if [ $UNINSTALL = 1 ]; then
    if [ $INIT = systemd ]; then
        systemctl disable --now h2server 2>/dev/null || true
        rm -f /etc/systemd/system/h2server.service; systemctl daemon-reload
    else
        /etc/init.d/h2server stop 2>/dev/null || true
        if command -v update-rc.d >/dev/null; then update-rc.d -f h2server remove
        elif command -v chkconfig >/dev/null; then chkconfig --del h2server
        elif command -v rc-update >/dev/null; then rc-update del h2server default; fi
        rm -f /etc/init.d/h2server
    fi
    rm -rf "$OPT"
    echo "Removed the service and $OPT. Kept /etc/default/h2server and the install folder."
    exit 0
fi

[ -x "$SRC/h2server" ] || { echo "No h2server in $SRC: run this from the server folder."; exit 1; }

# the program
was_running=0
if [ $INIT = systemd ] && systemctl is-active --quiet h2server 2>/dev/null; then was_running=1; systemctl stop h2server; fi
if [ $INIT = sysv ] && [ -x /etc/init.d/h2server ] && /etc/init.d/h2server status >/dev/null 2>&1; then was_running=1; /etc/init.d/h2server stop; fi
mkdir -p "$OPT"
for f in h2server halo2_import halo2_mappack; do [ -f "$SRC/$f" ] && install -m 755 "$SRC/$f" "$OPT/$f"; done
install -m 755 "$SRC/service/h2server-service" "$OPT/h2server-service"
for d in patches webui profile-template; do [ -d "$SRC/$d" ] && { rm -rf "${OPT:?}/$d"; cp -r "$SRC/$d" "$OPT/$d"; }; done
ln -sf "$OPT/h2server" /usr/local/bin/h2server

# the user and the install folder
if ! id "$USER_NAME" >/dev/null 2>&1; then
    if command -v useradd >/dev/null; then useradd --system --home-dir "$DIR" --no-create-home --shell /usr/sbin/nologin "$USER_NAME"
    else adduser -S -H -h "$DIR" -s /sbin/nologin "$USER_NAME"; fi     # BusyBox / Alpine
    echo "Made the user $USER_NAME."
fi
mkdir -p "$DIR/data"
chown "$USER_NAME:" "$DIR" "$DIR/data"
chown -R "$USER_NAME:" "$DIR/data"

# settings
if [ ! -f /etc/default/h2server ]; then
    mkdir -p /etc/default
    sed -e "s|^H2_DIR=.*|H2_DIR=$DIR|" -e "s|^H2_USER=.*|H2_USER=$USER_NAME|" "$SRC/service/h2server.default" > /etc/default/h2server
    [ -n "$NAME" ] && echo "H2_SERVER_NAME=\"$NAME\"" >> /etc/default/h2server
    [ -n "$ISO" ] && echo "H2_GAME_ISO=\"$ISO\"" >> /etc/default/h2server
    [ -n "$MPISO" ] && echo "H2_MAPPACK_ISO=\"$MPISO\"" >> /etc/default/h2server
    chmod 600 /etc/default/h2server     # it may hold the web password
    echo "Wrote /etc/default/h2server."
else
    echo "Kept /etc/default/h2server (your settings)."
fi

# --lcd: the Waveshare 1.3inch LCD HAT on a Raspberry Pi: SPI on, the user in the spi and gpio groups, H2_LCD=1
if [ $LCD = 1 ]; then
    CFG=/boot/firmware/config.txt; [ -f $CFG ] || CFG=/boot/config.txt
    if [ -f $CFG ] && ! grep -q '^dtparam=spi=on' $CFG; then
        printf '\n[all]\ndtparam=spi=on\n' >> $CFG
        echo "Turned SPI on in $CFG: reboot once for the screen."
    fi
    for g in spi gpio; do getent group $g >/dev/null && usermod -aG $g "$USER_NAME"; done
    if grep -q '^#\?H2_LCD=' /etc/default/h2server; then sed -i 's/^#\?H2_LCD=.*/H2_LCD=1/' /etc/default/h2server
    else echo "H2_LCD=1" >> /etc/default/h2server; fi
    echo "LCD HAT status screen on (H2_LCD=1 in /etc/default/h2server)."
fi

# the firewall: System Link (UDP 30740) and the web page (TCP 8080) in, when ufw or firewalld is on
if [ $FIREWALL = 1 ]; then
    if command -v ufw >/dev/null && grep -q '^ENABLED=yes' /etc/ufw/ufw.conf 2>/dev/null; then
        ufw allow 30740/udp comment 'Halo 2 Recomp System Link' >/dev/null && ufw allow 8080/tcp comment 'Halo 2 Recomp server web page' >/dev/null \
            && echo "Opened UDP 30740 and TCP 8080 in ufw."
    elif command -v firewall-cmd >/dev/null && systemctl is-active --quiet firewalld 2>/dev/null; then
        firewall-cmd --permanent --add-port=30740/udp >/dev/null && firewall-cmd --permanent --add-port=8080/tcp >/dev/null \
            && firewall-cmd --reload >/dev/null && echo "Opened UDP 30740 and TCP 8080 in firewalld."
    fi
fi

# the service
if [ $INIT = systemd ]; then
    sed -e "s|^User=.*|User=$USER_NAME|" -e "s|^Group=.*|Group=$(id -gn "$USER_NAME")|" \
        -e "s|^Environment=H2_DIR=.*|Environment=H2_DIR=$DIR|" "$SRC/service/h2server.service" > /etc/systemd/system/h2server.service
    systemctl daemon-reload
    systemctl enable h2server >/dev/null 2>&1
    [ $START = 1 ] || [ $was_running = 1 ] && systemctl restart h2server
    echo "Installed the systemd service h2server (starts with the system)."
    echo "  systemctl status h2server    journalctl -u h2server -f    sudo -u $USER_NAME H2_DIR=$DIR h2server console"
else
    install -m 755 "$SRC/service/h2server.init" /etc/init.d/h2server
    if command -v update-rc.d >/dev/null; then update-rc.d h2server defaults >/dev/null
    elif command -v chkconfig >/dev/null; then chkconfig --add h2server
    elif command -v rc-update >/dev/null; then rc-update add h2server default
    else echo "No update-rc.d/chkconfig/rc-update: link /etc/init.d/h2server into your runlevels by hand."; fi
    [ $START = 1 ] || [ $was_running = 1 ] && /etc/init.d/h2server start
    echo "Installed the SysV init script /etc/init.d/h2server (starts with the system)."
    echo "  /etc/init.d/h2server status    tail -f $DIR/data/logs/service.log    sudo -u $USER_NAME H2_DIR=$DIR h2server console"
fi
echo "The web page: http://<this machine's address>:8080/ (with no password yet, the first visit asks you to create one)."
