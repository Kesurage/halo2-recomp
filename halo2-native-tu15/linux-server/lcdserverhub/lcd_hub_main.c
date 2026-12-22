/* lcd_hub_main.c - the hub on a Raspberry Pi's Waveshare 1.3inch LCD HAT: its own small service (lcd-hub), on the
 * screen from boot. It lists the game servers on this Pi (registered in /etc/lcd-hub.d, see lcd_hub.h) and hands the
 * screen to the one picked; that server hands it back from its menu or when its screen times out. From the
 * lcdserverhub repo, as lcd_hub.c is.
 *
 * Controls: joystick up / down pick a server, press or KEY1 opens it; KEY3 (or KEY2) turns the screen off; any key
 * wakes it. Left alone (the user, 2026-12-18) it tours the servers: after 8 s without a key, each running server's
 * own stats screen for 15 s in turn (a key there keeps that server); after 15 min without a key the screen goes off
 * until a key. /etc/lcd-hub.conf: rotate=180 (a HAT mounted the other way round), timeout=<seconds> before the screen
 * goes dark (default 900, 0 = never), tour_after=<seconds> (default 8, 0 = no tour), tour_each=<seconds> (default 15).
 *
 * Tests: LCD_HUB_SIM=1 (no hardware); LCD_HUB_DIR=<folder> for the test hook (default /run/lcd-hub): a file "input"
 * there holds key names (k1 k2 k3 up down left right press, shot), one pressed each tick; shot saves the screen as
 * shot<N>.ppm there.
 *
 * Built into each server program that carries the hub (run as "lcd-hub" or with --lcd-hub), or on its own with
 * -DLCD_HUB_STANDALONE. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ifaddrs.h>
#include <netinet/in.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include "lcd_hub.h"

#define W LCD_W
#define H LCD_H
#define C_INK 0x05070B
#define C_RED 0x000000
#define C_WHITE 0xF2F5FA
#define C_DIM 0x8A96AA
#define C_CARD 0x111722
#define C_CARD_HOT 0x1A2333
#define C_LINE 0x2A3446
#define C_RUN 0x5BD17A
#define C_WARNY 0xE8B04A
#include "lcd_draw.h"

static LcdHubServer s_sv[16];
static int s_n, s_sel, s_top, s_bl = 1, s_rot, s_timeout = 900, s_tour_after = 8, s_tour_each = 15;
static char s_toast[96], s_dir[256];
static long s_toast_until;

static int conf_int(const char *key, int def)
{
    char l[128];
    size_t kl = strlen(key);
    int v = def;
    FILE *f = fopen("/etc/lcd-hub.conf", "r");
    if (!f) return def;
    while (fgets(l, sizeof l, f)) if (!strncmp(l, key, kl) && l[kl] == '=') v = atoi(l + kl + 1);
    fclose(f);
    return v;
}
static void lan_ip(char *out, size_t n)
{
    struct ifaddrs *ifs = NULL, *f;
    snprintf(out, n, "no network");
    if (getifaddrs(&ifs)) return;
    for (f = ifs; f; f = f->ifa_next) {
        const unsigned char *ip;
        if (!f->ifa_addr || f->ifa_addr->sa_family != AF_INET) continue;
        ip = (const unsigned char *)&((struct sockaddr_in *)f->ifa_addr)->sin_addr;
        if (ip[0] == 127 || (ip[0] == 100 && ip[1] >= 64 && ip[1] < 128)) continue;
        snprintf(out, n, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        if (!strncmp(f->ifa_name, "eth", 3) || !strncmp(f->ifa_name, "en", 2)) break;
    }
    freeifaddrs(ifs);
}
static void toast(const char *s) { snprintf(s_toast, sizeof s_toast, "%s", s); s_toast_until = lcd_now_ms() + 3000; }

static const char *state(const LcdHubServer *s, uint32_t *c)
{
    if (s->running) { *c = C_RUN; return s->holding ? "running, on the screen" : "running"; }
    if (s->active) { *c = C_WARNY; return "running, old version"; }
    *c = C_DIM;
    return "stopped";
}

#define CARD_H 54
#define LIST_Y 40
#define CARDS ((H - LIST_Y - 20) / (CARD_H + 4))
static void draw(void)
{
    char t[64], ip[40];
    int i, y;
    time_t now = time(NULL);
    struct tm tm;
    for (y = 0; y < H; y++) fill(0, y, W, y + 1, mix(0x161C28, 0x05070B, y, H));
    /* the title bar: the hub's name, the time */
    fill(0, 0, W, 32, 0x0C111A);
    fill(0, 32, W, 33, C_LINE);
    text(10, 6, "Game servers", 18, C_WHITE);
    localtime_r(&now, &tm);
    strftime(t, sizeof t, "%H:%M", &tm);
    text(W - 10 - text_w(t, 15), 8, t, 15, C_DIM);
    if (s_sel >= s_n) s_sel = s_n ? s_n - 1 : 0;
    if (s_sel < s_top) s_top = s_sel;
    if (s_sel >= s_top + CARDS) s_top = s_sel - CARDS + 1;
    for (i = 0; i < CARDS && s_top + i < s_n; i++) {
        const LcdHubServer *s = &s_sv[s_top + i];
        int cy = LIST_Y + i * (CARD_H + 4), sel = s_top + i == s_sel;
        uint32_t sc;
        const char *st = state(s, &sc);
        rbox(6, cy, W - 6, cy + CARD_H, 9, sel ? C_CARD_HOT : C_CARD, sel ? s->accent : C_LINE, sel ? 2 : 1);
        rbox(12, cy + 9, 17, cy + CARD_H - 9, 2, s->accent, 0, 0);
        text_fit(26, cy + 6, W - 60, s->name, 19, C_WHITE);
        disc(30, cy + 40, 3.5f, sc);
        text_fit(38, cy + 32, W - 66, st, 12, sc);
        if (s->running) tri(W - 20, cy + CARD_H / 2, 6, 1, sel ? s->accent : C_DIM);
    }
    if (!s_n) {
        text(14, 60, "No game servers", 17, C_WHITE);
        text(14, 84, "are installed on this Pi.", 13, C_DIM);
    }
    if (s_n > CARDS) {
        int track = CARDS * (CARD_H + 4) - 4, th = track * CARDS / s_n, ty = LIST_Y + track * s_top / s_n;
        fill(W - 3, LIST_Y, W, LIST_Y + track, C_LINE);
        fill(W - 3, ty, W, ty + th, C_WHITE);
    }
    fill(0, H - 20, W, H, 0x0C111A);
    fill(0, H - 20, W, H - 19, C_LINE);
    lan_ip(ip, sizeof ip);
    text(8, H - 17, "KEY1 open  KEY3 off", 11, C_DIM);
    text(W - 8 - text_w(ip, 11), H - 17, ip, 11, C_DIM);
    if (s_toast[0] && lcd_now_ms() < s_toast_until) {
        fill(0, 0, W, 32, 0x3A1414);
        fill(0, 32, W, 33, 0xE0533F);
        text_fit(8, 8, W - 16, s_toast, 13, C_WHITE);
    }
}

