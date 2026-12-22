"""h2_identity.py: the logic of config.exe's XBOX LIVE tab (native/config/identity.c) for the Linux settings app.

A player's own Xbox console identity and Xbox Live (Insignia) account, put into this install. The files are the ones
Windows writes, byte for byte, so an install folder can move between the two:

    data/Identity/eeprom.bin      the console's EEPROM (256 bytes)
    data/Identity/hddinfo.txt     "XboxHDKey: <32 hex digits>"
    data/Identity/eepromkey.bin   the BIOS's EEPROM key (16 bytes): the game checks the identity again with it
    data/Identity/titlekeys.bin   Halo 2's per-title keys (LAN, signature, 16 alternate: 288 bytes)
    data/DiskConfig.bin           the drive's config sectors 8-23 (accounts)

Nothing is saved, and the game sends nothing to Insignia, until the identity is verified against real hardware: the
player's own BIOS and MCPX boot ROM must open the EEPROM's sealed section (only an EEPROM a real console wrote passes
its HMAC check), and the hard-drive key given must be the one sealed inside. This module never opens a network
connection: recover() runs the game, which checks the identity again (linux-server/server_main.c linux_identity,
toolkit console_id.c) before its router lets anything out (nvnet_nat.c).

Nothing secret is printed, logged, or put in an argument or environment variable: the recovery number goes to the
game through a pipe. No window here and no exceptions out of it: each step leaves its answer in a status text, in the
same English words as Windows. Standard library only.
"""
import hashlib
import hmac
import os
import shutil
import stat
import struct
import subprocess
import tempfile
import threading
import time

ACCOUNT_SECTORS = 11            # drive sectors 9-19: machine account, 10, 11 user directory, 12-19 user slots
SECTOR_HDR = 0x0C
REC_SIZE = 0x6C
XO_K1_VA = 0x0057AB4C           # XOnline's K1 and K2 in default.xbe, title update 1.5 (h2_account.c)
XO_K2_VA = 0x0057AB38
MAX_FILE = 64 * 1024 * 1024
RECOVER_SECONDS = 300

T_EEPROM = "Needed: the EEPROM backed up from your console."
T_BIOS = "Needed: your console's BIOS and MCPX boot ROM, to prove the EEPROM is a real console's."
T_DRIVE = "Optional: an account from a drive, or recover one from Insignia."

RECOVER_ERRORS = {
    10: "The game did not receive the gamertag and number.",
    11: "This console could not sign in to Insignia. Check that the console is registered with Insignia and your "
        "internet connection.",
    12: "Insignia did not answer in time. Check your internet connection and try again.",
    13: "Insignia did not accept that gamertag and number. Check both on your insignia.live Web Dashboard (the number "
        "changes if you reveal a new one).",
    14: "The account could not be saved to DiskConfig.bin in the data folder.",
    15: "All eight account slots on this console are in use.",
}
RECOVER_OTHER = "The recovery did not finish. recovery_*.log in the data folder's logs says why."


# ---- crypto ----------------------------------------------------------------------------------------------------------
def _hmac(key, data):
    return hmac.digest(key, data, "sha1")


def _rc4(key, data):
    s = list(range(256))
    j = 0
    n = len(key)
    for i in range(256):
        t = s[i]
        j = (j + t + key[i % n]) & 255
        s[i] = s[j]
        s[j] = t
    out = bytearray(data)
    i = j = 0
    for k in range(len(out)):
        i = (i + 1) & 255
        t = s[i]
        j = (j + t) & 255
        s[i] = s[j]
        s[j] = t
        out[k] ^= s[(s[i] + t) & 255]
    return bytes(out)


# DES (FIPS 46-3) by hand; only a few blocks are ever done, so plain and slow
_IP = [first - 8 * c for first in (58, 60, 62, 64, 57, 59, 61, 63) for c in range(8)]
_FP = [_IP.index(i + 1) + 1 for i in range(64)]
_E = [(4 * r + c - 1) % 32 + 1 for r in range(8) for c in range(6)]
_P = [16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10, 2, 8, 24, 14, 32, 27, 3, 9, 19, 13, 30, 6, 22, 11, 4, 25]
_PC1 = [57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18, 10, 2, 59, 51, 43, 35, 27, 19, 11, 3, 60, 52, 44, 36,
        63, 55, 47, 39, 31, 23, 15, 7, 62, 54, 46, 38, 30, 22, 14, 6, 61, 53, 45, 37, 29, 21, 13, 5, 28, 20, 12, 4]
