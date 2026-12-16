/* lcd_hat.c - an optional status screen and admin menus for the Linux server: the Waveshare 1.3inch LCD HAT
 * (ST7789, 240x240, SPI) on a Raspberry Pi (the user, 2026-12-15). A dashboard first (status, scores, the
 * machine), then menus for nearly every server setting: the match, a quick map change, the playlist, players
 * and bans, bots, server settings, the screen, restart / reboot. Controls: see "the screens" below. It turns
 * itself off after [lcd] timeout= seconds without a press (default 300, 0 = never).
 *
 * On with server.ini [lcd] enabled=1, or H2_LCD=1 (0 turns it off). [lcd] rotate=180 for a HAT mounted upside
 * down. Needs SPI on (dtparam=spi=on in /boot/firmware/config.txt) and the user in the spi and gpio groups
 * (install-service.sh --lcd does both). No libraries: /dev/spidev0.0 and the GPIO character device.
 *
 * Pins (BCM): DC 25, RST 27, BL 24, CS CE0; KEY1 21, KEY2 20, KEY3 16, joystick up 6, down 19, left 5,
 * right 26, press 13 (active low, pulled up here). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include "lcd_hat.h"
#include "../linux-game/menu_font.h"   /* DejaVu Sans Bold at 48 px, scaled down here */

#define W 240
#define H 240
enum { PIN_DC = 25, PIN_RST = 27, PIN_BL = 24, PIN_KEY1 = 21 };
/* the keys read: KEY1 first (bit 0), then KEY2, KEY3 and the joystick up, down, left, right, press */
static const unsigned s_key_pins[] = { PIN_KEY1, 20, 16, 6, 19, 5, 26, 13 };
#define KEYS ((int)(sizeof s_key_pins / sizeof s_key_pins[0]))
static int s_timeout = 300;

static int s_spi = -1, s_out = -1, s_in = -1, s_rot;
static uint16_t s_fb[W * H];
static uint8_t s_tx[W * H * 2];

/* ---- GPIO (character device, v2) ---- */
static int gpio_lines(int chip, const unsigned *pins, int n, int out)
{
    struct gpio_v2_line_request r;
    int i;
    memset(&r, 0, sizeof r);
    for (i = 0; i < n; i++) r.offsets[i] = pins[i];
    r.num_lines = (unsigned)n;
    snprintf(r.consumer, sizeof r.consumer, "h2server-lcd");
    r.config.flags = out ? GPIO_V2_LINE_FLAG_OUTPUT : (GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_BIAS_PULL_UP);
    if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &r) < 0) return -1;
    return r.fd;
}
static void gpio_set(int bit, int on)          /* bit: 0 DC, 1 RST, 2 BL */
{
    struct gpio_v2_line_values v = { (uint64_t)(on != 0) << bit, 1ull << bit };
    ioctl(s_out, GPIO_V2_LINE_SET_VALUES_IOCTL, &v);
}
static unsigned keys_down(void)                /* bit 0 KEY1, then the rest of s_key_pins */
{
    struct gpio_v2_line_values v = { 0, (1ull << KEYS) - 1 };
    if (s_in < 0 || ioctl(s_in, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0) return 0;
    return (unsigned)~v.bits & ((1u << KEYS) - 1);   /* active low */
}

/* ---- ST7789 ---- */
static void spi_write(const uint8_t *p, size_t n)
{
    while (n) {                                /* spidev takes 4096 bytes a transfer by default */
        size_t k = n > 4096 ? 4096 : n;
        struct spi_ioc_transfer t;
        memset(&t, 0, sizeof t);
        t.tx_buf = (uintptr_t)p;
        t.len = (uint32_t)k;
        if (ioctl(s_spi, SPI_IOC_MESSAGE(1), &t) < 0) return;
        p += k; n -= k;
    }
}
static void lcd_cmd(uint8_t c, const uint8_t *d, size_t n)
{
    gpio_set(0, 0); spi_write(&c, 1);
    if (n) { gpio_set(0, 1); spi_write(d, n); }
}
#define CMD(c, ...) do { static const uint8_t d_[] = { __VA_ARGS__ }; lcd_cmd(c, d_, sizeof d_); } while (0)

static void lcd_init(void)
{
    struct timespec ms10 = { 0, 10000000 }, ms120 = { 0, 120000000 };
    uint8_t mad;
    gpio_set(1, 1); nanosleep(&ms10, NULL); gpio_set(1, 0); nanosleep(&ms10, NULL); gpio_set(1, 1);
    nanosleep(&ms120, NULL);
    /* Waveshare's 1.3inch HAT orientation (0x70); 180 degrees for a HAT mounted the other way round (then the
     * panel's 320-line memory needs an 80-pixel offset, see lcd_flush) */
    mad = s_rot == 180 ? 0xB0 : 0x70;
    lcd_cmd(0x36, &mad, 1);
    CMD(0x3A, 0x05);                           /* 16-bit colour */
    CMD(0xB2, 0x0C, 0x0C, 0x00, 0x33, 0x33);
    CMD(0xB7, 0x35);
    CMD(0xBB, 0x19);
    CMD(0xC0, 0x2C);
    CMD(0xC2, 0x01);
    CMD(0xC3, 0x12);
    CMD(0xC4, 0x20);
    CMD(0xC6, 0x0F);
    CMD(0xD0, 0xA4, 0xA1);
    CMD(0xE0, 0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23);
    CMD(0xE1, 0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23);
    lcd_cmd(0x21, NULL, 0);                    /* inversion: IPS */
    lcd_cmd(0x11, NULL, 0);                    /* out of sleep */
    nanosleep(&ms120, NULL);
    lcd_cmd(0x29, NULL, 0);                    /* on */
}
static void lcd_flush(void)
{
    int i, xo = s_rot == 180 ? 80 : 0;
    uint8_t ca[4] = { (uint8_t)(xo >> 8), (uint8_t)xo, (uint8_t)((xo + W - 1) >> 8), (uint8_t)(xo + W - 1) };
    uint8_t ra[4] = { 0, 0, 0, H - 1 };
    for (i = 0; i < W * H; i++) { s_tx[i * 2] = (uint8_t)(s_fb[i] >> 8); s_tx[i * 2 + 1] = (uint8_t)s_fb[i]; }
    lcd_cmd(0x2A, ca, 4);
    lcd_cmd(0x2B, ra, 4);
    lcd_cmd(0x2C, NULL, 0);
    gpio_set(0, 1);
    spi_write(s_tx, sizeof s_tx);
}

/* ---- drawing ---- */
static uint16_t rgb(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F)); }
static void fill(int x0, int y0, int x1, int y1, uint32_t c)
{
    uint16_t v = rgb(c);
    int x, y;
    for (y = y0 < 0 ? 0 : y0; y < y1 && y < H; y++)
        for (x = x0 < 0 ? 0 : x0; x < x1 && x < W; x++) s_fb[y * W + x] = v;
}
static void put(int x, int y, uint32_t c, int a)
{
    uint16_t d;
    int r, g, b;
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    if (a > 255) a = 255;
    d = s_fb[y * W + x];
    r = ((d >> 11) & 31) * 255 / 31; g = ((d >> 5) & 63) * 255 / 63; b = (d & 31) * 255 / 31;
    r += (((int)(c >> 16 & 255) - r) * a) / 255;
    g += (((int)(c >> 8 & 255) - g) * a) / 255;
    b += (((int)(c & 255) - b) * a) / 255;
    s_fb[y * W + x] = rgb((uint32_t)(r << 16 | g << 8 | b));
}
static const MfGlyph *glyph(unsigned c)
{
    if (c >= 32 && c <= 126) return &mf_glyphs[c - 32];
    if (c >= 160 && c <= 255) return &mf_glyphs[95 + c - 160];
    return &mf_glyphs['?' - 32];
}
static float text_w(const char *s, float px)
{
    float w = 0, k = px / MF_PX;
    for (; *s; s++) w += glyph((unsigned char)*s)->adv4 * 0.25f * k;
    return w;
}
/* the glyphs scaled from 48 px with a box filter (as linux_menu.c) */
static float text(float x, int top, const char *s, float px, uint32_t c)
{
    float k = px / MF_PX;
    for (; *s; s++) {
        const MfGlyph *g = glyph((unsigned char)*s);
        if (g->w && g->h) {
            float gx = x + g->x * k, gy = top + g->y * k;
            int tx0 = (int)floorf(gx), ty0 = (int)floorf(gy), tx1 = (int)ceilf(gx + g->w * k), ty1 = (int)ceilf(gy + g->h * k);
            int tx, ty;
            const uint8_t *bits = mf_bits + g->off;
            for (ty = ty0; ty < ty1; ty++)
                for (tx = tx0; tx < tx1; tx++) {
                    float sx0 = (tx - gx) / k, sy0 = (ty - gy) / k, sx1 = (tx + 1 - gx) / k, sy1 = (ty + 1 - gy) / k;
                    int ix0 = (int)floorf(sx0), iy0 = (int)floorf(sy0), ix1 = (int)ceilf(sx1), iy1 = (int)ceilf(sy1), ix, iy;
                    float sum = 0, area = 0;
                    for (iy = iy0; iy < iy1; iy++)
                        for (ix = ix0; ix < ix1; ix++) {
                            float ox = fminf(sx1, ix + 1.0f) - fmaxf(sx0, (float)ix);
                            float oy = fminf(sy1, iy + 1.0f) - fmaxf(sy0, (float)iy);
                            if (ox <= 0 || oy <= 0) continue;
                            area += ox * oy;
                            if (ix >= 0 && iy >= 0 && ix < g->w && iy < g->h) sum += bits[iy * g->w + ix] * ox * oy;
                        }
                    if (area > 0) put(tx, ty, c, (int)(sum / area + 0.5f));
                }
        }
        x += g->adv4 * 0.25f * k;
    }
    return x;
}
/* shortened with ".." to fit the width */
static void text_fit(int x, int top, int maxw, const char *s, float px, uint32_t c)
{
    char b[64];
    size_t n;
    snprintf(b, sizeof b, "%s", s);
    for (n = strlen(b); n > 2 && text_w(b, px) > maxw; n--) { b[n - 3] = '.'; b[n - 2] = '.'; b[n - 1] = 0; }
    text(x, top, b, px, c);
}
static void bar(int x, int y, int w, int h, double pct, uint32_t on)
{
    int f = (int)(w * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100.0 + 0.5);
    fill(x, y, x + w, y + h, 0x1E2A3A);
    fill(x, y, x + f, y + h, on);
}

