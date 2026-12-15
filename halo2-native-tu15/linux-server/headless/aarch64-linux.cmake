# Cross build for 64-bit ARM Linux (Raspberry Pi 3/4/5 with a 64-bit OS) with clang and lld from an x86-64 host.
#   cmake -S linux-server -B build-arm64 -G Ninja -DCMAKE_TOOLCHAIN_FILE=linux-server/headless/aarch64-linux.cmake \
#         -DH2_SYSROOT=/path/to/arm64-sysroot -DH2_HEADLESS_SDL2=/path/to/arm64-sdl2
# The sysroot: /usr/include, /usr/lib/aarch64-linux-gnu (libc, libm, crt files, libcrypto.so.3),
# /usr/lib/gcc/aarch64-linux-gnu/<n>, /usr/lib/linux/uapi from an ARM64 Debian (a Pi), lib -> usr/lib, plus the
# OpenSSL headers. -Wl,--no-dependent-libraries: lld would follow the Windows "#pragma comment(lib)" lines.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(H2_SYSROOT "" CACHE PATH "ARM64 sysroot")
set(CMAKE_SYSROOT ${H2_SYSROOT})
set(CMAKE_C_COMPILER clang)
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(OPENSSL_INCLUDE_DIR ${H2_SYSROOT}/usr/include)
set(OPENSSL_CRYPTO_LIBRARY ${H2_SYSROOT}/usr/lib/aarch64-linux-gnu/libcrypto.so)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld -Wl,--no-dependent-libraries")
