#!/bin/sh
# A static SDL2 with only its dummy video and audio drivers, for the headless server (CMake: -DH2_HEADLESS_SDL2=<prefix>).
# The toolkit's audio, input and video code links SDL2; the server never opens a window or a sound device, so
# this SDL2 needs no X11, Wayland, PulseAudio, ALSA, D-Bus or udev, and h2server then needs only libc, libm and
# libcrypto (Raspberry Pi OS Lite, Debian/Ubuntu server, containers).
#
#   build_sdl2.sh <SDL2 source folder (2.30.x)> <install prefix> [CMake toolchain file, for ARM64 cross builds]
set -e
SRC=$1 PREFIX=$2 TC=$3
[ -d "$SRC" ] && [ -n "$PREFIX" ] || { echo "usage: $0 <SDL2 source> <prefix> [toolchain.cmake]"; exit 2; }
B=$(mktemp -d)
cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release ${TC:+-DCMAKE_TOOLCHAIN_FILE=$TC} \
  -DCMAKE_INSTALL_PREFIX="$PREFIX" -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_STATIC_PIC=ON -DSDL_TEST=OFF \
  -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_VULKAN=OFF \
  -DSDL_PULSEAUDIO=OFF -DSDL_ALSA=OFF -DSDL_PIPEWIRE=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_OSS=OFF \
  -DSDL_DBUS=OFF -DSDL_IBUS=OFF -DSDL_HIDAPI=OFF -DSDL_LIBUDEV=OFF -DSDL_DUMMYVIDEO=ON -DSDL_DUMMYAUDIO=ON \
  -DSDL_DISKAUDIO=OFF
ninja -C "$B" install
rm -rf "$B"
