# Running the dedicated server as a headless service

The Linux server (`h2server`) runs with no desktop: no window, no tray, no sound device, no GPU.
`install-service.sh` sets it up to start with the system, as a **systemd** service where systemd
runs (Debian, Ubuntu, Raspberry Pi OS, Fedora, Arch...) and as a **SysV init** script elsewhere
(Devuan, Slackware, Alpine/OpenRC, older systems). It works the same on x86-64 PCs and on 64-bit
ARM (Raspberry Pi 3/4/5 with a 64-bit OS).

## Install

From the server folder (the unpacked `h2server-linux-<arch>.tar.gz`):

```sh
sudo ./service/install-service.sh --name "My Halo 2 Server" --iso /path/to/Halo2.iso --mappack-iso /path/to/MapPack.iso
```

This puts the program in `/opt/h2server`, makes the user `halo2` and the install folder `/srv/halo2`,
writes the settings file `/etc/default/h2server`, and starts the server. On the first start it sets up
`game_files/` from your disc image (a few minutes). Instead of the disc images you can copy
`game_files/` from a Halo 2 Recomp install into `/srv/halo2/` before starting.

If ufw or firewalld is on, it opens UDP 30740 (System Link) and TCP 8080 (the web page); `--no-firewall`
leaves the firewall alone. Other firewalls: open those two ports yourself, or players will not see the server.

Options: `--dir <folder>`, `--user <name>`, `--no-start`.

Raspberry Pi with a Waveshare 1.3inch LCD HAT: add `--lcd` and the screen shows the server's address, players,
bots, CPU and memory use (KEY1 turns it off and on). It turns SPI on (reboot once) and adds the user to the spi and
gpio groups. `[lcd] rotate=180` in `server.ini` for a HAT mounted upside down. Running it again updates the program and keeps
your settings. `--uninstall` removes the service and `/opt/h2server` and keeps the install folder.

## Use

| | systemd | SysV init |
|---|---|---|
| Start / stop | `sudo systemctl start h2server` / `stop` | `sudo /etc/init.d/h2server start` / `stop` |
| Running? | `systemctl status h2server` | `/etc/init.d/h2server status` |
| Log | `journalctl -u h2server -f` | `tail -f /srv/halo2/data/logs/service.log` |
| Console | `sudo -u halo2 H2_DIR=/srv/halo2 h2server console` | same |

Stopping sends SIGTERM: the server writes its logs and quits (a match in progress ends).

## Settings

`/etc/default/h2server`: install folder, user, server name, disc images, web page password and port,
extra arguments. The server's own settings (playlist, bots, options) are in `/srv/halo2/data/server.ini`.

The web page runs on port 8080 (`http://<server address>:8080/`). With no password set, the first visit asks you to
create one (from a device on your own network); it is saved in `server.ini`. You can also set it beforehand:
`H2_WEB_PASSWORD=` in `/etc/default/h2server`, or `[web] password=` in `server.ini`.

Players on the same network see the server in System Link. Over a VPN (Tailscale, ZeroTier, NetBird),
see the main README's VPN section.

## Files

| File | Installed as |
|---|---|
| `h2server.service` | `/etc/systemd/system/h2server.service` |
| `h2server.init` | `/etc/init.d/h2server` |
| `h2server.default` | `/etc/default/h2server` (first install only) |
| `h2server-service` | `/opt/h2server/h2server-service`, the start script both use |