/* ---- the machine ---- */
static void lan_ip(char *out, size_t n)
{
    struct ifaddrs *ifs = NULL, *f;
    snprintf(out, n, "no network");
    if (getifaddrs(&ifs)) return;
    for (f = ifs; f; f = f->ifa_next) {     /* wired first, then any other */
        const unsigned char *ip;
        if (!f->ifa_addr || f->ifa_addr->sa_family != AF_INET) continue;
        ip = (const unsigned char *)&((struct sockaddr_in *)f->ifa_addr)->sin_addr;
        if (ip[0] == 127 || (ip[0] == 100 && ip[1] >= 64 && ip[1] < 128)) continue;   /* loopback, Tailscale */
        snprintf(out, n, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        if (!strncmp(f->ifa_name, "eth", 3) || !strncmp(f->ifa_name, "en", 2)) break;
    }
    freeifaddrs(ifs);
}
static double cpu_pct(void)
{
    static unsigned long long last_idle, last_total;
    unsigned long long v[8] = { 0 }, idle, total = 0;
    double p = -1;
    int i;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) == 8) {
        for (i = 0; i < 8; i++) total += v[i];
        idle = v[3] + v[4];
        if (last_total && total > last_total) p = 100.0 * (1.0 - (double)(idle - last_idle) / (double)(total - last_total));
        last_idle = idle; last_total = total;
    }
    fclose(f);
    return p;
}
static double mem_pct(long *used_mb, long *total_mb)
{
    char k[64];
    long v, tot = 0, avail = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    while (fscanf(f, "%63s %ld kB", k, &v) == 2) {
        if (!strcmp(k, "MemTotal:")) tot = v;
        else if (!strcmp(k, "MemAvailable:")) avail = v;
    }
    fclose(f);
    if (tot <= 0 || avail < 0) return -1;
    *used_mb = (tot - avail) / 1024; *total_mb = tot / 1024;
    return 100.0 * (double)(tot - avail) / (double)tot;
}
static int cpu_temp(void)
{
    int t = -1;
    FILE *f = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
    if (f) { if (fscanf(f, "%d", &t) != 1) t = -1; fclose(f); }
    return t < 0 ? -1 : (t + 500) / 1000;
}
static void ts_ip(char *out, size_t n)           /* the Tailscale address (100.64.0.0/10), if any */
{
    struct ifaddrs *ifs = NULL, *f;
    out[0] = 0;
    if (getifaddrs(&ifs)) return;
    for (f = ifs; f; f = f->ifa_next) {
        const unsigned char *ip;
        if (!f->ifa_addr || f->ifa_addr->sa_family != AF_INET) continue;
        ip = (const unsigned char *)&((struct sockaddr_in *)f->ifa_addr)->sin_addr;
        if (ip[0] == 100 && ip[1] >= 64 && ip[1] < 128) { snprintf(out, n, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]); break; }
    }
    freeifaddrs(ifs);
}
static long uptime_s(void)
{
    double u = 0;
    FILE *f = fopen("/proc/uptime", "r");
    if (f) { if (fscanf(f, "%lf", &u) != 1) u = 0; fclose(f); }
    return (long)u;
}
static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

/* ===================== the screens: a dashboard, then menus =====================
 * The user, 2026-12-15: nearly every setting from the HAT's own controls; a quick-look dashboard it starts on and
 * returns to; menus for the match, the playlist, moderation, a quick map change, bots, server, screen, system.
 *
 * Controls (the joystick on the left, KEY1-3 on the right, top to bottom):
 *   joystick   up / down move, press opens / picks; left / right only inside an editor (a number, a name, Yes or
 *              No, the PIN pad), never to enter or leave a screen (the user, 2026-12-15)
 *   KEY1       enter / change / OK (as the joystick's press; in the name editor: save)
 *   KEY2       back one screen, or cancel a prompt
 *   KEY3       home, admin locked; on the locked dashboard: screen off (the user, 2026-12-15)
 *   (joystick press in the name editor: delete a letter; on the PIN pad: clear)
 * Any key wakes the screen; the dashboard comes back after 90 s without a key in the menus. With the HAT upside down
 * ([lcd] rotate=180) the joystick turns with the picture. */
#define C_BG   0x0B1220
#define C_BAR  0x16314F
#define C_SEL  0x24507F
#define C_DIM  0x8FA8C8
#define C_TXT  0xFFFFFF
#define C_ACC  0x3FA7E0
#define C_WARN 0xE0533F
#define C_OK   0x2E9E5B
#define C_GOLD 0xE0B040

enum { B_K1 = 1, B_K2 = 2, B_K3 = 4, B_UP = 8, B_DOWN = 16, B_LEFT = 32, B_RIGHT = 64, B_PRESS = 128 };

enum { S_DASH, S_MAIN, S_MATCH, S_QMAP, S_QTYPE, S_QWHEN, S_LIST, S_ENTRY, S_PICKTYPE, S_PICKMAP, S_PLAYERS,
       S_PLAYER, S_BANS, S_BOTS, S_SERVER, S_SCREEN, S_SYSTEM, S_NET, S_QR };

/* what a row does when picked */
enum { T_NONE, T_OPEN, T_START, T_END, T_SKIP, T_LOCK, T_MINP, T_DELAY, T_COUNT, T_SHUFFLE, T_ENTRY, T_ADD,
       T_E_NOW, T_E_NEXT, T_E_ENDNOW, T_E_TYPE, T_E_MAP, T_E_SCORE, T_E_TIME, T_E_UP, T_E_DOWN, T_E_DEL, T_PICK,
       T_PLAYER, T_KICK, T_BAN, T_BAN_ROW, T_BOTS, T_BOTLIMIT, T_HOST, T_BOTNAME, T_NAME, T_SCORE, T_TIME, T_WEB,
       T_WEBPORT, T_RELOAD, T_TIMEOUT, T_ROTATE, T_OFF, T_RESTART, T_REBOOT, T_POWEROFF, T_Q_NOW, T_Q_AFTER, T_Q_ENDNOW,
       T_UNLOCK, T_LOCKNOW, T_SETPIN };

typedef struct { int id, sel, top; } Frame;
typedef struct { char label[48], value[32]; int tag, arg, open, lock; uint32_t color; } Item;

static Frame s_stack[12];
static int s_depth;
static Item s_items[72];
static int s_nitems;
static char s_title[40];
static int s_page;                              /* the dashboard's page */
static int s_bl = 1;

/* ---- the admin PIN (the user, 2026-12-15) ----
 * Everything that only shows something is open to anyone at the HAT; every change (settings, playlist, moderation,
 * the map, restarts, reboot, shutdown, the web page's sign-in QR) asks for the admin PIN first: four joystick
 * directions (up / down / left / right). With no PIN set yet the first change asks for a new one, twice. Unlocked
 * stays unlocked until the screen goes off (its timeout, "Turn off now"), KEY3 (home), or the menu's "Lock
 * admin now" (the user, 2026-12-15). Five wrong tries wait
 * 30 s. Kept in server.ini [lcd] pin= as a salted hash (only 256 codes exist: it keeps the code out of plain
 * sight, the HAT's wait after wrong tries is the real guard). Delete the pin= line to set a new one. */
