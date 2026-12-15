/*
 * The renderer's helpers in the Vulkan build (vk_render.h): the GPU halves of render_scale.c (scaled
 * blits and the byte-exact relayout), texture_sampler.c (NV2A sampler state), texture_decode.c (guest
 * texels to an image), and stand-ins for fxaa.c, smaa.c and tex_pack.c. Built on vk_core directly.
 * The device-independent halves stay in the shared files (compiled with VKR_NO_D3D).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_core.h"
#include "vk_render.h"
#include "render_scale.h"
#include "texture_decode.h"
#include "d3d/d3d8_swizzle.h"

/* ======================================================================== */
/* render_scale: full-screen blits between surfaces                         */
/* ======================================================================== */

/* The same HLSL as render_scale.c (glslang compiles it for Vulkan). vk_core flips the viewport, so the
 * D3D clip-space triangle and SV_Position (y down from the top) mean the same as on the PC. */
static const char s_blit_hlsl[] =
    "cbuffer B : register(b0) { float4 srcsz; float4 dstsz; };\n"
    "Texture2D t0 : register(t0);\n"
    "SamplerState sl : register(s0); SamplerState sp : register(s1);\n"
    "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs_full(uint id : SV_VertexID) {\n"
    "  V o; float2 uv = float2((id << 1) & 2, id & 2);\n"
    "  o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);\n"
    "  o.uv = uv; return o; }\n"
    "float4 tap(float2 uv) { return t0.SampleLevel(sl, uv, 0); }\n"
    "float4 ps_bilinear(V i) : SV_Target { return tap(i.uv); }\n"
    "float4 ps_box(V i) : SV_Target {\n"
    "  float2 f = srcsz.xy * dstsz.zw;\n"
    "  int nx = clamp((int)ceil(f.x / 2), 1, 4);\n"
    "  int ny = clamp((int)ceil(f.y / 2), 1, 4);\n"
    "  float2 o = i.uv - 0.5 * dstsz.zw;\n"
    "  float2 st = dstsz.zw / float2(nx, ny); float4 c = 0;\n"
    "  for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++)\n"
    "    c += tap(o + (float2(x, y) + 0.5) * st);\n"
    "  return c / (nx * ny); }\n"
    "float4 ps_catmull(V i) : SV_Target {\n"
    "  float2 p = i.uv * srcsz.xy;\n"
    "  float2 t1 = floor(p - 0.5) + 0.5; float2 f = p - t1;\n"
    "  float2 w0 = f * (-0.5 + f * (1 - 0.5 * f));\n"
    "  float2 w1 = 1 + f * f * (-2.5 + 1.5 * f);\n"
    "  float2 w2 = f * (0.5 + f * (2 - 1.5 * f));\n"
    "  float2 w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  float2 w12 = w1 + w2;\n"
    "  float2 t12 = (t1 + w2 / w12) * srcsz.zw;\n"
    "  float2 t0 = (t1 - 1) * srcsz.zw;\n"
    "  float2 t3 = (t1 + 2) * srcsz.zw;\n"
#ifdef H2_LINUX_GAME
    /* the Linux game: 5 taps, the four corners (weights under 1.6%) left out and the rest renormalised -- the
     * 1080p upscale cost a Radeon HD 8600M 1.3 ms a frame with 9 (2026-12-14) */
    "  float4 r = tap(float2(t12.x, t0.y)) * w12.x * w0.y\n"
    "    + tap(float2(t0.x, t12.y)) * w0.x * w12.y\n"
    "    + tap(float2(t12.x, t12.y)) * w12.x * w12.y\n"
    "    + tap(float2(t3.x, t12.y)) * w3.x * w12.y\n"
    "    + tap(float2(t12.x, t3.y)) * w12.x * w3.y;\n"
    "  r /= w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;\n"
