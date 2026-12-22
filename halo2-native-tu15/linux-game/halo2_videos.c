/* halo2_videos.c - the Multiplayer Map Pack's bonus videos on Linux: what config.exe's EXTRAS page does with them
 * (native/config/extras.c). The settings app (Python + Tk) lists, plays and re-encodes them with this program.
 *
 *   halo2_videos list <install folder> [--lang <code>]
 *   halo2_videos play <install folder> <id> [--lang <code>] [--fullscreen]
 *   halo2_videos encode <install folder> <id|all>
 *   halo2_videos encoder
 *
 * list: one line a video, fields split by a tab: id, title, state (sfd, mp4 or none), length in seconds (- when not
 *   known), size in bytes, .sfd videos of it left to re-encode (the first video has one for each language).
 * play: a window with the player's keys (Space pause, S subtitles, F11/Enter full screen, Esc close; pad: A pause,
 *   X subtitles, START full screen, B close). A .sfd is decoded here (native/config/media.c). A re-encoded .mp4 is
 *   decoded by the player's ffmpeg into the same window, or, without ffmpeg, opened with xdg-open ("OPENED xdg-open").
 * encode: H.264 + AAC .mp4 beside the .sfd, which goes once its .mp4 is complete and checked. Nothing is shipped for
 *   it: the player's own ffmpeg, with the first H.264 encoder of it that works here. Lines on stdout:
 *     ITEM <number> <count> <title>       a video starts
 *     PROGRESS <0..100> <title>           how far through all that was asked for
 *     DONE <id> <bytes before> <bytes after>
 *     ERROR <text>, or OK <text>          at the end
 *   SIGTERM, SIGINT, SIGHUP or a reader that went away stop it: the unfinished file goes, the .sfd stays.
 * encoder: "ENCODER ffmpeg <name>", or "NONE" and exit 3.
 *
 * Exit: 0 done, 1 failed, 2 usage, 3 no H.264 encoder on this system, 4 the video is not installed, 5 stopped,
 * 6 no window could be opened.
 * H2_FFMPEG names the ffmpeg to use (else the PATH and the usual folders). */
#define _GNU_SOURCE
#include "windows.h"             /* installer/posix: media.c's file calls */
#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "media.h"
#include "menu_font.h"

enum { EX_DONE = 0, EX_FAILED = 1, EX_BAD_USAGE = 2, EX_NO_ENCODER = 3, EX_NOT_INSTALLED = 4, EX_STOPPED = 5, EX_NO_WINDOW = 6 };
#define PATHN 4096

/* ---- the videos (extras.c's list) -------------------------------------------------------------------------------- */
typedef struct {
    const char *id, *title, *dir;             /* dir: under extras/movies */
    int parts, per_language, subtitles;
} Video;
static const Video VIDEOS[] = {
    { "beach",       "Another Day at the Beach",    "movie1",    1, 1, 0 },
    { "killtacular", "Halo 2: Killtacular",         "movie2",    3, 0, 1 },
    { "audiotest",   "Audio Test",                  "soundtest", 1, 0, 0 },
    { "trailer",     "Halo 2 Announcement Trailer", "movie3",    1, 0, 0 },
    { "e32000",      "Halo E3 2000",                "movie4",    1, 0, 0 },
};
#define NVID ((int)(sizeof VIDEOS / sizeof VIDEOS[0]))

/* the disc's language folders, the codes settings.ini and Linux use, and h2_lang_table.h's column (-1: English) */
static const struct { const char *disc, *code; int col; } LANGS[] = {
    { "en", "en", -1 }, { "de", "de", 1 }, { "fr", "fr", 2 }, { "it", "it", 4 },
    { "sp", "es", 3 }, { "jp", "ja", 0 }, { "ko", "ko", 5 }, { "ch", "zh", 6 } };
#define NLANG ((int)(sizeof LANGS / sizeof LANGS[0]))

static char s_extras[PATHN];
static int s_lang;                             /* index in LANGS */
static volatile LONG s_cancel;

static int lang_index(const char *code)
{
    int i;
    for (i = 0; code && i < NLANG; i++)
        if (!strncasecmp(code, LANGS[i].disc, 2) || !strncasecmp(code, LANGS[i].code, 2)) return i;
    return -1;
}
static int system_lang(void)
{
    static const char *const vars[] = { "LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG" };
    size_t i;
    for (i = 0; i < sizeof vars / sizeof *vars; i++) {
        const char *v = getenv(vars[i]);
        if (v && *v) { int l = lang_index(v); return l < 0 ? 0 : l; }
    }
    return 0;
}

/* the player's words in the chosen language: the settings app's own table */
static const char *tr(const char *en)
{
    static const struct { const char *en, *tr[7]; } rows[] = {
#include "h2_lang_table.h"
    };
    size_t i;
    int c = LANGS[s_lang].col;
    if (c < 0) return en;
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++)
        if (!strcmp(rows[i].en, en)) return rows[i].tr[c] ? rows[i].tr[c] : en;
    return en;
}

static unsigned long long fsize(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) ? (unsigned long long)st.st_size : 0;
}

/* The files of video i (language l for the first one): its .mp4 when re-encoded, else its .sfd part(s). 0: none. */
static int video_files(int i, int l, char out[3][PATHN], int *mp4)
{
    const Video *v = &VIDEOS[i];
    char dir[PATHN - 64];
    int k;
    if (v->per_language) snprintf(dir, sizeof dir, "%.3900s/movies/%s/%s", s_extras, v->dir, LANGS[l].disc);
    else snprintf(dir, sizeof dir, "%.3900s/movies/%s", s_extras, v->dir);
    snprintf(out[0], PATHN, "%s/%s", dir, v->parts > 1 ? "killtacular.mp4" : "ddmovie.mp4");
    if (fsize(out[0])) { *mp4 = 1; return 1; }
    *mp4 = 0;
    for (k = 0; k < v->parts; k++) {
        if (v->parts > 1) snprintf(out[k], PATHN, "%s/kill_part%d.sfd", dir, k + 1);
        else snprintf(out[k], PATHN, "%s/ddmovie.sfd", dir);
        if (!fsize(out[k])) return 0;
    }
    return v->parts;
}

/* The language to show video i in: the player's when installed, else English, else any. */
static int video_lang(int i)
{
    char f[3][PATHN];
    int mp4, k;
    if (!VIDEOS[i].per_language || video_files(i, s_lang, f, &mp4)) return s_lang;
    for (k = 0; k < NLANG; k++) if (video_files(i, k, f, &mp4)) return k;
    return 0;
}

static int video_by_id(const char *id)
{
    int i;
    for (i = 0; i < NVID; i++) if (!strcmp(id, VIDEOS[i].id)) return i;
    if (id[0] >= '1' && id[0] < '1' + NVID && !id[1]) return id[0] - '1';
    return -1;
}

/* ---- reading an .mp4's index: its size, length and streams --------------------------------------------------------- */
typedef struct {
    int w, h, h264, rate, ch;
    double vlen, alen, fps;
} Mp4Info;

static unsigned rd32(const uint8_t *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }
static unsigned long long rd64(const uint8_t *p) { return (unsigned long long)rd32(p) << 32 | rd32(p + 4); }

typedef struct { uint32_t type; const uint8_t *p; size_t n; } Box;
static int box_next(const uint8_t **p, const uint8_t *end, Box *b)
{
    unsigned long long sz;
    size_t hd = 8;
    if (end - *p < 8) return 0;
    sz = rd32(*p);
    b->type = rd32(*p + 4);
    if (sz == 1) { if (end - *p < 16) return 0; sz = rd64(*p + 8); hd = 16; }
    else if (sz == 0) sz = (unsigned long long)(end - *p);
    if (sz < hd || sz > (unsigned long long)(end - *p)) return 0;
    b->p = *p + hd;
    b->n = (size_t)sz - hd;
    *p += sz;
    return 1;
}
#define FCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
static int box_find(const Box *in, uint32_t type, Box *out)
{
    const uint8_t *p = in->p, *end = in->p + in->n;
    while (box_next(&p, end, out)) if (out->type == type) return 1;
    return 0;
}

static void mp4_track(const Box *trak, Mp4Info *mi)
{
    Box mdia, mdhd, hdlr, minf, stbl, stsd, stts;
    double scale, len, total = 0;
    unsigned i, n;
    const uint8_t *e;
    if (!box_find(trak, FCC('m','d','i','a'), &mdia) || !box_find(&mdia, FCC('m','d','h','d'), &mdhd) ||
        !box_find(&mdia, FCC('h','d','l','r'), &hdlr) || !box_find(&mdia, FCC('m','i','n','f'), &minf) ||
        !box_find(&minf, FCC('s','t','b','l'), &stbl) || !box_find(&stbl, FCC('s','t','s','d'), &stsd) ||
        !box_find(&stbl, FCC('s','t','t','s'), &stts)) return;
    if (mdhd.n < 24 || hdlr.n < 12 || stsd.n < 8 + 36 || stts.n < 8) return;
    if (mdhd.p[0] == 1) {
        if (mdhd.n < 32) return;
        scale = rd32(mdhd.p + 20); len = (double)rd64(mdhd.p + 24);
    } else { scale = rd32(mdhd.p + 12); len = rd32(mdhd.p + 16); }
    if (scale <= 0) return;
    len /= scale;
    e = stsd.p + 8;                                          /* the first sample entry */
    if (rd32(hdlr.p + 8) == FCC('v','i','d','e') && !mi->w) {
        mi->h264 = rd32(e + 4) == FCC('a','v','c','1') || rd32(e + 4) == FCC('a','v','c','3');
        mi->w = e[32] << 8 | e[33];
        mi->h = e[34] << 8 | e[35];
        n = rd32(stts.p + 4);
        for (i = 0; i < n && 8 + 8 * ((size_t)i + 1) <= stts.n; i++) total += rd32(stts.p + 8 + 8 * (size_t)i);
        mi->vlen = len;
        mi->fps = len > 0 ? total / len : 0;
    } else if (rd32(hdlr.p + 8) == FCC('s','o','u','n') && !mi->ch) {
        mi->ch = e[24] << 8 | e[25];
        mi->rate = (int)scale;                               /* the media's time scale is the sample rate */
        mi->alen = len;
    }
}

