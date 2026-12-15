/* shader_share.c - sharing new shaders with the project from the Linux game (the Android app's ShaderShare.java, in
 * C): when the player has said yes (share_shaders in settings.txt; asked once, about a minute after the start, by
 * the settings menu: linux_menu.c linux_menu_ask_share; the menu's "Share new shaders" row changes it), the combiner
 * shader keys this machine has built that the shipped list (shader_keys.bin) lacks are posted in the background to
 * the project's Google Form, the same form and format as Android's. scripts/android_shaders.py reads its responses
 * (the sheet's CSV) into the Vulkan list, which Android and Linux share: a Linux desktop's keys are the same kind
 * (reversed depth; scripts/convert_shader_keys.py).
 *
 * A post is the form's one field: a layout line ("H2SHKEY1 <key size>") and up to ~30,000 characters of
 * "H2K1 <base64>" lines (the log's [SHADER-KEY] lines). A key is the GPU combiner state a shader is generated from:
 * no names, paths or hardware details. Only keys made with the reversed depth are sent. Keys sent are remembered in
 * data/shader-cache/keys_shared.txt (a 64-bit FNV-1a hash each, as Android's), so each goes once; a failed post is
 * tried again later. Nothing is sent without a yes.
 *
 * HTTPS through the system's libcurl, loaded when needed. In the AppImage it often cannot load (its libssl wants a
 * newer libcrypto than the one the AppImage carries), so then the system's curl program sends it instead, started
 * without the AppImage's library path. SteamOS and the desktop distributions have both; without either nothing is
 * sent and the log says so.
 *
 * Test settings (env.txt): H2_SHARE_URL / H2_SHARE_FIELD stand in for the form, H2_SHARE_EVERY (seconds between
 * posts), H2_SHARE_ASK (seconds after the start before the question; 0 = never ask). */
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* android/app_menu.c */
int app_menu_value(const char *name);
void app_menu_set_value(const char *name, int value);
/* linux_menu.c: 1 when the question is showing now (0: another menu is open; asked again later) */
int linux_menu_ask_share(void);

#define FORM_URL "https://docs.google.com/forms/d/e/1FAIpQLSf8-sGMRkzjeU-gXsbqvc7LE7mCijcyHBk2owFgKpt5vaBMzQ/formResponse"
#define FIELD "entry.1930389657"
#define KEY_SIZE 188            /* GpuRcKey */
#define WBUF_OFFSET 176         /* GpuRcKey.wbuffer */
#define RZ_BIT 0x10000u
#define POST_CHARS 30000        /* a Sheets cell holds 50,000 */
#define FIRST 20
#define EVERY 300
#define RETRY 900

/* ---- libcurl, loaded at run time (its numbers are part of its stable ABI) ---- */
typedef void CURL;
#define CURLOPT_TIMEOUT 13
#define CURLOPT_URL 10002
#define CURLOPT_POSTFIELDS 10015
#define CURLOPT_CONNECTTIMEOUT 78
#define CURLOPT_POSTFIELDSIZE 60
#define CURLOPT_NOSIGNAL 99
#define CURLOPT_WRITEFUNCTION 20011
#define CURLOPT_USERAGENT 10018
#define CURLINFO_RESPONSE_CODE 0x200002
static struct {
    void *lib;
    CURL *(*init)(void);
    int (*setopt)(CURL *, int, ...);
    int (*perform)(CURL *);
    int (*getinfo)(CURL *, int, ...);
    void (*cleanup)(CURL *);
    char *(*escape)(CURL *, const char *, int);
    void (*free_)(void *);
    const char *(*strerror_)(int);
} cu;

