/* The Windows calls the renderer makes, on Linux and Android (prototypes in include/vk_prelude.h). */
#define _GNU_SOURCE
#include <windows.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <wchar.h>

/* wchar_t path to UTF-8, backslashes as slashes */
static void to_utf8(const wchar_t *w, char *out, size_t n)
{
    size_t o = 0;
    for (; *w && o + 4 < n; w++) {
        uint32_t c = (uint32_t)*w;
        if (c == '\\') c = '/';
        if (c < 0x80) out[o++] = (char)c;
        else if (c < 0x800) { out[o++] = (char)(0xC0 | (c >> 6)); out[o++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) {
            out[o++] = (char)(0xE0 | (c >> 12)); out[o++] = (char)(0x80 | ((c >> 6) & 63));
            out[o++] = (char)(0x80 | (c & 63));
        } else {
            out[o++] = (char)(0xF0 | (c >> 18)); out[o++] = (char)(0x80 | ((c >> 12) & 63));
            out[o++] = (char)(0x80 | ((c >> 6) & 63)); out[o++] = (char)(0x80 | (c & 63));
        }
    }
    out[o] = 0;
}

static size_t from_utf8(const char *s, wchar_t *out, size_t n)
{
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && o + 1 < n) {
        uint32_t c = *p++;
        if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
        else if (c >= 0xE0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
        else if (c >= 0xC0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
        out[o++] = (wchar_t)c;
    }
    out[o] = 0;
    return o;
}

/* MultiByteToWideChar for 32-bit wchar_t (vk_prelude.h); the code page is taken as UTF-8. Returns the characters
 * written including the terminator, 0 when they do not fit (as Windows); n other than -1 is not used here. */
int vkw_mb2wc(unsigned cp, unsigned long flags, const char *mb, int n, wchar_t *out, int nout)
{
    size_t len;
    (void)cp; (void)flags; (void)n;
    if (!mb || !out || nout <= 0) return 0;
    len = from_utf8(mb, out, (size_t)nout);
    if (strlen(mb) && len == 0) return 0;
    return (int)len + 1;
}

HANDLE vkw_CreateFileW(const wchar_t *name, DWORD access, DWORD share, void *sa, DWORD disp, DWORD flags, HANDLE tmpl)
{
    char p[4096];
    to_utf8(name, p, sizeof p);
    return CreateFileA(p, access, share, sa, disp, flags, tmpl);
}

FILE *_wfopen(const wchar_t *path, const wchar_t *mode)
{
    char p[4096], m[16];
    to_utf8(path, p, sizeof p);
    to_utf8(mode, m, sizeof m);
    return fopen(p, m);
}

wchar_t *_wgetenv(const wchar_t *name)
{
    /* a few fixed names: each keeps its own converted copy */
    static struct { char name[64]; wchar_t value[1024]; } cache[8];
    static int n;
    char key[64];
    const char *v;
    int i;
    to_utf8(name, key, sizeof key);
    v = getenv(key);
    if (!v) return NULL;
    for (i = 0; i < n; i++) if (!strcmp(cache[i].name, key)) break;
    if (i == n) { if (n == 8) i = 7; else n++; snprintf(cache[i].name, sizeof cache[i].name, "%s", key); }
    from_utf8(v, cache[i].value, 1024);
    return cache[i].value;
}

int _snwprintf_s(wchar_t *out, size_t size, size_t count, const wchar_t *fmt, ...)
{
    va_list ap;
    int r;
    (void)count;
    va_start(ap, fmt);
    r = vswprintf(out, size, fmt, ap);
    va_end(ap);
    if (r < 0 && size) out[size - 1] = 0;
    return r;
}

DWORD GetFileAttributesW(const wchar_t *path)
{
    char p[4096];
    struct stat st;
    to_utf8(path, p, sizeof p);
    if (stat(p, &st)) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0x80;
}

BOOL CreateDirectoryW(const wchar_t *path, void *sa)
{
    char p[4096];
    (void)sa;
    to_utf8(path, p, sizeof p);
    if (mkdir(p, 0755) == 0) return TRUE;
    SetLastError(errno == EEXIST ? 183u /* ERROR_ALREADY_EXISTS */ : errno == ENOENT ? 3u /* ERROR_PATH_NOT_FOUND */ : 5u);
    return FALSE;
}

BOOL DeleteFileW(const wchar_t *path)
{
    char p[4096];
    to_utf8(path, p, sizeof p);
    return unlink(p) == 0;
}

BOOL MoveFileExW(const wchar_t *from, const wchar_t *to, DWORD flags)
{
    char a[4096], b[4096];
    (void)flags;
    to_utf8(from, a, sizeof a);
    to_utf8(to, b, sizeof b);
    return rename(a, b) == 0;
}

DWORD GetFullPathNameW(const wchar_t *path, DWORD n, wchar_t *out, wchar_t **part)
{
    char p[4096], full[4096];
    to_utf8(path, p, sizeof p);
    if (!realpath(p, full)) snprintf(full, sizeof full, "%s", p);
    if (part) *part = NULL;
    return (DWORD)from_utf8(full, out, n);
}

DWORD GetModuleFileNameW(HMODULE m, wchar_t *out, DWORD n)
{
    char p[4096];
    ssize_t k;
    (void)m;
    k = readlink("/proc/self/exe", p, sizeof p - 1);
    if (k <= 0) { if (n) out[0] = 0; return 0; }
    p[k] = 0;
    return (DWORD)from_utf8(p, out, n);
}

HMODULE GetModuleHandleA(const char *name) { (void)name; return NULL; }
HMODULE GetModuleHandleW(const wchar_t *name) { (void)name; return NULL; }
void *GetProcAddress(HMODULE m, const char *name) { (void)m; (void)name; return NULL; }

/* Reads that fail on unmapped memory rather than fault: the renderer probes guest pages with it. */
BOOL ReadProcessMemory(HANDLE p, const void *from, void *to, SIZE_T n, SIZE_T *done)
{
    struct iovec local = { to, n }, remote = { (void *)from, n };
    ssize_t r;
    (void)p;
    r = syscall(SYS_process_vm_readv, getpid(), &local, 1UL, &remote, 1UL, 0UL);
    if (done) *done = r > 0 ? (SIZE_T)r : 0;
    return r == (ssize_t)n;
}

NTSTATUS BCryptHash(void *alg, PUCHAR secret, ULONG nsecret, PUCHAR in, ULONG nin, PUCHAR out, ULONG nout)
{
    BCRYPT_HASH_HANDLE h;
    NTSTATUS s = BCryptCreateHash(alg, &h, NULL, 0, secret, nsecret, 0);
    if (s) return s;
    s = BCryptHashData(h, in, nin, 0);
    if (!s) s = BCryptFinishHash(h, out, nout, 0);
    BCryptDestroyHash(h);
    return s;
}