static int s_unlocked;
static Item s_pending;                          /* the row that asked for the PIN: done once it is right */
static int s_has_pending, s_pin_bad;
static long s_pin_wait_until;
static void pin_hash(const char *code, char *out, size_t n)
{
    static const char salt[] = "h2-lcd-admin-pin:";
    uint64_t h = 1469598103934665603ull;
    const char *p;
    int r;
    for (r = 0; r < 1000; r++) {               /* FNV-1a, a few rounds */
        for (p = salt; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
        for (p = code; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
    }
    snprintf(out, n, "%016llx", (unsigned long long)h);
}
static int pin_set(void)
{
    char v[40];
    return h2_server_ini_str("lcd", "pin", "", v, sizeof v) && strlen(v) == 16;
}

/* the server's state, read for each drawing */
static H2LcdInfo s_info;
static int s_ready;
static H2LcdSettings s_set;
static char s_pl[64][160];
static int s_pln, s_plat, s_plnext;
static char s_maps[64][32], s_types[64][32];
static int s_nmaps, s_ntypes;
static H2LcdPlayer s_players[16];
static int s_nplayers;
static char s_bannames[32][24];
static int s_nbans;

/* picks carried between screens */
static int s_entry, s_pslot;
static char s_pname[24], s_qmap[32], s_qtype[32];

/* the editor on top of a list: a number, a choice, a name, a yes / no */
enum { E_NONE, E_NUM, E_CHOICE, E_TEXT, E_CONFIRM, E_PIN };
static struct {
    int kind, tag, arg, val, min, max, step, cur;
    const char *const *choices;
    char title[48], text[20];
} s_ed;

static char s_toast[96];
static long s_toast_until;

static void toast(const char *fmt, ...)
{
    va_list a;
    char *nl;
    va_start(a, fmt);
    vsnprintf(s_toast, sizeof s_toast, fmt, a);
    va_end(a);
    if ((nl = strchr(s_toast, '\n')) != NULL) *nl = 0;
    s_toast_until = now_ms() + 3000;
}
/* a console command; its reply's first line as the toast */
static void run(const char *fmt, ...)
{
    char line[200], out[2048], *p = out;
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    out[0] = 0;
    h2_server_cmd(line, out, sizeof out);
    while (*p == ' ' || *p == '\n') p++;
    if (*p == 1) { char *q = strchr(p, 2); p = q ? q + 1 : p + 1; }   /* a question back: show it as it is */
    toast("%s", *p ? p : "Done.");
}

/* ---- the playlist as lines "type | map | host | score=N | time=M | o.." ---- */
static int split_entry(const char *line, char f[][64], int max)
{
    int n = 0;
    const char *p = line;
    while (n < max) {
        const char *bar = strchr(p, '|');
        int len = bar ? (int)(bar - p) : (int)strlen(p);
        while (len && (*p == ' ')) { p++; len--; }
        while (len && p[len - 1] == ' ') len--;
        snprintf(f[n], 64, "%.*s", len, p);
        n++;
        if (!bar) break;
        p = bar + 1;
    }
    return n;
}
static void join_entry(char f[][64], int n, char *out, int on)
{
    int i, o = 0;
    out[0] = 0;
    for (i = 0; i < n && o < on - 1; i++) if (f[i][0]) o += snprintf(out + o, on - o, "%s%s", o ? " | " : "", f[i]);
}
static int entry_num(char f[][64], int n, const char *key)   /* score= / time=; -1 when not set */
{
    int i;
    size_t kl = strlen(key);
    for (i = 3; i < n; i++) if (!strncasecmp(f[i], key, kl)) return atoi(f[i] + kl);
    return -1;
}
static int entry_set_num(char f[][64], int n, const char *key, int v)
{
    int i;
    size_t kl = strlen(key);
    for (i = 3; i < n; i++)
        if (!strncasecmp(f[i], key, kl)) {
            if (v < 0) { for (; i < n - 1; i++) memcpy(f[i], f[i + 1], 64); return n - 1; }
            snprintf(f[i], 64, "%s%d", key, v);
            return n;
        }
    if (v >= 0 && n < 16) { if (n < 3) { while (n < 3) f[n++][0] = 0; } snprintf(f[n], 64, "%s%d", key, v); n++; }
    return n;
}
static void pl_load(void) { s_pln = h2_server_lcd_playlist(s_pl, 64, &s_plat, &s_plnext); }
static int pl_save(void)
{
    static char all[64 * 162];
    int i, o = 0, n;
    for (i = 0; i < s_pln; i++) o += snprintf(all + o, sizeof all - o, "%s\n", s_pl[i]);
    n = s_pln ? h2_server_lcd_playlist_save(all) : 0;
    pl_load();
    return n;
}
static void entry_fields(int i, char f[][64], int *n)
{
    *n = i >= 0 && i < s_pln ? split_entry(s_pl[i], f, 16) : 0;
}
static void entry_store(int i, char f[][64], int n)
{
    if (i < 0 || i >= 64) return;
    join_entry(f, n, s_pl[i], 160);
}
/* the playlist entry that plays type on map, or -1 */
static int pl_find(const char *type, const char *map)
{
    int i, n;
    char f[16][64];
    for (i = 0; i < s_pln; i++) {
        n = split_entry(s_pl[i], f, 16);
        if (n >= 2 && !strcasecmp(f[0], type) && !strcasecmp(f[1], map)) return i;
    }
    return -1;
}

static const char *const s_fallback_maps[] = { "Lockout", "Containment", "Midship", "Warlock", "Beaver Creek", "Turf",
    "Ascension", "Sanctuary", "Burial Mounds", "Backwash", "Coagulation", "Elongation", "Colossus", "Gemini",
    "Foundation", "Relic", "Headlong", "Terminal", "Ivory Tower", "Desolation", "Waterworks", "Tombstone", "Zanzibar" };
static const char *const s_fallback_types[] = { "Slayer", "Team Slayer", "Capture the Flag", "Oddball",
    "King of the Hill", "Juggernaut", "Territories", "Assault" };
static void tables_load(void)
{
    int i;
    h2_server_lcd_tables(s_maps, &s_nmaps, s_types, &s_ntypes, 64);
    if (!s_nmaps) for (i = 0; i < (int)(sizeof s_fallback_maps / sizeof *s_fallback_maps); i++) snprintf(s_maps[s_nmaps++], 32, "%s", s_fallback_maps[i]);
    if (!s_ntypes) for (i = 0; i < (int)(sizeof s_fallback_types / sizeof *s_fallback_types); i++) snprintf(s_types[s_ntypes++], 32, "%s", s_fallback_types[i]);
}

/* ---- screen stack ---- */
static void go(int id)
{
    if (s_depth < (int)(sizeof s_stack / sizeof *s_stack) - 1) s_depth++;
    s_stack[s_depth].id = id; s_stack[s_depth].sel = 0; s_stack[s_depth].top = 0;
}
static void back(void) { if (s_depth > 0) s_depth--; }
static void home(void) { s_depth = 0; s_stack[0].id = S_DASH; s_ed.kind = E_NONE; }

static Item *add(const char *label, const char *value, int tag, int arg)
{
    Item *it;
    if (s_nitems >= (int)(sizeof s_items / sizeof *s_items)) return &s_items[s_nitems - 1];
    it = &s_items[s_nitems++];
    memset(it, 0, sizeof *it);
    snprintf(it->label, sizeof it->label, "%s", label);
    snprintf(it->value, sizeof it->value, "%s", value ? value : "");
    it->tag = tag; it->arg = arg; it->color = C_TXT;
    return it;
}
static Item *add_open(const char *label, int screen)
{
    Item *it = add(label, NULL, T_OPEN, screen);
    it->open = 1;
    return it;
}
static const char *onoff(int v) { return v ? "on" : "off"; }
static const char *score_s(int v, char *b) { if (v < 0) return "own"; sprintf(b, "%d", v); return b; }
static const char *time_s(int v, char *b) { if (v < 0) return "own"; if (!v) return "none"; sprintf(b, "%d min", v); return b; }
static const char *const s_timeouts_l[] = { "never", "30 s", "1 min", "2 min", "5 min", "10 min", "30 min" };
static const int s_timeouts_v[] = { 0, 30, 60, 120, 300, 600, 1800 };
static const char *timeout_s(int v)
{
    int i;
    for (i = 0; i < 7; i++) if (s_timeouts_v[i] == v) return s_timeouts_l[i];
    return "custom";
}

/* what a row changes: those ask for the PIN */
static int needs_pin(const Item *it, int screen)
{
    switch (it->tag) {
    case T_OPEN: return it->arg == S_QR;     /* the QR signs a phone in to the web page */
    case T_NONE: case T_ENTRY: case T_PLAYER: case T_OFF: case T_UNLOCK: case T_LOCKNOW: return 0;
    case T_PICK: return screen != S_QMAP && screen != S_QTYPE;   /* quick map: the PIN at "play it" */
    }
    return 1;
}
/* fill s_items for the screen on top */
static void build(void)
{
    char b[48], v[32];
    int i, id = s_stack[s_depth].id, in_match = s_ready && !strcmp(s_info.phase, "match"),
        in_lobby = s_ready && !strcmp(s_info.phase, "lobby");
    s_nitems = 0;
    switch (id) {
    case S_MAIN:
        snprintf(s_title, sizeof s_title, "Menu");
        add_open("Quick map change", S_QMAP);
        add_open("Match", S_MATCH);
        add_open("Playlist", S_LIST);
        snprintf(v, sizeof v, "%d", s_info.joined);
        add_open("Players", S_PLAYERS);
        add_open("Bots", S_BOTS);
        add_open("Server settings", S_SERVER);
        add_open("Screen", S_SCREEN);
        add_open("System", S_SYSTEM);
        if (s_unlocked) add("Lock admin now", NULL, T_LOCKNOW, 0)->color = C_OK;
        else add(pin_set() ? "Unlock admin (PIN)" : "Set an admin PIN", NULL, T_UNLOCK, 0)->color = C_ACC;
        break;
    case S_MATCH:
        snprintf(s_title, sizeof s_title, "Match");
        if (in_lobby) add("Start now", NULL, T_START, 0);
        if (in_match) add("End match", NULL, T_END, 0)->color = C_WARN;
        add("Skip to next entry", NULL, T_SKIP, 0);
        add("Lobby locked", onoff(s_info.locked), T_LOCK, 0);
        snprintf(v, sizeof v, "%d", s_set.min_players); add("Players needed", v, T_MINP, 0);
        snprintf(v, sizeof v, "%d s", s_set.start_delay); add("Start delay", v, T_DELAY, 0);
        snprintf(v, sizeof v, "%d s", s_set.countdown); add("Countdown", v, T_COUNT, 0);
        break;
    case S_QMAP:
        snprintf(s_title, sizeof s_title, "Quick map: map");
        tables_load();
        for (i = 0; i < s_nmaps; i++) {
            Item *it = add(s_maps[i], !strcasecmp(s_maps[i], s_info.map) ? "now" : NULL, T_PICK, i);
            if (!strcasecmp(s_maps[i], s_info.map)) it->color = C_OK;
        }
        break;
    case S_QTYPE:
        snprintf(s_title, sizeof s_title, "%s: game type", s_qmap);
        for (i = 0; i < s_ntypes; i++) {
            Item *it = add(s_types[i], !strcasecmp(s_types[i], s_info.type) ? "now" : NULL, T_PICK, i);
            if (!strcasecmp(s_types[i], s_info.type)) it->color = C_OK;
        }
        break;
    case S_QWHEN:
        snprintf(s_title, sizeof s_title, "%s", s_qmap);
        if (in_match) {
            add("End match, play it now", NULL, T_Q_ENDNOW, 0)->color = C_WARN;
            add("Play it after this match", NULL, T_Q_AFTER, 0);
        } else add("Play it now", NULL, T_Q_NOW, 0);
        break;
    case S_LIST:
        snprintf(s_title, sizeof s_title, "Playlist (%d)", s_pln);
        add("Shuffle", onoff(s_set.shuffle), T_SHUFFLE, 0);
        for (i = 0; i < s_pln; i++) {
            char f[16][64];
            int n = split_entry(s_pl[i], f, 16);
            Item *it;
            snprintf(b, sizeof b, "%d %s", i + 1, n > 1 ? f[1] : "?");
            it = add(b, i == s_plat ? "now" : i == s_plnext ? "next" : n > 0 ? f[0] : "", T_ENTRY, i);
            if (i == s_plat) it->color = C_OK; else if (i == s_plnext) it->color = C_GOLD;
            it->open = 1;
        }
        add("+ Add an entry", NULL, T_ADD, 0)->color = C_ACC;
        break;
    case S_ENTRY: {
        char f[16][64];
        int n;
        entry_fields(s_entry, f, &n);
        snprintf(s_title, sizeof s_title, "Entry %d", s_entry + 1);
        if (in_match) {
            add("Play after this match", NULL, T_E_NEXT, 0);
            add("End match, play it now", NULL, T_E_ENDNOW, 0)->color = C_WARN;
        } else add("Play it now", NULL, T_E_NOW, 0);
        add("Game type", n > 0 ? f[0] : "", T_E_TYPE, 0)->open = 1;
        add("Map", n > 1 ? f[1] : "", T_E_MAP, 0)->open = 1;
        add("Score to win", score_s(entry_num(f, n, "score="), v), T_E_SCORE, 0);
        add("Time limit", time_s(entry_num(f, n, "time="), b), T_E_TIME, 0);
        if (s_entry > 0) add("Move up", NULL, T_E_UP, 0);
        if (s_entry < s_pln - 1) add("Move down", NULL, T_E_DOWN, 0);
        if (s_pln > 1) add("Remove", NULL, T_E_DEL, 0)->color = C_WARN;
        break; }
    case S_PICKTYPE:
        snprintf(s_title, sizeof s_title, "Game type");
        tables_load();
        for (i = 0; i < s_ntypes; i++) add(s_types[i], NULL, T_PICK, i);
        break;
    case S_PICKMAP:
        snprintf(s_title, sizeof s_title, "Map");
        tables_load();
        for (i = 0; i < s_nmaps; i++) add(s_maps[i], NULL, T_PICK, i);
        break;
    case S_PLAYERS:
        snprintf(s_title, sizeof s_title, "Players (%d)", s_info.joined);
        add("Lobby locked", onoff(s_info.locked), T_LOCK, 0);
        s_nplayers = h2_server_lcd_players(s_players, 16);
        for (i = 0; i < s_nplayers; i++) {
            const H2LcdPlayer *p = &s_players[i];
            Item *it = add(p->name, p->banned ? "banned" : !p->self ? "" : p->bot ? "bot" : "server", p->self ? T_NONE : T_PLAYER, i);
            if (p->self) it->color = C_DIM; else it->open = 1;
            if (p->banned) it->color = C_WARN;
        }
        s_nbans = h2_server_lcd_bans(s_bannames, 32);
        snprintf(v, sizeof v, "%d", s_nbans);
        add_open("Bans", S_BANS);
        snprintf(s_items[s_nitems - 1].value, sizeof s_items[0].value, "%s", v);
        break;
    case S_PLAYER:
        snprintf(s_title, sizeof s_title, "%s", s_pname);
        add("Kick", "can join again", T_KICK, 0);
        add("Ban", "kept out", T_BAN, 0)->color = C_WARN;
        break;
    case S_BANS:
        s_nbans = h2_server_lcd_bans(s_bannames, 32);
        snprintf(s_title, sizeof s_title, "Bans (%d)", s_nbans);
        for (i = 0; i < s_nbans; i++) add(s_bannames[i], "unban", T_BAN_ROW, i);
        if (!s_nbans) add("No bans", NULL, T_NONE, 0)->color = C_DIM;
        break;
    case S_BOTS:
        snprintf(s_title, sizeof s_title, "Bots");
        snprintf(v, sizeof v, "%d", s_set.bots); add("Bots on this server", v, T_BOTS, 0);
        snprintf(v, sizeof v, "%d", s_set.bot_limit); add("Fill lobby up to", v, T_BOTLIMIT, 0);
        add("Server player", s_set.bots >= 4 ? "bot (bots 4)" : s_set.host_bot ? "bot" : "spectator", T_HOST, 0);
        for (i = 0; i < 3; i++) {
            snprintf(b, sizeof b, "Bot %d name", i + 1);
            add(b, s_set.bot_name[i][0] ? s_set.bot_name[i] : "(its own)", T_BOTNAME, i);
        }
        break;
    case S_SERVER:
        snprintf(s_title, sizeof s_title, "Server settings");
        add("Server name", s_set.name, T_NAME, 0);
        snprintf(v, sizeof v, "%d", s_set.min_players); add("Players needed", v, T_MINP, 0);
        snprintf(v, sizeof v, "%d s", s_set.start_delay); add("Start delay", v, T_DELAY, 0);
        snprintf(v, sizeof v, "%d s", s_set.countdown); add("Countdown", v, T_COUNT, 0);
        add("Default score", score_s(s_set.score, v), T_SCORE, 0);
        add("Default time", time_s(s_set.time, b), T_TIME, 0);
        add("Shuffle playlist", onoff(s_set.shuffle), T_SHUFFLE, 0);
        add("Web page", onoff(s_set.web_on), T_WEB, 0);
        snprintf(v, sizeof v, "%d", s_set.web_port); add("Web page port", v, T_WEBPORT, 0);
        add("Read server.ini again", NULL, T_RELOAD, 0);
        break;
    case S_SCREEN:
        snprintf(s_title, sizeof s_title, "Screen");
        add("Turn off after", timeout_s(s_timeout), T_TIMEOUT, 0);
        add("Upside down", onoff(s_rot == 180), T_ROTATE, 0);
        add("Turn off now", NULL, T_OFF, 0);
        break;
    case S_SYSTEM:
        snprintf(s_title, sizeof s_title, "System");
        add_open("Network and about", S_NET);
        add_open("Web page sign-in QR", S_QR);
        add("Restart the server", NULL, T_RESTART, 0)->color = C_GOLD;
        add("Reboot the Pi", NULL, T_REBOOT, 0)->color = C_WARN;
        add("Shut down the Pi", NULL, T_POWEROFF, 0)->color = C_WARN;
        if (pin_set()) add("Change admin PIN", NULL, T_SETPIN, 0);
        break;
    }
    for (i = 0; i < s_nitems; i++) s_items[i].lock = !s_unlocked && needs_pin(&s_items[i], id);
}

/* ---- editors ---- */
static void ed_num(int tag, int arg, const char *title, int val, int min, int max, int step)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_NUM; s_ed.tag = tag; s_ed.arg = arg;
    s_ed.val = val < min ? min : val > max ? max : val; s_ed.min = min; s_ed.max = max; s_ed.step = step;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", title);
}
static void ed_choice(int tag, int arg, const char *title, const char *const *choices, int n, int cur)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_CHOICE; s_ed.tag = tag; s_ed.arg = arg; s_ed.choices = choices;
    s_ed.min = 0; s_ed.max = n - 1; s_ed.step = 1; s_ed.val = cur < 0 ? 0 : cur >= n ? n - 1 : cur;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", title);
}
static void ed_text(int tag, int arg, const char *title, const char *text)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_TEXT; s_ed.tag = tag; s_ed.arg = arg;
    snprintf(s_ed.text, 16, "%s", text);
    if (!s_ed.text[0]) snprintf(s_ed.text, sizeof s_ed.text, "A");
    s_ed.cur = (int)strlen(s_ed.text) - 1;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", title);
}
static void ed_confirm(int tag, int arg, const char *fmt, ...)
{
    va_list a;
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_CONFIRM; s_ed.tag = tag; s_ed.arg = arg; s_ed.val = 0;   /* No first */
    va_start(a, fmt);
    vsnprintf(s_ed.title, sizeof s_ed.title, fmt, a);
    va_end(a);
}
static const char s_chars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.'!";
static const char *const s_onoff_l[] = { "off", "on" };
static const char *const s_host_l[] = { "spectator", "bot" };