/* 1 when the file has a whole index with a video track in it. An unfinished file has none. */
static int mp4_info(const char *path, Mp4Info *mi)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC), ok = 0;
    off_t at = 0, end;
    memset(mi, 0, sizeof *mi);
    if (fd < 0) return 0;
    end = lseek(fd, 0, SEEK_END);
    while (at + 8 <= end) {
        uint8_t h[16];
        unsigned long long sz, hd = 8;
        ssize_t got = pread(fd, h, 16, at);
        if (got < 8) break;
        sz = rd32(h);
        if (sz == 1) { if (got < 16) break; sz = rd64(h + 8); hd = 16; }
        else if (sz == 0) sz = (unsigned long long)(end - at);
        if (sz < hd || sz > (unsigned long long)(end - at)) break;    /* cut short */
        if (rd32(h + 4) == FCC('m','o','o','v') && sz < (64u << 20)) {
            uint8_t *b = malloc((size_t)sz);
            if (b && pread(fd, b, (size_t)sz, at) == (ssize_t)sz) {
                const uint8_t *p = b + hd;
                Box t;
                while (box_next(&p, b + sz, &t))
                    if (t.type == FCC('t','r','a','k')) mp4_track(&t, mi);
                ok = mi->w > 0 && mi->h > 0;
            }
            free(b);
        }
        at += (off_t)sz;
    }
    if (at != end) ok = 0;
    close(fd);
    return ok;
}

/* A .sfd's length from the time stamps of its first and last pictures; 0 when not known. */
static double sfd_length(const char *path)
{
    enum { WIN = 4 << 20 };
    uint8_t *b = malloc(WIN);
    int fd = open(path, O_RDONLY | O_CLOEXEC), pass;
    long long first = -1, last = -1;
    off_t size = fd >= 0 ? lseek(fd, 0, SEEK_END) : 0;
    for (pass = 0; pass < 2 && b && fd >= 0; pass++) {
        off_t at = pass && size > WIN ? size - WIN : 0;
        ssize_t n = pread(fd, b, WIN, at), i;
        for (i = 0; i + 32 < n; i++) {
            const uint8_t *p = b + i + 6, *e = b + i + 32;
            long long pts;
            if (b[i] || b[i + 1] || b[i + 2] != 1 || b[i + 3] != 0xE0) continue;
            while (p < e && *p == 0xFF) p++;
            if (p < e && (*p >> 6) == 1) p += 2;
            if (p + 5 > e || ((*p >> 4) != 2 && (*p >> 4) != 3) || !(p[0] & 1) || !(p[2] & 1) || !(p[4] & 1)) continue;
            pts = (long long)(p[0] >> 1 & 7) << 30 | p[1] << 22 | (p[2] >> 1) << 15 | p[3] << 7 | p[4] >> 1;
            if (!pass) { first = pts; break; }
            if (pts > last) last = pts;
        }
    }
    if (fd >= 0) close(fd);
    free(b);
    return first >= 0 && last > first ? (double)(last - first) / 90000.0 + 1001.0 / 30000.0 : 0;
}

static double files_length(char f[3][PATHN], int n, int mp4)
{
    double t = 0;
    int k;
    if (mp4) { Mp4Info mi; return mp4_info(f[0], &mi) ? mi.vlen : 0; }
    for (k = 0; k < n; k++) {
        double p = sfd_length(f[k]);
        if (p <= 0) return 0;
        t += p;
    }
    return t;
}

static int cmd_list(void)
{
    int i, k;
    for (i = 0; i < NVID; i++) {
        char f[3][PATHN], len[32] = "-";
        int mp4 = 0, left = 0, n;
        unsigned long long bytes = 0;
        for (k = 0; k < (VIDEOS[i].per_language ? NLANG : 1); k++)
            if (video_files(i, k, f, &mp4) && !mp4) left++;
        n = video_files(i, video_lang(i), f, &mp4);
        if (n) {
            double t = files_length(f, n, mp4);
            if (t > 0) snprintf(len, sizeof len, "%.1f", t);
            for (k = 0; k < n; k++) bytes += fsize(f[k]);
        }
        printf("%s\t%s\t%s\t%s\t%llu\t%d\n", VIDEOS[i].id, VIDEOS[i].title, !n ? "none" : mp4 ? "mp4" : "sfd", len, bytes, left);
    }
    return EX_DONE;
}

/* ---- the player's own programs ------------------------------------------------------------------------------------- */
static int runs(const char *p) { return fsize(p) && access(p, X_OK) == 0; }
static int find_program(const char *name, char *out, size_t n)
{
    static const char *const more[] = { "/usr/bin", "/usr/local/bin", "/home/linuxbrew/.linuxbrew/bin", "/snap/bin" };
    const char *path = getenv("PATH"), *home = getenv("HOME");
    size_t i;
    while (path && *path) {
        size_t l = strcspn(path, ":");
        snprintf(out, n, "%.*s/%s", (int)l, path, name);
        if (l && runs(out)) return 1;
        path += l;
        if (*path) path++;
    }
    for (i = 0; i < sizeof more / sizeof *more; i++) {
        snprintf(out, n, "%s/%s", more[i], name);
        if (runs(out)) return 1;
    }
    snprintf(out, n, "%s/.local/bin/%s", home ? home : "", name);
    return home && runs(out);
}
static int find_ffmpeg(char *out, size_t n)
{
    const char *e = getenv("H2_FFMPEG");
    if (e && *e) { snprintf(out, n, "%s", e); return runs(out); }
    return find_program("ffmpeg", out, n);
}

/* The AppImage's Python sets these for itself: the system's programs get the caller's own back (setup.py host_env). */
static void host_env(void)
{
    static const char *const drop[] = { "PYTHONHOME", "PYTHONPATH", "PYTHONNOUSERSITE", "PYTHONDONTWRITEBYTECODE",
                                        "TCL_LIBRARY", "TK_LIBRARY" };
    const char *o = getenv("H2_ORIG_LD_LIBRARY_PATH");
    size_t i;
    if (!o) return;
    if (*o) setenv("LD_LIBRARY_PATH", o, 1); else unsetenv("LD_LIBRARY_PATH");
    unsetenv("H2_ORIG_LD_LIBRARY_PATH");
    for (i = 0; i < sizeof drop / sizeof *drop; i++) unsetenv(drop[i]);
}

/* Starts a program with the given stdin, stdout and stderr (-1: /dev/null). tied: it ends when this one does. */
static pid_t spawn(char *const *argv, int in, int out, int err, int tied)
{
    pid_t parent = getpid(), pid;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        sigset_t none;
        int nul = open("/dev/null", O_RDWR), fd[3], i;
        if (tied) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != parent) _exit(127);
        }
        fd[0] = in < 0 ? nul : in; fd[1] = out < 0 ? nul : out; fd[2] = err < 0 ? nul : err;
        for (i = 0; i < 3; i++) if (fd[i] < 3) fd[i] = fcntl(fd[i], F_DUPFD, 3);   /* out of the way of 0..2 */
        for (i = 0; i < 3; i++) dup2(fd[i], i);
        signal(SIGPIPE, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGHUP, SIG_DFL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        host_env();
        execv(argv[0], argv);
        _exit(127);
    }
    return pid;
}
static int reap(pid_t pid)
{
    int st = 0;
    if (pid <= 0) return 255;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return 255;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
}

/* ---- pictures and sound to ffmpeg: a Matroska stream (raw I420 + 16-bit PCM) on its stdin ---------------------------- */
typedef struct { uint8_t *b; size_t n, cap; } Buf;
static void put(Buf *o, const void *p, size_t n)
{
    if (o->n + n > o->cap) {
        o->cap = (o->n + n) * 2;
        o->b = realloc(o->b, o->cap);
        if (!o->b) { fprintf(stderr, "out of memory\n"); _exit(EX_FAILED); }
    }
    memcpy(o->b + o->n, p, n);
    o->n += n;
}
static void put_id(Buf *o, unsigned id)
{
    int s;
    for (s = 24; s >= 0; s -= 8) if (id >> s) { uint8_t c = (uint8_t)(id >> s); put(o, &c, 1); }
}
static void put_size(Buf *o, unsigned long long n)     /* always 8 bytes */
{
    uint8_t c[8];
    int i;
    for (i = 0; i < 8; i++) c[i] = (uint8_t)(n >> (56 - 8 * i));
    c[0] = 0x01;
    put(o, c, 8);
}
#define SIZE_UNKNOWN 0xFFFFFFFFFFFFFFull
static void el_data(Buf *o, unsigned id, const void *p, size_t n) { put_id(o, id); put_size(o, n); if (n) put(o, p, n); }
static void el_uint(Buf *o, unsigned id, unsigned long long v)
{
    uint8_t c[8];
    int i;
    for (i = 0; i < 8; i++) c[i] = (uint8_t)(v >> (56 - 8 * i));
    el_data(o, id, c, 8);
}
static void el_str(Buf *o, unsigned id, const char *s) { el_data(o, id, s, strlen(s)); }
static void el_box(Buf *o, unsigned id, Buf *in) { el_data(o, id, in->b, in->n); in->n = 0; }