_PC2 = [14, 17, 11, 24, 1, 5, 3, 28, 15, 6, 21, 10, 23, 19, 12, 4, 26, 8, 16, 7, 27, 20, 13, 2,
        41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32]
_ROT = [1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1]
_S = [
    [14, 4, 13, 1, 2, 15, 11, 8, 3, 10, 6, 12, 5, 9, 0, 7, 0, 15, 7, 4, 14, 2, 13, 1, 10, 6, 12, 11, 9, 5, 3, 8,
     4, 1, 14, 8, 13, 6, 2, 11, 15, 12, 9, 7, 3, 10, 5, 0, 15, 12, 8, 2, 4, 9, 1, 7, 5, 11, 3, 14, 10, 0, 6, 13],
    [15, 1, 8, 14, 6, 11, 3, 4, 9, 7, 2, 13, 12, 0, 5, 10, 3, 13, 4, 7, 15, 2, 8, 14, 12, 0, 1, 10, 6, 9, 11, 5,
     0, 14, 7, 11, 10, 4, 13, 1, 5, 8, 12, 6, 9, 3, 2, 15, 13, 8, 10, 1, 3, 15, 4, 2, 11, 6, 7, 12, 0, 5, 14, 9],
    [10, 0, 9, 14, 6, 3, 15, 5, 1, 13, 12, 7, 11, 4, 2, 8, 13, 7, 0, 9, 3, 4, 6, 10, 2, 8, 5, 14, 12, 11, 15, 1,
     13, 6, 4, 9, 8, 15, 3, 0, 11, 1, 2, 12, 5, 10, 14, 7, 1, 10, 13, 0, 6, 9, 8, 7, 4, 15, 14, 3, 11, 5, 2, 12],
    [7, 13, 14, 3, 0, 6, 9, 10, 1, 2, 8, 5, 11, 12, 4, 15, 13, 8, 11, 5, 6, 15, 0, 3, 4, 7, 2, 12, 1, 10, 14, 9,
     10, 6, 9, 0, 12, 11, 7, 13, 15, 1, 3, 14, 5, 2, 8, 4, 3, 15, 0, 6, 10, 1, 13, 8, 9, 4, 5, 11, 12, 7, 2, 14],
    [2, 12, 4, 1, 7, 10, 11, 6, 8, 5, 3, 15, 13, 0, 14, 9, 14, 11, 2, 12, 4, 7, 13, 1, 5, 0, 15, 10, 3, 9, 8, 6,
     4, 2, 1, 11, 10, 13, 7, 8, 15, 9, 12, 5, 6, 3, 0, 14, 11, 8, 12, 7, 1, 14, 2, 13, 6, 15, 0, 9, 10, 4, 5, 3],
    [12, 1, 10, 15, 9, 2, 6, 8, 0, 13, 3, 4, 14, 7, 5, 11, 10, 15, 4, 2, 7, 12, 9, 5, 6, 1, 13, 14, 0, 11, 3, 8,
     9, 14, 15, 5, 2, 8, 12, 3, 7, 0, 4, 10, 1, 13, 11, 6, 4, 3, 2, 12, 9, 5, 15, 10, 11, 14, 1, 7, 6, 0, 8, 13],
    [4, 11, 2, 14, 15, 0, 8, 13, 3, 12, 9, 7, 5, 10, 6, 1, 13, 0, 11, 7, 4, 9, 1, 10, 14, 3, 5, 12, 2, 15, 8, 6,
     1, 4, 11, 13, 12, 3, 7, 14, 10, 15, 6, 8, 0, 5, 9, 2, 6, 11, 13, 8, 1, 4, 10, 7, 9, 5, 0, 15, 14, 2, 3, 12],
    [13, 2, 8, 4, 6, 15, 11, 1, 10, 9, 3, 14, 5, 0, 12, 7, 1, 15, 13, 8, 10, 3, 7, 4, 12, 5, 6, 11, 0, 14, 9, 2,
     7, 11, 4, 1, 9, 12, 14, 2, 0, 6, 10, 13, 15, 3, 5, 8, 2, 1, 14, 7, 4, 10, 8, 13, 15, 12, 9, 0, 3, 5, 6, 11],
]


def _perm(v, width, table):
    out = 0
    for t in table:
        out = (out << 1) | ((v >> (width - t)) & 1)
    return out


