/* update_linux.c - the Linux game's own update from the F1 menu, as the Windows game's (update_check.c, Halo2
 * Updater.exe): see update_linux.h.
 *
 * Both steps are the AppImage's Setup (appimage/setup.py, started by h2_setup_spawn in texture_job_linux.c):
 *   --update-check <folder>   at the game's start: "AVAILABLE <version> <bytes>", "CURRENT", "OFF <why>" or
 *                             "FAILED <why>" (GitHub at most every 2 hours; RecompLauncher's copies and a game not
 *                             started from its AppImage are left alone)
 *   --update-job <folder>     from the menu: downloads that release's AppImage (resumable, its SHA-256 checked) and
 *                             puts it in place of $APPIMAGE. The running game keeps the old file open, so the new
 *                             version starts with the next start; the menu then offers to restart now. Saves,
 *                             settings and the game files are not touched.
 * Its lines are "PROGRESS <permille> 1000 <PHASE> <text>", then "DONE <version>" or "ERROR <why>"; exit 2 is a stop
 * (a flag file, --cancel; or the game ending, --parent). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "update_linux.h"

int h2_setup_spawn(char *const args[], pid_t *pid_out, const char **why);   /* texture_job_linux.c */

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int s_state = UL_OFF;
static char s_version[32], s_phase[16], s_text[200], s_err[256], s_flag[PATH_MAX];
static double s_mb;
static int s_pm = -1;

typedef struct { int fd; pid_t pid; int job; } Run;

static void got_line(Run *r, char *l)
{
    pthread_mutex_lock(&s_lock);
    if (!r->job) {
        char v[32] = "";
        double bytes = 0;
        if (!strncmp(l, "AVAILABLE ", 10) && sscanf(l + 10, "%31s %lf", v, &bytes) >= 1) {
            snprintf(s_version, sizeof s_version, "%s", v);
            s_mb = bytes / 1e6;
            s_state = UL_AVAILABLE;
        } else if (!strncmp(l, "CURRENT", 7)) {
            s_state = UL_CURRENT;
        }
        if (l[0]) fprintf(stderr, "[UPDATE] check: %s\n", l);
    } else if (!strncmp(l, "PROGRESS ", 9)) {
        int pm = 0, total = 0, used = 0;
        char ph[16] = "";
        if (sscanf(l + 9, "%d %d %15s %n", &pm, &total, ph, &used) >= 3) {
            s_pm = total > 0 ? pm * 1000 / total : -1;
            snprintf(s_phase, sizeof s_phase, "%s", ph);
            snprintf(s_text, sizeof s_text, "%s", used > 0 ? l + 9 + used : "");
        }
    } else if (!strncmp(l, "DONE", 4)) {
        s_state = UL_DONE;
    } else if (!strncmp(l, "ERROR ", 6)) {
        snprintf(s_err, sizeof s_err, "%s", l + 6);
    }
    pthread_mutex_unlock(&s_lock);
}