#define TICK 100000                                    /* ns: block times are in 0.1 ms */
static void mkv_head(Buf *o, int w, int h, double fps, int ch, int rate)
{
    Buf a = { 0 }, b = { 0 }, c = { 0 }, d = { 0 };
    el_uint(&a, 0x4286, 1); el_uint(&a, 0x42F7, 1); el_uint(&a, 0x42F2, 4); el_uint(&a, 0x42F3, 8);
    el_str(&a, 0x4282, "matroska"); el_uint(&a, 0x4287, 2); el_uint(&a, 0x4285, 2);
    el_box(o, 0x1A45DFA3, &a);
    put_id(o, 0x18538067); put_size(o, SIZE_UNKNOWN);  /* the segment */
    el_uint(&a, 0x2AD7B1, TICK); el_str(&a, 0x4D80, "halo2_videos"); el_str(&a, 0x5741, "halo2_videos");
    el_box(o, 0x1549A966, &a);
    /* the pictures: BT.601, limited range, as MPEG-1 video is; ffmpeg passes it on to the .mp4 */
    el_uint(&d, 0x55B1, 6); el_uint(&d, 0x55B9, 1); el_uint(&d, 0x55BA, 6); el_uint(&d, 0x55BB, 6);
    el_uint(&c, 0xB0, (unsigned)w); el_uint(&c, 0xBA, (unsigned)h); el_data(&c, 0x2EB524, "I420", 4);
    el_box(&c, 0x55B0, &d);
    el_uint(&b, 0xD7, 1); el_uint(&b, 0x73C5, 1); el_uint(&b, 0x83, 1); el_uint(&b, 0x9C, 0);
    el_str(&b, 0x86, "V_UNCOMPRESSED"); el_uint(&b, 0x23E383, (unsigned long long)(1e9 / fps + 0.5));
    el_box(&b, 0xE0, &c);
    el_box(&a, 0xAE, &b);
    if (ch) {
        union { double d; unsigned long long u; } f;
        f.d = rate;
        el_uint(&c, 0xB5, f.u);                        /* a float's 8 bytes, high one first */
        el_uint(&c, 0x9F, (unsigned)ch); el_uint(&c, 0x6264, 16);
        el_uint(&b, 0xD7, 2); el_uint(&b, 0x73C5, 2); el_uint(&b, 0x83, 2); el_uint(&b, 0x9C, 0);
        el_str(&b, 0x86, "A_PCM/INT/LIT");
        el_box(&b, 0xE1, &c);
        el_box(&a, 0xAE, &b);
    }
    el_box(o, 0x1654AE6B, &a);
    free(a.b); free(b.b); free(c.b); free(d.b);
}
static void mkv_cluster(Buf *o, long long t)
{
    put_id(o, 0x1F43B675); put_size(o, SIZE_UNKNOWN);
    el_uint(o, 0xE7, (unsigned long long)t);
}
static void mkv_block(Buf *o, int track, int rel, size_t n)   /* its n bytes follow */
{
    uint8_t h[4] = { (uint8_t)(0x80 | track), (uint8_t)(rel >> 8), (uint8_t)rel, 0x80 };
    put_id(o, 0xA3); put_size(o, n + 4); put(o, h, 4);
}

/* 1 written, 0 the reader has gone, -1 stopped */
static int feed(int fd, Buf *o)
{
    size_t at = 0;
    while (at < o->n) {
        struct pollfd pf = { fd, POLLOUT, 0 };
        ssize_t r;
        if (s_cancel) return -1;
        if (poll(&pf, 1, 200) <= 0) continue;
        r = write(fd, o->b + at, o->n - at);
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (r <= 0) return 0;
        at += (size_t)r;
    }
    o->n = 0;
    return 1;
}

/* ---- ffmpeg as the encoder ------------------------------------------------------------------------------------------ */
typedef struct { const char *name; const char *before[4], *args[12]; } Enc;
static const Enc ENCODERS[] = {
    { "libx264",     { 0 }, { "-pix_fmt", "yuv420p", "-preset", "medium", "-profile:v", "high" } },
    { "h264_nvenc",  { 0 }, { "-pix_fmt", "yuv420p", "-profile:v", "high" } },
    { "h264_vaapi",  { "-vaapi_device", "/dev/dri/renderD128" }, { "-vf", "format=nv12,hwupload" } },
    { "libopenh264", { 0 }, { "-pix_fmt", "yuv420p" } },
};
#define NENC ((int)(sizeof ENCODERS / sizeof ENCODERS[0]))
typedef struct { pid_t pid; int in, err; } Ff;

/* ffmpeg reading the stream from f->in; dst NULL only tries the encoder. */
static int ff_start(Ff *f, const char *ffmpeg, const Enc *e, int w, int h, double fps, int ch, const char *dst)
{
    const char *a[64];
    char rate[32], vb[32];
    int n = 0, i, p[2];
    if (fps > 29.9 && fps < 30.0) snprintf(rate, sizeof rate, "30000/1001");
    else snprintf(rate, sizeof rate, "%d/1000", (int)(fps * 1000 + 0.5));
    snprintf(vb, sizeof vb, "%d", (int)(2500000.0 * w * h / (640.0 * 480.0)));     /* as config.exe */
#define A(s) a[n++] = (s)
    A(ffmpeg); A("-hide_banner"); A("-loglevel"); A("error"); A("-y");
    for (i = 0; i < 4 && e->before[i]; i++) A(e->before[i]);
    A("-f"); A("matroska"); A("-i"); A("pipe:0");
    A("-map"); A("0:v:0");
    if (ch) { A("-map"); A("0:a:0"); }
    A("-c:v"); A(e->name);
    for (i = 0; i < 12 && e->args[i]; i++) A(e->args[i]);
    A("-r"); A(rate); A("-b:v"); A(vb);
    if (ch) { A("-c:a"); A("aac"); A("-b:a"); A(ch > 2 ? "384k" : "192k"); }
    if (dst) { A("-movflags"); A("+faststart"); A("-f"); A("mp4"); A(dst); }
    else { A("-f"); A("null"); A("-"); }
    A(NULL);
#undef A
    if (pipe2(p, O_CLOEXEC)) return 0;
    f->err = memfd_create("ffmpeg", MFD_CLOEXEC);
    f->pid = spawn((char *const *)a, p[0], -1, f->err, 1);
    close(p[0]);
    f->in = p[1];
    fcntl(f->in, F_SETFL, O_NONBLOCK);
    fcntl(f->in, F_SETPIPE_SZ, 1 << 20);
    if (f->pid > 0) return 1;
    close(f->in);
    close(f->err);
    return 0;
}
/* Ends it: the end of the stream (kill_it: at once). Its exit code; the last thing it said in why. */
static int ff_end(Ff *f, int kill_it, char *why, size_t n)
{
    int rc = 255, st;
    pid_t r = 0;
    close(f->in);
    if (!kill_it)                            /* it finishes the file; a stop still counts */
        while ((r = waitpid(f->pid, &st, WNOHANG)) == 0 && !s_cancel) usleep(20000);
    if (r == f->pid) rc = WIFEXITED(st) ? WEXITSTATUS(st) : 255;
    else { kill(f->pid, SIGKILL); reap(f->pid); }
    if (why && n) {
        char b[2048], *s, *e;
        off_t end = lseek(f->err, 0, SEEK_END);
        ssize_t got = pread(f->err, b, sizeof b - 1, end > (off_t)sizeof b - 1 ? end - (off_t)sizeof b + 1 : 0);
        b[got > 0 ? got : 0] = 0;
        for (e = b + strlen(b); e > b && (e[-1] == '\n' || e[-1] == '\r'); ) *--e = 0;
        s = strrchr(b, '\n');
        snprintf(why, n, "%s", s ? s + 1 : b);
    }
    close(f->err);
    return rc;
}

/* The first H.264 encoder of this ffmpeg that takes pictures of this size and gives something. -1: none. */
static int pick_encoder(const char *ffmpeg, int w, int h, double fps, int ch, int rate)
{
    size_t ps = (size_t)w * h * 3 / 2, as = (size_t)(rate / 10) * ch * 2;
    uint8_t *px = malloc(ps), *quiet = calloc(as + 1, 1);
    int k, found = -1;
    if (px) memset(px, 64, ps);
    for (k = 0; k < NENC && found < 0 && !s_cancel && px && quiet; k++) {
        Ff f;
        Buf o = { 0 };
        int i, r = 1;
        if (!ff_start(&f, ffmpeg, &ENCODERS[k], w, h, fps, ch, NULL)) break;
        mkv_head(&o, w, h, fps, ch, rate);
        mkv_cluster(&o, 0);
        for (i = 0; i < 12 && r > 0; i++) {
            mkv_block(&o, 1, (int)(i * 1e9 / TICK / fps), ps); put(&o, px, ps);
            if (ch && i % 3 == 0) { mkv_block(&o, 2, i / 3 * 1000, as); put(&o, quiet, as); }
            r = feed(f.in, &o);
        }
        if (ff_end(&f, r < 0, NULL, 0) == 0 && r > 0) found = k;
        free(o.b);
    }
    free(px);
    free(quiet);
    return found;
}

/* ---- encode ---------------------------------------------------------------------------------------------------------- */
typedef struct { char src[3][PATHN]; int n, video; char dst[PATHN], title[96]; unsigned long long bytes; } Item;
static struct { unsigned long long done, total; const Item *it; double base, span; int shown; } s_job;

static void on_stop(int sig) { (void)sig; s_cancel = 1; }

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    if (fflush(stdout) || ferror(stdout)) s_cancel = 1;            /* the settings app has gone */
}
static void job_progress(double p, void *user)
{
    int pc;
    (void)user;
    if (p > 1) p = 1;
    pc = s_job.total ? (int)(100.0 * ((double)s_job.done + (s_job.base + p * s_job.span) * (double)s_job.it->bytes)
                             / (double)s_job.total) : 0;
    if (pc != s_job.shown) say("PROGRESS %d %s", pc, s_job.it->title);
    s_job.shown = pc;
}

