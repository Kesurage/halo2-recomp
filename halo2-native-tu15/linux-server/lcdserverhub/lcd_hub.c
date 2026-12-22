/* lcd_hub.c - the Waveshare 1.3inch LCD HAT shared by the game servers on one Raspberry Pi: the hardware (ST7789 on
 * /dev/spidev0.0, keys and control pins through the GPIO character device) and the hub that hands it from one
 * server to another. See lcd_hub.h. From the lcdserverhub repo.
 *
 * Pins (BCM): DC 25, RST 27, BL 24, CS CE0; KEY1 21, KEY2 20, KEY3 16, joystick up 6, down 19, left 5, right 26,
 * press 13 (active low, pulled up here). Needs SPI on (dtparam=spi=on) and the server's user in the spi and gpio
 * groups. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <dirent.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include "lcd_hub.h"

#define HUB_PREFIX "lcd-hub/"
#define HUB_CONF   "/etc/lcd-hub.conf"
#define HUB_REG    "/etc/lcd-hub.d"
#define HUB_ID     "hub"

/* The servers the hub knows. Each server's install registers it with a file in /etc/lcd-hub.d (see lcd_hub.h); these
 * built-in entries cover servers installed before that existed. A server not registered still shows while it runs. */
typedef struct { char id[16], name[32], service[48]; uint32_t accent; } Reg;
static const Reg s_builtin[] = {
    { "halo2", "Halo 2",    "h2server",   0x3FA7E0 },
    { "mvc2",  "MvC2 room", "mvc2-lobby", 0xFCE420 },
};
static Reg s_reg[16];
static int s_nreg;
static void reg_load(void)
{
    DIR *d;
    struct dirent *e;
    int i;
    s_nreg = 0;
    for (i = 0; i < (int)(sizeof s_builtin / sizeof s_builtin[0]); i++) s_reg[s_nreg++] = s_builtin[i];
    if (!(d = opendir(HUB_REG))) return;
    while ((e = readdir(d)) != NULL && s_nreg < 16) {
        char p[300], l[160];
        size_t n = strlen(e->d_name);
        Reg r;
        FILE *f;
        if (e->d_name[0] == '.' || n < 6 || strcmp(e->d_name + n - 5, ".conf")) continue;
        snprintf(p, sizeof p, HUB_REG "/%s", e->d_name);
        if (!(f = fopen(p, "r"))) continue;
        memset(&r, 0, sizeof r);
        r.accent = 0x9CACF0;
        while (fgets(l, sizeof l, f)) {
            char *v = strchr(l, '=');
            if (!v || l[0] == '#') continue;
            *v++ = 0;
            v[strcspn(v, "\r\n")] = 0;
            if (!strcmp(l, "id")) snprintf(r.id, sizeof r.id, "%s", v);
            else if (!strcmp(l, "name")) snprintf(r.name, sizeof r.name, "%s", v);
            else if (!strcmp(l, "service")) snprintf(r.service, sizeof r.service, "%s", v);
            else if (!strcmp(l, "accent")) r.accent = (uint32_t)strtoul(v, NULL, 16);
        }
        fclose(f);
        if (!r.id[0] || !strcmp(r.id, HUB_ID)) continue;
        if (!r.name[0]) snprintf(r.name, sizeof r.name, "%s", r.id);
        for (i = 0; i < s_nreg && strcmp(s_reg[i].id, r.id); i++) {}
        s_reg[i] = r;                                  /* a file overrides a built-in entry */
        if (i == s_nreg) s_nreg++;
    }
    closedir(d);
}

/* ---- time ---- */
long lcd_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
static void sleep_ms(long ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000 }; nanosleep(&t, NULL); }

/* ===================== the hardware ===================== */
enum { PIN_DC = 25, PIN_RST = 27, PIN_BL = 24 };
static const unsigned s_key_pins[] = { 21, 20, 16, 6, 19, 5, 26, 13 };   /* KEY1-3, up, down, left, right, press */
#define KEYS ((int)(sizeof s_key_pins / sizeof s_key_pins[0]))
static int s_spi = -1, s_out = -1, s_in = -1, s_rot;
static uint8_t s_tx[LCD_W * LCD_H * 2];