def _subkeys(key8):
    cd = _perm(int.from_bytes(key8, "big"), 64, _PC1)
    c, d = cd >> 28, cd & 0xFFFFFFF
    out = []
    for r in _ROT:
        c = ((c << r) | (c >> (28 - r))) & 0xFFFFFFF
        d = ((d << r) | (d >> (28 - r))) & 0xFFFFFFF
        out.append(_perm((c << 28) | d, 56, _PC2))
    return out


def _des(block, keys):
    x = _perm(block, 64, _IP)
    left, right = x >> 32, x & 0xFFFFFFFF
    for k in keys:
        e = _perm(right, 32, _E) ^ k
        s = 0
        for j in range(8):
            six = (e >> (42 - 6 * j)) & 0x3F
            s = (s << 4) | _S[j][((six & 0x20) >> 4 | six & 1) * 16 + ((six >> 1) & 15)]
        left, right = right, left ^ _perm(s, 32, _P)
    return _perm((right << 32) | left, 64, _FP)


def _des3_cbc_decrypt(key24, iv, data):
    k1, k2, k3 = (_subkeys(key24[i:i + 8]) for i in (0, 8, 16))
    prev = int.from_bytes(iv, "big")
    out = b""
    for i in range(0, len(data), 8):
        c = int.from_bytes(data[i:i + 8], "big")
        p = _des(_des(_des(c, k3[::-1]), k2), k1[::-1]) ^ prev      # decrypt K3, encrypt K2, decrypt K1
        out += p.to_bytes(8, "big")
        prev = c
    return out


# ---- files -----------------------------------------------------------------------------------------------------------
def _rd32(b, at=0):
    return struct.unpack_from("<I", b, at)[0]


def _openable(path):
    """An ordinary file or a disk: a pipe or a device node would hang the window."""
    m = os.stat(path).st_mode
    return stat.S_ISREG(m) or stat.S_ISBLK(m)


def _read_file(path, limit=MAX_FILE):
    """The file's bytes; None when it cannot be read, is empty or is larger than the limit."""
    try:
        if not _openable(path):
            return None
        with open(path, "rb") as f:
            b = f.read(limit + 1)
    except (OSError, ValueError, TypeError):
        return None
    return b if 0 < len(b) <= limit else None


def _write_file(path, data):
    """Whole or not at all, readable by the player only."""
    tmp = None
    try:
        fd, tmp = tempfile.mkstemp(prefix=".h2id-", dir=os.path.dirname(path))      # 0600
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
        return True
    except OSError:
        if tmp:
            try:
                os.unlink(tmp)
            except OSError:
                pass
        return False


def _hex_key(text):
    """32 hex digits, with spaces, ':' and '-' between them allowed: the 16 bytes, else None (identity.c hex_key)."""
    digits, at = "", 0
    while at < len(text) and len(digits) < 32:
        ch = text[at]
        at += 1
        if ch in " :-":
            continue
        if ch not in "0123456789abcdefABCDEF":
            return None
        digits += ch
    if len(digits) != 32 or text[at:].strip(" \r\n"):
        return None
    return bytes.fromhex(digits)


def _ee_sum(b):
    high = low = 0
    for (v,) in struct.iter_unpack("<I", b):
        total = ((high << 32) | low) + v
        high, low = (total >> 32) & 0xFFFFFFFF, total & 0xFFFFFFFF
    return ~(high + low) & 0xFFFFFFFF


def _open_section(ee, key):
    """The hard-drive key sealed in the EEPROM when key (the BIOS's EEPROM key) opens it, else None."""
    sec = _rc4(_hmac(key, ee[:20]), ee[0x14:0x30])
    return sec[8:24] if _hmac(key, sec) == ee[:20] else None


def _search_loader(ee, dec):
    """(EEPROM key, CERT key, hard-drive key) from a decrypted second-stage loader, else None: the EEPROM key is
    whichever 16 bytes of it reproduce the EEPROM's own HMAC, and the CERT key follows it (identity.c)."""
    for p in range(len(dec) - 31):
        hd = _open_section(ee, dec[p:p + 16])
        if hd:
            return dec[p:p + 16], dec[p + 16:p + 32], hd
    return None