/* 1 done, 0 failed (err), -1 stopped, -2 no encoder */
static int encode_one(const Item *it, const char *ffmpeg, char *err, size_t errn)
{
    WCHAR w[3][MAX_PATH];
    const WCHAR *wp[3];
    char part[PATHN + 16], why[300] = "";
    Media *m = NULL;
    Buf o = { 0 };
    Ff f;
    Mp4Info mi;
    int16_t *pcm = NULL;
    int cx = 0, cy = 0, cw = 0, chh = 0, k, ch, rate, first, r = 1, rc, ok = 0, enc, fd;
    unsigned frames = 0;
    long long apos = 0;
    double fps, vt;

    for (k = 0; k < it->n; k++) { MultiByteToWideChar(CP_UTF8, 0, it->src[k], -1, w[k], MAX_PATH); wp[k] = w[k]; }
    snprintf(part, sizeof part, "%s.part.mp4", it->dst);
    unlink(part);                                                  /* left by a power cut */
    pcm = malloc(sizeof(int16_t) * 6 * 1600);
    m = media_open(wp, it->n);
    if (!pcm || !m || !media_next_frame(m, &vt)) { snprintf(err, errn, "the video could not be read"); goto out; }
    fps = media_fps(m);
    first = media_audio(m, pcm, 1600);                             /* the sound's format is known after some of it */
    ch = first > 0 ? media_channels(m) : 0;
    rate = media_rate(m);
    /* an encoder that works, before the long first pass */
    enc = pick_encoder(ffmpeg, media_width(m), media_height(m), fps, ch, rate);
    if (enc < 0) { ok = s_cancel ? -1 : -2; goto out; }
    /* the first pass, about a fifth of the time: where the picture is in the frame */
    s_job.base = 0; s_job.span = 0.2;
    if (!media_find_picture(wp, it->n, &cx, &cy, &cw, &chh, job_progress, NULL, &s_cancel)) {
        cx = cy = 0; cw = media_width(m); chh = media_height(m);
    }
    if (s_cancel) { ok = -1; goto out; }
    s_job.base = 0.2; s_job.span = 0.8;
    cw &= ~1; chh &= ~1;
    if (!ff_start(&f, ffmpeg, &ENCODERS[enc], cw, chh, fps, ch, part)) { snprintf(err, errn, "ffmpeg could not be started"); goto out; }
    mkv_head(&o, cw, chh, fps, ch, rate);
    do {
        const uint8_t *pl[3];
        int st[3], y;
        long long t = (long long)(frames * 1e9 / TICK / fps + 0.5);
        media_frame_planes(m, pl, st);
        mkv_cluster(&o, t);                                        /* a cluster for each picture and its sound */
        mkv_block(&o, 1, 0, (size_t)cw * chh * 3 / 2);
        for (y = 0; y < chh; y++) put(&o, pl[0] + (size_t)(cy + y) * st[0] + cx, (size_t)cw);
        for (k = 1; k < 3; k++)
            for (y = 0; y < chh / 2; y++) put(&o, pl[k] + (size_t)(cy / 2 + y) * st[k] + cx / 2, (size_t)cw / 2);
        frames++;
        /* the sound up to the next picture's time (first: read already; -1: no more) */
        while (ch && first >= 0 && apos * fps < (double)frames * rate) {
            int got = first ? first : media_audio(m, pcm, 1600);
            first = got > 0 ? 0 : -1;
            if (got <= 0) break;
            mkv_block(&o, 2, (int)((long long)(apos * 1e9 / TICK / rate + 0.5) - t), (size_t)got * ch * 2);
            put(&o, pcm, (size_t)got * ch * 2);
            apos += got;
        }
        r = feed(f.in, &o);
        if (frames % 30 == 0) job_progress(media_progress(m), NULL);
    } while (r > 0 && media_next_frame(m, &vt));
    /* the rest of the sound */
    while (r > 0 && ch && first >= 0) {
        int got = media_audio(m, pcm, 1600);
        if (got <= 0) break;
        mkv_cluster(&o, (long long)(apos * 1e9 / TICK / rate + 0.5));
        mkv_block(&o, 2, 0, (size_t)got * ch * 2);
        put(&o, pcm, (size_t)got * ch * 2);
        apos += got;
        r = feed(f.in, &o);
    }
    rc = ff_end(&f, r < 0, why, sizeof why);
    if (r < 0 || s_cancel) { ok = -1; goto out; }
    if (r == 0 || rc != 0) { snprintf(err, errn, "ffmpeg stopped: %s", why[0] ? why : "no reason given"); goto out; }
    /* the .sfd goes after this: the file must be whole, H.264, and as long as what was put in */
    if (!mp4_info(part, &mi)) { snprintf(err, errn, "the .mp4 is cut short"); goto out; }
    if (!mi.h264 || mi.w != cw || mi.h != chh || fabs(mi.vlen - frames / fps) > 0.5 ||
        (ch && (mi.ch != ch || fabs(mi.alen - (double)apos / rate) > 0.5))) {
        snprintf(err, errn, "the .mp4 is not complete (%dx%d, picture %.1f s of %.1f s, sound %.1f s of %.1f s)", mi.w, mi.h,
                 mi.vlen, frames / fps, mi.alen, ch ? (double)apos / rate : 0.0);
        goto out;
    }
    fd = open(part, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fsync(fd) || rename(part, it->dst)) snprintf(err, errn, "the .mp4 could not be saved (%s)", strerror(errno));
    else ok = 1;
    if (fd >= 0) close(fd);
out:
    if (ok != 1) unlink(part);
    media_close(m);
    free(pcm);
    free(o.b);
    return ok;
}

static int cmd_encode(const char *id)
{
    static Item items[NVID * 8];
    char ffmpeg[PATHN], err[400] = "";
    int n = 0, i, k, r = 1, ok = 0, any = 0, only = strcmp(id, "all") ? video_by_id(id) : -1;
    unsigned long long before = 0, after = 0;
    struct sigaction sa;
    if (only < 0 && strcmp(id, "all")) { say("ERROR There is no video named %s.", id); return EX_BAD_USAGE; }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;                                       /* no SA_RESTART: a waiting call returns */
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    for (i = 0; i < NVID; i++)
        for (k = 0; k < (VIDEOS[i].per_language ? NLANG : 1); k++) {
            Item *it = &items[n];
            int mp4, c, j;
            if (only >= 0 && i != only) continue;
            c = video_files(i, k, it->src, &mp4);
            if (c) any = 1;
            if (!c || mp4) continue;
            for (j = 0; j < c; j++) it->bytes += fsize(it->src[j]);
            it->n = c;
            it->video = i;
            snprintf(it->dst, PATHN, "%s", it->src[0]);
            strcpy(strrchr(it->dst, '/') + 1, c > 1 ? "killtacular.mp4" : "ddmovie.mp4");
            snprintf(it->title, sizeof it->title, "%s%s%s", VIDEOS[i].title, VIDEOS[i].per_language ? ", " : "",
                     VIDEOS[i].per_language ? LANGS[k].code : "");
            s_job.total += it->bytes;
            n++;
        }
    if (!any) { say("ERROR %s.", only < 0 ? "The videos are not installed" : "The video is not installed"); return EX_NOT_INSTALLED; }
    if (!n) { say("OK Nothing to re-encode."); return EX_DONE; }
    if (!find_ffmpeg(ffmpeg, sizeof ffmpeg)) {
        say("ERROR There is no H.264 encoder: install ffmpeg to re-encode the videos.");
        return EX_NO_ENCODER;
    }
    for (i = 0; i < n && !s_cancel; i++) {
        unsigned long long sz;
        s_job.it = &items[i];
        s_job.base = 0; s_job.span = 0.2; s_job.shown = -1;
        say("ITEM %d %d %s", i + 1, n, items[i].title);
        job_progress(0, NULL);
        r = encode_one(&items[i], ffmpeg, err, sizeof err);
        if (r != 1) break;
        sz = fsize(items[i].dst);
        for (k = 0; k < items[i].n; k++) unlink(items[i].src[k]);
        before += items[i].bytes;
        after += sz;
        s_job.done += items[i].bytes;
        s_job.base = s_job.span = 0;
        job_progress(0, NULL);
        ok++;
        say("DONE %s %llu %llu", VIDEOS[items[i].video].id, items[i].bytes, sz);
    }
    if (r == -2) { say("ERROR ffmpeg has no H.264 encoder that works on this system."); return EX_NO_ENCODER; }
    if (r == 0) { say("ERROR Re-encoding failed: %s. The original video is kept.", err); return EX_FAILED; }
    if (ok < n) {
        say("ERROR Stopped. %d video%s re-encoded; the rest are kept as they were.", ok, ok == 1 ? "" : "s");
        return EX_STOPPED;
    }
    say("OK %d video%s re-encoded: %llu MB now, was %llu MB.", ok, ok == 1 ? "" : "s", after >> 20, before >> 20);
    return EX_DONE;
}

static int cmd_encoder(void)
{
    char ffmpeg[PATHN];
    int k = -1;
    signal(SIGPIPE, SIG_IGN);
    if (find_ffmpeg(ffmpeg, sizeof ffmpeg)) k = pick_encoder(ffmpeg, 640, 480, 30000.0 / 1001, 2, 48000);
    if (k < 0) { printf("NONE\n"); return EX_NO_ENCODER; }
    printf("ENCODER ffmpeg %s\n", ENCODERS[k].name);
    return EX_DONE;
}