/* out: the lines start at these values (bit i = pins[i]), so opening them changes nothing on the panel */
static int gpio_lines(int chip, const unsigned *pins, int n, int out, uint64_t values)
{
    struct gpio_v2_line_request r;
    int i;
    memset(&r, 0, sizeof r);
    for (i = 0; i < n; i++) r.offsets[i] = pins[i];
    r.num_lines = (unsigned)n;
    snprintf(r.consumer, sizeof r.consumer, "lcd-hub");
    r.config.flags = out ? GPIO_V2_LINE_FLAG_OUTPUT : (GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_BIAS_PULL_UP);
    if (out) {
        r.config.num_attrs = 1;
        r.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
        r.config.attrs[0].attr.values = values;
        r.config.attrs[0].mask = (1ull << n) - 1;
    }
    if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &r) < 0) return -1;
    return r.fd;
}
static void gpio_set(int bit, int on)          /* bit: 0 DC, 1 RST, 2 BL */
{
    struct gpio_v2_line_values v = { (uint64_t)(on != 0) << bit, 1ull << bit };
    if (s_out >= 0) ioctl(s_out, GPIO_V2_LINE_SET_VALUES_IOCTL, &v);
}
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

void lcd_rotate(int rot)
{
    /* Waveshare's 1.3inch HAT orientation (0x70); 180 degrees for a HAT mounted the other way round (then the
     * panel's 320-line memory needs an 80-pixel offset, see lcd_flush) */
    uint8_t mad;
    s_rot = rot == 180 ? 180 : 0;
    mad = s_rot == 180 ? 0xB0 : 0x70;
    if (s_spi >= 0) lcd_cmd(0x36, &mad, 1);
}
static void lcd_init(void)
{
    gpio_set(1, 1); sleep_ms(10); gpio_set(1, 0); sleep_ms(10); gpio_set(1, 1);
    sleep_ms(120);
    lcd_rotate(s_rot);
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
    sleep_ms(120);
    lcd_cmd(0x29, NULL, 0);                    /* on */
}
static int s_wipe;                             /* the next frame sweeps in over the one on the panel (a hand-off) */
static void flush_cols(const uint16_t *fb, int x0, int x1)   /* columns x0..x1-1, every row */
{
    int x, y, k = 0, a = (s_rot == 180 ? 80 : 0) + x0, b = a + (x1 - x0) - 1;
    uint8_t ca[4] = { (uint8_t)(a >> 8), (uint8_t)a, (uint8_t)(b >> 8), (uint8_t)b };
    uint8_t ra[4] = { 0, 0, 0, LCD_H - 1 };
    for (y = 0; y < LCD_H; y++)
        for (x = x0; x < x1; x++) { s_tx[k++] = (uint8_t)(fb[y * LCD_W + x] >> 8); s_tx[k++] = (uint8_t)fb[y * LCD_W + x]; }
    lcd_cmd(0x2A, ca, 4);
    lcd_cmd(0x2B, ra, 4);
    lcd_cmd(0x2C, NULL, 0);
    gpio_set(0, 1);
    spi_write(s_tx, (size_t)k);
}
void lcd_flush(const uint16_t *fb)
{
    if (s_spi < 0) return;
    if (s_wipe) {   /* after a hand-off: the new screen sweeps in from the left over the old one, in about 0.2 s, easing out */
        static const int edge[] = { 0, 38, 72, 102, 128, 151, 170, 187, 201, 213, 223, 231, 237, 240 };
        int i;
        s_wipe = 0;
        for (i = 0; i + 1 < (int)(sizeof edge / sizeof *edge); i++) { flush_cols(fb, edge[i], edge[i + 1]); sleep_ms(12); }
        return;
    }
    flush_cols(fb, 0, LCD_W);
}
unsigned lcd_keys(void)
{
    struct gpio_v2_line_values v = { 0, (1ull << KEYS) - 1 };
    unsigned k, d;
    if (s_in < 0 || ioctl(s_in, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0) return 0;
    k = (unsigned)~v.bits & ((1u << KEYS) - 1);   /* active low */
    if (k) lcd_hub_touch();
    if (s_rot == 180) {                           /* the joystick turns with the picture */
        d = k & (LCD_UP | LCD_DOWN | LCD_LEFT | LCD_RIGHT);
        k &= ~(unsigned)(LCD_UP | LCD_DOWN | LCD_LEFT | LCD_RIGHT);
        k |= ((d & LCD_UP) ? LCD_DOWN : 0) | ((d & LCD_DOWN) ? LCD_UP : 0) | ((d & LCD_LEFT) ? LCD_RIGHT : 0) | ((d & LCD_RIGHT) ? LCD_LEFT : 0);
    }
    return k;
}
void lcd_backlight(int on) { gpio_set(2, on); }

static void hw_close(void)
{
    if (s_in >= 0) close(s_in);
    if (s_out >= 0) close(s_out);
    if (s_spi >= 0) close(s_spi);
    s_in = s_out = s_spi = -1;
}
/* opens and starts the screen; 0 with why when it cannot (another program has the pins, no SPI, no rights) */
static int hw_open(int rot, int lit, int warm, char *why, int n)
{
    static const char *const chips[] = { "/dev/gpiochip0", "/dev/gpiochip4" };   /* Pi 1-4, then a Pi 5 on older kernels */
    unsigned out_pins[3] = { PIN_DC, PIN_RST, PIN_BL };
    uint8_t mode = SPI_MODE_0, bits = 8;
    uint32_t hz = 40000000;
    int chip = -1, i;
    if (getenv("LCD_HUB_SIM")) { s_rot = rot == 180 ? 180 : 0; return 1; }   /* tests: no hardware, the hub for real */
    if ((s_spi = open("/dev/spidev0.0", O_RDWR | O_CLOEXEC)) < 0) {
        snprintf(why, n, "/dev/spidev0.0: %s (SPI on: dtparam=spi=on; the spi group)", strerror(errno));
        return 0;
    }
    ioctl(s_spi, SPI_IOC_WR_MODE, &mode);
    ioctl(s_spi, SPI_IOC_WR_BITS_PER_WORD, &bits);
    ioctl(s_spi, SPI_IOC_WR_MAX_SPEED_HZ, &hz);
    for (i = 0; i < 2 && s_out < 0; i++) {
        if ((chip = open(chips[i], O_RDWR | O_CLOEXEC)) < 0) continue;
        /* DC high, RST high (low would blank the panel), the backlight as asked */
        s_out = gpio_lines(chip, out_pins, 3, 1, 1u | 2u | (lit ? 4u : 0u));
        if (s_out >= 0) s_in = gpio_lines(chip, s_key_pins, KEYS, 0, 0);
        else if (i == 0) snprintf(why, n, "GPIO: %s", errno == EBUSY ? "another program has the screen's pins" : strerror(errno));
        close(chip);
    }
    if (s_out < 0 || s_in < 0) {
        if (chip < 0) snprintf(why, n, "/dev/gpiochip0: %s (the gpio group)", strerror(errno));
        else if (s_out >= 0) snprintf(why, n, "GPIO keys: %s", strerror(errno));
        hw_close();
        return 0;
    }
    s_rot = rot == 180 ? 180 : 0;
    if (warm) {     /* handed over: the panel is set up and still shows the last screen; only its turn may differ */
        lcd_rotate(s_rot);
        lcd_cmd(0x29, NULL, 0);
        s_wipe = lit;
    } else {        /* at boot, or after a holder died: the whole start, then the light */
        gpio_set(2, 0);
        lcd_init();
        gpio_set(2, lit);
    }
    return 1;
}

/* ===================== the hub ===================== */
static char s_id[16], s_name[32], s_home[16];
static int (*s_idle)(void);
static int s_hold, s_started, s_home_tried, s_is_hub, s_dark;
static long s_taken, s_next_look, s_start_t, s_hub_seen;
/* requests from the hub socket's thread to the screen loop */
static pthread_mutex_t s_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
static int s_visit, s_touched, s_recalled;      /* a hub's idle visit (TAKE visit): it ends at the first key */
static int s_want_take, s_want_give, s_reply;   /* reply: 1 OK, -1 refused, 0 none yet */
static char s_reply_why[96];

int lcd_hub_holding(void) { return s_hold; }
long lcd_hub_taken_ms(void) { return s_taken; }

static int hub_addr(struct sockaddr_un *a, const char *id)
{
    int n;
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, HUB_PREFIX "%s", id);
    return (int)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}
