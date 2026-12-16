/* texture_unpack_cli.c - halo2_texunpack <archive> <dest>: unpacks one part of the hi-res texture pack (a 7z with
 * solid LZMA2 blocks, scripts/build_texture_pack.py) into dest, for the Linux Setup (linux-game/appimage/setup.py).
 *
 * The Linux port of installer/texture_unpack.c (the Windows helper's): each block is decoded as a stream and its bytes
 * are written straight into the files they belong to, so only the decoder's dictionary is held in memory. Only what
 * build_texture_pack.py writes is accepted (LZMA2, one coder per block, plain names under one folder); each file's CRC
 * is checked as it is written. Setup checks the archive's SHA-256 before this runs, and the whole pack against its
 * pinned manifest after. A system 7-Zip is not needed (a Steam Deck has none).
 *
 * Prints "PROGRESS <bytes written> <bytes in the part>" lines (a few a second) and "ERROR <text>"; exit 0 on success.
 * LZMA SDK: third_party/lzma (public domain). */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "7z.h"
#include "7zAlloc.h"
#include "7zCrc.h"
#include "7zFile.h"
#include "Lzma2Dec.h"

#define LZMA2_ID   0x21
#define IN_BUF     (1 << 20)
#define OUT_BUF    (4 << 20)
#define NAME_MAX_U 1024

static const ISzAlloc g_alloc = { SzAlloc, SzFree };
static const ISzAlloc g_alloc_temp = { SzAllocTemp, SzFreeTemp };
static uint64_t g_done, g_total;
static struct timespec g_last;

static void progress(int force)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!force && (now.tv_sec - g_last.tv_sec) * 1000 + (now.tv_nsec - g_last.tv_nsec) / 1000000 < 250) return;
    g_last = now;
    printf("PROGRESS %llu %llu\n", (unsigned long long)g_done, (unsigned long long)g_total);
    fflush(stdout);
}

/* A name from the archive (UTF-16) made a UTF-8 path under dest; 0 if it could leave dest. */
static int safe_path(const UInt16 *name, const char *dest, char *out, size_t cap)
{
    char rel[NAME_MAX_U * 3 + 1];
    size_t i, n = 0;
    const char *seg;
    for (i = 0; name[i]; i++) {
        unsigned c = name[i];
        if (n + 4 >= sizeof rel) return 0;
        if (c == '\\') c = '/';
        if (c < 32 || c == ':') return 0;
        if (c < 0x80) rel[n++] = (char)c;
        else if (c < 0x800) { rel[n++] = (char)(0xC0 | (c >> 6)); rel[n++] = (char)(0x80 | (c & 63)); }
        else { rel[n++] = (char)(0xE0 | (c >> 12)); rel[n++] = (char)(0x80 | ((c >> 6) & 63)); rel[n++] = (char)(0x80 | (c & 63)); }
    }
    rel[n] = 0;
    if (!n || rel[0] == '/') return 0;
    for (seg = rel; seg; seg = strchr(seg, '/') ? strchr(seg, '/') + 1 : NULL)
        if (seg[0] == '.' && (seg[1] == '.' || seg[1] == '/' || !seg[1])) return 0;
    return snprintf(out, cap, "%s/%s", dest, rel) < (int)cap;
}

