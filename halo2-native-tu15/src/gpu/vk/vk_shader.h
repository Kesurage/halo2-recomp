/* Shaders in the Vulkan build: what D3DCompile hands to CreateXShader (vk_hlsl.cpp, d3d11_vk.c). */
#ifndef VKD_SHADER_H
#define VKD_SHADER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { VKD_STAGE_VS, VKD_STAGE_GS, VKD_STAGE_PS, VKD_STAGE_CS, VKD_STAGES };

/* Bindings in the one push-descriptor set: each stage owns 48, split by register kind. */
#define VKD_BIND_B 0        /* b0-b7: uniform buffers */
#define VKD_BIND_S 8        /* s0-s7: samplers */
#define VKD_BIND_T 16       /* t0-t15: sampled images, texel and raw buffers */
#define VKD_BIND_U 32       /* u0-u7: storage images and buffers */
#define VKD_BIND_STAGE 48
static inline uint32_t vkd_stage_binding_base(uint32_t stage)
{
    return stage == VKD_STAGE_CS ? 0 : stage * VKD_BIND_STAGE;
}

/* The varying an SV_ClipDistance0 output becomes on a device without clip distances. */
#define VKD_CLIP_SEMANTIC "VKDCLIP0"

enum { VKD_DESC_UBO, VKD_DESC_SAMPLER, VKD_DESC_IMAGE, VKD_DESC_TEXEL, VKD_DESC_SSBO,
       VKD_DESC_STORAGE_IMAGE, VKD_DESC_STORAGE_TEXEL };

#define VKD_MAX_INPUTS 16
#define VKD_MAX_BINDINGS 40
typedef struct { char semantic[32]; uint32_t location; } VkdShaderInput;
typedef struct { uint32_t binding, kind, count; } VkdShaderBinding;
typedef struct {
    uint32_t stage;
    uint32_t ninputs;                       /* vertex shaders: their inputs by semantic */
    VkdShaderInput inputs[VKD_MAX_INPUTS];
    uint32_t nbindings;
    VkdShaderBinding bindings[VKD_MAX_BINDINGS];
} VkdShaderInfo;

#define VKD_SHADER_MAGIC 0x31444B56u        /* "VKD1" */
typedef struct {
    uint32_t magic;
    VkdShaderInfo info;
    uint32_t nwords;
    uint32_t words[];                       /* SPIR-V */
} VkdShaderBlob;

VkdShaderBlob *vkd_hlsl_compile(const char *src, size_t len, const char *name, const char *entry,
                                const char *target, char **log);
void vkd_hlsl_set_clip_emulation(int on);

#ifdef __cplusplus
}
#endif
#endif
