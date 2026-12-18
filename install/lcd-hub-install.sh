#!/bin/sh
# lcd-hub-install.sh: the LCD HAT hub's service, and the game servers registered on it. Run as root; a game server's
# own installer calls it (Halo 2 Recomp: install-service.sh --lcd; MvC2 room: its installer with the LCD on).
#
#   lcd-hub-install.sh install <lcd-hub program> [--user <name>]
#       Puts the program in /usr/local/bin/lcd-hub and runs it as the lcd-hub service from boot (systemd, else SysV
#       init; --user is the account SysV runs it as, which needs the spi and gpio groups; systemd uses a dynamic user).
#       systemd is used whenever it runs (/run/systemd/system), even if the server itself was installed for SysV.
#   lcd-hub-install.sh register <id> <name> <service> [<accent RRGGBB>]
#       Lists a server on the hub: /etc/lcd-hub.d/<id>.conf. <service> is its systemd or SysV service name.
#   lcd-hub-install.sh unregister <id>
#       Takes it off; with no server left, the hub's service and program go too.
#
# /etc/lcd-hub.conf (optional): rotate=180, timeout=<seconds before the screen goes off, default 900, 0 = never>,
# tour_after=<seconds on the hub before it shows each server's screen in turn, default 8, 0 = no tour>,
# tour_each=<seconds per server, default 15>.
set -e
BIN=/usr/local/bin/lcd-hub UNIT=/etc/systemd/system/lcd-hub.service INITD=/etc/init.d/lcd-hub REG=/etc/lcd-hub.d
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then INIT=systemd; else INIT=sysv; fi
[ "$(id -u)" = 0 ] || { echo "lcd-hub-install.sh: run it as root"; exit 1; }

# SysV with none of update-rc.d, chkconfig or rc-update (minimal Debian-style systems): the rc links by hand
rc_root() { if [ -d /etc/rc.d/rc2.d ]; then echo /etc/rc.d; else echo /etc; fi; }
rc_links() {   # add | remove
    r=$(rc_root)
    for n in 2 3 4 5; do [ -d "$r/rc$n.d" ] && { rm -f "$r/rc$n.d/S85lcd-hub"; [ "$1" = add ] && ln -s "$INITD" "$r/rc$n.d/S85lcd-hub"; }; done
    for n in 0 1 6; do [ -d "$r/rc$n.d" ] && { rm -f "$r/rc$n.d/K15lcd-hub"; [ "$1" = add ] && ln -s "$INITD" "$r/rc$n.d/K15lcd-hub"; }; done
    return 0
}