static void make_parents(char *path)
{
    char *p;
    for (p = strchr(path + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        mkdir(path, 0755);
        *p = '/';
    }
}

typedef struct {
    const CSzArEx *db;
    const char *dest;
    UInt32 file, end;       /* the block's files: [file, end) */
    int fd;
    UInt64 left;
    UInt32 crc;
    const char **err;
} Writer;

/* Open the next file of the block that has bytes; directories and empty files on the way are made. */
static int next_file(Writer *w)
{
    while (w->file < w->end) {
        UInt16 name[NAME_MAX_U];
        char path[NAME_MAX_U * 4];
        UInt32 i = w->file;
        if (SzArEx_GetFileNameUtf16(w->db, i, NULL) > NAME_MAX_U) { *w->err = "A file name in the texture pack is too long."; return 0; }
        SzArEx_GetFileNameUtf16(w->db, i, name);
        if (!safe_path(name, w->dest, path, sizeof path)) { *w->err = "The texture pack holds an unsafe file name."; return 0; }
        make_parents(path);
        if (SzArEx_IsDir(w->db, i)) { mkdir(path, 0755); w->file++; continue; }
        w->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (w->fd < 0) { *w->err = "A texture file could not be written."; return 0; }
        w->left = SzArEx_GetFileSize(w->db, i);
        w->crc = CRC_INIT_VAL;
        if (w->left) return 1;
        close(w->fd);
        w->fd = -1;
        w->file++;
    }
    return 1;
}

static int close_file(Writer *w)
{
    UInt32 i = w->file;
    int bad = close(w->fd) != 0;
    w->fd = -1;
    if (bad) { *w->err = "A texture file could not be written (is the drive full?)."; return 0; }
    if (SzBitWithVals_Check(&w->db->CRCs, i) && CRC_GET_DIGEST(w->crc) != w->db->CRCs.Vals[i]) {
        *w->err = "A texture file failed its check while unpacking.";
        return 0;
    }
    w->file++;
    return 1;
}

static int write_bytes(Writer *w, const Byte *p, size_t n)
{
    while (n) {
        size_t k;
        if (w->fd < 0) {
            if (!next_file(w)) return 0;
            if (w->fd < 0) { *w->err = "The texture pack holds more data than its files."; return 0; }
        }
        k = (size_t)(w->left < n ? w->left : n);
        {
            size_t put = 0;
            while (put < k) {
                ssize_t r = write(w->fd, p + put, k - put);
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) { *w->err = "A texture file could not be written (is the drive full?)."; return 0; }
                put += (size_t)r;
            }
        }
        w->crc = CrcUpdate(w->crc, p, k);
        w->left -= k;
        p += k;
        n -= k;
        g_done += k;
        progress(0);
        if (!w->left && !close_file(w)) return 0;
    }
    return 1;
}

/* One block: its pack stream decoded as it is read. */
static int unpack_folder(const CSzArEx *db, UInt32 f, int arc, const char *dest, const char **err, Byte *inbuf,
                         Byte *outbuf)
{
    const CSzAr *p = &db->db;
    const Byte *data = p->CodersData + p->FoCodersOffsets[f];
    CSzData sd;
    CSzFolder folder;
    CLzma2Dec dec;
    Writer w;
    UInt64 pack_left, unpack_left, at;
    SizeT in_pos = 0, in_len = 0;
    int ok = 0, finished = 0;

    sd.Data = data;
    sd.Size = p->FoCodersOffsets[f + 1] - p->FoCodersOffsets[f];
    if (SzGetNextFolderItem(&folder, &sd) != SZ_OK || folder.NumCoders != 1 || folder.NumPackStreams != 1
        || folder.Coders[0].MethodID != LZMA2_ID || folder.Coders[0].PropsSize != 1) {
        *err = "The texture pack uses a compression this program does not read.";
        return 0;
    }
    memset(&w, 0, sizeof w);
    w.db = db;
    w.dest = dest;
    w.file = db->FolderToFile[f];
    w.end = db->FolderToFile[f + 1];
    w.fd = -1;
    w.err = err;

    at = db->dataPos + p->PackPositions[p->FoStartPackStreamIndex[f]];
    pack_left = p->PackPositions[p->FoStartPackStreamIndex[f] + 1] - p->PackPositions[p->FoStartPackStreamIndex[f]];
    unpack_left = SzAr_GetFolderUnpackSize(p, f);
    if (lseek(arc, (off_t)at, SEEK_SET) < 0) { *err = "The texture archive could not be read."; return 0; }

    Lzma2Dec_Construct(&dec);
    if (Lzma2Dec_Allocate(&dec, data[folder.Coders[0].PropsOffset], &g_alloc) != SZ_OK) {
        *err = "Not enough memory to unpack the texture pack.";
        return 0;
    }
    Lzma2Dec_Init(&dec);
    while (!finished) {
        SizeT out_len = OUT_BUF, used;
        ELzmaStatus st;
        if (in_pos == in_len && pack_left) {
            size_t want = (size_t)(pack_left < IN_BUF ? pack_left : IN_BUF);
            ssize_t got = read(arc, inbuf, want);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) { *err = "The texture archive could not be read."; goto out; }
            pack_left -= (UInt64)got;
            in_pos = 0;
            in_len = (SizeT)got;
        }
        if ((UInt64)out_len > unpack_left) out_len = (SizeT)unpack_left;
        used = in_len - in_pos;
        if (Lzma2Dec_DecodeToBuf(&dec, outbuf, &out_len, inbuf + in_pos, &used, LZMA_FINISH_ANY, &st) != SZ_OK) {
            *err = "The texture archive is damaged.";
            goto out;
        }
        in_pos += used;
        if (out_len && !write_bytes(&w, outbuf, out_len)) goto out;
        unpack_left -= out_len;
        if (!unpack_left) finished = 1;
        else if (!out_len && !used && in_pos == in_len && !pack_left) { *err = "The texture archive is cut short."; goto out; }
    }
    if (w.fd >= 0 || !next_file(&w) || w.file != w.end) {     /* trailing empty files and folders */
        if (!*err) *err = "The texture archive is cut short.";
        goto out;
    }
    ok = 1;
