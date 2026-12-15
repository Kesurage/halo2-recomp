#!/bin/sh
# package.sh <build folder> <arch> [out folder]: the headless server as h2server-linux-<arch>.tar.gz
# (h2server, halo2_import, halo2_mappack, patches/, webui/, profile-template/, service/). Unpack anywhere and run
# ./h2server -cli, or install it as a service: sudo ./service/install-service.sh (systemd or SysV init).
set -e
BUILD=$1 ARCH=$2 OUT=${3:-.}
[ -x "$BUILD/h2server" ] && [ -n "$ARCH" ] || { echo "usage: $0 <build folder> <x86_64|arm64> [out folder]"; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../.." && pwd)                 # halo2-native-tu15
NAME=h2server-linux-$ARCH
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
D=$T/$NAME
mkdir -p "$D/patches" "$D/webui" "$D/profile-template" "$D/service"
for f in h2server halo2_import halo2_mappack; do
    cp "$BUILD/$f" "$D/"
    llvm-strip-18 "$D/$f" 2>/dev/null || llvm-strip "$D/$f" 2>/dev/null || strip "$D/$f" 2>/dev/null || true
done
cp "$SRC"/installer/patches/*.tu15.h2p "$D/patches/"
cp "$SRC/src/webui/index.html" "$D/webui/"
cp "$SRC/linux-server/docker/profile-template/profile" "$D/profile-template/"
cp "$SRC"/linux-server/service/* "$D/service/"
sed -i 's/\r$//' "$D"/service/*.sh "$D/service/h2server-service" "$D/service/h2server.init" "$D/service/h2server.service" "$D/service/h2server.default"
chmod 755 "$D"/h2server "$D"/halo2_import "$D"/halo2_mappack "$D"/service/*.sh "$D/service/h2server-service" "$D/service/h2server.init"
mkdir -p "$OUT"
tar czf "$OUT/$NAME.tar.gz" -C "$T" "$NAME"
ls -la "$OUT/$NAME.tar.gz"
