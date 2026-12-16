# Running the dedicated server as a headless service

The Linux server (`h2server`) runs with no desktop: no window, no tray, no sound device, no GPU.
`install-service.sh` sets it up to start with the system, as a **systemd** service where systemd
runs (Debian, Ubuntu, Raspberry Pi OS, Fedora, Arch...) and as a **SysV init** script elsewhere
(Devuan, Slackware, Alpine/OpenRC, older systems). It works the same on x86-64 PCs and on 64-bit
ARM (Raspberry Pi 3/4/5 with a 64-bit OS).

## Install

### From the AppImage

`Halo2-Server-x86_64.AppImage` (PCs) or `Halo2-Server-aarch64.AppImage` (Raspberry Pi 3/4/5 with 64-bit
Raspberry Pi OS) from the release page. Make it executable (`chmod +x Halo2-Server-*.AppImage`), then:

- **On a desktop**: open it. Setup's window finds your disc images, asks for the server's name and options, and
  installs.
- **With no desktop** (Raspberry Pi OS Lite, a server, over SSH): put your disc images beside the AppImage and run

  ```sh
  ./Halo2-Server-aarch64.AppImage --install-service
  ```

  (or `./Halo2-Server-x86_64.AppImage --install-service`). It asks for your password (sudo), installs the
  service, sets up the game files from the disc images where they are (no copy is made) and prints the web page's
  address on your local network and VPN. Every option below goes on the same line, for example
  `--install-service --name "My Halo 2 Server" --iso /path/to/Halo2.iso`.
- **Raspberry Pi with the Waveshare 1.3inch LCD HAT**: the screen is not found by itself (the HAT has no ID
  chip), so turn it on when you install:

  ```sh
  ./Halo2-Server-aarch64.AppImage --install-service --lcd
  ```

  Forgot it? Run the same line again: it keeps your game files and settings and turns the screen on.
- Remove: `--uninstall-service` removes the service and the program and keeps the install folder (game files,
  saves, settings); `--purge-service` removes everything (see Remove below).

### From the package

Unpack `h2server-linux-<arch>.tar.gz` and run `./setup` in it (or double-click **Halo 2 Server Setup**):

- **On a desktop** (Raspberry Pi OS with desktop, or any Linux desktop): Setup's window opens. It finds your disc
  images (beside the package, or choose them), asks for the server's name, the firewall and, on a Pi, the LCD HAT
  (tick it if the screen is fitted),
  and installs the service with a progress bar; it asks for your password when it needs administrator rights.
- **With no desktop** (Raspberry Pi OS Lite, a server, over SSH): nothing is asked. `./setup` runs
  `service/install-service.sh` as root with the disc images found beside the package or in the current folder, sets
  up the game files with their progress in the terminal, and starts the service. Options go on the same line:
  `./setup --name "My Halo 2 Server" --iso /path/to/Halo2.iso`. With the LCD HAT: `./setup --lcd`.

Or run the installer directly, from the server folder:

```sh
sudo ./service/install-service.sh --name "My Halo 2 Server" --iso /path/to/Halo2.iso --mappack-iso /path/to/MapPack.iso
```

The disc images: `--iso` / `--mappack-iso` name them wherever they are. Without them, any disc image in the
server folder or in the folder you run the installer from is used: put your Halo 2 disc image (and the Map Pack's,
optional) beside the server and run just `sudo ./service/install-service.sh`. The server tells which disc is which.
The images are used where they are, never copied: if the service's user cannot read one there (a home folder),
the installer sets the game files up from it as root.

This puts the program in `/opt/h2server`, makes the user `halo2` and the install folder `/srv/halo2`,
writes the settings file `/etc/default/h2server`, and starts the server. On the first start it sets up
`game_files/` from your disc image (a few minutes; the installer does it right away and shows the progress,
`--no-setup` leaves it to the service). Instead of the disc images you can copy
`game_files/` from a Halo 2 Recomp install into `/srv/halo2/` before starting.

If ufw or firewalld is on, it opens UDP 30740-30747 (System Link; a game on the same PC as the server uses the next port up) and TCP 8080 (the web page); `--no-firewall`
leaves the firewall alone. Other firewalls: open those two ports yourself, or players will not see the server.

Options: `--dir <folder>`, `--user <name>`, `--no-start`.

**Raspberry Pi with a Waveshare 1.3inch LCD HAT: add `--lcd`** (it is never turned on by itself) and the screen shows the server's address, players,
bots, CPU and memory use, and its menus change the server's settings: the joystick's up and down move, KEY1 opens or changes, KEY2 goes back, KEY3 goes home and locks the admin menus (a 4-direction PIN unlocks them; pressed again on the locked home screen it turns the screen off). It turns SPI on (reboot once) and adds the user to the spi and
gpio groups. `[lcd] rotate=180` in `server.ini` for a HAT mounted upside down. Running it again updates the program and keeps
your settings. `--uninstall` removes the service and `/opt/h2server` and keeps the install folder.

## Remove

```sh
sudo ./service/install-service.sh --purge        # or: ./Halo2-Server-aarch64.AppImage --purge-service
```

removes everything: the service, the program, the install folder (game files, saves, profiles, logs),
`/etc/default/h2server`, the service's user and the firewall openings. It lists what goes and asks you to type
`yes` (`--yes` skips the question). Disc images outside the install folder are kept.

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
