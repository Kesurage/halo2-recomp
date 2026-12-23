# Android troubleshooting: crash on start, flicker, black screen

For 64-bit Android with Vulkan (Android 11+, arm64). Tested devices include the onn
tablet (Mediatek Helio G99, Mali-G57 MC2) -- the same GPU class as the Helio G100.

## The renderer's own needs

The game needs **Vulkan 1.1** (or newer -- 1.2 and 1.3 are used where the driver has
them). Everything above 1.1 is optional: no dynamic rendering means classic render
passes, no push descriptors means descriptor sets from pools, no BC texture block
compression means textures are decoded on upload. Mali-G57 MC2 (Vulkan 1.1) is inside
those bounds: the renderer takes its fallback paths, which the author tests on that
GPU.

## Crash on start

1. **Qualcomm Adreno, driver V@676.x** (8 Gen 2/3 handhelds; upstream issue #59):
   the driver writes into freed memory in `vkCmdPushDescriptorSetKHR`. This fork turns
   the pool path on by itself for those drivers. On the unfixed upstream release, put
   this line in `<install>/env.txt` (Beside the game files: see below):

   ```
   VKR_NO_PUSH_DESC=1
   ```

2. **Out of storage** (the game files are about 4.7 GB, the map cache more): check
   free space before the first setup.

3. **A crash that keeps happening**: the log is at `<install>/data/logs` and the
   earliest lines at `<install>/app_start.log`; the settings menu (Back, or Back +
   Start on a controller) can reset the graphics settings.

## Flickering screen

- **Ground and ramp flicker** at the foot of rocks (upstream issue #32, fixed in
  1.2.3): update to 1.2.3 or newer.
- **Water edge flicker** on Delta Halo (issue #49, fixed after 1.2.4): update to
  1.2.5 or newer -- or build this fork's HEAD, which holds those fixes.
- Still flickering after that: `<install>/env.txt` with

  ```
  VKR_RENDERPASS=1
  ```

  forces the classic render-pass path (the Vulkan 1.1 fallback) -- it has cured
  flicker on some drivers that advertised dynamic rendering anyway.

## Black screen

- **Sound but no picture:** the same `VKR_RENDERPASS=1` line in `env.txt` is the
  first thing to try; then a device restart (the driver's state, not the app's).
- **A black screen with the touch controls showing:** the frame is being drawn but
  the swapchain is not; a shorter swapchain (the game's own 480p scaled by the
  display hardware) has both cured it and made the frame faster on the G99/G100
  class. In the app's settings set **RESOLUTION** down from Match display, or put in
  `env.txt`:

  ```
  VKR_SC_HEIGHT=720
  ```

- **First-run setup shows nothing:** that is the SetupActivity importing the disc;
  its progress is in the notification shade. A stopped import resumes; a wrong disc
  (not Halo 2, or a scratched dump) says so at once.

`env.txt` lives in the install folder (`/sdcard/Android/data/<package>/files/` by
default, the app's internal folder when the game files were pushed with run-as, the
card's own folder for a removable card): one `NAME=value` a line, `#` starts a
comment. It is read at every start, and every line it set is printed to the early
log. The full list of the developer's own test switches is in the sources
(`halo2-native-tu15/src/gpu/vk/vk_core.c`); the ones above are the ones a player
should ever need.

## Where to find things

| What | Where |
| --- | --- |
| Early log | `<install>/app_start.log` |
| Full log | `<install>/data/logs` |
| Settings menu | Back, or Back + Start on a controller |
| env.txt | `<install>/env.txt` |