static int curl_load(void)
{
    static int tried;
    if (cu.lib) return 1;
    if (tried) return 0;
    tried = 1;
    cu.lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!cu.lib) cu.lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!cu.lib) cu.lib = dlopen("libcurl.so", RTLD_NOW | RTLD_LOCAL);
    if (!cu.lib) {
        fprintf(stderr, "[SHARE] libcurl does not load here (%s): the curl program sends instead\n", dlerror());
        return 0;
    }
    cu.init = (CURL *(*)(void))dlsym(cu.lib, "curl_easy_init");
    cu.setopt = (int (*)(CURL *, int, ...))dlsym(cu.lib, "curl_easy_setopt");
    cu.perform = (int (*)(CURL *))dlsym(cu.lib, "curl_easy_perform");
    cu.getinfo = (int (*)(CURL *, int, ...))dlsym(cu.lib, "curl_easy_getinfo");
    cu.cleanup = (void (*)(CURL *))dlsym(cu.lib, "curl_easy_cleanup");
    cu.escape = (char *(*)(CURL *, const char *, int))dlsym(cu.lib, "curl_easy_escape");
    cu.free_ = (void (*)(void *))dlsym(cu.lib, "curl_free");
    cu.strerror_ = (const char *(*)(int))dlsym(cu.lib, "curl_easy_strerror");
    if (!cu.init || !cu.setopt || !cu.perform || !cu.getinfo || !cu.cleanup || !cu.escape || !cu.free_) {
        fprintf(stderr, "[SHARE] libcurl is missing functions: new shaders cannot be sent\n");
        dlclose(cu.lib);
        cu.lib = NULL;
        return 0;
    }
    return 1;
}

static size_t discard(char *p, size_t size, size_t n, void *u) { (void)p; (void)u; return size * n; }

static const char *env_or(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return v && *v ? v : fallback;
}

static int env_int(const char *name, int fallback)
{
    const char *v = getenv(name);
    return v && *v ? atoi(v) : fallback;
}

extern char **environ;

