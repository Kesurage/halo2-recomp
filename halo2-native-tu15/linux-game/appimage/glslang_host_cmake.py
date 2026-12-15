# mkglcmake.py: a host CMake project for the NDK's shaderc sources (glslang + HLSL + SPIRV + SPIRV-Tools(+opt) +
# shaderc_util resources), the source lists taken from the Android build's object folders.
import os, sys
S = '/root/shaderc-a64/src'
OBJ = S + '/obj/local/arm64-v8a/objs'
GEN = S + '/obj/local/arm64-v8a'
mods = {}
for m in sorted(os.listdir(OBJ)):
    if m == 'shaderc': continue
    srcs = []
    for root, _, files in os.walk(OBJ + '/' + m):
        for f in files:
            if not f.endswith('.o'): continue
            rel = os.path.relpath(os.path.join(root, f), OBJ + '/' + m)[:-2]
            # ndk-build: objs/<module>/<path relative to the module's LOCAL_PATH>.o ; find it under S
            cands = [b + rel + ext for b in (S + '/', S + '/third_party/glslang/', S + '/third_party/spirv-tools/', S + '/libshaderc_util/')
                     for ext in ('.cpp', '.cc', '.c') if os.path.exists(b + rel + ext)]
            if not cands:
                print('NOT FOUND', m, rel, file=sys.stderr); continue
            srcs.append(cands[0])
    mods[m] = sorted(srcs)
out = ['cmake_minimum_required(VERSION 3.20)', 'project(glslang_host CXX)', 'set(CMAKE_CXX_STANDARD 17)',
       'set(CMAKE_POSITION_INDEPENDENT_CODE ON)',
       'add_compile_definitions(ENABLE_HLSL=1 ENABLE_OPT=1 NDEBUG)',
       f'include_directories({GEN}/include {GEN} {S}/third_party/glslang {S}/third_party/spirv-tools '
       f'{S}/third_party/spirv-tools/include {S}/third_party/spirv-tools/external/spirv-headers/include '
       f'{S}/third_party/spirv-tools/source {S}/libshaderc_util/include)']
for m, srcs in mods.items():
    out.append(f'add_library({m} STATIC\n    ' + '\n    '.join(srcs) + ')')
open(sys.argv[1], 'w').write('\n'.join(out) + '\n')
for m, s in mods.items(): print(m, len(s))
