/*
 * The part of Direct3D 11 the renderer uses, on Vulkan (the Android experiment).
 *
 * See include/d3d11.h for why. The model, chosen for correctness first:
 *
 *  - One immediate context recording into one command buffer at a time; a
 *    ring of command buffers with fences. A serial counts submissions: a
 *    resource remembers the serial that last used it, and the CPU waits for
 *    that serial before it reads or overwrites the resource's memory.
 *  - Every image lives in VK_IMAGE_LAYOUT_GENERAL. Between rendering,
 *    transfers and compute a full memory barrier is recorded. Coarse; fast
 *    enough to start with, and it cannot be wrong about hazards.
 *  - Rendering uses dynamic rendering, begun lazily at the first draw after
 *    the targets change and ended by anything that cannot happen inside it.
 *  - Descriptors are pushed per draw (VK_KHR_push_descriptor) into the one set
 *    the shader bindings describe (vk_shader.h). Unbound slots get dummies.
 *  - Pipelines are built at draw time from the bound state and cached.
 *  - DXT/BC textures are decoded to RGBA8 on upload when the device cannot
 *    sample them (Mali).
 *
 * D3D11 objects are reference counted; a released object whose Vulkan
 * handles the GPU may still use waits on a garbage list for its serial.
 */
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <math.h>
#include <time.h>

#include "d3d11.h"
#include "d3dcompiler.h"
#include "vk_shader.h"
#include "vk_bc.h"

#define VKD_LOG(...) fprintf(stderr, "[VKD] " __VA_ARGS__)

/* ------------------------------------------------------------------------ */
/* objects                                                                  */
/* ------------------------------------------------------------------------ */
typedef enum {
    K_DEVICE = 1, K_CONTEXT, K_BUFFER, K_TEXTURE, K_SRV, K_RTV, K_DSV, K_UAV, K_SHADER, K_IL, K_BLEND, K_DSS,
    K_RS, K_SAMPLER, K_QUERY, K_BLOB, K_ADAPTER, K_FACTORY, K_DXGIDEVICE
} Kind;

struct VkdObject {
    Kind kind;
    int refs;
    void (*destroy)(VkdObject *o);
};

const IID IID_ID3D11Device, IID_ID3D11Texture2D, IID_IDXGIAdapter1, IID_IDXGIAdapter3, IID_IDXGIDevice,
    IID_IDXGIFactory1, IID_IDXGIFactory6, IID_IDXGIKeyedMutex, IID_IDXGIResource;

static void *obj_new(size_t size, Kind kind, void (*destroy)(VkdObject *))
{
    VkdObject *o = (VkdObject *)calloc(1, size);
    if (!o) return NULL;
    o->kind = kind;
    o->refs = 1;
    o->destroy = destroy;
    return o;
}

ULONG vkd_AddRef(VkdObject *o) { return o ? (ULONG)++o->refs : 0; }

ULONG vkd_Release(VkdObject *o)
{
    if (!o) return 0;
    if (--o->refs > 0) return (ULONG)o->refs;
    if (o->destroy) o->destroy(o);
    else free(o);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* counters (VKD_STATS=1: a line every 120 frames)                          */
/* ------------------------------------------------------------------------ */
enum { O_DISPATCH, O_CLEAR, O_UPLOAD, O_UPDATE_BUF, O_COPY_TEX, O_COPY_BUF, O_MIPS, O_COUNT };
static const char *const s_oname[O_COUNT] = { "dispatch", "clear", "upload", "update", "copytex", "copybuf", "mips" };
enum { W_OTHER, W_STAGE_UP, W_BUF_PART, W_STAGE_COPY, W_BUF_COPY, W_DISCARD, W_MAP_BUF, W_MAP_TEX_READ, W_MAP_TEX_WRITE,
       W_QUERY, W_COUNT };
static const char *const s_wname[W_COUNT] = { "other", "staging-upload", "buffer-part", "staging-copy", "buffer-copy",
                                              "discard", "map-buffer", "map-read", "map-write", "query" };
static int wait_why;
static struct {
    uint64_t passes, draws, submits, waits, pipes, pushes, discards, renames;
    uint64_t outside[O_COUNT], broke[O_COUNT];
    double wait_ms, wait_by_ms[W_COUNT];
    uint64_t wait_by[W_COUNT];
} vkd_st;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* ------------------------------------------------------------------------ */
/* device state                                                             */
/* ------------------------------------------------------------------------ */
#define RING 4

typedef struct Garbage { struct Garbage *next; uint64_t serial; void (*fn)(void *); void *arg; } Garbage;

static struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t qfam;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties mem;
    int has_bc, has_clip, has_aniso, has_depth_clamp, has_d24s8, has_geom, has_custom_border;
    VkCommandPool pool;
    VkCommandBuffer cmd[RING];
    VkFence fence[RING];
    uint64_t slot_serial[RING];
    int slot;
    uint64_t serial;            /* the batch now recording */
    uint64_t completed;         /* every batch up to this one has finished */
    int recording_used;         /* the current batch has commands */
    Garbage *garbage;
    pthread_mutex_t lock;       /* object creation from worker threads */
    PFN_vkCmdPushDescriptorSetKHR push_desc;
    PFN_vkCmdBeginRenderingKHR begin_rendering;
    PFN_vkCmdEndRenderingKHR end_rendering;
    VkPipelineCache pcache;
    /* dummies for unbound slots */
    VkBuffer dummy_buf; VkDeviceMemory dummy_buf_mem;
    VkImage dummy_img; VkDeviceMemory dummy_img_mem; VkImageView dummy_view, dummy_cube_view;
    VkImageView dummy_storage_view;
    VkBufferView dummy_texel;
    VkSampler dummy_sampler;
} g;

static VkdObject s_device_obj = { K_DEVICE, 1, NULL };
static VkdObject s_context_obj = { K_CONTEXT, 1, NULL };

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback)
{
    uint32_t i;
    for (i = 0; i < g.mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (g.mem.memoryTypes[i].propertyFlags & want) == want)
            return i;
    for (i = 0; i < g.mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (g.mem.memoryTypes[i].propertyFlags & fallback) == fallback)
            return i;
    return UINT32_MAX;
}

static void defer(void (*fn)(void *), void *arg)
{
    Garbage *gb = (Garbage *)malloc(sizeof *gb);
    if (!gb) { fn(arg); return; }
    gb->serial = g.serial;
    gb->fn = fn;
    gb->arg = arg;
    gb->next = g.garbage;
    g.garbage = gb;
}

static void collect(void)
{
    Garbage **p = &g.garbage;
    while (*p) {
        Garbage *gb = *p;
        if (gb->serial <= g.completed) { *p = gb->next; gb->fn(gb->arg); free(gb); }
        else p = &gb->next;
    }
}

/* ------------------------------------------------------------------------ */
/* submission                                                               */
/* ------------------------------------------------------------------------ */
static void begin_cmd(void)
{
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(g.cmd[g.slot], 0);
    vkBeginCommandBuffer(g.cmd[g.slot], &bi);
    g.recording_used = 0;
}

static void update_completed(void)
{
    int i;
    for (i = 0; i < RING; i++)
        if (g.slot_serial[i] > g.completed && vkGetFenceStatus(g.dev, g.fence[i]) == VK_SUCCESS) {
            /* fences finish in order on one queue */
            if (g.slot_serial[i] > g.completed) g.completed = g.slot_serial[i];
        }
    collect();
}

static void end_rendering(void);
static void query_suspend(void);

/* Sends the batch now recording; the next one starts at once. */
static void submit(void)
{
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    end_rendering();
    vkEndCommandBuffer(g.cmd[g.slot]);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g.cmd[g.slot];
    vkResetFences(g.dev, 1, &g.fence[g.slot]);
    if (vkQueueSubmit(g.queue, 1, &si, g.fence[g.slot]) != VK_SUCCESS)
        VKD_LOG("queue submit failed\n");
    g.slot_serial[g.slot] = g.serial;
    g.serial++;
    vkd_st.submits++;
    g.slot = (g.slot + 1) % RING;
    if (g.slot_serial[g.slot] > g.completed) {
        vkWaitForFences(g.dev, 1, &g.fence[g.slot], VK_TRUE, UINT64_MAX);
        if (g.slot_serial[g.slot] > g.completed) g.completed = g.slot_serial[g.slot];
    }
    update_completed();
    begin_cmd();
}

/* Waits until batch `serial` has finished, sending it first when it is the one recording. */
static void wait_serial(uint64_t serial)
{
    int i;
    double t0;
    if (serial <= g.completed) return;
    vkd_st.waits++;
    t0 = now_ms();
    if (serial >= g.serial) submit();
    for (i = 0; i < RING; i++)
        if (g.slot_serial[i] >= serial && g.slot_serial[i] > g.completed) {
            /* the oldest slot holding serial or later: wait for exactly the one with serial */
        }
    for (i = 0; i < RING; i++)
        if (g.slot_serial[i] == serial) {
            vkWaitForFences(g.dev, 1, &g.fence[i], VK_TRUE, UINT64_MAX);
            break;
        }
    if (i == RING)          /* older than the ring: everything older is done */
        vkQueueWaitIdle(g.queue);
    if (serial > g.completed) g.completed = serial;
    update_completed();
    vkd_st.wait_ms += now_ms() - t0;
    vkd_st.wait_by[wait_why]++;
    vkd_st.wait_by_ms[wait_why] += now_ms() - t0;
    wait_why = W_OTHER;
}

static VkCommandBuffer cmdbuf(void) { g.recording_used = 1; return g.cmd[g.slot]; }

static void full_barrier(void)
{
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmdbuf(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                         1, &mb, 0, NULL, 0, NULL);
}

/* ------------------------------------------------------------------------ */
/* formats                                                                  */
/* ------------------------------------------------------------------------ */
typedef struct {
    VkFormat vk;            /* storage format (BC formats: RGBA8 when the device cannot sample BC) */
    uint32_t bpp;           /* bytes per pixel, or per 4x4 block for BC */
    uint8_t bc;             /* BC 1-7 */
    uint8_t depth;          /* 1 depth/stencil */
    uint8_t srgb;
    uint8_t xalpha;         /* X8 formats: alpha reads as 1 */
} Fmt;

static Fmt fmt_of(DXGI_FORMAT f)
{
    Fmt r = { VK_FORMAT_UNDEFINED, 4, 0, 0, 0, 0 };
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: r.vk = VK_FORMAT_R32G32B32A32_SFLOAT; r.bpp = 16; break;
    case DXGI_FORMAT_R32G32B32_FLOAT: r.vk = VK_FORMAT_R32G32B32_SFLOAT; r.bpp = 12; break;
    case DXGI_FORMAT_R32G32_FLOAT: r.vk = VK_FORMAT_R32G32_SFLOAT; r.bpp = 8; break;
    case DXGI_FORMAT_R32_FLOAT: r.vk = VK_FORMAT_R32_SFLOAT; break;
    case DXGI_FORMAT_R32_TYPELESS: r.vk = VK_FORMAT_R32_SFLOAT; break;
    case DXGI_FORMAT_R32_UINT: r.vk = VK_FORMAT_R32_UINT; break;
    case DXGI_FORMAT_R16G16B16A16_SINT: r.vk = VK_FORMAT_R16G16B16A16_SINT; r.bpp = 8; break;
    case DXGI_FORMAT_R16G16_SINT: r.vk = VK_FORMAT_R16G16_SINT; break;
    case DXGI_FORMAT_R16_SINT: r.vk = VK_FORMAT_R16_SINT; r.bpp = 2; break;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: r.vk = VK_FORMAT_R8G8B8A8_UNORM; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: r.vk = VK_FORMAT_R8G8B8A8_SRGB; r.srgb = 1; break;
    case DXGI_FORMAT_R8G8B8A8_UINT: r.vk = VK_FORMAT_R8G8B8A8_UINT; break;
    case DXGI_FORMAT_R8G8_UINT: r.vk = VK_FORMAT_R8G8_UINT; r.bpp = 2; break;
    case DXGI_FORMAT_R8G8_UNORM: r.vk = VK_FORMAT_R8G8_UNORM; r.bpp = 2; break;
    case DXGI_FORMAT_R8_UINT: r.vk = VK_FORMAT_R8_UINT; r.bpp = 1; break;
    case DXGI_FORMAT_R8_UNORM: r.vk = VK_FORMAT_R8_UNORM; r.bpp = 1; break;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: r.vk = VK_FORMAT_B8G8R8A8_UNORM; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: r.vk = VK_FORMAT_B8G8R8A8_SRGB; r.srgb = 1; break;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM:
        r.vk = VK_FORMAT_B8G8R8A8_UNORM; r.xalpha = 1; break;
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: r.vk = VK_FORMAT_B8G8R8A8_SRGB; r.xalpha = 1; r.srgb = 1; break;
    case DXGI_FORMAT_B5G6R5_UNORM: r.vk = VK_FORMAT_R5G6B5_UNORM_PACK16; r.bpp = 2; break;
    case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        r.vk = g.has_d24s8 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT; r.depth = 1; break;
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: r.bc = 1; r.bpp = 8; break;
    case DXGI_FORMAT_BC1_UNORM_SRGB: r.bc = 1; r.bpp = 8; r.srgb = 1; break;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: r.bc = 2; r.bpp = 16; break;
    case DXGI_FORMAT_BC2_UNORM_SRGB: r.bc = 2; r.bpp = 16; r.srgb = 1; break;
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: r.bc = 3; r.bpp = 16; break;
    case DXGI_FORMAT_BC3_UNORM_SRGB: r.bc = 3; r.bpp = 16; r.srgb = 1; break;
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: r.bc = 4; r.bpp = 8; break;
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: r.bc = 5; r.bpp = 16; break;
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: r.bc = 7; r.bpp = 16; break;
    case DXGI_FORMAT_BC7_UNORM_SRGB: r.bc = 7; r.bpp = 16; r.srgb = 1; break;
    default: break;
    }
    if (r.bc) {
        static const VkFormat native[8] = { 0, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK,
            VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK, 0,
            VK_FORMAT_BC7_UNORM_BLOCK };
        static const VkFormat native_srgb[8] = { 0, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK,
            VK_FORMAT_BC3_SRGB_BLOCK, 0, 0, 0, VK_FORMAT_BC7_SRGB_BLOCK };
        r.vk = g.has_bc ? (r.srgb ? native_srgb[r.bc] : native[r.bc])
                        : (r.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM);
    }
    return r;
}

/* the BC formats this device stores decoded */
static int bc_decoded(const Fmt *f) { return f->bc && !g.has_bc; }

/* Bytes of one row (BC: one row of blocks) and the number of rows of a w x h level. */
static void level_layout(const Fmt *f, uint32_t w, uint32_t h, uint32_t *row, uint32_t *rows)
{
    if (f->bc) { *row = ((w + 3) / 4) * f->bpp; *rows = (h + 3) / 4; }
    else { *row = w * f->bpp; *rows = h; }
}

/* ------------------------------------------------------------------------ */
/* buffers                                                                  */
/* ------------------------------------------------------------------------ */
#define MAX_VERSIONS 64
typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *ptr;           /* host-visible memory, mapped */
    uint64_t busy;          /* last batch that used it */
} BufVersion;

typedef struct {
    VkdObject o;
    D3D11_BUFFER_DESC desc;
    uint32_t size;
    int host;               /* dynamic or staging: host-visible, renamed on discard */
    BufVersion v[MAX_VERSIONS];
    int nv, cur;
    uint64_t gpu_write;     /* last batch that wrote it on the GPU (stream output, copies) */
} Buffer;