def _config_sector_ok(s):
    if _rd32(s) != 0x79132568 or _rd32(s, 0x1FC) != 0xAA550000:
        return False
    total = sum(v for (v,) in struct.iter_unpack("<I", s)) - _rd32(s, 0x1F8)
    low = total & 0xFFFFFFFF
    v = (low + (total >> 32)) & 0xFFFFFFFF
    if v < low:
        v += 1
    return (~v & 0xFFFFFFFF) == _rd32(s, 0x1F8)


def _read_at(f, off, n):
    f.seek(off)
    b = f.read(n)
    if len(b) != n:
        raise EOFError
    return b


def _read_sector(f, lba):
    """One sector of a raw drive image or an xemu .qcow2; EOFError or ValueError when it cannot be read."""
    h = _read_at(f, 0, 48)
    off = lba * 512
    if h[:4] != b"QFI\xfb":
        return _read_at(f, off, 512)
    cbits, = struct.unpack_from(">I", h, 20)
    crypt, l1size, l1off = struct.unpack_from(">IIQ", h, 32)
    if crypt or not 9 <= cbits <= 21:
        raise ValueError
    l2bits = cbits - 3
    l1i, l2i = off >> (cbits + l2bits), (off >> cbits) & ((1 << l2bits) - 1)
    if l1i >= l1size:
        raise ValueError
    l1e = int.from_bytes(_read_at(f, l1off + l1i * 8, 8), "big") & 0x00FFFFFFFFFFFE00
    if not l1e:
        return bytes(512)
    l2e = int.from_bytes(_read_at(f, l1e + l2i * 8, 8), "big")
    if l2e & (1 << 62):                     # a compressed cluster
        raise ValueError
    cl = l2e & 0x00FFFFFFFFFFFE00
    return _read_at(f, cl + (off & ((1 << cbits) - 1)), 512) if cl else bytes(512)


def _xbe_va(x, va):
    """16 bytes at virtual address va of the XBE, or None."""
    sec = (_rd32(x, 0x120) - _rd32(x, 0x104)) & 0xFFFFFFFF
    for i in range(_rd32(x, 0x11C)):
        at = sec + i * 0x38
        if at + 0x38 > len(x):
            break
        v, _, raw, size = struct.unpack_from("<4I", x, at + 4)
        if v <= va and va + 16 <= v + size and raw + (va - v) + 16 <= len(x):
            return x[raw + (va - v):raw + (va - v) + 16]
    return None


class Result:
    """What save() and recover() did: ok, text (Windows' message box) and kind ("info", "warning" or "error": the
    box's icon). True when ok. Never holds anything secret."""

    def __init__(self, ok, text, kind):
        self.ok, self.text, self.kind = ok, text, kind

    def __bool__(self):
        return self.ok

    def __repr__(self):
        return "Result(%r, %r, %r)" % (self.ok, self.text, self.kind)