static const char *num_text(int tag, int v, char *b)
{
    switch (tag) {
    case T_SCORE: case T_E_SCORE: return score_s(v, b);
    case T_TIME: case T_E_TIME: return time_s(v, b);
    case T_DELAY: case T_COUNT: sprintf(b, "%d s", v); return b;
    }
    sprintf(b, "%d", v);
    return b;
}

/* the playlist entry: play / move / remove */
static void entry_play(int i, int end_now)
{
    run("goto %d", i + 1);
    if (end_now) run("end y");
}
/* the quick change: the playlist entry with this type and map (added at the end when there is none), then play it */
static void quick_play(int end_now)
{
    int i;
    pl_load();
    i = pl_find(s_qtype, s_qmap);
    if (i < 0) {
        if (s_pln >= 64) { toast("The playlist is full (64)."); return; }
        snprintf(s_pl[s_pln++], 160, "%s | %s", s_qtype, s_qmap);
        if (!pl_save()) { toast("Could not save the playlist."); return; }
        i = pl_find(s_qtype, s_qmap);
        if (i < 0) { toast("Saved, but the entry was not found."); return; }
    }
    run("goto %d", i + 1);
    if (end_now) run("end y");
    snprintf(s_toast, sizeof s_toast, "%s on %s: %s", s_qtype, s_qmap, end_now ? "ending the match now" :
             !strcmp(s_info.phase, "match") ? "after this match" : "setting up now");
    s_toast_until = now_ms() + 3500;
    home();
}

