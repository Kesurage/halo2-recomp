/* h2_saves.c: the player's saves signed for the title key the game runs with (Windows; the Linux game has the same in
 * linux-server/server_main.c).
 *
 * Halo 2 ends its save files (profiles, game variants) with HMAC-SHA1 over the rest of the file, under the title's
 * signature key. Without a console identity that key is 16 zero bytes; with one it is the real key from the player's
 * BIOS (Identity\titlekeys.bin), and the profiles made before no longer verify. So at every start a file that is right
 * for the other key is signed again for this one: only its last 20 bytes change, and a file that fits neither key is
 * left alone. Before the first one is changed, the whole save folder is copied to <data>\backup; without that copy
 * nothing is signed, and the identity's keys are not used this time. */
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"
#include "h2_layout.h"

#define SAVES "UDATA\\4d530064"
static char s_said[400];

static int hmac_sha1(const uint8_t key[16], const uint8_t *d, ULONG n, uint8_t out[20])
{
    BCRYPT_ALG_HANDLE a;
    BCRYPT_HASH_HANDLE h;
    int ok = 0;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA1_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)) return 0;
    if (!BCryptCreateHash(a, &h, NULL, 0, (PUCHAR)key, 16, 0)) {
        ok = !BCryptHashData(h, (PUCHAR)d, n, 0) && !BCryptFinishHash(h, out, 20, 0);
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}

/* 1 when the file is signed with `from` (and, with write, is signed with `to` now), 0 when not, -1 on an error */
static int resign(const char *path, const uint8_t from[16], const uint8_t to[16], int write)
{
    HANDLE f = CreateFileA(path, GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    uint8_t *b, mac[20];
    DWORD got = 0, n;
    int r = 0;
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(f, &size)) { CloseHandle(f); return -1; }
    if (size.QuadPart <= 20 || size.QuadPart > 16 * 1024 * 1024) { CloseHandle(f); return 0; }
    n = (DWORD)size.QuadPart;
    b = (uint8_t *)malloc(n);
    if (!b || !ReadFile(f, b, n, &got, NULL) || got != n || !hmac_sha1(from, b, n - 20, mac)) r = -1;
    else if (!memcmp(mac, b + n - 20, 20)) {
        r = 1;
        if (write && (!hmac_sha1(to, b, n - 20, mac) ||
                      SetFilePointer(f, (LONG)(n - 20), NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER ||
                      !WriteFile(f, mac, 20, &got, NULL) || got != 20)) r = -1;
    }
    free(b);
    CloseHandle(f);
    return r;
}

/* Every <saves>\<save>\<file> but XAPI's own *.xbx: signed again (write) or counted; -1 when one failed */
static int each(const char *saves, const uint8_t from[16], const uint8_t to[16], int write)
{
    char p[3 * MAX_PATH];
    WIN32_FIND_DATAA d, f;
    int done = 0, bad = 0;
    HANDLE hd, hf;
    snprintf(p, sizeof p, "%s\\*", saves);
    if ((hd = FindFirstFileA(p, &d)) == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || d.cFileName[0] == '.') continue;
        snprintf(p, sizeof p, "%s\\%s\\*", saves, d.cFileName);
        if ((hf = FindFirstFileA(p, &f)) == INVALID_HANDLE_VALUE) continue;
        do {
            const char *dot = strrchr(f.cFileName, '.');
            int r;
            if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (dot && !_stricmp(dot, ".xbx"))) continue;
            snprintf(p, sizeof p, "%s\\%s\\%s", saves, d.cFileName, f.cFileName);
            r = resign(p, from, to, write);
            if (r > 0) done++;
            else if (r < 0) bad++;
        } while (FindNextFileA(hf, &f));
        FindClose(hf);
    } while (FindNextFileA(hd, &d));
    FindClose(hd);
    return bad ? -1 : done;
}

static int copy_tree(const char *from, const char *to)
{
    char a[3 * MAX_PATH], b[3 * MAX_PATH];
    WIN32_FIND_DATAA d;
    int ok = 1;
    HANDLE h;
    if (!CreateDirectoryA(to, NULL)) return 0;
    snprintf(a, sizeof a, "%s\\*", from);
    if ((h = FindFirstFileA(a, &d)) == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(d.cFileName, ".") || !strcmp(d.cFileName, "..")) continue;
        snprintf(a, sizeof a, "%s\\%s", from, d.cFileName);
        snprintf(b, sizeof b, "%s\\%s", to, d.cFileName);
        ok = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? copy_tree(a, b) : CopyFileA(a, b, TRUE);
    } while (ok && FindNextFileA(h, &d));
    FindClose(h);
    return ok;
}

/* titlekeys: Identity\titlekeys.bin. use 1: the game is about to run with it; 0: without it. Returns 0 when the saves
 * could not be made to fit: then the caller leaves the key out. */
int h2_saves_sign(const char *root, const char *titlekeys, int use)
{
    static const uint8_t zero[16];
    uint8_t k[288], extra;
    char saves[MAX_PATH], backup[MAX_PATH], name[80];
    const uint8_t *from, *to;
    SYSTEMTIME t;
    FILE *f = fopen(titlekeys, "rb");
    int ok = 1, n, whole = 0;
    if (f) {
        whole = fread(k, 1, sizeof k, f) == sizeof k && fread(&extra, 1, 1, f) == 0;
        fclose(f);
    }
    if (whole && memcmp(k + 16, zero, 16)) {
        from = use ? zero : k + 16;
        to = use ? k + 16 : zero;
        h2_data_path(root, SAVES, saves, sizeof saves);
        n = each(saves, from, to, 0);
        if (n) {
            h2_data_path(root, "backup", backup, sizeof backup);
            CreateDirectoryA(backup, NULL);
            GetLocalTime(&t);
            snprintf(name, sizeof name, "backup\\saves-%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour,
                     t.wMinute, t.wSecond);
            h2_data_path(root, name, backup, sizeof backup);
            if (n < 0 || !copy_tree(saves, backup)) {
                snprintf(s_said, sizeof s_said, "[SAVES] the saves could not be copied to %s: they are left as they are\n", name);
                ok = 0;
            } else {
                n = each(saves, from, to, 1);
                snprintf(s_said, sizeof s_said, "[SAVES] saves copied to %s; %s for %s console identity\n", name,
                         n < 0 ? "some could not be signed again" : "signed again", use ? "this" : "no");
            }
        }
    }
    SecureZeroMemory(k, sizeof k);
    return ok;
}

/* what h2_saves_sign did, once the log file is open */
void h2_saves_log(void)
{
    if (s_said[0]) fputs(s_said, stderr);
    s_said[0] = 0;
}
#endif
