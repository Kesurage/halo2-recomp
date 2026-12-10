/*
 * The headless presenter of the Vulkan build: the renderer hands it each finished frame (a texture,
 * as the PC build hands one to its window), and it saves every Nth frame as a PNG.
 *
 *   H2_FRAME_DIR=<dir>     where frames go (none: frames are dropped)
 *   H2_FRAME_EVERY=<n>     every nth frame (default 30, about one a second)
 *
 * Also the few game-side calls the renderer makes that the server does not link.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "d3d11.h"
#include "../../settings.h"

static uint64_t s_frame_id, s_frames;
static const char *s_dir;
static unsigned s_every = 30;
static ID3D11Texture2D *s_staging;
static uint32_t s_sw, s_sh;

void vkd_present_init(void)
{
    s_dir = getenv("H2_FRAME_DIR");
    if (s_dir && !*s_dir) s_dir = NULL;
    if (getenv("H2_FRAME_EVERY")) s_every = (unsigned)atoi(getenv("H2_FRAME_EVERY"));
    if (!s_every) s_every = 1;
    if (s_dir) {
        mkdir(s_dir, 0755);
        fprintf(stderr, "[VKD] saving every %u%s frame to %s\n", s_every, s_every == 1 ? "st" : "th", s_dir);
    }
}

/* ---- a PNG with stored (uncompressed) deflate blocks: no zlib needed ---- */
static uint32_t s_crc[256];
static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    size_t i;
    if (!s_crc[1]) {
        uint32_t k, b, v;
        for (k = 0; k < 256; k++) { v = k; for (b = 0; b < 8; b++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; s_crc[k] = v; }
    }
    for (i = 0; i < n; i++) c = s_crc[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    uint32_t c;
    be32(h, n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    c = crc(0xFFFFFFFFu, (const uint8_t *)type, 4);
    c = crc(c, data, n) ^ 0xFFFFFFFFu;
    be32(h, c);
    fwrite(h, 1, 4, f);
}

static int write_png(const char *path, const uint8_t *bgra, uint32_t pitch, uint32_t w, uint32_t h)
{
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    uint8_t ihdr[13];
    size_t raw_n = (size_t)(w * 3 + 1) * h, blocks = (raw_n + 65534) / 65535, z_n = 2 + raw_n + blocks * 5 + 4;
    uint8_t *raw = (uint8_t *)malloc(raw_n), *z = (uint8_t *)malloc(z_n), *o;
    uint32_t a = 1, b = 0, x, y;
    size_t i, left;
    FILE *f;
    if (!raw || !z) { free(raw); free(z); return 0; }
    for (y = 0; y < h; y++) {
        uint8_t *r = raw + (size_t)y * (w * 3 + 1);
        const uint8_t *s = bgra + (size_t)y * pitch;
        r[0] = 0;
        for (x = 0; x < w; x++) { r[1 + x * 3] = s[x * 4 + 2]; r[2 + x * 3] = s[x * 4 + 1]; r[3 + x * 3] = s[x * 4]; }
    }
    o = z;
    *o++ = 0x78; *o++ = 0x01;
    for (i = 0, left = raw_n; left; ) {
        uint16_t n = (uint16_t)(left > 65535 ? 65535 : left);
        *o++ = left == n ? 1 : 0;
        *o++ = (uint8_t)n; *o++ = (uint8_t)(n >> 8);
        *o++ = (uint8_t)~n; *o++ = (uint8_t)(~n >> 8);
        memcpy(o, raw + i, n);
        o += n; i += n; left -= n;
    }
    for (i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    be32(o, (b << 16) | a);
    o += 4;
    f = fopen(path, "wb");
    if (f) {
        be32(ihdr, w); be32(ihdr + 4, h);
        ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
        fwrite(sig, 1, 8, f);
        chunk(f, "IHDR", ihdr, 13);
        chunk(f, "IDAT", z, (uint32_t)(o - z));
        chunk(f, "IEND", NULL, 0);
        fclose(f);
    }
    free(raw);
    free(z);
    return f != NULL;
}

/* ---- the presenter calls (video/gpu_present.h) ---- */
int gpu_present_shared_ready(uint32_t width, uint32_t height) { (void)width; (void)height; return 1; }
int gpu_present_output_size(uint32_t *width, uint32_t *height) { (void)width; (void)height; return 1; }
uint64_t xbox_FramebufferWindowNextFrameId(void) { return s_frame_id + 1; }

int gpu_present_submit_shared(HANDLE handle, uint32_t width, uint32_t height, uint64_t frame_id)
{
    ID3D11Texture2D *tex = (ID3D11Texture2D *)handle;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    char path[1024];
    extern void vkd_stats_frame(void);
    s_frame_id = frame_id;
    s_frames++;
    vkd_stats_frame();
    if (!s_dir || (s_frames % s_every) != 0 || !tex) return 1;
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx)))
        return 1;
    if (!s_staging || s_sw != width || s_sh != height) {
        D3D11_TEXTURE2D_DESC d;
        if (s_staging) ID3D11Texture2D_Release(s_staging);
        s_staging = NULL;
        ID3D11Texture2D_GetDesc(tex, &d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.MiscFlags = 0;
        d.MipLevels = 1;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &s_staging))) s_staging = NULL;
        s_sw = width;
        s_sh = height;
    }
    if (s_staging) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)s_staging, (ID3D11Resource *)tex);
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)s_staging, 0, D3D11_MAP_READ, 0, &m))) {
            snprintf(path, sizeof path, "%s/frame_%06llu.png", s_dir, (unsigned long long)s_frames);
            write_png(path, (const uint8_t *)m.pData, m.RowPitch, width, height);
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)s_staging, 0);
        }
    }
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    return 1;
}

/* ---- game-side calls the server does not link ---- */
void halo2_settings_copy(Halo2Settings *s) { memset(s, 0, sizeof *s); }
int halo2_settings_apply(const Halo2Settings *s, int save) { (void)s; (void)save; return 0; }
void halo2_settings_pump(void) {}
unsigned halo2_play_updates(void) { return 0; }
