# Direct Vulkan renderer: port of d3d11_backend.c (android branch, local only)

User decision 2026-12-10: no D3D11 translation layer; port the PC renderer to call Vulkan directly,
keeping all of its logic and fixes. Android only: the PC stays on D3D11 (user, 2026-12-10).

## Files
- `vk_core.h/.c`  the Vulkan base: device, memory, command buffers + serials, images, buffers,
  transient ring, shader modules (HLSL via glslang, vk_hlsl.cpp), pipeline cache keyed by Vulkan
  state, descriptor push, render passes (dynamic rendering), uploads (BC decode when needed),
  readbacks, occlusion queries. Vulkan-shaped API, no D3D types.
- `vk_backend.c`  d3d11_backend.c ported: same functions and logic, D3D calls replaced by Vulkan.
- helpers: render_scale (blits), texture_decode (GPU decode -> compute), texture_sampler,
  fxaa/smaa (later), tex_pack (later), shader_cache (SPIR-V/pipeline cache instead of DXBC).
- The D3D11 layer (d3d11_vk.c, include/) stays only until vk_backend.c replaces it, then goes.

## Known from the layer experiment
- Frame readback to guest RAM waits ~27 ms/frame for the GPU (lavapipe): make it async.
- Mali-G57: no BC sampling, no clip distances (varying + PS discard), Vulkan 1.3, push descriptors,
  dynamic rendering. glslang crashes on SV_ClipDistance as a GS input.

## Method
- vk_backend.c started as a copy of d3d11_backend.c (D3D includes swapped for vk_core.h + vk_render.h).
- It compiles WITHOUT the D3D shim headers (VKR_NO_D3D hides the D3D prototypes in render_scale.h,
  texture_decode.h, tex_pack.h; no-op on PC). Every compile error is a D3D use still to convert:
  scratchpad vkbe_cc.sh (gcc -fsyntax-only) prints the count and the commonest kinds.
- 2026-12-10 start: 1,123 errors.
- Not in CMake yet: the D3D11-layer build (H2_VULKAN) keeps working until vk_backend.c compiles.

## Status (update as sections land)
- [ ] vk_core
- [ ] globals/types (Surf, Depth, Tex, Vsh hold Vulkan objects)
- [ ] device init, base shaders, state objects (blend/ds/rs/sampler -> pipeline key parts)
- [ ] surfaces, depth, targets, clears
- [ ] textures (upload, alias, glyph cache, stale views)
- [ ] draws: fixed (d3d_draw), xdraw, vsh (get_vsh, vfetch, streams, GS filter)
- [ ] queries, events, gpu work, reports, zpass
- [ ] present + readbacks (async), flip
- [ ] motion blur, HUD paths
- [ ] helpers: render_scale, texture_decode, texture_sampler

## Porting rules (for everyone converting a part of port/partN.c)

Goal: the PC renderer's logic, fixes and comments stay; only the Direct3D 11 / DXGI calls and types
change, to Vulkan through vk_core (vk_core.h: read it first) and the draw-state API at the top of
port/part1.c (`R`, `rs_*`, `RCBuf`, `RBlend/RDepth/RRaster/RLayout`). No D3D-shaped wrapper layer:
call vk_core directly. Keep function names and signatures unless a D3D type forces a change; if you
change a signature that other parts call, say so in your report.

Types already mapped file-wide (by script):
- ID3D11Texture2D* -> VkrImage*; views (SRV/RTV/DSV/UAV) -> VkImageView; samplers -> VkSampler;
  pixel/vertex/geometry/compute shaders -> VkrShader*; queries -> VkrQuery*;
  blend/depth-stencil/rasterizer states -> RBlend*/RDepth*/RRaster*; input layouts -> RLayout*.
- An image's views: `im->view` (sampled, all levels; cube when VKR_IMG_CUBE), `im->target` (colour or
  depth target), `im->depth_view`/`im->stencil_view` (depth images). Other views: vkr_image_subview.
  So `s->srv = s->tex->view`, `s->rtv = s->tex->target`, `d->dsv = d->tex->target` etc.
- Releasing: vkr_image_release (deferred until the GPU is done). Views from the image die with it: just
  NULL the fields. Shaders: vkr_shader_release. RCBuf: rcb_release.

Calls:
- CreateTexture2D -> vkr_image_create(w, h, levels, layers, VkFormat, VKR_IMG_* flags, samples).
  BIND_SHADER_RESOURCE=SAMPLED, RENDER_TARGET=COLOR, DEPTH_STENCIL (depth formats imply it),
  UNORDERED_ACCESS=STORAGE, TEXTURECUBE=CUBE (layers 6). Initial data -> vkr_image_upload.
  BC textures -> vkr_image_create_bc (decodes on upload where the device lacks BC).
- Formats: DXGI_FORMAT_B8G8R8A8_UNORM -> VK_FORMAT_B8G8R8A8_UNORM, R8G8B8A8 -> R8G8B8A8,
  B5G6R5 -> VK_FORMAT_R5G6B5_UNORM_PACK16, D24_UNORM_S8_UINT / R24G8_TYPELESS -> VK_FORMAT_D24_UNORM_S8_UINT
  (vk_core falls back to D32S8 itself), R24_UNORM_X8_TYPELESS view -> im->depth_view,
  X24_TYPELESS_G8_UINT view -> im->stencil_view. NOTE: a Vulkan stencil view returns the stencil in .r
  (D3D: .g) - fix the HLSL that reads it. 16-bit 1555/4444 formats: check vkr_format_supported, else
  expand to B8G8R8A8 on upload.