/* ---- text ------------------------------------------------------------------------------------------------------------
 * The game menu's font (menu_font.h: Latin, and the Chinese, Japanese and Korean letters of the menus). The subtitles in
 * those three languages use many more letters: they are drawn with the system's own font for the language, through its
 * FreeType and fontconfig, opened at run time as SDL opens X11 (no headers needed: the few fields used are below). */
typedef struct { uint32_t *px; int w, h; } Canvas;                 /* ARGB, not premultiplied */

static void blend(Canvas *c, int x, int y, uint32_t rgb, int a)
{
    uint32_t *d, o;
    int da, ra, i;
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || a <= 0) return;
    if (a > 255) a = 255;
    d = &c->px[(size_t)y * c->w + x];
    da = (int)(*d >> 24);
    ra = a * 255 + da * (255 - a);                                 /* the alpha made, times 255 */
    o = (uint32_t)((ra + 127) / 255) << 24;
    for (i = 0; i < 24; i += 8) {
        int s = (int)(rgb >> i & 255), b = (int)(*d >> i & 255);
        o |= (uint32_t)((s * a * 255 + b * da * (255 - a) + ra / 2) / ra) << i;
    }
    *d = o;
}

static const MfGlyph *mf_glyph(unsigned c)
{
    int lo = 0, hi = (int)(sizeof mf_glyphs / sizeof mf_glyphs[0]) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (mf_glyphs[mid].code == c) return &mf_glyphs[mid];
        if (mf_glyphs[mid].code < c) lo = mid + 1; else hi = mid - 1;
    }
    return &mf_glyphs['?' - 32];
}

typedef struct { void *data; void (*fin)(void *); } FtGeneric;
typedef struct {
    void *library, *face, *next; unsigned glyph_index; FtGeneric generic;
    long metrics[8], linear_h, linear_v, adv_x, adv_y; int format;
    struct { unsigned rows, width; int pitch; unsigned char *buffer; unsigned short grays; unsigned char mode, pal_mode; void *pal; } bitmap;
    int left, top;
} FtSlot;
typedef struct {
    long num_faces, face_index, face_flags, style_flags, num_glyphs; char *family, *style;
    int num_sizes; void *sizes; int num_charmaps; void *charmaps; FtGeneric generic; long bbox[4];
    unsigned short upem; short ascender, descender, height, max_w, max_h, ul_pos, ul_thick; FtSlot *glyph;
} FtFace;
_Static_assert(sizeof(long) != 8 || (offsetof(FtFace, glyph) == 152 && offsetof(FtSlot, bitmap) == 152 &&
                                     offsetof(FtSlot, left) == 192), "FreeType's layout on 64-bit Linux");
static struct {
    void *lib;
    FtFace *face;
    int (*init)(void **), (*new_face)(void *, const char *, long, FtFace **), (*size)(FtFace *, unsigned, unsigned),
        (*load)(FtFace *, unsigned long, int), (*done_face)(FtFace *);
    unsigned (*index)(FtFace *, unsigned long);
} FT;

/* The system's font for a language ("ja", "ko", "zh-tw"), with the letter probe in it. 1 when there is one. */
static int font_open(const char *lang, unsigned probe)
{
    void *fc, *ft, *(*load)(void), *(*parse)(const char *), *(*match)(void *, void *, int *), *pat, *got;
    int (*subst)(void *, void *, int), (*get_s)(void *, const char *, int, char **), (*get_i)(void *, const char *, int, int *);
    void (*defs)(void *);
    char q[64], *file = NULL;
    int res = 0, index = 0;
    if (FT.face) { FT.done_face(FT.face); FT.face = NULL; }
    if (!FT.lib) {
        ft = dlopen("libfreetype.so.6", RTLD_NOW);
        if (!ft) return 0;
        *(void **)&FT.init = dlsym(ft, "FT_Init_FreeType");
        *(void **)&FT.new_face = dlsym(ft, "FT_New_Face");
        *(void **)&FT.done_face = dlsym(ft, "FT_Done_Face");
        *(void **)&FT.size = dlsym(ft, "FT_Set_Pixel_Sizes");
        *(void **)&FT.load = dlsym(ft, "FT_Load_Char");
        *(void **)&FT.index = dlsym(ft, "FT_Get_Char_Index");
        if (!FT.init || !FT.new_face || !FT.done_face || !FT.size || !FT.load || !FT.index || FT.init(&FT.lib)) { FT.lib = NULL; return 0; }
    }
    if (!(fc = dlopen("libfontconfig.so.1", RTLD_NOW))) return 0;
    *(void **)&load = dlsym(fc, "FcInitLoadConfigAndFonts");
    *(void **)&parse = dlsym(fc, "FcNameParse");
    *(void **)&subst = dlsym(fc, "FcConfigSubstitute");
    *(void **)&defs = dlsym(fc, "FcDefaultSubstitute");
    *(void **)&match = dlsym(fc, "FcFontMatch");
    *(void **)&get_s = dlsym(fc, "FcPatternGetString");
    *(void **)&get_i = dlsym(fc, "FcPatternGetInteger");
    if (!load || !parse || !subst || !defs || !match || !get_s || !get_i || !load()) return 0;
    snprintf(q, sizeof q, "sans-serif:bold:lang=%s", lang);
    if (!(pat = parse(q))) return 0;
    subst(NULL, pat, 0);
    defs(pat);
    got = match(NULL, pat, &res);
    if (!got || get_s(got, "file", 0, &file) || !file) return 0;
    get_i(got, "index", 0, &index);
    if (FT.new_face(FT.lib, file, index, &FT.face)) { FT.face = NULL; return 0; }
    if (!FT.index(FT.face, probe)) { FT.done_face(FT.face); FT.face = NULL; return 0; }
    return 1;
}

static unsigned utf8_next(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    unsigned c = s[0];
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0, i;
    for (i = 1; i <= n; i++) if ((s[i] & 0xC0) != 0x80) { n = 0; break; }
    if (n) {
        c &= 0x3F >> n;
        for (i = 1; i <= n; i++) c = c << 6 | (s[i] & 0x3F);
    }
    *ps += n + 1;
    return c;
}

/* Draws (o NULL: only measures) a line px high from x; the x after it. sys: with the system's font. */
static float text(Canvas *o, float x, int top, const char *s, float px, uint32_t rgb, int sys)
{
    float k = px / MF_PX;
    if (sys && FT.face) {
        FT.size(FT.face, 0, (unsigned)(px * 0.8f));
        while (*s) {
            FtSlot *g;
            unsigned y, i;
            if (FT.load(FT.face, utf8_next(&s), 4)) continue;      /* FT_LOAD_RENDER */
            g = FT.face->glyph;
            if (o && g->bitmap.mode == 2)                          /* 8-bit grey */
                for (y = 0; y < g->bitmap.rows; y++)
                    for (i = 0; i < g->bitmap.width; i++)
                        blend(o, (int)x + g->left + (int)i, top + (int)(px * 0.8f) - g->top + (int)y, rgb,
                              g->bitmap.buffer[(ptrdiff_t)y * g->bitmap.pitch + i]);
            x += (float)(g->adv_x >> 6);
        }
        return x;
    }
    while (*s) {
        const MfGlyph *g = mf_glyph(utf8_next(&s));
        if (o && g->w && g->h) {                                   /* linux_menu.c's box filter */
            float kb = k * g->q * 0.5f, gx = x + g->x * k, gy = top + g->y * k;
            int tx, ty, tx1 = (int)ceilf(gx + g->w * kb), ty1 = (int)ceilf(gy + g->h * kb);
            const unsigned char *bits = mf_bits + g->off;
            for (ty = (int)floorf(gy); ty < ty1; ty++)
                for (tx = (int)floorf(gx); tx < tx1; tx++) {
                    float sx0 = (tx - gx) / kb, sy0 = (ty - gy) / kb, sx1 = sx0 + 1 / kb, sy1 = sy0 + 1 / kb, sum = 0;
                    int ix, iy;
                    for (iy = (int)floorf(sy0); iy < sy1; iy++)
                        for (ix = (int)floorf(sx0); ix < sx1; ix++)
                            if (ix >= 0 && iy >= 0 && ix < g->w && iy < g->h)
                                sum += bits[iy * g->w + ix] * (fminf(sx1, ix + 1.0f) - fmaxf(sx0, (float)ix)) *
                                       (fminf(sy1, iy + 1.0f) - fmaxf(sy0, (float)iy));
                    blend(o, tx, ty, rgb, (int)(sum * kb * kb + 0.5f));
                }
        }
        x += g->adv4 * 0.25f * k;
    }
    return x;
}
static float text_w(const char *s, float px, int sys) { return text(NULL, 0, 0, s, px, 0, sys); }

/* ---- subtitles (Killtacular) ------------------------------------------------------------------------------------------ */
typedef struct { int start, end; char text[512]; } Sub;
static const struct { const char *file, *name, *font; int lang; unsigned probe; } SUBS[] = {
    { "German_01", "German", NULL, 1, 0 }, { "Chinese_02", "Chinese", "zh-tw", 7, 0x5728 },
    { "Japanese_03", "Japanese", "ja", 5, 0x30D8 }, { "Korean_04", "Korean", "ko", 6, 0xAC00 },
    { "French_05", "French", NULL, 2, 0 }, { "Italian_06", "Italian", NULL, 3, 0 }, { "Spanish_07", "Spanish", NULL, 4, 0 } };
#define NSUBS ((int)(sizeof SUBS / sizeof SUBS[0]))
#define MAXSUB 1024
static Sub *s_subs;
static int s_nsubs, s_sub_lang = -1, s_sub_sys;                    /* s_sub_lang: -1 off, in SUBS */

