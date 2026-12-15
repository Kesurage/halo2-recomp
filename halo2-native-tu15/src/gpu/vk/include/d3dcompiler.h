/* d3dcompiler.h for the Vulkan build: D3DCompile compiles HLSL to SPIR-V with glslang (gpu/vk/d3d11_vk.c). */
#ifndef VKD_D3DCOMPILER_H
#define VKD_D3DCOMPILER_H
#include "d3d11.h"
typedef struct { LPCSTR Name, Definition; } D3D_SHADER_MACRO;
typedef void ID3DInclude;
#define D3DCOMPILE_DEBUG (1u << 0)
#define D3DCOMPILE_SKIP_VALIDATION (1u << 1)
#define D3DCOMPILE_SKIP_OPTIMIZATION (1u << 2)
#define D3DCOMPILE_PACK_MATRIX_ROW_MAJOR (1u << 3)
#define D3DCOMPILE_ENABLE_STRICTNESS (1u << 11)
#define D3DCOMPILE_IEEE_STRICTNESS (1u << 13)
#define D3DCOMPILE_OPTIMIZATION_LEVEL0 (1u << 14)
#define D3DCOMPILE_OPTIMIZATION_LEVEL1 0
#define D3DCOMPILE_OPTIMIZATION_LEVEL2 ((1u << 14) | (1u << 15))
#define D3DCOMPILE_OPTIMIZATION_LEVEL3 (1u << 15)
HRESULT D3DCompile(const void *src, SIZE_T n, LPCSTR name, const D3D_SHADER_MACRO *defines, ID3DInclude *inc,
                   LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob **code, ID3DBlob **errors);
HRESULT D3DCreateBlob(SIZE_T n, ID3DBlob **out);
#endif
