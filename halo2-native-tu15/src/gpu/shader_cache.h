/* Persistent combiner pixel-shader bytecode cache; see shader_cache.c. */
#ifndef GPU_SHADER_CACHE_H
#define GPU_SHADER_CACHE_H

#include <stddef.h>

int gpu_pscache_init(void);
int gpu_pscache_enabled(void);
int gpu_pscache_load(const char *source, size_t length, const char *name, const char *entry,
                     const char *target, unsigned flags, void **bytes, size_t *size);
void gpu_pscache_store(const char *source, size_t length, const char *name, const char *entry,
                       const char *target, unsigned flags, const void *bytes, size_t size);
/* The key of the entry this thread loaded or stored last (1 when there is one), and loading by it: the Vulkan
 * renderer's pipeline list (vk/vk_core.c) names its shaders by these keys. */
int gpu_pscache_last_key(unsigned char key[32]);
int gpu_pscache_load_key(const unsigned char key[32], void **bytes, size_t *size);
/* The cache folder (NULL when off), and whether an entry exists without reading it. */
const wchar_t *gpu_pscache_directory(void);
/* Writes a shipped pack's entries the folder lacks (shader_cache.c). */
int gpu_pscache_import_pack(const wchar_t *pack_path);
int gpu_pscache_has(const char *source, size_t length, const char *name, const char *entry,
                    const char *target, unsigned flags);

#endif
