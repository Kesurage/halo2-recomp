/* h2_content.c: downloaded content (the map packs) signed for the hard-drive key the game runs with.
 *
 * Each package in <data>\TDATA\4d530064\$c\<offering id>\ has a ContentMeta.xbx whose first 20 bytes are
 * HMAC-SHA1(HMAC-SHA1(hard-drive key, title id), header from +0x14), and XAPI drops a package whose digest does not
 * match. The key is the player's console's when a console identity is given, else 16 zero bytes (kernel_bridge.c,
 * XboxHDKey). Packs installed from the Map Pack disc (halo2_mappack) are signed for zero bytes, and packs downloaded
 * from Insignia for the identity's key, so adding or removing an identity would hide them. At every start, before the
 * game runs, a ContentMeta.xbx that does not match the current key is signed again for it. Nothing else in the file
 * changes, and a package already right is not written. Uplift and District made by an older version are updated first (vista_update). */
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"
#include "h2_layout.h"

int xbox_ConsoleHdKey(uint8_t out[16]);

static int hmac_sha1(const uint8_t *key, ULONG kn, const uint8_t *d, ULONG n, uint8_t out[20])
{
    BCRYPT_ALG_HANDLE a;
    BCRYPT_HASH_HANDLE h;
    int ok = 0;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA1_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)) return 0;
    if (!BCryptCreateHash(a, &h, NULL, 0, (PUCHAR)key, kn, 0)) {
        ok = !BCryptHashData(h, (PUCHAR)d, n, 0) && !BCryptFinishHash(h, out, 20, 0);
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}

/* 1 signed again, 0 already right, -1 not a content header or not writable */
static int resign(const char *path, const uint8_t hdkey[16])
{
    uint8_t b[8192], key[20], dig[20];
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD n = 0, w;
    uint32_t hdr, tid;
    int r = -1;
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (ReadFile(f, b, sizeof b, &n, NULL) && n >= 0x28 && !memcmp(b + 20, "XCSF", 4)) {
        memcpy(&hdr, b + 0x18, 4);
        memcpy(&tid, b + 0x24, 4);
        if (hdr > 0x14 && hdr <= n && hmac_sha1(hdkey, 16, (uint8_t *)&tid, 4, key) &&
            hmac_sha1(key, 20, b + 0x14, hdr - 0x14, dig)) {
            if (!memcmp(dig, b, 20)) r = 0;
            else {
                LARGE_INTEGER z;
                z.QuadPart = 0;
                r = SetFilePointerEx(f, z, NULL, FILE_BEGIN) && WriteFile(f, dig, 20, &w, NULL) && w == 20 ? 1 : -1;
            }
        }
    }
    CloseHandle(f);
    return r;
}

/* ---- Uplift and District made by an older version ----
 * Two mistakes of the Vista map converter are put right here at the first start, so every install, however it was
 * updated, ends with the same bytes the converter writes now (the players' games compare the map's checksum):
 *  - both maps: the object types a network game names by number (the scenario's Simulation Definition Table) were not in
 *    id order. The host looks types up with a binary search, sent the ones it missed as "none", and no other machine
 *    could join the match ("Connection lost" after 2:30 of "Setting up game").
 *  - District of 1.2.4: the lightmap palettes were 16 bytes past a 64-byte boundary, which stops a real Xbox with a GPU
 *    error (issue #55). The block that starts with them moves up 0x30 bytes and the addresses into it follow.
 * A map is known by its SHA-1 before and after, and is replaced only once the new file is whole; any other file is left
 * alone. Then the map list entry and the package's hashes are made the new files'. */
