#!/bin/bash
# wsl_build.sh: build the Linux game in WSL (Ubuntu 24.04) from the linux worktree.
#   H2_SRC    the halo2-native-tu15 folder (default: the linux worktree)
#   H2_GEN    src/recomp with the generated code (default: the main work tree's)
#   SDL3_DIR  an SDL3 build (default /root/b/SDL3-3.4.20/build)
#   OUT       build folder (default /root/h2game/build)
set -e
H2_SRC=${H2_SRC:-/mnt/c/Recomp/halo2-recomp-linux/halo2-native-tu15}
H2_GEN=${H2_GEN:-/mnt/c/Recomp/Halo2-Insig/halo2-native-tu15/src/recomp}
SDL3_DIR=${SDL3_DIR:-/root/b/SDL3-3.4.20/build}
OUT=${OUT:-/root/h2game/build}
mkdir -p "$OUT"
cmake -S "$H2_SRC/linux-game" -B "$OUT" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DSDL3_DIR="$SDL3_DIR" -DH2_RECOMP_DIR="$H2_GEN" > "$OUT/../configure.log" 2>&1 || { tail -30 "$OUT/../configure.log"; exit 1; }
ninja -C "$OUT" -k 0 halo2 "$@"
