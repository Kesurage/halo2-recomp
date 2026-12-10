/* BC (DXT) decoding to RGBA8, for devices that cannot sample BC textures (Mali). */
#ifndef VKD_BC_H
#define VKD_BC_H
#include <stdint.h>

/* Decodes a w x h image of format BC<bc> (rows of 4x4 blocks, `pitch` bytes apart) into RGBA8 rows
 * `out_pitch` bytes apart, padded to whole blocks. */
void vkd_bc_decode(int bc, const uint8_t *src, uint32_t pitch, uint32_t w, uint32_t h, uint8_t *out,
                   uint32_t out_pitch);

#endif