/* a value picked in an editor */
static void ed_done(void)
{
    char b[64];
    int v = s_ed.val, tag = s_ed.tag, arg = s_ed.arg;
    /* what drops everyone (restarts, reboot, shutdown, ending the match) asks twice (the user, 2026-12-15); the
     * second box has Yes and No the other way round, so a second press out of habit lands on No */
    if (s_ed.kind == E_CONFIRM && v && !s_ed.min &&
        (tag == T_RESTART || tag == T_REBOOT || tag == T_POWEROFF || tag == T_END || tag == T_E_ENDNOW || tag == T_Q_ENDNOW)) {
        ed_confirm(tag, arg, "%s", tag == T_RESTART ? "Really restart? All drop." : tag == T_REBOOT ? "Really reboot the Pi?"
                   : tag == T_POWEROFF ? "Really shut it down?" : "Really end the match?");
        s_ed.min = 1;
        return;
    }
    s_ed.kind = E_NONE;
    switch (tag) {
    case T_MINP: run("set min_players %d", v); break;
    case T_DELAY: run("set start_delay %d", v); break;
    case T_COUNT: run("set countdown %d", v); break;
    case T_BOTS: run("set bots %d", v); break;
    case T_BOTLIMIT: run("set bot_limit %d", v); break;
    case T_HOST: run("set host %s", v ? "bot" : "spectator"); break;
    case T_SHUFFLE: run("set shuffle %s", v ? "on" : "off"); break;
    case T_LOCK: run(v ? "lock" : "unlock"); break;
    case T_SCORE: snprintf(b, sizeof b, "%d", v); h2_server_ini_set("server", "score", b); toast("Saved: default score %s.", score_s(v, b)); break;
    case T_TIME: snprintf(b, sizeof b, "%d", v); h2_server_ini_set("server", "time", b); toast("Saved: default time %s.", time_s(v, b)); break;
    case T_WEB: h2_server_ini_set("web", "enabled", v ? "1" : "0"); toast("Saved. Restart the server to apply."); break;
    case T_WEBPORT: snprintf(b, sizeof b, "%d", v); h2_server_ini_set("web", "port", b); toast("Saved. Restart the server to apply."); break;
    case T_TIMEOUT:
        s_timeout = s_timeouts_v[v];
        snprintf(b, sizeof b, "%d", s_timeout); h2_server_ini_set("lcd", "timeout", b);
        toast("Screen turns off after %s.", s_timeouts_l[v]);
        break;
    case T_ROTATE: {
        uint8_t mad;
        s_rot = v ? 180 : 0;
        mad = s_rot == 180 ? 0xB0 : 0x70;
        lcd_cmd(0x36, &mad, 1);
        h2_server_ini_set("lcd", "rotate", v ? "180" : "0");
        toast(v ? "Turned upside down." : "Turned the right way up.");
        break; }
    case T_E_SCORE: case T_E_TIME: {
        char f[16][64];
        int n;
        entry_fields(s_entry, f, &n);
        n = entry_set_num(f, n, tag == T_E_SCORE ? "score=" : "time=", v);
        entry_store(s_entry, f, n);
        toast(pl_save() ? "Playlist saved." : "Could not save the playlist.");
        break; }
    case T_NAME: run("set name %s", s_ed.text); break;
    case T_BOTNAME: run("set bot%d %s", arg + 1, s_ed.text[0] ? s_ed.text : "-"); break;
    case T_END: if (v) run("end y"); break;
    case T_KICK: if (v) { run("kick %d", s_pslot + 1); back(); } break;
    case T_BAN: if (v) { run("ban %d", s_pslot + 1); back(); } break;
    case T_BAN_ROW: if (v) run("unban %d", arg + 1); break;
    case T_E_DEL:
        if (v && s_entry >= 0 && s_entry < s_pln) {
            memmove(s_pl[s_entry], s_pl[s_entry + 1], (size_t)(s_pln - s_entry - 1) * sizeof s_pl[0]);
            s_pln--;
            toast(pl_save() ? "Entry removed." : "Could not save the playlist.");
            back();
        }
        break;
    case T_E_ENDNOW: if (v) { entry_play(s_entry, 1); home(); } break;
    case T_Q_ENDNOW: if (v) quick_play(1); break;
    case T_RESTART: if (v) { toast("Restarting the server..."); h2_server_restart(); } break;
    case T_REBOOT: case T_POWEROFF:
        if (v) {
            /* through logind: the service runs with NoNewPrivileges (no sudo); install-service.sh --lcd adds a
             * polkit rule that lets the server's user reboot and power off, nothing else */
            int rc = system(tag == T_REBOOT ? "systemctl reboot >/dev/null 2>&1 || sudo -n /sbin/reboot >/dev/null 2>&1"
                                            : "systemctl poweroff >/dev/null 2>&1 || sudo -n /sbin/poweroff >/dev/null 2>&1");
            toast(rc == 0 ? (tag == T_REBOOT ? "Rebooting..." : "Shutting down...") : "Not allowed: run install-service.sh --lcd again (polkit rule).");
        }
        break;
    }
}

/* the PIN pad: stage 0 enter, 1 a new PIN, 2 the new PIN again */
static void pin_start(int stage)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_PIN; s_ed.cur = stage;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", stage == 0 ? "Enter the admin PIN" : stage == 1 ? "Set a new admin PIN" : "Enter it again");
}
static void pick(const Item *it);
static void pin_digit(char d)
{
    char code[5];
    if (s_ed.val >= 4) return;
    s_ed.text[s_ed.val++] = d;
    if (s_ed.val < 4) return;
    memcpy(code, s_ed.text, 4); code[4] = 0;
    if (s_ed.cur == 0) {
        char want[40], got[20];
        h2_server_ini_str("lcd", "pin", "", want, sizeof want);
        pin_hash(code, got, sizeof got);
        if (strcmp(want, got)) {
            if (++s_pin_bad >= 5) { s_pin_wait_until = now_ms() + 30000; s_pin_bad = 0; s_ed.kind = E_NONE; toast("Wrong PIN. Wait 30 s."); }
            else { toast("Wrong PIN."); pin_start(0); }
            return;
        }
        s_pin_bad = 0; s_unlocked = 1; s_ed.kind = E_NONE;
        toast("Admin unlocked.");
    } else if (s_ed.cur == 1) {
        char keep[5];
        memcpy(keep, code, 5);
        pin_start(2);
        memcpy(s_ed.text + 8, keep, 5);       /* the first entry, kept past the shown digits */
        return;
    } else {
        char h[20];
        if (memcmp(code, s_ed.text + 8, 4)) { toast("The PINs did not match. Again."); pin_start(1); return; }
        pin_hash(code, h, sizeof h);
        if (!h2_server_ini_set("lcd", "pin", h)) { toast("Could not save the PIN."); s_ed.kind = E_NONE; return; }
        s_unlocked = 1; s_ed.kind = E_NONE;
        toast("Admin PIN saved. Unlocked.");
    }
    if (s_has_pending) { s_has_pending = 0; pick(&s_pending); }
}
static void ask_pin(const Item *it)
{
    if (now_ms() < s_pin_wait_until) { toast("Too many wrong tries: wait %ld s.", (s_pin_wait_until - now_ms() + 999) / 1000); return; }
    if (it) { s_pending = *it; s_has_pending = 1; } else s_has_pending = 0;
    pin_start(pin_set() ? 0 : 1);
}

/* a row picked */
static void pick(const Item *it)
{
    char f[16][64];
    int n, i;
    if (!s_unlocked && needs_pin(it, s_stack[s_depth].id)) { ask_pin(it); return; }
    switch (it->tag) {
    case T_UNLOCK: if (!s_unlocked) ask_pin(NULL); break;
    case T_LOCKNOW: s_unlocked = 0; toast("Admin locked."); break;
    case T_SETPIN: s_has_pending = 0; pin_start(1); break;
    case T_OPEN: go(it->arg); break;
    case T_START: run("start"); break;
    case T_END: ed_confirm(T_END, 0, "End the match for everyone?"); break;
    case T_SKIP: run("skip"); break;
    case T_LOCK: ed_choice(T_LOCK, 0, "Lobby locked", s_onoff_l, 2, s_info.locked); break;
    case T_MINP: ed_num(T_MINP, 0, "Players needed to start", s_set.min_players, 1, 15, 1); break;
    case T_DELAY: ed_num(T_DELAY, 0, "Start delay", s_set.start_delay, 0, 600, 5); break;
    case T_COUNT: ed_num(T_COUNT, 0, "Countdown", s_set.countdown, 3, 60, 1); break;
    case T_SHUFFLE: ed_choice(T_SHUFFLE, 0, "Shuffle the playlist", s_onoff_l, 2, s_set.shuffle); break;
    case T_ENTRY: s_entry = it->arg; go(S_ENTRY); break;
    case T_ADD:
        if (s_pln >= 64) { toast("The playlist is full (64)."); break; }
        snprintf(s_pl[s_pln++], 160, "%s | %s", s_info.type[0] ? s_info.type : "Slayer", s_info.map[0] ? s_info.map : "Lockout");
        if (pl_save()) { s_entry = s_pln - 1; go(S_ENTRY); toast("Added: pick its type and map."); }
        else toast("Could not save the playlist.");
        break;
    case T_E_NOW: entry_play(s_entry, 0); home(); break;
    case T_E_NEXT: entry_play(s_entry, 0); back(); break;
    case T_E_ENDNOW: ed_confirm(T_E_ENDNOW, 0, "End the match and play entry %d?", s_entry + 1); break;
    case T_E_TYPE: go(S_PICKTYPE); break;
    case T_E_MAP: go(S_PICKMAP); break;
    case T_E_SCORE: entry_fields(s_entry, f, &n); ed_num(T_E_SCORE, 0, "Score to win (-1: own)", entry_num(f, n, "score="), -1, 999, 1); break;
    case T_E_TIME: entry_fields(s_entry, f, &n); ed_num(T_E_TIME, 0, "Time limit (-1 own, 0 none)", entry_num(f, n, "time="), -1, 120, 1); break;
    case T_E_UP: case T_E_DOWN: {
        int j = it->tag == T_E_UP ? s_entry - 1 : s_entry + 1;
        char t[160];
        if (j < 0 || j >= s_pln) break;
        memcpy(t, s_pl[j], 160); memcpy(s_pl[j], s_pl[s_entry], 160); memcpy(s_pl[s_entry], t, 160);
        if (pl_save()) { s_entry = j; toast("Moved to %d.", j + 1); } else toast("Could not save the playlist.");
        break; }
    case T_E_DEL: ed_confirm(T_E_DEL, 0, "Remove entry %d?", s_entry + 1); break;
    case T_PICK: {
        int id = s_stack[s_depth].id;
        if (id == S_QMAP) { snprintf(s_qmap, sizeof s_qmap, "%s", s_maps[it->arg]); go(S_QTYPE);
            for (i = 0; i < s_ntypes; i++) if (!strcasecmp(s_types[i], s_info.type)) s_stack[s_depth].sel = i; break; }
        if (id == S_QTYPE) { snprintf(s_qtype, sizeof s_qtype, "%s", s_types[it->arg]); go(S_QWHEN); break; }
        entry_fields(s_entry, f, &n);
        if (n < 2) { snprintf(f[0], 64, "Slayer"); snprintf(f[1], 64, "Lockout"); n = 2; }
        snprintf(f[id == S_PICKTYPE ? 0 : 1], 64, "%s", id == S_PICKTYPE ? s_types[it->arg] : s_maps[it->arg]);
        entry_store(s_entry, f, n);
        toast(pl_save() ? "Playlist saved." : "Could not save the playlist.");
        back();
        break; }
    case T_Q_NOW: case T_Q_AFTER: quick_play(0); break;
    case T_Q_ENDNOW: ed_confirm(T_Q_ENDNOW, 0, "End the match for everyone?"); break;
    case T_PLAYER: {
        const H2LcdPlayer *p = &s_players[it->arg];
        s_pslot = p->slot; snprintf(s_pname, sizeof s_pname, "%s", p->name);
        go(S_PLAYER);
        break; }
    case T_KICK: ed_confirm(T_KICK, 0, "Kick %s?", s_pname); break;
    case T_BAN: ed_confirm(T_BAN, 0, "Ban %s?", s_pname); break;
    case T_BAN_ROW: ed_confirm(T_BAN_ROW, it->arg, "Unban %s?", s_bannames[it->arg]); break;
    case T_BOTS: ed_num(T_BOTS, 0, "Bots on this server (0-4)", s_set.bots, 0, 4, 1); break;
    case T_BOTLIMIT: ed_num(T_BOTLIMIT, 0, "Bots fill the lobby up to", s_set.bot_limit, 2, 16, 1); break;
    case T_HOST: ed_choice(T_HOST, 0, "Server's own player", s_host_l, 2, s_set.host_bot); break;
    case T_BOTNAME: ed_text(T_BOTNAME, it->arg, "Bot name (next start)", s_set.bot_name[it->arg]); break;
    case T_NAME: ed_text(T_NAME, 0, "Server name (next start)", s_set.name); break;
    case T_SCORE: ed_num(T_SCORE, 0, "Default score (-1: own)", s_set.score, -1, 999, 1); break;
    case T_TIME: ed_num(T_TIME, 0, "Default time (-1 own, 0 none)", s_set.time, -1, 120, 1); break;
    case T_WEB: ed_choice(T_WEB, 0, "Web page", s_onoff_l, 2, s_set.web_on); break;
    case T_WEBPORT: ed_num(T_WEBPORT, 0, "Web page port", s_set.web_port, 1024, 65535, 1); break;
    case T_RELOAD: run("reload"); break;
    case T_TIMEOUT: {
        int cur = 4;
        for (i = 0; i < 7; i++) if (s_timeouts_v[i] == s_timeout) cur = i;
        ed_choice(T_TIMEOUT, 0, "Turn the screen off after", s_timeouts_l, 7, cur);
        break; }
    case T_ROTATE: ed_choice(T_ROTATE, 0, "Upside down", s_onoff_l, 2, s_rot == 180); break;
    case T_OFF: s_bl = 0; gpio_set(2, 0); home(); s_unlocked = 0; s_toast_until = 0; break;
    case T_RESTART: ed_confirm(T_RESTART, 0, "Restart the server? Players drop."); break;
    case T_REBOOT: ed_confirm(T_REBOOT, 0, "Reboot the Pi?"); break;
    case T_POWEROFF: ed_confirm(T_POWEROFF, 0, "Shut the Pi down?"); break;
    }
}

