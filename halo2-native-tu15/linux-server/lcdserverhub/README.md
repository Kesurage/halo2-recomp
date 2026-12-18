# lcdserverhub

The screen hub for a Raspberry Pi with a **Waveshare 1.3inch LCD HAT** (ST7789 240x240, 5-way joystick, KEY1-3), shared by the game servers that run on that Pi. Today that's the **MvC2 room server** and the **Halo 2 Recomp server**.

The Pi boots into the hub, which lists every registered server and whether it's running. Picking one hands it the screen, so it shows its own stats and menus. "Back to the hub" in the server's menu, or its screen timing out, hands the screen back.

Left alone, the hub tours the servers. After 8 s with no key it shows each running server's stats screen for 15 s in turn, and a key pressed during a visit keeps that server on the screen. After 15 min with no key the screen goes off until the next key.

Plain C with no libraries. It talks to the hardware through `/dev/spidev0.0` and the GPIO character device.

## What's here

| File | What it is |
| --- | --- |
| `lcd_hub.h`, `lcd_hub.c` | The hardware (SPI and GPIO), plus the hand-off between programs: who holds the screen. Every server builds these in. |
| `lcd_hub_main.c` | The hub itself: the server list, the tour and the sleep. It runs as `lcd-hub`; a server may also carry it and run it as `lcd-hub` or with `--lcd-hub`. |
| `lcd_draw.h` | Drawing for 240x240: framebuffer, boxes, scaled DejaVu Sans Bold, comic lettering. |
| `lcd_font.h` | The font: the Latin-1 glyphs of DejaVu Sans Bold. `tools/make_font.py` makes it from a project's `menu_font.h`. |
| `lcdserverhub.cmake` | For a server's CMake build: `LCDSERVERHUB_DIR`, `LCDSERVERHUB_SOURCES` and the `lcd-hub` target. |
| `CMakeLists.txt` | Builds the hub on its own: `cmake -B build && cmake --build build`. |
| `install/lcd-hub-install.sh` | Installs the hub's service (systemd, else SysV init) and registers servers on it. |

Each server's own screens (its dashboard, menus and PIN lock) stay in that server's repo: `lcd_mvc2.c` in MvC2, `linux-server/lcd_hat.c` in Halo 2.

## Using it in a server

Each server keeps a copy of this repo by **git subtree**, so its builds and releases need nothing extra:

```sh
git subtree add  --prefix <path>/lcdserverhub https://github.com/dalves408/lcdserverhub.git main --squash   # once
git subtree pull --prefix <path>/lcdserverhub https://github.com/dalves408/lcdserverhub.git main --squash   # to update
```

Make changes here, then pull them into each server. Never edit a server's copy.

In the server's CMake:

```cmake
include(${CMAKE_CURRENT_SOURCE_DIR}/lcdserverhub/lcdserverhub.cmake)
target_sources(myserver PRIVATE ${LCDSERVERHUB_SOURCES})
target_include_directories(myserver PRIVATE ${LCDSERVERHUB_DIR})
```

In the server's code:
- Call `lcd_hub_start("<id>", "<name>", idle)` once.
- Call `lcd_hub_poll(rot)` every pass of the screen loop, and draw and read keys only while it returns 1.
- When `lcd_hub_taken_ms()` changes, show the dashboard, lit.
- Leave with `lcd_hub_home(0)` from a "Back to the hub" menu row, or `lcd_hub_home(1)` (dark) when the screen times out.
- If the server injects test keys, call `lcd_hub_touch()` for them as well.

To carry the hub in the server's own program, call `lcd_hub_main(argc, argv)` when it's started as `lcd-hub` or with `--lcd-hub`.

In the server's installer, when the LCD is on:

```sh
sh lcd-hub-install.sh install <path to lcd-hub> --user <account for SysV init>
sh lcd-hub-install.sh register <id> "<name>" <service> <accent RRGGBB>
# and on uninstall, or with the LCD off:
sh lcd-hub-install.sh unregister <id>      # the hub goes too when no server is left
```

The script uses systemd whenever the machine runs it (`/run/systemd/system`), even when the server itself was installed for SysV init. Without systemd it writes `/etc/init.d/lcd-hub` and enables it with update-rc.d, chkconfig or rc-update; when none of those exist, it makes the `rc?.d` links itself.

`lcd_hub.h` has the full API and the protocol notes.

## Settings

`/etc/lcd-hub.conf`, all optional:

```
rotate=180        # the HAT mounted the other way round
timeout=900       # seconds without a key before the screen goes off (0 = never)
tour_after=8      # seconds on the hub before the tour (0 = no tour)
tour_each=15      # seconds per server in the tour
```

## Protocol

Each program listens on the abstract Unix socket `@lcd-hub/<id>`; the hub's id is `hub`. Requests and answers are one ASCII line each:

| Request | Answer |
| --- | --- |
| `INFO` | `OK <holding 0/1> <name>` |
| `TAKE` | `OK` or `ERR <why>`: take the screen, lit |
| `TAKE dark` | Take it with the screen off |
| `TAKE visit` | Take it for a tour visit; the hub's later `GIVE` gets `OK` unless a key was pressed during the visit |
| `GIVE` | `OK` (released) or `BUSY` |

A server that doesn't know `TAKE visit` answers `ERR`, and the tour skips it.

## Testing without the hardware

- `LCD_HUB_SIM=1` runs everything except the screen and the keys.
- `LCD_HUB_DIR=<folder>` sets the hub's test hook. A file `input` in that folder holds key names (`k1 k2 k3 up down left right press`, and `shot`, which saves `shot<N>.ppm`).
- `LCD_HUB_ID` and `LCD_HUB_NAME` run a second copy of a server under another id.

## Font

`lcd_font.h` holds bitmaps of DejaVu Sans Bold. Its licence is in the file's header (https://dejavu-fonts.github.io/License.html).
