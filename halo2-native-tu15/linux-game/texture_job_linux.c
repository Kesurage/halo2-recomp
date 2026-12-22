/* texture_job_linux.c - the hi-res texture pack's download and install from the Linux game's F1 menu (issue #43):
 * installer/texture_job.h on Linux.
 *
 * Runs the AppImage's own Setup (appimage/setup.py --textures-job <install folder>, with the Python bundled beside
 * it) in the background: the same download, checks and unpacking Setup's window does (parts into data/Downloads,
 * resumable; each part's pinned SHA-256; halo2_texunpack; the pack's manifest checked before it becomes textures/;
 * an earlier official revision replaced). Its "PROGRESS <permille> 1000 <PHASE> <text>" / "DONE" / "ERROR <why>"
 * lines are kept here for the menu. A stop asked for here is a flag file it polls (--cancel); it also stops when the
 * game ends (--parent, and the AppImage's mount goes with the game). Either way the download so far is kept and the
 * next run resumes it.
 *
 * Where Setup is: <exe>/../share/halo2-recomp (the AppImage's usr/bin/halo2), H2_SETUP_DIR to override. Its Python:
 * <exe>/../python/bin/python3, else python3 from PATH (a build tree). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <openssl/evp.h>

#include "../installer/texture_job.h"

extern char **environ;
void texpack_rescan(void);

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int s_state = TJ_IDLE;
static char s_phase[16], s_text[200], s_err[256];
static int s_pm = -1;
static char s_flag[PATH_MAX];
static volatile int s_outdated = -1;     /* tj_pack_outdated: -1 not read yet */
static volatile int s_patchable;          /* the installed pack is the one the small update starts from */

static void setup_dir(char *out, size_t n)
{
    const char *e = getenv("H2_SETUP_DIR");
    char exe[PATH_MAX];
    ssize_t k;
    if (e && *e) { snprintf(out, n, "%s", e); return; }
    k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) { out[0] = 0; return; }
    exe[k] = 0;
    if (strrchr(exe, '/')) *strrchr(exe, '/') = 0;          /* <AppDir>/usr/bin */
    snprintf(out, n, "%s/../share/halo2-recomp", exe);
}

static void python_path(char *out, size_t n)
{
    char exe[PATH_MAX];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    out[0] = 0;
    if (k > 0) {
        exe[k] = 0;
        if (strrchr(exe, '/')) *strrchr(exe, '/') = 0;
        snprintf(out, n, "%s/../python/bin/python3", exe);
        if (access(out, X_OK) == 0) return;
    }
    snprintf(out, n, "python3");
}

/* the "#define <key> "<value>"" line of Setup's texture_payload.iss */
static int payload_value(const char *key, char *out, size_t n)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], line[8192];
    size_t kl = strlen(key);
    FILE *f;
    int found = 0;
    setup_dir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/texture_payload.iss", dir);
    if (!(f = fopen(path, "r"))) return 0;
    while (!found && fgets(line, sizeof line, f)) {
        char *p = line, *q;
        if (strncmp(p, "#define ", 8)) continue;
        p += 8;
        if (strncmp(p, key, kl) || p[kl] != ' ') continue;
        p += kl + 1;
        while (*p == ' ' || *p == '"') p++;
        q = p + strlen(p);
        while (q > p && (q[-1] == '\n' || q[-1] == '\r' || q[-1] == '"' || q[-1] == ' ')) *--q = 0;
        snprintf(out, n, "%s", p);
        found = 1;
    }
    fclose(f);
    return found;
}

