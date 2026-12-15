"""Converts combiner shader key lists between the Windows (D3D11) renderer and the Vulkan one (Linux, Steam Deck,
Android), and measures how well a list covers the keys a device really used.

    python -I scripts/convert_shader_keys.py to-vulkan <windows shader_keys.bin> [...] -o <out.bin> [--merge <vk list>...]
    python -I scripts/convert_shader_keys.py to-windows <vulkan keys.bin> [...] -o <out.bin> [--merge <win list>...]
    python -I scripts/convert_shader_keys.py cover <recorded keys.bin> <list.bin> [...]
    python -I scripts/convert_shader_keys.py prune <list.bin> <reports...> -o <out.bin> [--keep <list.bin>...]

The lists are the game's keys.bin format: "H2RCKEY1", uint32 key size (188), uint32 0, then GpuRcKey records
(src/gpu/rc_hlsl.h). Both renderers fill the key the same way except its `wbuffer` word (offset 176):

  Windows (d3d11_backend.c)    bit 0: a w-buffered draw (vertex program, Z_PERSPECTIVE_ENABLE).
  Vulkan (vk/port/part4.c)     bit 16: reversed depth (VKR_RZ, on wherever the device has D32S8: every desktop GPU
                               and the Steam Deck). With it, a w-buffered draw takes its depth from the vertices
                               (bit 0 cleared), and a z-buffered vertex-program draw that tests or writes depth
                               writes it in the pixel shader (bit 3).
                               Bits 1-2: two-sided lighting in the pixel shader, only on devices without a usable
                               geometry shader (Qualcomm, ARM Mali: ps_only), never on desktop GPUs.

to-vulkan writes the keys a desktop Vulkan GPU makes: a Windows w-buffered key becomes bit 16 alone; any other
becomes bit 16, and bit 16 + bit 3 too (the Windows key does not say whether the draw used depth, so both; the one
never drawn is built once at launch and not used). Keys of Android's phones (bits 1-2) are not made.
to-windows does the reverse: bits 1-3 and 16 dropped; bit 16 alone could have been either kind of draw, so it
gives both 0 and 1.
--merge: keys already in those lists are kept first, and not repeated.

prune corrects a list from what players report: the shader form's responses (the sheet's .csv or its "Publish to
web" CSV link), game logs ([SHADER-KEY] lines) or key lists. A reported key is one a device built in play that its
shipped list lacked. When a desktop report (bit 16, no bits 1-2) matches keys of the list in everything but the
wbuffer word, those keys were the converter's wrong guess for that shader: they are dropped, and the reported key
is added. Never dropped: a key that was itself reported, a key of a --keep list (keys known to be drawn, e.g. one
recorded in play: a player's keys.bin also holds every shipped key, so give one as --keep, not as a report), and
phone keys (bits 1-2; Android's). Phone reports are added but correct nothing (a phone's key differs from a
desktop's anyway). A guess dropped wrongly costs one build in play, and that device then reports it, which keeps
it from then on.
"""
import struct
import sys
from pathlib import Path

MAGIC = b'H2RCKEY1'
KEY_SIZE = 188
WBUF = 176
RZ, PSDEPTH, WBUF_ON, TWOSIDE = 0x10000, 0x8, 0x1, 0x6


def read(path):
    b = Path(path).read_bytes()
    if b[:8] != MAGIC:
        sys.exit(f'{path}: not a key list')
    size = struct.unpack_from('<I', b, 8)[0]
    if size != KEY_SIZE:
        sys.exit(f'{path}: keys of {size} bytes, not {KEY_SIZE}')
    body = b[16:]
    return [body[i:i + KEY_SIZE] for i in range(0, len(body) - KEY_SIZE + 1, KEY_SIZE)]


def write(path, keys):
    out = bytearray(MAGIC + struct.pack('<II', KEY_SIZE, 0))
    for k in keys:
        out += k
    Path(path).write_bytes(bytes(out))


def wbuf(k):
    return struct.unpack_from('<I', k, WBUF)[0]


def with_wbuf(k, v):
    b = bytearray(k)
    struct.pack_into('<I', b, WBUF, v)
    return bytes(b)


def to_vulkan(k):
    w = wbuf(k)
    if w & ~WBUF_ON:
        return []                               # not a Windows key
    if w & WBUF_ON:
        return [with_wbuf(k, RZ)]
    return [with_wbuf(k, RZ), with_wbuf(k, RZ | PSDEPTH)]


