# android-33: bionic backtrace() (h2_diag.c); the tablet runs 36
# wsl_build.sh [N]: configure (once) and build the Android test server in WSL (/root/h2a/build); log /root/h2a/build.log
NDK=/opt/android-ndk-r27c
S=/mnt/c/Recomp/halo2-recomp-android/halo2-native-tu15/android
B=/root/h2a/build
mkdir -p $B
[ -f $B/build.ninja ] || cmake -S $S -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 \
    > /root/h2a/config.log 2>&1 || { tail -30 /root/h2a/config.log; exit 1; }
cmake --build $B --parallel 8 -- -k 0 > /root/h2a/build.log 2>&1
echo "exit $?"
echo "errors per file:"; grep -E "error:" /root/h2a/build.log | grep -oE "[a-z0-9_]+\.(c|h|inc):" | sort | uniq -c | sort -rn | head -20
grep -E "error:" /root/h2a/build.log | sed -E 's#^/mnt/c/Recomp/##' | awk '!seen[$0]++' | head -${1:-60}
echo "undefined:"; grep -oE "undefined (reference to|symbol:) .?[A-Za-z0-9_]+" /root/h2a/build.log | sed -E 's/undefined (reference to|symbol:) .?//' | sort | uniq -c | sort -rn | head -60
