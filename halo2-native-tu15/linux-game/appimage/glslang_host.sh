#!/bin/bash
# glslang_host.sh: glslang (with HLSL) + SPIRV-Tools + shaderc_util as static libraries for the Ubuntu 22.04 chroot,
# from the NDK's shaderc sources (/root/shaderc-a64/src, already built once for Android with ndk-build: its object
# folders give the source lists, and its generated tables and build_info.h are reused). Output: /root/glhost/build.
set -e
J=${JAMMY:-/root/jammy}
HERE=$(cd "$(dirname "$0")" && pwd)
mountpoint -q $J/mnt/c || mount --bind /mnt/c $J/mnt/c
mountpoint -q $J/proc || mount -t proc proc $J/proc
mountpoint -q $J/dev || mount --bind /dev $J/dev
mkdir -p $J/root/glhost $J/root/shaderc-a64
[ -d $J/root/shaderc-a64/src ] || cp -a /root/shaderc-a64/src $J/root/shaderc-a64/
python3 "$HERE/glslang_host_cmake.py" $J/root/glhost/CMakeLists.txt
chroot $J bash -c 'cd /root/glhost && cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++-15 > cfg.log 2>&1 && ninja -C build > build.log 2>&1; ls -la build/*.a'