static void *reader(void *arg)
{
    Run *r = (Run *)arg;
    char buf[4096], acc[1024];
    size_t n = 0;
    ssize_t got;
    int status = 0, code = 1;
    while ((got = read(r->fd, buf, sizeof buf)) != 0) {
        ssize_t i;
        if (got < 0) { if (errno == EINTR) continue; break; }
        for (i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\r') continue;
            if (c == '\n') { acc[n] = 0; got_line(r, acc); n = 0; }
            else if (n + 1 < sizeof acc) acc[n++] = c;
        }
    }
    close(r->fd);
    while (waitpid(r->pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) code = WEXITSTATUS(status);
    if (!r->job) {
        if (s_state == UL_CHECKING) s_state = UL_OFF;     /* offline, OFF: no row; asked again at the next start */
    } else if (s_state == UL_DONE) {
        fprintf(stderr, "[UPDATE] version %s is in place: it starts with the next start\n", s_version);
    } else {
        pthread_mutex_lock(&s_lock);
        if (!s_err[0]) snprintf(s_err, sizeof s_err, "The update stopped (code %d).", code);
        pthread_mutex_unlock(&s_lock);
        fprintf(stderr, "[UPDATE] %s: %s\n", code == 2 ? "stopped" : "failed", s_err);
        s_state = code == 2 ? UL_STOPPED : UL_FAILED;
    }
    if (r->job) unlink(s_flag);
    free(r);
    return NULL;
}

static int run(char *const args[], int job, const char **why)
{
    pthread_t th;
    Run *r = (Run *)calloc(1, sizeof *r);
    if (!r) { *why = "Out of memory."; return 0; }
    r->job = job;
    if ((r->fd = h2_setup_spawn(args, &r->pid, why)) < 0) { free(r); return 0; }
    if (pthread_create(&th, NULL, reader, r)) {
        kill(r->pid, SIGTERM);
        close(r->fd);
        waitpid(r->pid, NULL, 0);
        free(r);
        *why = "It could not be started.";
        return 0;
    }
    pthread_detach(th);
    return 1;
}

void ul_check(const char *root)
{
    static int once;
    const char *e = getenv("RECOMPLAUNCHER"), *why = "";
    char *args[3];
    if (once) return;
    once = 1;
    if ((e && !strcmp(e, "1")) || !getenv("APPIMAGE") || !root || !*root) return;     /* stays UL_OFF */
    args[0] = "--update-check"; args[1] = (char *)root; args[2] = NULL;
    s_state = UL_CHECKING;
    if (!run(args, 0, &why)) {
        s_state = UL_OFF;
        fprintf(stderr, "[UPDATE] check not started: %s\n", why);
    }
}

void ul_install(const char *root)
{
    char data[PATH_MAX], parent[24];
    char *args[8];
    const char *why = "";
    if (s_state != UL_AVAILABLE && s_state != UL_FAILED && s_state != UL_STOPPED) return;
    pthread_mutex_lock(&s_lock);
    s_err[0] = 0; s_phase[0] = 0; s_text[0] = 0; s_pm = -1;
    pthread_mutex_unlock(&s_lock);
    snprintf(data, sizeof data, "%s/data", root);
    mkdir(data, 0755);
    snprintf(s_flag, sizeof s_flag, "%s/stop-update", data);
    unlink(s_flag);
    snprintf(parent, sizeof parent, "%d", (int)getpid());
    args[0] = "--update-job"; args[1] = (char *)root; args[2] = "--parent"; args[3] = parent;
    args[4] = "--cancel"; args[5] = s_flag; args[6] = NULL;
    s_state = UL_RUNNING;
    if (!run(args, 1, &why)) {
        pthread_mutex_lock(&s_lock);
        snprintf(s_err, sizeof s_err, "%s", why);
        pthread_mutex_unlock(&s_lock);
        s_state = UL_FAILED;
        fprintf(stderr, "[UPDATE] failed: %s\n", why);
        return;
    }
    fprintf(stderr, "[UPDATE] download of version %s started\n", s_version);
}

void ul_stop(void)
{
    int fd;
    if (s_state != UL_RUNNING || !s_flag[0]) return;
    fd = open(s_flag, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

int ul_state(void) { return s_state; }

void ul_version(char *out, size_t n)
{
    pthread_mutex_lock(&s_lock);
    snprintf(out, n, "%s", s_version);
    pthread_mutex_unlock(&s_lock);
}

double ul_mb(void) { return s_mb; }

void ul_short(char *out, size_t n)
{
    const char *what = "Downloading";
    pthread_mutex_lock(&s_lock);
    if (!strcmp(s_phase, "VERIFYING")) what = "Checking";
    else if (!strcmp(s_phase, "STARTING") || !s_phase[0]) what = "Starting";
    if (s_pm >= 0 && strcmp(what, "Starting")) snprintf(out, n, "%s %d%%", what, s_pm / 10);
    else snprintf(out, n, "%s", what);
    pthread_mutex_unlock(&s_lock);
}

void ul_text(char *out, size_t n)
{
    pthread_mutex_lock(&s_lock);
    if (s_state == UL_FAILED) snprintf(out, n, "Failed: %s", s_err[0] ? s_err : "unknown error");
    else if (s_state == UL_STOPPED) snprintf(out, n, "Stopped");
    else if (s_state == UL_RUNNING && s_text[0]) snprintf(out, n, "%d%%: %s", s_pm >= 0 ? s_pm / 10 : 0, s_text);
    else if (s_state == UL_RUNNING) snprintf(out, n, "Starting");
    else out[0] = 0;
    pthread_mutex_unlock(&s_lock);
}
