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