static int buf_version_create(Buffer *b, BufVersion *v)
{
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ci.size = b->size ? b->size : 4;
    ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
               VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g.dev, &ci, NULL, &v->buf) != VK_SUCCESS) return 0;
    vkGetBufferMemoryRequirements(g.dev, v->buf, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = b->host
        ? mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                   (b->desc.CPUAccessFlags & D3D11_CPU_ACCESS_READ ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0),
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        : mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(g.dev, &ai, NULL, &v->mem) != VK_SUCCESS) {
        vkDestroyBuffer(g.dev, v->buf, NULL);
        v->buf = VK_NULL_HANDLE;
        return 0;
    }
    vkBindBufferMemory(g.dev, v->buf, v->mem, 0);
    v->ptr = NULL;
    if (b->host) vkMapMemory(g.dev, v->mem, 0, VK_WHOLE_SIZE, 0, (void **)&v->ptr);
    v->busy = 0;
    return 1;
}

typedef struct { VkBuffer buf; VkDeviceMemory mem; } BufFree;
static void buf_free_fn(void *p)
{
    BufFree *f = (BufFree *)p;
    vkDestroyBuffer(g.dev, f->buf, NULL);
    vkFreeMemory(g.dev, f->mem, NULL);
    free(f);
}

static void buffer_destroy(VkdObject *o)
{
    Buffer *b = (Buffer *)o;
    int i;
    for (i = 0; i < b->nv; i++) {
        BufFree *f = (BufFree *)malloc(sizeof *f);
        if (!f) continue;
        f->buf = b->v[i].buf;
        f->mem = b->v[i].mem;
        defer(buf_free_fn, f);
    }
    free(b);
}

static BufVersion *buf_cur(Buffer *b) { return &b->v[b->cur]; }

/* ------------------------------------------------------------------------ */
/* textures                                                                 */
/* ------------------------------------------------------------------------ */
typedef struct {
    VkdObject o;
    D3D11_TEXTURE2D_DESC desc;
    Fmt fmt;
    uint32_t layers, levels;
    int staging;            /* a staging texture: a host buffer laid out level by level */
    VkImage img;
    VkDeviceMemory mem;
    VkImageAspectFlags aspect;
    /* staging */
    Buffer *host;
    uint32_t sub_off[16 * 6], sub_row[16 * 6], sub_rows[16 * 6];
    uint64_t gpu_write;     /* last batch that wrote it */
    uint64_t busy;          /* last batch that used it */
} Texture;

static void tex_free_fn(void *p)
{
    Texture *t = (Texture *)p;
    if (t->img) vkDestroyImage(g.dev, t->img, NULL);
    if (t->mem) vkFreeMemory(g.dev, t->mem, NULL);
    free(t);
}

static void texture_destroy(VkdObject *o)
{
    Texture *t = (Texture *)o;
    if (t->host) vkd_Release(&t->host->o);
    defer(tex_free_fn, t);
}

static uint32_t sub_index(const Texture *t, UINT sub) { return sub < t->levels * t->layers ? sub : 0; }
static void sub_dims(const Texture *t, UINT sub, uint32_t *w, uint32_t *h)
{
    uint32_t mip = sub % t->levels;
    *w = t->desc.Width >> mip; if (!*w) *w = 1;
    *h = t->desc.Height >> mip; if (!*h) *h = 1;
}

/* ------------------------------------------------------------------------ */
/* views, shaders, state                                                    */
/* ------------------------------------------------------------------------ */
typedef struct {
    VkdObject o;
    VkdObject *res;                     /* the Texture or Buffer, referenced */
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    VkImageView view;                   /* textures */
    VkBufferView texel;                 /* typed buffer views */
    uint32_t raw_offset, raw_size;      /* raw (ByteAddress) buffer views */
    uint32_t mip, layer, nlayers;       /* render and depth targets: the subresource */
    VkFormat format;
    VkImageAspectFlags aspect;
} View;

static void view_free_fn(void *p)
{
    View *v = (View *)p;
    if (v->view) vkDestroyImageView(g.dev, v->view, NULL);
    if (v->texel) vkDestroyBufferView(g.dev, v->texel, NULL);
    free(v);
}

static void view_destroy(VkdObject *o)
{
    View *v = (View *)o;
    vkd_Release(v->res);
    defer(view_free_fn, v);
}

typedef struct {
    VkdObject o;
    VkdShaderInfo info;
    VkShaderModule mod;
    uint64_t id;
    int stream_output;
} Shader;

static void shader_free_fn(void *p) { Shader *s = (Shader *)p; vkDestroyShaderModule(g.dev, s->mod, NULL); free(s); }
static void shader_destroy(VkdObject *o) { defer(shader_free_fn, o); }

typedef struct {
    VkdObject o;
    uint32_t n;
    D3D11_INPUT_ELEMENT_DESC el[16];
    char names[16][32];
    uint32_t location[16];
    uint64_t id;
} InputLayout;

typedef struct { VkdObject o; D3D11_BLEND_DESC d; uint64_t id; } BlendState;
typedef struct { VkdObject o; D3D11_DEPTH_STENCIL_DESC d; uint64_t id; } DepthState;
typedef struct { VkdObject o; D3D11_RASTERIZER_DESC d; uint64_t id; } RasterState;
typedef struct { VkdObject o; D3D11_SAMPLER_DESC d; VkSampler s; } SamplerState;

static void sampler_free_fn(void *p) { SamplerState *s = (SamplerState *)p; vkDestroySampler(g.dev, s->s, NULL); free(s); }
static void sampler_destroy(VkdObject *o) { defer(sampler_free_fn, o); }

static uint64_t s_next_id = 1;

/* ------------------------------------------------------------------------ */
/* blobs and D3DCompile                                                     */
/* ------------------------------------------------------------------------ */
typedef struct { VkdObject o; size_t size; uint8_t *data; } Blob;
static void blob_destroy(VkdObject *o) { Blob *b = (Blob *)o; free(b->data); free(b); }

HRESULT D3DCreateBlob(SIZE_T n, ID3DBlob **out)
{
    Blob *b = (Blob *)obj_new(sizeof *b, K_BLOB, blob_destroy);
    if (!b) return E_OUTOFMEMORY;
    b->data = (uint8_t *)calloc(1, n ? n : 1);
    b->size = n;
    *out = &b->o;
    return S_OK;
}
void *vkd_Blob_GetBufferPointer(ID3D10Blob *o) { return ((Blob *)o)->data; }
SIZE_T vkd_Blob_GetBufferSize(ID3D10Blob *o) { return ((Blob *)o)->size; }

HRESULT D3DCompile(const void *src, SIZE_T n, LPCSTR name, const D3D_SHADER_MACRO *defines, ID3DInclude *inc,
                   LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob **code, ID3DBlob **errors)
{
    char *log = NULL;
    VkdShaderBlob *sb;
    (void)defines; (void)inc; (void)flags1; (void)flags2;
    if (code) *code = NULL;
    if (errors) *errors = NULL;
    sb = vkd_hlsl_compile((const char *)src, n, name, entry, target, &log);
    if (!sb) {
        static int reported;
        if (reported++ < 8) VKD_LOG("shader %s (%s %s) failed: %s\n", name ? name : "?", entry, target,
                                    log ? log : "?");
        if (errors && log && SUCCEEDED(D3DCreateBlob(strlen(log) + 1, errors)))
            memcpy(((Blob *)*errors)->data, log, strlen(log) + 1);
        free(log);
        return E_FAIL;
    }
    if (!code) { free(sb); return S_OK; }
    {
        size_t bytes = sizeof(VkdShaderBlob) + (size_t)sb->nwords * 4;
        if (FAILED(D3DCreateBlob(bytes, code))) { free(sb); return E_OUTOFMEMORY; }
        memcpy(((Blob *)*code)->data, sb, bytes);
    }
    free(sb);
    return S_OK;
}

/* ------------------------------------------------------------------------ */
/* the immediate context's state                                            */
/* ------------------------------------------------------------------------ */
typedef struct { Buffer *b; uint32_t stride, offset; } VbSlot;

static struct {
    InputLayout *il;
    D3D11_PRIMITIVE_TOPOLOGY topo;
    VbSlot vb[16];
    Buffer *ib; DXGI_FORMAT ib_fmt; uint32_t ib_off;
    Shader *sh[VKD_STAGES];
    Buffer *cb[VKD_STAGES][8];
    View *srv[VKD_STAGES][16];
    SamplerState *smp[VKD_STAGES][8];
    View *uav[8];
    Buffer *so[4]; uint32_t so_off[4];
    RasterState *rs;
    D3D11_VIEWPORT vp[1]; int nvp;
    D3D11_RECT scissor;
    View *rtv[8]; int nrtv;
    View *dsv;
    BlendState *blend; float blend_factor[4];
    DepthState *dss; uint32_t stencil_ref;
    /* rendering in progress */
    int rendering;
    View *r_rtv[8]; int r_nrtv; View *r_dsv;
    uint32_t r_w, r_h;
} cx;

/* ------------------------------------------------------------------------ */
/* device creation                                                          */
/* ------------------------------------------------------------------------ */
static int create_dummies(void);
extern void vkd_present_init(void);

static int device_init(void)
{
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    uint32_t n = 0, i, best = 0;
    VkPhysicalDevice pd[8];
    VkQueueFamilyProperties qf[16];
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkPhysicalDeviceFeatures have, want;
    VkPhysicalDeviceVulkan12Features have12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    VkPhysicalDeviceDynamicRenderingFeaturesKHR dyn = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
    VkPhysicalDeviceHostQueryResetFeatures hqr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES };
    const char *exts[8];
    uint32_t next = 0;
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkPipelineCacheCreateInfo pcci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };

    pthread_mutex_init(&g.lock, NULL);
    app.pApplicationName = "halo2-recomp";
    {   /* 1.3 where the loader has it: dynamic rendering is core there */
        uint32_t v = VK_API_VERSION_1_1;
        PFN_vkEnumerateInstanceVersion env = (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
        if (env) env(&v);
        app.apiVersion = v >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_1;
    }
    ici.pApplicationInfo = &app;
    if (getenv("VKD_VALIDATE")) {
        static const char *layer = "VK_LAYER_KHRONOS_validation";
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &layer;
    }
    if (vkCreateInstance(&ici, NULL, &g.inst) != VK_SUCCESS) { VKD_LOG("no Vulkan instance\n"); return 0; }
    n = 8;
    vkEnumeratePhysicalDevices(g.inst, &n, pd);
    if (!n) { VKD_LOG("no Vulkan device\n"); return 0; }
    for (i = 0; i < n; i++) {           /* a real GPU over a software one */
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            best = i;
            break;
        }
    }
    g.phys = pd[best];
    vkGetPhysicalDeviceProperties(g.phys, &g.props);
    vkGetPhysicalDeviceMemoryProperties(g.phys, &g.mem);
    vkGetPhysicalDeviceFeatures(g.phys, &have);
    f2.pNext = &have12;
    vkGetPhysicalDeviceFeatures2(g.phys, &f2);
    n = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &n, qf);
    for (i = 0; i < n; i++)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    g.qfam = i;

    memset(&want, 0, sizeof want);
    g.has_bc = have.textureCompressionBC && !getenv("VKD_NO_BC");
    /* glslang crashes on SV_ClipDistance as a geometry-shader input: always a plain varying for now */
    g.has_clip = have.shaderClipDistance && getenv("VKD_CLIP") && !strcmp(getenv("VKD_CLIP"), "1");
    g.has_aniso = have.samplerAnisotropy;
    g.has_depth_clamp = have.depthClamp;
    g.has_geom = have.geometryShader;
    want.textureCompressionBC = g.has_bc;
    want.shaderClipDistance = g.has_clip;
    want.samplerAnisotropy = g.has_aniso;
    want.depthClamp = g.has_depth_clamp;
    want.geometryShader = g.has_geom;
    want.independentBlend = have.independentBlend;
    want.dualSrcBlend = have.dualSrcBlend;
    want.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;
    want.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics;
    want.fullDrawIndexUint32 = have.fullDrawIndexUint32;
    want.imageCubeArray = have.imageCubeArray;
    want.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
    want.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
    vkd_hlsl_set_clip_emulation(!g.has_clip);
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        g.has_d24s8 = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    }

    exts[next++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (g.props.apiVersion < VK_API_VERSION_1_3 || app.apiVersion < VK_API_VERSION_1_3) {
        exts[next++] = VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME;
        exts[next++] = VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME;
        exts[next++] = VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME;
    }
    dyn.dynamicRendering = VK_TRUE;
    hqr.hostQueryReset = VK_TRUE;
    dyn.pNext = &hqr;

    qci.queueFamilyIndex = g.qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    dci.pNext = &dyn;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = next;
    dci.ppEnabledExtensionNames = exts;
    dci.pEnabledFeatures = &want;
    if (vkCreateDevice(g.phys, &dci, NULL, &g.dev) != VK_SUCCESS) { VKD_LOG("cannot create the device\n"); return 0; }
    vkGetDeviceQueue(g.dev, g.qfam, 0, &g.queue);
    g.push_desc = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(g.dev, "vkCmdPushDescriptorSetKHR");
    g.begin_rendering = (PFN_vkCmdBeginRenderingKHR)vkGetDeviceProcAddr(g.dev, "vkCmdBeginRenderingKHR");
    g.end_rendering = (PFN_vkCmdEndRenderingKHR)vkGetDeviceProcAddr(g.dev, "vkCmdEndRenderingKHR");
    if (!g.begin_rendering) {
        g.begin_rendering = (PFN_vkCmdBeginRenderingKHR)vkGetDeviceProcAddr(g.dev, "vkCmdBeginRendering");
        g.end_rendering = (PFN_vkCmdEndRenderingKHR)vkGetDeviceProcAddr(g.dev, "vkCmdEndRendering");
    }
    if (!g.push_desc || !g.begin_rendering) { VKD_LOG("the device lacks push descriptors or dynamic rendering\n"); return 0; }

    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g.qfam;
    vkCreateCommandPool(g.dev, &pci, NULL, &g.pool);
    cai.commandPool = g.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = RING;
    vkAllocateCommandBuffers(g.dev, &cai, g.cmd);
    for (i = 0; i < RING; i++) {
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(g.dev, &fci, NULL, &g.fence[i]);
    }
    vkCreatePipelineCache(g.dev, &pcci, NULL, &g.pcache);
    g.serial = 1;
    g.completed = 0;
    begin_cmd();
    if (!create_dummies()) { VKD_LOG("cannot create placeholder resources\n"); return 0; }
    VKD_LOG("device %s, Vulkan %u.%u.%u: BC %s, clip distances %s, D24S8 %s\n", g.props.deviceName,
            VK_VERSION_MAJOR(g.props.apiVersion), VK_VERSION_MINOR(g.props.apiVersion),
            VK_VERSION_PATCH(g.props.apiVersion), g.has_bc ? "native" : "decoded on upload",
            g.has_clip ? "native" : "emulated", g.has_d24s8 ? "yes" : "no (D32S8)");
    vkd_present_init();
    return 1;
}

HRESULT D3D11CreateDevice(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                          const D3D_FEATURE_LEVEL *levels, UINT nlevels, UINT sdk, ID3D11Device **device,
                          D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context)
{
    (void)adapter; (void)type; (void)software; (void)flags; (void)levels; (void)nlevels; (void)sdk;
    static int failed;
    if (failed) return E_FAIL;
    if (!g.dev && !device_init()) {
        failed = 1;
        return E_FAIL;
    }
    if (device) { *device = &s_device_obj; s_device_obj.refs++; }
    if (context) { *context = &s_context_obj; s_context_obj.refs++; }
    if (level) *level = D3D_FEATURE_LEVEL_11_0;
    return S_OK;
}