/* UTF-16: a first line with the time unit (1000: milliseconds), then "start,end,text". 1 when they can be shown. */
static int subs_load(int l)
{
    char p[PATHN + 64], line[1024];
    uint8_t *b;
    size_t i, n, o = 0;
    FILE *f;
    free(s_subs);
    s_subs = NULL;
    s_nsubs = 0;
    s_sub_sys = 0;
    if (l < 0) return 1;
    snprintf(p, sizeof p, "%s/movies/movie2/subtitle/%s.txt", s_extras, SUBS[l].file);
    n = (size_t)fsize(p);
    if (!n || n > (4u << 20) || !(f = fopen(p, "rb"))) return 0;
    if (SUBS[l].font && !(s_sub_sys = font_open(SUBS[l].font, SUBS[l].probe))) { fclose(f); return 0; }
    b = calloc(n + 4, 1);
    s_subs = calloc(MAXSUB, sizeof *s_subs);
    if (b) n = fread(b, 1, n, f);
    fclose(f);
    n &= ~(size_t)1;
    for (i = 0; b && s_subs && i <= n; i += 2) {                   /* and once more, for a last line without its end */
        unsigned c = i < n ? b[i] | (unsigned)b[i + 1] << 8 : '\n';
        char *c1, *c2, *q, *z;
        Sub *s;
        if (c == 0xFEFF || c == '\r') continue;
        if (c != '\n') {
            if (o + 4 >= sizeof line) continue;
            if (!s_sub_sys && c == 0x2026) { memcpy(line + o, "...", 3); o += 3; continue; }  /* not in menu_font.h */
            if (!s_sub_sys && (c == 0x201C || c == 0x201D)) c = '"';
            if (!s_sub_sys && (c == 0x2018 || c == 0x2019)) c = '\'';
            if (c < 0x80) line[o++] = (char)c;
            else if (c < 0x800) { line[o++] = (char)(0xC0 | c >> 6); line[o++] = (char)(0x80 | (c & 63)); }
            else { line[o++] = (char)(0xE0 | c >> 12); line[o++] = (char)(0x80 | (c >> 6 & 63)); line[o++] = (char)(0x80 | (c & 63)); }
            continue;
        }
        line[o] = 0;
        o = 0;
        c1 = strchr(line, ',');
        c2 = c1 ? strchr(c1 + 1, ',') : NULL;
        if (!c2) continue;
        for (q = c2 + 1; *q == ' '; q++) {}
        if (*q == '"') { q++; if ((z = strrchr(q, '"')) != NULL) *z = 0; }
        if (!*q) continue;
        s = s_subs + s_nsubs;
        if (s_nsubs && s[-1].start == atoi(line) && s[-1].end == atoi(c1 + 1)) {              /* a second line */
            size_t have = strlen(s[-1].text);
            snprintf(s[-1].text + have, sizeof s->text - have, "\n%s", q);
            continue;
        }
        if (s_nsubs == MAXSUB) break;
        s->start = atoi(line);
        s->end = atoi(c1 + 1);
        snprintf(s->text, sizeof s->text, "%s", q);
        s_nsubs++;
    }
    free(b);
    return s_nsubs > 0;
}

/* ---- what is played: a .sfd (media.c), or an .mp4 through ffmpeg ----------------------------------------------------- */
typedef struct {
    Media *m;
    pid_t vpid, apid;
    int vfd, afd, w, h, ch, rate;
    unsigned frames;
    double fps;
    uint8_t *yuv;
    const uint8_t *plane[3];
    int stride[3];
} Src;

static size_t read_all(int fd, void *b, size_t n)
{
    size_t at = 0;
    while (at < n) {
        ssize_t r = read(fd, (char *)b + at, n - at);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        at += (size_t)r;
    }
    return at;
}
/* One ffmpeg for the pictures and one for the sound: either can be ahead of the other. */
static pid_t ff_read(const char *ffmpeg, const char *file, int video, const char *rate, int *fd)
{
    const char *v[] = { ffmpeg, "-hide_banner", "-loglevel", "error", "-i", file, "-map", "0:v:0", "-r", rate, "-pix_fmt",
                        "yuv420p", "-f", "rawvideo", "pipe:1", NULL };
    const char *a[] = { ffmpeg, "-hide_banner", "-loglevel", "error", "-i", file, "-map", "0:a:0", "-f", "s16le", "pipe:1", NULL };
    int p[2];
    pid_t pid;
    if (pipe2(p, O_CLOEXEC)) return -1;
    fcntl(p[0], F_SETPIPE_SZ, 1 << 20);
    pid = spawn((char *const *)(video ? v : a), -1, p[1], -1, 1);
    close(p[1]);
    *fd = p[0];
    return pid;
}
static int src_open(Src *s, char f[3][PATHN], int n, int mp4, const char *ffmpeg)
{
    memset(s, 0, sizeof *s);
    s->vfd = s->afd = -1;
    if (!mp4) {
        WCHAR w[3][MAX_PATH];
        const WCHAR *wp[3];
        int k;
        for (k = 0; k < n; k++) { MultiByteToWideChar(CP_UTF8, 0, f[k], -1, w[k], MAX_PATH); wp[k] = w[k]; }
        if (!(s->m = media_open(wp, n))) return 0;
        s->w = media_width(s->m); s->h = media_height(s->m); s->fps = media_fps(s->m);
        return 1;
    } else {
        Mp4Info mi;
        char rate[32] = "30000/1001";
        if (!mp4_info(f[0], &mi) || mi.w > 8192 || mi.h > 8192) return 0;
        s->w = mi.w; s->h = mi.h;
        if ((s->w | s->h) & 1) return 0;                           /* the encoders here only make even sizes */
        s->fps = 30000.0 / 1001;
        if (fabs(mi.fps - s->fps) > 0.02 && mi.fps > 1) {
            s->fps = (int)(mi.fps * 1000 + 0.5) / 1000.0;
            snprintf(rate, sizeof rate, "%d/1000", (int)(mi.fps * 1000 + 0.5));
        }
        s->ch = mi.ch; s->rate = mi.rate;
        if (!(s->yuv = malloc((size_t)s->w * s->h * 3 / 2))) return 0;
        s->vpid = ff_read(ffmpeg, f[0], 1, rate, &s->vfd);
        if (s->ch) s->apid = ff_read(ffmpeg, f[0], 0, rate, &s->afd);
        return s->vpid > 0;
    }
}
static void src_close(Src *s)
{
    media_close(s->m);
    if (s->vfd >= 0) close(s->vfd);
    if (s->afd >= 0) close(s->afd);
    if (s->vpid > 0) { kill(s->vpid, SIGKILL); reap(s->vpid); }
    if (s->apid > 0) { kill(s->apid, SIGKILL); reap(s->apid); }
    free(s->yuv);
}
static int src_audio(Src *s, int16_t *out, int frames)
{
    if (s->m) {
        int got = media_audio(s->m, out, frames);
        if (got > 0 && !s->ch) { s->ch = media_channels(s->m); s->rate = media_rate(s->m); }
        return got;
    }
    return s->afd < 0 ? 0 : (int)(read_all(s->afd, out, (size_t)frames * s->ch * 2) / ((size_t)s->ch * 2));
}
static int src_frame(Src *s, double *t)
{
    size_t y = (size_t)s->w * s->h;
    if (s->m) return media_next_frame(s->m, t) && media_frame_planes(s->m, s->plane, s->stride);
    if (read_all(s->vfd, s->yuv, y * 3 / 2) != y * 3 / 2) return 0;
    s->plane[0] = s->yuv; s->plane[1] = s->yuv + y; s->plane[2] = s->yuv + y + y / 4;
    s->stride[0] = s->w; s->stride[1] = s->stride[2] = s->w / 2;
    *t = s->frames++ / s->fps;
    return 1;
}

/* ---- the player -------------------------------------------------------------------------------------------------------- */
#define CHUNK 1600
static SDL_Window *s_win;
static SDL_Renderer *s_ren;
static struct {
    int video, paused, quit, full, started_full, subs, pad, dirty;
    double clock, length;
    Uint64 hint_until;
} P;

/* A picture of text kept between frames: made again when its key changes. */
typedef struct { char key[700]; SDL_Texture *t; int w, h; } Layer;
static Canvas *layer_begin(Layer *l, const char *key, int w, int h)
{
    static Canvas c;
    if (l->t && !strcmp(l->key, key)) return NULL;
    if (l->t) SDL_DestroyTexture(l->t);
    l->t = NULL;
    snprintf(l->key, sizeof l->key, "%s", key);
    c.w = l->w = w; c.h = l->h = h;
    c.px = calloc((size_t)w * h, 4);
    return c.px ? &c : NULL;
}
static void layer_end(Layer *l, Canvas *c)
{
    l->t = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, c->w, c->h);
    if (l->t) {
        SDL_UpdateTexture(l->t, NULL, c->px, c->w * 4);
        SDL_SetTextureBlendMode(l->t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(l->t, SDL_SCALEMODE_NEAREST);
    }
    free(c->px);
    c->px = NULL;
}
static void layer_draw(Layer *l, int x, int y)
{
    SDL_FRect r = { (float)x, (float)y, (float)l->w, (float)l->h };
    if (l->t) SDL_RenderTexture(s_ren, l->t, NULL, &r);
}

/* a panel with two corners cut, as the menus have */
static void panel(Canvas *c, int x0, int y0, int x1, int y1, int cut, int edge, uint32_t in, uint32_t rim)
{
    int x, y;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            int a = x - x0, b = y - y0, p = x1 - 1 - x, q = y1 - 1 - y, d;
            if (a + b < cut || p + q < cut) continue;              /* top left and bottom right */
            d = a < b ? a : b;
            if (p < d) d = p;
            if (q < d) d = q;
            if ((a + b - cut) * 7 / 10 < d) d = (a + b - cut) * 7 / 10;
            if ((p + q - cut) * 7 / 10 < d) d = (p + q - cut) * 7 / 10;
            blend(c, x, y, d < edge ? rim : in, d < edge ? 255 : 235);
        }
}