/* one request to a server's hub socket; its reply line in out; 0 when it does not answer */
static int hub_ask(const char *id, const char *req, char *out, int n, int wait_ms)
{
    struct sockaddr_un a;
    socklen_t al = (socklen_t)hub_addr(&a, id);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), got = 0, k;
    struct pollfd p;
    long end = lcd_now_ms() + wait_ms;
    out[0] = 0;
    if (s < 0) return 0;
    if (connect(s, (struct sockaddr *)&a, al) != 0 || send(s, req, strlen(req), MSG_NOSIGNAL) < 0 || send(s, "\n", 1, MSG_NOSIGNAL) < 0) { close(s); return 0; }
    p.fd = s; p.events = POLLIN;
    while (got < n - 1 && !memchr(out, '\n', (size_t)got)) {
        long left = end - lcd_now_ms();
        if (left <= 0 || poll(&p, 1, (int)left) <= 0) break;
        if ((k = (int)recv(s, out + got, (size_t)(n - 1 - got), 0)) <= 0) break;
        got += k;
        out[got] = 0;
    }
    close(s);
    out[got] = 0;
    if (strchr(out, '\n')) *strchr(out, '\n') = 0;
    return got > 0;
}

static void *hub_thread(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        char line[64], rep[160];
        int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC), got = 0, k;
        struct pollfd p;
        if (c < 0) { if (errno == EINTR || errno == ECONNABORTED) continue; sleep_ms(500); continue; }
        p.fd = c; p.events = POLLIN;
        while (got < (int)sizeof line - 1 && poll(&p, 1, 1000) > 0 && (k = (int)recv(c, line + got, sizeof line - 1 - (size_t)got, 0)) > 0) {
            got += k; line[got] = 0;
            if (strchr(line, '\n')) break;
        }
        line[got] = 0;
        if (strchr(line, '\n')) *strchr(line, '\n') = 0;
        if (!strcmp(line, "INFO")) snprintf(rep, sizeof rep, "OK %d %s\n", s_hold, s_name);
        else if (!strcmp(line, "TAKE") || !strcmp(line, "TAKE dark") || !strcmp(line, "TAKE visit") || !strcmp(line, "GIVE")) {
            int take = line[0] == 'T';
            struct timespec until;
            pthread_mutex_lock(&s_mx);
            s_reply = 0; s_reply_why[0] = 0;
            if (take) s_want_take = !line[4] ? 1 : !strcmp(line + 5, "dark") ? 2 : 3; else s_want_give = 1;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 3;
            while (!s_reply && pthread_cond_timedwait(&s_cv, &s_mx, &until) == 0) {}
            if (!s_reply) { s_want_take = s_want_give = 0; snprintf(rep, sizeof rep, take ? "ERR its screen did not answer\n" : "BUSY\n"); }
            else if (s_reply > 0) snprintf(rep, sizeof rep, "OK\n");
            else snprintf(rep, sizeof rep, take ? "ERR %s\n" : "BUSY\n", s_reply_why[0] ? s_reply_why : "no");
            pthread_mutex_unlock(&s_mx);
        } else snprintf(rep, sizeof rep, "ERR unknown\n");
        if (send(c, rep, strlen(rep), MSG_NOSIGNAL) < 0) { /* it went away */ }
        close(c);
    }
    return NULL;
}

