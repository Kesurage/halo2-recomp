#!/bin/bash
# build_appimage.sh [build dir] [out dir]: pack the Linux game as Halo2-Recomp-x86_64.AppImage.
# Build first with jammy_build.sh (Ubuntu 22.04 chroot, glibc 2.35: runs on distros from 2022 on and SteamOS 3).
# Needs appimagetool + its runtime in /root/tools (or APPIMAGETOOL / APPIMAGE_RUNTIME), patchelf, ImageMagick.
#
# Inside: usr/bin/{halo2, halo2_import, halo2_mappack, patches/}, usr/lib/{libSDL3.so.0, libcrypto.so.3} found
# through RPATH $ORIGIN/../lib, AppRun (first start: folder, disc images, app menu), halo2-recomp.desktop + icon.
# Not bundled: the Vulkan loader and GPU drivers, libstdc++, X11/Wayland/PipeWire (SDL3 opens them at run time).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
LG=$(cd "$HERE/.." && pwd)                      # linux-game
SRC=$(cd "$LG/.." && pwd)                       # halo2-native-tu15
J=${JAMMY:-/root/jammy}
B=${1:-$J/root/jgame}
OUT=${2:-/root/h2game/appimage-out}
TOOL=${APPIMAGETOOL:-/root/tools/appimagetool-x86_64.AppImage}
RUNTIME=${APPIMAGE_RUNTIME:-/root/tools/runtime-x86_64}
PATCHELF=${PATCHELF:-$(command -v patchelf || echo $J/usr/bin/patchelf)}
SDL3=${SDL3_LIB:-$J/root/b/SDL3-3.4.20/build/libSDL3.so.0}
# the title update patches are never committed (derived from Microsoft's TU): from the main work tree by default
PATCHES=${PATCHES:-/mnt/c/Recomp/Halo2-Insig/halo2-native-tu15/installer/patches}
ls "$PATCHES"/*.tu15.h2p >/dev/null 2>&1 || { echo "no *.tu15.h2p in $PATCHES (set PATCHES)"; exit 1; }

for f in "$B/halo2" "$B/halo2_import" "$B/halo2_mappack" "$TOOL" "$RUNTIME" "$PATCHELF" "$SDL3"; do
    [ -e "$f" ] || { echo "missing: $f"; exit 1; }
done
A=$(mktemp -d)/Halo2-Recomp.AppDir
trap 'rm -rf "$(dirname "$A")"' EXIT
mkdir -p "$A/usr/bin/patches" "$A/usr/lib"

cp "$B/halo2" "$B/halo2_import" "$B/halo2_mappack" "$A/usr/bin/"
strip --strip-debug "$A/usr/bin/halo2"
strip "$A/usr/bin/halo2_import" "$A/usr/bin/halo2_mappack"
cp "$PATCHES"/*.tu15.h2p "$A/usr/bin/patches/"
# the starter shader lists the Vulkan renderer reads from the install folder at launch (part1.c rc_prebuild_start):
# recorded on Android, the same renderer (SPIR-V, any GPU). AppRun copies them in when missing or changed.
mkdir -p "$A/usr/share/halo2-recomp"
# the Windows list converted to desktop Vulkan keys + Android's desktop-kind keys (made with
# scripts/convert_shader_keys.py to-vulkan; corrected from the shader form with its prune command)
cp "$SRC/linux-game/appimage/shader_keys_linux.bin" "$A/usr/share/halo2-recomp/shader_keys.bin"
cp "$SRC/android/shader_vs_pack.bin" "$A/usr/share/halo2-recomp/shader_vs_pack.bin"
cp -L "$SDL3" "$A/usr/lib/libSDL3.so.0"
p=$(ls "$J"/usr/lib/x86_64-linux-gnu/libcrypto.so.3 "$J"/lib/x86_64-linux-gnu/libcrypto.so.3 2>/dev/null | head -n 1)
[ -n "$p" ] || { echo "library not found: libcrypto.so.3"; exit 1; }
cp -L "$p" "$A/usr/lib/libcrypto.so.3"
strip --strip-unneeded "$A/usr/lib/"*.so* 2>/dev/null || true
for f in halo2 halo2_import halo2_mappack; do "$PATCHELF" --set-rpath '$ORIGIN/../lib' "$A/usr/bin/$f"; done

convert "$SRC/res/halo2.png" -resize 256x256 "$A/halo2-recomp.png"
cp "$A/halo2-recomp.png" "$A/usr/bin/h2server.png"     # tray_linux.c's dialogs look beside the program
cp "$HERE/AppRun" "$A/AppRun"
sed -i 's/\r$//' "$A/AppRun"
chmod 755 "$A/AppRun" "$A/usr/bin/"*
cat > "$A/halo2-recomp.desktop" <<'DESK'
[Desktop Entry]
Type=Application
Name=Halo 2
Comment=Halo 2 Recomp
Exec=AppRun
Icon=halo2-recomp
Terminal=false
Categories=Game;
DESK

mkdir -p "$OUT"
ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream --runtime-file "$RUNTIME" "$A" "$OUT/Halo2-Recomp-x86_64.AppImage"
ls -la "$OUT/Halo2-Recomp-x86_64.AppImage"