/* the form body through the curl program: the status, -1 when there is no curl program */
static long post_with_program(const char *body)
{
    static int none;
    char *argv[] = { "curl", "-s", "-o", "/dev/null", "-w", "%{http_code}", "--connect-timeout", "15", "-m", "45",
                     "-A", "halo2-recomp", "-H", "Content-Type: application/x-www-form-urlencoded",
                     "--data-binary", "@-", (char *)env_or("H2_SHARE_URL", FORM_URL), NULL };
    char **envp, out[16] = { 0 };
    int in[2], res[2], n = 0, i, st = 0;
    size_t len = strlen(body), off = 0;
    posix_spawn_file_actions_t fa;
    pid_t pid;
    long status;
    if (none) return -1;
    for (i = 0; environ[i]; i++) n++;
    envp = (char **)calloc((size_t)n + 1, sizeof *envp);
    if (!envp || pipe(in) || pipe(res)) { free(envp); return 0; }
    for (i = 0, n = 0; environ[i]; i++)     /* the system's own libraries, not the AppImage's */
        if (strncmp(environ[i], "LD_LIBRARY_PATH=", 16) && strncmp(environ[i], "LD_PRELOAD=", 11))
            envp[n++] = environ[i];
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    posix_spawn_file_actions_adddup2(&fa, res[1], 1);
    posix_spawn_file_actions_addclose(&fa, in[1]);
    posix_spawn_file_actions_addclose(&fa, res[0]);
    i = posix_spawnp(&pid, "curl", &fa, NULL, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    free(envp);
    close(in[0]);
    close(res[1]);
    if (i != 0) {
        close(in[1]);
        close(res[0]);
        none = 1;
        fprintf(stderr, "[SHARE] no curl program either: new shaders cannot be sent from this system\n");
        return -1;
    }
    while (off < len) {
        ssize_t w = write(in[1], body + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += (size_t)w;
    }
    close(in[1]);
    n = 0;
    while (n < (int)sizeof out - 1) {
        ssize_t r = read(res[0], out + n, sizeof out - 1 - (size_t)n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (int)r;
    }
    close(res[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    status = atol(out);
    if (status == 0) fprintf(stderr, "[SHARE] curl: no answer (exit %d)\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    return status;
}

static char *form_body(const char *payload)
{
    static const char hex[] = "0123456789ABCDEF";
    const char *field = env_or("H2_SHARE_FIELD", FIELD);
    char *b = (char *)malloc(strlen(field) + 2 + strlen(payload) * 3), *o;
    const unsigned char *s;
    if (!b) return NULL;
    o = b + sprintf(b, "%s=", field);
    for (s = (const unsigned char *)payload; *s; s++) {
        if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') ||
            *s == '-' || *s == '_' || *s == '.' || *s == '~')
            *o++ = (char)*s;
        else { *o++ = '%'; *o++ = hex[*s >> 4]; *o++ = hex[*s & 15]; }
    }
    *o = 0;
    return b;
}

/* one form post; the HTTP status (0: no answer) */
static long post(const char *payload)
{
    CURL *c;
    char *esc, *body;
    const char *field = env_or("H2_SHARE_FIELD", FIELD);
    long status = 0;
    int r;
    if (!curl_load() || !(c = cu.init())) {
        char *b = form_body(payload);
        status = b ? post_with_program(b) : 0;
        free(b);
        return status < 0 ? 0 : status;
    }
    esc = cu.escape(c, payload, (int)strlen(payload));
    body = esc ? (char *)malloc(strlen(field) + 1 + strlen(esc) + 1) : NULL;
    if (body) {
        sprintf(body, "%s=%s", field, esc);
        cu.setopt(c, CURLOPT_URL, env_or("H2_SHARE_URL", FORM_URL));
        cu.setopt(c, CURLOPT_POSTFIELDS, body);     /* sent as application/x-www-form-urlencoded */
        cu.setopt(c, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
        cu.setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
        cu.setopt(c, CURLOPT_TIMEOUT, 45L);
        cu.setopt(c, CURLOPT_NOSIGNAL, 1L);
        cu.setopt(c, CURLOPT_USERAGENT, "halo2-recomp");
        cu.setopt(c, CURLOPT_WRITEFUNCTION, discard);
        r = cu.perform(c);
        if (r == 0) cu.getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        else fprintf(stderr, "[SHARE] post: %s\n", cu.strerror_ ? cu.strerror_(r) : "failed");
    }
    free(body);
    if (esc) cu.free_(esc);
    cu.cleanup(c);
    return status;
}

/* ---- key lists ---- */
static uint64_t fnv(const uint8_t *b, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;
    for (i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static uint8_t *read_all(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL;
    long sz;
    *n = 0;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (sz = ftell(f)) > 0 && sz < (64l << 20) && fseek(f, 0, SEEK_SET) == 0 &&
        (b = (uint8_t *)malloc((size_t)sz)) != NULL && fread(b, 1, (size_t)sz, f) == (size_t)sz)
        *n = (size_t)sz;
    else { free(b); b = NULL; }
    fclose(f);
    return b;
}

/* the number of keys in a key list (16-byte header, key size at 8); 0 for another layout */
static size_t key_count(const uint8_t *b, size_t n)
{
    uint32_t size;
    if (!b || n < 16) return 0;
    memcpy(&size, b + 8, 4);
    return size == KEY_SIZE ? (n - 16) / KEY_SIZE : 0;
}

/* a set of hashes (sorted array; the lists hold a few thousand) */
typedef struct { uint64_t *h; size_t n, cap; } HashSet;
static int hs_has(const HashSet *s, uint64_t h)
{
    size_t lo = 0, hi = s->n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (s->h[m] == h) return 1;
        if (s->h[m] < h) lo = m + 1; else hi = m;
    }
    return 0;
}
static void hs_add(HashSet *s, uint64_t h)
{
    size_t lo = 0, hi = s->n;
    if (hs_has(s, h)) return;
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 1024;
        uint64_t *p = (uint64_t *)realloc(s->h, cap * sizeof *p);
        if (!p) return;
        s->h = p;
        s->cap = cap;
    }
    while (lo < hi) { size_t m = (lo + hi) / 2; if (s->h[m] < h) lo = m + 1; else hi = m; }
    memmove(s->h + lo + 1, s->h + lo, (s->n - lo) * sizeof *s->h);
    s->h[lo] = h;
    s->n++;
}

static void read_sent(const char *path, HashSet *s)
{
    FILE *f = fopen(path, "r");
    char line[64];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *e;
        uint64_t h;
        if (strlen(line) < 16) continue;
        h = strtoull(line, &e, 16);
        if (e == line + 16) hs_add(s, h);
    }
    fclose(f);
}

static void b64(const uint8_t *in, size_t n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i;
    for (i = 0; i + 2 < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
        *out++ = t[v >> 18]; *out++ = t[(v >> 12) & 63]; *out++ = t[(v >> 6) & 63]; *out++ = t[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        *out++ = t[v >> 18]; *out++ = t[(v >> 12) & 63]; *out++ = '='; *out++ = '=';
    } else if (n - i == 2) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8;
        *out++ = t[v >> 18]; *out++ = t[(v >> 12) & 63]; *out++ = t[(v >> 6) & 63]; *out++ = '=';
    }
    *out = 0;
}

/* sends what is new; 0 when a post failed */
static int send_new(const char *dir, HashSet *sent, const char *sent_path)
{
    char p[1200];
    size_t sn, mn, i, ns, nm, nnew = 0, done = 0;
    uint8_t *seed, *mine;
    uint64_t *hashes;
    char (*lines)[260];
    int ok = 1;

    snprintf(p, sizeof p, "%s/shader_keys.bin", dir);
    seed = read_all(p, &sn);
    ns = key_count(seed, sn);
    for (i = 0; i < ns; i++) hs_add(sent, fnv(seed + 16 + i * KEY_SIZE, KEY_SIZE));    /* the game ships these */
    free(seed);
    snprintf(p, sizeof p, "%s/data/shader-cache/keys.bin", dir);
    mine = read_all(p, &mn);
    nm = key_count(mine, mn);
    hashes = (uint64_t *)malloc((nm ? nm : 1) * sizeof *hashes);
    lines = (char (*)[260])malloc((nm ? nm : 1) * sizeof *lines);
    if (!hashes || !lines) { free(mine); free(hashes); free(lines); return 0; }
    for (i = 0; i < nm; i++) {
        const uint8_t *k = mine + 16 + i * KEY_SIZE;
        uint32_t w;
        uint64_t h = fnv(k, KEY_SIZE);
        size_t j;
        int dup = 0;
        memcpy(&w, k + WBUF_OFFSET, 4);
        if (!(w & RZ_BIT) || hs_has(sent, h)) continue;
        for (j = 0; j < nnew && !dup; j++) dup = hashes[j] == h;
        if (dup) continue;
        strcpy(lines[nnew], "H2K1 ");
        b64(k, KEY_SIZE, lines[nnew] + 5);
        hashes[nnew++] = h;
    }
    free(mine);
    {
        static int quiet_said;
        if (!nnew && !quiet_said) {
            quiet_said = 1;
            fprintf(stderr, "[SHARE] nothing new to send (%zu shaders here, all known)\n", nm);
        }
    }
    while (done < nnew) {
        char *payload = (char *)malloc(POST_CHARS + 512);
        size_t end = done, len;
        long status;
        if (!payload) { ok = 0; break; }
        len = (size_t)sprintf(payload, "H2SHKEY1 %d", KEY_SIZE);
        while (end < nnew && (end == done || len + strlen(lines[end]) + 1 < POST_CHARS))
            len += (size_t)sprintf(payload + len, "\n%s", lines[end++]);
        status = post(payload);
        free(payload);
        if (status != 200) {
            fprintf(stderr, "[SHARE] sending %zu new shaders failed (HTTP %ld), trying again later\n", nnew - done,
                    status);
            ok = 0;
            break;
        }
        {
            FILE *f = fopen(sent_path, "a");
            for (i = done; i < end; i++) {
                if (f) fprintf(f, "%016llx\n", (unsigned long long)hashes[i]);
                hs_add(sent, hashes[i]);
            }
            if (f) fclose(f);
        }
        fprintf(stderr, "[SHARE] sent %zu new shader%s\n", end - done, end - done == 1 ? "" : "s");
        done = end;
    }
    free(hashes);
    free(lines);
    return ok;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void *share_thread(void *arg)
{
    char dir[1024], sent_path[1200];
    HashSet sent = { 0 };
    int ask_at = env_int("H2_SHARE_ASK", 60), every = env_int("H2_SHARE_EVERY", EVERY), asked = 0;
    double started = now_s(), next = started + FIRST;
    sigset_t pipe_sig;
    (void)arg;
    sigemptyset(&pipe_sig);         /* a curl program that ends early must not end the game (SIGPIPE) */
    sigaddset(&pipe_sig, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_sig, NULL);
    snprintf(dir, sizeof dir, "%s", env_or("H2_DIR", "."));
    snprintf(sent_path, sizeof sent_path, "%s/data/shader-cache/keys_shared.txt", dir);
    read_sent(sent_path, &sent);
    for (;;) {
        double t;
        sleep(5);
        t = now_s();
        if (!asked && ask_at > 0 && app_menu_value("share_asked") == 0 && t - started >= ask_at)
            asked = linux_menu_ask_share();         /* again later while another menu is open */
        if (app_menu_value("share_shaders") != 1) {
            if (next < t + 5) next = t + 5;         /* soon after it is turned on */
            continue;
        }
        if (t < next) continue;
        next = t + (send_new(dir, &sent, sent_path) ? every : RETRY);
    }
    return NULL;
}

void shader_share_start(void)
{
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, share_thread, NULL) != 0)
        fprintf(stderr, "[SHARE] cannot start\n");
    pthread_attr_destroy(&a);
}
