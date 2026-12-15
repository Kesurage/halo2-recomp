/* firewall_linux.c - System Link through the desktop's firewall (2026-12-14).
 *
 * System Link answers arrive as UDP on port 30740 (nvnet_link.c). A desktop firewall that drops incoming traffic
 * (ufw, on by default on some Debian/Ubuntu/Mint setups; firewalld on Fedora/Nobara with a strict zone) lets this
 * PC's own search out but drops every answer: the game list stays empty although the other machine hears us.
 *
 *   h2_fw_blocked()   1 when a firewall is on and the port is (probably) closed. firewalld answers "is the port
 *                     open?" without a password; ufw's rules are root-only, so with ufw on this asks once
 *                     (data/firewall.txt remembers the answer).
 *   h2_fw_allow()     opens the port: pkexec, so the system's own password window asks; returns 0 when done.
 *   h2_fw_command()   the command for a terminal, for the log and the help text.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define FW_PORT "30740"
static char s_tool[16];                 /* "ufw" or "firewalld" once h2_fw_blocked found one */

static int file_has(const char *path, const char *text)
{
    char line[256];
    FILE *f = fopen(path, "r");
    int hit = 0;
    if (!f) return 0;
    while (!hit && fgets(line, sizeof line, f)) hit = strstr(line, text) != NULL;
    fclose(f);
    return hit;
}

static int have(const char *prog)
{
    static const char *dirs[] = { "/usr/sbin/", "/usr/bin/", "/sbin/", "/bin/", "/usr/local/sbin/", "/usr/local/bin/" };
    char p[256];
    size_t i;
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        snprintf(p, sizeof p, "%s%s", dirs[i], prog);
        if (access(p, X_OK) == 0) return 1;
    }
    return 0;
}

/* runs a shell command, its first output line into out; the exit status */
static int run(const char *cmd, char *out, size_t n)
{
    FILE *f = popen(cmd, "r");
    int st;
    if (out && n) out[0] = 0;
    if (!f) return -1;
    if (out && n && fgets(out, (int)n, f)) out[strcspn(out, "\r\n")] = 0;
    while (fgetc(f) != EOF) ;
    st = pclose(f);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void marker_path(char *out, size_t n)
{
    const char *d = getenv("H2_DIR");
    snprintf(out, n, "%s/data/firewall.txt", d && *d ? d : ".");
}

const char *h2_fw_tool(void) { return s_tool; }

int h2_fw_blocked(void)
{
    char m[1024], out[128];
    s_tool[0] = 0;
    if (getenv("H2_FIREWALL_CHECK") && getenv("H2_FIREWALL_CHECK")[0] == '0') return 0;
    if (have("ufw") && file_has("/etc/ufw/ufw.conf", "ENABLED=yes")) {
        snprintf(s_tool, sizeof s_tool, "ufw");
        marker_path(m, sizeof m);
        return access(m, F_OK) != 0;            /* asked before (allowed, or the player said no) */
    }
    if (have("firewall-cmd") && run("systemctl is-active firewalld 2>/dev/null", out, sizeof out) == 0) {
        snprintf(s_tool, sizeof s_tool, "firewalld");
        if (run("firewall-cmd --query-port=" FW_PORT "/udp 2>/dev/null", out, sizeof out) == 0) return 0;
        if (!strcmp(out, "no")) {
            marker_path(m, sizeof m);
            return access(m, F_OK) != 0;
        }
        return 0;                               /* no answer (no permission to ask): say nothing */
    }
    return 0;
}

const char *h2_fw_command(void)
{
    if (!strcmp(s_tool, "firewalld"))
        return "sudo firewall-cmd --permanent --add-port=" FW_PORT "/udp && sudo firewall-cmd --reload";
    return "sudo ufw allow " FW_PORT "/udp";
}

/* the answer is remembered either way, so the question comes once */
void h2_fw_remember(const char *what)
{
    char m[1024];
    FILE *f;
    marker_path(m, sizeof m);
    if ((f = fopen(m, "w")) != NULL) {
        fprintf(f, "System Link port %s/udp in the %s firewall: %s\n"
                   "Delete this file to be asked again. By hand: %s\n", FW_PORT, s_tool, what, h2_fw_command());
        fclose(f);
    }
}

int h2_fw_allow(void)
{
    char cmd[512];
    int r;
    if (!have("pkexec")) {
        fprintf(stderr, "[FIREWALL] no pkexec: open the port in a terminal: %s\n", h2_fw_command());
        return -1;
    }
    if (!strcmp(s_tool, "firewalld"))
        snprintf(cmd, sizeof cmd, "pkexec /bin/sh -c 'firewall-cmd --permanent --add-port=" FW_PORT "/udp && "
                                  "firewall-cmd --reload' 2>&1");
    else
        snprintf(cmd, sizeof cmd, "pkexec /bin/sh -c 'ufw allow " FW_PORT "/udp comment \"Halo 2 Recomp System Link\"' 2>&1");
    r = run(cmd, NULL, 0);
    fprintf(stderr, "[FIREWALL] %s: %s\n", s_tool, r == 0 ? "System Link port " FW_PORT "/udp allowed"
                    : "not changed (cancelled, or no password window); by hand: see data/firewall.txt");
    if (r == 0) h2_fw_remember("allowed by the game");
    return r;
}
