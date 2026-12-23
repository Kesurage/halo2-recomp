#!/usr/bin/env python3
"""Make android/shader_vs_pack.bin: the ready-made shaders (vertex and pixel) of the shipped pipeline list.

    python scripts/pack_vk_shaders.py <shader-cache folder> [...]

Takes the shaders android/vk_pipes_pack.bin names out of the given data/shader-cache folders (any device or the
Linux game: the same source makes the same entry). Pixel shaders are mostly
built from shader_keys.bin at the first start too; here they cover what that list lacks. Everything else is left out, so entries of older shaders do not pile
up: when src/gpu/vsh_hlsl.c or rc_hlsl.c changes, every entry's name changes too, and a pack from before is of no use. RECORD AGAIN
THEN (and before each release run this: it says how many of the list's shaders are missing).
"""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PIPES = ROOT / "android" / "vk_pipes_pack.bin"
OUT = ROOT / "android" / "shader_vs_pack.bin"


def main():
    folders = [Path(p) for p in sys.argv[1:]]
    if not folders:
        sys.exit(__doc__)
    data = PIPES.read_bytes()
    if data[:8] != b"H2VKPIP1":
        sys.exit(f"{PIPES}: not a pipeline list")
    size, count = struct.unpack_from("<II", data, 8)
    recipes = [data[16 + i * size:16 + (i + 1) * size] for i in range(count)]
    want = sorted({r[s * 32:s * 32 + 32].hex() for r in recipes for s in range(3) if r[96 + s]})
    entries, missing = [], []
    for key in want:
        for d in folders:
            f = d / f"ps_{key}.bin"
            if f.exists():
                b = f.read_bytes()
                if len(b) > 76 and b[8:40].hex() == key and struct.unpack_from("<I", b, 72)[0] == len(b) - 76:
                    entries.append(b)
                    break
        else:
            missing.append(key)
    with open(OUT, "wb") as f:
        f.write(b"H2SCPK1\0" + struct.pack("<I", len(entries)))
        for b in entries:
            f.write(struct.pack("<I", len(b)) + b)
    print(f"{OUT.name}: {len(entries)} shaders of {len(want)} the list needs, {OUT.stat().st_size / 1e6:.1f} MB")
    if missing:
        gone = set(missing)
        bad = sum(any(r[96 + s] and r[s * 32:s * 32 + 32].hex() in gone for s in range(3)) for r in recipes)
        print(f"{len(missing)} not found ({bad} of {count} pipelines cannot be prepared)")


if __name__ == "__main__":
    main()