#define DIST_FROM 0x4401950u        /* the palettes' place in the file: address 0x80328750 */
#define DIST_END  0x440EB2Cu        /* the moved block's old end; 0x30 zero bytes follow it */
#define DIST_REFS 0x44018F4u        /* the first address into the block */
#define DIST_ADDR 0x80328750u
#define LVL_ENTRY 0x2D400u          /* patch_v3.lvl: 8 bytes, then one entry for each map */
#define LVL_SIZE  (8 + 2 * LVL_ENTRY)
#define META_SHA  0x2ECu            /* ContentMeta.xbx: the SHA-1 of needle.map, street_sweeper.map, patch_v3.lvl */
#define MAP_VERSION 2u              /* the converter's (halo2_vista.cpp), the last 4 bytes of the map */
typedef struct {
    const char *file;
    uint32_t size, table, count;    /* the simulation table: its place in the file, its entries */
    uint32_t sum;                   /* the new file's checksum, at 0x2D0 */
    uint8_t was[2][20], now[20];    /* 1.2.4's file, the one between (District with its palettes moved), the new one */
} VistaMap;
static const VistaMap VISTA_MAPS[2] = {
    { "needle.map", 59239424u, 0x34177BCu, 353, 0xAD855DD5u,
      { { 0xf6,0xe9,0x81,0xe7,0x3a,0x3e,0x02,0xa6,0xe1,0x28,
          0x64,0xc3,0xfd,0xa6,0xdc,0x76,0x32,0x33,0xd9,0x9c },
        { 0xf6,0xe9,0x81,0xe7,0x3a,0x3e,0x02,0xa6,0xe1,0x28,
          0x64,0xc3,0xfd,0xa6,0xdc,0x76,0x32,0x33,0xd9,0x9c } },
      { 0x94,0x2e,0xdd,0x3a,0x8d,0x01,0x81,0xfd,0x5b,0xf6,
        0x94,0xd5,0xd2,0x24,0x5c,0xc5,0x97,0xfe,0xef,0xb8 } },
    { "street_sweeper.map", 76284416u, 0x443150Cu, 358, 0x4FF02D08u,
      { { 0x77,0x8f,0xc4,0x88,0xec,0x6e,0xa8,0x0e,0x54,0x3d,
          0x03,0x2e,0x48,0x3f,0xd4,0x6a,0xef,0x97,0x23,0xd1 },
        { 0x86,0x8e,0xad,0x7b,0x33,0x23,0x67,0x18,0xe0,0x68,
          0xff,0xc4,0x19,0x27,0xee,0xe3,0xfd,0x5a,0x05,0x53 } },
      { 0xde,0xf6,0xba,0x79,0xde,0x03,0xce,0x1d,0x81,0x58,
        0x16,0xd6,0xc3,0x4f,0x46,0xe7,0x3b,0xc3,0x18,0x01 } },
};

static int sha1(const uint8_t *d, ULONG n, uint8_t out[20])
{
    BCRYPT_ALG_HANDLE a;
    BCRYPT_HASH_HANDLE h;
    int ok = 0;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA1_ALGORITHM, NULL, 0)) return 0;
    if (!BCryptCreateHash(a, &h, NULL, 0, NULL, 0, 0)) {
        ok = !BCryptHashData(h, (PUCHAR)d, n, 0) && !BCryptFinishHash(h, out, 20, 0);
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}

static int read_at(HANDLE f, uint32_t at, void *p, DWORD n)
{
    LARGE_INTEGER z;
    DWORD got = 0;
    z.QuadPart = at;
    return SetFilePointerEx(f, z, NULL, FILE_BEGIN) && ReadFile(f, p, n, &got, NULL) && got == n;
}

