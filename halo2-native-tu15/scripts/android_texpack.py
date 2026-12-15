"""android_texpack.py - a smaller copy of the hi-res texture pack for Android.

Android GPUs have no BC textures, so the game decodes the pack to RGBA8 (vk_tex_pack.c) and loads at most 2x the
game's own size (RECOMP_TEX_PACK_MAX_SCALE). The levels above that are never used there, so this copy leaves them
out: every DDS starts at the first mip level within MAX_SCALE x its name's size (the 4x pack becomes 2x, about a
quarter of the size). Files, names, folders and mip_aliases.txt stay the same.

    python scripts/android_texpack.py <pack folder> <output folder> [max scale, default 2]
"""
import os
import re
import shutil
import struct
import sys

NAME = re.compile(r'^([0-9a-fA-F]{16})_(\d+)[xX](\d+)[_.]')
BLOCK8 = {70, 71, 72, 79, 80}           # BC1, BC4 (DXGI)
BLOCK16 = {73, 74, 75, 76, 77, 78, 82, 83, 97, 98, 99}


def level_bytes(kind, w, h):
    if kind == 'raw':
        return w * h * 4
    return ((w + 3) // 4) * ((h + 3) // 4) * (8 if kind == 8 else 16)


def shrink(src, dst, max_scale):
    name = os.path.basename(src)
    m = NAME.match(name)
    data = open(src, 'rb').read()
    if not m or data[:4] != b'DDS ' or len(data) < 128:
        shutil.copyfile(src, dst)
        return 'copied'
    base_w = int(m.group(2))
    h, w = struct.unpack_from('<II', data, 12)
    mips = struct.unpack_from('<I', data, 28)[0] or 1
    pf_flags, fourcc = struct.unpack_from('<II', data, 80)
    caps2 = struct.unpack_from('<I', data, 112)[0]
    off, faces = 128, 1
    if pf_flags & 4 and fourcc == 0x30315844:          # DX10
        fmt, dim, misc, arr = struct.unpack_from('<IIII', data, 128)
        off = 148
        faces = 6 if misc & 4 else 1
        kind = 8 if fmt in BLOCK8 else 16 if fmt in BLOCK16 else 'raw'
    elif pf_flags & 4:
        kind = 8 if fourcc in (0x31545844, 0x31495441, 0x55344342) else 16   # DXT1, ATI1, BC4U
        faces = 6 if caps2 & 0x200 else 1
    else:
        kind = 'raw'
        faces = 6 if caps2 & 0x200 else 1
    full = 1
    t = max(w, h)
    while t > 1:
        t >>= 1
        full += 1
    mips = min(mips, full)
    skip = 0
    while skip + 1 < mips and (w >> skip) > base_w * max_scale:
        skip += 1
    if not skip:
        shutil.copyfile(src, dst)
        return 'kept'
    out = bytearray(data[:off])
    pos = off
    for _ in range(faces):
        lw, lh = w, h
        for lv in range(mips):
            n = level_bytes(kind, lw, lh)
            if lv >= skip:
                out += data[pos:pos + n]
            pos += n
            lw, lh = max(lw // 2, 1), max(lh // 2, 1)
    if pos > len(data):
        shutil.copyfile(src, dst)
        return 'short'
    nw, nh = max(w >> skip, 1), max(h >> skip, 1)
    struct.pack_into('<II', out, 12, nh, nw)
    struct.pack_into('<I', out, 28, mips - skip)
    pitch = nw * 4 if kind == 'raw' else level_bytes(kind, nw, nh)
    struct.pack_into('<I', out, 20, pitch)
    open(dst, 'wb').write(out)
    return 'shrunk'


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    src_root, dst_root = sys.argv[1], sys.argv[2]
    max_scale = int(sys.argv[3]) if len(sys.argv) > 3 else 2
    counts, before, after = {}, 0, 0
    for root, _, files in os.walk(src_root):
        rel = os.path.relpath(root, src_root)
        out_dir = os.path.join(dst_root, rel)
        os.makedirs(out_dir, exist_ok=True)
        for f in files:
            s, d = os.path.join(root, f), os.path.join(out_dir, f)
            if not f.lower().endswith('.dds'):
                shutil.copyfile(s, d)
                continue
            r = shrink(s, d, max_scale)
            counts[r] = counts.get(r, 0) + 1
            before += os.path.getsize(s)
            after += os.path.getsize(d)
    print(counts, '%.0f MB -> %.0f MB' % (before / 1e6, after / 1e6))
    return 0


if __name__ == '__main__':
    sys.exit(main())