# the registered servers' services, so the hub starts first and holds the screen from boot
befores() {
    for f in "$REG"/*.conf; do
        [ -f "$f" ] && sed -n 's/^service=\(.*\)$/\1/p' "$f"
    done | tr '\n' ' '
}

write_unit() {
    groups=; for g in spi gpio; do getent group $g >/dev/null && groups="$groups${groups:+ }$g"; done
    before=; for s in $(befores); do before="$before${before:+ }$s.service"; done
    cat > "$UNIT" <<UNIT
# The LCD HAT's hub: the game servers on this Pi's screen, from boot (lcd-hub-install.sh; the servers register in
# $REG). Settings: /etc/lcd-hub.conf (see lcd-hub-install.sh).
[Unit]
Description=LCD HAT hub (the game servers on this Pi's screen)
${before:+Before=$before
}
[Service]
ExecStart=$BIN
DynamicUser=yes
${groups:+SupplementaryGroups=$groups
}RuntimeDirectory=lcd-hub
Restart=always
RestartSec=2
StandardInput=null
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes

[Install]
WantedBy=multi-user.target
UNIT
}

write_initd() {
    run_as=$1
    cat > "$INITD" <<INIT
#!/bin/sh
# The LCD HAT's hub: the game servers on this Pi's screen, from boot (lcd-hub-install.sh).
### BEGIN INIT INFO
# Provides:          lcd-hub
# Required-Start:    \$remote_fs \$syslog
# Required-Stop:     \$remote_fs \$syslog
# X-Start-Before:    $(befores)
# Default-Start:     2 3 4 5
# Default-Stop:      0 1 6
# Short-Description: LCD HAT hub
### END INIT INFO
# chkconfig: 2345 85 15

BIN=$BIN
USER=$run_as
RUN=/run/lcd-hub
PIDFILE=\$RUN/hub.pid
LOG=/var/log/lcd-hub.log
INIT
    cat >> "$INITD" <<'INIT'
running() { [ -s "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; }
start() {
    if running; then echo "lcd-hub is already running"; return 0; fi
    mkdir -p "$RUN" && chown "$USER" "$RUN"; touch "$LOG" && chown "$USER" "$LOG"
    SETSID=; command -v setsid >/dev/null 2>&1 && SETSID=setsid
    $SETSID su -s /bin/sh "$USER" -c "echo \$\$ > '$PIDFILE'; exec $BIN >> '$LOG' 2>&1" < /dev/null > /dev/null 2>&1 &
    i=0; while [ $i -lt 20 ] && ! running; do sleep 0.2 2>/dev/null || sleep 1; i=$((i + 1)); done
    running && echo "lcd-hub started"
}
stop() { if running; then kill -TERM "$(cat "$PIDFILE")"; sleep 1; fi; rm -f "$PIDFILE"; }
case "$1" in
    start) start ;; stop) stop ;; restart|force-reload) stop; start ;;
    status) if running; then echo "lcd-hub is running"; else echo "lcd-hub is not running"; exit 3; fi ;;
    *) echo "usage: $0 start|stop|restart|status"; exit 2 ;;
esac
INIT
    chmod 755 "$INITD"
}

case "$1" in
install)
    from=$2; run_as=nobody
    [ -n "$from" ] && [ -f "$from" ] || { echo "usage: $0 install <lcd-hub program> [--user <name>]"; exit 2; }
    [ "$3" = --user ] && [ -n "$4" ] && run_as=$4
    cp -L "$from" "$BIN.new" && chmod 755 "$BIN.new" && mv -f "$BIN.new" "$BIN" \
        || { echo "Could not put the LCD hub in $BIN."; exit 1; }
    mkdir -p "$REG"
    if [ $INIT = systemd ]; then
        write_unit
        systemctl daemon-reload && systemctl enable lcd-hub >/dev/null 2>&1 && systemctl restart lcd-hub \
            || { echo "systemd could not start lcd-hub: systemctl status lcd-hub says why."; exit 1; }
        echo "LCD hub: $UNIT, on the screen from boot."
    else
        write_initd "$run_as"
        if command -v update-rc.d >/dev/null; then update-rc.d lcd-hub defaults >/dev/null 2>&1
        elif command -v chkconfig >/dev/null; then chkconfig --add lcd-hub >/dev/null 2>&1
        elif command -v rc-update >/dev/null; then rc-update add lcd-hub default >/dev/null 2>&1
        else rc_links add; fi
        "$INITD" restart >/dev/null
        echo "LCD hub: $INITD, on the screen from boot."
    fi
    ;;
register)
    id=$2 name=$3 service=$4 accent=${5:-3FA7E0}
    [ -n "$id" ] && [ -n "$name" ] && [ -n "$service" ] || { echo "usage: $0 register <id> <name> <service> [<accent>]"; exit 2; }
    mkdir -p "$REG"
    printf '%s\n' "# $name on the LCD HAT's hub (lcd-hub-install.sh register); see lcd_hub.h" \
        "id=$id" "name=$name" "service=$service" "accent=$accent" > "$REG/$id.conf"
    # the hub reads $REG every 2 s; the service's start order follows the list
    if [ $INIT = systemd ] && [ -f "$UNIT" ]; then write_unit; systemctl daemon-reload; fi
    ;;
unregister)
    id=$2
    [ -n "$id" ] || { echo "usage: $0 unregister <id>"; exit 2; }
    [ -f "$REG/$id.conf" ] && rm -f "$REG/$id.conf" && echo "Removed $REG/$id.conf."
    if ls "$REG"/*.conf >/dev/null 2>&1; then
        if [ $INIT = systemd ] && [ -f "$UNIT" ]; then write_unit; systemctl daemon-reload; fi
        exit 0
    fi
    if [ -f "$UNIT" ]; then
        systemctl disable --now lcd-hub >/dev/null 2>&1 || true
        rm -f "$UNIT"; systemctl daemon-reload; echo "Removed $UNIT."
    fi
    if [ -f "$INITD" ]; then
        "$INITD" stop >/dev/null 2>&1 || true
        if command -v update-rc.d >/dev/null; then update-rc.d -f lcd-hub remove >/dev/null 2>&1
        elif command -v chkconfig >/dev/null; then chkconfig --del lcd-hub >/dev/null 2>&1
        elif command -v rc-update >/dev/null; then rc-update del lcd-hub default >/dev/null 2>&1
        else rc_links remove; fi
        rm -f "$INITD"; echo "Removed $INITD."
    fi
    rm -f "$BIN"; rmdir "$REG" 2>/dev/null || true
    ;;
*)
    sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
    ;;
esac