static void open_sel(void)
{
    char why[96];
    const LcdHubServer *s;
    if (s_sel >= s_n) return;
    s = &s_sv[s_sel];
    if (!s->running) {
        snprintf(why, sizeof why, s->active ? "%s needs an update first." : "%s is stopped.", s->name);
        toast(why);
        return;
    }
    if (!lcd_hub_switch(s->id, why, sizeof why)) toast(why[0] ? why : "It did not take the screen.");
}

/* the test hook */
static char s_inj[64][8];
static int s_inj_n, s_inj_at, s_shot_n;
static unsigned injected(void)
{
    static const char *const names[] = { "k1", "k2", "k3", "up", "down", "left", "right", "press" };
    char path[300];
    int i;
    if (s_inj_at >= s_inj_n) {
        FILE *f;
        snprintf(path, sizeof path, "%s/input", s_dir);
        if (!(f = fopen(path, "r"))) return 0;
        s_inj_n = s_inj_at = 0;
        while (s_inj_n < 64 && fscanf(f, "%7s", s_inj[s_inj_n]) == 1) s_inj_n++;
        fclose(f);
        remove(path);
        if (!s_inj_n) return 0;
    }
    {
        const char *k = s_inj[s_inj_at++];
        if (!strcmp(k, "shot")) {
            FILE *f;
            draw();
            snprintf(path, sizeof path, "%s/shot%d.ppm", s_dir, ++s_shot_n);
            if ((f = fopen(path, "wb")) != NULL) {
                fprintf(f, "P6\n%d %d\n255\n", W, H);
                for (i = 0; i < W * H; i++) { uint16_t c = s_fb[i]; fputc((c >> 8) & 0xF8, f); fputc((c >> 3) & 0xFC, f); fputc((c << 3) & 0xF8, f); }
                fclose(f);
            }
            return 0;
        }
        for (i = 0; i < 8; i++) if (!strcmp(k, names[i])) return 1u << i;
    }
    return 0;
}

/* the idle tour: the next running server after the one at *at (its index in s_sv), lent the screen; 1 = it took it */
static char s_tour_id[16];
static int tour_next(int *at)
{
    int i;
    s_n = lcd_hub_servers(s_sv, 16);
    for (i = 1; i <= s_n; i++) {
        int j = (*at + i) % s_n;
        if (!s_sv[j].running || s_sv[j].self) continue;
        if (lcd_hub_visit(s_sv[j].id)) { *at = j; snprintf(s_tour_id, sizeof s_tour_id, "%s", s_sv[j].id); return 1; }
    }
    return 0;
}

