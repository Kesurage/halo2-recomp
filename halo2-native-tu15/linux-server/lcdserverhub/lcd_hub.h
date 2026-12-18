/* lcd_hub.h - the Waveshare 1.3inch LCD HAT (ST7789 240x240 on SPI, a 5-way joystick and KEY1-3) shared by the
 * game servers on one Raspberry Pi, and the hub that hands it from one to another.
 *
 * From the lcdserverhub repo (github.com/dalves408/lcdserverhub), used by the MvC2 room server and the Halo 2 server
 * (each keeps a copy by git subtree): each server draws its own screens and keeps its own menus; this file owns the
 * hardware and who has it. Plain C, no libraries. Change it in the repo, never in one server's copy.
 *
 * The hub (the user, 2026-12-18: "have the Pi boot into the hub and show both servers ... when the device sleeps or
 * times out it goes back into the hub"):
 *   - The hub is its own small service (lcd-hub, id "hub"; lcd_hub_main.c), started at boot. It owns the screen
 *     whenever no server is in use: it lists the servers, and picking one hands it the screen.
 *   - A server leaves with lcd_hub_home(): from its menu ("Back to the hub", screen lit) or when its screen times out
 *     (dark: the hub stays dark until a key). If its service stops, the hub takes the screen back within 2 s.
 *   - With a hub installed, servers never take the screen on their own (they wait 20 s for a hub that is starting,
 *     then fall back to the rules below rather than leave the screen dark).
 *
 * Adding a server: build in lcd_hub.c (lcdserverhub.cmake), call lcd_hub_start() with its id, and lcd_hub_poll() in
 * its screen loop; register it at install (install/lcd-hub-install.sh register), which writes /etc/lcd-hub.d/<id>.conf:
 *       id=mvc2                    the hub socket's id
 *       name=MvC2 room             shown in the hub
 *       service=mvc2-lobby         its systemd unit (.service) or init script: "installed", and "running" in the hub
 *       accent=FCE420              its colour in the hub (RRGGBB)
 *
 * The hand-off underneath:
 *   - Each program that has the screen code on listens on the abstract Unix socket "@lcd-hub/<id>" (no file, any
 *     user; it needs the same network namespace as the others).
 *   - Only the one "holding" the screen has the SPI device and the GPIO lines open; the others wait.
 *   - lcd_hub_switch() lets the hardware go, then asks the other to TAKE it. If it does not answer OK in 3 s, the
 *     screen comes straight back here.
 *   - Without a hub: the screen goes to the one /etc/lcd-hub.conf names (home=<id>) when it runs; otherwise to the
 *     first server that starts. A home server that starts later asks the holder to GIVE it back (only when the
 *     holder's screen is idle: off, or on its dashboard). The hub is "home" whenever it runs.
 *
 * Tests: LCD_HUB_SIM=1 runs everything but the hardware (no screen, no keys); LCD_HUB_ID and LCD_HUB_NAME give
 * this copy another id and name, so two copies of one server can hand the screen back and forth.
 *
 * The protocol, one line each way (ASCII, "\n"): "INFO" -> "OK <holding 0|1> <display name>";
 * "TAKE" or "TAKE dark" (start with the screen off) -> "OK" | "ERR <why>"; "GIVE" -> "OK" | "BUSY".
 * "TAKE visit": the hub's idle tour (the user, 2026-12-18: after 8 s on the hub with no key, each server's stats screen
 * for 15 s in turn; the screen off after 15 min without a key). The server shows its dashboard as for any take; the
 * hub's GIVE takes it back unless a key was pressed during the visit (then the server keeps it, as if picked). */
#ifndef LCD_HUB_H
#define LCD_HUB_H

#include <stdint.h>

#define LCD_W 240
#define LCD_H 240

/* the keys, as lcd_keys() returns them (pressed = 1) */
enum { LCD_K1 = 1, LCD_K2 = 2, LCD_K3 = 4, LCD_UP = 8, LCD_DOWN = 16, LCD_LEFT = 32, LCD_RIGHT = 64, LCD_PRESS = 128 };

typedef struct {
    char id[16];            /* "mvc2", "halo2" */
    char name[32];          /* "MvC2 room", "Halo 2" */
    int installed;          /* its service is installed on this machine */
    int running;            /* it answers on its hub socket (its screen code is on) */
    int holding;            /* it has the screen now */
    int self;               /* this program */
    int active;             /* its service runs (even without the screen code: an older version) */
    uint32_t accent;        /* its colour in the hub, 0xRRGGBB */
} LcdHubServer;

/* Starts the hub for this server: id and display name. idle() says the screen may be taken without asking (it is
 * off, or on its dashboard); NULL is always idle. Returns 0 if the hub socket could not be made (another copy of this
 * server runs: then this one never takes the screen). */
int  lcd_hub_start(const char *id, const char *name, int (*idle)(void));

/* The screen loop calls this each pass: 1 = this server holds the screen (lcd_* below work), 0 = another one does
 * (draw nothing, read no keys). It takes the screen when asked (TAKE), when nobody has it, or at start when it is
 * home; it lets it go when asked (GIVE) and idle. rot: 0 or 180, applied when it takes it. */
int  lcd_hub_poll(int rot);
int  lcd_hub_holding(void);
/* the moment this server took the screen (0 = never): a server shows its dashboard, screen on, from then */
long lcd_hub_taken_ms(void);

/* Hands the screen to another server; 1 = it took it (this one stops drawing), 0 = it stays here (why). */
int  lcd_hub_switch(const char *id, char *why, int n);
/* The hub's idle tour: lend the screen to id (1 = it took it); take it back (1 = back here, 0 = a key was pressed
 * there so it stays, -1 = it did not answer); lcd_hub_recalled(): the last take was such a recall. lcd_hub_touch():
 * a key was pressed (lcd_keys() calls it; a server's test-hook keys may too). */
int  lcd_hub_visit(const char *id);
int  lcd_hub_recall(const char *id);
int  lcd_hub_recalled(void);
void lcd_hub_touch(void);
/* Back to the hub: 1 = the hub took the screen (dark: it stays off until a key); 0 = no hub runs. */
int  lcd_hub_home(int dark);
/* A hub runs here (or is installed and starting): servers then leave the screen to it. */
int  lcd_hub_has_hub(void);
/* The last take asked for the screen to stay dark (lcd_hub_home(1)). */
int  lcd_hub_taken_dark(void);
/* The hub's own program (lcd_hub_main.c): the screen loop with the server list. */
int  lcd_hub_main(int argc, char **argv);

/* Every server the hub knows, installed or running: returns how many; self, running and holding filled in. */
int  lcd_hub_servers(LcdHubServer *s, int max);
/* How many are installed on this machine (this one counts even when its service is not installed). */
int  lcd_hub_installed(void);

/* The hardware, while holding it. */
void     lcd_flush(const uint16_t *fb);    /* 240x240, RGB565, row by row */
unsigned lcd_keys(void);                    /* LCD_* bits; turned with the picture when rot is 180 */
void     lcd_backlight(int on);
void     lcd_rotate(int rot);               /* 0 or 180, now */
long     lcd_now_ms(void);

#endif