static int write_whole(const char *path, const void *b, DWORD n)
{
    char part[MAX_PATH + 16];
    DWORD w = 0;
    int ok;
    HANDLE o;
    snprintf(part, sizeof part, "%s.%lu.part", path, (unsigned long)GetCurrentProcessId());
    o = CreateFileA(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (o == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(o, b, n, &w, NULL) && w == n;
    ok = CloseHandle(o) && ok;
    if (ok && MoveFileExA(part, path, MOVEFILE_REPLACE_EXISTING)) return 1;
    DeleteFileA(part);
    return 0;
}

static int by_id(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

/* a map file: 1 is the new one (now or already), 0 another file, -1 could not be read or replaced */
static int vista_map(const char *path, const VistaMap *m)
{
    uint8_t *b, dig[20];
    uint32_t i, v;
    int r = -1, first;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (GetFileSize(f, NULL) != m->size) {
        CloseHandle(f);
        return 0;
    }
    b = (uint8_t *)malloc(m->size);
    if (!b || !read_at(f, 0, b, m->size) || !sha1(b, m->size, dig)) {
        CloseHandle(f);
        free(b);
        return -1;
    }
    CloseHandle(f);
    first = !memcmp(dig, m->was[0], 20);
    if (!memcmp(dig, m->now, 20)) r = 1;
    else if (!first && memcmp(dig, m->was[1], 20)) r = 0;
    else {
        if (first && memcmp(m->was[0], m->was[1], 20)) {        /* District of 1.2.4: the palettes */
            memmove(b + DIST_FROM + 0x30, b + DIST_FROM, DIST_END - DIST_FROM);
            memset(b + DIST_FROM, 0, 0x30);
            for (i = DIST_REFS; i < DIST_END + 0x30; i += 4) {
                memcpy(&v, b + i, 4);
                if (v >= DIST_ADDR && v < DIST_ADDR + (DIST_END - DIST_FROM)) {
                    v += 0x30;
                    memcpy(b + i, &v, 4);
                }
            }
        }
        qsort(b + m->table, m->count, 4, by_id);
        v = MAP_VERSION;
        memcpy(b + m->size - 4, &v, 4);
        memcpy(b + 0x2D0, &m->sum, 4);
        if (sha1(b, m->size, dig) && !memcmp(dig, m->now, 20) && write_whole(path, b, m->size)) r = 1;
    }
    free(b);
    return r;
}

static uint32_t crc32_raw(const uint8_t *p, uint32_t n)     /* starts at FFFFFFFF, no final xor (the map list's) */
{
    uint32_t c = 0xFFFFFFFFu;
    int k;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return c;
}

/* a small file read whole into b (at most n bytes); its size, 0 if it could not be read */
static DWORD read_whole(const char *path, void *b, DWORD n)
{
    DWORD sz = 0;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    sz = GetFileSize(f, NULL);
    if (sz > n || !read_at(f, 0, b, sz)) sz = 0;
    CloseHandle(f);
    return sz;
}

/* the package with Uplift and District. The header is the last file written, and it names the maps by their SHA-1: an
 * update cut short goes on at the next start, and the usual start only reads the header. resign() signs it after. */
static void vista_update(const char *pkg, const char *meta)
{
    char p[MAX_PATH];
    uint8_t h[4096], *lvl;
    uint32_t at, n, v;
    DWORD hn = read_whole(meta, h, sizeof h);
    int i, r, old = 0, ok = 1;
    if (hn < META_SHA + 60) return;
    for (i = 0; i < 2; i++) {
        const VistaMap *m = &VISTA_MAPS[i];
        const uint8_t *s = h + META_SHA + 20 * i;
        if (!memcmp(s, m->now, 20)) continue;
        if (memcmp(s, m->was[0], 20) && memcmp(s, m->was[1], 20)) return;   /* made from another disc: left alone */
        old = 1;
    }
    if (!old) return;
    for (i = 0; ok && i < 2; i++) {
        snprintf(p, sizeof p, "%s\\%s", pkg, VISTA_MAPS[i].file);
        r = vista_map(p, &VISTA_MAPS[i]);
        ok = r == 1;
    }
    lvl = (uint8_t *)malloc(LVL_SIZE);
    snprintf(p, sizeof p, "%s\\patch_v3.lvl", pkg);
    ok = ok && lvl && read_whole(p, lvl, LVL_SIZE) == LVL_SIZE;
    if (ok) {
        for (i = 0; i < 2; i++) {
            uint8_t *e = lvl + 8 + i * LVL_ENTRY;
            memcpy(e + 0x10C, &VISTA_MAPS[i].sum, 4);
            memset(e + 4, 0, 4);
            v = crc32_raw(e, LVL_ENTRY);
            memcpy(e + 4, &v, 4);
            memcpy(h + META_SHA + 20 * i, VISTA_MAPS[i].now, 20);
        }
        memcpy(&at, h + 0x50, 4);                                           /* the section that holds the hashes */
        memcpy(&n, h + 0x54, 4);
        ok = at <= hn && n <= hn - at && at <= META_SHA && META_SHA + 60 <= at + n && sha1(lvl, LVL_SIZE, h + META_SHA + 40) &&
             sha1(h + at, n, h + 0x58) && write_whole(p, lvl, LVL_SIZE) && write_whole(meta, h, hn);
    }
    free(lvl);
    fprintf(stderr, ok ? "[CONTENT] Uplift and District updated to the current version of the maps\n"
                       : "[CONTENT] Uplift and District are an older version and could not be updated: other players cannot join a "
                         "match on them\n");
}

void halo2_content_sign(void)
{
    uint8_t hdkey[16];
    char root[MAX_PATH], dir[MAX_PATH], pat[MAX_PATH], meta[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int fixed = 0, bad = 0, n = 0;
    memset(hdkey, 0, sizeof hdkey);
    xbox_ConsoleHdKey(hdkey);
    halo2_install_root(root, sizeof root);
    h2_data_path(root, "TDATA\\4d530064\\$c", dir, sizeof dir);
    snprintf(pat, sizeof pat, "%s\\*", dir);
    if ((h = FindFirstFileA(pat, &fd)) == INVALID_HANDLE_VALUE) return;
    do {
        int r;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        snprintf(meta, sizeof meta, "%s\\%s\\ContentMeta.xbx", dir, fd.cFileName);
        if (GetFileAttributesA(meta) == INVALID_FILE_ATTRIBUTES) {
            /* Linux names are case-sensitive and the Map Pack disc writes contentmeta.xbx: the game finds it either
             * way (the kernel matches names without case), so this must too, or the server never re-signs the
             * packages and the game ignores them (Unraid, 2026-12-08) */
            snprintf(meta, sizeof meta, "%s\\%s\\contentmeta.xbx", dir, fd.cFileName);
            if (GetFileAttributesA(meta) == INVALID_FILE_ATTRIBUTES) continue;
        }
        n++;
        if (!strcmp(fd.cFileName, "4d530064000000a0")) {
            snprintf(pat, sizeof pat, "%s\\%s", dir, fd.cFileName);
            vista_update(pat, meta);
        }
        r = resign(meta, hdkey);
        if (r > 0) fixed++;
        else if (r < 0) bad++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    SecureZeroMemory(hdkey, sizeof hdkey);
    fprintf(stderr, "[CONTENT] %d downloaded content package(s); %d signed again for this hard-drive key%s\n",
            n, fixed, bad ? "; some could not be read or written" : "");
}
