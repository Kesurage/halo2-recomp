/* lcd_hat.c - an optional status screen for the Linux server: the Waveshare 1.3inch LCD HAT (ST7789, 240x240,
 * SPI) on a Raspberry Pi (the user, 2026-12-15). One page: the server's address, players and bots, CPU and
 * memory use. KEY1 turns the backlight off and on.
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
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include "lcd_hat.h"
#include "../linux-game/menu_font.h"   /* DejaVu Sans Bold at 48 px, scaled down here */

#define W 240
#define H 240
enum { PIN_DC = 25, PIN_RST = 27, PIN_BL = 24, PIN_KEY1 = 21 };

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
static int key1_down(void)
{
    struct gpio_v2_line_values v = { 0, 1 };
    if (s_in < 0 || ioctl(s_in, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0) return 0;
    return !(v.bits & 1);                      /* active low */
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

/* ---- the page ---- */
static void draw(void)
{
    H2LcdInfo in;
    char ip[40], t[96];
    long mu = 0, mt = 0;
    double cpu = cpu_pct(), mem = mem_pct(&mu, &mt);
    int temp = cpu_temp(), ready = h2_server_lcd_info(&in);
    uint32_t ph;
    lan_ip(ip, sizeof ip);
    fill(0, 0, W, H, 0x0B1220);
    fill(0, 0, W, 34, 0x16314F);
    text_fit(10, 4, W - 20, ready && in.name[0] ? in.name : "Halo 2 server", 22, 0xFFFFFF);

    text(10, 42, "IP", 15, 0x8FA8C8);
    text_fit(44, 38, W - 50, ip, 22, 0xFFFFFF);
    if (ready && in.web_port) { snprintf(t, sizeof t, "web page  port %d", in.web_port); text(44, 63, t, 13, 0x8FA8C8); }

    ph = !ready ? 0x5A6B80 : !strcmp(in.phase, "match") ? 0x2E9E5B : !strcmp(in.phase, "lobby") ? 0x2F6FB5 : 0xB07A1E;
    fill(10, 84, 10 + (int)text_w(ready ? in.phase : "starting", 15) + 14, 106, ph);
    text(17, 86, ready ? in.phase : "starting", 15, 0xFFFFFF);
    if (ready && in.type[0]) { snprintf(t, sizeof t, "%s, %s", in.type, in.map); text_fit(10 + (int)text_w(in.phase, 15) + 22, 87, W - 110, t, 14, 0xC8D6E8); }

    text(10, 116, "Players", 15, 0x8FA8C8);
    snprintf(t, sizeof t, "%d", ready ? in.joined : 0); text(10, 132, t, 34, 0xFFFFFF);
    text(126, 116, "Bots", 15, 0x8FA8C8);
    snprintf(t, sizeof t, "%d", ready ? in.bots_now : 0); text(126, 132, t, 34, 0xFFFFFF);

    snprintf(t, sizeof t, "CPU %s%.0f%%", cpu < 10 && cpu >= 0 ? " " : "", cpu < 0 ? 0 : cpu);
    text(10, 178, t, 15, 0xFFFFFF);
    if (temp >= 0) { snprintf(t, sizeof t, "%d\xB0" "C", temp); text(W - 10 - text_w(t, 15), 178, t, 15, temp >= 75 ? 0xFF6B5B : 0x8FA8C8); }
    bar(10, 197, W - 20, 6, cpu, cpu >= 90 ? 0xE0533F : 0x3FA7E0);
    snprintf(t, sizeof t, "Memory %.0f%%", mem < 0 ? 0 : mem);
    text(10, 208, t, 15, 0xFFFFFF);
    if (mt) { snprintf(t, sizeof t, "%ld / %ld MB", mu, mt); text(W - 10 - text_w(t, 13), 210, t, 13, 0x8FA8C8); }
    bar(10, 227, W - 20, 6, mem, mem >= 90 ? 0xE0533F : 0x5BC08A);
}

static void *lcd_thread(void *arg)
{
    struct timespec tick = { 0, 50000000 };      /* 20 key checks a second */
    int bl = 1, was = 0, n = 0;
    (void)arg;
    for (;;) {
        int k = key1_down();
        if (k && !was) { bl = !bl; gpio_set(2, bl); if (bl) n = 0; }   /* KEY1: backlight off / on */
        was = k;
        if (bl && n-- <= 0) { draw(); lcd_flush(); n = 40; }     /* every 2 s */
        nanosleep(&tick, NULL);
    }
    return NULL;
}

void h2_lcd_start(void)
{
    const char *e = getenv("H2_LCD");
    unsigned out_pins[3] = { PIN_DC, PIN_RST, PIN_BL }, in_pins[1] = { PIN_KEY1 };
    uint8_t mode = SPI_MODE_0, bits = 8;
    uint32_t hz = 40000000;
    int chip;
    pthread_t t;
    if (e && *e ? e[0] == '0' : !h2_server_ini_int("lcd", "enabled", 0)) return;
    s_rot = h2_server_ini_int("lcd", "rotate", 0) == 180 ? 180 : 0;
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
    s_in = gpio_lines(chip, in_pins, 1, 0);
    close(chip);
    gpio_set(2, 1);
    lcd_init();
    if (pthread_create(&t, NULL, lcd_thread, NULL) == 0) pthread_detach(t);
    fprintf(stderr, "[LCD] status screen on (Waveshare 1.3inch LCD HAT%s); KEY1 turns it off and on\n",
            s_rot ? ", turned 180 degrees" : "");
}
