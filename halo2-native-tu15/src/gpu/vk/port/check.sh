#!/bin/bash
# port/check.sh [N]: compiles all parts together (no D3D headers); prints the error count per part, and
# with N the errors of part N (file:line: message). Run from WSL:  wsl -u root bash <path>/check.sh 3
R=/mnt/c/Recomp/halo2-recomp-android/halo2-native-tu15
T=/mnt/c/Recomp/halo2-recomp-android/xboxrecomp-toolkit
V=$R/src/gpu/vk
W=$(mktemp -d /tmp/vkport.XXXX)
python3 $V/port/assemble.py $W/vk_backend.c --lines
cd $V/port
gcc -std=gnu11 -fsyntax-only -w -fmax-errors=0 -DH2_LINUX_SERVER=1 -DH2_VULKAN=1 -DVKD_BACKEND_TU=1 -DVKR_NO_D3D=1 \
  -include $V/include/vk_prelude.h -I$R/linux-server/compat \
  -I$V -I$R/src -I$R/src/gpu -I$R/src/recomp -I$T/include -I$T/src -I$T/src/kernel -I$T/src/d3d -I$T/src/video \
  $W/vk_backend.c 2> $W/err
for i in 1 2 3 4 5 6; do printf "part%d: %s errors\n" $i "$(grep -c "^part$i.c:[0-9]*:[0-9]*: error" $W/err)"; done
if [ -n "$1" ]; then grep "^part$1.c:[0-9]*:[0-9]*: error" $W/err | head -${2:-80}; fi
rm -rf $W