def to_windows(k):
    w = wbuf(k)
    if not w & RZ:
        return [with_wbuf(k, w & WBUF_ON)]      # a device without reversed depth: the Windows key already
    if w & PSDEPTH:
        return [with_wbuf(k, 0)]
    return [with_wbuf(k, 0), with_wbuf(k, WBUF_ON)]


def unique(keys):
    seen, out = set(), []
    for k in keys:
        if k not in seen:
            seen.add(k)
            out.append(k)
    return out


def convert(args, fn):
    if '-o' not in args:
        sys.exit(__doc__)
    i = args.index('-o')
    out = args[i + 1]
    rest = args[:i] + args[i + 2:]
    merge = []
    if '--merge' in rest:
        j = rest.index('--merge')
        merge, rest = rest[j + 1:], rest[:j]
    kept = unique([k for m in merge for k in read(m)])
    src = [k for p in rest for k in read(p)]
    made = unique([c for k in src for c in fn(k)])
    have = set(kept)
    new = [k for k in made if k not in have]
    write(out, kept + new)
    print(f'{len(src)} keys in, {len(made)} converted, {len(kept)} kept from --merge, {len(new)} added: '
          f'{len(kept) + len(new)} in {out}')


def cover(args):
    rec = unique(read(args[0]))
    lists = [set(read(p)) for p in args[1:]]
    allk = set().union(*lists) if lists else set()
    for p, s in zip(args[1:], lists):
        n = sum(1 for k in rec if k in s)
        print(f'{p}: {n} of {len(rec)} recorded keys ({100.0 * n / max(1, len(rec)):.1f}%)')
    n = sum(1 for k in rec if k in allk)
    print(f'all lists together: {n} of {len(rec)} ({100.0 * n / max(1, len(rec)):.1f}%)')
    kinds = {}
    for k in rec:
        w = wbuf(k)
        kinds.setdefault(w, [0, 0])
        kinds[w][0] += 1
        kinds[w][1] += k in allk
    for w, (t, c) in sorted(kinds.items()):
        print(f'  wbuffer 0x{w:05x}: {c} of {t} covered')


def report_keys(path):
    """The keys of a report: a key list, or text with "H2K1 <base64>" keys (form responses, logs), or a link."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from android_shaders import text_keys
    if path.startswith('https://'):
        import urllib.request
        with urllib.request.urlopen(path, timeout=60) as r:
            return text_keys(r.read().decode('utf-8', 'replace'), path[:77])
    if Path(path).read_bytes()[:8] == MAGIC:
        return read(path)
    return text_keys(Path(path).read_text(encoding='utf-8', errors='replace'), path)


def prune(args):
    if '-o' not in args:
        sys.exit(__doc__)
    i = args.index('-o')
    out = args[i + 1]
    rest = args[:i] + args[i + 2:]
    keep_paths = []
    if '--keep' in rest:
        j = rest.index('--keep')
        keep_paths, rest = rest[j + 1:], rest[:j]
    if len(rest) < 2:
        sys.exit(__doc__)
    lst = unique(read(rest[0]))
    reports = unique([k for p in rest[1:] for k in report_keys(p) if wbuf(k) & RZ])
    protected = set(reports)
    for p in keep_paths:
        protected.update(read(p))
    have = set(lst)

    def rest_of(k):
        return k[:WBUF] + k[WBUF + 4:]

    by_rest = {}
    for k in lst:
        by_rest.setdefault(rest_of(k), []).append(k)
    drop, moves = set(), {}
    new = [k for k in reports if k not in have]
    for r in new:
        if wbuf(r) & TWOSIDE:
            continue                            # a phone's key: corrects no desktop guess
        for g in by_rest.get(rest_of(r), []):
            if g in protected or g in drop or wbuf(g) & TWOSIDE:
                continue
            drop.add(g)
            t = f'0x{wbuf(g):05x} -> 0x{wbuf(r):05x}'
            moves[t] = moves.get(t, 0) + 1
    kept = [k for k in lst if k not in drop]
    write(out, kept + new)
    phone = sum(1 for k in new if wbuf(k) & TWOSIDE)
    print(f'{len(lst)} keys in {rest[0]}; {len(reports)} reported, {len(new)} new ({phone} phone keys)')
    print(f'{len(drop)} wrong guesses dropped, {len(new)} added: {len(kept) + len(new)} in {out}')
    for t, n in sorted(moves.items()):
        print(f'  wbuffer {t}: {n}')


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == 'to-vulkan':
        convert(args, to_vulkan)
    elif cmd == 'to-windows':
        convert(args, to_windows)
    elif cmd == 'cover':
        cover(args)
    elif cmd == 'prune':
        prune(args)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
