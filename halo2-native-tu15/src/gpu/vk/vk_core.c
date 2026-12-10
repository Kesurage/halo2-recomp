/* vk_core: the Vulkan base of the renderer (see vk_core.h). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>

#include "vk_core.h"
#include "vk_bc.h"

#define VKR_LOG(...) fprintf(stderr, "[VKR] " __VA_ARGS__)
#define RING 4

VkrDevice vkr;

typedef struct Garbage { struct Garbage *next; uint64_t serial; void (*fn)(void *); void *arg; } Garbage;

static struct {
    VkCommandPool pool;
    VkCommandBuffer cmd[RING];
    VkFence fence[RING];
    uint64_t slot_serial[RING];
    int slot;
    uint64_t serial, completed;
    int recorded;
    Garbage *garbage;
    pthread_mutex_t lock;
    PFN_vkCmdPushDescriptorSetKHR push_desc;
    PFN_vkCmdBeginRenderingKHR begin_rendering;
    PFN_vkCmdEndRenderingKHR end_rendering;
    VkPipelineCache pcache;
    /* placeholders for unbound slots */
    VkrBuffer *dummy_buf;
    VkrImage *dummy_img;
    VkImageView dummy_cube;
    VkBufferView dummy_texel;
    VkSampler dummy_sampler;
    uint64_t next_id;
} g;

static struct {
    uint64_t passes, draws, submits, waits, pipes, barriers, uploads, upload_bytes, readbacks;
    double wait_ms;
} st;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback)
{
    uint32_t i;
    for (i = 0; i < vkr.mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (vkr.mem.memoryTypes[i].propertyFlags & want) == want) return i;
    for (i = 0; i < vkr.mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (vkr.mem.memoryTypes[i].propertyFlags & fallback) == fallback) return i;
    return UINT32_MAX;
}

/* ======================================================================== */
/* batches                                                                  */
/* ======================================================================== */
static void collect(void)
{
    Garbage **p = &g.garbage;
    while (*p) {
        Garbage *gb = *p;
        if (gb->serial <= g.completed) { *p = gb->next; gb->fn(gb->arg); free(gb); }
        else p = &gb->next;
    }
}

void vkr_defer(void (*fn)(void *), void *arg)
{
    Garbage *gb = (Garbage *)malloc(sizeof *gb);
    if (!gb) { vkr_wait_idle(); fn(arg); return; }
    gb->serial = g.serial;
    gb->fn = fn;
    gb->arg = arg;
    gb->next = g.garbage;
    g.garbage = gb;
}

static void begin_cmd(void)
{
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(g.cmd[g.slot], 0);
    vkBeginCommandBuffer(g.cmd[g.slot], &bi);
    g.recorded = 0;
}

static void update_completed(void)
{
    int i;
    for (i = 0; i < RING; i++)
        if (g.slot_serial[i] > g.completed && vkGetFenceStatus(vkr.dev, g.fence[i]) == VK_SUCCESS) {
            /* one queue: batches finish in order, so everything up to it is done */
            g.completed = g.slot_serial[i];
        }
    collect();
}

VkCommandBuffer vkr_cmd(void) { g.recorded = 1; return g.cmd[g.slot]; }
uint64_t vkr_serial(void) { return g.serial; }
int vkr_recorded(void) { return g.recorded; }

static void ring_retire(void);
static void query_batch_end(void);

void vkr_submit(void) { vkr_submit_ex(VK_NULL_HANDLE, 0, VK_NULL_HANDLE); }

void vkr_submit_ex(VkSemaphore wait, VkPipelineStageFlags stage, VkSemaphore signal)
{
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    if (wait) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &wait; si.pWaitDstStageMask = &stage; }
    if (signal) { si.signalSemaphoreCount = 1; si.pSignalSemaphores = &signal; }
    vkr_end_pass();
    query_batch_end();
    vkEndCommandBuffer(g.cmd[g.slot]);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g.cmd[g.slot];
    vkResetFences(vkr.dev, 1, &g.fence[g.slot]);
    if (vkQueueSubmit(vkr.queue, 1, &si, g.fence[g.slot]) != VK_SUCCESS) VKR_LOG("queue submit failed\n");
    g.slot_serial[g.slot] = g.serial;
    g.serial++;
    st.submits++;
    g.slot = (g.slot + 1) % RING;
    if (g.slot_serial[g.slot] > g.completed) {      /* the ring is full: the oldest batch must finish */
        double t0 = now_ms();
        vkWaitForFences(vkr.dev, 1, &g.fence[g.slot], VK_TRUE, UINT64_MAX);
        if (g.slot_serial[g.slot] > g.completed) g.completed = g.slot_serial[g.slot];
        st.waits++;
        st.wait_ms += now_ms() - t0;
    }
    update_completed();
    ring_retire();
    begin_cmd();
}

int vkr_done(uint64_t serial)
{
    if (serial <= g.completed) return 1;
    if (serial >= g.serial) return 0;
    update_completed();
    return serial <= g.completed;
}

void vkr_wait(uint64_t serial)
{
    int i;
    double t0;
    if (serial <= g.completed) return;
    if (serial >= g.serial) vkr_submit();
    t0 = now_ms();
    for (i = 0; i < RING; i++)
        if (g.slot_serial[i] == serial) {
            vkWaitForFences(vkr.dev, 1, &g.fence[i], VK_TRUE, UINT64_MAX);
            break;
        }
    if (i == RING) vkQueueWaitIdle(vkr.queue);
    if (serial > g.completed) g.completed = serial;
    update_completed();
    st.waits++;
    st.wait_ms += now_ms() - t0;
}

void vkr_wait_idle(void)
{
    if (g.recorded) vkr_submit();
    vkQueueWaitIdle(vkr.queue);
    g.completed = g.serial - 1;
    collect();
}

/* ======================================================================== */
/* barriers and passes                                                      */
/* ======================================================================== */
static struct {
    int active;
    VkrImage *color[4];
    VkImageView color_view[4];
    uint32_t ncolor;
    VkrImage *depth;
    VkImageView depth_view;
    uint32_t w, h;
    /* clears waiting for the pass to begin (its load ops) */
    uint32_t pending_color;
    float pending_rgba[4][4];
    VkImageAspectFlags pending_ds;
    float pending_depth;
    uint32_t pending_stencil;
} pass;