static int hud_key(Canvas *c, int x, int y, float s, const char *key, const char *what)
{
    int h = (int)(26 * s), w = (int)(text_w(key, 17 * s, 0) + 18 * s);
    panel(c, x, y, x + w, y + h, (int)(5 * s), s > 1.5f ? 2 : 1, 0x144A8C, 0x82CEFF);
    text(c, x + 9 * s, y + (int)(4 * s), key, 17 * s, 0xF2F6FB, 0);
    return (int)text(c, x + w + 8 * s, y + (int)(3 * s), what, 19 * s, 0xD2E0F0, 0) + (int)(22 * s);
}

static float hud_scale(int ow, int oh)
{
    float s = (float)oh / 640 < (float)ow / 960 ? (float)oh / 640 : (float)ow / 960;
    return s < 0.5f ? 0.5f : s;
}

/* config.exe's player_hud: the title, the time, the keys and how far it is; PAUSED in the middle while paused */
static void draw_hud(int ow, int oh)
{
    static Layer bar, mid;
    float s = hud_scale(ow, oh);
    int m = (int)(16 * s), w = ow - 2 * m, h = (int)(92 * s), secs = (int)P.clock, total = (int)(P.length + 0.5), x, ky;
    char key[600], t[160], left[64];
    Canvas *c;
    SDL_FRect r;
    if (w < 50) return;
    if (total > 0) snprintf(left, sizeof left, "%d:%02d / %d:%02d", secs / 60, secs % 60, total / 60, total % 60);
    else snprintf(left, sizeof left, "%d:%02d", secs / 60, secs % 60);
    if (!P.subs) snprintf(t, sizeof t, "%s", left);
    else if (s_sub_lang < 0) snprintf(t, sizeof t, "Subtitles off   %s", left);
    else snprintf(t, sizeof t, "Subtitles: %s   %s", SUBS[s_sub_lang].name, left);
    snprintf(key, sizeof key, "%d %d %d %d %d %s", w, h, P.paused, P.full, P.pad, t);
    if ((c = layer_begin(&bar, key, w, h)) != NULL) {
        panel(c, 0, 0, w, h, (int)(16 * s), s > 1.5f ? 2 : 1, 0x061836, 0x468CD6);
        text(c, 20 * s, (int)(7 * s), VIDEOS[P.video].title, 23 * s, 0xF2F6FB, 0);
        text(c, w - 20 * s - text_w(t, 18 * s, 0), (int)(10 * s), t, 18 * s, 0x82CEFF, 0);
        x = (int)(20 * s); ky = (int)(40 * s);
        x = hud_key(c, x, ky, s, P.pad ? "A" : "SPACE", tr(P.paused ? "Play" : "Pause"));
        if (P.subs) x = hud_key(c, x, ky, s, P.pad ? "X" : "S", tr("Subtitles"));
        x = hud_key(c, x, ky, s, P.pad ? "START" : "F11", tr(P.full ? "Window" : "Full screen"));
        hud_key(c, x, ky, s, P.pad ? "B" : "ESC", tr(P.full && !P.started_full && !P.pad ? "Leave full screen" : "Close"));
        layer_end(&bar, c);
    }
    layer_draw(&bar, m, oh - m - h);
    if (P.length > 0) {
        double p = P.clock / P.length;
        r.x = m + 20 * s; r.y = oh - m - 14 * s; r.w = w - 40 * s; r.h = 4 * s;
        SDL_SetRenderDrawColor(s_ren, 16, 44, 86, 255);
        SDL_RenderFillRect(s_ren, &r);
        r.w *= (float)(p < 0 ? 0 : p > 1 ? 1 : p);
        SDL_SetRenderDrawColor(s_ren, 130, 206, 255, 255);
        SDL_RenderFillRect(s_ren, &r);
    }
    if (P.paused) {
        const char *pt = tr("PAUSED");
        w = (int)(text_w(pt, 34 * s, 0) + 60 * s); h = (int)(64 * s);
        snprintf(key, sizeof key, "%d %d", w, h);
        if ((c = layer_begin(&mid, key, w, h)) != NULL) {
            panel(c, 0, 0, w, h, (int)(14 * s), s > 1.5f ? 2 : 1, 0x061836, 0x468CD6);
            text(c, 30 * s, (int)(13 * s), pt, 34 * s, 0xF2F6FB, 0);
            layer_end(&mid, c);
        }
        layer_draw(&mid, (ow - w) / 2, (oh - h) / 2);
    }
}

/* the subtitle on screen now, white with a black shadow, at the bottom of the picture and never below `floor_y` */
static void draw_subtitle(const SDL_FRect *v, int floor_y)
{
    static Layer l;
    int ms = (int)(P.clock * 1000), k, y, w = (int)v->w, lh = (int)(v->h / 15), lines = 1, sh = lh > 40 ? 3 : 2;
    char key[700], *s, *e, b[512];
    float px = (float)lh;
    Canvas *c;
    if (s_sub_lang < 0 || w < 20 || lh < 4) return;
    for (k = 0; k < s_nsubs && !(ms >= s_subs[k].start && ms < s_subs[k].end); k++) {}
    if (k == s_nsubs) return;
    snprintf(b, sizeof b, "%s", s_subs[k].text);
    for (s = b; *s; s++) if (*s == '\n') lines++;
    for (s = b; s; s = e ? e + 1 : NULL) {                         /* a line too long for the picture: all smaller */
        float tw;
        if ((e = strchr(s, '\n')) != NULL) *e = 0;
        tw = text_w(s, (float)lh, s_sub_sys);
        if (tw > w * 0.94f && px > lh * w * 0.94f / tw) px = lh * w * 0.94f / tw;
        if (e) *e = '\n';
    }
    snprintf(key, sizeof key, "%d %d %d %s", w, lh, s_sub_lang, b);
    if ((c = layer_begin(&l, key, w, lines * lh * 11 / 10 + sh + 4)) != NULL) {
        for (s = b, y = 0; s; s = e ? e + 1 : NULL, y += lh * 11 / 10) {
            float x;
            if ((e = strchr(s, '\n')) != NULL) *e = 0;
            x = (w - text_w(s, px, s_sub_sys)) / 2;
            text(c, x + sh, y + sh, s, px, 0x000000, s_sub_sys);
            text(c, x - 1, y - 1, s, px, 0x000000, s_sub_sys);
            text(c, x, y, s, px, 0xFFFFFF, s_sub_sys);
        }
        layer_end(&l, c);
    }
    y = (int)(v->y + v->h - v->h / 30) - l.h;
    if (y + l.h > floor_y) y = floor_y - l.h;
    layer_draw(&l, (int)v->x, y);
}

static void draw(SDL_Texture *pic, int have, int w, int h)
{
    int ow = 0, oh = 0, hud = P.paused || SDL_GetTicks() < P.hint_until;
    SDL_FRect v;
    float s;
    SDL_GetRenderOutputSize(s_ren, &ow, &oh);
    if (ow < 1 || oh < 1) return;
    SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
    SDL_RenderClear(s_ren);
    /* the video's own shape: square pixels */
    s = (float)ow / w < (float)oh / h ? (float)ow / w : (float)oh / h;
    v.w = w * s; v.h = h * s; v.x = (ow - v.w) / 2; v.y = (oh - v.h) / 2;
    if (have) SDL_RenderTexture(s_ren, pic, NULL, &v);
    draw_subtitle(&v, hud ? oh - (int)(114 * hud_scale(ow, oh)) : oh);
    if (hud) draw_hud(ow, oh);
    SDL_RenderPresent(s_ren);
}

static void act_full(void) { P.full = !P.full; SDL_SetWindowFullscreen(s_win, P.full); }
static void act_subs(void)                                         /* off, then each language in turn */
{
    if (!P.subs) return;
    while (++s_sub_lang < NSUBS && !subs_load(s_sub_lang)) {}
    if (s_sub_lang >= NSUBS) { s_sub_lang = -1; subs_load(-1); }
}
static void on_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: P.quit = 1; return;
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: P.full = 1; break;
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: P.full = 0; break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: P.dirty = 1; return;
    case SDL_EVENT_RENDER_TARGETS_RESET: P.dirty = 1; return;
    case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e->gdevice.which); return;
    case SDL_EVENT_MOUSE_MOTION: break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: if (e->button.button == SDL_BUTTON_LEFT && e->button.clicks == 2) act_full(); break;
    case SDL_EVENT_KEY_DOWN:
        if (e->key.repeat) return;
        P.pad = 0;
        switch (e->key.key) {
        case SDLK_ESCAPE: if (P.full && !P.started_full) act_full(); else P.quit = 1; break;
        case SDLK_F11: case SDLK_RETURN: case SDLK_KP_ENTER: act_full(); break;
        case SDLK_SPACE: P.paused = !P.paused; break;
        case SDLK_S: act_subs(); break;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        P.pad = 1;
        switch (e->gbutton.button) {
        case SDL_GAMEPAD_BUTTON_SOUTH: P.paused = !P.paused; break;
        case SDL_GAMEPAD_BUTTON_EAST: P.quit = 1; break;
        case SDL_GAMEPAD_BUTTON_WEST: act_subs(); break;
        case SDL_GAMEPAD_BUTTON_START: act_full(); break;
        }
        break;
    default: return;
    }
    P.hint_until = SDL_GetTicks() + 2500;
    P.dirty = 1;
}

