/* vk_smaa.c - SMAA 1x on the finished frame, as smaa.c does it on the PC (the user, 2026-12-22: the Linux game gets
 * the Windows game's Anti-aliasing setting). The same three full-screen passes with the same shader text
 * (smaa/smaa_passes.h: the SMAA reference implementation, MIT, Jimenez et al.) and lookup textures: edges, blending
 * weights, neighbourhood blending. The result goes into an image of its own: the frame may be the game's surface.
 * RECOMP_GPU_SMAA_PRESET=low|medium|high|ultra picks the quality (default high). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "vk_core.h"
#include "vk_render.h"
#ifndef _stricmp
#define _stricmp strcasecmp
#endif
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"
#include "smaa/smaa_passes.h"

static int s_enabled, s_failed;
static VkrShader *s_vs[3], *s_ps[3];
static VkSampler s_lin, s_pt;
static VkrImage *s_area, *s_search;             /* the lookup textures */
static VkrImage *s_edges, *s_blend, *s_out;     /* per size */

void halo2_smaa_set_enabled(int enabled) { s_enabled = enabled ? 1 : 0; }
int halo2_smaa_enabled(void) { return s_enabled; }

static void drop(VkrImage **im)
{
    if (*im) vkr_image_release(*im);
    *im = NULL;
}

void halo2_smaa_shutdown(void)
{
    int i;
    drop(&s_edges); drop(&s_blend); drop(&s_out); drop(&s_area); drop(&s_search);
    for (i = 0; i < 3; i++) {
        vkr_shader_release(s_vs[i]);
        vkr_shader_release(s_ps[i]);
        s_vs[i] = s_ps[i] = NULL;
    }
    s_failed = 0;
    free(s_src_text);                   /* the preset may change before the next build */
    s_src_text = NULL;
}

static int ensure_init(void)
{
    static const char *const vs[3] = { "edge_vs", "weight_vs", "blend_vs" };
    static const char *const ps[3] = { "edge_ps", "weight_ps", "blend_ps" };
    VkSamplerCreateInfo ci;
    const char *p = getenv("RECOMP_GPU_SMAA_PRESET");
    int i;
    if (s_failed) return 0;
    if (s_ps[2]) return 1;
    if (!build_source()) goto failed;
    for (i = 0; i < 3; i++) {
        char *log = NULL;
        s_vs[i] = vkr_shader_hlsl(s_src_text, s_src_len, "smaa", vs[i], VKD_STAGE_VS, &log);
        if (s_vs[i]) s_ps[i] = vkr_shader_hlsl(s_src_text, s_src_len, "smaa", ps[i], VKD_STAGE_PS, &log);
        if (!s_vs[i] || !s_ps[i]) {
            fprintf(stderr, "[SMAA] %s: %.600s\n", s_vs[i] ? ps[i] : vs[i], log ? log : "");
            goto failed;
        }
    }
    s_area = vkr_image_create(AREATEX_WIDTH, AREATEX_HEIGHT, 1, 1, VK_FORMAT_R8G8_UNORM, VKR_IMG_SAMPLED, 1);
    s_search = vkr_image_create(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1, 1, VK_FORMAT_R8_UNORM, VKR_IMG_SAMPLED, 1);
    if (!s_area || !s_search) goto failed;
    vkr_image_upload(s_area, 0, 0, 0, 0, AREATEX_WIDTH, AREATEX_HEIGHT, areaTexBytes, AREATEX_PITCH);
    vkr_image_upload(s_search, 0, 0, 0, 0, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, searchTexBytes, SEARCHTEX_PITCH);
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = ci.minFilter = VK_FILTER_LINEAR;
    ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.compareOp = VK_COMPARE_OP_NEVER;
    ci.maxAnisotropy = 1.0f;
    s_lin = vkr_sampler(&ci);
    ci.magFilter = ci.minFilter = VK_FILTER_NEAREST;
    s_pt = vkr_sampler(&ci);
    fprintf(stderr, "[SMAA] post-process ready (preset %s)\n", p && *p ? p : "high");
    return 1;
failed:
    halo2_smaa_shutdown();
    s_failed = 1;
    fprintf(stderr, "[SMAA] initialization failed; SMAA stays off\n");
    return 0;
}

