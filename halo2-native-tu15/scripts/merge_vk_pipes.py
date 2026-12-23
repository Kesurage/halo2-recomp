#!/usr/bin/env python3
"""Merge the pipeline lists test devices recorded into the one the app ships.

    python scripts/merge_vk_pipes.py android/vk_pipes_pack.bin <device>/vk_pipes.bin [...]

A device keeps its list in data/shader-cache/vk_pipes.bin (src/gpu/vk/vk_core.c, Recipe: a pipeline's state and the
shader cache keys of its shaders; no names, paths or hardware). The first file is read when it exists and written
with everything new from the others. The app builds the list behind the menus on a device's first start, so the
graphics driver does not have to do it in play.
"""
import struct
import sys

MAGIC = b"H2VKPIP1"


def read(path):
    data = open(path, "rb").read()
    if data[:8] != MAGIC:
        sys.exit(f"{path}: not a pipeline list")
    size, count = struct.unpack_from("<II", data, 8)
    if len(data) != 16 + size * count:
        sys.exit(f"{path}: cut short")
    return size, [data[16 + i * size:16 + (i + 1) * size] for i in range(count)]


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    out, merged, size = sys.argv[1], {}, None
    for path in sys.argv[1:]:
        try:
            s, entries = read(path)
        except FileNotFoundError:
            if path == out:
                continue
            raise
        if size not in (None, s):
            sys.exit(f"{path}: entries of {s} bytes, the others have {size}")
        size, before = s, len(merged)
        merged.update(dict.fromkeys(entries))
        print(f"{path}: {len(entries)} pipelines, {len(merged) - before} new")
    with open(out, "wb") as f:
        f.write(MAGIC + struct.pack("<II", size, len(merged)) + b"".join(merged))
    print(f"{out}: {len(merged)} pipelines")


if __name__ == "__main__":
    main()
