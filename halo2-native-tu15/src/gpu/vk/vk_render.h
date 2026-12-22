/* The renderer's helpers in the Vulkan build (vk_backend.c): the GPU halves of render_scale.c,
 * texture_decode.c, texture_sampler.c, fxaa.c, smaa.c and tex_pack.c, on vk_core. The
 * device-independent halves (sizes, layouts, CPU decode) are the shared files themselves. */
#ifndef VK_RENDER_H
#define VK_RENDER_H

#include <stdint.h>
#include "vk_core.h"
#include "nv2a_backend.h"
#include "texture_decode.h"   /* GpuTextureLayout (with VKR_NO_D3D: no D3D parts) */

#ifdef __cplusplus
extern "C" {
#endif

/* render_scale: blits between surfaces (mode: enum GpuScaleBlitMode) */
int vkr_scale_init(void);
int vkr_scale_blit(VkImageView source, uint32_t source_width, uint32_t source_height,
                   VkrImage *target, uint32_t target_width, uint32_t target_height, int mode);
int vkr_relayout_blit(VkImageView source, VkrImage *target, uint32_t target_width, uint32_t target_height,
                      const uint32_t k[6]);

/* texture_sampler: the sampler for an NV2A stage */
enum {
    GPU_SAMPLER_UNKNOWN_MIN = 1u,
    GPU_SAMPLER_UNKNOWN_MAG = 2u,
    GPU_SAMPLER_CONVOLUTION = 4u,
    GPU_SAMPLER_BIAS_CLAMPED = 8u,
    GPU_SAMPLER_LOD_RANGE = 16u
};
unsigned vkr_texture_sampler_info(VkSamplerCreateInfo *ci, uint32_t addr_u, uint32_t addr_v, uint32_t filter,
                                  uint32_t control0, unsigned levels, int enable_mips, int aniso_level);

/* texture_decode: guest texels to an image (CPU decode; swizzled and palettised formats) */
typedef struct { VkrShader *shader; int unavailable; } GpuTextureDecoder;
/* same contract as gpu_texture_decode (texture_decode.c): *output is a new image holding every
 * face and level of the layout, decoded; 1 on success */
int vkr_texture_decode(GpuTextureDecoder *decoder, const Nv2aTexture *texture, const GpuTextureLayout *layout,
                       const void *bytes, size_t byte_count, const void *palette, unsigned palette_entries,
                       VkrImage **output);

/* fxaa / smaa: off in the Vulkan build for now */
void halo2_fxaa_set_enabled(int enabled);
int  halo2_fxaa_enabled(void);
void halo2_fxaa_shutdown(void);
void halo2_smaa_set_enabled(int enabled);
int  halo2_smaa_enabled(void);
void halo2_smaa_shutdown(void);
VkrImage *vkr_smaa_apply(VkrImage *frame, uint32_t w, uint32_t h);     /* vk_smaa.c: the smoothed frame */

/* tex_pack: hi-res replacements (vk_tex_pack.c): 1 found (a reference), 2 still loading, 0 none */
int vkr_texpack_lookup(uint64_t hash, unsigned width, unsigned height, int cube, VkrImage **tex,
                       unsigned *levels, unsigned *lod_extra);

#ifdef __cplusplus
}
#endif
#endif