/* ---- drawing ---- */
static void header(const char *title, uint32_t chip, const char *chip_text)
{
    fill(0, 0, W, 30, C_BAR);
    text_fit(8, 4, chip_text ? W - 24 - (int)text_w(chip_text, 13) : W - 16, title, 18, C_TXT);
    if (chip_text) {
        int w = (int)text_w(chip_text, 13) + 10;
        fill(W - 6 - w, 6, W - 6, 24, chip);
        text(W - 1 - w, 7, chip_text, 13, C_TXT);
    }
}
static void footer_w(const char *hint, int maxw)
{
    fill(0, H - 18, W, H, 0x0E1A2C);
    text_fit(6, H - 17, maxw, hint, 12, C_DIM);
}
static void footer(const char *hint) { footer_w(hint, W - 12); }
static uint32_t phase_color(void)
{
    return !s_ready ? 0x5A6B80 : !strcmp(s_info.phase, "match") ? C_OK : !strcmp(s_info.phase, "lobby") ? 0x2F6FB5 : 0xB07A1E;
}
#define ROW_H 26
#define LIST_Y 32
#define ROWS ((H - LIST_Y - 18) / ROW_H)
static void draw_list(void)
{
    Frame *fr = &s_stack[s_depth];
    int i;
    if (fr->sel >= s_nitems) fr->sel = s_nitems ? s_nitems - 1 : 0;
    if (fr->sel < fr->top) fr->top = fr->sel;
    if (fr->sel >= fr->top + ROWS) fr->top = fr->sel - ROWS + 1;
    header(s_title, s_unlocked ? C_OK : 0x4A5568, s_unlocked ? "admin" : "view");
    for (i = 0; i < ROWS && fr->top + i < s_nitems; i++) {
        const Item *it = &s_items[fr->top + i];
        int y = LIST_Y + i * ROW_H, sel = fr->top + i == fr->sel, vw = 0;
        if (sel) { fill(0, y, W, y + ROW_H - 2, C_SEL); fill(0, y, 3, y + ROW_H - 2, C_ACC); }
        if (it->value[0]) {
            vw = (int)text_w(it->value, 14);
            if (vw > 96) vw = 96;
            text_fit(W - 10 - vw - (it->open ? 10 : 0), y + 5, 96, it->value, 14, it->color == C_TXT ? C_DIM : it->color);
        }
        text_fit(10, y + 3, W - 24 - vw - (it->open ? 10 : 0) - (it->lock ? 16 : 0), it->label, 16, it->color);
        if (it->open) text(W - 14, y + 3, ">", 16, C_DIM);
        if (it->lock) {                             /* a small padlock: this row asks for the PIN */
            int lx = it->value[0] ? W - 26 - vw - (it->open ? 10 : 0) : it->open ? W - 30 : W - 18, ly = y + 6;
            fill(lx + 2, ly, lx + 9, ly + 2, C_DIM); fill(lx + 2, ly, lx + 4, ly + 6, C_DIM); fill(lx + 7, ly, lx + 9, ly + 6, C_DIM);
            fill(lx, ly + 6, lx + 11, ly + 14, C_DIM);
        }
    }
    if (s_nitems > ROWS) {                          /* where in the list */
        int track = ROWS * ROW_H - 4, th = track * ROWS / s_nitems, ty = LIST_Y + track * fr->top / s_nitems;
        fill(W - 3, LIST_Y, W, LIST_Y + track, 0x1E2A3A);
        fill(W - 3, ty, W, ty + (th < 8 ? 8 : th), C_ACC);
    }
    footer("KEY1 open   KEY2 back   KEY3 home");
}
static void draw_editor(void)
{
    char b[48];
    int x0 = 12, y0 = 52, x1 = W - 12, y1 = H - 40;
    fill(x0 - 2, y0 - 2, x1 + 2, y1 + 2, C_ACC);
    fill(x0, y0, x1, y1, 0x10243C);
    text_fit(x0 + 8, y0 + 6, x1 - x0 - 16, s_ed.title, 15, C_DIM);
    if (s_ed.kind == E_PIN) {
        int i, bx = (W - 4 * 36 + 8) / 2;
        for (i = 0; i < 4; i++) {
            int x = bx + i * 36;
            fill(x, y0 + 40, x + 28, y0 + 72, i < s_ed.val ? C_SEL : 0x1E2A3A);
            if (i < s_ed.val) fill(x + 9, y0 + 51, x + 19, y0 + 61, C_GOLD);   /* hidden: a dot */
            else if (i == s_ed.val) fill(x, y0 + 70, x + 28, y0 + 72, C_ACC);
        }
        text(x0 + 10, y1 - 34, "joystick: up down left right", 12, C_DIM);
        footer("press: clear   KEY2 cancel");
        return;
    }
    if (s_ed.kind == E_CONFIRM) {
        int bw = (x1 - x0 - 30) / 2, by = y1 - 48, sw = s_ed.min;   /* the second ask: Yes on the left */
        const char *l = sw ? "Yes" : "No", *r = sw ? "No" : "Yes";
        int lon = sw ? s_ed.val : !s_ed.val;
        fill(x0 + 10, by, x0 + 10 + bw, by + 34, lon ? (sw ? C_WARN : C_SEL) : 0x1E2A3A);
        fill(x1 - 10 - bw, by, x1 - 10, by + 34, !lon ? (sw ? C_SEL : C_WARN) : 0x1E2A3A);
        text(x0 + 10 + (bw - text_w(l, 18)) / 2, by + 6, l, 18, C_TXT);
        text(x1 - 10 - bw + (bw - text_w(r, 18)) / 2, by + 6, r, 18, C_TXT);
        if (sw) text(x0 + 10, by - 22, "2nd check", 13, C_GOLD);
        footer("< >   KEY1 OK   KEY2 cancel");
        return;
    }
    if (s_ed.kind == E_TEXT) {
        int i, x = x0 + 10, n = (int)strlen(s_ed.text);
        for (i = 0; i < n; i++) {
            char c[2] = { s_ed.text[i] == ' ' ? '_' : s_ed.text[i], 0 };
            float w = text_w(c, 20);
            if (i == s_ed.cur) fill(x - 1, y0 + 34, x + (int)w + 2, y0 + 64, C_SEL);
            text(x, y0 + 36, c, 20, i == s_ed.cur ? C_GOLD : C_TXT);
            x += (int)w + 2;
        }
        text(x0 + 10, y1 - 50, "up/down: letter   < >: move", 12, C_DIM);
        text(x0 + 10, y1 - 34, "press: delete a letter", 12, C_DIM);
        footer("KEY1 save   KEY2 cancel");
        return;
    }
    {
        char shown[56];
        snprintf(shown, sizeof shown, "%s", s_ed.kind == E_CHOICE ? s_ed.choices[s_ed.val] : num_text(s_ed.tag, s_ed.val, b));
        text((W - text_w(shown, 30)) / 2, y0 + 44, shown, 30, C_TXT);
        if (s_ed.val > s_ed.min) text(x0 + 8, y0 + 48, "<", 26, C_ACC);
        if (s_ed.val < s_ed.max) text(x1 - 22, y0 + 48, ">", 26, C_ACC);
    }
    footer("< > change   KEY1 save   KEY2 cancel");
}
static void page_dots(void)
{
    int i;
    for (i = 0; i < 3; i++) fill(W - 40 + i * 12, H - 11, W - 34 + i * 12, H - 5, i == s_page ? C_ACC : 0x3A4A60);
}
static void draw_dash(void)
{
    char ip[40], t[96];
    lan_ip(ip, sizeof ip);
    header(s_ready && s_info.name[0] ? s_info.name : "Halo 2 server", phase_color(), s_ready ? s_info.phase : "starting");
    if (s_page == 0) {                              /* status */
        text_fit(10, 36, W - 20, s_ready && s_info.map[0] ? s_info.map : "-", 28, C_TXT);
        snprintf(t, sizeof t, "%s   entry %d/%d", s_info.type, s_info.entry + 1, s_info.entries);
        text_fit(10, 70, W - 20, s_ready ? t : "", 14, C_DIM);
        if (s_ready && s_info.next_map[0]) { snprintf(t, sizeof t, "next: %s, %s", s_info.next_map, s_info.next_type); text_fit(10, 88, W - 20, t, 13, C_GOLD); }
        text(10, 110, "Players", 14, C_DIM);
        snprintf(t, sizeof t, "%d", s_ready ? s_info.joined : 0); text(10, 124, t, 34, C_TXT);
        text(96, 110, "Bots", 14, C_DIM);
        snprintf(t, sizeof t, "%d", s_ready ? s_info.bots_now : 0); text(96, 124, t, 34, C_TXT);
        text(164, 110, "Played", 14, C_DIM);
        snprintf(t, sizeof t, "%d", s_ready ? s_info.matches : 0); text(164, 124, t, 34, C_TXT);
        if (s_ready && !strcmp(s_info.phase, "lobby")) {
            if (s_info.start_in_ms >= 0) snprintf(t, sizeof t, "Countdown in %d s", (s_info.start_in_ms + 999) / 1000);
            else if (s_info.joined < s_info.min_players) snprintf(t, sizeof t, "Waiting for %d more", s_info.min_players - s_info.joined);
            else snprintf(t, sizeof t, "Starting");
            text_fit(10, 168, W - 20, t, 15, C_TXT);
        }
        if (s_ready && s_info.locked) { fill(W - 76, 166, W - 10, 186, C_WARN); text(W - 70, 168, "LOCKED", 13, C_TXT); }
        snprintf(t, sizeof t, "%s%s", ip, s_ready && s_info.web_port ? "" : "");
        text_fit(10, 188, W - 20, t, 15, C_TXT);
        if (s_ready && s_info.web_port) { snprintf(t, sizeof t, "web page port %d", s_info.web_port); text(10, 205, t, 12, C_DIM); }
    } else if (s_page == 1) {                       /* scores or the lobby */
        H2LcdPlayer p[16];
        int n = h2_server_lcd_scores(p, 16), i, j;
        if (n) {
            for (i = 0; i < n; i++) for (j = i + 1; j < n; j++) if (p[j].score > p[i].score) { H2LcdPlayer x = p[i]; p[i] = p[j]; p[j] = x; }
            text(10, 34, "Scores", 14, C_DIM);
        } else {
            n = h2_server_lcd_players(p, 16);
            text(10, 34, "Lobby", 14, C_DIM);
        }
        for (i = 0; i < n && i < 8; i++) {
            static const uint32_t team_c[] = { 0xD04040, 0x4060E0, 0x40B040, 0xE0B040, 0x9050D0, 0x40C0C0, 0xE08040, 0xE070B0 };
            int y = 52 + i * 20;
            if (p[i].has_score && p[i].team >= 0 && p[i].team < 8) fill(10, y + 4, 16, y + 14, team_c[p[i].team]);
            text_fit(22, y, 150, p[i].name, 15, p[i].self ? C_DIM : C_TXT);
            if (p[i].has_score) { snprintf(t, sizeof t, "%d", p[i].score); text(W - 12 - text_w(t, 15), y, t, 15, C_TXT); }
            else if (p[i].self) text(W - 12 - text_w(p[i].bot ? "bot" : "server", 12), y + 2, p[i].bot ? "bot" : "server", 12, C_DIM);
        }
        if (!n) text(22, 52, "(nobody yet)", 15, C_DIM);
        if (n > 8) { snprintf(t, sizeof t, "+%d more", n - 8); text(22, 214 - 4, t, 12, C_DIM); }
    } else {                                        /* the machine */
        long mu = 0, mt = 0, up = uptime_s();
        double cpu = cpu_pct(), mem = mem_pct(&mu, &mt);
        int temp = cpu_temp();
        char ts[40];
        struct statvfs sv;
        snprintf(t, sizeof t, "CPU %.0f%%", cpu < 0 ? 0 : cpu); text(10, 36, t, 15, C_TXT);
        if (temp >= 0) { snprintf(t, sizeof t, "%d\xB0" "C", temp); text(W - 10 - text_w(t, 15), 36, t, 15, temp >= 75 ? C_WARN : C_DIM); }
        bar(10, 56, W - 20, 6, cpu, cpu >= 90 ? C_WARN : C_ACC);
        snprintf(t, sizeof t, "Memory %.0f%%", mem < 0 ? 0 : mem); text(10, 68, t, 15, C_TXT);
        if (mt) { snprintf(t, sizeof t, "%ld / %ld MB", mu, mt); text(W - 10 - text_w(t, 12), 70, t, 12, C_DIM); }
        bar(10, 88, W - 20, 6, mem, mem >= 90 ? C_WARN : 0x5BC08A);
        if (!statvfs(".", &sv) && sv.f_blocks) {
            double used = 100.0 * (double)(sv.f_blocks - sv.f_bavail) / (double)sv.f_blocks;
            snprintf(t, sizeof t, "Disk %.0f%%", used); text(10, 100, t, 15, C_TXT);
            snprintf(t, sizeof t, "%.1f GB free", (double)sv.f_bavail * sv.f_frsize / 1e9); text(W - 10 - text_w(t, 12), 102, t, 12, C_DIM);
            bar(10, 120, W - 20, 6, used, used >= 90 ? C_WARN : 0xB07AE0);
        }
        snprintf(t, sizeof t, "Up %ldd %ldh %ldm", up / 86400, up / 3600 % 24, up / 60 % 60); text(10, 134, t, 15, C_TXT);
        text(10, 156, "LAN", 13, C_DIM); text_fit(52, 154, W - 60, ip, 16, C_TXT);
        ts_ip(ts, sizeof ts);
        text(10, 178, "Tailscale", 13, C_DIM); text_fit(80, 176, W - 88, ts[0] ? ts : "-", 16, C_TXT);
    }
    footer_w("up/down: page   KEY1: menu", W - 52);
    page_dots();
}
static void draw_net(void)
{
    char ip[40], ts[40], t[96];
    long up = uptime_s();
    header("Network and about", 0, NULL);
    lan_ip(ip, sizeof ip); ts_ip(ts, sizeof ts);
    text(10, 38, "LAN address", 13, C_DIM); text_fit(10, 54, W - 20, ip, 18, C_TXT);
    text(10, 80, "Tailscale", 13, C_DIM); text_fit(10, 96, W - 20, ts[0] ? ts : "not connected", 18, ts[0] ? C_TXT : C_DIM);
    text(10, 122, "Web page", 13, C_DIM);
    if (s_set.web_on) snprintf(t, sizeof t, "http://%s:%d/", ip, s_set.web_port); else snprintf(t, sizeof t, "off");
    text_fit(10, 139, W - 20, t, 13, C_TXT);
    text(10, 162, "System Link game", 13, C_DIM); text_fit(10, 178, W - 20, s_info.name[0] ? s_info.name : "-", 16, C_TXT);
    snprintf(t, sizeof t, "Pi up %ldd %ldh %ldm", up / 86400, up / 3600 % 24, up / 60 % 60); text(10, 200, t, 12, C_DIM);
    footer("KEY2 back");
}
static uint8_t s_qr[41 * 41];
static int s_qr_size;
static long s_qr_t;
static char s_qr_url[160];
static void draw_qr(void)
{
    char ip[40];
    int x, y, px, ox, oy;
    header("Web page sign-in", 0, NULL);
    if (!s_qr_size || now_ms() - s_qr_t > 120000) {   /* a sign-in code works once, for 3 minutes: a fresh one every 2 */
        lan_ip(ip, sizeof ip);
        s_qr_size = h2_server_lcd_qr(ip, s_qr, (int)sizeof s_qr, s_qr_url, sizeof s_qr_url);
        s_qr_t = now_ms();
    }
    if (!s_qr_size) {
        text(10, 60, "The web page is off,", 15, C_TXT);
        text(10, 80, "or has no password yet.", 15, C_TXT);
        footer("KEY2 back");
        return;
    }
    px = (H - 30 - 18 - 24) / (s_qr_size + 4);
    if (px < 1) px = 1;
    ox = (W - (s_qr_size + 4) * px) / 2; oy = 32;
    fill(ox, oy, ox + (s_qr_size + 4) * px, oy + (s_qr_size + 4) * px, 0xFFFFFF);
    for (y = 0; y < s_qr_size; y++)
        for (x = 0; x < s_qr_size; x++)
            if (s_qr[y * s_qr_size + x]) fill(ox + (x + 2) * px, oy + (y + 2) * px, ox + (x + 3) * px, oy + (y + 3) * px, 0x000000);
    text_fit(8, oy + (s_qr_size + 4) * px + 2, W - 16, "Scan: signs a phone in (one use)", 12, C_DIM);
    footer("KEY1 new code   KEY2 back");
}
static void draw(void)
{
    int id = s_stack[s_depth].id;
    s_ready = h2_server_lcd_info(&s_info);
    h2_server_lcd_settings(&s_set);
    if (id == S_LIST || id == S_ENTRY) pl_load();
    fill(0, 0, W, H, C_BG);
    if (id == S_DASH) draw_dash();
    else if (id == S_NET) draw_net();
    else if (id == S_QR) draw_qr();
    else { build(); draw_list(); }
    if (s_ed.kind != E_NONE) draw_editor();
    if (s_toast[0] && now_ms() < s_toast_until) {   /* over the title bar, in two lines when long */
        char l1[96];
        int n = (int)strlen(s_toast), cut = n;
        snprintf(l1, sizeof l1, "%s", s_toast);
        while (cut > 0 && text_w(l1, 13) > W - 12) {
            while (--cut > 0 && s_toast[cut] != ' ') {}
            if (cut <= 0) { cut = n; break; }
            l1[cut] = 0;
        }
        fill(0, 0, W, 32, 0x2A4A70);
        fill(0, 30, W, 32, C_ACC);
        if (cut >= n) text_fit(6, 7, W - 12, s_toast, 14, C_TXT);
        else { text_fit(6, 1, W - 12, l1, 13, C_TXT); text_fit(6, 15, W - 12, s_toast + cut + 1, 13, C_TXT); }
    }
}