static int ensure_sized(uint32_t w, uint32_t h, VkFormat format)
{
    if (s_out && s_out->w == w && s_out->h == h && s_out->format == format) return 1;
    drop(&s_edges); drop(&s_blend); drop(&s_out);
    s_edges = vkr_image_create(w, h, 1, 1, VK_FORMAT_R8G8_UNORM, VKR_IMG_COLOR | VKR_IMG_SAMPLED, 1);
    s_blend = vkr_image_create(w, h, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, VKR_IMG_COLOR | VKR_IMG_SAMPLED, 1);
    s_out = vkr_image_create(w, h, 1, 1, format, VKR_IMG_COLOR | VKR_IMG_SAMPLED, 1);
    return s_edges && s_blend && s_out;
}

static int pass(int i, VkrImage *target, int clear, VkImageView t0, VkImageView t1, VkImageView t2, VkImageView t3,
                VkImageView t4)
{
    static const float zero[4] = { 0, 0, 0, 0 };
    float w = (float)target->w, h = (float)target->h, rt[4] = { 1.0f / w, 1.0f / h, w, h };
    VkrDraw d;
    VkBuffer buf;
    VkDeviceSize off;
    void *cb = vkr_ring_alloc(sizeof rt, 256, &buf, &off);
    int st;
    if (!cb) return 0;
    memcpy(cb, rt, sizeof rt);
    memset(&d, 0, sizeof d);
    d.vs = s_vs[i];
    d.ps = s_ps[i];
    d.key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    d.key.cull = VK_CULL_MODE_NONE;
    d.key.depth_op = VK_COMPARE_OP_ALWAYS;
    d.key.blend[0].srcColorBlendFactor = d.key.blend[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    d.key.blend[0].dstColorBlendFactor = d.key.blend[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    d.key.blend[0].colorBlendOp = d.key.blend[0].alphaBlendOp = VK_BLEND_OP_ADD;
    d.key.blend[0].colorWriteMask = 0xF;
    for (st = 0; st < VKD_STAGES; st++) {           /* the vertex shaders read the size too */
        d.cb[st][0].buf = buf;
        d.cb[st][0].off = off;
        d.cb[st][0].range = sizeof rt;
    }
    d.srv[VKD_STAGE_PS][0] = t0;
    d.srv[VKD_STAGE_PS][1] = t1;
    d.srv[VKD_STAGE_PS][2] = t2;
    d.srv[VKD_STAGE_PS][3] = t3;
    d.srv[VKD_STAGE_PS][4] = t4;
    d.smp[VKD_STAGE_PS][0] = s_lin;
    d.smp[VKD_STAGE_PS][1] = s_pt;
    d.viewport.width = w;
    d.viewport.height = h;
    d.viewport.maxDepth = 1;
    vkr_set_targets(&target, NULL, 1, NULL, VK_NULL_HANDLE);
    if (clear) vkr_clear_targets(1, zero, 0, 0, 0, NULL);
    return vkr_draw(&d, 3, 0);
}

/* the frame with its edges smoothed, or the frame itself when that is not possible */
VkrImage *vkr_smaa_apply(VkrImage *frame, uint32_t w, uint32_t h)
{
    if (!s_enabled || !frame || !w || !h || !ensure_init() || !ensure_sized(w, h, frame->format)) return frame;
    if (!pass(0, s_edges, 1, frame->view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE) ||
        !pass(1, s_blend, 1, VK_NULL_HANDLE, s_edges->view, s_area->view, s_search->view, VK_NULL_HANDLE) ||
        !pass(2, s_out, 0, frame->view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, s_blend->view))
        return frame;
    vkr_end_pass();
    return s_out;
}