HRESULT vkd_Device_GetDeviceRemovedReason(ID3D11Device *d) { (void)d; return S_OK; }
D3D_FEATURE_LEVEL vkd_Device_GetFeatureLevel(ID3D11Device *d) { (void)d; return D3D_FEATURE_LEVEL_11_0; }
HRESULT vkd_Device_CheckMultisampleQualityLevels(ID3D11Device *d, DXGI_FORMAT f, UINT samples, UINT *levels)
{
    (void)d; (void)f;
    *levels = samples <= 1 ? 1 : 0;     /* no MSAA yet */
    return S_OK;
}

/* ------------------------------------------------------------------------ */
/* DXGI                                                                     */
/* ------------------------------------------------------------------------ */
static VkdObject s_adapter_obj = { K_ADAPTER, 1, NULL };
static VkdObject s_factory_obj = { K_FACTORY, 1, NULL };
static VkdObject s_dxgidev_obj = { K_DXGIDEVICE, 1, NULL };

HRESULT vkd_QueryInterface(VkdObject *o, REFIID riid, void **out)
{
    *out = NULL;
    if (!o) return E_NOINTERFACE;
    if (riid == &IID_IDXGIDevice && o->kind == K_DEVICE) { *out = &s_dxgidev_obj; s_dxgidev_obj.refs++; return S_OK; }
    if ((riid == &IID_IDXGIFactory6 || riid == &IID_IDXGIFactory1) && o->kind == K_FACTORY) {
        *out = o; o->refs++; return S_OK;
    }
    if ((riid == &IID_IDXGIAdapter1 || riid == &IID_IDXGIAdapter3) && o->kind == K_ADAPTER) {
        *out = o; o->refs++; return S_OK;
    }
    if ((riid == &IID_ID3D11Texture2D || riid == &IID_IDXGIResource || riid == &IID_IDXGIKeyedMutex) &&
        o->kind == K_TEXTURE) {
        *out = o; o->refs++; return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT CreateDXGIFactory1(REFIID riid, void **factory) { (void)riid; *factory = &s_factory_obj; s_factory_obj.refs++; return S_OK; }
HRESULT vkd_Factory1_EnumAdapters1(IDXGIFactory1 *f, UINT i, IDXGIAdapter1 **out)
{
    (void)f;
    if (i) return (HRESULT)0x887A0002L;    /* DXGI_ERROR_NOT_FOUND */
    *out = &s_adapter_obj; s_adapter_obj.refs++;
    return S_OK;
}
HRESULT vkd_Factory6_EnumAdapterByGpuPreference(IDXGIFactory6 *f, UINT i, DXGI_GPU_PREFERENCE p, REFIID riid, void **out)
{
    (void)p; (void)riid;
    return vkd_Factory1_EnumAdapters1(f, i, (IDXGIAdapter1 **)out);
}
static void fill_desc_name(WCHAR *out, size_t n)
{
    const char *name = g.dev ? g.props.deviceName : "Vulkan";
    size_t i;
    for (i = 0; i + 1 < n && name[i]; i++) out[i] = (WCHAR)name[i];
    out[i] = 0;
}
HRESULT vkd_Adapter_GetDesc(IDXGIAdapter *a, DXGI_ADAPTER_DESC *d)
{
    (void)a;
    memset(d, 0, sizeof *d);
    fill_desc_name(d->Description, 128);
    d->VendorId = g.props.vendorID;
    d->DeviceId = g.props.deviceID;
    return S_OK;
}
HRESULT vkd_Adapter1_GetDesc1(IDXGIAdapter1 *a, DXGI_ADAPTER_DESC1 *d)
{
    (void)a;
    memset(d, 0, sizeof *d);
    fill_desc_name(d->Description, 128);
    d->VendorId = g.props.vendorID;
    d->DeviceId = g.props.deviceID;
    return S_OK;
}
HRESULT vkd_Adapter_CheckInterfaceSupport(IDXGIAdapter *a, REFIID riid, LARGE_INTEGER *version)
{
    (void)a; (void)riid;
    if (version) version->QuadPart = (LONGLONG)g.props.driverVersion;
    return S_OK;
}
HRESULT vkd_Adapter3_QueryVideoMemoryInfo(IDXGIAdapter3 *a, UINT node, DXGI_MEMORY_SEGMENT_GROUP grp,
                                          DXGI_QUERY_VIDEO_MEMORY_INFO *info)
{
    (void)a; (void)node; (void)grp;
    memset(info, 0, sizeof *info);
    return S_OK;
}
HRESULT vkd_DXGIDevice_GetAdapter(IDXGIDevice *d, IDXGIAdapter **out) { (void)d; *out = &s_adapter_obj; s_adapter_obj.refs++; return S_OK; }
/* The shared presentation texture: one process, one queue; the handle is the texture. */
HRESULT vkd_KeyedMutex_AcquireSync(IDXGIKeyedMutex *m, UINT64 key, DWORD ms) { (void)m; (void)key; (void)ms; return S_OK; }
HRESULT vkd_KeyedMutex_ReleaseSync(IDXGIKeyedMutex *m, UINT64 key) { (void)m; (void)key; return S_OK; }
HRESULT vkd_Resource_GetSharedHandle(IDXGIResource *r, HANDLE *h) { *h = (HANDLE)r; return S_OK; }

/* ------------------------------------------------------------------------ */
/* resource creation                                                        */
/* ------------------------------------------------------------------------ */
HRESULT vkd_Device_CreateBuffer(ID3D11Device *d, const D3D11_BUFFER_DESC *desc, const D3D11_SUBRESOURCE_DATA *init,
                                ID3D11Buffer **out)
{
    Buffer *b;
    (void)d;
    pthread_mutex_lock(&g.lock);
    b = (Buffer *)obj_new(sizeof *b, K_BUFFER, buffer_destroy);
    if (!b) { pthread_mutex_unlock(&g.lock); return E_OUTOFMEMORY; }
    b->desc = *desc;
    b->size = (desc->ByteWidth + 3) & ~3u;
    b->host = desc->Usage == D3D11_USAGE_DYNAMIC || desc->Usage == D3D11_USAGE_STAGING;
    if (!buf_version_create(b, &b->v[0])) { free(b); pthread_mutex_unlock(&g.lock); return E_OUTOFMEMORY; }
    b->nv = 1;
    pthread_mutex_unlock(&g.lock);
    if (init && init->pSysMem) {
        if (b->host) memcpy(b->v[0].ptr, init->pSysMem, desc->ByteWidth);
        else vkd_Ctx_UpdateSubresource(&s_context_obj, &b->o, 0, NULL, init->pSysMem, 0, 0);
    }
    if (out) *out = &b->o;
    else vkd_Release(&b->o);
    return S_OK;
}

static void tex_upload(Texture *t, UINT sub, const D3D11_BOX *box, const void *data, UINT pitch);

HRESULT vkd_Device_CreateTexture2D(ID3D11Device *d, const D3D11_TEXTURE2D_DESC *desc,
                                   const D3D11_SUBRESOURCE_DATA *init, ID3D11Texture2D **out)
{
    Texture *t;
    uint32_t i;
    (void)d;
    t = (Texture *)obj_new(sizeof *t, K_TEXTURE, texture_destroy);
    if (!t) return E_OUTOFMEMORY;
    t->desc = *desc;
    t->fmt = fmt_of(desc->Format);
    if (t->fmt.vk == VK_FORMAT_UNDEFINED) {
        VKD_LOG("texture format %d is not supported\n", (int)desc->Format);
        free(t);
        return E_INVALIDARG;
    }
    t->levels = desc->MipLevels ? desc->MipLevels : 1;
    if (!desc->MipLevels) {     /* a full chain */
        uint32_t m = desc->Width > desc->Height ? desc->Width : desc->Height;
        t->levels = 1;
        while (m > 1) { m >>= 1; t->levels++; }
    }
    t->layers = desc->ArraySize ? desc->ArraySize : 1;
    t->aspect = t->fmt.depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
    t->staging = desc->Usage == D3D11_USAGE_STAGING;
    if (t->levels * t->layers > 16 * 6) { free(t); return E_INVALIDARG; }

    if (t->staging) {
        /* laid out as D3D's staging memory would be: the format's own bytes (BC stays compressed;
         * depth as 32-bit D24S8 words), subresource after subresource */
        D3D11_BUFFER_DESC bd;
        uint32_t off = 0, l, m;
        for (l = 0; l < t->layers; l++)
            for (m = 0; m < t->levels; m++) {
                uint32_t w, h, row, rows, s = m + l * t->levels;
                sub_dims(t, s, &w, &h);
                level_layout(&t->fmt, w, h, &row, &rows);
                t->sub_off[s] = off; t->sub_row[s] = row; t->sub_rows[s] = rows;
                off += (row * rows + 15) & ~15u;
            }
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = off;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = desc->CPUAccessFlags;
        if (FAILED(vkd_Device_CreateBuffer(d, &bd, NULL, (ID3D11Buffer **)&t->host))) { free(t); return E_OUTOFMEMORY; }
    } else {
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        VkMemoryRequirements req;
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = t->fmt.vk;
        ci.extent.width = desc->Width;
        ci.extent.height = desc->Height;
        ci.extent.depth = 1;
        ci.mipLevels = t->levels;
        ci.arrayLayers = t->layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (desc->BindFlags & D3D11_BIND_RENDER_TARGET) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (t->fmt.depth) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (desc->BindFlags & D3D11_BIND_UNORDERED_ACCESS) ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (desc->MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        if (!t->fmt.depth && !t->fmt.bc) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        pthread_mutex_lock(&g.lock);
        if (vkCreateImage(g.dev, &ci, NULL, &t->img) != VK_SUCCESS) {
            pthread_mutex_unlock(&g.lock);
            VKD_LOG("image %ux%u format %d failed\n", desc->Width, desc->Height, (int)desc->Format);
            free(t);
            return E_OUTOFMEMORY;
        }
        vkGetImageMemoryRequirements(g.dev, t->img, &req);
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        if (vkAllocateMemory(g.dev, &ai, NULL, &t->mem) != VK_SUCCESS) {
            vkDestroyImage(g.dev, t->img, NULL);
            pthread_mutex_unlock(&g.lock);
            free(t);
            return E_OUTOFMEMORY;
        }
        vkBindImageMemory(g.dev, t->img, t->mem, 0);
        pthread_mutex_unlock(&g.lock);
        end_rendering();
        ib.srcAccessMask = 0;
        ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = t->img;
        ib.subresourceRange.aspectMask = t->aspect;
        ib.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
        ib.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
        vkCmdPipelineBarrier(cmdbuf(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                             0, NULL, 0, NULL, 1, &ib);
    }
    if (init)
        for (i = 0; i < t->levels * t->layers; i++)
            if (init[i].pSysMem) tex_upload(t, i, NULL, init[i].pSysMem, init[i].SysMemPitch);
    if (out) *out = &t->o;
    else vkd_Release(&t->o);
    return S_OK;
}

void vkd_Texture2D_GetDesc(ID3D11Texture2D *o, D3D11_TEXTURE2D_DESC *desc) { *desc = ((Texture *)o)->desc; }

/* ------------------------------------------------------------------------ */
/* views                                                                    */
/* ------------------------------------------------------------------------ */
static VkImageView make_view(Texture *t, VkImageViewType type, VkFormat f, VkImageAspectFlags aspect,
                             uint32_t mip, uint32_t nmip, uint32_t layer, uint32_t nlayer, int xalpha)
{
    VkImageViewCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    VkImageView v = VK_NULL_HANDLE;
    ci.image = t->img;
    ci.viewType = type;
    ci.format = f;
    ci.components.r = ci.components.g = ci.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
    ci.components.a = xalpha ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_IDENTITY;
    ci.subresourceRange.aspectMask = aspect;
    ci.subresourceRange.baseMipLevel = mip;
    ci.subresourceRange.levelCount = nmip;
    ci.subresourceRange.baseArrayLayer = layer;
    ci.subresourceRange.layerCount = nlayer;
    if (vkCreateImageView(g.dev, &ci, NULL, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    return v;
}

HRESULT vkd_Device_CreateShaderResourceView(ID3D11Device *d, ID3D11Resource *r,
                                            const D3D11_SHADER_RESOURCE_VIEW_DESC *desc,
                                            ID3D11ShaderResourceView **out)
{
    View *v = (View *)obj_new(sizeof *v, K_SRV, view_destroy);
    (void)d;
    if (!v) return E_OUTOFMEMORY;
    v->res = r; r->refs++;
    pthread_mutex_lock(&g.lock);
    if (r->kind == K_TEXTURE) {
        Texture *t = (Texture *)r;
        Fmt f = desc ? fmt_of(desc->Format ? desc->Format : t->desc.Format) : t->fmt;
        uint32_t mip = 0, nmip = t->levels;
        int cube = (t->desc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) &&
                   (!desc || desc->ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE);
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        if (desc) v->desc = *desc;
        else { v->desc.Format = t->desc.Format; v->desc.ViewDimension = cube ? D3D11_SRV_DIMENSION_TEXTURECUBE
                                                                              : D3D11_SRV_DIMENSION_TEXTURE2D; }
        if (desc && desc->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
            mip = desc->Texture2D.MostDetailedMip;
            nmip = desc->Texture2D.MipLevels == (UINT)-1 ? t->levels - mip : desc->Texture2D.MipLevels;
        } else if (desc && desc->ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE) {
            mip = desc->TextureCube.MostDetailedMip;
            nmip = desc->TextureCube.MipLevels == (UINT)-1 ? t->levels - mip : desc->TextureCube.MipLevels;
        }
        if (t->fmt.depth)
            aspect = desc && desc->Format == DXGI_FORMAT_X24_TYPELESS_G8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT
                                                                              : VK_IMAGE_ASPECT_DEPTH_BIT;
        v->format = t->fmt.depth ? t->fmt.vk : f.vk;
        v->aspect = aspect;
        v->view = make_view(t, cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D, v->format, aspect, mip, nmip,
                            0, cube ? 6 : 1, f.xalpha);
    } else {
        Buffer *b = (Buffer *)r;
        if (desc) v->desc = *desc;
        if (desc && desc->ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX && (desc->BufferEx.Flags & D3D11_BUFFEREX_SRV_FLAG_RAW)) {
            v->raw_offset = desc->BufferEx.FirstElement * 4;
            v->raw_size = desc->BufferEx.NumElements * 4;
        } else if (desc) {
            VkBufferViewCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
            Fmt f = fmt_of(desc->Format);
            ci.buffer = buf_cur(b)->buf;
            ci.format = f.vk;
            ci.offset = (VkDeviceSize)desc->Buffer.FirstElement * f.bpp;
            ci.range = (VkDeviceSize)desc->Buffer.NumElements * f.bpp;
            vkCreateBufferView(g.dev, &ci, NULL, &v->texel);
        }
    }
    pthread_mutex_unlock(&g.lock);
    *out = &v->o;
    return S_OK;
}

void vkd_SRV_GetResource(ID3D11ShaderResourceView *o, ID3D11Resource **out) { View *v = (View *)o; *out = v->res; v->res->refs++; }
void vkd_SRV_GetDesc(ID3D11ShaderResourceView *o, D3D11_SHADER_RESOURCE_VIEW_DESC *desc) { *desc = ((View *)o)->desc; }

HRESULT vkd_Device_CreateRenderTargetView(ID3D11Device *d, ID3D11Resource *r,
                                          const D3D11_RENDER_TARGET_VIEW_DESC *desc, ID3D11RenderTargetView **out)
{
    Texture *t = (Texture *)r;
    View *v = (View *)obj_new(sizeof *v, K_RTV, view_destroy);
    Fmt f;
    (void)d;
    if (!v) return E_OUTOFMEMORY;
    v->res = r; r->refs++;
    f = desc && desc->Format ? fmt_of(desc->Format) : t->fmt;
    v->mip = desc && desc->ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D ? desc->Texture2D.MipSlice : 0;
    v->format = f.vk;
    v->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    pthread_mutex_lock(&g.lock);
    v->view = make_view(t, VK_IMAGE_VIEW_TYPE_2D, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, v->mip, 1, 0, 1, 0);
    pthread_mutex_unlock(&g.lock);
    *out = &v->o;
    return v->view ? S_OK : E_FAIL;
}

HRESULT vkd_Device_CreateDepthStencilView(ID3D11Device *d, ID3D11Resource *r,
                                          const D3D11_DEPTH_STENCIL_VIEW_DESC *desc, ID3D11DepthStencilView **out)
{
    Texture *t = (Texture *)r;
    View *v = (View *)obj_new(sizeof *v, K_DSV, view_destroy);
    (void)d; (void)desc;
    if (!v) return E_OUTOFMEMORY;
    v->res = r; r->refs++;
    v->format = t->fmt.vk;
    v->aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    pthread_mutex_lock(&g.lock);
    v->view = make_view(t, VK_IMAGE_VIEW_TYPE_2D, t->fmt.vk, v->aspect, 0, 1, 0, 1, 0);
    pthread_mutex_unlock(&g.lock);
    *out = &v->o;
    return v->view ? S_OK : E_FAIL;
}

HRESULT vkd_Device_CreateUnorderedAccessView(ID3D11Device *d, ID3D11Resource *r,
                                             const D3D11_UNORDERED_ACCESS_VIEW_DESC *desc,
                                             ID3D11UnorderedAccessView **out)
{
    View *v = (View *)obj_new(sizeof *v, K_UAV, view_destroy);
    (void)d;
    if (!v) return E_OUTOFMEMORY;
    v->res = r; r->refs++;
    if (r->kind == K_TEXTURE) {
        Texture *t = (Texture *)r;
        Fmt f = desc && desc->Format ? fmt_of(desc->Format) : t->fmt;
        uint32_t mip = 0, layer = 0, nl = 1;
        if (desc && desc->ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2DARRAY) {
            mip = desc->Texture2DArray.MipSlice; layer = desc->Texture2DArray.FirstArraySlice;
            nl = desc->Texture2DArray.ArraySize;
        } else if (desc && desc->ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D)
            mip = desc->Texture2D.MipSlice;
        v->format = f.vk;
        pthread_mutex_lock(&g.lock);
        v->view = make_view(t, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, f.vk,
                            VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, layer, nl, 0);
        pthread_mutex_unlock(&g.lock);
    } else if (desc) {
        v->raw_offset = desc->Buffer.FirstElement * 4;
        v->raw_size = desc->Buffer.NumElements * 4;
    }
    *out = &v->o;
    return S_OK;
}

/* ------------------------------------------------------------------------ */
/* shaders, layouts, states                                                 */
/* ------------------------------------------------------------------------ */
static HRESULT create_shader(const void *code, SIZE_T n, uint32_t stage, VkdObject **out)
{
    const VkdShaderBlob *b = (const VkdShaderBlob *)code;
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    Shader *s;
    if (!code || n < sizeof *b || b->magic != VKD_SHADER_MAGIC || b->info.stage != stage) return E_INVALIDARG;
    s = (Shader *)obj_new(sizeof *s, K_SHADER, shader_destroy);
    if (!s) return E_OUTOFMEMORY;
    s->info = b->info;
    ci.codeSize = (size_t)b->nwords * 4;
    ci.pCode = b->words;
    pthread_mutex_lock(&g.lock);
    s->id = s_next_id++;
    if (vkCreateShaderModule(g.dev, &ci, NULL, &s->mod) != VK_SUCCESS) {
        pthread_mutex_unlock(&g.lock);
        free(s);
        return E_FAIL;
    }
    pthread_mutex_unlock(&g.lock);
    *out = &s->o;
    return S_OK;
}

HRESULT vkd_Device_CreateVertexShader(ID3D11Device *d, const void *code, SIZE_T n, void *l, ID3D11VertexShader **out)
{ (void)d; (void)l; return create_shader(code, n, VKD_STAGE_VS, out); }
HRESULT vkd_Device_CreatePixelShader(ID3D11Device *d, const void *code, SIZE_T n, void *l, ID3D11PixelShader **out)
{ (void)d; (void)l; return create_shader(code, n, VKD_STAGE_PS, out); }
HRESULT vkd_Device_CreateGeometryShader(ID3D11Device *d, const void *code, SIZE_T n, void *l, ID3D11GeometryShader **out)
{ (void)d; (void)l; return g.has_geom ? create_shader(code, n, VKD_STAGE_GS, out) : E_NOTIMPL; }
HRESULT vkd_Device_CreateComputeShader(ID3D11Device *d, const void *code, SIZE_T n, void *l, ID3D11ComputeShader **out)
{ (void)d; (void)l; return create_shader(code, n, VKD_STAGE_CS, out); }

/* Stream output (vertex readback) is not done yet: the renderer falls back without it. */
HRESULT vkd_Device_CreateGeometryShaderWithStreamOutput(ID3D11Device *d, const void *code, SIZE_T n,
                                                        const D3D11_SO_DECLARATION_ENTRY *decl, UINT ndecl,
                                                        const UINT *strides, UINT nstrides, UINT rasterized,
                                                        void *l, ID3D11GeometryShader **out)
{
    (void)d; (void)code; (void)n; (void)decl; (void)ndecl; (void)strides; (void)nstrides; (void)rasterized; (void)l;
    *out = NULL;
    return E_NOTIMPL;
}

HRESULT vkd_Device_CreateInputLayout(ID3D11Device *d, const D3D11_INPUT_ELEMENT_DESC *el, UINT n,
                                     const void *code, SIZE_T ncode, ID3D11InputLayout **out)
{
    const VkdShaderBlob *b = (const VkdShaderBlob *)code;
    InputLayout *il;
    UINT i, k;
    (void)d; (void)ncode;
    if (!b || b->magic != VKD_SHADER_MAGIC || n > 16) return E_INVALIDARG;
    il = (InputLayout *)obj_new(sizeof *il, K_IL, NULL);
    if (!il) return E_OUTOFMEMORY;
    il->n = 0;
    for (i = 0; i < n; i++) {
        char name[40];
        snprintf(name, sizeof name, "%s%u", el[i].SemanticName, el[i].SemanticIndex);
        for (k = 0; k < b->info.ninputs; k++)
            if (!strcasecmp(b->info.inputs[k].semantic, name)) break;
        if (k == b->info.ninputs) continue;     /* the shader does not read it */
        il->el[il->n] = el[i];
        snprintf(il->names[il->n], sizeof il->names[0], "%s", name);
        il->el[il->n].SemanticName = il->names[il->n];
        il->location[il->n] = b->info.inputs[k].location;
        il->n++;
    }
    {   /* D3D allows APPEND_ALIGNED offsets: resolve them per slot */
        uint32_t next[16] = {0};
        for (i = 0; i < il->n; i++) {
            UINT slot = il->el[i].InputSlot & 15;
            if (il->el[i].AlignedByteOffset == D3D11_APPEND_ALIGNED_ELEMENT) il->el[i].AlignedByteOffset = next[slot];
            next[slot] = il->el[i].AlignedByteOffset + fmt_of(il->el[i].Format).bpp;
        }
    }
    pthread_mutex_lock(&g.lock);
    il->id = s_next_id++;
    pthread_mutex_unlock(&g.lock);
    *out = &il->o;
    return S_OK;
}

HRESULT vkd_Device_CreateBlendState(ID3D11Device *d, const D3D11_BLEND_DESC *desc, ID3D11BlendState **out)
{
    BlendState *s = (BlendState *)obj_new(sizeof *s, K_BLEND, NULL);
    (void)d;
    if (!s) return E_OUTOFMEMORY;
    s->d = *desc;
    pthread_mutex_lock(&g.lock); s->id = s_next_id++; pthread_mutex_unlock(&g.lock);
    *out = &s->o;
    return S_OK;
}
HRESULT vkd_Device_CreateDepthStencilState(ID3D11Device *d, const D3D11_DEPTH_STENCIL_DESC *desc,
                                           ID3D11DepthStencilState **out)
{
    DepthState *s = (DepthState *)obj_new(sizeof *s, K_DSS, NULL);
    (void)d;
    if (!s) return E_OUTOFMEMORY;
    s->d = *desc;
    pthread_mutex_lock(&g.lock); s->id = s_next_id++; pthread_mutex_unlock(&g.lock);
    *out = &s->o;
    return S_OK;
}
HRESULT vkd_Device_CreateRasterizerState(ID3D11Device *d, const D3D11_RASTERIZER_DESC *desc, ID3D11RasterizerState **out)
{
    RasterState *s = (RasterState *)obj_new(sizeof *s, K_RS, NULL);
    (void)d;
    if (!s) return E_OUTOFMEMORY;
    s->d = *desc;
    pthread_mutex_lock(&g.lock); s->id = s_next_id++; pthread_mutex_unlock(&g.lock);
    *out = &s->o;
    return S_OK;
}

static VkSamplerAddressMode map_addr(D3D11_TEXTURE_ADDRESS_MODE m)
{
    switch (m) {
    case D3D11_TEXTURE_ADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3D11_TEXTURE_ADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3D11_TEXTURE_ADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3D11_TEXTURE_ADDRESS_MIRROR_ONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

static VkCompareOp map_cmp(D3D11_COMPARISON_FUNC f)
{
    switch (f) {
    case D3D11_COMPARISON_NEVER: return VK_COMPARE_OP_NEVER;
    case D3D11_COMPARISON_LESS: return VK_COMPARE_OP_LESS;
    case D3D11_COMPARISON_EQUAL: return VK_COMPARE_OP_EQUAL;
    case D3D11_COMPARISON_LESS_EQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case D3D11_COMPARISON_GREATER: return VK_COMPARE_OP_GREATER;
    case D3D11_COMPARISON_NOT_EQUAL: return VK_COMPARE_OP_NOT_EQUAL;
    case D3D11_COMPARISON_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

HRESULT vkd_Device_CreateSamplerState(ID3D11Device *d, const D3D11_SAMPLER_DESC *desc, ID3D11SamplerState **out)
{
    SamplerState *s = (SamplerState *)obj_new(sizeof *s, K_SAMPLER, sampler_destroy);
    VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    uint32_t f = (uint32_t)desc->Filter;
    (void)d;
    if (!s) return E_OUTOFMEMORY;
    s->d = *desc;
    ci.minFilter = ((f >> 4) & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.magFilter = ((f >> 2) & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = (f & 1) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (f & 0x40) {
        ci.minFilter = ci.magFilter = VK_FILTER_LINEAR;
        ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        ci.anisotropyEnable = g.has_aniso && desc->MaxAnisotropy > 1;
        ci.maxAnisotropy = (float)desc->MaxAnisotropy;
        if (ci.maxAnisotropy > g.props.limits.maxSamplerAnisotropy) ci.maxAnisotropy = g.props.limits.maxSamplerAnisotropy;
    }
    ci.addressModeU = map_addr(desc->AddressU);
    ci.addressModeV = map_addr(desc->AddressV);
    ci.addressModeW = map_addr(desc->AddressW);
    ci.mipLodBias = desc->MipLODBias;
    ci.compareEnable = (f & 0x80) != 0;
    ci.compareOp = map_cmp(desc->ComparisonFunc);
    ci.minLod = desc->MinLOD;
    ci.maxLod = desc->MaxLOD;
    {   /* the four Vulkan border colours nearest to D3D's arbitrary one */
        const float *b = desc->BorderColor;
        ci.borderColor = b[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                       : (b[0] + b[1] + b[2] > 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                                    : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
    }
    pthread_mutex_lock(&g.lock);
    if (vkCreateSampler(g.dev, &ci, NULL, &s->s) != VK_SUCCESS) {
        pthread_mutex_unlock(&g.lock);
        free(s);
        return E_FAIL;
    }
    pthread_mutex_unlock(&g.lock);
    *out = &s->o;
    return S_OK;
}

/* ------------------------------------------------------------------------ */
/* placeholders                                                             */
/* ------------------------------------------------------------------------ */
static int create_dummies(void)
{
    D3D11_BUFFER_DESC bd;
    D3D11_TEXTURE2D_DESC td;
    static const uint32_t zero[6 * 4] = {0};
    Buffer *b;
    Texture *t;
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkBufferViewCreateInfo bvi = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
    D3D11_SUBRESOURCE_DATA init[6];
    int i;

    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 65536;
    bd.Usage = D3D11_USAGE_DEFAULT;
    if (FAILED(vkd_Device_CreateBuffer(&s_device_obj, &bd, NULL, (ID3D11Buffer **)&b))) return 0;
    g.dummy_buf = b->v[0].buf;
    memset(&td, 0, sizeof td);
    td.Width = td.Height = 1;
    td.MipLevels = 1;
    td.ArraySize = 6;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    for (i = 0; i < 6; i++) { init[i].pSysMem = zero; init[i].SysMemPitch = 4; init[i].SysMemSlicePitch = 4; }
    if (FAILED(vkd_Device_CreateTexture2D(&s_device_obj, &td, init, (ID3D11Texture2D **)&t))) return 0;
    g.dummy_img = t->img;
    g.dummy_view = make_view(t, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    g.dummy_cube_view = make_view(t, VK_IMAGE_VIEW_TYPE_CUBE, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6, 0);
    g.dummy_storage_view = g.dummy_view;
    bvi.buffer = g.dummy_buf;
    bvi.format = VK_FORMAT_R32_UINT;
    bvi.range = VK_WHOLE_SIZE;
    vkCreateBufferView(g.dev, &bvi, NULL, &g.dummy_texel);
    vkCreateSampler(g.dev, &sci, NULL, &g.dummy_sampler);
    return g.dummy_view && g.dummy_sampler;
}

/* ------------------------------------------------------------------------ */
/* rendering                                                                */
/* ------------------------------------------------------------------------ */
static void query_resume(void);

static void end_rendering(void)
{
    if (!cx.rendering) return;
    query_suspend();
    g.end_rendering(g.cmd[g.slot]);
    cx.rendering = 0;
}

static Texture *view_tex(View *v) { return v ? (Texture *)v->res : NULL; }

/* Begins rendering into the bound targets when it is not already. */
static int begin_rendering(void)
{
    VkRenderingInfoKHR ri = { VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
    VkRenderingAttachmentInfoKHR ca[8], da, sa;
    int i, n = 0;
    uint32_t w = 0, h = 0;
    if (cx.rendering) return 1;
    for (i = 0; i < cx.nrtv; i++) {
        memset(&ca[n], 0, sizeof ca[n]);
        ca[n].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR;
        if (cx.rtv[i]) {
            Texture *t = view_tex(cx.rtv[i]);
            uint32_t tw = t->desc.Width >> cx.rtv[i]->mip, th = t->desc.Height >> cx.rtv[i]->mip;
            ca[n].imageView = cx.rtv[i]->view;
            ca[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            ca[n].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            ca[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (!w || tw < w) w = tw;
            if (!h || th < h) h = th;
            t->gpu_write = t->busy = g.serial;
        }
        n++;
    }
    memset(&da, 0, sizeof da);
    da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR;
    sa = da;
    if (cx.dsv) {
        Texture *t = view_tex(cx.dsv);
        da.imageView = cx.dsv->view;
        da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        sa = da;
        if (!w || t->desc.Width < w) w = t->desc.Width;
        if (!h || t->desc.Height < h) h = t->desc.Height;
        t->gpu_write = t->busy = g.serial;
    }
    if (!w || !h) return 0;
    full_barrier();
    ri.renderArea.extent.width = w;
    ri.renderArea.extent.height = h;
    ri.layerCount = 1;
    ri.colorAttachmentCount = (uint32_t)n;
    ri.pColorAttachments = ca;
    ri.pDepthAttachment = cx.dsv ? &da : NULL;
    ri.pStencilAttachment = cx.dsv ? &sa : NULL;
    g.begin_rendering(cmdbuf(), &ri);
    cx.rendering = 1;
    vkd_st.passes++;
    cx.r_w = w;
    cx.r_h = h;
    query_resume();
    return 1;
}

/* Anything that cannot happen inside rendering: ends it and orders it after what came before. */
static VkCommandBuffer outside(int why)
{
    if (cx.rendering) vkd_st.broke[why]++;
    vkd_st.outside[why]++;
    end_rendering();
    full_barrier();
    return cmdbuf();
}

/* ------------------------------------------------------------------------ */
/* pipelines                                                                */
/* ------------------------------------------------------------------------ */
typedef struct {
    uint64_t sh[3], il, rs, dss, blend;
    uint32_t strides[8];
    uint32_t topo;
    uint32_t color_fmt[8], ncolor, depth_fmt;
} PipeKey;

typedef struct PipeEntry { struct PipeEntry *next; PipeKey key; VkPipeline pipe; VkPipelineLayout layout;
                           VkDescriptorSetLayout dsl; VkdShaderBinding bind[VKD_MAX_BINDINGS * 3]; uint32_t nbind; } PipeEntry;

#define PIPE_HASH 4096
static PipeEntry *s_pipes[PIPE_HASH];

static uint32_t key_hash(const void *k, size_t n)
{
    const uint8_t *b = (const uint8_t *)k;
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

static VkBlendFactor map_blend(D3D11_BLEND b)
{
    switch (b) {
    case D3D11_BLEND_ZERO: return VK_BLEND_FACTOR_ZERO;
    case D3D11_BLEND_ONE: return VK_BLEND_FACTOR_ONE;
    case D3D11_BLEND_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D11_BLEND_INV_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D11_BLEND_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D11_BLEND_INV_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D11_BLEND_DEST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D11_BLEND_INV_DEST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D11_BLEND_DEST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case D3D11_BLEND_INV_DEST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D11_BLEND_SRC_ALPHA_SAT: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D11_BLEND_BLEND_FACTOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D11_BLEND_INV_BLEND_FACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return VK_BLEND_FACTOR_ONE;
    }
}
static VkBlendFactor map_blend_alpha(D3D11_BLEND b)
{
    if (b == D3D11_BLEND_BLEND_FACTOR) return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    if (b == D3D11_BLEND_INV_BLEND_FACTOR) return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    return map_blend(b);
}
static VkBlendOp map_blend_op(D3D11_BLEND_OP o)
{
    switch (o) {
    case D3D11_BLEND_OP_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
    case D3D11_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3D11_BLEND_OP_MIN: return VK_BLEND_OP_MIN;
    case D3D11_BLEND_OP_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}
static VkStencilOp map_sop(D3D11_STENCIL_OP o)
{
    switch (o) {
    case D3D11_STENCIL_OP_ZERO: return VK_STENCIL_OP_ZERO;
    case D3D11_STENCIL_OP_REPLACE: return VK_STENCIL_OP_REPLACE;
    case D3D11_STENCIL_OP_INCR_SAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case D3D11_STENCIL_OP_DECR_SAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case D3D11_STENCIL_OP_INVERT: return VK_STENCIL_OP_INVERT;
    case D3D11_STENCIL_OP_INCR: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case D3D11_STENCIL_OP_DECR: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}
static VkStencilOpState map_face(const D3D11_DEPTH_STENCILOP_DESC *f, const D3D11_DEPTH_STENCIL_DESC *d)
{
    VkStencilOpState s;
    s.failOp = map_sop(f->StencilFailOp);
    s.passOp = map_sop(f->StencilPassOp);
    s.depthFailOp = map_sop(f->StencilDepthFailOp);
    s.compareOp = map_cmp(f->StencilFunc);
    s.compareMask = d->StencilReadMask;
    s.writeMask = d->StencilWriteMask;
    s.reference = 0;
    return s;
}

static VkFormat vertex_format(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case DXGI_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
    case DXGI_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case DXGI_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case DXGI_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
    case DXGI_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
    case DXGI_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
    case DXGI_FORMAT_R16G16_SINT: return VK_FORMAT_R16G16_SINT;
    case DXGI_FORMAT_R16_SINT: return VK_FORMAT_R16_SINT;
    case DXGI_FORMAT_R8G8_UINT: return VK_FORMAT_R8G8_UINT;
    case DXGI_FORMAT_R8_UINT: return VK_FORMAT_R8_UINT;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

static int add_bindings(PipeEntry *pe, const Shader *s, VkShaderStageFlags *flags_of)
{
    uint32_t i, k;
    if (!s) return 1;
    for (i = 0; i < s->info.nbindings; i++) {
        for (k = 0; k < pe->nbind; k++)
            if (pe->bind[k].binding == s->info.bindings[i].binding) break;
        if (k == pe->nbind) {
            if (pe->nbind >= VKD_MAX_BINDINGS * 3) return 0;
            pe->bind[pe->nbind++] = s->info.bindings[i];
        }
    }
    (void)flags_of;
    return 1;
}

static VkDescriptorType desc_type(uint32_t kind)
{
    switch (kind) {
    case VKD_DESC_UBO: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case VKD_DESC_SAMPLER: return VK_DESCRIPTOR_TYPE_SAMPLER;
    case VKD_DESC_IMAGE: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case VKD_DESC_TEXEL: return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    case VKD_DESC_SSBO: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case VKD_DESC_STORAGE_IMAGE: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    default: return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    }
}

static int make_layout(PipeEntry *pe, VkShaderStageFlags stages)
{
    VkDescriptorSetLayoutBinding b[VKD_MAX_BINDINGS * 3];
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkPipelineLayoutCreateInfo pci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    uint32_t i;
    for (i = 0; i < pe->nbind; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].binding = pe->bind[i].binding;
        b[i].descriptorType = desc_type(pe->bind[i].kind);
        b[i].descriptorCount = pe->bind[i].count;
        b[i].stageFlags = stages;
    }
    dci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    dci.bindingCount = pe->nbind;
    dci.pBindings = b;
    if (vkCreateDescriptorSetLayout(g.dev, &dci, NULL, &pe->dsl) != VK_SUCCESS) return 0;
    pci.setLayoutCount = 1;
    pci.pSetLayouts = &pe->dsl;
    return vkCreatePipelineLayout(g.dev, &pci, NULL, &pe->layout) == VK_SUCCESS;
}

static PipeEntry *get_pipeline(void)
{
    PipeKey k;
    PipeEntry *pe;
    uint32_t h, i;
    Shader *vs = cx.sh[VKD_STAGE_VS], *gs = cx.sh[VKD_STAGE_GS], *ps = cx.sh[VKD_STAGE_PS];
    if (!vs) return NULL;
    memset(&k, 0, sizeof k);
    k.sh[0] = vs->id; k.sh[1] = gs ? gs->id : 0; k.sh[2] = ps ? ps->id : 0;
    k.il = cx.il ? cx.il->id : 0;
    k.rs = cx.rs ? cx.rs->id : 0;
    k.dss = cx.dss ? cx.dss->id : 0;
    k.blend = cx.blend ? cx.blend->id : 0;
    for (i = 0; i < 8; i++) k.strides[i] = cx.vb[i].stride;
    k.topo = cx.topo;
    k.ncolor = (uint32_t)cx.nrtv;
    for (i = 0; i < (uint32_t)cx.nrtv; i++) k.color_fmt[i] = cx.rtv[i] ? cx.rtv[i]->format : 0;
    k.depth_fmt = cx.dsv ? cx.dsv->format : 0;
    h = key_hash(&k, sizeof k) & (PIPE_HASH - 1);
    for (pe = s_pipes[h]; pe; pe = pe->next)
        if (!memcmp(&pe->key, &k, sizeof k)) return pe;

    pe = (PipeEntry *)calloc(1, sizeof *pe);
    if (!pe) return NULL;
    pe->key = k;
    add_bindings(pe, vs, NULL);
    add_bindings(pe, gs, NULL);
    add_bindings(pe, ps, NULL);
    if (!make_layout(pe, VK_SHADER_STAGE_ALL_GRAPHICS)) { free(pe); return NULL; }
    {
        VkPipelineShaderStageCreateInfo st[3];
        VkVertexInputBindingDescription vb[16];
        VkVertexInputAttributeDescription va[16];
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        VkPipelineColorBlendAttachmentState cba[8];
        VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                 VK_DYNAMIC_STATE_STENCIL_REFERENCE };
        VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        VkPipelineRenderingCreateInfoKHR rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
        VkFormat cf[8];
        VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        VkPipelineRasterizationDepthClipStateCreateInfoEXT dclip = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT };
        uint32_t nst = 0, nvb = 0, nva = 0, used = 0;
        const D3D11_RASTERIZER_DESC *rd = cx.rs ? &cx.rs->d : NULL;
        const D3D11_DEPTH_STENCIL_DESC *dd = cx.dss ? &cx.dss->d : NULL;
        const D3D11_BLEND_DESC *bd = cx.blend ? &cx.blend->d : NULL;
        Shader *list[3] = { vs, gs, ps };
        static const VkShaderStageFlagBits bits[3] = { VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                                                        VK_SHADER_STAGE_FRAGMENT_BIT };
        (void)dclip;
        for (i = 0; i < 3; i++) {
            if (!list[i]) continue;
            memset(&st[nst], 0, sizeof st[nst]);
            st[nst].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            st[nst].stage = bits[i];
            st[nst].module = list[i]->mod;
            st[nst].pName = i == 0 ? "vs_main" : i == 1 ? "gs_main" : "ps_main";
            nst++;
        }
        /* glslang names the SPIR-V entry point after the HLSL one; the renderer's are vs_main / gs_main /
         * ps_main except the helpers', which the shader blob does not record yet: see VKD_ENTRY below */
        for (i = 0; i < nst; i++) st[i].pName = "main";
        if (cx.il)
            for (i = 0; i < cx.il->n; i++) {
                UINT slot = cx.il->el[i].InputSlot & 15;
                va[nva].location = cx.il->location[i];
                va[nva].binding = slot;
                va[nva].format = vertex_format(cx.il->el[i].Format);
                va[nva].offset = cx.il->el[i].AlignedByteOffset;
                nva++;
                used |= 1u << slot;
            }
        for (i = 0; i < 16; i++)
            if (used & (1u << i)) {
                vb[nvb].binding = i;
                vb[nvb].stride = i < 8 ? k.strides[i] : cx.vb[i].stride;
                vb[nvb].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
                nvb++;
            }
        vi.vertexBindingDescriptionCount = nvb;
        vi.pVertexBindingDescriptions = vb;
        vi.vertexAttributeDescriptionCount = nva;
        vi.pVertexAttributeDescriptions = va;
        ia.topology = k.topo == D3D11_PRIMITIVE_TOPOLOGY_POINTLIST ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                    : k.topo == D3D11_PRIMITIVE_TOPOLOGY_LINELIST ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                    : k.topo == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP ? VK_PRIMITIVE_TOPOLOGY_LINE_STRIP
                    : k.topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                    : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        vps.viewportCount = 1;
        vps.scissorCount = 1;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = !rd || rd->CullMode == D3D11_CULL_BACK ? VK_CULL_MODE_BACK_BIT
                    : rd->CullMode == D3D11_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
        rs.frontFace = rd && rd->FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
        rs.depthClampEnable = rd && !rd->DepthClipEnable && g.has_depth_clamp;
        rs.depthBiasEnable = rd && (rd->DepthBias || rd->SlopeScaledDepthBias != 0.0f);
        rs.depthBiasConstantFactor = rd ? (float)rd->DepthBias : 0.0f;
        rs.depthBiasClamp = rd ? rd->DepthBiasClamp : 0.0f;
        rs.depthBiasSlopeFactor = rd ? rd->SlopeScaledDepthBias : 0.0f;
        rs.lineWidth = 1.0f;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        if (dd) {
            ds.depthTestEnable = dd->DepthEnable;
            ds.depthWriteEnable = dd->DepthEnable && dd->DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
            ds.depthCompareOp = map_cmp(dd->DepthFunc);
            ds.stencilTestEnable = dd->StencilEnable;
            ds.front = map_face(&dd->FrontFace, dd);
            ds.back = map_face(&dd->BackFace, dd);
        } else {
            ds.depthTestEnable = VK_TRUE;
            ds.depthWriteEnable = VK_TRUE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS;
        }
        if (!k.depth_fmt) { ds.depthTestEnable = ds.depthWriteEnable = ds.stencilTestEnable = VK_FALSE; }
        for (i = 0; i < k.ncolor; i++) {
            const D3D11_RENDER_TARGET_BLEND_DESC *t = bd ? &bd->RenderTarget[bd->IndependentBlendEnable ? i : 0] : NULL;
            memset(&cba[i], 0, sizeof cba[i]);
            cba[i].colorWriteMask = t ? t->RenderTargetWriteMask : 0xF;
            if (t && t->BlendEnable) {
                cba[i].blendEnable = VK_TRUE;
                cba[i].srcColorBlendFactor = map_blend(t->SrcBlend);
                cba[i].dstColorBlendFactor = map_blend(t->DestBlend);
                cba[i].colorBlendOp = map_blend_op(t->BlendOp);
                cba[i].srcAlphaBlendFactor = map_blend_alpha(t->SrcBlendAlpha);
                cba[i].dstAlphaBlendFactor = map_blend_alpha(t->DestBlendAlpha);
                cba[i].alphaBlendOp = map_blend_op(t->BlendOpAlpha);
            }
            cf[i] = k.color_fmt[i] ? (VkFormat)k.color_fmt[i] : VK_FORMAT_UNDEFINED;
        }
        cb.attachmentCount = k.ncolor;
        cb.pAttachments = cba;
        dy.dynamicStateCount = 4;
        dy.pDynamicStates = dyn;
        rci.colorAttachmentCount = k.ncolor;
        rci.pColorAttachmentFormats = cf;
        rci.depthAttachmentFormat = (VkFormat)k.depth_fmt;
        rci.stencilAttachmentFormat = (VkFormat)k.depth_fmt;
        pci.pNext = &rci;
        pci.stageCount = nst;
        pci.pStages = st;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vps;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dy;
        pci.layout = pe->layout;
        {
            static unsigned made, failed;
            VkResult r = vkCreateGraphicsPipelines(g.dev, g.pcache, 1, &pci, NULL, &pe->pipe);
            if (r != VK_SUCCESS) {
                if (failed++ < 8)
                    VKD_LOG("pipeline creation failed (%d): stages %u, inputs %u, colour %u, depth %u\n", (int)r, nst,
                            nva, k.ncolor, k.depth_fmt);
                pe->pipe = VK_NULL_HANDLE;
            } else if (vkd_st.pipes++, (++made & (made - 1)) == 0)
                VKD_LOG("%u pipelines made, %u failed\n", made, failed);
        }
    }
    pe->next = s_pipes[h];
    s_pipes[h] = pe;
    return pe;
}

/* ------------------------------------------------------------------------ */
/* descriptors                                                              */
/* ------------------------------------------------------------------------ */
static void mark_buffer(Buffer *b) { if (b) buf_cur(b)->busy = g.serial; }
static void mark_view(View *v)
{
    if (!v) return;
    if (v->res->kind == K_TEXTURE) ((Texture *)v->res)->busy = g.serial;
    else mark_buffer((Buffer *)v->res);
}

static void push_descriptors(VkPipelineBindPoint point, VkPipelineLayout layout, const VkdShaderBinding *bind,
                             uint32_t nbind)
{
    VkWriteDescriptorSet w[VKD_MAX_BINDINGS * 3];
    VkDescriptorBufferInfo bi[VKD_MAX_BINDINGS * 3];
    VkDescriptorImageInfo ii[VKD_MAX_BINDINGS * 3];
    VkBufferView tv[VKD_MAX_BINDINGS * 3];
    uint32_t i, n = 0;
    for (i = 0; i < nbind; i++) {
        uint32_t b = bind[i].binding, stage, reg;
        if (point == VK_PIPELINE_BIND_POINT_COMPUTE) { stage = VKD_STAGE_CS; reg = b; }
        else { stage = b / VKD_BIND_STAGE; reg = b % VKD_BIND_STAGE; }
        memset(&w[n], 0, sizeof w[n]);
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[n].dstBinding = b;
        w[n].descriptorCount = 1;
        w[n].descriptorType = desc_type(bind[i].kind);
        switch (bind[i].kind) {
        case VKD_DESC_UBO: {
            Buffer *buf = reg - VKD_BIND_B < 8 ? cx.cb[stage][reg - VKD_BIND_B] : NULL;
            bi[n].buffer = buf ? buf_cur(buf)->buf : g.dummy_buf;
            bi[n].offset = 0;
            bi[n].range = buf ? buf->size : 65536;
            if (bi[n].range > g.props.limits.maxUniformBufferRange) bi[n].range = g.props.limits.maxUniformBufferRange;
            mark_buffer(buf);
            w[n].pBufferInfo = &bi[n];
            break;
        }
        case VKD_DESC_SAMPLER: {
            SamplerState *s = reg - VKD_BIND_S < 8 ? cx.smp[stage][reg - VKD_BIND_S] : NULL;
            ii[n].sampler = s ? s->s : g.dummy_sampler;
            ii[n].imageView = VK_NULL_HANDLE;
            w[n].pImageInfo = &ii[n];
            break;
        }
        case VKD_DESC_IMAGE: {
            View *v = reg - VKD_BIND_T < 16 ? cx.srv[stage][reg - VKD_BIND_T] : NULL;
            ii[n].sampler = VK_NULL_HANDLE;
            ii[n].imageView = v && v->view ? v->view : g.dummy_view;
            ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            mark_view(v);
            w[n].pImageInfo = &ii[n];
            break;
        }
        case VKD_DESC_TEXEL: {
            View *v = reg - VKD_BIND_T < 16 ? cx.srv[stage][reg - VKD_BIND_T] : NULL;
            tv[n] = v && v->texel ? v->texel : g.dummy_texel;
            mark_view(v);
            w[n].pTexelBufferView = &tv[n];
            break;
        }
        case VKD_DESC_SSBO: {
            View *v = reg >= VKD_BIND_U ? cx.uav[(reg - VKD_BIND_U) & 7]
                    : reg - VKD_BIND_T < 16 ? cx.srv[stage][reg - VKD_BIND_T] : NULL;
            Buffer *buf = v && v->res->kind == K_BUFFER ? (Buffer *)v->res : NULL;
            bi[n].buffer = buf ? buf_cur(buf)->buf : g.dummy_buf;
            bi[n].offset = buf ? v->raw_offset : 0;
            bi[n].range = buf && v->raw_size ? v->raw_size : VK_WHOLE_SIZE;
            if (buf && reg >= VKD_BIND_U) buf->gpu_write = g.serial;
            mark_view(v);
            w[n].pBufferInfo = &bi[n];
            break;
        }
        case VKD_DESC_STORAGE_IMAGE: {
            View *v = cx.uav[(reg - VKD_BIND_U) & 7];
            ii[n].sampler = VK_NULL_HANDLE;
            ii[n].imageView = v && v->view ? v->view : g.dummy_storage_view;
            ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            if (v) ((Texture *)v->res)->gpu_write = g.serial;
            mark_view(v);
            w[n].pImageInfo = &ii[n];
            break;
        }
        default:
            tv[n] = g.dummy_texel;
            w[n].pTexelBufferView = &tv[n];
            break;
        }
        n++;
    }
    if (n) { g.push_desc(cmdbuf(), point, layout, 0, n, w); vkd_st.pushes++; }
}

/* ------------------------------------------------------------------------ */
/* draws                                                                    */
/* ------------------------------------------------------------------------ */
static int prepare_draw(void)
{
    PipeEntry *pe;
    VkViewport vp;
    VkRect2D sc;
    uint32_t i;
    VkCommandBuffer c;
    if (!cx.sh[VKD_STAGE_VS] || (!cx.nrtv && !cx.dsv)) return 0;
    pe = get_pipeline();
    if (!pe || !pe->pipe) return 0;
    if (!begin_rendering()) return 0;
    c = cmdbuf();
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pe->pipe);
    push_descriptors(VK_PIPELINE_BIND_POINT_GRAPHICS, pe->layout, pe->bind, pe->nbind);
    /* D3D's y points down the screen from the viewport's top; a negative height gives Vulkan the same */
    if (cx.nvp) {
        vp.x = cx.vp[0].TopLeftX;
        vp.y = cx.vp[0].TopLeftY + cx.vp[0].Height;
        vp.width = cx.vp[0].Width;
        vp.height = -cx.vp[0].Height;
        vp.minDepth = cx.vp[0].MinDepth;
        vp.maxDepth = cx.vp[0].MaxDepth;
    } else {
        vp.x = 0; vp.y = (float)cx.r_h; vp.width = (float)cx.r_w; vp.height = -(float)cx.r_h;
        vp.minDepth = 0; vp.maxDepth = 1;
    }
    if (vp.width < 1) vp.width = 1;
    vkCmdSetViewport(c, 0, 1, &vp);
    if (cx.rs && cx.rs->d.ScissorEnable) {
        int32_t x0 = cx.scissor.left > 0 ? cx.scissor.left : 0, y0 = cx.scissor.top > 0 ? cx.scissor.top : 0;
        int32_t x1 = cx.scissor.right < (LONG)cx.r_w ? cx.scissor.right : (int32_t)cx.r_w;
        int32_t y1 = cx.scissor.bottom < (LONG)cx.r_h ? cx.scissor.bottom : (int32_t)cx.r_h;
        sc.offset.x = x0; sc.offset.y = y0;
        sc.extent.width = x1 > x0 ? (uint32_t)(x1 - x0) : 0;
        sc.extent.height = y1 > y0 ? (uint32_t)(y1 - y0) : 0;
    } else {
        sc.offset.x = sc.offset.y = 0;
        sc.extent.width = cx.r_w;
        sc.extent.height = cx.r_h;
    }
    vkCmdSetScissor(c, 0, 1, &sc);
    vkCmdSetBlendConstants(c, cx.blend_factor);
    vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, cx.stencil_ref);
    for (i = 0; i < 16; i++)
        if (cx.vb[i].b) {
            VkBuffer vb = buf_cur(cx.vb[i].b)->buf;
            VkDeviceSize off = cx.vb[i].offset;
            vkCmdBindVertexBuffers(c, i, 1, &vb, &off);
            mark_buffer(cx.vb[i].b);
        }
    return 1;
}

void vkd_Ctx_Draw(ID3D11DeviceContext *ctx, UINT n, UINT first)
{
    (void)ctx;
    if (!n || !prepare_draw()) return;
    vkCmdDraw(cmdbuf(), n, 1, first, 0);
    vkd_st.draws++;
}

void vkd_Ctx_DrawIndexed(ID3D11DeviceContext *ctx, UINT n, UINT first, INT base)
{
    (void)ctx;
    if (!n || !cx.ib || !prepare_draw()) return;
    vkCmdBindIndexBuffer(cmdbuf(), buf_cur(cx.ib)->buf, cx.ib_off,
                         cx.ib_fmt == DXGI_FORMAT_R32_UINT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    mark_buffer(cx.ib);
    vkCmdDrawIndexed(cmdbuf(), n, 1, first, base, 0);
    vkd_st.draws++;
}

/* ------------------------------------------------------------------------ */
/* compute                                                                  */
/* ------------------------------------------------------------------------ */
typedef struct CompEntry { struct CompEntry *next; uint64_t id; VkPipeline pipe; PipeEntry pe; } CompEntry;
static CompEntry *s_comp;

void vkd_Ctx_Dispatch(ID3D11DeviceContext *ctx, UINT x, UINT y, UINT z)
{
    Shader *cs = cx.sh[VKD_STAGE_CS];
    CompEntry *ce;
    VkCommandBuffer c;
    (void)ctx;
    if (!cs) return;
    for (ce = s_comp; ce; ce = ce->next)
        if (ce->id == cs->id) break;
    if (!ce) {
        VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        ce = (CompEntry *)calloc(1, sizeof *ce);
        if (!ce) return;
        ce->id = cs->id;
        add_bindings(&ce->pe, cs, NULL);
        if (!make_layout(&ce->pe, VK_SHADER_STAGE_COMPUTE_BIT)) { free(ce); return; }
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = cs->mod;
        ci.stage.pName = "main";
        ci.layout = ce->pe.layout;
        if (vkCreateComputePipelines(g.dev, g.pcache, 1, &ci, NULL, &ce->pipe) != VK_SUCCESS) ce->pipe = VK_NULL_HANDLE;
        ce->next = s_comp;
        s_comp = ce;
    }
    if (!ce->pipe) return;
    c = outside(O_DISPATCH);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, ce->pipe);
    push_descriptors(VK_PIPELINE_BIND_POINT_COMPUTE, ce->pe.layout, ce->pe.bind, ce->pe.nbind);
    vkCmdDispatch(c, x, y, z);
}

/* ------------------------------------------------------------------------ */
/* state setters                                                            */
/* ------------------------------------------------------------------------ */
#define SET_REF(slot, val) do { VkdObject *_n = (VkdObject *)(val); if (_n) _n->refs++; \
                                if (slot) vkd_Release((VkdObject *)(slot)); (slot) = (void *)_n; } while (0)

void vkd_Ctx_IASetInputLayout(ID3D11DeviceContext *c, ID3D11InputLayout *il) { (void)c; SET_REF(cx.il, il); }
void vkd_Ctx_IASetPrimitiveTopology(ID3D11DeviceContext *c, D3D11_PRIMITIVE_TOPOLOGY t) { (void)c; cx.topo = t; }
void vkd_Ctx_IASetVertexBuffers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11Buffer *const *b,
                                const UINT *strides, const UINT *offsets)
{
    UINT i;
    (void)c;
    for (i = 0; i < n && first + i < 16; i++) {
        SET_REF(cx.vb[first + i].b, b ? b[i] : NULL);
        cx.vb[first + i].stride = strides ? strides[i] : 0;
        cx.vb[first + i].offset = offsets ? offsets[i] : 0;
    }
}
void vkd_Ctx_IASetIndexBuffer(ID3D11DeviceContext *c, ID3D11Buffer *b, DXGI_FORMAT f, UINT off)
{ (void)c; SET_REF(cx.ib, b); cx.ib_fmt = f; cx.ib_off = off; }

static void set_shader(uint32_t stage, VkdObject *s) { SET_REF(cx.sh[stage], s); }
void vkd_Ctx_VSSetShader(ID3D11DeviceContext *c, ID3D11VertexShader *s, void *ci, UINT n) { (void)c; (void)ci; (void)n; set_shader(VKD_STAGE_VS, s); }
void vkd_Ctx_PSSetShader(ID3D11DeviceContext *c, ID3D11PixelShader *s, void *ci, UINT n) { (void)c; (void)ci; (void)n; set_shader(VKD_STAGE_PS, s); }
void vkd_Ctx_GSSetShader(ID3D11DeviceContext *c, ID3D11GeometryShader *s, void *ci, UINT n) { (void)c; (void)ci; (void)n; set_shader(VKD_STAGE_GS, s); }
void vkd_Ctx_CSSetShader(ID3D11DeviceContext *c, ID3D11ComputeShader *s, void *ci, UINT n) { (void)c; (void)ci; (void)n; set_shader(VKD_STAGE_CS, s); }

static void set_cbs(uint32_t stage, UINT first, UINT n, ID3D11Buffer *const *b)
{
    UINT i;
    for (i = 0; i < n && first + i < 8; i++) SET_REF(cx.cb[stage][first + i], b ? b[i] : NULL);
}
void vkd_Ctx_VSSetConstantBuffers(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11Buffer *const *b) { (void)c; set_cbs(VKD_STAGE_VS, f, n, b); }
void vkd_Ctx_PSSetConstantBuffers(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11Buffer *const *b) { (void)c; set_cbs(VKD_STAGE_PS, f, n, b); }
void vkd_Ctx_GSSetConstantBuffers(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11Buffer *const *b) { (void)c; set_cbs(VKD_STAGE_GS, f, n, b); }
void vkd_Ctx_CSSetConstantBuffers(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11Buffer *const *b) { (void)c; set_cbs(VKD_STAGE_CS, f, n, b); }

static void set_srvs(uint32_t stage, UINT first, UINT n, ID3D11ShaderResourceView *const *v)
{
    UINT i;
    for (i = 0; i < n && first + i < 16; i++) SET_REF(cx.srv[stage][first + i], v ? v[i] : NULL);
}
void vkd_Ctx_VSSetShaderResources(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11ShaderResourceView *const *v) { (void)c; set_srvs(VKD_STAGE_VS, f, n, v); }
void vkd_Ctx_PSSetShaderResources(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11ShaderResourceView *const *v) { (void)c; set_srvs(VKD_STAGE_PS, f, n, v); }
void vkd_Ctx_CSSetShaderResources(ID3D11DeviceContext *c, UINT f, UINT n, ID3D11ShaderResourceView *const *v) { (void)c; set_srvs(VKD_STAGE_CS, f, n, v); }
void vkd_Ctx_PSGetShaderResources(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11ShaderResourceView **v)
{
    UINT i;
    (void)c;
    for (i = 0; i < n; i++) {
        View *x = first + i < 16 ? cx.srv[VKD_STAGE_PS][first + i] : NULL;
        if (x) x->o.refs++;
        v[i] = x ? &x->o : NULL;
    }
}
void vkd_Ctx_PSSetSamplers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11SamplerState *const *s)
{
    UINT i;
    (void)c;
    for (i = 0; i < n && first + i < 8; i++) SET_REF(cx.smp[VKD_STAGE_PS][first + i], s ? s[i] : NULL);
}
void vkd_Ctx_CSSetUnorderedAccessViews(ID3D11DeviceContext *c, UINT first, UINT n,
                                       ID3D11UnorderedAccessView *const *v, const UINT *counts)
{
    UINT i;
    (void)c; (void)counts;
    for (i = 0; i < n && first + i < 8; i++) SET_REF(cx.uav[first + i], v ? v[i] : NULL);
}
void vkd_Ctx_SOSetTargets(ID3D11DeviceContext *c, UINT n, ID3D11Buffer *const *b, const UINT *offsets)
{
    UINT i;
    (void)c;
    for (i = 0; i < 4; i++) {
        SET_REF(cx.so[i], i < n && b ? b[i] : NULL);
        cx.so_off[i] = i < n && offsets ? offsets[i] : 0;
    }
}
void vkd_Ctx_RSSetState(ID3D11DeviceContext *c, ID3D11RasterizerState *s) { (void)c; SET_REF(cx.rs, s); }
void vkd_Ctx_RSSetViewports(ID3D11DeviceContext *c, UINT n, const D3D11_VIEWPORT *v)
{ (void)c; cx.nvp = n ? 1 : 0; if (n) cx.vp[0] = v[0]; }
void vkd_Ctx_RSGetViewports(ID3D11DeviceContext *c, UINT *n, D3D11_VIEWPORT *v)
{ (void)c; if (v && *n && cx.nvp) v[0] = cx.vp[0]; *n = (UINT)cx.nvp; }
void vkd_Ctx_RSSetScissorRects(ID3D11DeviceContext *c, UINT n, const D3D11_RECT *r) { (void)c; if (n) cx.scissor = r[0]; }

void vkd_Ctx_OMSetRenderTargets(ID3D11DeviceContext *c, UINT n, ID3D11RenderTargetView *const *rtv,
                                ID3D11DepthStencilView *dsv)
{
    int i, same = (int)n == cx.nrtv && (View *)dsv == cx.dsv;
    (void)c;
    for (i = 0; same && i < (int)n; i++) if ((View *)rtv[i] != cx.rtv[i]) same = 0;
    if (same) return;
    end_rendering();
    for (i = 0; i < 8; i++) SET_REF(cx.rtv[i], i < (int)n && rtv ? rtv[i] : NULL);
    cx.nrtv = (int)n;
    while (cx.nrtv > 0 && !cx.rtv[cx.nrtv - 1]) cx.nrtv--;
    SET_REF(cx.dsv, dsv);
}
void vkd_Ctx_OMGetRenderTargets(ID3D11DeviceContext *c, UINT n, ID3D11RenderTargetView **rtv,
                                ID3D11DepthStencilView **dsv)
{
    UINT i;
    (void)c;
    for (i = 0; rtv && i < n; i++) {
        View *v = i < 8 ? cx.rtv[i] : NULL;
        if (v) v->o.refs++;
        rtv[i] = v ? &v->o : NULL;
    }
    if (dsv) { if (cx.dsv) cx.dsv->o.refs++; *dsv = cx.dsv ? &cx.dsv->o : NULL; }
}
void vkd_Ctx_OMSetBlendState(ID3D11DeviceContext *c, ID3D11BlendState *s, const FLOAT factor[4], UINT mask)
{
    (void)c; (void)mask;
    SET_REF(cx.blend, s);
    if (factor) memcpy(cx.blend_factor, factor, sizeof cx.blend_factor);
    else cx.blend_factor[0] = cx.blend_factor[1] = cx.blend_factor[2] = cx.blend_factor[3] = 1.0f;
}
void vkd_Ctx_OMSetDepthStencilState(ID3D11DeviceContext *c, ID3D11DepthStencilState *s, UINT ref)
{ (void)c; SET_REF(cx.dss, s); cx.stencil_ref = ref; }

/* ------------------------------------------------------------------------ */
/* clears                                                                   */
/* ------------------------------------------------------------------------ */
static int view_is_bound(View *v)
{
    int i;
    if (!cx.rendering || !v) return -1;
    for (i = 0; i < cx.nrtv; i++) if (cx.rtv[i] == v) return i;
    if (cx.dsv == v) return 100;
    return -1;
}

void vkd_Ctx_ClearRenderTargetView(ID3D11DeviceContext *ctx, ID3D11RenderTargetView *o, const FLOAT rgba[4])
{
    View *v = (View *)o;
    Texture *t = view_tex(v);
    int at = view_is_bound(v);
    (void)ctx;
    if (!v) return;
    if (at >= 0 && at < 100) {
        VkClearAttachment ca;
        VkClearRect cr;
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ca.colorAttachment = (uint32_t)at;
        memcpy(ca.clearValue.color.float32, rgba, 16);
        cr.rect.offset.x = cr.rect.offset.y = 0;
        cr.rect.extent.width = cx.r_w;
        cr.rect.extent.height = cx.r_h;
        cr.baseArrayLayer = 0;
        cr.layerCount = 1;
        vkCmdClearAttachments(cmdbuf(), 1, &ca, 1, &cr);
    } else {
        VkClearColorValue cv;
        VkImageSubresourceRange r = { VK_IMAGE_ASPECT_COLOR_BIT, v->mip, 1, 0, 1 };
        memcpy(cv.float32, rgba, 16);
        vkCmdClearColorImage(outside(O_CLEAR), t->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &r);
    }
    t->gpu_write = t->busy = g.serial;
}

void vkd_Ctx_ClearDepthStencilView(ID3D11DeviceContext *ctx, ID3D11DepthStencilView *o, UINT flags, FLOAT depth,
                                   UINT8 stencil)
{
    View *v = (View *)o;
    Texture *t = view_tex(v);
    VkImageAspectFlags aspect = ((flags & D3D11_CLEAR_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                ((flags & D3D11_CLEAR_STENCIL) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    (void)ctx;
    if (!v || !aspect) return;
    if (view_is_bound(v) == 100) {
        VkClearAttachment ca;
        VkClearRect cr;
        ca.aspectMask = aspect;
        ca.colorAttachment = 0;
        ca.clearValue.depthStencil.depth = depth;
        ca.clearValue.depthStencil.stencil = stencil;
        cr.rect.offset.x = cr.rect.offset.y = 0;
        cr.rect.extent.width = cx.r_w;
        cr.rect.extent.height = cx.r_h;
        cr.baseArrayLayer = 0;
        cr.layerCount = 1;
        vkCmdClearAttachments(cmdbuf(), 1, &ca, 1, &cr);
    } else {
        VkClearDepthStencilValue dv = { depth, stencil };
        VkImageSubresourceRange r = { aspect, 0, 1, 0, 1 };
        vkCmdClearDepthStencilImage(outside(O_CLEAR), t->img, VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &r);
    }
    t->gpu_write = t->busy = g.serial;
}

/* ------------------------------------------------------------------------ */
/* uploads and copies                                                       */
/* ------------------------------------------------------------------------ */
/* A host buffer the GPU reads once (uploads): freed after the batch that used it. */
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; } Temp;
static void temp_free_fn(void *p) { Temp *t = (Temp *)p; vkDestroyBuffer(g.dev, t->buf, NULL); vkFreeMemory(g.dev, t->mem, NULL); free(t); }
static Temp *temp_new(VkDeviceSize n)
{
    Temp *t = (Temp *)calloc(1, sizeof *t);
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    if (!t) return NULL;
    ci.size = n ? n : 4;
    ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(g.dev, &ci, NULL, &t->buf) != VK_SUCCESS) { free(t); return NULL; }
    vkGetBufferMemoryRequirements(g.dev, t->buf, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(g.dev, &ai, NULL, &t->mem) != VK_SUCCESS) { vkDestroyBuffer(g.dev, t->buf, NULL); free(t); return NULL; }
    vkBindBufferMemory(g.dev, t->buf, t->mem, 0);
    vkMapMemory(g.dev, t->mem, 0, VK_WHOLE_SIZE, 0, (void **)&t->ptr);
    defer(temp_free_fn, t);
    return t;
}

/* Writes `data` (the format's own bytes, `pitch` per row) into a subresource, or the box of it. */
static void tex_upload(Texture *t, UINT sub, const D3D11_BOX *box, const void *data, UINT pitch)
{
    uint32_t w, h, x = 0, y = 0, row, rows, r, out_row;
    Temp *tmp;
    VkBufferImageCopy bc;
    sub = sub_index(t, sub);
    sub_dims(t, sub, &w, &h);
    if (box) { x = box->left; y = box->top; w = box->right - box->left; h = box->bottom - box->top; }
    if (!w || !h) return;
    if (t->staging) {
        uint8_t *dst = t->host->v[0].ptr + t->sub_off[sub];
        level_layout(&t->fmt, w, h, &row, &rows);
        wait_why = W_STAGE_UP, wait_serial(t->busy);
        for (r = 0; r < rows; r++) memcpy(dst + (size_t)r * t->sub_row[sub] + (t->fmt.bc ? (x / 4) * t->fmt.bpp : x * t->fmt.bpp),
                                          (const uint8_t *)data + (size_t)r * pitch, row);
        return;
    }
    level_layout(&t->fmt, w, h, &row, &rows);
    if (bc_decoded(&t->fmt)) {
        uint32_t bw = (w + 3) / 4 * 4, bh = (h + 3) / 4 * 4;
        out_row = bw * 4;
        tmp = temp_new((VkDeviceSize)out_row * bh);
        if (!tmp) return;
        vkd_bc_decode(t->fmt.bc, (const uint8_t *)data, pitch, w, h, tmp->ptr, out_row);
        memset(&bc, 0, sizeof bc);
        bc.bufferRowLength = bw;
    } else {
        tmp = temp_new((VkDeviceSize)row * rows);
        if (!tmp) return;
        for (r = 0; r < rows; r++) memcpy(tmp->ptr + (size_t)r * row, (const uint8_t *)data + (size_t)r * pitch, row);
        memset(&bc, 0, sizeof bc);
        bc.bufferRowLength = t->fmt.bc ? ((w + 3) / 4) * 4 : w;
    }
    bc.imageSubresource.aspectMask = t->fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    bc.imageSubresource.mipLevel = sub % t->levels;
    bc.imageSubresource.baseArrayLayer = sub / t->levels;
    bc.imageSubresource.layerCount = 1;
    bc.imageOffset.x = (int32_t)x;
    bc.imageOffset.y = (int32_t)y;
    bc.imageExtent.width = w;
    bc.imageExtent.height = h;
    bc.imageExtent.depth = 1;
    if (t->fmt.bc && !bc_decoded(&t->fmt)) {   /* whole blocks, clipped to the level */
        uint32_t lw, lh;
        sub_dims(t, sub, &lw, &lh);
        bc.imageExtent.width = x + ((w + 3) & ~3u) > lw ? lw - x : (w + 3) & ~3u;
        bc.imageExtent.height = y + ((h + 3) & ~3u) > lh ? lh - y : (h + 3) & ~3u;
    }
    vkCmdCopyBufferToImage(outside(O_UPLOAD), tmp->buf, t->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    t->gpu_write = t->busy = g.serial;
}

void vkd_Ctx_UpdateSubresource(ID3D11DeviceContext *ctx, ID3D11Resource *r, UINT sub, const D3D11_BOX *box,
                               const void *data, UINT pitch, UINT slice)
{
    (void)ctx; (void)slice;
    if (!r || !data) return;
    if (r->kind == K_TEXTURE) { tex_upload((Texture *)r, sub, box, data, pitch); return; }
    {
        Buffer *b = (Buffer *)r;
        uint32_t off = box ? box->left : 0, n = box ? box->right - box->left : b->desc.ByteWidth;
        if (b->host) {
            /* rename rather than wait: a dynamic buffer updated like a default one */
            D3D11_MAPPED_SUBRESOURCE m;
            if (!box || (off == 0 && n >= b->desc.ByteWidth)) {
                if (SUCCEEDED(vkd_Ctx_Map(ctx, r, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                    memcpy(m.pData, data, n);
                    vkd_Ctx_Unmap(ctx, r, 0);
                }
            } else {
                wait_why = W_BUF_PART, wait_serial(buf_cur(b)->busy);
                memcpy(buf_cur(b)->ptr + off, data, n);
            }
            return;
        }
        if (n <= 65536 && !(off & 3) && !(n & 3)) {
            vkCmdUpdateBuffer(outside(O_UPDATE_BUF), buf_cur(b)->buf, off, n, data);
        } else {
            Temp *tmp = temp_new(n);
            VkBufferCopy bc = { 0, off, n };
            if (!tmp) return;
            memcpy(tmp->ptr, data, n);
            vkCmdCopyBuffer(outside(O_UPDATE_BUF), tmp->buf, buf_cur(b)->buf, 1, &bc);
        }
        b->gpu_write = buf_cur(b)->busy = g.serial;
    }
}

static void copy_tex(Texture *dst, UINT dsub, uint32_t dx, uint32_t dy, Texture *src, UINT ssub, const D3D11_BOX *box)
{
    uint32_t w, h, sx = 0, sy = 0;
    VkCommandBuffer c;
    dsub = sub_index(dst, dsub);
    ssub = sub_index(src, ssub);
    sub_dims(src, ssub, &w, &h);
    if (box) { sx = box->left; sy = box->top; w = box->right - box->left; h = box->bottom - box->top; }
    if (!w || !h) return;
    if (dst->staging && src->staging) {
        uint32_t row, rows, r;
        wait_why = W_STAGE_COPY, wait_serial(dst->busy > src->gpu_write ? dst->busy : src->gpu_write);
        level_layout(&src->fmt, w, h, &row, &rows);
        for (r = 0; r < rows; r++)
            memcpy(dst->host->v[0].ptr + dst->sub_off[dsub] + (size_t)r * dst->sub_row[dsub],
                   src->host->v[0].ptr + src->sub_off[ssub] + (size_t)r * src->sub_row[ssub], row);
        return;
    }
    if (src->staging) {                 /* staging -> texture: an upload of the staging bytes */
        D3D11_BOX b2 = { dx, dy, 0, dx + w, dy + h, 1 };
        wait_why = W_STAGE_COPY, wait_serial(src->gpu_write);
        tex_upload(dst, dsub, &b2, src->host->v[0].ptr + src->sub_off[ssub] +
                   (size_t)(src->fmt.bc ? sy / 4 : sy) * src->sub_row[ssub] +
                   (src->fmt.bc ? (sx / 4) * src->fmt.bpp : sx * src->fmt.bpp), src->sub_row[ssub]);
        return;
    }
    c = outside(O_COPY_TEX);
    if (dst->staging) {                 /* texture -> staging: a readback */
        VkBufferImageCopy bc;
        memset(&bc, 0, sizeof bc);
        bc.bufferOffset = dst->sub_off[dsub] + (size_t)dy * dst->sub_row[dsub] + dx * dst->fmt.bpp;
        bc.bufferRowLength = dst->sub_row[dsub] / (dst->fmt.bc ? dst->fmt.bpp : dst->fmt.bpp) * (dst->fmt.bc ? 4 : 1);
        bc.imageSubresource.aspectMask = src->fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        bc.imageSubresource.mipLevel = ssub % src->levels;
        bc.imageSubresource.baseArrayLayer = ssub / src->levels;
        bc.imageSubresource.layerCount = 1;
        bc.imageOffset.x = (int32_t)sx;
        bc.imageOffset.y = (int32_t)sy;
        bc.imageExtent.width = w;
        bc.imageExtent.height = h;
        bc.imageExtent.depth = 1;
        if (src->fmt.depth) {
            /* depth then stencil into the staging bytes: merged into D24S8 words when mapped */
            vkCmdCopyImageToBuffer(c, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->host->v[0].buf, 1, &bc);
        } else if (bc_decoded(&src->fmt)) {
            static int reported;
            if (!reported++) VKD_LOG("reading back a decoded BC texture is not supported\n");
            return;
        } else {
            vkCmdCopyImageToBuffer(c, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->host->v[0].buf, 1, &bc);
        }
        dst->gpu_write = dst->busy = g.serial;
        buf_cur(dst->host)->busy = g.serial;
        src->busy = g.serial;
        return;
    }
    {
        VkImageCopy ic;
        memset(&ic, 0, sizeof ic);
        ic.srcSubresource.aspectMask = src->fmt.depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
        ic.srcSubresource.mipLevel = ssub % src->levels;
        ic.srcSubresource.baseArrayLayer = ssub / src->levels;
        ic.srcSubresource.layerCount = 1;
        ic.dstSubresource = ic.srcSubresource;
        ic.dstSubresource.mipLevel = dsub % dst->levels;
        ic.dstSubresource.baseArrayLayer = dsub / dst->levels;
        ic.srcOffset.x = (int32_t)sx;
        ic.srcOffset.y = (int32_t)sy;
        ic.dstOffset.x = (int32_t)dx;
        ic.dstOffset.y = (int32_t)dy;
        ic.extent.width = w;
        ic.extent.height = h;
        ic.extent.depth = 1;
        vkCmdCopyImage(c, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
        dst->gpu_write = dst->busy = src->busy = g.serial;
    }
}

void vkd_Ctx_CopySubresourceRegion(ID3D11DeviceContext *ctx, ID3D11Resource *dst, UINT dsub, UINT x, UINT y, UINT z,
                                   ID3D11Resource *src, UINT ssub, const D3D11_BOX *box)
{
    (void)ctx; (void)z;
    if (!dst || !src) return;
    if (dst->kind == K_TEXTURE && src->kind == K_TEXTURE) {
        copy_tex((Texture *)dst, dsub, x, y, (Texture *)src, ssub, box);
        return;
    }
    if (dst->kind == K_BUFFER && src->kind == K_BUFFER) {
        Buffer *d = (Buffer *)dst, *s = (Buffer *)src;
        uint32_t off = box ? box->left : 0, n = box ? box->right - box->left : s->size;
        if (d->host && s->host) {
            wait_why = W_BUF_COPY, wait_serial(s->gpu_write > d->v[d->cur].busy ? s->gpu_write : d->v[d->cur].busy);
            memcpy(buf_cur(d)->ptr + x, buf_cur(s)->ptr + off, n);
        } else {
            VkBufferCopy bc = { off, x, n };
            vkCmdCopyBuffer(outside(O_COPY_BUF), buf_cur(s)->buf, buf_cur(d)->buf, 1, &bc);
            d->gpu_write = buf_cur(d)->busy = buf_cur(s)->busy = g.serial;
        }
    }
}

void vkd_Ctx_CopyResource(ID3D11DeviceContext *ctx, ID3D11Resource *dst, ID3D11Resource *src)
{
    if (dst && src && dst->kind == K_TEXTURE && src->kind == K_TEXTURE) {
        Texture *d = (Texture *)dst, *s = (Texture *)src;
        uint32_t i, n = s->levels * s->layers;
        for (i = 0; i < n && i < d->levels * d->layers; i++) copy_tex(d, i, 0, 0, s, i, NULL);
        return;
    }
    vkd_Ctx_CopySubresourceRegion(ctx, dst, 0, 0, 0, 0, src, 0, NULL);
}

void vkd_Ctx_ResolveSubresource(ID3D11DeviceContext *ctx, ID3D11Resource *dst, UINT dsub, ID3D11Resource *src,
                                UINT ssub, DXGI_FORMAT f)
{
    (void)f;   /* no MSAA yet: a resolve is a copy */
    vkd_Ctx_CopySubresourceRegion(ctx, dst, dsub, 0, 0, 0, src, ssub, NULL);
}

void vkd_Ctx_GenerateMips(ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *o)
{
    View *v = (View *)o;
    Texture *t;
    uint32_t m, l;
    (void)ctx;
    if (!v || v->res->kind != K_TEXTURE) return;
    t = (Texture *)v->res;
    for (l = 0; l < t->layers; l++)
        for (m = 1; m < t->levels; m++) {
            VkImageBlit b;
            int32_t sw = (int32_t)(t->desc.Width >> (m - 1)), sh = (int32_t)(t->desc.Height >> (m - 1));
            memset(&b, 0, sizeof b);
            b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b.srcSubresource.mipLevel = m - 1;
            b.dstSubresource.mipLevel = m;
            b.srcSubresource.baseArrayLayer = b.dstSubresource.baseArrayLayer = l;
            b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
            b.srcOffsets[1].x = sw > 0 ? sw : 1; b.srcOffsets[1].y = sh > 0 ? sh : 1; b.srcOffsets[1].z = 1;
            b.dstOffsets[1].x = sw / 2 > 0 ? sw / 2 : 1; b.dstOffsets[1].y = sh / 2 > 0 ? sh / 2 : 1; b.dstOffsets[1].z = 1;
            vkCmdBlitImage(outside(O_MIPS), t->img, VK_IMAGE_LAYOUT_GENERAL, t->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                           VK_FILTER_LINEAR);
        }
    t->gpu_write = t->busy = g.serial;
}

/* ------------------------------------------------------------------------ */
/* Map / Unmap                                                              */
/* ------------------------------------------------------------------------ */
/* Depth readbacks arrive as Vulkan's depth bytes; D3D's staging D24S8 is 24-bit depth + 8-bit stencil in a word. */
static void depth_to_d24s8(Texture *t, UINT sub)
{
    uint32_t w, h, i;
    uint8_t *p = t->host->v[0].ptr + t->sub_off[sub];
    sub_dims(t, sub, &w, &h);
    if (t->fmt.vk == VK_FORMAT_D32_SFLOAT_S8_UINT) {
        for (i = 0; i < w * h; i++) {
            float f;
            memcpy(&f, p + i * 4, 4);
            if (f < 0) f = 0;
            if (f > 1) f = 1;
            ((uint32_t *)p)[i] = (uint32_t)(f * 16777215.0f + 0.5f);
        }
    } else {
        for (i = 0; i < w * h; i++) ((uint32_t *)p)[i] &= 0x00FFFFFFu;
    }
}

HRESULT vkd_Ctx_Map(ID3D11DeviceContext *ctx, ID3D11Resource *r, UINT sub, D3D11_MAP type, UINT flags,
                    D3D11_MAPPED_SUBRESOURCE *m)
{
    (void)ctx;
    memset(m, 0, sizeof *m);
    if (!r) return E_INVALIDARG;
    if (r->kind == K_BUFFER) {
        Buffer *b = (Buffer *)r;
        if (!b->host) return E_INVALIDARG;
        if (type == D3D11_MAP_WRITE_DISCARD) {
            int i;
            if (buf_cur(b)->busy >= g.completed + 1 || buf_cur(b)->busy > g.completed) {
                update_completed();
                for (i = 0; i < b->nv; i++) if (b->v[i].busy <= g.completed) break;
                if (i == b->nv) {
                    if (b->nv < MAX_VERSIONS && buf_version_create(b, &b->v[b->nv])) i = b->nv++;
                    else { i = (b->cur + 1) % b->nv; wait_why = W_DISCARD, wait_serial(b->v[i].busy); }
                }
                b->cur = i;
            }
        } else if (type != D3D11_MAP_WRITE_NO_OVERWRITE) {
            uint64_t need = type == D3D11_MAP_READ ? b->gpu_write : buf_cur(b)->busy;
            if (need > g.completed) {
                if (flags & D3D11_MAP_FLAG_DO_NOT_WAIT) {
                    if (need >= g.serial) submit();
                    update_completed();
                    if (need > g.completed) return DXGI_ERROR_WAS_STILL_DRAWING;
                }
                wait_why = W_MAP_BUF, wait_serial(need);
            }
        }
        m->pData = buf_cur(b)->ptr;
        m->RowPitch = b->size;
        m->DepthPitch = b->size;
        return S_OK;
    }
    {
        Texture *t = (Texture *)r;
        sub = sub_index(t, sub);
        if (!t->staging) return E_INVALIDARG;
        if (type == D3D11_MAP_READ || type == D3D11_MAP_READ_WRITE) {
            if (t->gpu_write > g.completed) {
                if (flags & D3D11_MAP_FLAG_DO_NOT_WAIT) {
                    if (t->gpu_write >= g.serial) submit();
                    update_completed();
                    if (t->gpu_write > g.completed) return DXGI_ERROR_WAS_STILL_DRAWING;
                }
                wait_why = W_MAP_TEX_READ, wait_serial(t->gpu_write);
            }
            if (t->fmt.depth && t->gpu_write) { depth_to_d24s8(t, sub); t->gpu_write = 0; }
        } else {
            wait_why = W_MAP_TEX_WRITE, wait_serial(t->busy);
        }
        m->pData = t->host->v[0].ptr + t->sub_off[sub];
        m->RowPitch = t->sub_row[sub];
        m->DepthPitch = t->sub_row[sub] * t->sub_rows[sub];
        return S_OK;
    }
}

void vkd_Ctx_Unmap(ID3D11DeviceContext *ctx, ID3D11Resource *r, UINT sub) { (void)ctx; (void)r; (void)sub; }

/* ------------------------------------------------------------------------ */
/* queries                                                                  */
/* ------------------------------------------------------------------------ */
#define QSLOTS 8192
typedef struct {
    VkdObject o;
    D3D11_QUERY type;
    int active;
    uint64_t end_serial;
    uint32_t seg[64];       /* occlusion: the pool slots it ran in (one per rendering pass it spanned) */
    int nseg, open;
} Query;

static VkQueryPool s_qpool;
static uint32_t s_qfree[QSLOTS], s_nqfree;
static Query *s_active_queries[64];
static int s_nactive;

static void query_destroy(VkdObject *o)
{
    Query *q = (Query *)o;
    int i;
    for (i = 0; i < s_nactive; i++) if (s_active_queries[i] == q) s_active_queries[i] = s_active_queries[--s_nactive];
    free(q);
}

HRESULT vkd_Device_CreateQuery(ID3D11Device *d, const D3D11_QUERY_DESC *desc, ID3D11Query **out)
{
    Query *q = (Query *)obj_new(sizeof *q, K_QUERY, query_destroy);
    (void)d;
    if (!q) return E_OUTOFMEMORY;
    q->type = desc->Query;
    if (!s_qpool && desc->Query == D3D11_QUERY_OCCLUSION) {
        VkQueryPoolCreateInfo ci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        uint32_t i;
        ci.queryType = VK_QUERY_TYPE_OCCLUSION;
        ci.queryCount = QSLOTS;
        vkCreateQueryPool(g.dev, &ci, NULL, &s_qpool);
        vkResetQueryPool(g.dev, s_qpool, 0, QSLOTS);
        for (i = 0; i < QSLOTS; i++) s_qfree[i] = QSLOTS - 1 - i;
        s_nqfree = QSLOTS;
    }
    *out = &q->o;
    return S_OK;
}

static void seg_begin(Query *q)
{
    if (q->open || !s_nqfree || q->nseg >= 64) return;
    q->seg[q->nseg] = s_qfree[--s_nqfree];
    vkCmdBeginQuery(cmdbuf(), s_qpool, q->seg[q->nseg], 0);
    q->nseg++;
    q->open = 1;
}
static void seg_end(Query *q)
{
    if (!q->open) return;
    vkCmdEndQuery(cmdbuf(), s_qpool, q->seg[q->nseg - 1]);
    q->open = 0;
}
static void query_suspend(void) { int i; for (i = 0; i < s_nactive; i++) seg_end(s_active_queries[i]); }
static void query_resume(void) { int i; for (i = 0; i < s_nactive; i++) seg_begin(s_active_queries[i]); }
static void release_segments(Query *q)
{
    int i;
    for (i = 0; i < q->nseg; i++) {
        vkResetQueryPool(g.dev, s_qpool, q->seg[i], 1);
        s_qfree[s_nqfree++] = q->seg[i];
    }
    q->nseg = 0;
}

void vkd_Ctx_Begin(ID3D11DeviceContext *ctx, ID3D11Asynchronous *o)
{
    Query *q = (Query *)o;
    (void)ctx;
    if (q->type != D3D11_QUERY_OCCLUSION || q->active) return;
    if (q->nseg) { wait_why = W_QUERY, wait_serial(q->end_serial); release_segments(q); }
    q->active = 1;
    if (s_nactive < 64) s_active_queries[s_nactive++] = q;
    if (cx.rendering) seg_begin(q);
}

void vkd_Ctx_End(ID3D11DeviceContext *ctx, ID3D11Asynchronous *o)
{
    Query *q = (Query *)o;
    int i;
    (void)ctx;
    q->end_serial = g.serial;
    if (q->type != D3D11_QUERY_OCCLUSION) { g.recording_used = 1; return; }
    if (!q->active) return;
    seg_end(q);
    q->active = 0;
    for (i = 0; i < s_nactive; i++) if (s_active_queries[i] == q) { s_active_queries[i] = s_active_queries[--s_nactive]; break; }
}

HRESULT vkd_Ctx_GetData(ID3D11DeviceContext *ctx, ID3D11Asynchronous *o, void *data, UINT size, UINT flags)
{
    Query *q = (Query *)o;
    (void)ctx;
    if (q->end_serial > g.completed) {
        if (q->end_serial >= g.serial) {
            if (flags & D3D11_ASYNC_GETDATA_DONOTFLUSH) return S_FALSE;
            submit();
        }
        update_completed();
        if (q->end_serial > g.completed) return S_FALSE;
    }
    if (q->type == D3D11_QUERY_EVENT) {
        if (data && size >= sizeof(BOOL)) *(BOOL *)data = TRUE;
        return S_OK;
    }
    {
        uint64_t sum = 0, v;
        int i;
        for (i = 0; i < q->nseg; i++) {
            v = 0;
            vkGetQueryPoolResults(g.dev, s_qpool, q->seg[i], 1, sizeof v, &v, sizeof v,
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            sum += v;
        }
        release_segments(q);
        if (data && size >= sizeof(UINT64)) *(UINT64 *)data = sum;
    }
    return S_OK;
}

void vkd_Ctx_Flush(ID3D11DeviceContext *ctx)
{
    (void)ctx;
    if (g.recording_used) submit();
}

/* For the presenter: waits for every command so far. */
void vkd_finish(void)
{
    submit();
    vkQueueWaitIdle(g.queue);
    g.completed = g.serial - 1;
    collect();
}

/* Called by the presenter once a frame. */
void vkd_stats_frame(void)
{
    static int on = -1;
    static unsigned frames;
    static double t0;
    int i;
    if (on < 0) { on = getenv("VKD_STATS") && !strcmp(getenv("VKD_STATS"), "1"); t0 = now_ms(); }
    if (!on || ++frames < 120) return;
    {
        double dt = now_ms() - t0, f = frames;
        char out[1024];
        int k = snprintf(out, sizeof out, "[VKD-STATS] %.1f ms/frame | per frame: draws %.0f passes %.1f submits %.1f "
                         "waits %.1f (%.1f ms) new pipelines %.1f | pass breaks:", dt / f, vkd_st.draws / f,
                         vkd_st.passes / f, vkd_st.submits / f, vkd_st.waits / f, vkd_st.wait_ms / f, vkd_st.pipes / f);
        for (i = 0; i < O_COUNT; i++)
            if (vkd_st.outside[i])
                k += snprintf(out + k, sizeof out - k, " %s %.1f/%.1f", s_oname[i], vkd_st.broke[i] / f, vkd_st.outside[i] / f);
        k += snprintf(out + k, sizeof out - k, " | waits:");
        for (i = 0; i < W_COUNT; i++)
            if (vkd_st.wait_by[i])
                k += snprintf(out + k, sizeof out - k, " %s %.1f (%.1f ms)", s_wname[i], vkd_st.wait_by[i] / f,
                              vkd_st.wait_by_ms[i] / f);
        fprintf(stderr, "%s\n", out);
    }
    memset(&vkd_st, 0, sizeof vkd_st);
    frames = 0;
    t0 = now_ms();
}