/* ---- keys ---- */
static void key(unsigned ev)
{
    int id = s_stack[s_depth].id;
    Frame *fr = &s_stack[s_depth];
    /* KEY3 (the user, 2026-12-15): home, admin locked; again on the locked dashboard: the screen off */
    if (ev & B_K3) {
        if (s_depth == 0 && s_ed.kind == E_NONE && !s_unlocked) { s_bl = 0; gpio_set(2, 0); s_toast_until = 0; return; }
        if (s_unlocked) toast("Admin locked.");
        home(); s_unlocked = 0; s_has_pending = 0;
        return;
    }
    if (s_ed.kind != E_NONE) {
        if (ev & B_K2) { s_ed.kind = E_NONE; s_has_pending = 0; return; }   /* KEY2: cancel the prompt */
        if (s_ed.kind == E_PIN) {
            if (ev & B_PRESS) { s_ed.val = 0; return; }
            if (ev & B_UP) pin_digit('U');
            else if (ev & B_DOWN) pin_digit('D');
            else if (ev & B_LEFT) pin_digit('L');
            else if (ev & B_RIGHT) pin_digit('R');
            return;
        }
        if (s_ed.kind == E_TEXT) {
            int n = (int)strlen(s_ed.text), ci;
            const char *p = strchr(s_chars, s_ed.text[s_ed.cur]);
            ci = p ? (int)(p - s_chars) : 0;
            if (ev & (B_UP | B_DOWN)) {
                int nc = (int)sizeof s_chars - 1;
                ci = (ci + ((ev & B_UP) ? nc - 1 : 1)) % nc;
                s_ed.text[s_ed.cur] = s_chars[ci];
            }
            if ((ev & B_LEFT) && s_ed.cur > 0) s_ed.cur--;
            if (ev & B_RIGHT) { if (s_ed.cur < n - 1) s_ed.cur++; else if (n < 15) { s_ed.text[n] = s_ed.text[n - 1] == ' ' ? 'A' : ' '; s_ed.text[n + 1] = 0; s_ed.cur = n; } }
            if ((ev & B_PRESS) && n > 1) { memmove(s_ed.text + s_ed.cur, s_ed.text + s_ed.cur + 1, (size_t)(n - s_ed.cur)); if (s_ed.cur >= n - 1) s_ed.cur = n - 2; }
            if (ev & B_K1) {                    /* KEY1: save */
                int e = (int)strlen(s_ed.text);
                while (e > 0 && s_ed.text[e - 1] == ' ') s_ed.text[--e] = 0;
                ed_done();
            }
            return;
        }
        if (s_ed.kind == E_CONFIRM) {
            if (ev & (B_LEFT | B_UP)) s_ed.val = s_ed.min ? 1 : 0;
            if (ev & (B_RIGHT | B_DOWN)) s_ed.val = s_ed.min ? 0 : 1;
            if (ev & (B_PRESS | B_K1)) ed_done();
            return;
        }
        {   /* a number or a choice: held, big numbers step faster */
            static long held_since;
            int step = s_ed.step;
            if (ev & (B_LEFT | B_RIGHT | B_UP | B_DOWN)) {
                long t = now_ms();
                if (!held_since || t - held_since > 600) held_since = t;
                if (s_ed.kind == E_NUM && s_ed.max - s_ed.min > 100 && t - held_since > 1500) step *= 10;
            } else held_since = 0;
            if (ev & (B_RIGHT | B_UP)) s_ed.val = s_ed.val + step > s_ed.max ? s_ed.max : s_ed.val + step;
            if (ev & (B_LEFT | B_DOWN)) s_ed.val = s_ed.val - step < s_ed.min ? s_ed.min : s_ed.val - step;
            if (ev & (B_PRESS | B_K1)) ed_done();
        }
        return;
    }
    if (ev & B_K1) ev |= B_PRESS;                /* KEY1: enter / change, as the joystick's press */
    if (id == S_DASH) {
        if (ev & B_UP) s_page = (s_page + 2) % 3;
        if (ev & B_DOWN) s_page = (s_page + 1) % 3;
        if (ev & B_PRESS) go(S_MAIN);
        return;
    }
    if (ev & B_K2) { back(); return; }
    if (id == S_NET) return;
    if (id == S_QR) { if (ev & B_PRESS) s_qr_size = 0; return; }
    build();
    if ((ev & B_UP) && s_nitems) fr->sel = (fr->sel + s_nitems - 1) % s_nitems;
    if ((ev & B_DOWN) && s_nitems) fr->sel = (fr->sel + 1) % s_nitems;
    if ((ev & B_PRESS) && fr->sel < s_nitems) pick(&s_items[fr->sel]);
}