#else
    "  float4 r = tap(float2(t0.x, t0.y)) * w0.x * w0.y\n"
    "    + tap(float2(t12.x, t0.y)) * w12.x * w0.y\n"
    "    + tap(float2(t3.x, t0.y)) * w3.x * w0.y\n"
    "    + tap(float2(t0.x, t12.y)) * w0.x * w12.y\n"
    "    + tap(float2(t12.x, t12.y)) * w12.x * w12.y\n"
    "    + tap(float2(t3.x, t12.y)) * w3.x * w12.y\n"
    "    + tap(float2(t0.x, t3.y)) * w0.x * w3.y\n"
    "    + tap(float2(t12.x, t3.y)) * w12.x * w3.y\n"
    "    + tap(float2(t3.x, t3.y)) * w3.x * w3.y;\n"
#endif
    "  return max(r, 0); }\n";

/* Byte-exact relayout of a colour surface (render_scale.c's gpu_relayout_blit has the full note): the
 * target texel at guest (x, y) holds the bytes at y * target_pitch + x pixels, read from the source's own
 * row and column for that offset; texels the source does not cover are discarded. k: target pitch and
 * source pitch in pixels, source width and height in guest pixels, scale x and y. */
static const char s_relayout_hlsl[] =
    "Texture2D<float4> rt0 : register(t0);\n"
    "cbuffer R : register(b0) { uint4 ra; uint4 rb; };\n"
    "float4 ps_relayout(float4 p : SV_Position) : SV_Target {\n"
    "  uint px = (uint)p.x, py = (uint)p.y;\n"
    "  uint gx = px / rb.x, gy = py / rb.y;\n"
    "  uint o = gy * ra.x + gx;\n"
    "  uint ay = o / ra.y, ax = o - ay * ra.y;\n"
    "  if (ay >= ra.w || ax >= ra.z) discard;\n"
    "  return rt0.Load(int3(ax * rb.x + (px - gx * rb.x), ay * rb.y + (py - gy * rb.y), 0)); }\n";

static VkrShader *s_vs;
static VkrShader *s_ps[3];
static VkSampler s_linear, s_point;
static int s_gpu_ok;
static VkrShader *s_relayout_ps;
static int s_relayout_failed;

static VkrShader *compile_hlsl(const char *src, size_t len, const char *name, const char *entry, uint32_t stage)
{
    char *log = NULL;
    VkrShader *s = vkr_shader_hlsl(src, len, name, entry, stage, &log);
    if (!s)
        fprintf(stderr, "[GPU-SCALE] shader %s failed: %s\n", entry, log ? log : "unknown error");
    free(log);
    return s;
}

int vkr_scale_init(void)
{
    static const char *const entries[3] = {"ps_bilinear", "ps_box", "ps_catmull"};
    VkSamplerCreateInfo ci;
    VkrShader *vs, *ps[3] = {NULL, NULL, NULL};
    int i;

    if (s_gpu_ok)
        return 1;
    vs = compile_hlsl(s_blit_hlsl, sizeof s_blit_hlsl - 1, "render_scale", "vs_full", VKD_STAGE_VS);
    for (i = 0; vs && i < 3; ++i)
        if (!(ps[i] = compile_hlsl(s_blit_hlsl, sizeof s_blit_hlsl - 1, "render_scale", entries[i], VKD_STAGE_PS)))
            break;
    if (!vs || !ps[0] || !ps[1] || !ps[2]) {
        fprintf(stderr, "[GPU-SCALE] GPU resolve resources failed; configuration not committed\n");
        for (i = 0; i < 3; ++i)
            vkr_shader_release(ps[i]);
        vkr_shader_release(vs);
        return 0;
    }
    /* D3D11_FILTER_MIN_MAG_MIP_LINEAR / _POINT, clamp, MaxLOD = FLT_MAX */
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = ci.minFilter = VK_FILTER_LINEAR;
    ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.compareOp = VK_COMPARE_OP_NEVER;
    ci.maxAnisotropy = 1.0f;
    ci.maxLod = VK_LOD_CLAMP_NONE;
    s_linear = vkr_sampler(&ci);
    ci.magFilter = ci.minFilter = VK_FILTER_NEAREST;
    ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s_point = vkr_sampler(&ci);
    s_vs = vs;
    for (i = 0; i < 3; ++i)
        s_ps[i] = ps[i];
    s_gpu_ok = 1;
    return 1;
}

