#!/usr/bin/env python3
"""bundle_python.py <out dir>: Python 3.12 with Tk for Setup, from the build system (the jammy chroot: glibc 2.35,
so it runs on Ubuntu 22.04 and newer). Run inside the chroot; build_appimage.sh copies <out dir> to usr/python.
As NHL Hitz Pro's AppImage: everything but the libraries every desktop has (and must come from the system) travels
inside, so the system needs no Python or Tk."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

SYSTEM_LIBS = re.compile(r'^(linux-vdso|ld-linux|libc|libm|libdl|libpthread|librt|libresolv|libz|libstdc\+\+|libgcc_s|'
                         r'libX11|libxcb|libXau|libXdmcp|libXext|libXrender|libfontconfig|libfreetype|libexpat|'
                         r'libpng16|libbz2|libbrotli\w*|libbsd|libmd|libssl|libcrypto|libGL\w*|libEGL)\.')

WRAPPER = '''#!/bin/sh
# The bundled Python 3 with Tk for Setup, so the system needs neither. Programs Setup starts get the caller's own
# LD_LIBRARY_PATH back (setup.py host_env).
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ -z "${H2_ORIG_LD_LIBRARY_PATH+x}" ]; then
  H2_ORIG_LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-}
  export H2_ORIG_LD_LIBRARY_PATH
fi
LD_LIBRARY_PATH="$here/lib${H2_ORIG_LD_LIBRARY_PATH:+:$H2_ORIG_LD_LIBRARY_PATH}"
PYTHONHOME=$here PYTHONNOUSERSITE=1 PYTHONDONTWRITEBYTECODE=1
TCL_LIBRARY=$here/tcltk/tcl8.6 TK_LIBRARY=$here/tcltk/tk8.6
export LD_LIBRARY_PATH PYTHONHOME PYTHONNOUSERSITE PYTHONDONTWRITEBYTECODE TCL_LIBRARY TK_LIBRARY
exec "$here/bin/python3.12" -s "$@"
'''


def deps(path):
    out = subprocess.check_output(['ldd', str(path)], text=True)
    found = {n: Path(t).resolve() for n, t in re.findall(r'^\s*(\S+) => (/\S+)', out, re.M) if not SYSTEM_LIBS.match(n)}
    missing = re.findall(r'^\s*(\S+) => not found', out, re.M)
    if missing:
        raise SystemExit(f'{path}: missing {missing}')
    return found


def main(out):
    py = Path(out)
    if py.exists():
        shutil.rmtree(py)
    shutil.copytree('/usr/lib/python3.12', py / 'lib/python3.12', symlinks=False, ignore=shutil.ignore_patterns(
        '__pycache__', 'test', 'tests', 'idlelib', 'turtledemo', 'ensurepip', 'lib2to3', 'pydoc_data',
        'config-3.12-*', 'dist-packages', 'site-packages', 'EXTERNALLY-MANAGED', 'venv', 'unittest', 'sqlite3',
        'xmlrpc', 'asyncio', 'multiprocessing', 'tkinter/test', 'distutils'))
    (py / 'bin').mkdir(parents=True)
    shutil.copy2(Path('/usr/bin/python3.12').resolve(), py / 'bin/python3.12')
    (py / 'bin/python3').write_text(WRAPPER)
    (py / 'bin/python3').chmod(0o755)
    libs = {}
    for module in (py / 'lib/python3.12/lib-dynload').glob('_tkinter*.so'):
        libs.update(deps(module))
    for p in list(libs.values()):
        libs.update(deps(p))
    if not any(n.startswith('libtk8') for n in libs):
        raise SystemExit('Tk not found: install python3.12-tk in the build system')
    for n, p in libs.items():
        shutil.copy2(p, py / 'lib' / n)
    shutil.copytree('/usr/share/tcltk', py / 'tcltk', symlinks=False)
    lic = py / 'LICENSES'
    lic.mkdir()
    for f in ('/usr/share/doc/python3.12/copyright', '/usr/share/doc/tcl8.6/copyright', '/usr/share/doc/tk8.6/copyright',
              '/usr/share/doc/libtk8.6/copyright', '/usr/share/doc/libtcl8.6/copyright'):
        if Path(f).is_file():
            shutil.copyfile(f, lic / (Path(f).parent.name + '-copyright.txt'))
    print('bundled Python 3.12 + Tk:', ', '.join(sorted(libs)))


if __name__ == '__main__':
    main(sys.argv[1])