int lcd_hub_main(int argc, char **argv)
{
    unsigned was = 0;
    long last_key = lcd_now_ms(), next_draw = 0, next_list = 0, taken = -1, rep_at[8] = { 0 };
    int dirty = 1, i, held = 0, touring = 0, tour_at = -1;
    long tour_until = 0, tour_retry = 0;
    const char *d = getenv("LCD_HUB_DIR");
    (void)argc; (void)argv;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(s_dir, sizeof s_dir, "%s", d && *d ? d : "/run/lcd-hub");
    s_rot = conf_int("rotate", 0) == 180 ? 180 : 0;
    s_timeout = conf_int("timeout", 900);
    s_tour_after = conf_int("tour_after", 8);
    s_tour_each = conf_int("tour_each", 15);
    if (s_tour_each < 3) s_tour_each = 3;
    if (!lcd_hub_start("hub", "Hub", NULL)) { fprintf(stderr, "lcd-hub: another hub runs here\n"); return 1; }
    printf("lcd-hub: the screen's hub is on (servers registered in /etc/lcd-hub.d)\n");
    for (;;) {
        unsigned k, ev;
        long t = lcd_now_ms();
        struct timespec tick = { 0, 40000000 };
        if (!lcd_hub_poll(s_rot)) {             /* a server has the screen */
            held = 0;
            if (touring && (t >= tour_until || (s_timeout > 0 && t - last_key >= (long)s_timeout * 1000))) {
                int r = lcd_hub_recall(s_tour_id);
                if (r == 0) touring = 0;        /* a key was pressed there: it stays, the tour ends */
                else if (r < 0) touring = 0;    /* it went away: the screen comes back on the next look */
                if (r == 1) continue;           /* back here: on to the next one (below) */
            }
            tick.tv_nsec = 25000000;           /* a hand-off back here is served within 25 ms */
            nanosleep(&tick, NULL);
            continue;
        }
        if (!held || lcd_hub_taken_ms() != taken) {   /* back from a server (lit, or dark after its timeout) */
            held = 1; taken = lcd_hub_taken_ms();
            if (touring && lcd_hub_recalled()) {      /* the tour: the next server, or off after the long timeout */
                was = lcd_keys(); dirty = 1; next_list = 0;
                if (s_timeout > 0 && t - last_key >= (long)s_timeout * 1000) {
                    touring = 0; s_bl = 0; lcd_backlight(0);
                    printf("lcd-hub: no key for %d s: the screen is off\n", s_timeout);
                } else if (tour_next(&tour_at)) { tour_until = t + s_tour_each * 1000L; continue; }
                else { touring = 0; s_bl = 1; lcd_backlight(1); }
            } else {
                touring = 0;
                s_bl = !lcd_hub_taken_dark();
                lcd_backlight(s_bl);
                last_key = t; dirty = 1; next_list = 0; was = lcd_keys();
                printf("lcd-hub: the screen is back at the hub%s\n", s_bl ? "" : " (dark)");
            }
        }
        if (t >= next_list) { s_n = lcd_hub_servers(s_sv, 16); next_list = t + 2000; dirty = 1; }
        k = lcd_keys();
        ev = (k & ~was) | injected();
        for (i = 3; i < 5; i++) {               /* up and down repeat when held */
            unsigned b = 1u << i;
            if (!(k & b)) continue;
            if (!(was & b)) { rep_at[i] = t + 450; continue; }
            if (t >= rep_at[i]) { ev |= b; rep_at[i] = t + 150; }
        }
        was = k;
        if (ev) {
            last_key = t;
            if (!s_bl) { s_bl = 1; lcd_backlight(1); dirty = 1; ev = 0; next_list = 0; }   /* waking does nothing else */
        } else if (s_bl && s_timeout > 0 && t - last_key >= (long)s_timeout * 1000) { s_bl = 0; lcd_backlight(0); }
        if (ev & (LCD_K2 | LCD_K3)) { s_bl = 0; lcd_backlight(0); s_toast_until = 0; }
        if ((ev & LCD_UP) && s_n) { s_sel = (s_sel + s_n - 1) % s_n; dirty = 1; }
        if ((ev & LCD_DOWN) && s_n) { s_sel = (s_sel + 1) % s_n; dirty = 1; }
        if (ev & (LCD_K1 | LCD_PRESS)) { open_sel(); dirty = 1; if (!lcd_hub_holding()) continue; }
        if (s_bl && !touring && s_tour_after > 0 && t - last_key >= s_tour_after * 1000L && t >= tour_retry) {   /* left alone: the tour */
            tour_at = -1;
            if (tour_next(&tour_at)) {
                touring = 1; tour_until = t + s_tour_each * 1000L;
                printf("lcd-hub: no key for %d s: touring the servers' screens\n", s_tour_after);
                continue;
            }
            tour_retry = t + 5000;              /* none running: look again in 5 s */
        }
        if (s_bl && (dirty || t >= next_draw)) {
            draw(); lcd_flush(s_fb);
            dirty = 0; next_draw = t + 1000;
        }
        nanosleep(&tick, NULL);
    }
    return 0;
}

#ifdef LCD_HUB_STANDALONE
int main(int argc, char **argv) { return lcd_hub_main(argc, argv); }
#endif