static int cmd_play(int i, int full)
{
    char f[3][PATHN], ffmpeg[PATHN] = "";
    Src src;
    SDL_Texture *pic;
    SDL_AudioStream *as = NULL;
    SDL_AudioSpec spec, dev;
    int16_t *pcm = malloc(sizeof(int16_t) * 8 * CHUNK);
    int mp4 = 0, n = video_files(i, video_lang(i), f, &mp4), primed, out_ch = 2, audio_end = 1, video_end = 0;
    int pending = 0, have = 0, was_paused = 0, hud_was = 1, dev_frames = 0, secs_was = -1, shown = 0, late = 0;
    double ft = 0, lat = 0, off_max = 0;
    long long pushed = 0;
    Uint64 last;
    if (!pcm) return EX_FAILED;
    if (!n) { say("ERROR %s is not installed.", VIDEOS[i].title); return EX_NOT_INSTALLED; }
    if (mp4 && !find_ffmpeg(ffmpeg, sizeof ffmpeg)) {
        char xdg[PATHN];
        char *a[] = { xdg, f[0], NULL };
        if (!find_program("xdg-open", xdg, sizeof xdg) || reap(spawn(a, -1, -1, -1, 0)) != 0) {
            say("ERROR This system has no program that opens %s.", f[0]);
            return EX_FAILED;
        }
        say("OPENED xdg-open");
        return EX_DONE;
    }
    if (!src_open(&src, f, n, mp4, ffmpeg)) { src_close(&src); say("ERROR %s could not be opened.", VIDEOS[i].title); return EX_FAILED; }
    SDL_SetAppMetadata("Halo 2 videos", NULL, "halo2-recomp");
    if (!SDL_Init(SDL_INIT_VIDEO)) { say("ERROR No window could be opened: %s", SDL_GetError()); src_close(&src); return EX_NO_WINDOW; }
    SDL_InitSubSystem(SDL_INIT_AUDIO);                             /* without it: a silent video on the wall clock */
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    P.video = i;
    P.length = files_length(f, n, mp4);
    P.full = P.started_full = full;
    P.subs = VIDEOS[i].subtitles;
    if (P.subs)                                                    /* spoken in English: the player's own language */
        for (n = 0; n < NSUBS; n++) if (SUBS[n].lang == s_lang && subs_load(n)) { s_sub_lang = n; break; }
    {
        int ww = src.w * 3 / 2, wh = src.h * 3 / 2;                /* 960x720 for the disc's 640x480 */
        SDL_Rect u;
        if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &u))
            while ((ww > u.w * 9 / 10 || wh > u.h * 9 / 10) && ww > 320) { ww = ww * 9 / 10; wh = ww * src.h / src.w; }
        s_win = SDL_CreateWindow(VIDEOS[i].title, ww, wh, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (full ? SDL_WINDOW_FULLSCREEN : 0));
        s_ren = s_win ? SDL_CreateRenderer(s_win, NULL) : NULL;
        pic = s_ren ? SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, src.w, src.h) : NULL;
        if (!pic) { say("ERROR No window could be opened: %s", SDL_GetError()); src_close(&src); SDL_Quit(); return EX_NO_WINDOW; }
        SDL_SetWindowMinimumSize(s_win, 320, 240);
        SDL_SetRenderVSync(s_ren, 1);
    }
    /* the sound: 5.1 as it is when the system's output has six channels, else mixed to stereo as config.exe does */
    primed = src.ch <= 8 ? src_audio(&src, pcm, CHUNK) : 0;
    if (primed > 0 && (src.ch == 1 || src.ch == 2 || src.ch == 6)) {
        out_ch = src.ch;
        if (src.ch == 6 && !(SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &dev, NULL) && dev.channels >= 6)) out_ch = 2;
        spec.format = SDL_AUDIO_S16; spec.channels = out_ch; spec.freq = src.rate;
        as = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (as) {
            audio_end = 0;
            if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(as), &dev, &dev_frames) && dev.freq > 0) lat = (double)dev_frames / dev.freq;
        }
    }
    printf("PLAYING %s %dx%d %.3f fps, sound %d channels %d Hz%s\n", VIDEOS[i].id, src.w, src.h, src.fps, src.ch, src.rate,
           !as ? ", no output" : src.ch != out_ch ? " mixed to stereo" : "");
    fflush(stdout);
    P.hint_until = SDL_GetTicks() + 4000;
    last = SDL_GetTicksNS();
    while (!P.quit) {
        SDL_Event e;
        Uint64 now;
        int hud, queued;
        while (SDL_PollEvent(&e)) on_event(&e);
        if (P.paused != was_paused) {
            if (as) { if (P.paused) SDL_PauseAudioStreamDevice(as); else SDL_ResumeAudioStreamDevice(as); }
            was_paused = P.paused;
        }
        /* half a second of sound ahead */
        while (as && !audio_end && SDL_GetAudioStreamQueued(as) < src.rate * out_ch) {
            int got = primed > 0 ? primed : src_audio(&src, pcm, CHUNK), k;
            primed = 0;
            if (got <= 0) { audio_end = 1; SDL_FlushAudioStream(as); break; }
            if (out_ch == 2 && src.ch == 6)                        /* FL FR FC LFE BL BR -> L R */
                for (k = 0; k < got; k++) {
                    const int16_t *s = pcm + k * 6;
                    int l = (int)(0.5 * s[0] + 0.354 * s[2] + 0.354 * s[4] + 0.25 * s[3]);
                    int r = (int)(0.5 * s[1] + 0.354 * s[2] + 0.354 * s[5] + 0.25 * s[3]);
                    pcm[k * 2] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
                    pcm[k * 2 + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
                }
            SDL_PutAudioStreamData(as, pcm, got * out_ch * 2);
            if (!pushed && !P.paused) SDL_ResumeAudioStreamDevice(as);
            pushed += got;
        }
        /* the clock: the wall clock, held to the sound's place (which moves a device buffer at a time) */
        now = SDL_GetTicksNS();
        if (!P.paused) P.clock += (double)(now - last) / 1e9;
        last = now;
        queued = as ? SDL_GetAudioStreamQueued(as) : 0;
        if (as && !P.paused && queued > 0) {
            double at = (double)(pushed - queued / (2 * out_ch)) / src.rate - lat, d;
            if (at < 0) at = 0;
            d = at - P.clock;
            if (P.clock > 1 && fabs(d) > off_max) off_max = fabs(d);
            P.clock += fabs(d) > 0.12 ? d : d * 0.03;
        }
        /* the picture */
        if (!pending && !video_end) {
            if (src_frame(&src, &ft)) pending = 1; else video_end = 1;
        }
        if (pending && ft <= P.clock) {
            pending = 0;
            if (P.clock - ft < 2.0 / src.fps || !have) {           /* late pictures are skipped, not shown */
                SDL_UpdateYUVTexture(pic, NULL, src.plane[0], src.stride[0], src.plane[1], src.stride[1], src.plane[2], src.stride[2]);
                have = P.dirty = 1;
                shown++;
            } else { late++; continue; }
        }
        if (video_end && (!as || (audio_end && queued <= 0)) && P.clock >= ft) break;
        hud = P.paused || SDL_GetTicks() < P.hint_until;
        if (hud != hud_was || (hud && (int)P.clock != secs_was)) P.dirty = 1;
        if (hud != hud_was) { if (hud) SDL_ShowCursor(); else SDL_HideCursor(); }
        hud_was = hud;
        secs_was = (int)P.clock;
        if (P.dirty && !(SDL_GetWindowFlags(s_win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED))) {
            draw(pic, have, src.w, src.h);
            P.dirty = 0;
        } else SDL_Delay(2);
    }
    printf("CLOSED at %.1f s, %d pictures shown, %d skipped, sound and picture at most %.0f ms apart\n", P.clock, shown, late,
           off_max * 1000);
    if (as) SDL_DestroyAudioStream(as);
    src_close(&src);
    free(pcm);
    SDL_Quit();
    return EX_DONE;
}

/* ---- main ----------------------------------------------------------------------------------------------------------------- */
static int usage(void)
{
    fprintf(stderr, "halo2_videos list <install folder> [--lang <code>]\n"
                    "halo2_videos play <install folder> <id> [--lang <code>] [--fullscreen]\n"
                    "halo2_videos encode <install folder> <id|all>\n"
                    "halo2_videos encoder\n"
                    "ids: beach killtacular audiotest trailer e32000\n");
    return EX_BAD_USAGE;
}

int main(int argc, char **argv)
{
    const char *a[3] = { 0 };
    int n = 0, i, full = 0, v;
    if (!setlocale(LC_CTYPE, "C.UTF-8")) setlocale(LC_CTYPE, "");  /* posix.c's paths */
    s_lang = system_lang();
    /* a Steam Deck's Game Mode shows one full-screen window */
    if (getenv("SteamGamepadUI") || getenv("GAMESCOPE_WAYLAND_DISPLAY")) full = 1;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--lang") && i + 1 < argc) { int l = lang_index(argv[++i]); s_lang = l < 0 ? 0 : l; }
        else if (!strcmp(argv[i], "--fullscreen")) full = 1;
        else if (!strncmp(argv[i], "--", 2) || n == 3) return usage();
        else a[n++] = argv[i];
    }
    if (n == 1 && !strcmp(a[0], "encoder")) return cmd_encoder();
    if (n < 2) return usage();
    snprintf(s_extras, sizeof s_extras, "%.3800s/extras", a[1]);
    if (n == 2 && !strcmp(a[0], "list")) return cmd_list();
    if (n == 3 && !strcmp(a[0], "encode")) return cmd_encode(a[2]);
    if (n == 3 && !strcmp(a[0], "play")) {
        if ((v = video_by_id(a[2])) < 0) { say("ERROR There is no video named %s.", a[2]); return EX_BAD_USAGE; }
        return cmd_play(v, full);
    }
    return usage();
}