out:
    if (w.fd >= 0) close(w.fd);
    Lzma2Dec_Free(&dec, &g_alloc);
    return ok;
}

int main(int argc, char **argv)
{
    CFileInStream in;
    CLookToRead2 look;
    CSzArEx db;
    int arc = -1, ok = 0;
    Byte *inbuf = NULL, *outbuf = NULL;
    UInt32 f, i;
    const char *err = NULL, *archive, *dest;

    if (argc != 3) {
        fprintf(stderr, "usage: halo2_texunpack <texture-NN.bin> <dest folder>\n");
        return 2;
    }
    archive = argv[1];
    dest = argv[2];
    mkdir(dest, 0755);
    CrcGenerateTable();
    if (InFile_Open(&in.file, archive)) { printf("ERROR The texture archive could not be opened.\n"); return 1; }
    FileInStream_CreateVTable(&in);
    LookToRead2_CreateVTable(&look, False);
    look.buf = (Byte *)ISzAlloc_Alloc(&g_alloc, 1 << 18);
    look.bufSize = 1 << 18;
    look.realStream = &in.vt;
    LookToRead2_INIT(&look);
    SzArEx_Init(&db);
    if (!look.buf || SzArEx_Open(&db, &look.vt, &g_alloc, &g_alloc_temp) != SZ_OK) {
        err = "The texture archive is damaged.";
        goto out;
    }
    for (i = 0; i < db.NumFiles; i++) g_total += SzArEx_GetFileSize(&db, i);
    progress(1);
    arc = open(archive, O_RDONLY);
    inbuf = (Byte *)malloc(IN_BUF);
    outbuf = (Byte *)malloc(OUT_BUF);
    if (arc < 0 || !inbuf || !outbuf) { err = "The texture archive could not be read."; goto out; }
    for (f = 0; f < db.db.NumFolders; f++)
        if (!unpack_folder(&db, f, arc, dest, &err, inbuf, outbuf)) goto out;
    for (i = 0; i < db.NumFiles; i++) {                /* files outside every block: folders and empty files */
        if (db.FileToFolder[i] == (UInt32)-1) {
            UInt16 name[NAME_MAX_U];
            char path[NAME_MAX_U * 4];
            if (SzArEx_GetFileNameUtf16(&db, i, NULL) > NAME_MAX_U) continue;
            SzArEx_GetFileNameUtf16(&db, i, name);
            if (!safe_path(name, dest, path, sizeof path)) { err = "The texture pack holds an unsafe file name."; goto out; }
            make_parents(path);
            if (SzArEx_IsDir(&db, i)) mkdir(path, 0755);
            else { int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd >= 0) close(fd); }
        }
    }
    ok = 1;
    progress(1);
out:
    if (arc >= 0) close(arc);
    free(inbuf);
    free(outbuf);
    SzArEx_Free(&db, &g_alloc);
    ISzAlloc_Free(&g_alloc, look.buf);
    File_Close(&in.file);
    if (!ok) printf("ERROR %s\n", err ? err : "The texture pack could not be unpacked.");
    return ok ? 0 : 1;
}
