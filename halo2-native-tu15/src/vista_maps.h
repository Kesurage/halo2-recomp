/* vista_maps.h: is an Uplift + District package one that version 1.2.4 made?
 *
 * Those maps have two mistakes of the converter (object types out of order: nobody on another machine could join a match
 * on them; District's lightmap palettes 16 bytes off: it stopped a real Xbox). They are not repaired: the game and the
 * server delete the package at their start (h2_content.c), and the player converts their Halo 2 for Windows Vista disc
 * again. Setup, Config.exe and the server's disc setup take such a package as not installed.
 *
 * ContentMeta.xbx holds the SHA-1 of the package's files from 0x2EC: Uplift's (needle.map) comes first. */
#ifndef VISTA_MAPS_H
#define VISTA_MAPS_H
#include <stdio.h>
#include <string.h>

static int vista_maps_old(const char *content_meta)
{
    static const unsigned char old[20] = { 0xf6,0xe9,0x81,0xe7,0x3a,0x3e,0x02,0xa6,0xe1,0x28,
                                           0x64,0xc3,0xfd,0xa6,0xdc,0x76,0x32,0x33,0xd9,0x9c };
    unsigned char b[20];
    FILE *f = fopen(content_meta, "rb");
    int r = f && !fseek(f, 0x2EC, SEEK_SET) && fread(b, 1, 20, f) == 20 && !memcmp(b, old, 20);
    if (f) fclose(f);
    return r;
}
#endif