static void barrier(void)
{
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(vkr_cmd(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb,
                         0, NULL, 0, NULL);
    st.barriers++;
}

static void query_suspend(void);
static void query_resume(void);
static void flush_pending_clears(void);

void vkr_end_pass(void)
{
    if (!pass.active) { flush_pending_clears(); return; }
    query_suspend();
    g.end_rendering(g.cmd[g.slot]);
    pass.active = 0;
}

int vkr_in_pass(void) { return pass.active; }

/* work that cannot be inside a pass: ends it and orders it after everything before */
static VkCommandBuffer outside(void)
{
    vkr_end_pass();
    barrier();
    return vkr_cmd();
}

void vkr_set_targets(VkrImage *const *color, const VkImageView *color_views, uint32_t ncolor, VkrImage *depth,
                     VkImageView depth_view)
{
    uint32_t i;
    int same = ncolor == pass.ncolor && depth == pass.depth && (!depth || depth_view == pass.depth_view);
    for (i = 0; same && i < ncolor; i++)
        if (color[i] != pass.color[i] || (color[i] && color_views[i] != pass.color_view[i])) same = 0;
    if (same) return;
    vkr_end_pass();
    for (i = 0; i < 4; i++) {
        pass.color[i] = i < ncolor ? color[i] : NULL;
        pass.color_view[i] = i < ncolor && color[i] ? (color_views && color_views[i] ? color_views[i] : color[i]->target)
                                                   : VK_NULL_HANDLE;
    }
    pass.ncolor = ncolor;
    while (pass.ncolor && !pass.color[pass.ncolor - 1]) pass.ncolor--;
    pass.depth = depth;
    pass.depth_view = depth ? (depth_view ? depth_view : depth->target) : VK_NULL_HANDLE;
}

static int begin_pass(void)
{
    VkRenderingInfoKHR ri = { VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
    VkRenderingAttachmentInfoKHR ca[4], da, sa;
    uint32_t i, w = 0, h = 0;
    if (pass.active) return 1;
    for (i = 0; i < pass.ncolor; i++) {
        memset(&ca[i], 0, sizeof ca[i]);
        ca[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR;
        if (!pass.color[i]) continue;
        ca[i].imageView = pass.color_view[i];
        ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = (pass.pending_color & (1u << i)) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        memcpy(ca[i].clearValue.color.float32, pass.pending_rgba[i], 16);
        ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (!w || pass.color[i]->w < w) w = pass.color[i]->w;
        if (!h || pass.color[i]->h < h) h = pass.color[i]->h;
        pass.color[i]->busy = pass.color[i]->written = g.serial;
    }
    memset(&da, 0, sizeof da);
    da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR;
    sa = da;
    if (pass.depth) {
        da.imageView = pass.depth_view;
        da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        sa = da;
        da.loadOp = (pass.pending_ds & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        sa.loadOp = (pass.pending_ds & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        da.clearValue.depthStencil.depth = sa.clearValue.depthStencil.depth = pass.pending_depth;
        da.clearValue.depthStencil.stencil = sa.clearValue.depthStencil.stencil = pass.pending_stencil;
        if (!w || pass.depth->w < w) w = pass.depth->w;
        if (!h || pass.depth->h < h) h = pass.depth->h;
        pass.depth->busy = pass.depth->written = g.serial;
    }
    pass.pending_color = 0;
    pass.pending_ds = 0;
    if (!w || !h) return 0;
    barrier();
    ri.renderArea.extent.width = w;
    ri.renderArea.extent.height = h;
    ri.layerCount = 1;
    ri.colorAttachmentCount = pass.ncolor;
    ri.pColorAttachments = ca;
    ri.pDepthAttachment = pass.depth ? &da : NULL;
    ri.pStencilAttachment = pass.depth && (pass.depth->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? &sa : NULL;
    g.begin_rendering(vkr_cmd(), &ri);
    pass.active = 1;
    pass.w = w;
    pass.h = h;
    st.passes++;
    query_resume();
    return 1;
}

/* clears that never got a pass (targets changed or a transfer came first) */
static void flush_pending_clears(void)
{
    uint32_t i;
    uint32_t colors = pass.pending_color;
    VkImageAspectFlags ds = pass.pending_ds;
    if (!colors && !ds) return;
    pass.pending_color = 0;
    pass.pending_ds = 0;
    barrier();
    for (i = 0; i < pass.ncolor; i++)
        if ((colors & (1u << i)) && pass.color[i]) {
            VkClearColorValue cv;
            VkImageSubresourceRange r = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            memcpy(cv.float32, pass.pending_rgba[i], 16);
            vkCmdClearColorImage(vkr_cmd(), pass.color[i]->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &r);
            pass.color[i]->busy = pass.color[i]->written = g.serial;
        }
    if (ds && pass.depth) {
        VkClearDepthStencilValue dv = { pass.pending_depth, pass.pending_stencil };
        VkImageSubresourceRange r = { ds & pass.depth->aspect, 0, 1, 0, 1 };
        vkCmdClearDepthStencilImage(vkr_cmd(), pass.depth->img, VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &r);
        pass.depth->busy = pass.depth->written = g.serial;
    }
}

void vkr_clear_targets(uint32_t color_mask, const float rgba[4], VkImageAspectFlags ds, float depth, uint32_t stencil,
                       const VkRect2D *rect)
{
    uint32_t i, w = 0, h = 0;
    for (i = 0; i < pass.ncolor; i++)
        if (pass.color[i]) { if (!w || pass.color[i]->w < w) w = pass.color[i]->w; if (!h || pass.color[i]->h < h) h = pass.color[i]->h; }
    if (pass.depth) { if (!w || pass.depth->w < w) w = pass.depth->w; if (!h || pass.depth->h < h) h = pass.depth->h; }
    if (!pass.depth) ds = 0;
    else ds &= pass.depth->aspect;
    color_mask &= (1u << pass.ncolor) - 1;
    if (!color_mask && !ds) return;
    /* a whole-target clear before the pass begins: the pass's load op */
    if (!pass.active && (!rect || (rect->offset.x <= 0 && rect->offset.y <= 0 &&
                                   rect->offset.x + (int32_t)rect->extent.width >= (int32_t)w &&
                                   rect->offset.y + (int32_t)rect->extent.height >= (int32_t)h))) {
        for (i = 0; i < 4; i++)
            if (color_mask & (1u << i)) { pass.pending_color |= 1u << i; memcpy(pass.pending_rgba[i], rgba, 16); }
        if (ds) {
            pass.pending_ds |= ds;
            if (ds & VK_IMAGE_ASPECT_DEPTH_BIT) pass.pending_depth = depth;
            if (ds & VK_IMAGE_ASPECT_STENCIL_BIT) pass.pending_stencil = stencil;
        }
        return;
    }
    if (!begin_pass()) return;
    {
        VkClearAttachment ca[5];
        VkClearRect cr;
        uint32_t n = 0;
        for (i = 0; i < pass.ncolor; i++)
            if ((color_mask & (1u << i)) && pass.color[i]) {
                ca[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                ca[n].colorAttachment = i;
                memcpy(ca[n].clearValue.color.float32, rgba, 16);
                n++;
            }
        if (ds) {
            ca[n].aspectMask = ds;
            ca[n].colorAttachment = 0;
            ca[n].clearValue.depthStencil.depth = depth;
            ca[n].clearValue.depthStencil.stencil = stencil;
            n++;
        }
        if (rect) {
            int32_t x0 = rect->offset.x > 0 ? rect->offset.x : 0, y0 = rect->offset.y > 0 ? rect->offset.y : 0;
            int32_t x1 = rect->offset.x + (int32_t)rect->extent.width, y1 = rect->offset.y + (int32_t)rect->extent.height;
            if (x1 > (int32_t)pass.w) x1 = (int32_t)pass.w;
            if (y1 > (int32_t)pass.h) y1 = (int32_t)pass.h;
            if (x1 <= x0 || y1 <= y0) return;
            cr.rect.offset.x = x0; cr.rect.offset.y = y0;
            cr.rect.extent.width = (uint32_t)(x1 - x0); cr.rect.extent.height = (uint32_t)(y1 - y0);
        } else {
            cr.rect.offset.x = cr.rect.offset.y = 0;
            cr.rect.extent.width = pass.w;
            cr.rect.extent.height = pass.h;
        }
        cr.baseArrayLayer = 0;
        cr.layerCount = 1;
        if (n) vkCmdClearAttachments(vkr_cmd(), n, ca, 1, &cr);
    }
}

/* ======================================================================== */
/* buffers and the transient ring                                           */
/* ======================================================================== */
static int make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, int host, VkBuffer *buf, VkDeviceMemory *mem,
                       uint8_t **ptr)
{
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ci.size = size ? size : 4;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vkr.dev, &ci, NULL, buf) != VK_SUCCESS) return 0;
    vkGetBufferMemoryRequirements(vkr.dev, *buf, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = host == 2
        ? mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                   VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        : host ? mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
               : mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(vkr.dev, &ai, NULL, mem) != VK_SUCCESS) {
        vkDestroyBuffer(vkr.dev, *buf, NULL);
        return 0;
    }
    vkBindBufferMemory(vkr.dev, *buf, *mem, 0);
    if (ptr) {
        *ptr = NULL;
        if (host) vkMapMemory(vkr.dev, *mem, 0, VK_WHOLE_SIZE, 0, (void **)ptr);
    }
    return 1;
}

#define ALL_BUFFER_USAGE (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | \
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | \
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT)

VkrBuffer *vkr_buffer_create(VkDeviceSize size, int host_visible)
{
    VkrBuffer *b = (VkrBuffer *)calloc(1, sizeof *b);
    if (!b) return NULL;
    b->size = size;
    if (!make_buffer(size, ALL_BUFFER_USAGE, host_visible, &b->buf, &b->mem, &b->ptr)) { free(b); return NULL; }
    return b;
}

static void buffer_free_fn(void *p)
{
    VkrBuffer *b = (VkrBuffer *)p;
    vkDestroyBuffer(vkr.dev, b->buf, NULL);
    vkFreeMemory(vkr.dev, b->mem, NULL);
    free(b);
}
void vkr_buffer_release(VkrBuffer *b) { if (b) vkr_defer(buffer_free_fn, b); }

/* The ring: chunks of host memory handed out per batch, reused once their batch is done. */
#define RING_CHUNK (4u << 20)
typedef struct Chunk { struct Chunk *next; VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size, used;
                       uint64_t serial; } Chunk;
static Chunk *s_chunks_busy, *s_chunks_free, *s_chunk_cur;

static void ring_retire(void)
{
    Chunk **p = &s_chunks_busy;
    /* the current chunk belongs to the batch just sent */
    if (s_chunk_cur) { s_chunk_cur->serial = g.serial - 1; s_chunk_cur->next = s_chunks_busy; s_chunks_busy = s_chunk_cur; s_chunk_cur = NULL; }
    while (*p) {
        Chunk *c = *p;
        if (c->serial <= g.completed) { *p = c->next; c->used = 0; c->next = s_chunks_free; s_chunks_free = c; }
        else p = &c->next;
    }
}

void *vkr_ring_alloc(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off)
{
    VkDeviceSize at;
    if (align < 16) align = 16;
    if (align < vkr.props.limits.minUniformBufferOffsetAlignment) align = vkr.props.limits.minUniformBufferOffsetAlignment;
    if (s_chunk_cur) {
        at = (s_chunk_cur->used + align - 1) & ~(align - 1);
        if (at + n <= s_chunk_cur->size) goto take;
        s_chunk_cur->serial = g.serial;
        s_chunk_cur->next = s_chunks_busy;
        s_chunks_busy = s_chunk_cur;
        s_chunk_cur = NULL;
    }
    {
        Chunk **p = &s_chunks_free;
        while (*p && (*p)->size < n) p = &(*p)->next;
        if (*p) { s_chunk_cur = *p; *p = s_chunk_cur->next; }
        else {
            Chunk *c = (Chunk *)calloc(1, sizeof *c);
            if (!c) return NULL;
            c->size = n > RING_CHUNK ? n : RING_CHUNK;
            if (!make_buffer(c->size, ALL_BUFFER_USAGE, 1, &c->buf, &c->mem, &c->ptr)) { free(c); return NULL; }
            s_chunk_cur = c;
        }
        s_chunk_cur->used = 0;
        at = 0;
    }
take:
    s_chunk_cur->used = at + n;
    *buf = s_chunk_cur->buf;
    *off = at;
    return s_chunk_cur->ptr + at;
}

void vkr_buffer_update(VkrBuffer *b, VkDeviceSize off, const void *data, VkDeviceSize n)
{
    if (!b || !n) return;
    if (b->ptr && b->busy <= g.completed) { memcpy(b->ptr + off, data, n); return; }
    {
        VkBuffer src;
        VkDeviceSize soff;
        void *p = vkr_ring_alloc(n, 16, &src, &soff);
        VkBufferCopy bc;
        if (!p) return;
        memcpy(p, data, n);
        bc.srcOffset = soff; bc.dstOffset = off; bc.size = n;
        vkCmdCopyBuffer(outside(), src, b->buf, 1, &bc);
        b->busy = b->written = g.serial;
    }
}

/* ======================================================================== */
/* images                                                                   */
/* ======================================================================== */
#define MAX_SUBVIEWS 24
typedef struct {
    VkImageView view;
    VkImageViewType type;
    VkFormat format;
    VkImageAspectFlags aspect;
    uint32_t level, nlevels, layer, nlayers;
    int alpha_one;
} SubView;
typedef struct {
    VkrImage im;
    SubView sub[MAX_SUBVIEWS];
    int nsub;
} ImageX;

static VkImageView make_view(VkImage img, VkImageViewType type, VkFormat f, VkImageAspectFlags aspect, uint32_t level,
                             uint32_t nlevels, uint32_t layer, uint32_t nlayers, int alpha_one)
{
    VkImageViewCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    VkImageView v = VK_NULL_HANDLE;
    ci.image = img;
    ci.viewType = type;
    ci.format = f;
    ci.components.r = ci.components.g = ci.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
    ci.components.a = alpha_one ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_IDENTITY;
    ci.subresourceRange.aspectMask = aspect;
    ci.subresourceRange.baseMipLevel = level;
    ci.subresourceRange.levelCount = nlevels;
    ci.subresourceRange.baseArrayLayer = layer;
    ci.subresourceRange.layerCount = nlayers;
    if (vkCreateImageView(vkr.dev, &ci, NULL, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    return v;
}

static int is_depth_format(VkFormat f)
{
    return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D32_SFLOAT ||
           f == VK_FORMAT_D16_UNORM;
}
static int has_stencil(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }

VkrImage *vkr_image_create(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkFormat format, uint32_t flags,
                           uint32_t samples)
{
    ImageX *x = (ImageX *)calloc(1, sizeof *x);
    VkrImage *im = &x->im;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    int depth = is_depth_format(format);
    if (!x) return NULL;
    if (format == VK_FORMAT_D24_UNORM_S8_UINT && !vkr.has_d24s8) format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    im->format = format;
    im->w = w ? w : 1;
    im->h = h ? h : 1;
    im->levels = levels ? levels : 1;
    im->layers = layers ? layers : 1;
    im->flags = flags;
    im->samples = samples ? samples : 1;
    im->refs = 1;
    im->aspect = depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil(format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0))
                       : VK_IMAGE_ASPECT_COLOR_BIT;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent.width = im->w;
    ci.extent.height = im->h;
    ci.extent.depth = 1;
    ci.mipLevels = im->levels;
    ci.arrayLayers = im->layers;
    ci.samples = (VkSampleCountFlagBits)im->samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (flags & VKR_IMG_SAMPLED) ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (flags & VKR_IMG_COLOR) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (depth) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (flags & VKR_IMG_STORAGE) ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (flags & VKR_IMG_CUBE) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (!depth) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    pthread_mutex_lock(&g.lock);
    if (vkCreateImage(vkr.dev, &ci, NULL, &im->img) != VK_SUCCESS) {
        pthread_mutex_unlock(&g.lock);
        VKR_LOG("image %ux%u format %d failed\n", w, h, (int)format);
        free(x);
        return NULL;
    }
    vkGetImageMemoryRequirements(vkr.dev, im->img, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (vkAllocateMemory(vkr.dev, &ai, NULL, &im->mem) != VK_SUCCESS) {
        vkDestroyImage(vkr.dev, im->img, NULL);
        pthread_mutex_unlock(&g.lock);
        VKR_LOG("out of memory for a %ux%u image\n", w, h);
        free(x);
        return NULL;
    }
    vkBindImageMemory(vkr.dev, im->img, im->mem, 0);
    if (flags & (VKR_IMG_SAMPLED | VKR_IMG_STORAGE)) {
        VkImageAspectFlags a = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        im->view = make_view(im->img, (flags & VKR_IMG_CUBE) ? VK_IMAGE_VIEW_TYPE_CUBE
                                    : im->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                             format, a, 0, im->levels, 0, (flags & VKR_IMG_CUBE) ? 6 : im->layers, 0);
        if (depth) {
            im->depth_view = im->view;
            if (has_stencil(format))
                im->stencil_view = make_view(im->img, VK_IMAGE_VIEW_TYPE_2D, format, VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1, 0);
        }
    }
    if (flags & VKR_IMG_COLOR)
        im->target = make_view(im->img, VK_IMAGE_VIEW_TYPE_2D, format, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    else if (depth)
        im->target = make_view(im->img, VK_IMAGE_VIEW_TYPE_2D, format, im->aspect, 0, 1, 0, 1, 0);
    pthread_mutex_unlock(&g.lock);
    /* into GENERAL once */
    vkr_end_pass();
    ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = im->img;
    ib.subresourceRange.aspectMask = im->aspect;
    ib.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    ib.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    vkCmdPipelineBarrier(vkr_cmd(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL,
                         0, NULL, 1, &ib);
    return im;
}

VkrImage *vkr_image_create_bc(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkFormat bc_format,
                              uint32_t flags)
{
    VkrImage *im;
    int srgb = bc_format == VK_FORMAT_BC1_RGBA_SRGB_BLOCK || bc_format == VK_FORMAT_BC2_SRGB_BLOCK ||
               bc_format == VK_FORMAT_BC3_SRGB_BLOCK || bc_format == VK_FORMAT_BC7_SRGB_BLOCK;
    if (vkr.has_bc) return vkr_image_create(w, h, levels, layers, bc_format, flags, 1);
    im = vkr_image_create(w, h, levels, layers, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, flags, 1);
    if (im) im->bc_format = bc_format;
    return im;
}

void vkr_image_ref(VkrImage *im) { if (im) im->refs++; }

static void image_free_fn(void *p)
{
    ImageX *x = (ImageX *)p;
    int i;
    for (i = 0; i < x->nsub; i++) vkDestroyImageView(vkr.dev, x->sub[i].view, NULL);
    if (x->im.view) vkDestroyImageView(vkr.dev, x->im.view, NULL);
    if (x->im.target) vkDestroyImageView(vkr.dev, x->im.target, NULL);
    if (x->im.stencil_view) vkDestroyImageView(vkr.dev, x->im.stencil_view, NULL);
    vkDestroyImage(vkr.dev, x->im.img, NULL);
    vkFreeMemory(vkr.dev, x->im.mem, NULL);
    free(x);
}

void vkr_image_release(VkrImage *im)
{
    if (!im || --im->refs > 0) return;
    {
        uint32_t i;
        for (i = 0; i < 4; i++) if (pass.color[i] == im) { vkr_end_pass(); pass.color[i] = NULL; }
        if (pass.depth == im) { vkr_end_pass(); pass.depth = NULL; }
    }
    vkr_defer(image_free_fn, (ImageX *)im);
}

VkImageView vkr_image_subview(VkrImage *im, VkImageViewType type, VkFormat format, VkImageAspectFlags aspect,
                              uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, int alpha_one)
{
    ImageX *x = (ImageX *)im;
    int i;
    VkImageView v;
    if (!format) format = im->format;
    if (im->bc_format) format = im->format;     /* decoded storage */
    for (i = 0; i < x->nsub; i++) {
        SubView *s = &x->sub[i];
        if (s->type == type && s->format == format && s->aspect == aspect && s->level == level && s->nlevels == nlevels &&
            s->layer == layer && s->nlayers == nlayers && s->alpha_one == alpha_one)
            return s->view;
    }
    v = make_view(im->img, type, format, aspect, level, nlevels, layer, nlayers, alpha_one);
    if (!v) return VK_NULL_HANDLE;
    if (x->nsub == MAX_SUBVIEWS) {      /* full: drop the oldest once the GPU is done with it */
        VkImageView *old = (VkImageView *)malloc(sizeof *old);
        extern void vkr_view_free_fn(void *);
        if (old) { *old = x->sub[0].view; vkr_defer(vkr_view_free_fn, old); }
        memmove(&x->sub[0], &x->sub[1], sizeof x->sub[0] * (MAX_SUBVIEWS - 1));
        x->nsub--;
    }
    x->sub[x->nsub].view = v;
    x->sub[x->nsub].type = type;
    x->sub[x->nsub].format = format;
    x->sub[x->nsub].aspect = aspect;
    x->sub[x->nsub].level = level;
    x->sub[x->nsub].nlevels = nlevels;
    x->sub[x->nsub].layer = layer;
    x->sub[x->nsub].nlayers = nlayers;
    x->sub[x->nsub].alpha_one = alpha_one;
    x->nsub++;
    return v;
}
void vkr_view_free_fn(void *p) { vkDestroyImageView(vkr.dev, *(VkImageView *)p, NULL); free(p); }

static uint32_t bc_number(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: case VK_FORMAT_BC1_RGB_UNORM_BLOCK: return 1;
    case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: return 2;
    case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: return 3;
    case VK_FORMAT_BC4_UNORM_BLOCK: return 4;
    case VK_FORMAT_BC5_UNORM_BLOCK: return 5;
    case VK_FORMAT_BC7_UNORM_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK: return 7;
    default: return 0;
    }
}

static uint32_t format_bytes(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16: case VK_FORMAT_B4G4R4A4_UNORM_PACK16: case VK_FORMAT_A4R4G4B4_UNORM_PACK16:
    case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_R16_UNORM: case VK_FORMAT_D16_UNORM: return 2;
    case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return 8;
    case VK_FORMAT_R32G32B32_SFLOAT: return 12;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    default: return 4;
    }
}

void vkr_image_upload(VkrImage *im, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      const void *data, uint32_t pitch)
{
    VkBufferImageCopy bc;
    VkBuffer src;
    VkDeviceSize off;
    uint8_t *dst;
    uint32_t r, lw = im->w >> level, lh = im->h >> level;
    uint32_t bc_n = im->bc_format ? bc_number(im->bc_format) : bc_number(im->format);
    if (!lw) lw = 1;
    if (!lh) lh = 1;
    if (!w || !h) return;
    memset(&bc, 0, sizeof bc);
    if (im->bc_format) {                    /* decoded here */
        uint32_t bw = (w + 3) & ~3u, bh = (h + 3) & ~3u;
        dst = (uint8_t *)vkr_ring_alloc((VkDeviceSize)bw * bh * 4, 16, &src, &off);
        if (!dst) return;
        vkd_bc_decode((int)bc_n, (const uint8_t *)data, pitch, w, h, dst, bw * 4);
        bc.bufferRowLength = bw;
        st.upload_bytes += (uint64_t)bw * bh * 4;
    } else if (bc_n) {                      /* native BC: whole blocks */
        uint32_t bsize = (bc_n == 1 || bc_n == 4) ? 8 : 16, row = ((w + 3) / 4) * bsize, rows = (h + 3) / 4;
        dst = (uint8_t *)vkr_ring_alloc((VkDeviceSize)row * rows, 16, &src, &off);
        if (!dst) return;
        for (r = 0; r < rows; r++) memcpy(dst + (size_t)r * row, (const uint8_t *)data + (size_t)r * pitch, row);
        bc.bufferRowLength = ((w + 3) / 4) * 4;
        if (x + ((w + 3) & ~3u) > lw) w = lw - x; else w = (w + 3) & ~3u;
        if (y + ((h + 3) & ~3u) > lh) h = lh - y; else h = (h + 3) & ~3u;
        st.upload_bytes += (uint64_t)row * rows;
    } else {
        uint32_t row = w * format_bytes(im->format);
        dst = (uint8_t *)vkr_ring_alloc((VkDeviceSize)row * h, 16, &src, &off);
        if (!dst) return;
        if (pitch == row) memcpy(dst, data, (size_t)row * h);
        else for (r = 0; r < h; r++) memcpy(dst + (size_t)r * row, (const uint8_t *)data + (size_t)r * pitch, row);
        bc.bufferRowLength = w;
        st.upload_bytes += (uint64_t)row * h;
    }
    bc.bufferOffset = off;
    bc.imageSubresource.aspectMask = (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    bc.imageSubresource.mipLevel = level;
    bc.imageSubresource.baseArrayLayer = layer;
    bc.imageSubresource.layerCount = 1;
    bc.imageOffset.x = (int32_t)x;
    bc.imageOffset.y = (int32_t)y;
    bc.imageExtent.width = w;
    bc.imageExtent.height = h;
    bc.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(outside(), src, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    im->busy = im->written = g.serial;
    st.uploads++;
}

void vkr_image_upload_depth(VkrImage *im, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void *d24s8,
                            uint32_t pitch)
{
    VkBufferImageCopy bc[2];
    VkBuffer src;
    VkDeviceSize off;
    uint32_t r, c, n = 1;
    int f32 = im->format == VK_FORMAT_D32_SFLOAT_S8_UINT || im->format == VK_FORMAT_D32_SFLOAT;
    VkDeviceSize dbytes = ((VkDeviceSize)w * h * 4 + 15) & ~15ull;
    uint8_t *p;
    if (!w || !h || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) return;
    p = (uint8_t *)vkr_ring_alloc(dbytes + (VkDeviceSize)w * h, 16, &src, &off);
    if (!p) return;
    for (r = 0; r < h; r++) {
        const uint32_t *in = (const uint32_t *)((const uint8_t *)d24s8 + (size_t)r * pitch);
        uint32_t *d = (uint32_t *)p + (size_t)r * w;
        uint8_t *s = p + dbytes + (size_t)r * w;
        for (c = 0; c < w; c++) {
            uint32_t v = in[c] & 0x00FFFFFFu;
            if (f32) { float f = (float)v / 16777215.0f; memcpy(&d[c], &f, 4); }
            else d[c] = v;
            s[c] = (uint8_t)(in[c] >> 24);
        }
    }
    memset(bc, 0, sizeof bc);
    bc[0].bufferOffset = off;
    bc[0].bufferRowLength = w;
    bc[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    bc[0].imageSubresource.layerCount = 1;
    bc[0].imageOffset.x = (int32_t)x;
    bc[0].imageOffset.y = (int32_t)y;
    bc[0].imageExtent.width = w;
    bc[0].imageExtent.height = h;
    bc[0].imageExtent.depth = 1;
    if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
        bc[1] = bc[0];
        bc[1].bufferOffset = off + dbytes;
        bc[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        n = 2;
    }
    vkCmdCopyBufferToImage(outside(), src, im->img, VK_IMAGE_LAYOUT_GENERAL, n, bc);
    im->busy = im->written = g.serial;
    st.uploads++;
}

void vkr_image_copy(VkrImage *dst, uint32_t dlevel, uint32_t dlayer, int32_t dx, int32_t dy, VkrImage *src,
                    uint32_t slevel, uint32_t slayer, int32_t sx, int32_t sy, uint32_t w, uint32_t h)
{
    VkImageCopy ic;
    if (!dst || !src || !w || !h) return;
    memset(&ic, 0, sizeof ic);
    ic.srcSubresource.aspectMask = src->aspect;
    ic.srcSubresource.mipLevel = slevel;
    ic.srcSubresource.baseArrayLayer = slayer;
    ic.srcSubresource.layerCount = 1;
    ic.dstSubresource = ic.srcSubresource;
    ic.dstSubresource.aspectMask = dst->aspect;
    ic.dstSubresource.mipLevel = dlevel;
    ic.dstSubresource.baseArrayLayer = dlayer;
    ic.srcOffset.x = sx; ic.srcOffset.y = sy;
    ic.dstOffset.x = dx; ic.dstOffset.y = dy;
    ic.extent.width = w; ic.extent.height = h; ic.extent.depth = 1;
    vkCmdCopyImage(outside(), src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    dst->busy = dst->written = src->busy = g.serial;
}

void vkr_image_blit(VkrImage *dst, uint32_t dlevel, int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1, VkrImage *src,
                    uint32_t slevel, int32_t sx0, int32_t sy0, int32_t sx1, int32_t sy1, VkFilter f)
{
    VkImageBlit b;
    memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = src->aspect;
    b.srcSubresource.mipLevel = slevel;
    b.srcSubresource.layerCount = 1;
    b.dstSubresource = b.srcSubresource;
    b.dstSubresource.aspectMask = dst->aspect;
    b.dstSubresource.mipLevel = dlevel;
    b.srcOffsets[0].x = sx0; b.srcOffsets[0].y = sy0; b.srcOffsets[1].x = sx1; b.srcOffsets[1].y = sy1; b.srcOffsets[1].z = 1;
    b.dstOffsets[0].x = dx0; b.dstOffsets[0].y = dy0; b.dstOffsets[1].x = dx1; b.dstOffsets[1].y = dy1; b.dstOffsets[1].z = 1;
    vkCmdBlitImage(outside(), src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, f);
    dst->busy = dst->written = src->busy = g.serial;
}

void vkr_image_resolve(VkrImage *dst, VkrImage *src)
{
    if (src->samples <= 1) { vkr_image_copy(dst, 0, 0, 0, 0, src, 0, 0, 0, 0, src->w, src->h); return; }
    {
        VkImageResolve r;
        memset(&r, 0, sizeof r);
        r.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        r.srcSubresource.layerCount = 1;
        r.dstSubresource = r.srcSubresource;
        r.extent.width = src->w; r.extent.height = src->h; r.extent.depth = 1;
        vkCmdResolveImage(outside(), src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        dst->busy = dst->written = src->busy = g.serial;
    }
}

void vkr_image_gen_mips(VkrImage *im)
{
    uint32_t l, m;
    for (l = 0; l < im->layers; l++)
        for (m = 1; m < im->levels; m++) {
            int32_t sw = (int32_t)(im->w >> (m - 1)), sh = (int32_t)(im->h >> (m - 1));
            VkImageBlit b;
            memset(&b, 0, sizeof b);
            b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b.srcSubresource.mipLevel = m - 1;
            b.dstSubresource.mipLevel = m;
            b.srcSubresource.baseArrayLayer = b.dstSubresource.baseArrayLayer = l;
            b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
            b.srcOffsets[1].x = sw > 0 ? sw : 1; b.srcOffsets[1].y = sh > 0 ? sh : 1; b.srcOffsets[1].z = 1;
            b.dstOffsets[1].x = sw / 2 > 0 ? sw / 2 : 1; b.dstOffsets[1].y = sh / 2 > 0 ? sh / 2 : 1; b.dstOffsets[1].z = 1;
            vkCmdBlitImage(outside(), im->img, VK_IMAGE_LAYOUT_GENERAL, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                           VK_FILTER_LINEAR);
        }
    im->busy = im->written = g.serial;
}

void vkr_image_clear_color(VkrImage *im, const float rgba[4])
{
    VkClearColorValue cv;
    VkImageSubresourceRange r = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    memcpy(cv.float32, rgba, 16);
    vkCmdClearColorImage(outside(), im->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &r);
    im->busy = im->written = g.serial;
}

void vkr_image_clear_depth(VkrImage *im, VkImageAspectFlags aspect, float depth, uint32_t stencil)
{
    VkClearDepthStencilValue dv = { depth, stencil };
    VkImageSubresourceRange r = { aspect & im->aspect, 0, 1, 0, 1 };
    if (!r.aspectMask) return;
    vkCmdClearDepthStencilImage(outside(), im->img, VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &r);
    im->busy = im->written = g.serial;
}

/* ======================================================================== */
/* readbacks                                                                */
/* ======================================================================== */
typedef struct { uint32_t stencil_off, depth_kind, merged; } RbExtra;   /* kept after the bytes */

int vkr_readback_alloc(VkrReadback *rb, VkDeviceSize size)
{
    memset(rb, 0, sizeof *rb);
    rb->size = size;
    return make_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 2, &rb->buf, &rb->mem,
                       &rb->ptr);
}

typedef struct { VkBuffer buf; VkDeviceMemory mem; } RbFree;
static void rb_free_fn(void *p) { RbFree *f = (RbFree *)p; vkDestroyBuffer(vkr.dev, f->buf, NULL); vkFreeMemory(vkr.dev, f->mem, NULL); free(f); }
void vkr_readback_free(VkrReadback *rb)
{
    RbFree *f;
    if (!rb->buf) return;
    f = (RbFree *)malloc(sizeof *f);
    if (f) { f->buf = rb->buf; f->mem = rb->mem; vkr_defer(rb_free_fn, f); }
    memset(rb, 0, sizeof *rb);
}

/* Depth readbacks come back as the D3D/NV2A layout: 32-bit words, depth in the low 24 bits, stencil above.
 * The stencil plane is copied after the depth words and merged on map. */
static struct { VkrReadback *rb; uint32_t stencil_off, kind, n; } s_rb_pending[64];
static int s_nrb_pending;

void vkr_readback_image(VkrReadback *rb, VkrImage *im, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h)
{
    VkBufferImageCopy bc[2];
    uint32_t n = 1, bpp = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? 4 : format_bytes(im->format);
    VkCommandBuffer c = outside();
    memset(bc, 0, sizeof bc);
    bc[0].bufferRowLength = w;
    bc[0].imageSubresource.aspectMask = (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                                : VK_IMAGE_ASPECT_COLOR_BIT;
    bc[0].imageSubresource.mipLevel = level;
    bc[0].imageSubresource.baseArrayLayer = layer;
    bc[0].imageSubresource.layerCount = 1;
    bc[0].imageOffset.x = (int32_t)x;
    bc[0].imageOffset.y = (int32_t)y;
    bc[0].imageExtent.width = w;
    bc[0].imageExtent.height = h;
    bc[0].imageExtent.depth = 1;
    rb->pitch = w * bpp;
    rb->w = w;
    rb->h = h;
    if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
        int i;
        uint32_t soff = (uint32_t)(((VkDeviceSize)w * h * 4 + 15) & ~15ull);
        if (soff + (VkDeviceSize)w * h > rb->size) { VKR_LOG("depth readback buffer too small\n"); return; }
        bc[1] = bc[0];
        bc[1].bufferOffset = soff;
        bc[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        n = 2;
        for (i = 0; i < s_nrb_pending; i++) if (s_rb_pending[i].rb == rb) break;
        if (i == s_nrb_pending && s_nrb_pending < 64) s_nrb_pending++;
        if (i < 64) {
            s_rb_pending[i].rb = rb;
            s_rb_pending[i].stencil_off = soff;
            s_rb_pending[i].kind = im->format == VK_FORMAT_D32_SFLOAT_S8_UINT ? 2 : 1;
            s_rb_pending[i].n = w * h;
        }
    }
    vkCmdCopyImageToBuffer(c, im->img, VK_IMAGE_LAYOUT_GENERAL, rb->buf, n, bc);
    rb->serial = g.serial;
    im->busy = g.serial;
    st.readbacks++;
}

const uint8_t *vkr_readback_map(VkrReadback *rb, int dont_wait)
{
    int i;
    if (!vkr_done(rb->serial)) {
        if (dont_wait) {
            if (rb->serial >= g.serial) vkr_submit();
            return NULL;
        }
        vkr_wait(rb->serial);
    }
    for (i = 0; i < s_nrb_pending; i++)
        if (s_rb_pending[i].rb == rb) {
            uint32_t k, n = s_rb_pending[i].n;
            uint32_t *wd = (uint32_t *)rb->ptr;
            const uint8_t *sp = rb->ptr + s_rb_pending[i].stencil_off;
            for (k = 0; k < n; k++) {
                uint32_t d;
                if (s_rb_pending[i].kind == 2) {
                    float f;
                    memcpy(&f, &wd[k], 4);
                    if (f < 0) f = 0;
                    if (f > 1) f = 1;
                    d = (uint32_t)(f * 16777215.0f + 0.5f);
                } else d = wd[k] & 0x00FFFFFFu;
                wd[k] = d | ((uint32_t)sp[k] << 24);
            }
            s_rb_pending[i] = s_rb_pending[--s_nrb_pending];
            break;
        }
    return rb->ptr;
}

/* ======================================================================== */
/* shaders                                                                  */
/* ======================================================================== */
VkrShader *vkr_shader_spirv(const VkdShaderBlob *b)
{
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkrShader *s = (VkrShader *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->info = b->info;
    s->refs = 1;
    ci.codeSize = (size_t)b->nwords * 4;
    ci.pCode = b->words;
    pthread_mutex_lock(&g.lock);
    s->id = ++g.next_id;
    if (vkCreateShaderModule(vkr.dev, &ci, NULL, &s->mod) != VK_SUCCESS) { pthread_mutex_unlock(&g.lock); free(s); return NULL; }
    pthread_mutex_unlock(&g.lock);
    return s;
}

VkrShader *vkr_shader_hlsl(const char *src, size_t len, const char *name, const char *entry, uint32_t stage, char **log)
{
    static const char *const target[VKD_STAGES] = { "vs_5_0", "gs_5_0", "ps_5_0", "cs_5_0" };
    char *own = NULL;
    VkdShaderBlob *b = vkd_hlsl_compile(src, len, name, entry, target[stage], log ? log : &own);
    VkrShader *s;
    if (own) { fprintf(stderr, "[VKR] %s: %s\n", name, own); free(own); }
    if (!b) return NULL;
    s = vkr_shader_spirv(b);
    free(b);
    return s;
}

static void shader_free_fn(void *p) { VkrShader *s = (VkrShader *)p; vkDestroyShaderModule(vkr.dev, s->mod, NULL); free(s); }
void vkr_shader_release(VkrShader *s) { if (s && --s->refs <= 0) vkr_defer(shader_free_fn, s); }

/* ======================================================================== */
/* pipelines                                                                */
/* ======================================================================== */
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

/* the descriptor layout of a shader combination */
typedef struct Layout {
    struct Layout *next;
    uint64_t ids[3];
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkdShaderBinding bind[VKD_MAX_BINDINGS * 3];
    uint32_t nbind;
} Layout;
static Layout *s_layouts[256];

static Layout *get_layout(VkrShader *const sh[3], VkShaderStageFlags stages)
{
    uint64_t ids[3] = { sh[0] ? sh[0]->id : 0, sh[1] ? sh[1]->id : 0, sh[2] ? sh[2]->id : 0 };
    uint32_t h = (uint32_t)((ids[0] * 31 + ids[1] * 7 + ids[2]) & 255), i, k, s;
    Layout *l;
    VkDescriptorSetLayoutBinding b[VKD_MAX_BINDINGS * 3];
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkPipelineLayoutCreateInfo pci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    for (l = s_layouts[h]; l; l = l->next)
        if (!memcmp(l->ids, ids, sizeof ids)) return l;
    l = (Layout *)calloc(1, sizeof *l);
    if (!l) return NULL;
    memcpy(l->ids, ids, sizeof ids);
    for (s = 0; s < 3; s++) {
        if (!sh[s]) continue;
        for (i = 0; i < sh[s]->info.nbindings; i++) {
            for (k = 0; k < l->nbind; k++) if (l->bind[k].binding == sh[s]->info.bindings[i].binding) break;
            if (k == l->nbind && l->nbind < VKD_MAX_BINDINGS * 3) l->bind[l->nbind++] = sh[s]->info.bindings[i];
        }
    }
    for (i = 0; i < l->nbind; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].binding = l->bind[i].binding;
        b[i].descriptorType = desc_type(l->bind[i].kind);
        b[i].descriptorCount = l->bind[i].count;
        b[i].stageFlags = stages;
    }
    dci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    dci.bindingCount = l->nbind;
    dci.pBindings = b;
    if (vkCreateDescriptorSetLayout(vkr.dev, &dci, NULL, &l->dsl) != VK_SUCCESS) { free(l); return NULL; }
    pci.setLayoutCount = 1;
    pci.pSetLayouts = &l->dsl;
    if (vkCreatePipelineLayout(vkr.dev, &pci, NULL, &l->layout) != VK_SUCCESS) { free(l); return NULL; }
    l->next = s_layouts[h];
    s_layouts[h] = l;
    return l;
}

#define PIPE_HASH 8192
typedef struct Pipe { struct Pipe *next; VkrPipeKey key; VkPipeline pipe; } Pipe;
static Pipe *s_pipes[PIPE_HASH];

static uint32_t key_hash(const void *k, size_t n)
{
    const uint8_t *b = (const uint8_t *)k;
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

static VkPipeline get_pipeline(const VkrPipeKey *k, VkrShader *const sh[3], Layout *l)
{
    uint32_t h = key_hash(k, sizeof *k) & (PIPE_HASH - 1), i, nst = 0;
    Pipe *p;
    VkPipelineShaderStageCreateInfo stg[3];
    VkVertexInputBindingDescription vb[16];
    VkVertexInputAttributeDescription va[16];
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                             VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    VkPipelineRenderingCreateInfoKHR rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
    VkFormat cf[4];
    VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    static const VkShaderStageFlagBits bits[3] = { VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                                                    VK_SHADER_STAGE_FRAGMENT_BIT };
    for (p = s_pipes[h]; p; p = p->next)
        if (!memcmp(&p->key, k, sizeof *k)) return p->pipe;
    p = (Pipe *)calloc(1, sizeof *p);
    if (!p) return VK_NULL_HANDLE;
    p->key = *k;
    for (i = 0; i < 3; i++) {
        if (!sh[i]) continue;
        memset(&stg[nst], 0, sizeof stg[nst]);
        stg[nst].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stg[nst].stage = bits[i];
        stg[nst].module = sh[i]->mod;
        stg[nst].pName = "main";
        nst++;
    }
    for (i = 0; i < k->nattr; i++) {
        va[i].location = k->attr[i].location;
        va[i].binding = k->attr[i].binding;
        va[i].format = (VkFormat)k->attr[i].format;
        va[i].offset = k->attr[i].offset;
    }
    for (i = 0; i < k->nbind; i++) {
        vb[i].binding = k->binding[i];
        vb[i].stride = k->stride[i];
        vb[i].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    }
    vi.vertexBindingDescriptionCount = k->nbind;
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = k->nattr;
    vi.pVertexAttributeDescriptions = va;
    ia.topology = (VkPrimitiveTopology)k->topology;
    vps.viewportCount = vps.scissorCount = 1;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = k->cull;
    rs.frontFace = k->front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthClampEnable = k->depth_clamp && vkr.has_depth_clamp;
    rs.depthBiasEnable = k->bias;
    rs.depthBiasConstantFactor = k->bias_const;
    rs.depthBiasSlopeFactor = k->bias_slope;
    rs.depthBiasClamp = k->bias_clamp;
    rs.lineWidth = 1.0f;
    ms.rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    ds.depthTestEnable = k->depth_format && k->depth_test;
    ds.depthWriteEnable = k->depth_format && k->depth_write;
    ds.depthCompareOp = (VkCompareOp)k->depth_op;
    ds.stencilTestEnable = k->depth_format && k->stencil_test;
    ds.front = k->front;
    ds.back = k->back;
    for (i = 0; i < k->ncolor; i++) cf[i] = (VkFormat)k->color_format[i];
    cb.attachmentCount = k->ncolor;
    cb.pAttachments = k->blend;
    dy.dynamicStateCount = 4;
    dy.pDynamicStates = dyn;
    rci.colorAttachmentCount = k->ncolor;
    rci.pColorAttachmentFormats = cf;
    rci.depthAttachmentFormat = (VkFormat)k->depth_format;
    rci.stencilAttachmentFormat = has_stencil((VkFormat)k->depth_format) ? (VkFormat)k->depth_format : VK_FORMAT_UNDEFINED;
    pci.pNext = &rci;
    pci.stageCount = nst;
    pci.pStages = stg;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vps;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb;
    pci.pDynamicState = &dy;
    pci.layout = l->layout;
    if (vkCreateGraphicsPipelines(vkr.dev, g.pcache, 1, &pci, NULL, &p->pipe) != VK_SUCCESS) {
        static int reported;
        if (reported++ < 8) VKR_LOG("pipeline creation failed (%u stages, %u inputs, %u colour)\n", nst, k->nattr, k->ncolor);
        p->pipe = VK_NULL_HANDLE;
    }
    st.pipes++;
    p->next = s_pipes[h];
    s_pipes[h] = p;
    return p->pipe;
}

static void push_descriptors(VkPipelineBindPoint point, Layout *l, const VkrDraw *d, VkImageView *storage,
                             VkBuffer *storage_buf)
{
    VkWriteDescriptorSet w[VKD_MAX_BINDINGS * 3];
    VkDescriptorBufferInfo bi[VKD_MAX_BINDINGS * 3];
    VkDescriptorImageInfo ii[VKD_MAX_BINDINGS * 3];
    VkBufferView tv[VKD_MAX_BINDINGS * 3];
    uint32_t i, n = 0;
    for (i = 0; i < l->nbind; i++) {
        uint32_t b = l->bind[i].binding, stage, reg;
        if (point == VK_PIPELINE_BIND_POINT_COMPUTE) { stage = VKD_STAGE_CS; reg = b; }
        else { stage = b / VKD_BIND_STAGE; reg = b % VKD_BIND_STAGE; }
        memset(&w[n], 0, sizeof w[n]);
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[n].dstBinding = b;
        w[n].descriptorCount = 1;
        w[n].descriptorType = desc_type(l->bind[i].kind);
        switch (l->bind[i].kind) {
        case VKD_DESC_UBO: {
            uint32_t s = reg - VKD_BIND_B;
            if (s < 8 && d->cb[stage][s].buf) {
                bi[n].buffer = d->cb[stage][s].buf;
                bi[n].offset = d->cb[stage][s].off;
                bi[n].range = d->cb[stage][s].range;
            } else { bi[n].buffer = g.dummy_buf->buf; bi[n].offset = 0; bi[n].range = 65536; }
            if (bi[n].range > vkr.props.limits.maxUniformBufferRange) bi[n].range = vkr.props.limits.maxUniformBufferRange;
            w[n].pBufferInfo = &bi[n];
            break;
        }
        case VKD_DESC_SAMPLER: {
            uint32_t s = reg - VKD_BIND_S;
            ii[n].sampler = s < 8 && d->smp[stage][s] ? d->smp[stage][s] : g.dummy_sampler;
            ii[n].imageView = VK_NULL_HANDLE;
            w[n].pImageInfo = &ii[n];
            break;
        }
        case VKD_DESC_IMAGE: {
            uint32_t s = reg - VKD_BIND_T;
            ii[n].sampler = VK_NULL_HANDLE;
            ii[n].imageView = s < 16 && d->srv[stage][s] ? d->srv[stage][s] : g.dummy_img->view;
            ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            w[n].pImageInfo = &ii[n];
            break;
        }
        case VKD_DESC_TEXEL: {
            uint32_t s = reg - VKD_BIND_T;
            tv[n] = s < 16 && d->texel[stage][s] ? d->texel[stage][s] : g.dummy_texel;
            w[n].pTexelBufferView = &tv[n];
            break;
        }
        case VKD_DESC_SSBO: {
            VkBuffer sb = VK_NULL_HANDLE;
            VkDeviceSize so = 0, sr = VK_WHOLE_SIZE;
            if (reg >= VKD_BIND_U) { if (storage_buf) sb = storage_buf[(reg - VKD_BIND_U) & 7]; }
            else if (reg >= VKD_BIND_T && reg - VKD_BIND_T < 16 && d->sb[stage][reg - VKD_BIND_T].buf) {
                sb = d->sb[stage][reg - VKD_BIND_T].buf;
                so = d->sb[stage][reg - VKD_BIND_T].off;
                sr = d->sb[stage][reg - VKD_BIND_T].range ? d->sb[stage][reg - VKD_BIND_T].range : VK_WHOLE_SIZE;
            }
            bi[n].buffer = sb ? sb : g.dummy_buf->buf;
            bi[n].offset = sb ? so : 0;
            bi[n].range = sb ? sr : VK_WHOLE_SIZE;
            w[n].pBufferInfo = &bi[n];
            break;
        }
        case VKD_DESC_STORAGE_IMAGE: {
            VkImageView v = storage && reg >= VKD_BIND_U ? storage[(reg - VKD_BIND_U) & 7] : VK_NULL_HANDLE;
            ii[n].sampler = VK_NULL_HANDLE;
            ii[n].imageView = v ? v : g.dummy_img->view;
            ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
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
    if (n) g.push_desc(vkr_cmd(), point, l->layout, 0, n, w);
}

static int prepare(VkrDraw *d)
{
    VkrShader *sh[3] = { d->vs, d->gs, d->ps };
    Layout *l;
    VkPipeline p;
    VkCommandBuffer c;
    VkViewport vp;
    VkRect2D sc;
    uint32_t i;
    if (!d->vs || (!pass.ncolor && !pass.depth)) return 0;
    d->key.shader[0] = d->vs->id;
    d->key.shader[1] = d->gs ? d->gs->id : 0;
    d->key.shader[2] = d->ps ? d->ps->id : 0;
    d->key.ncolor = pass.ncolor;
    for (i = 0; i < 4; i++) d->key.color_format[i] = i < pass.ncolor && pass.color[i] ? pass.color[i]->format : 0;
    d->key.depth_format = pass.depth ? pass.depth->format : 0;
    d->key.samples = pass.ncolor && pass.color[0] ? pass.color[0]->samples : pass.depth ? pass.depth->samples : 1;
    l = get_layout(sh, VK_SHADER_STAGE_ALL_GRAPHICS);
    if (!l) return 0;
    p = get_pipeline(&d->key, sh, l);
    if (!p || !begin_pass()) return 0;
    c = vkr_cmd();
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    push_descriptors(VK_PIPELINE_BIND_POINT_GRAPHICS, l, d, NULL, NULL);
    /* D3D/NV2A y points down from the viewport's top: a negative height gives Vulkan the same */
    vp = d->viewport;
    if (vp.width <= 0 || vp.height <= 0) { vp.x = 0; vp.y = 0; vp.width = (float)pass.w; vp.height = (float)pass.h; vp.minDepth = 0; vp.maxDepth = 1; }
    vp.y += vp.height;
    vp.height = -vp.height;
    vkCmdSetViewport(c, 0, 1, &vp);
    sc = d->scissor;
    if (!sc.extent.width || !sc.extent.height) {
        if (d->scissor.extent.width == 0 && d->scissor.extent.height == 0 && (d->scissor.offset.x || d->scissor.offset.y)) {
            sc.extent.width = sc.extent.height = 0;     /* an empty scissor: nothing drawn */
        } else { sc.offset.x = sc.offset.y = 0; sc.extent.width = pass.w; sc.extent.height = pass.h; }
    }
    if (sc.offset.x < 0) { sc.extent.width = (int32_t)sc.extent.width + sc.offset.x > 0 ? sc.extent.width + sc.offset.x : 0; sc.offset.x = 0; }
    if (sc.offset.y < 0) { sc.extent.height = (int32_t)sc.extent.height + sc.offset.y > 0 ? sc.extent.height + sc.offset.y : 0; sc.offset.y = 0; }
    if (sc.offset.x + sc.extent.width > pass.w) sc.extent.width = sc.offset.x < (int32_t)pass.w ? pass.w - sc.offset.x : 0;
    if (sc.offset.y + sc.extent.height > pass.h) sc.extent.height = sc.offset.y < (int32_t)pass.h ? pass.h - sc.offset.y : 0;
    vkCmdSetScissor(c, 0, 1, &sc);
    vkCmdSetBlendConstants(c, d->blend_const);
    vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, d->stencil_ref);
    for (i = 0; i < 16; i++)
        if (d->vb[i]) vkCmdBindVertexBuffers(c, i, 1, &d->vb[i], &d->vb_off[i]);
    st.draws++;
    return 1;
}

int vkr_draw(VkrDraw *d, uint32_t n, uint32_t first)
{
    if (!n || !prepare(d)) return 0;
    vkCmdDraw(vkr_cmd(), n, 1, first, 0);
    return 1;
}

int vkr_draw_indexed(VkrDraw *d, uint32_t n, uint32_t first, int32_t base)
{
    if (!n || !d->ib || !prepare(d)) return 0;
    vkCmdBindIndexBuffer(vkr_cmd(), d->ib, d->ib_off, d->ib_type);
    vkCmdDrawIndexed(vkr_cmd(), n, 1, first, base, 0);
    return 1;
}

typedef struct CPipe { struct CPipe *next; uint64_t id; VkPipeline pipe; Layout *l; } CPipe;
static CPipe *s_cpipes;

int vkr_dispatch(VkrShader *cs, VkrDraw *res, VkImageView storage[8], VkBuffer storage_buf[8], uint32_t x, uint32_t y,
                 uint32_t z)
{
    CPipe *cp;
    VkCommandBuffer c;
    if (!cs) return 0;
    for (cp = s_cpipes; cp; cp = cp->next) if (cp->id == cs->id) break;
    if (!cp) {
        VkrShader *sh[3] = { cs, NULL, NULL };
        VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cp = (CPipe *)calloc(1, sizeof *cp);
        if (!cp) return 0;
        cp->id = cs->id;
        cp->l = get_layout(sh, VK_SHADER_STAGE_COMPUTE_BIT);
        if (!cp->l) { free(cp); return 0; }
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = cs->mod;
        ci.stage.pName = "main";
        ci.layout = cp->l->layout;
        if (vkCreateComputePipelines(vkr.dev, g.pcache, 1, &ci, NULL, &cp->pipe) != VK_SUCCESS) cp->pipe = VK_NULL_HANDLE;
        cp->next = s_cpipes;
        s_cpipes = cp;
    }
    if (!cp->pipe) return 0;
    c = outside();
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, cp->pipe);
    push_descriptors(VK_PIPELINE_BIND_POINT_COMPUTE, cp->l, res, storage, storage_buf);
    vkCmdDispatch(c, x, y, z);
    return 1;
}

/* ======================================================================== */
/* samplers                                                                 */
/* ======================================================================== */
typedef struct Samp { struct Samp *next; VkSamplerCreateInfo ci; VkSampler s; } Samp;
static Samp *s_samps[256];

VkSampler vkr_sampler(const VkSamplerCreateInfo *in)
{
    VkSamplerCreateInfo ci = *in;
    uint32_t h;
    Samp *s;
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.pNext = NULL;
    if (!vkr.has_aniso) ci.anisotropyEnable = VK_FALSE;
    if (ci.maxAnisotropy > vkr.props.limits.maxSamplerAnisotropy) ci.maxAnisotropy = vkr.props.limits.maxSamplerAnisotropy;
    h = key_hash(&ci, sizeof ci) & 255;
    for (s = s_samps[h]; s; s = s->next) if (!memcmp(&s->ci, &ci, sizeof ci)) return s->s;
    s = (Samp *)calloc(1, sizeof *s);
    if (!s) return g.dummy_sampler;
    s->ci = ci;
    pthread_mutex_lock(&g.lock);
    if (vkCreateSampler(vkr.dev, &ci, NULL, &s->s) != VK_SUCCESS) { pthread_mutex_unlock(&g.lock); free(s); return g.dummy_sampler; }
    pthread_mutex_unlock(&g.lock);
    s->next = s_samps[h];
    s_samps[h] = s;
    return s->s;
}

/* ======================================================================== */
/* occlusion queries                                                        */
/* ======================================================================== */
#define QSLOTS 8192
struct VkrQuery {
    int active, open, nseg;
    uint32_t seg[64];       /* pool slots it ran in: one per pass it spanned */
    uint64_t end_serial;
};
static VkQueryPool s_qpool;
static uint32_t s_qfree[QSLOTS], s_nqfree;
static VkrQuery *s_active[64];
static int s_nactive;
static uint32_t s_reset[QSLOTS], s_nreset;     /* slots to reset in the next batch, before use */

static void seg_begin(VkrQuery *q)
{
    if (q->open || !s_nqfree || q->nseg >= 64) return;
    q->seg[q->nseg] = s_qfree[--s_nqfree];
    vkCmdBeginQuery(vkr_cmd(), s_qpool, q->seg[q->nseg], 0);
    q->nseg++;
    q->open = 1;
}
static void seg_end(VkrQuery *q)
{
    if (!q->open) return;
    vkCmdEndQuery(vkr_cmd(), s_qpool, q->seg[q->nseg - 1]);
    q->open = 0;
}
static void query_suspend(void) { int i; for (i = 0; i < s_nactive; i++) seg_end(s_active[i]); }
static void query_resume(void) { int i; for (i = 0; i < s_nactive; i++) seg_begin(s_active[i]); }
static void query_batch_end(void) {}
static void release_segments(VkrQuery *q)
{
    int i;
    for (i = 0; i < q->nseg; i++) {
        vkResetQueryPool(vkr.dev, s_qpool, q->seg[i], 1);      /* host reset: the batch that used it is done */
        s_qfree[s_nqfree++] = q->seg[i];
    }
    q->nseg = 0;
}

VkrQuery *vkr_query_create(void)
{
    VkrQuery *q = (VkrQuery *)calloc(1, sizeof *q);
    if (!s_qpool) {
        VkQueryPoolCreateInfo ci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        uint32_t i;
        ci.queryType = VK_QUERY_TYPE_OCCLUSION;
        ci.queryCount = QSLOTS;
        vkCreateQueryPool(vkr.dev, &ci, NULL, &s_qpool);
        vkResetQueryPool(vkr.dev, s_qpool, 0, QSLOTS);
        for (i = 0; i < QSLOTS; i++) s_qfree[i] = QSLOTS - 1 - i;
        s_nqfree = QSLOTS;
    }
    (void)s_reset; (void)s_nreset;
    return q;
}

void vkr_query_release(VkrQuery *q)
{
    int i;
    if (!q) return;
    for (i = 0; i < s_nactive; i++) if (s_active[i] == q) { seg_end(q); s_active[i] = s_active[--s_nactive]; break; }
    if (q->nseg) { vkr_wait(q->end_serial > q->seg[0] ? q->end_serial : g.serial); release_segments(q); }
    free(q);
}

void vkr_query_begin(VkrQuery *q)
{
    if (q->active) return;
    if (q->nseg) { vkr_wait(q->end_serial); release_segments(q); }
    q->active = 1;
    if (s_nactive < 64) s_active[s_nactive++] = q;
    if (pass.active) seg_begin(q);
}

void vkr_query_end(VkrQuery *q)
{
    int i;
    q->end_serial = g.serial;
    g.recorded = 1;
    if (!q->active) return;
    seg_end(q);
    q->active = 0;
    for (i = 0; i < s_nactive; i++) if (s_active[i] == q) { s_active[i] = s_active[--s_nactive]; break; }
}

int vkr_query_result(VkrQuery *q, uint64_t *samples, int dont_flush)
{
    uint64_t sum = 0, v;
    int i;
    if (!vkr_done(q->end_serial)) {
        if (q->end_serial >= g.serial) {
            if (dont_flush) return 0;
            vkr_submit();
        }
        if (!vkr_done(q->end_serial)) return 0;
    }
    for (i = 0; i < q->nseg; i++) {
        v = 0;
        vkGetQueryPoolResults(vkr.dev, s_qpool, q->seg[i], 1, sizeof v, &v, sizeof v,
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        sum += v;
    }
    release_segments(q);
    if (samples) *samples = sum;
    return 1;
}

uint64_t vkr_event(void) { g.recorded = 1; return g.serial; }

/* ======================================================================== */
/* device                                                                   */
/* ======================================================================== */
static int s_want_window;
void vkr_want_window(void) { s_want_window = 1; }

const char *vkr_device_name(void) { return vkr.dev ? vkr.props.deviceName : "Vulkan"; }

static int create_dummies(void)
{
    static const uint32_t zero[4] = { 0, 0, 0, 0 };
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkBufferViewCreateInfo bvi = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
    uint32_t i;
    g.dummy_buf = vkr_buffer_create(65536, 0);
    g.dummy_img = vkr_image_create(1, 1, 1, 6, VK_FORMAT_R8G8B8A8_UNORM, VKR_IMG_SAMPLED | VKR_IMG_STORAGE, 1);
    if (!g.dummy_buf || !g.dummy_img) return 0;
    /* the plain 2D view as the default (the cube view is for cube slots) */
    g.dummy_cube = g.dummy_img->view;
    g.dummy_img->view = make_view(g.dummy_img->img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
                                  VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    for (i = 0; i < 6; i++) vkr_image_upload(g.dummy_img, 0, i, 0, 0, 1, 1, zero, 4);
    bvi.buffer = g.dummy_buf->buf;
    bvi.format = VK_FORMAT_R32_UINT;
    bvi.range = VK_WHOLE_SIZE;
    vkCreateBufferView(vkr.dev, &bvi, NULL, &g.dummy_texel);
    vkCreateSampler(vkr.dev, &sci, NULL, &g.dummy_sampler);
    return g.dummy_img->view && g.dummy_sampler;
}

int vkr_init(void)
{
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    uint32_t n, i, best = 0, next = 0, api = VK_API_VERSION_1_1;
    VkPhysicalDevice pd[8];
    VkQueueFamilyProperties qf[16];
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkPhysicalDeviceFeatures have, want;
    VkPhysicalDeviceDynamicRenderingFeaturesKHR dyn = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
    VkPhysicalDeviceHostQueryResetFeatures hqr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES };
    const char *exts[8];
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkPipelineCacheCreateInfo pcci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    PFN_vkEnumerateInstanceVersion env;

    if (vkr.dev) return 1;
    pthread_mutex_init(&g.lock, NULL);
    env = (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
    if (env) env(&api);
    app.pApplicationName = "halo2-recomp";
    app.apiVersion = api >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_1;
    ici.pApplicationInfo = &app;
    if (s_want_window) {
        static const char *iexts[2] = { "VK_KHR_surface",
#ifdef __ANDROID__
                                        "VK_KHR_android_surface"
#else
                                        "VK_KHR_xlib_surface"
#endif
        };
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = iexts;
    }
    if (getenv("VKR_VALIDATE")) {
        static const char *layer = "VK_LAYER_KHRONOS_validation";
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &layer;
    }
    if (vkCreateInstance(&ici, NULL, &vkr.inst) != VK_SUCCESS) {
        if (!s_want_window) { VKR_LOG("no Vulkan instance\n"); return 0; }
        VKR_LOG("no window-system support; running without a window\n");
        s_want_window = 0;
        ici.enabledExtensionCount = 0;
        if (vkCreateInstance(&ici, NULL, &vkr.inst) != VK_SUCCESS) { VKR_LOG("no Vulkan instance\n"); return 0; }
    }
    n = 8;
    vkEnumeratePhysicalDevices(vkr.inst, &n, pd);
    if (!n) { VKR_LOG("no Vulkan device\n"); return 0; }
    for (i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            best = i;
            break;
        }
    }
    vkr.phys = pd[best];
    vkGetPhysicalDeviceProperties(vkr.phys, &vkr.props);
    vkGetPhysicalDeviceMemoryProperties(vkr.phys, &vkr.mem);
    vkGetPhysicalDeviceFeatures(vkr.phys, &have);
    n = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(vkr.phys, &n, qf);
    for (i = 0; i < n; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    vkr.qfam = i;

    memset(&want, 0, sizeof want);
    vkr.has_bc = have.textureCompressionBC && !getenv("VKR_NO_BC");
    /* glslang crashes on SV_ClipDistance as a geometry-shader input: clip distances are a varying for now */
    vkr.has_clip = 0;
    vkr.has_aniso = have.samplerAnisotropy;
    vkr.has_depth_clamp = have.depthClamp;
    vkr.has_geom = have.geometryShader;
    vkr.has_dual_src = have.dualSrcBlend;
    vkr.has_independent_blend = have.independentBlend;
    want.textureCompressionBC = vkr.has_bc;
    want.samplerAnisotropy = vkr.has_aniso;
    want.depthClamp = vkr.has_depth_clamp;
    want.geometryShader = vkr.has_geom;
    want.independentBlend = have.independentBlend;
    want.dualSrcBlend = have.dualSrcBlend;
    want.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;
    want.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics;
    want.fullDrawIndexUint32 = have.fullDrawIndexUint32;
    want.imageCubeArray = have.imageCubeArray;
    want.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
    want.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
    want.occlusionQueryPrecise = have.occlusionQueryPrecise;
    vkd_hlsl_set_clip_emulation(1);
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(vkr.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        vkr.has_d24s8 = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    }
    exts[next++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (s_want_window) exts[next++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    vkr.has_window = s_want_window;
    if (vkr.props.apiVersion < VK_API_VERSION_1_3 || app.apiVersion < VK_API_VERSION_1_3) {
        exts[next++] = VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME;
        exts[next++] = VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME;
        exts[next++] = VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME;
    }
    dyn.dynamicRendering = VK_TRUE;
    hqr.hostQueryReset = VK_TRUE;
    dyn.pNext = &hqr;
    qci.queueFamilyIndex = vkr.qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    dci.pNext = &dyn;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = next;
    dci.ppEnabledExtensionNames = exts;
    dci.pEnabledFeatures = &want;
    if (vkCreateDevice(vkr.phys, &dci, NULL, &vkr.dev) != VK_SUCCESS) { VKR_LOG("cannot create the device\n"); return 0; }
    vkGetDeviceQueue(vkr.dev, vkr.qfam, 0, &vkr.queue);
    g.push_desc = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(vkr.dev, "vkCmdPushDescriptorSetKHR");
    g.begin_rendering = (PFN_vkCmdBeginRenderingKHR)vkGetDeviceProcAddr(vkr.dev, "vkCmdBeginRenderingKHR");
    g.end_rendering = (PFN_vkCmdEndRenderingKHR)vkGetDeviceProcAddr(vkr.dev, "vkCmdEndRenderingKHR");
    if (!g.begin_rendering) {
        g.begin_rendering = (PFN_vkCmdBeginRenderingKHR)vkGetDeviceProcAddr(vkr.dev, "vkCmdBeginRendering");
        g.end_rendering = (PFN_vkCmdEndRenderingKHR)vkGetDeviceProcAddr(vkr.dev, "vkCmdEndRendering");
    }
    if (!g.push_desc || !g.begin_rendering) {
        VKR_LOG("the device lacks push descriptors or dynamic rendering\n");
        vkDestroyDevice(vkr.dev, NULL);
        vkr.dev = VK_NULL_HANDLE;
        return 0;
    }
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = vkr.qfam;
    vkCreateCommandPool(vkr.dev, &pci, NULL, &g.pool);
    cai.commandPool = g.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = RING;
    vkAllocateCommandBuffers(vkr.dev, &cai, g.cmd);
    for (i = 0; i < RING; i++) {
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(vkr.dev, &fci, NULL, &g.fence[i]);
    }
    vkCreatePipelineCache(vkr.dev, &pcci, NULL, &g.pcache);
    g.serial = 1;
    g.completed = 0;
    begin_cmd();
    if (!create_dummies()) { VKR_LOG("cannot create placeholder resources\n"); return 0; }
    VKR_LOG("device %s, Vulkan %u.%u.%u: BC %s, D24S8 %s, geometry shaders %s\n", vkr.props.deviceName,
            VK_VERSION_MAJOR(vkr.props.apiVersion), VK_VERSION_MINOR(vkr.props.apiVersion),
            VK_VERSION_PATCH(vkr.props.apiVersion), vkr.has_bc ? "native" : "decoded on upload",
            vkr.has_d24s8 ? "yes" : "no (D32S8)", vkr.has_geom ? "yes" : "no");
    return 1;
}

void vkr_shutdown(void)
{
    if (!vkr.dev) return;
    vkr_wait_idle();
}

/* ======================================================================== */
/* formats and buffer copies                                                */
/* ======================================================================== */
int vkr_format_supported(VkFormat f, VkFormatFeatureFlags features)
{
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(vkr.phys, f, &fp);
    return (fp.optimalTilingFeatures & features) == features;
}

uint32_t vkr_format_bytes(VkFormat f) { return bc_number(f) ? 0 : format_bytes(f); }

void vkr_buffer_copy(VkrBuffer *dst, VkDeviceSize doff, VkrBuffer *src, VkDeviceSize soff, VkDeviceSize n)
{
    VkBufferCopy bc;
    if (!dst || !src || !n) return;
    bc.srcOffset = soff;
    bc.dstOffset = doff;
    bc.size = n;
    vkCmdCopyBuffer(outside(), src->buf, dst->buf, 1, &bc);
    dst->busy = dst->written = src->busy = g.serial;
}

/* ======================================================================== */
/* counters                                                                 */
/* ======================================================================== */
void vkr_stats_frame(void)
{
    static int on = -1;
    static unsigned frames;
    static double t0;
    if (on < 0) { on = getenv("VKR_STATS") && !strcmp(getenv("VKR_STATS"), "1"); t0 = now_ms(); }
    if (!on || ++frames < 120) return;
    {
        double f = frames, dt = now_ms() - t0;
        fprintf(stderr, "[VKR-STATS] %.1f ms/frame | per frame: draws %.0f passes %.1f submits %.1f waits %.1f (%.1f ms) "
                        "barriers %.1f uploads %.1f (%.0f KB) readbacks %.1f new pipelines %.1f\n",
                dt / f, st.draws / f, st.passes / f, st.submits / f, st.waits / f, st.wait_ms / f, st.barriers / f,
                st.uploads / f, st.upload_bytes / f / 1024.0, st.readbacks / f, st.pipes / f);
    }
    memset(&st, 0, sizeof st);
    frames = 0;
    t0 = now_ms();
}