- Staging textures (USAGE_STAGING + Map READ) -> VkrReadback: vkr_readback_alloc, vkr_readback_image
  (records the copy), vkr_readback_map(rb, dont_wait) (pitch = rb->pitch). D3D's DO_NOT_WAIT ->
  dont_wait=1 (NULL while the GPU is busy). Depth readbacks come back as D24S8 words (depth low 24
  bits, stencil high 8), the same layout the D3D staging copy had.
- Map WRITE_DISCARD/NO_OVERWRITE of dynamic vertex/index buffers -> vkr_ring_alloc(n, align, &buf,
  &off) each time (the old ring logic can go); then rs_vb/rs_ib with buf+off.
- Constant buffers -> RCBuf: rcb_create(size), rcb_map (returns the CPU copy) / rcb_update, bind with
  rs_cb(VKD_STAGE_VS/GS/PS, slot, cb). Map/Unmap pairs on a CB become `p = rcb_map(cb); ...` (no unmap).
- Static GPU buffers (vertex tables etc.) -> VkrBuffer (vkr_buffer_create, vkr_buffer_update); typed
  buffer SRVs -> rs_texel_view(buf, format, off, range) + rs_texel(stage, slot, view).
- UpdateSubresource of a texture -> vkr_image_upload; CopyResource / CopySubresourceRegion of images ->
  vkr_image_copy; ResolveSubresource -> vkr_image_resolve; GenerateMips -> vkr_image_gen_mips.
- OMSetRenderTargets -> rs_targets(color VkrImage*, view or NULL, depth VkrImage*, view or NULL) (the
  colour/depth images, not just views: vk_core tracks what each pass writes).
- ClearRenderTargetView / ClearDepthStencilView of the bound targets -> vkr_clear_targets (folded into
  the pass's load op when it is the first thing drawn: cheap on tiled GPUs); of an unbound image ->
  vkr_image_clear_color / vkr_image_clear_depth.
- VS/GS/PSSetShader -> rs_vs/rs_gs/rs_ps; IASetInputLayout -> rs_layout; topology -> rs_topology
  (VK_PRIMITIVE_TOPOLOGY_*); PSSetShaderResources -> rs_srv(VKD_STAGE_PS, slot, view);
  PSSetSamplers -> rs_sampler; OMSetBlendState -> rs_blend(b, factor); OMSetDepthStencilState ->
  rs_depth(d, stencil_ref); RSSetState -> rs_raster; RSSetViewports -> rs_viewport;
  RSSetScissorRects -> rs_scissor(left, top, right, bottom); Draw -> rs_draw(n, first);
  DrawIndexed -> rs_draw_indexed(n, first, base). Unbinding (NULL) is the same call with NULL.
- Blend/depth/raster/sampler state objects: build the struct (RBlend.a is a
  VkPipelineColorBlendAttachmentState; RDepth has test/write/op(VkCompareOp)/stencil/front/back;
  RRaster cull(VkCullModeFlags)/front_ccw/depth_clip/scissor/bias...) and keep the existing caches.
  Samplers: VkSamplerCreateInfo -> vkr_sampler(&ci) (cached in vk_core).
- Compute: vkr_dispatch(cs, &draw_with_srvs_and_cbs, storage_views[8], storage_buffers[8], x, y, z).
  Bindings follow vk_shader.h (t -> images/texel buffers, u -> storage, b -> uniform).
- Queries: CreateQuery(OCCLUSION) -> vkr_query_create; Begin/End -> vkr_query_begin/end;
  GetData -> vkr_query_result(q, &samples, dont_flush). EVENT queries -> a serial from vkr_event(),
  done when vkr_done(serial). Flush -> vkr_submit.
- Shaders from HLSL at run time: compile() (part1) gives a VkdShaderBlob; shader_from_blob() /
  build_shader() make the VkrShader. HLSL semantics match vertex inputs by name: RLayout elements are
  named "SEMANTIC<index>" (e.g. "TEXCOORD0").
- Device-removed checks, DXGI, adapters, keyed mutexes, RenderDoc, shared handles: delete (Vulkan
  reports device loss itself). Frames to the screen: vk_output.h (vkr_output_frame).
- Stream output / vsh_readback (debug verification only): remove; the backend leaves vsh_readback NULL.
- MSAA, FXAA, SMAA, texture packs: keep the code paths compiling but they may stay off (msaa supported
  = 1 sample only for now).
- Threads: vk_core is single-threaded except vkr_shader_spirv/vkr_sampler (locked). Create images and
  record GPU work only on the render thread (worker threads may compile shaders).
- Leave `(void)` stubs rather than half-guesses where something cannot be ported now, with a
  `/* VK-TODO: ... */` comment, and list them in your report.

Checking: `wsl -u root bash /mnt/c/Recomp/halo2-recomp-android/halo2-native-tu15/src/gpu/vk/port/check.sh N`
prints every part's error count and part N's errors. Done = 0 errors in your part (errors in other parts
are not yours). Edit only your part file.
