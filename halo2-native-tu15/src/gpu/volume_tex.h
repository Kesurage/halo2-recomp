/* volume_tex.h: 3D (volume) textures as a stack of slices (GitHub issue #52).
 *
 * Halo 2 has two that matter: rasterizer\distance_attenuation (32 x 32 x 32 AY8), which every light it draws on the
 * world and on models is multiplied by (muzzle flashes, plasma bolts, explosions), and rasterizer\plasma_shield_noise
 * (A8Y8), the energy shields. Read as a 2D texture a stage gave the first slice alone: the attenuation's is black, so
 * those lights drew nothing. The renderers make a w x (h * d) 2D texture of the slices, one under the other, and the
 * pixel shader (rc_hlsl.c, stage mode 2 with tex_cube == GPU_TEX_VOLUME) blends the eight texels around the point.
 * Level 0 only. */
#ifndef GPU_VOLUME_TEX_H
#define GPU_VOLUME_TEX_H

#include <stddef.h>
#include <stdint.h>

#define GPU_TEX_VOLUME 2        /* GpuRcKey.tex_cube: 1 is a cube map */

/* SET_TEXTURE_FORMAT: bits 4-7 the dimensions, 28-31 log2 of the depth */
static int gpu_volume_depth(uint32_t format)
{
    return ((format >> 4) & 15u) == 3u && (format >> 28) <= 9u ? 1 << (format >> 28) : 0;
}

/* bytes a texel in the (swizzled) formats that are read here, 0 for others */
static unsigned gpu_volume_bpp(uint32_t color)
{
    switch (color) {
    case 0x00: case 0x01: case 0x19: return 1;      /* Y8, AY8, A8 */
    case 0x1A: return 2;                            /* A8Y8 */
    case 0x06: case 0x07: return 4;                 /* A8R8G8B8, X8R8G8B8 */
    }
    return 0;
}

/* swizzled level 0 at src -> w x (h * d) texels, bytes R G B A */
static void gpu_volume_decode(uint32_t color, uint32_t w, uint32_t h, uint32_t d, const uint8_t *src, uint8_t *rgba)
{
    uint32_t mx = 0, my = 0, mz = 0, bit = 1, i, x, y, z, ox, oy, oz;
    unsigned bpp = gpu_volume_bpp(color);
    for (i = 1; i < w || i < h || i < d; i <<= 1) {     /* the address bits, x y z x y z.. while an axis has any left */
        if (i < w) { mx |= bit; bit <<= 1; }
        if (i < h) { my |= bit; bit <<= 1; }
        if (i < d) { mz |= bit; bit <<= 1; }
    }
    for (z = 0, oz = 0; z < d; z++, oz = (oz - mz) & mz)
        for (y = 0, oy = 0; y < h; y++, oy = (oy - my) & my)
            for (x = 0, ox = 0; x < w; x++, ox = (ox - mx) & mx, rgba += 4) {
                const uint8_t *p = src + (size_t)(ox | oy | oz) * bpp;
                switch (color) {
                case 0x00: rgba[0] = rgba[1] = rgba[2] = p[0]; rgba[3] = 255; break;
                case 0x01: rgba[0] = rgba[1] = rgba[2] = rgba[3] = p[0]; break;
                case 0x19: rgba[0] = rgba[1] = rgba[2] = 255; rgba[3] = p[0]; break;
                case 0x1A: rgba[0] = rgba[1] = rgba[2] = p[0]; rgba[3] = p[1]; break;
                default:   rgba[0] = p[2]; rgba[1] = p[1]; rgba[2] = p[0]; rgba[3] = color == 0x06 ? p[3] : 255; break;
                }
            }
}

/* the shader's texinfo.w: which axes repeat (SET_TEXTURE_ADDRESS U bits 0-3, V 8-11, P 16-19; 1 wrap, 2 mirror) */
static float gpu_volume_wrap(uint32_t address)
{
    unsigned u = address & 15u, v = (address >> 8) & 15u, p = (address >> 16) & 15u;
    return (float)((u == 1 || u == 2) + 2 * (v == 1 || v == 2) + 4 * (p == 1 || p == 2));
}

#endif