int tj_pack_outdated(const char *root)
{
    char path[PATH_MAX], older[8192], hex[65];
    unsigned char buf[65536], md[EVP_MAX_MD_SIZE];
    unsigned int mdl = 0;
    EVP_MD_CTX *ctx;
    FILE *f;
    size_t got;
    int r = 0, i;
    if (s_outdated >= 0) return s_outdated;
    snprintf(path, sizeof path, "%s/textures/manifest.txt", root && *root ? root : ".");
    if ((f = fopen(path, "rb")) && (ctx = EVP_MD_CTX_new())) {
        int ok = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
        while (ok && (got = fread(buf, 1, sizeof buf, f)) > 0) ok = EVP_DigestUpdate(ctx, buf, got);
        if (ok && EVP_DigestFinal_ex(ctx, md, &mdl) && mdl == 32) {
            for (i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", md[i]);
            if (payload_value("TextureOlderManifests", older, sizeof older)) {
                for (i = 0; older[i]; i++) if (older[i] >= 'A' && older[i] <= 'F') older[i] += 32;
                r = strstr(older, hex) != NULL;
            }
            if (payload_value("TextureBaseManifestSHA256", older, sizeof older)) {
                for (i = 0; older[i]; i++) if (older[i] >= 'A' && older[i] <= 'F') older[i] += 32;
                __atomic_store_n(&s_patchable, r && !strcmp(older, hex), __ATOMIC_SEQ_CST);
            }
        }
        EVP_MD_CTX_free(ctx);
    }
    if (f) fclose(f);
    __atomic_store_n(&s_outdated, r, __ATOMIC_SEQ_CST);
    if (r) fprintf(stderr, "[TEXTURES] the installed pack is an earlier revision: an update is offered\n");
    return r;
}

static void line(char *l)
{
    pthread_mutex_lock(&s_lock);
    if (!strncmp(l, "PROGRESS ", 9)) {
        int pm = 0, total = 0, used = 0;
        char ph[16] = "";
        if (sscanf(l + 9, "%d %d %15s %n", &pm, &total, ph, &used) >= 3) {
            s_pm = total > 0 ? pm * 1000 / total : -1;
            snprintf(s_phase, sizeof s_phase, "%s", ph);
            snprintf(s_text, sizeof s_text, "%s", used > 0 ? l + 9 + used : "");
        }
    } else if (!strcmp(l, "DONE")) {
        __atomic_store_n(&s_outdated, -1, __ATOMIC_SEQ_CST);     /* the folder was replaced: read it again */
        __atomic_store_n(&s_state, TJ_DONE, __ATOMIC_SEQ_CST);
    } else if (!strncmp(l, "ERROR ", 6)) {
        snprintf(s_err, sizeof s_err, "%s", l + 6);
    }
    pthread_mutex_unlock(&s_lock);
}

typedef struct { int fd; pid_t pid; } Job;

static void *reader(void *arg)
{
    Job *j = (Job *)arg;
    char buf[4096], acc[1024];
    size_t n = 0;
    ssize_t got;
    int status = 0, code = 1;
    while ((got = read(j->fd, buf, sizeof buf)) != 0) {
        ssize_t i;
        if (got < 0) { if (errno == EINTR) continue; break; }
        for (i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\r') continue;
            if (c == '\n') { acc[n] = 0; line(acc); n = 0; }
            else if (n + 1 < sizeof acc) acc[n++] = c;
        }
    }
    close(j->fd);
    while (waitpid(j->pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) code = WEXITSTATUS(status);
    free(j);
    if (s_state == TJ_DONE) {
        fprintf(stderr, "[TEXTURES] installed: the game picks the pack up\n");
        texpack_rescan();
    } else {
        pthread_mutex_lock(&s_lock);
        if (!s_err[0]) snprintf(s_err, sizeof s_err, "The texture download stopped (code %d).", code);
        pthread_mutex_unlock(&s_lock);
        fprintf(stderr, "[TEXTURES] %s: %s\n", code == 2 ? "stopped" : "failed", s_err);
        __atomic_store_n(&s_state, code == 2 ? TJ_STOPPED : TJ_FAILED, __ATOMIC_SEQ_CST);
    }
    unlink(s_flag);
    return NULL;
}

static void fail(const char *why)
{
    pthread_mutex_lock(&s_lock);
    snprintf(s_err, sizeof s_err, "%s", why);
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "[TEXTURES] failed: %s\n", why);
    __atomic_store_n(&s_state, TJ_FAILED, __ATOMIC_SEQ_CST);
}

/* Starts Setup (setup.py) with `args` (NULL-ended, at most 12) and stdin from /dev/null; returns the read end of
 * its stdout + stderr, or -1 (why: the reason). Shared with update_linux.c. */
int h2_setup_spawn(char *const args[], pid_t *pid_out, const char **why)
{
    char dir[PATH_MAX], setup[PATH_MAX + 32], py[PATH_MAX];
    char *argv[16];
    int fds[2], devnull, i, n = 0;
    posix_spawn_file_actions_t fa;
    setup_dir(dir, sizeof dir);
    snprintf(setup, sizeof setup, "%s/setup.py", dir);
    if (access(setup, R_OK)) { *why = "Setup is missing (start the game from its AppImage)."; return -1; }
    python_path(py, sizeof py);
    argv[n++] = py; argv[n++] = "-u"; argv[n++] = setup;
    for (i = 0; args[i] && n < 15; i++) argv[n++] = args[i];
    argv[n] = NULL;
    if (pipe2(fds, O_CLOEXEC)) { *why = "It could not be started."; return -1; }
    devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
    posix_spawn_file_actions_init(&fa);
    if (devnull >= 0) posix_spawn_file_actions_adddup2(&fa, devnull, 0);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    i = posix_spawnp(pid_out, py, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (devnull >= 0) close(devnull);
    if (i) { close(fds[0]); *why = "It could not be started (no Python)."; return -1; }
    return fds[0];
}

void tj_start(const char *root)
{
    char data[PATH_MAX], parent[24];
    char *args[8];
    const char *why = "";
    int fd;
    pid_t pid;
    pthread_t th;
    Job *j;

    if (s_state == TJ_RUNNING) return;
    pthread_mutex_lock(&s_lock);
    s_err[0] = 0; s_phase[0] = 0; s_text[0] = 0; s_pm = -1;
    pthread_mutex_unlock(&s_lock);
    if (!root || !*root) { fail("The game folder was not found."); return; }
    snprintf(data, sizeof data, "%s/data", root);
    mkdir(data, 0755);
    snprintf(s_flag, sizeof s_flag, "%s/stop-texture-install", data);
    unlink(s_flag);
    snprintf(parent, sizeof parent, "%d", (int)getpid());
    args[0] = "--textures-job"; args[1] = (char *)root; args[2] = "--parent"; args[3] = parent;
    args[4] = "--cancel"; args[5] = s_flag; args[6] = NULL;
    if ((fd = h2_setup_spawn(args, &pid, &why)) < 0) {
        char m[200];
        snprintf(m, sizeof m, "The texture download: %s", why);
        fail(m);
        return;
    }
    j = (Job *)malloc(sizeof *j);
    if (!j) { kill(pid, SIGTERM); close(fd); fail("Out of memory."); return; }
    j->fd = fd;
    j->pid = pid;
    __atomic_store_n(&s_state, TJ_RUNNING, __ATOMIC_SEQ_CST);
    fprintf(stderr, "[TEXTURES] download started (Setup, pid %d)\n", (int)pid);
    if (pthread_create(&th, NULL, reader, j)) {
        kill(pid, SIGTERM); close(fd); free(j);
        fail("The texture download could not be started.");
        return;
    }
    pthread_detach(th);
}

void tj_stop(void)
{
    int fd;
    if (s_state != TJ_RUNNING || !s_flag[0]) return;
    fd = open(s_flag, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

int tj_state(void) { return s_state; }

int tj_permille(void)
{
    int r;
    pthread_mutex_lock(&s_lock);
    r = s_state == TJ_RUNNING ? s_pm : -1;
    pthread_mutex_unlock(&s_lock);
    return r;
}

void tj_short(char *out, size_t n)
{
    const char *what = "Downloading";
    int pm = tj_permille();
    pthread_mutex_lock(&s_lock);
    if (!strcmp(s_phase, "VERIFYING")) what = "Checking";
    else if (!strcmp(s_phase, "EXTRACTING")) what = "Unpacking";
    else if (!strcmp(s_phase, "STARTING")) what = "Starting";
    pthread_mutex_unlock(&s_lock);
    if (pm >= 0) snprintf(out, n, "%s %d%%", what, pm / 10);
    else snprintf(out, n, "%s", what);
}

void tj_text(char *out, size_t n)
{
    int st = s_state;
    pthread_mutex_lock(&s_lock);
    if (st == TJ_IDLE) snprintf(out, n, "Not installed");
    else if (st == TJ_DONE) snprintf(out, n, "Installed");
    else if (st == TJ_STOPPED) snprintf(out, n, "Stopped. Start it again to resume the download.");
    else if (st == TJ_FAILED) snprintf(out, n, "Failed: %s", s_err[0] ? s_err : "unknown error");
    else if (s_text[0]) snprintf(out, n, "%d%%: %s", s_pm >= 0 ? s_pm / 10 : 0, s_text);
    else snprintf(out, n, "Starting");
    pthread_mutex_unlock(&s_lock);
}

/* the pack's download and unpacked sizes in GB, from Setup's texture_payload.iss (0 when it is not there) */
int tj_pack_sizes(double *download_gb, double *installed_gb)
{
    char v[64], key[40];
    double dl = 0;
    int i, parts = 0;
    *download_gb = *installed_gb = 0;
    if (!payload_value("TexturePartCount", v, sizeof v) || (parts = atoi(v)) <= 0) return 0;
    for (i = 1; i <= parts; i++) {
        snprintf(key, sizeof key, "TextureBytes%d", i);
        if (payload_value(key, v, sizeof v)) dl += strtod(v, NULL);
    }
    *download_gb = dl / 1e9;
    if (payload_value("TextureExtractedBytes", v, sizeof v)) *installed_gb = strtod(v, NULL) / 1e9;
    return 1;
}

/* the small update's download in MB when the installed pack is the revision it starts from (tj_pack_outdated
 * read it), else 0: the full pack is downloaded */
double tj_update_mb(void)
{
    char v[64];
    if (!s_patchable || !payload_value("TexturePatchBytes", v, sizeof v)) return 0;
    return strtod(v, NULL) / 1e6;
}