/* a test hook: data/lcd_input.txt holds key names (k1 k2 k3 up down left right press, wait, shot); they are pressed
 * one each tick (the file is removed when read) and "shot" saves the screen as data/lcd_shot<N>.ppm. Lets the menus
 * be walked and checked without hands on the HAT. */
static char s_inj[64][8];
static int s_inj_n, s_inj_at, s_shot_n;
static void shot(void)
{
    char path[64];
    FILE *f;
    int i;
    snprintf(path, sizeof path, "data/lcd_shot%d.ppm", ++s_shot_n);
    if ((f = fopen(path, "wb")) == NULL) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (i = 0; i < W * H; i++) {
        uint16_t c = s_fb[i];
        fputc((c >> 8) & 0xF8, f); fputc((c >> 3) & 0xFC, f); fputc((c << 3) & 0xF8, f);
    }
    fclose(f);
}
static unsigned injected(void)
{
    static const char *const names[] = { "k1", "k2", "k3", "up", "down", "left", "right", "press" };
    int i;
    if (s_inj_at >= s_inj_n) {
        FILE *f = fopen("data/lcd_input.txt", "r");
        s_inj_n = s_inj_at = 0;
        if (!f) return 0;
        while (s_inj_n < 64 && fscanf(f, "%7s", s_inj[s_inj_n]) == 1) s_inj_n++;
        fclose(f);
        remove("data/lcd_input.txt");
        if (!s_inj_n) return 0;
    }
    {
        const char *k = s_inj[s_inj_at++];
        if (!strcmp(k, "shot")) { draw(); lcd_flush(); shot(); return 0; }
        for (i = 0; i < 8; i++) if (!strcmp(k, names[i])) return 1u << i;
    }
    return 0;
}

static void *lcd_thread(void *arg)
{
    struct timespec tick = { 0, 40000000 };      /* 25 key checks a second */
    unsigned was = 0;
    long last_key = now_ms(), next_draw = 0, held_at[8] = { 0 }, rep_at[8] = { 0 };
    int dirty = 1, i;
    (void)arg;
    s_stack[0].id = S_DASH;
    for (;;) {
        unsigned k = keys_down(), ev, raw, inj = injected();
        long t = now_ms();
        if (s_rot == 180) {                     /* the joystick turns with the picture */
            unsigned d = k & (B_UP | B_DOWN | B_LEFT | B_RIGHT);
            k &= ~(B_UP | B_DOWN | B_LEFT | B_RIGHT);
            k |= ((d & B_UP) ? B_DOWN : 0) | ((d & B_DOWN) ? B_UP : 0) | ((d & B_LEFT) ? B_RIGHT : 0) | ((d & B_RIGHT) ? B_LEFT : 0);
        }
        raw = k;
        ev = (k & ~was) | inj;
        for (i = 3; i < 7; i++) {               /* the joystick's four ways repeat when held */
            unsigned b = 1u << i;
            if (!(k & b)) { held_at[i] = 0; continue; }
            if (!(was & b)) { held_at[i] = t; rep_at[i] = t + 450; continue; }
            if (t >= rep_at[i]) { ev |= b; rep_at[i] = t + 110; }
        }
        was = raw;
        if (ev) {
            last_key = t;
            if (!s_bl) { s_bl = 1; gpio_set(2, 1); dirty = 1; ev = 0; }    /* a key that wakes the screen does nothing else */
        } else if (s_bl && s_timeout > 0 && t - last_key >= (long)s_timeout * 1000) {
            s_bl = 0; gpio_set(2, 0); home(); s_unlocked = 0; s_toast_until = 0;
        }
        if (ev) { key(ev); dirty = 1; }
        if (t - last_key > 90000 && (s_depth > 0 || s_ed.kind != E_NONE)) {   /* idle: the dashboard (still unlocked) */
            home(); s_has_pending = 0; dirty = 1;
        }
        if (s_bl && (dirty || t >= next_draw)) {
            draw(); lcd_flush();
            dirty = 0;
            next_draw = t + (s_stack[s_depth].id == S_DASH ? 2000 : 1000);
        }
        nanosleep(&tick, NULL);
    }
    return NULL;
}

void h2_lcd_start(void)
{
    const char *e = getenv("H2_LCD");
    unsigned out_pins[3] = { PIN_DC, PIN_RST, PIN_BL };
    uint8_t mode = SPI_MODE_0, bits = 8;
    uint32_t hz = 40000000;
    int chip;
    pthread_t t;
    if (e && *e ? e[0] == '0' : !h2_server_ini_int("lcd", "enabled", 0)) return;
    s_rot = h2_server_ini_int("lcd", "rotate", 0) == 180 ? 180 : 0;
    s_timeout = h2_server_ini_int("lcd", "timeout", 300);
    if ((s_spi = open("/dev/spidev0.0", O_RDWR)) < 0) {
        fprintf(stderr, "[LCD] /dev/spidev0.0: %s (SPI on: dtparam=spi=on in /boot/firmware/config.txt, then reboot;"
                        " the user needs the spi group)\n", strerror(errno));
        return;
    }
    ioctl(s_spi, SPI_IOC_WR_MODE, &mode);
    ioctl(s_spi, SPI_IOC_WR_BITS_PER_WORD, &bits);
    ioctl(s_spi, SPI_IOC_WR_MAX_SPEED_HZ, &hz);
    if ((chip = open("/dev/gpiochip0", O_RDWR)) < 0 || (s_out = gpio_lines(chip, out_pins, 3, 1)) < 0) {
        fprintf(stderr, "[LCD] GPIO: %s (the user needs the gpio group)\n", strerror(errno));
        close(s_spi); s_spi = -1;
        if (chip >= 0) close(chip);
        return;
    }
    s_in = gpio_lines(chip, s_key_pins, KEYS, 0);
    close(chip);
    gpio_set(2, 1);
    lcd_init();
    if (pthread_create(&t, NULL, lcd_thread, NULL) == 0) pthread_detach(t);
    fprintf(stderr, "[LCD] status screen and menus on (Waveshare 1.3inch LCD HAT%s); KEY1 opens the menu, KEY2 back, KEY3 home%s\n",
            s_rot ? ", turned 180 degrees" : "", s_timeout > 0 ? "" : "; no timeout");
    if (s_timeout > 0) fprintf(stderr, "[LCD] off after %d s without a key press ([lcd] timeout=, 0 = never)\n", s_timeout);
}