class Identity:
    """The four steps. After any call read the texts: eeprom_status, bios_status, key_status, drive_status, status;
    eeprom_path and drive_path are for the fields, key_text (secret: a masked field) is the hard-drive key as typed
    or found."""

    def __init__(self, root):
        self.root = os.path.abspath(root)
        self._proc = None                   # recover(): True while it starts, then the game's process
        self._cancel = False
        self._lock = threading.Lock()
        self._reset()

    def __repr__(self):                     # never the keys
        return "<Identity %s>" % ("verified" if self.verified() else "not verified")

    def _reset(self):
        self.eeprom_path = self.drive_path = ""
        self.eeprom_status, self.bios_status, self.drive_status = T_EEPROM, T_BIOS, T_DRIVE
        self.key_status = self.status = self.key_text = ""
        self.gamertags = []                 # set_drive()'s
        self._ee = None                     # the EEPROM, once its checksums are right
        self._eekey = self._hd = None       # the BIOS's EEPROM key that opened it, the hard-drive key sealed inside
        self._titlekeys = None
        self._sectors = None                # drive sectors 9-19, once checked
        self._update()

    def _data(self, *rel):
        return os.path.join(self.root, "data", *rel)

    # ---- state ----
    def _key_state(self):
        """1 the key sealed in this EEPROM, 0 another one, -1 not checked yet (no BIOS), -2 not a key."""
        k = _hex_key(self.key_text)
        if k is None:
            return -2
        if self._hd is None:
            return -1
        return 1 if hmac.compare_digest(k, self._hd) else 0

    def verified(self):
        """Steps 1-3 done: save() and recover() are locked until this is True."""
        return bool(self._ee and self._eekey and self._hd and self._titlekeys) and self._key_state() == 1

    def _update(self):
        if not self.key_text:
            self.key_status = "Needed: your console's hard-drive key (32 hex digits), or let your BIOS fill it in."
        else:
            self.key_status = {
                -2: "Not a hard-drive key: it must be 32 hex digits (0-9, A-F).",
                -1: "Not checked yet: add your console's BIOS and MCPX ROM in step 2.",
                0: "This is NOT the hard-drive key sealed in this EEPROM: it is another console's, or mistyped.",
                1: "OK: verified. It is the hard-drive key sealed in your console's EEPROM.",
            }[self._key_state()]
        if not self.verified():
            self.status = "Locked: nothing is saved or sent until steps 1-3 are verified."
        elif not self.status or self.status.startswith("Locked"):
            self.status = "Verified against your console's hardware. Save, then add your account."

    def text(self, which):
        """A field or status line by name (identity.h id_text): eeprom, eeprom_status, bios_status, key_status, drive,
        drive_status, status."""
        return getattr(self, {"eeprom": "eeprom_path", "drive": "drive_path"}.get(which, which))

    # ---- startup ----
    def load(self):
        """Reads what is saved in data/Identity. A saved eepromkey.bin that opens the EEPROM again is proof enough:
        the BIOS is not needed a second time. Returns verified()."""
        self._reset()
        path = self._data("Identity", "eeprom.bin")
        if not os.path.exists(path):
            return False
        self.set_eeprom(path)
        k = _read_file(self._data("Identity", "eepromkey.bin"), 4096)
        if self._ee and k and len(k) == 16:
            hd = _open_section(self._ee, k)
            if hd:
                self._eekey, self._hd = k, hd
                t = _read_file(self._data("Identity", "titlekeys.bin"), 4096)
                self._titlekeys = t if t and len(t) == 288 else None
                self.bios_status = ("OK: verified earlier against your console's BIOS (eepromkey.bin)."
                                    if self._titlekeys else
                                    "Verified earlier, but titlekeys.bin is missing: add your BIOS again.")
        self._update()
        info = self._data("Identity", "hddinfo.txt")
        if os.path.exists(info):
            self.key_from_file(info)
        return self.verified()

    # ---- 1. the EEPROM ----
    def set_eeprom(self, path):
        """The console's EEPROM backup. True when it is one (not verified yet: that takes the BIOS)."""
        self.eeprom_path = os.fspath(path)
        self._ee = self._eekey = self._hd = self._titlekeys = None      # a new EEPROM needs the BIOS check again
        self.bios_status = T_BIOS
        b = b""
        try:
            if _openable(path):
                with open(path, "rb") as f:
                    b = f.read(256)
        except (OSError, ValueError):
            pass
        if len(b) != 256:
            self.eeprom_status = "Not an Xbox EEPROM (it must be a 256-byte eeprom.bin)."
        elif _ee_sum(b[0x34:0x60]) != _rd32(b, 0x30) or _ee_sum(b[0x64:0xC0]) != _rd32(b, 0x60):
            self.eeprom_status = "This EEPROM's checksums are wrong: it is damaged or not an Xbox EEPROM."
        else:
            self._ee = b
            serial = "".join(chr(c) if 32 <= c < 127 else "?" for c in b[0x3C:0x40])
            self.eeprom_status = ("Read: console serial number ending ...%s, network address %02X:%02X:%02X:.. "
                                  "(not verified yet)" % (serial, b[0x40], b[0x41], b[0x42]))
        self._update()
        return self._ee is not None

    # ---- 2. the console's BIOS ----
    def set_bios(self, bios_path, mcpx_path):
        """The player's own BIOS image and MCPX boot ROM: proof the EEPROM is a real console's, and Halo 2's title
        keys. Neither file is kept. Takes a second or two (run it off the window's thread). True when they opened the
        EEPROM and the title keys are made; fills in key_text when no key was given."""
        ee = self._ee
        if not ee:
            self.bios_status = "Choose your console's EEPROM in step 1 first: the BIOS is checked against it."
            return False
        bios, mcpx = _read_file(bios_path), _read_file(mcpx_path)
        if not bios or not mcpx or len(bios) < 0x40000 or len(mcpx) != 512:
            self.bios_status = "Those are not a BIOS image (256 KB-1 MB) and an MCPX boot ROM (512 bytes)."
            self._update()
            return False
        flash = bios[-0x40000:]             # flash is mirrored up to the top of memory
        k = mcpx[0x19C:0x1AC]
        rev = "1.1"
        found = _search_loader(ee, _rc4(hashlib.sha1(k + flash[0x3FDF0:0x3FE00] + bytes(c ^ 0x5C for c in k)).digest(),
                                        flash[0x39E00:0x3D400]))
        if not found:
            rev = "1.0"
            found = _search_loader(ee, _rc4(mcpx[0x1A5:0x1B5], flash[0x39E00:0x3FE00]))
        if ee is not self._ee:              # another EEPROM was chosen meanwhile: this answer is not about it
            return False
        if not found:
            self.bios_status = ("That BIOS and MCPX ROM do not unlock this EEPROM: it is not this console's BIOS, or the "
                                "EEPROM is not a real console's. Use MCPX 1.0 for an Xbox 1.0, MCPX 1.1 for 1.1-1.6.")
            self._update()
            return False
        self._eekey, cert, self._hd = found
        self._titlekeys = self._title_keys(cert)
        if not self._titlekeys:
            self.bios_status = ("EEPROM verified, but Halo 2's title keys could not be made: game\\default.xbe is "
                                "missing.")
            self._update()
            return False
        self.bios_status = ("OK: your BIOS (MCPX %s) unlocked this EEPROM: it was made by a real console. Halo 2's title "
                            "keys are ready." % rev)
        if not self.key_text:               # no key typed: the sealed one
            self.key_text = self._hd.hex().upper()
        self._update()
        return True

    def _xbe(self):
        x = _read_file(os.path.join(self.root, "game_files", "default.xbe"))
        return x if x and len(x) >= 0x200 and x[:4] == b"XBEH" else None

    def _title_keys(self, cert):
        """HMAC-SHA1(CERT key, each of the certificate's keys)[0..15], as the kernel makes them when the game starts."""
        x = self._xbe()
        if not x:
            return None
        c = (_rd32(x, 0x118) - _rd32(x, 0x104)) & 0xFFFFFFFF
        if c + 0x1D0 > len(x):
            return None
        return b"".join(_hmac(cert, x[c + 0xB0 + 16 * i:c + 0xC0 + 16 * i])[:16] for i in range(18))

    # ---- 3. the hard-drive key ----
    def set_key(self, text):
        """The key as typed; call it at every change of the field. True when it is the one sealed in the EEPROM."""
        self.key_text = (text or "")[:127]
        self._update()
        return self._key_state() == 1

    def key_from_file(self, path):
        """The "XboxHDKey" line of an EvoX/UnleashX hddinfo.txt (not "HDD Key", the drive's lock password)."""
        for line in (_read_file(path, 1024 * 1024) or b"").split(b"\n"):
            at = line.find(b"XboxHDKey")
            if at < 0:
                continue
            digits = "".join(chr(c) for c in line[at + 9:] if c in b"0123456789abcdefABCDEF")[:32]
            if len(digits) == 32:
                return self.set_key(digits)
            break
        self.key_status = "No XboxHDKey line in that file."
        return False

    # ---- 4. an account from a drive ----
    def set_drive(self, path):
        """A dump of the console's drive, a raw image or xemu's .qcow2. True when it has accounts; save() adds them,
        if the hard-drive key signed them."""
        self.drive_path = os.fspath(path)
        self._sectors = None
        self.gamertags = []
        try:
            if not _openable(path):
                raise OSError
            f = open(path, "rb")
        except (OSError, ValueError):
            self.drive_status = "That file could not be opened."
            return False
        try:
            with f:
                sectors = [_read_sector(f, 9 + i) for i in range(ACCOUNT_SECTORS)]
        except (OSError, EOFError, ValueError, OverflowError):
            self.drive_status = "That file is too short, or a drive image this program cannot read."
            return False
        tags, valid = [], 0
        for i, s in enumerate(sectors):
            if not any(s):
                continue
            if not _config_sector_ok(s):
                self.drive_status = "Those sectors are not an Xbox drive's account area (wrong file?)."
                return False
            valid += 1
            if i >= 3 and s[24] and s[24:27] != b"SN.":
                tag = ""
                for c in s[24:40]:
                    if not 32 <= c <= 126:
                        break
                    tag += chr(c)
                if tag:
                    tags.append(tag)
        if not valid:
            self.drive_status = "No Xbox Live accounts in that file (sectors 9-19 are empty)."
            return False
        self._sectors, self.gamertags = sectors, tags
        self.drive_status = ("Found account(s) %s; they are added when you Save." % ", ".join(tags) if tags else
                             "Found the machine account but no player accounts.")
        return True

    def _key_signed_accounts(self):
        """1 the hard-drive key signed an account on the drive, 0 none of them, -1 nothing to check
        (identity.c key_matches_accounts)."""
        x = self._xbe()
        k1, k2 = (_xbe_va(x, va) if x else None for va in (XO_K1_VA, XO_K2_VA))
        hd = self._hd
        if not self._sectors or not k1 or not k2:
            return -1
        dk = _hmac(k1, hd)[:4] + _hmac(k2, hd)
        tried = False
        for i in range(8):
            e = self._sectors[11 - 9][SECTOR_HDR + 12 * i:SECTOR_HDR + 12 * i + 12]
            if not _rd32(e):
                continue
            rec = self._sectors[12 + i - 9][SECTOR_HDR:SECTOR_HDR + REC_SIZE]
            tried = True
            clear = rec[:0x50] + _des3_cbc_decrypt(dk, e[4:], rec[0x50:0x60]) + rec[0x60:0x64]
            if _hmac(hd, clear)[:8] == rec[0x64:0x6C]:
                return 1
        return 0 if tried else -1

    def _write_accounts(self):
        path = self._data("DiskConfig.bin")
        cfg = bytearray(16 * 512)
        old = _read_file(path, 1024 * 1024)
        if old:
            old = old[:len(cfg)]
            cfg[:len(old)] = old
            bak = path + ".before-insignia-setup"
            if not os.path.exists(bak):
                try:
                    shutil.copyfile(path, bak)
                except OSError:
                    pass
        cfg[512:512 + ACCOUNT_SECTORS * 512] = b"".join(self._sectors)
        return _write_file(path, bytes(cfg))

    # ---- saving ----
    def _save_identity(self):
        if not self.verified():
            return Result(False, "Not saved: the EEPROM and hard-drive key are not verified against your console's BIOS "
                          "yet.\n\nNothing is saved or sent to Insignia until they are.", "warning")
        d = self._data("Identity")
        try:
            os.makedirs(d, exist_ok=True)
        except OSError:
            pass                            # the writes below say so
        if not (_write_file(os.path.join(d, "eeprom.bin"), self._ee) and
                _write_file(os.path.join(d, "hddinfo.txt"),
                            b"XboxHDKey: " + self._hd.hex().upper().encode() + b"\r\n") and
                _write_file(os.path.join(d, "eepromkey.bin"), self._eekey) and
                _write_file(os.path.join(d, "titlekeys.bin"), self._titlekeys)):
            return Result(False, "Your identity could not be saved to the data folder (Identity).", "error")
        return Result(True, "", "info")

    def save(self):
        """Writes the identity, and the drive's accounts when set_drive() found some that this console signed.
        Returns a Result: its text is the message box, status has the window's line. Not ok with "Your identity is
        saved, but ..." when only the accounts were left out."""
        r = self._save_identity()
        if not r:
            return r
        if self._sectors:
            m = self._key_signed_accounts()
            if m != 1:
                self.status = "Identity saved. Accounts not added."
                return Result(False, "Your identity is saved, but the accounts on that drive were made on another console "
                              "(this hard-drive key did not sign them), so they were not added." if m == 0 else
                              "Your identity is saved, but the accounts on that drive could not be checked "
                              "(game\\default.xbe missing), so they were not added.", "warning")
            if not self._write_accounts():
                return Result(False, "The accounts could not be written to DiskConfig.bin in the data folder.", "error")
            self.status = "Saved. Start Halo 2 and sign in to Xbox Live."
            return Result(True, "Your console identity and Xbox Live account are set up.\n\nStart Halo 2 and sign in to "
                          "Xbox Live.", "info")
        self.status = "Saved. Now add your account: Recover from Insignia..."
        return Result(True, "Your console identity is set up.\n\nTo add your Xbox Live account, use Recover from "
                      "Insignia... with your gamertag and the 16-digit number from your insignia.live Web Dashboard.",
                      "info")

    # ---- Recover from Insignia ----
    @staticmethod
    def game_command():
        """The game to run, or None. This file is in <AppImage>/usr/share/halo2-recomp, the game in usr/bin beside it.
        The program itself, not the .AppImage: its exit code is the answer, and the pipe has to reach it."""
        here = os.path.dirname(os.path.realpath(__file__))
        exe = os.path.normpath(os.path.join(here, "..", "..", "bin", "halo2"))
        return [exe] if os.access(exe, os.X_OK) else None

    def recover(self, gamertag, number, on_status=None, command=None, timeout=RECOVER_SECONDS):
        """Fetches the account from Insignia by running the game, which signs this console in, asks for the account
        with the gamertag and the 16-digit number of the insignia.live Web Dashboard, writes it to DiskConfig.bin and
        closes by itself. Blocks for a minute or more, five at most: call it on a thread (on_status(text) is called
        on that thread too); cancel() ends it. Only a verified identity gets this far, and it is saved first."""
        def say(text):
            self.status = text
            if on_status:
                try:
                    on_status(text)
                except Exception:           # the window's trouble, not the recovery's
                    pass

        if not self.verified():
            return Result(False, "Recover is locked until your identity is verified (steps 1-3).", "warning")
        tag = (gamertag or "").strip()
        digits = "".join(c for c in (number or "") if c in "0123456789")
        if not (0 < len(tag) <= 15 and tag.isascii() and tag.isprintable() and len(digits) == 16):
            return Result(False, "Enter your gamertag and the full 16-digit number from your insignia.live Web "
                          "Dashboard.", "warning")
        cmd = command or self.game_command()
        if not cmd:
            return Result(False, "Could not start Halo 2.", "error")
        with self._lock:                    # one at a time
            if self._proc:
                return Result(False, "Could not start the recovery.", "error")
            self._proc, self._cancel = True, False
        try:
            r = self._save_identity()
            if r:
                r = self._recover(cmd, tag, digits, say, timeout)
            return r
        finally:
            with self._lock:
                self._proc = None

    def _recover(self, cmd, tag, digits, say, timeout):
        stamp = time.strftime("%Y%m%d_%H%M%S")
        cfg = self._data("DiskConfig.bin")
        if os.path.exists(cfg):             # a copy of the drive's account area before the game writes it
            try:
                shutil.copyfile(cfg, self._data("DiskConfig.before-recovery-%s.bin" % stamp))
            except OSError:
                pass
        log = self._data("logs", "recovery_%s" % stamp)
        try:
            os.makedirs(self._data("logs"), exist_ok=True)
            # a temporary pipe the game alone is given; no name, never on disk
            rd, wr = os.pipe()
        except OSError:
            return Result(False, "Could not start the recovery.", "error")
        try:
            # the game finds the identity in data/Identity by itself (server_main.c linux_identity): no key, serial
            # or number in here, only which descriptor the pipe is
            env = {k: v for k, v in os.environ.items() if not k.startswith(("H2_ACCT", "RECOMP_XBOX_"))}
            env.update(H2_DIR=self.root, H2_ACCT="recover", H2_ACCT_INPUT=str(rd), RECOMP_NET="1", RECOMP_KEYBOARD="1",
                       H2_WINDOWED="1", H2_FIREWALL_CHECK="0")
            try:
                with open(log + "_stdout.log", "wb") as out, open(log + ".log", "wb") as err:
                    p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=out, stderr=err, cwd=self.root,
                                         env=env, pass_fds=(rd,))
            except (OSError, ValueError):
                return Result(False, "Could not start Halo 2.", "error")
            finally:
                os.close(rd)
            with self._lock:
                self._proc = p
                if self._cancel:
                    p.kill()
            try:
                os.write(wr, ("%s\n%s\n" % (tag, digits)).encode("ascii"))     # the pipe holds it whole
            except OSError:                 # the game is gone already: its exit code says why
                pass
        finally:
            os.close(wr)
        say("Halo 2 is fetching your account (it closes by itself)...")
        try:
            code = p.wait(timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            code = 19
        if code != 0:
            say("The account was not recovered.")
            return Result(False, RECOVER_ERRORS.get(code, RECOVER_OTHER), "error")
        self.drive_status = "OK: %s recovered from Insignia" % tag
        say("Account Recovery Successful")
        return Result(True, "Account Recovery Successful", "info")

    def cancel(self):
        """Ends a recover() that is running (the window was closed). From any thread; harmless when none is."""
        with self._lock:
            self._cancel = True
            if self._proc and self._proc is not True:
                self._proc.kill()