static void conf_home(void)
{
    char l[128];
    FILE *f = fopen(HUB_CONF, "r");
    s_home[0] = 0;
    if (!f) return;
    while (fgets(l, sizeof l, f)) {
        char *v;
        if (strncmp(l, "home=", 5)) continue;
        v = l + 5;
        v[strcspn(v, " \t\r\n")] = 0;
        snprintf(s_home, sizeof s_home, "%s", v);
    }
    fclose(f);
}

int lcd_hub_start(const char *id, const char *name, int (*idle)(void))
{
    struct sockaddr_un a;
    socklen_t al;
    int ls;
    pthread_t t;
    const char *tid = getenv("LCD_HUB_ID"), *tname = getenv("LCD_HUB_NAME");   /* tests: two copies of one server */
    snprintf(s_id, sizeof s_id, "%s", tid && *tid ? tid : id);
    snprintf(s_name, sizeof s_name, "%s", tname && *tname ? tname : name);
    s_idle = idle;
    s_is_hub = !strcmp(s_id, HUB_ID);
    s_start_t = lcd_now_ms();
    conf_home();
    if (s_is_hub) snprintf(s_home, sizeof s_home, HUB_ID);
    al = (socklen_t)hub_addr(&a, s_id);
    if ((ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0) return 0;
    if (bind(ls, (struct sockaddr *)&a, al) != 0 || listen(ls, 4) != 0) { close(ls); return 0; }
    if (pthread_create(&t, NULL, hub_thread, (void *)(intptr_t)ls) != 0) { close(ls); return 0; }
    pthread_detach(t);
    s_started = 1;
    return 1;
}

static void answer(int r, const char *why)
{
    pthread_mutex_lock(&s_mx);
    s_reply = r;
    snprintf(s_reply_why, sizeof s_reply_why, "%s", why ? why : "");
    s_want_take = s_want_give = 0;
    pthread_cond_broadcast(&s_cv);
    pthread_mutex_unlock(&s_mx);
}
/* warm: another program just let it go (a hand-off), so the panel is running: no restart, and the next frame sweeps in */
static int take(int rot, int dark, int warm, char *why, int n)
{
    if (s_hold) return 1;
    if (!hw_open(rot, !dark, warm, why, n)) return 0;
    s_hold = 1;
    s_dark = dark;
    s_visit = 0; s_recalled = 0;
    s_taken = lcd_now_ms();
    return 1;
}
int lcd_hub_taken_dark(void) { return s_dark; }
static void let_go(void)
{
    if (!s_hold) return;
    hw_close();
    s_hold = 0;
}

/* someone else holds the screen now (by its id in who), or none */
static int other_holder(char *who, int n)
{
    LcdHubServer s[8];
    int k = lcd_hub_servers(s, 8), i;
    for (i = 0; i < k; i++) if (!s[i].self && s[i].holding) { snprintf(who, n, "%s", s[i].id); return 1; }
    return 0;
}
static int is_running(const char *id)
{
    char r[96];
    return hub_ask(id, "INFO", r, sizeof r, 600) && !strncmp(r, "OK", 2);
}

int lcd_hub_poll(int rot)
{
    char why[96];
    int wt, wg;
    long t = lcd_now_ms();
    if (!s_started) return 0;
    pthread_mutex_lock(&s_mx);
    wt = s_want_take; wg = s_want_give;
    pthread_mutex_unlock(&s_mx);
    if (wt) {                                   /* another server handed it here */
        if (take(rot, wt == 2, 1, why, sizeof why)) { answer(1, NULL); if (wt == 3) { s_visit = 1; s_touched = 0; } }
        else answer(-1, why);
        return s_hold;
    }
    if (wg) {                                   /* the home server started and wants it back */
        /* a visit goes back unless someone pressed a key in it; otherwise only from an idle screen */
        if (s_hold && (s_visit ? !s_touched : (!s_idle || s_idle()))) { let_go(); answer(1, NULL); }
        else answer(-1, "busy");
        return s_hold;
    }
    if (s_hold || t < s_next_look) return s_hold;
    s_next_look = t + 2000;
    if (!s_is_hub && lcd_hub_has_hub()) return s_hold;   /* the hub hands the screen out */
    {
        char who[16];
        int home_here = s_home[0] && !strcmp(s_home, s_id);
        if (other_holder(who, sizeof who)) {
            /* at start, the home server asks for its screen back once */
            if (home_here && !s_home_tried) {
                char r[96];
                s_home_tried = 1;
                if (hub_ask(who, "GIVE", r, sizeof r, 3500) && !strncmp(r, "OK", 2)) take(rot, 0, 1, why, sizeof why);
            }
            return s_hold;
        }
        s_home_tried = 1;
        /* nobody has it: take it, unless the home server is another one that runs (it takes it) */
        if (s_home[0] && !home_here && is_running(s_home)) return s_hold;
        take(rot, 0, 0, why, sizeof why);       /* fails quietly when a program without the hub has the pins */
    }
    return s_hold;
}

static int hub_installed(void)
{
    struct stat st;
    return stat("/etc/systemd/system/lcd-hub.service", &st) == 0 || stat("/etc/init.d/lcd-hub", &st) == 0;
}
/* a hub hands the screen out here: it runs, or it is installed and starting (at boot, or after a restart: servers
 * wait 20 s for it, then take the screen themselves rather than leave it dark) */
int lcd_hub_has_hub(void)
{
    /* any thread may ask (a server's log line, its screen loop): the answer is kept 1.5 s, under a lock so no
     * thread sees the time set before the answer (the Halo 2 server hit that at start) */
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    static long last_t = -100000;
    static int last;
    long t = lcd_now_ms();
    int r;
    if (s_is_hub) return 1;
    if (getenv("LCD_HUB_NO_HUB")) return 0;
    pthread_mutex_lock(&mx);
    if (t - last_t >= 1500) {
        if (is_running(HUB_ID)) { s_hub_seen = t; last = 1; }
        else last = hub_installed() && (t - s_start_t < 20000 || (s_hub_seen && t - s_hub_seen < 20000));
        last_t = lcd_now_ms();
    }
    r = last;
    pthread_mutex_unlock(&mx);
    return r;
}
static int switch_to(const char *id, int dark, char *why, int n)
{
    char r[160];
    int rot = s_rot;
    why[0] = 0;
    if (!strcmp(id, s_id)) return 0;
    if (!is_running(id)) { snprintf(why, n, "It is not running."); return 0; }
    let_go();
    if (hub_ask(id, dark == 2 ? "TAKE visit" : dark ? "TAKE dark" : "TAKE", r, sizeof r, 3500) && !strncmp(r, "OK", 2)) {
        s_next_look = lcd_now_ms() + 5000;      /* do not take it back on the next look */
        return 1;
    }
    snprintf(why, n, "%s", r[0] ? (r[3] ? r + 4 : r) : "It did not answer.");
    if (!take(rot, 0, 1, r, sizeof r)) snprintf(why, n, "%s", r);
    return 0;
}
int lcd_hub_switch(const char *id, char *why, int n) { return switch_to(id, 0, why, n); }
int lcd_hub_visit(const char *id) { char why[96]; return switch_to(id, 2, why, sizeof why); }
void lcd_hub_touch(void) { s_touched = 1; }
int lcd_hub_recalled(void) { return s_recalled; }
int lcd_hub_recall(const char *id)
{
    char r[96], why[96];
    if (!hub_ask(id, "GIVE", r, sizeof r, 3500)) return -1;   /* gone: the screen comes back on the next look */
    if (strncmp(r, "OK", 2)) return 0;                     /* someone is using it */
    if (!take(s_rot, 0, 1, why, sizeof why)) return -1;
    s_recalled = 1;
    return 1;
}
int lcd_hub_home(int dark)
{
    char why[96];
    if (s_is_hub || !is_running(HUB_ID)) return 0;
    return switch_to(HUB_ID, dark, why, sizeof why);
}

/* the hub sockets listening now: their ids (from /proc/net/unix, where abstract names start with @) */
static int listening(char (*ids)[16], int max)
{
    char l[512];
    int n = 0;
    FILE *f = fopen("/proc/net/unix", "r");
    if (!f) return 0;
    while (fgets(l, sizeof l, f) && n < max) {
        char *p = strstr(l, "@" HUB_PREFIX), *e;
        int i, dup = 0;
        if (!p) continue;
        p += 1 + strlen(HUB_PREFIX);
        if ((e = strpbrk(p, " \t\r\n")) != NULL) *e = 0;
        if (!*p || strlen(p) >= 16) continue;
        for (i = 0; i < n; i++) if (!strcmp(ids[i], p)) dup = 1;
        if (!dup) snprintf(ids[n++], 16, "%s", p);
    }
    fclose(f);
    return n;
}
static int unit_installed(const Reg *r)
{
    char p[128];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s.conf", HUB_REG, r->id);
    if (stat(p, &st) == 0) return 1;
    if (!r->service[0]) return 0;
    snprintf(p, sizeof p, "/etc/systemd/system/%s.service", r->service);
    if (stat(p, &st) == 0) return 1;
    snprintf(p, sizeof p, "/lib/systemd/system/%s.service", r->service);
    if (stat(p, &st) == 0) return 1;
    snprintf(p, sizeof p, "/etc/init.d/%s", r->service);
    return stat(p, &st) == 0;
}
static int unit_active(const Reg *r)           /* a systemd service that runs (its cgroup is there) */
{
    char p[160];
    struct stat st;
    if (!r->service[0]) return 0;
    snprintf(p, sizeof p, "/sys/fs/cgroup/system.slice/%s.service", r->service);
    if (stat(p, &st) == 0) return 1;
    snprintf(p, sizeof p, "/sys/fs/cgroup/systemd/system.slice/%s.service", r->service);
    return stat(p, &st) == 0;
}

int lcd_hub_servers(LcdHubServer *s, int max)
{
    char ids[16][16];
    int nl = listening(ids, 16), n = 0, i, j;
    reg_load();
    for (i = 0; i < s_nreg && n < max; i++) {
        LcdHubServer *o = &s[n];
        int self = !strcmp(s_reg[i].id, s_id), run = 0;
        for (j = 0; j < nl; j++) if (!strcmp(ids[j], s_reg[i].id)) run = 1;
        memset(o, 0, sizeof *o);
        snprintf(o->id, sizeof o->id, "%s", s_reg[i].id);
        snprintf(o->name, sizeof o->name, "%s", self ? s_name : s_reg[i].name);
        o->accent = s_reg[i].accent;
        o->self = self;
        o->installed = self || unit_installed(&s_reg[i]);
        o->running = self ? s_started : run;
        o->active = self || run || unit_active(&s_reg[i]);
        if (!o->installed && !o->running) continue;
        n++;
    }
    for (j = 0; j < nl && n < max; j++) {      /* a server not registered, while it runs */
        int known = 0;
        for (i = 0; i < s_nreg; i++) if (!strcmp(ids[j], s_reg[i].id)) known = 1;
        if (known || !strcmp(ids[j], s_id) || !strcmp(ids[j], HUB_ID)) continue;
        memset(&s[n], 0, sizeof s[n]);
        snprintf(s[n].id, sizeof s[n].id, "%s", ids[j]);
        snprintf(s[n].name, sizeof s[n].name, "%s", ids[j]);
        s[n].installed = s[n].running = s[n].active = 1;
        s[n].accent = 0x9CACF0;
        n++;
    }
    for (i = 0; i < n; i++) {                  /* who holds it, and the running ones' own names */
        char r[96];
        if (s[i].self) { s[i].holding = s_hold; continue; }
        if (s[i].running && hub_ask(s[i].id, "INFO", r, sizeof r, 600) && !strncmp(r, "OK ", 3)) {
            s[i].holding = r[3] == '1';
            if (r[4] == ' ' && r[5]) snprintf(s[i].name, sizeof s[i].name, "%s", r + 5);
        } else s[i].running = 0;
    }
    return n;
}

int lcd_hub_installed(void)
{
    LcdHubServer s[8];
    int n = lcd_hub_servers(s, 8), i, k = 0;
    for (i = 0; i < n; i++) if (s[i].installed) k++;
    return k;
}
