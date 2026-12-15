"""Builds the Android APK's shader files from shader caches recorded in play on Android devices.

    python -I scripts/android_shaders.py <shader-cache folder, log, .csv or https link> [...]

A folder is a copy of a device's files/data/shader-cache, e.g.
    adb exec-out run-as org.halo2recomp.game tar cf - -C files/data shader-cache > cache.tar
Anything else is read as text for its "H2K1 <base64>" keys:
  - a game log (its [SHADER-KEY] lines: the keys the device has that the APK's list lacks), e.g. one sent with a report;
  - the shader form's responses (ShaderShare.java posts them): its sheet downloaded as .csv, or the sheet's
    "Publish to web" CSV link. A response starts with "H2SHKEY1 <key size>"; keys of another size are skipped.
Text sources add pixel shader keys only (vertex shaders come from cache folders).

Writes, beside android/app (picked up by android/app/build_apk.sh):
  android/shader_keys_android.bin  the combiner pixel shaders the device used (its keys.bin, only keys made with
                                   the reversed depth, wbuffer bit 0x10000), built in the background at launch
  android/shader_vs_pack.bin       the compiled vertex shaders from the cache folder (entries whose blob is a
                                   vertex stage), written into the cache at launch (gpu_pscache_import_pack)
Both files grow: what they already hold is kept, and keys/entries already present are not added twice.
"""
import base64
import re
import struct
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEYS_OUT = ROOT / 'android' / 'shader_keys_android.bin'
PACK_OUT = ROOT / 'android' / 'shader_vs_pack.bin'
KEY_SIZE = 188              # GpuRcKey
WBUF_OFFSET = 176           # GpuRcKey.wbuffer
RZ_BIT = 0x10000
PACK_MAGIC = b'H2SCPK1\0'
CACHE_HEADER = 76           # CacheHeader (shader_cache.c): magic[8], key[32], checksum[32], uint32 size
BLOB_MAGIC = 0x31444B56     # "VKD1" (vk_shader.h)
STAGE_VS = 0


def read_keys(path):
    b = path.read_bytes()
    if len(b) < 16 or struct.unpack_from('<I', b, 8)[0] != KEY_SIZE:
        raise SystemExit(f'{path}: not a key list with {KEY_SIZE}-byte keys')
    return b[:16], [b[i:i + KEY_SIZE] for i in range(16, len(b) - KEY_SIZE + 1, KEY_SIZE)]


def read_pack(path):
    b = path.read_bytes()
    if b[:8] != PACK_MAGIC:
        raise SystemExit(f'{path}: not a shader pack')
    n, = struct.unpack_from('<I', b, 8)
    out, o = [], 12
    for _ in range(n):
        size, = struct.unpack_from('<I', b, o)
        out.append(b[o + 4:o + 4 + size])
        o += 4 + size
    return out


def is_vertex_entry(b):
    if len(b) < CACHE_HEADER + 8 or struct.unpack_from('<I', b, 72)[0] != len(b) - CACHE_HEADER:
        return False
    magic, stage = struct.unpack_from('<II', b, CACHE_HEADER)
    return magic == BLOB_MAGIC and stage == STAGE_VS


TOKEN = re.compile(r'H2SHKEY1 (\d+)|H2K1 ([A-Za-z0-9+/]+=*)')


def text_keys(text, name):
    """The keys in a log's [SHADER-KEY] lines or the form's responses; a response's keys count only after a layout
    line of this key size (a log's keys come from the build that wrote it)."""
    out, ok, skipped, bad = [], True, 0, 0
    for m in TOKEN.finditer(text):
        if m.group(1):
            ok = int(m.group(1)) == KEY_SIZE
            continue
        try:
            k = base64.b64decode(m.group(2), validate=True)
        except Exception:
            k = b''
        if not ok:
            skipped += 1
        elif len(k) != KEY_SIZE:
            bad += 1
        else:
            out.append(k)
    note = (f', {skipped} of another key layout skipped' if skipped else '') + (f', {bad} damaged' if bad else '')
    print(f'{name}: {len(out)} keys{note}')
    return out


def main():
    folders = [a for a in sys.argv[1:]]
    if not folders:
        raise SystemExit(__doc__)
    header, keys = (read_keys(KEYS_OUT) if KEYS_OUT.exists() else (None, []))
    seen = set(keys)
    entries = read_pack(PACK_OUT) if PACK_OUT.exists() else []
    seen_entries = {e[8:40] for e in entries}
    k0, e0 = len(keys), len(entries)
    for a in folders:
        if a.startswith('https://') or not Path(a).is_dir():
            if a.startswith('https://'):
                with urllib.request.urlopen(a, timeout=60) as r:
                    text = r.read().decode('utf-8', 'replace')
            else:
                text = Path(a).read_text(encoding='utf-8', errors='replace')
            for k in text_keys(text, a if len(a) < 80 else a[:77] + '...'):
                if struct.unpack_from('<I', k, WBUF_OFFSET)[0] & RZ_BIT and k not in seen:
                    seen.add(k)
                    keys.append(k)
            continue
        d = Path(a)
        kb = d / 'keys.bin'
        if kb.exists():
            h, ks = read_keys(kb)
            header = header or h
            for k in ks:
                if struct.unpack_from('<I', k, WBUF_OFFSET)[0] & RZ_BIT and k not in seen:
                    seen.add(k)
                    keys.append(k)
        for f in sorted(d.glob('ps_*.bin')):
            b = f.read_bytes()
            if is_vertex_entry(b) and b[8:40] not in seen_entries:
                seen_entries.add(b[8:40])
                entries.append(b)
    if not header and len(keys) > k0:
        raise SystemExit(f'{KEYS_OUT}: missing; run once with a shader-cache folder first (it gives the list header)')
    if header:
        KEYS_OUT.write_bytes(header + b''.join(keys))
    PACK_OUT.write_bytes(PACK_MAGIC + struct.pack('<I', len(entries)) +
                         b''.join(struct.pack('<I', len(e)) + e for e in entries))
    print(f'{KEYS_OUT.name}: {len(keys)} pixel shader keys ({len(keys) - k0} new)')
    print(f'{PACK_OUT.name}: {len(entries)} vertex shaders ({len(entries) - e0} new), '
          f'{PACK_OUT.stat().st_size / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