/* the state both blits share: no blend (write all), no depth, no cull, a triangle list, the whole target */
static int full_screen_draw(VkrShader *ps, VkImageView source, VkrImage *target, uint32_t target_width,
                            uint32_t target_height, const void *constants, size_t constants_size, int samplers)
{
    VkrDraw d;
    VkBuffer buf;
    VkDeviceSize off;
    void *cb = vkr_ring_alloc(constants_size, 256, &buf, &off);

    if (!cb)
        return 0;
    memcpy(cb, constants, constants_size);
    memset(&d, 0, sizeof d);
    d.vs = s_vs;
    d.ps = ps;
    d.key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    d.key.cull = VK_CULL_MODE_NONE;
    d.key.depth_op = VK_COMPARE_OP_ALWAYS;
    d.key.blend[0].blendEnable = VK_FALSE;
    d.key.blend[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    d.key.blend[0].dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    d.key.blend[0].colorBlendOp = VK_BLEND_OP_ADD;
    d.key.blend[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    d.key.blend[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    d.key.blend[0].alphaBlendOp = VK_BLEND_OP_ADD;
    d.key.blend[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    d.cb[VKD_STAGE_PS][0].buf = buf;
    d.cb[VKD_STAGE_PS][0].off = off;
    d.cb[VKD_STAGE_PS][0].range = constants_size;
    d.srv[VKD_STAGE_PS][0] = source;
    if (samplers) {
        d.smp[VKD_STAGE_PS][0] = s_linear;
        d.smp[VKD_STAGE_PS][1] = s_point;
    }
    d.viewport.x = d.viewport.y = 0;
    d.viewport.width = (float)target_width;
    d.viewport.height = (float)target_height;
    d.viewport.minDepth = 0;
    d.viewport.maxDepth = 1;
    /* the target stays bound afterwards, as OMSetRenderTargets left it on the PC */
    vkr_set_targets(&target, NULL, 1, NULL, VK_NULL_HANDLE);
    return vkr_draw(&d, 3, 0);
}

int vkr_scale_blit(VkImageView source, uint32_t source_width, uint32_t source_height,
                   VkrImage *target, uint32_t target_width, uint32_t target_height, int mode)
{
    float constants[8];

    if (!s_gpu_ok || !source || !target || !source_width || !source_height ||
        !target_width || !target_height || mode < GPU_SCALE_BLIT_BILINEAR ||
        mode > GPU_SCALE_BLIT_CATMULL_ROM)
        return 0;
    constants[0] = (float)source_width;
    constants[1] = (float)source_height;
    constants[2] = 1.0f / source_width;
    constants[3] = 1.0f / source_height;
    constants[4] = (float)target_width;
    constants[5] = (float)target_height;
    constants[6] = 1.0f / target_width;
    constants[7] = 1.0f / target_height;
    if (!full_screen_draw(s_ps[mode], source, target, target_width, target_height, constants, sizeof constants, 1)) {
        fprintf(stderr, "[GPU-SCALE] scaled resolve draw failed\n");
        return 0;
    }
    return 1;
}

int vkr_relayout_blit(VkImageView source, VkrImage *target, uint32_t target_width, uint32_t target_height,
                      const uint32_t k[6])
{
    uint32_t constants[8];

    if (!s_gpu_ok || s_relayout_failed || !source || !target || !target_width || !target_height ||
        !k[0] || !k[1] || !k[4] || !k[5])
        return 0;
    if (!s_relayout_ps) {
        s_relayout_ps = compile_hlsl(s_relayout_hlsl, sizeof s_relayout_hlsl - 1, "relayout", "ps_relayout",
                                     VKD_STAGE_PS);
        if (!s_relayout_ps) {
            s_relayout_failed = 1;
            return 0;
        }
    }
    memset(constants, 0, sizeof constants);
    memcpy(constants, k, 4 * sizeof *k);
    constants[4] = k[4];
    constants[5] = k[5];
    return full_screen_draw(s_relayout_ps, source, target, target_width, target_height, constants,
                            sizeof constants, 0);
}

/* ======================================================================== */
/* texture_sampler: the sampler for an NV2A stage                           */
/* ======================================================================== */

#define D3D11_MIP_LOD_BIAS_MAX_ 15.99f      /* the PC's limit (D3D11_MIP_LOD_BIAS_MAX) */

static VkSamplerAddressMode address_mode(uint32_t address)
{
    return address == 1 ? VK_SAMPLER_ADDRESS_MODE_REPEAT
         : address == 2 ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
         : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

/* gpu_texture_sampler_desc (texture_sampler.c) for Vulkan: same rules, same warning flags. A zeroed
 * D3D11_SAMPLER_DESC has MinLOD = MaxLOD = 0 (level 0 only) where the rules leave them: kept. */
unsigned vkr_texture_sampler_info(VkSamplerCreateInfo *ci, uint32_t addr_u, uint32_t addr_v, uint32_t filter,
                                  uint32_t control0, unsigned levels, int enable_mips, int aniso_level)
{
    uint32_t mag = (filter >> 24) & 0xF, min = (filter >> 16) & 0xFF;
    unsigned warnings = 0;
    int min_linear, mag_linear, mip_linear, mip_filter;

    memset(ci, 0, sizeof *ci);
    ci->sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci->addressModeU = address_mode(addr_u);
    ci->addressModeV = address_mode(addr_v);
    ci->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci->compareEnable = VK_FALSE;
    ci->compareOp = VK_COMPARE_OP_NEVER;
    ci->borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;   /* no border addressing (as on the PC) */
    ci->maxAnisotropy = 1.0f;
    ci->minLod = ci->maxLod = 0.0f;
    if (!enable_mips) {
        int linear = mag == 2 || min == 2 || min == 4 || min == 6;
        ci->magFilter = ci->minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci->mipmapMode = linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        return 0;
    }

    if (min < 1 || min > 7) {
        warnings |= GPU_SAMPLER_UNKNOWN_MIN;
        min = 1;
    }
    if (mag != 1 && mag != 2 && mag != 4) {
        warnings |= GPU_SAMPLER_UNKNOWN_MAG;
        mag = 1;
    }
    if (min == 7 || mag == 4)
        warnings |= GPU_SAMPLER_CONVOLUTION;
    min_linear = min == 2 || min == 4 || min == 6 || min == 7;
    mag_linear = mag == 2 || mag == 4;
    mip_linear = min == 5 || min == 6;
    mip_filter = min >= 3 && min <= 6;
    ci->minFilter = min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci->magFilter = mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci->mipmapMode = mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;

    if (mip_filter && levels > 1) {
        float max_level = (float)(levels - 1);
        float min_lod = (float)((control0 >> 18) & 0xFFFu) / 256.0f;
        float max_lod = (float)((control0 >> 6) & 0xFFFu) / 256.0f;
        float bias_max = D3D11_MIP_LOD_BIAS_MAX_;
        int32_t bias = (int32_t)(filter & 0x1FFFu);
        if (min_lod > max_level) min_lod = max_level;
        if (max_lod > max_level) max_lod = max_level;
        if (min_lod > max_lod) {
            min_lod = max_lod;
            warnings |= GPU_SAMPLER_LOD_RANGE;
        }
        if (bias & 0x1000) bias -= 0x2000;
        ci->minLod = min_lod;
        ci->maxLod = max_lod;
        ci->mipLodBias = (float)bias / 256.0f;
        /* the device's own limit too (at least 2 in Vulkan; D3D11 guarantees 16) */
        if (vkr.dev && vkr.props.limits.maxSamplerLodBias > 0 && vkr.props.limits.maxSamplerLodBias < bias_max)
            bias_max = vkr.props.limits.maxSamplerLodBias;
        if (ci->mipLodBias > bias_max) {
            ci->mipLodBias = bias_max;
            warnings |= GPU_SAMPLER_BIAS_CLAMPED;
        } else if (ci->mipLodBias < -bias_max) {
            /* Vulkan wants |bias| <= the limit; D3D took -16. Flagged only when the device's limit is the cause */
            if (bias_max < D3D11_MIP_LOD_BIAS_MAX_)
                warnings |= GPU_SAMPLER_BIAS_CLAMPED;
            ci->mipLodBias = -bias_max;
        }
        if (aniso_level >= 2 && min_linear && mag_linear && max_lod > 0) {
            /* D3D11_FILTER_ANISOTROPIC: linear everywhere (vkr_sampler drops it where unsupported) */
            ci->minFilter = ci->magFilter = VK_FILTER_LINEAR;
            ci->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            ci->anisotropyEnable = VK_TRUE;
            ci->maxAnisotropy = (float)(aniso_level >= 16 ? 16 : aniso_level >= 8 ? 8 : aniso_level >= 4 ? 4 : 2);
        }
    }
    return warnings;
}

/* ======================================================================== */
/* texture_decode: guest texels to an RGBA8 image                           */
/* ======================================================================== */
/*
 * Decoded on the CPU, then uploaded (vkr_image_upload). The PC decodes with a compute shader
 * (texture_decode.c's s_decode_hlsl); this is the same decode texel for texel, in C: the same reads
 * (little-endian, bpp bytes, zero past the span), the same Morton order, the same channel rules and
 * integer expansions, into R8G8B8A8_UNORM as the PC's texture.
 * VK-TODO: a compute decode (needs a storage-buffer t register in vkr_dispatch and an rgba8 image format
 * on the storage image; see the report) if texture loads show up in profiles.
 */

static int matching_layout(const Nv2aTexture *t, const GpuTextureLayout *layout, size_t byte_count)
{
    GpuTextureLayout expected;
    unsigned face, level;
    if (!layout || layout->span > byte_count
        || !gpu_texture_layout(t, (int)layout->faces, layout->mips_enabled, &expected)
        || expected.storage != layout->storage || expected.format != layout->format
        || expected.faces != layout->faces || expected.levels != layout->levels
        || expected.declared_levels != layout->declared_levels
        || expected.texel_bytes != layout->texel_bytes
        || expected.face_stride != layout->face_stride || expected.span != layout->span)
        return 0;
    for (face = 0; face < layout->faces; ++face)
        for (level = 0; level < layout->levels; ++level) {
            const GpuTextureSubresource *a = &expected.subresource[face][level];
            const GpuTextureSubresource *b = &layout->subresource[face][level];
            if (a->width != b->width || a->height != b->height
                || a->offset != b->offset || a->size != b->size
                || a->row_pitch != b->row_pitch)
                return 0;
        }
    return 1;
}

/* the shader's morton(x, y) split into per-x and per-y bits (OR them) */
static void morton_tables(uint32_t width, uint32_t height, uint32_t *xt, uint32_t *yt)
{
    uint32_t bit, outbit = 1, i;
    memset(xt, 0, width * sizeof *xt);
    memset(yt, 0, height * sizeof *yt);
    for (bit = 1; bit < width || bit < height; bit <<= 1) {
        if (bit < width) {
            for (i = 0; i < width; ++i) if (i & bit) xt[i] |= outbit;
            outbit <<= 1;
        }
        if (bit < height) {
            for (i = 0; i < height; ++i) if (i & bit) yt[i] |= outbit;
            outbit <<= 1;
        }
    }
}

/* read_texel: bpp bytes little-endian at offset (bytes past the span read as 0, as the padded buffer did) */
static uint32_t read_texel(const uint8_t *src, size_t span, uint32_t offset, unsigned bpp)
{
    uint32_t v = 0;
    unsigned i;
    if ((size_t)offset + bpp <= span) {
        for (i = 0; i < bpp; ++i)
            v |= (uint32_t)src[offset + i] << (8 * i);
        return v;
    }
    for (i = 0; i < bpp; ++i)
        if ((size_t)offset + i < span)
            v |= (uint32_t)src[offset + i] << (8 * i);
    return v;
}

/* the shader's channel rules; returns R8G8B8A8 bytes (r lowest) */
static uint32_t convert_texel(uint32_t format, uint32_t v, const uint8_t *palette)
{
    uint32_t r = 0, g = 0, b = 0, a = 255;
    if (format == 0x0Bu) {
        const uint8_t *p = palette + (size_t)v * 4;
        v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    }
    if (format == 0x06u || format == 0x12u || format == 0x0Bu) {
        a = v >> 24; r = (v >> 16) & 255u; g = (v >> 8) & 255u; b = v & 255u;
    } else if (format == 0x07u || format == 0x1Eu) {
        r = (v >> 16) & 255u; g = (v >> 8) & 255u; b = v & 255u;
    } else if (format == 0x05u || format == 0x11u) {
        r = ((v >> 11) & 31u) * 255u / 31u;
        g = ((v >> 5) & 63u) * 255u / 63u; b = (v & 31u) * 255u / 31u;
    } else if (format == 0x02u || format == 0x10u || format == 0x03u || format == 0x1Cu) {
        if (format == 0x02u || format == 0x10u) a = (v & 0x8000u) ? 255u : 0u;
        r = ((v >> 10) & 31u) * 255u / 31u;
        g = ((v >> 5) & 31u) * 255u / 31u; b = (v & 31u) * 255u / 31u;
    } else if (format == 0x04u || format == 0x1Du) {
        a = ((v >> 12) & 15u) * 17u; r = ((v >> 8) & 15u) * 17u;
        g = ((v >> 4) & 15u) * 17u; b = (v & 15u) * 17u;
    } else if (format == 0x00u || format == 0x13u) {
        r = g = b = v;
    } else if (format == 0x01u || format == 0x1Bu) {
        r = g = b = a = v;
    } else if (format == 0x1Au || format == 0x20u) {
        a = v >> 8; r = g = b = v & 255u;
    } else if (format == 0x19u || format == 0x1Fu) {
        a = v; r = g = b = 255u;
    } else if (format == 0x28u || format == 0x17u) {
        /* G8B8: signed bytes stored offset-binary (texture_decode.c has the note, issue #13) */
        r = b = (v & 255u) ^ 128u; g = a = (v >> 8) ^ 128u;
    } else if (format == 0x3Fu) {
        a = v >> 24; b = (v >> 16) & 255u; g = (v >> 8) & 255u; r = v & 255u;
    } else if (format == 0x40u) {
        b = v >> 24; g = (v >> 16) & 255u; r = (v >> 8) & 255u; a = v & 255u;
    } else if (format == 0x41u) {
        r = v >> 24; g = (v >> 16) & 255u; b = (v >> 8) & 255u; a = v & 255u;
    }
    return (r & 255u) | (g & 255u) << 8 | (b & 255u) << 16 | (a & 255u) << 24;
}

int vkr_texture_decode(GpuTextureDecoder *decoder, const Nv2aTexture *t, const GpuTextureLayout *layout,
                       const void *bytes, size_t byte_count, const void *palette, unsigned palette_entries,
                       VkrImage **output)
{
    const uint8_t *src = (const uint8_t *)bytes;
    uint32_t *texels = NULL, *xt = NULL, *yt = NULL;
    uint32_t face_stride, bpp, swizzled;
    unsigned face, level;
    size_t span;
    VkrImage *im;

    if (!output)
        return 0;
    *output = NULL;
    if (!decoder || !gpu_texture_decode_supported(t) || !bytes
        || !matching_layout(t, layout, byte_count)
        || (t->color == 0x0B
            && (!palette || !gpu_texture_p8_indices_valid(layout, bytes, byte_count,
                                                           palette_entries, NULL)))) {
        fprintf(stderr, "[GPU-VK] invalid texture decode input\n");
        return 0;
    }
    /* D3D refuses a non-square cube (TEXTURECUBE); Vulkan's cube-compatible images must be square too */
    if (layout->faces == 6 && t->width != t->height) {
        fprintf(stderr, "[GPU-VK] non-square cube texture %ux%u not decoded\n", t->width, t->height);
        return 0;
    }
    span = layout->span;
    bpp = layout->texel_bytes;
    swizzled = d3d8_format_is_swizzled(t->color) ? 1u : 0u;
    face_stride = layout->faces == 6 ? (uint32_t)layout->face_stride : 0;
    texels = (uint32_t *)malloc((size_t)t->width * t->height * 4);
    xt = (uint32_t *)malloc(((size_t)t->width + t->height) * sizeof *xt);
    if (!texels || !xt) {
        fprintf(stderr, "[GPU-VK] out of memory decoding a %ux%u texture\n", t->width, t->height);
        free(texels);
        free(xt);
        return 0;
    }
    yt = xt + t->width;
    im = vkr_image_create(t->width, t->height, layout->levels, layout->faces, VK_FORMAT_R8G8B8A8_UNORM,
                          VKR_IMG_SAMPLED | (layout->faces == 6 ? VKR_IMG_CUBE : 0), 1);
    if (!im) {
        fprintf(stderr, "[GPU-VK] texture decode image creation failed (%ux%u, %u levels, %u faces)\n",
                t->width, t->height, layout->levels, layout->faces);
        free(texels);
        free(xt);
        return 0;
    }
    for (level = 0; level < layout->levels; ++level) {
        const GpuTextureSubresource *sub = &layout->subresource[0][level];
        uint32_t w = sub->width, h = sub->height, pitch = (uint32_t)sub->row_pitch;
        uint32_t level_offset = (uint32_t)sub->offset, x, y;
        if (swizzled)
            morton_tables(w, h, xt, yt);
        for (face = 0; face < layout->faces; ++face) {
            uint32_t base = level_offset + face * face_stride;
            uint32_t *out = texels;
            for (y = 0; y < h; ++y)
                for (x = 0; x < w; ++x) {
                    uint32_t offset = base + (swizzled ? (xt[x] | yt[y]) * bpp : y * pitch + x * bpp);
                    *out++ = convert_texel(t->color, read_texel(src, span, offset, bpp),
                                           (const uint8_t *)palette);
                }
            vkr_image_upload(im, level, face, 0, 0, w, h, texels, w * 4);
        }
    }
    free(texels);
    free(xt);
    *output = im;
    return 1;
}

/* ======================================================================== */
/* fxaa / smaa: off in the Vulkan build for now                             */
/* ======================================================================== */
/* VK-TODO: port fxaa.c / smaa.c (post passes at present time) */
void halo2_fxaa_set_enabled(int enabled) { (void)enabled; }
int  halo2_fxaa_enabled(void) { return 0; }
void halo2_fxaa_shutdown(void) {}
void halo2_smaa_set_enabled(int enabled) { (void)enabled; }
int  halo2_smaa_enabled(void) { return 0; }
void halo2_smaa_shutdown(void) {}

/* ======================================================================== */
/* tex_pack: hi-res replacements                                            */
/* ======================================================================== */
/* vkr_texpack_lookup: vk_tex_pack.c */
