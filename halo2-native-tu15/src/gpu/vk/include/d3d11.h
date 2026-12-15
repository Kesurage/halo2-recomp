/*
 * d3d11.h for the Vulkan build (the Android experiment).
 *
 * The PC renderer (gpu/d3d11_backend.c and its helpers) is written against
 * Direct3D 11. Rather than rewrite its logic, which carries years of fixes,
 * this header declares the part of D3D11 it uses, and gpu/vk/d3d11_vk.c
 * implements that part on Vulkan -- the approach DXVK takes, cut down to one
 * renderer's needs.
 *
 * Names and meanings follow the D3D11 API. Interfaces are plain C structs
 * behind opaque pointers; every ID3D11X_Method(obj, ...) macro the renderer
 * calls maps to a function vkd_X_Method. The values of enums and flags are
 * this shim's own; nothing outside the shim depends on them.
 */
#ifndef VKD_D3D11_H
#define VKD_D3D11_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>

/* Windows types and constants the renderer uses beyond the server's windows.h */
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint64_t UINT64;
typedef int64_t INT64;
#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- COM basics ---- */
#ifndef VKD_COM_BASICS
#define VKD_COM_BASICS
typedef long HRESULT_VKD_UNUSED;
#ifndef S_OK
#define S_OK ((HRESULT)0)
#endif
#ifndef S_FALSE
#define S_FALSE ((HRESULT)1)
#endif
#ifndef E_FAIL
#define E_FAIL ((HRESULT)0x80004005L)
#endif
#ifndef E_OUTOFMEMORY
#define E_OUTOFMEMORY ((HRESULT)0x8007000EL)
#endif
#ifndef E_INVALIDARG
#define E_INVALIDARG ((HRESULT)0x80070057L)
#endif
#ifndef E_NOINTERFACE
#define E_NOINTERFACE ((HRESULT)0x80004002L)
#endif
#ifndef E_NOTIMPL
#define E_NOTIMPL ((HRESULT)0x80004001L)
#endif
#ifndef SUCCEEDED
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#endif
#ifndef FAILED
#define FAILED(hr) (((HRESULT)(hr)) < 0)
#endif
/* GUID, IID, REFIID come from the toolkit's xbox_winnt.h (via windows.h) */
#ifndef LUID_DEFINED
#define LUID_DEFINED
typedef struct { DWORD LowPart; LONG HighPart; } LUID;
#endif
#endif

/* Interface identities: only their addresses matter here. */
extern const IID IID_ID3D11Device, IID_ID3D11Texture2D, IID_IDXGIAdapter1, IID_IDXGIAdapter3,
    IID_IDXGIDevice, IID_IDXGIFactory1, IID_IDXGIFactory6, IID_IDXGIKeyedMutex, IID_IDXGIResource;

/* ---- interfaces (opaque) ---- */
typedef struct VkdObject VkdObject;
typedef struct VkdObject ID3D11Device, ID3D11DeviceContext, ID3D11Resource, ID3D11Buffer, ID3D11Texture2D,
    ID3D11ShaderResourceView, ID3D11RenderTargetView, ID3D11DepthStencilView, ID3D11UnorderedAccessView,
    ID3D11VertexShader, ID3D11PixelShader, ID3D11GeometryShader, ID3D11ComputeShader, ID3D11InputLayout,
    ID3D11BlendState, ID3D11DepthStencilState, ID3D11RasterizerState, ID3D11SamplerState, ID3D11Query,
    ID3D11Asynchronous, ID3D10Blob, ID3DBlob, IDXGIAdapter, IDXGIAdapter1, IDXGIAdapter3, IDXGIDevice,
    IDXGIFactory1, IDXGIFactory6, IDXGIKeyedMutex, IDXGIResource;

/* ---- formats ---- */
typedef enum DXGI_FORMAT {
    DXGI_FORMAT_UNKNOWN = 0,
    DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
    DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_UINT,
    DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R16G16_SINT, DXGI_FORMAT_R16_SINT,
    DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
    DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8_UINT,
    DXGI_FORMAT_R8_UNORM,
    DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
    DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
    DXGI_FORMAT_B5G6R5_UNORM,
    DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
    DXGI_FORMAT_X24_TYPELESS_G8_UINT,
    DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB,
    DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC2_UNORM_SRGB,
    DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB,
    DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC5_TYPELESS, DXGI_FORMAT_BC5_UNORM,
    DXGI_FORMAT_BC7_TYPELESS, DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB,
    DXGI_FORMAT_COUNT_VKD
} DXGI_FORMAT;

typedef struct DXGI_SAMPLE_DESC { UINT Count, Quality; } DXGI_SAMPLE_DESC;

/* ---- DXGI odds and ends (adapter reports; the Windows presenter) ---- */
typedef struct DXGI_ADAPTER_DESC {
    WCHAR Description[128];
    UINT VendorId, DeviceId, SubSysId, Revision;
    SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
} DXGI_ADAPTER_DESC;
typedef struct DXGI_ADAPTER_DESC1 {
    WCHAR Description[128];
    UINT VendorId, DeviceId, SubSysId, Revision;
    SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
    UINT Flags;
} DXGI_ADAPTER_DESC1;
#define DXGI_ADAPTER_FLAG_SOFTWARE 2
typedef enum { DXGI_GPU_PREFERENCE_UNSPECIFIED, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
               DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE } DXGI_GPU_PREFERENCE;
typedef enum { DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL } DXGI_MEMORY_SEGMENT_GROUP;
typedef struct DXGI_QUERY_VIDEO_MEMORY_INFO {
    UINT64 Budget, CurrentUsage, AvailableForReservation, CurrentReservation;
} DXGI_QUERY_VIDEO_MEMORY_INFO;
#define DXGI_ERROR_UNSUPPORTED            ((HRESULT)0x887A0004L)
#define DXGI_ERROR_DEVICE_REMOVED         ((HRESULT)0x887A0005L)
#define DXGI_ERROR_DEVICE_HUNG            ((HRESULT)0x887A0006L)
#define DXGI_ERROR_DEVICE_RESET           ((HRESULT)0x887A0007L)
#define DXGI_ERROR_DRIVER_INTERNAL_ERROR  ((HRESULT)0x887A0020L)
#define DXGI_ERROR_WAS_STILL_DRAWING      ((HRESULT)0x887A000AL)

/* ---- device creation ---- */
typedef enum { D3D_DRIVER_TYPE_UNKNOWN, D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_REFERENCE,
               D3D_DRIVER_TYPE_NULL, D3D_DRIVER_TYPE_SOFTWARE, D3D_DRIVER_TYPE_WARP } D3D_DRIVER_TYPE;
typedef enum { D3D_FEATURE_LEVEL_10_0 = 0xa000, D3D_FEATURE_LEVEL_10_1 = 0xa100,
               D3D_FEATURE_LEVEL_11_0 = 0xb000, D3D_FEATURE_LEVEL_11_1 = 0xb100 } D3D_FEATURE_LEVEL;
#define D3D11_SDK_VERSION 7
#define D3D11_CREATE_DEVICE_SINGLETHREADED 0x1
#define D3D11_CREATE_DEVICE_BGRA_SUPPORT 0x20
#define D3D11_CREATE_DEVICE_DEBUG 0x2
#define D3D11_FLOAT32_MAX 3.402823466e+38f
#define D3D11_MIP_LOD_BIAS_MAX 15.99f

/* ---- resources ---- */
typedef enum { D3D11_USAGE_DEFAULT, D3D11_USAGE_IMMUTABLE, D3D11_USAGE_DYNAMIC, D3D11_USAGE_STAGING } D3D11_USAGE;
enum {
    D3D11_BIND_VERTEX_BUFFER = 0x1, D3D11_BIND_INDEX_BUFFER = 0x2, D3D11_BIND_CONSTANT_BUFFER = 0x4,
    D3D11_BIND_SHADER_RESOURCE = 0x8, D3D11_BIND_STREAM_OUTPUT = 0x10, D3D11_BIND_RENDER_TARGET = 0x20,
    D3D11_BIND_DEPTH_STENCIL = 0x40, D3D11_BIND_UNORDERED_ACCESS = 0x80
};
enum { D3D11_CPU_ACCESS_WRITE = 0x10000, D3D11_CPU_ACCESS_READ = 0x20000 };
enum {
    D3D11_RESOURCE_MISC_GENERATE_MIPS = 0x1, D3D11_RESOURCE_MISC_TEXTURECUBE = 0x4,
    D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS = 0x20, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX = 0x100
};
typedef struct D3D11_BUFFER_DESC {
    UINT ByteWidth; D3D11_USAGE Usage; UINT BindFlags, CPUAccessFlags, MiscFlags, StructureByteStride;
} D3D11_BUFFER_DESC;
typedef struct D3D11_TEXTURE2D_DESC {
    UINT Width, Height, MipLevels, ArraySize; DXGI_FORMAT Format; DXGI_SAMPLE_DESC SampleDesc;
    D3D11_USAGE Usage; UINT BindFlags, CPUAccessFlags, MiscFlags;
} D3D11_TEXTURE2D_DESC;
typedef struct D3D11_SUBRESOURCE_DATA { const void *pSysMem; UINT SysMemPitch, SysMemSlicePitch; } D3D11_SUBRESOURCE_DATA;
typedef struct D3D11_MAPPED_SUBRESOURCE { void *pData; UINT RowPitch, DepthPitch; } D3D11_MAPPED_SUBRESOURCE;
typedef enum { D3D11_MAP_READ = 1, D3D11_MAP_WRITE = 2, D3D11_MAP_READ_WRITE = 3, D3D11_MAP_WRITE_DISCARD = 4,
               D3D11_MAP_WRITE_NO_OVERWRITE = 5 } D3D11_MAP;
#define D3D11_MAP_FLAG_DO_NOT_WAIT 0x100000
typedef struct D3D11_BOX { UINT left, top, front, right, bottom, back; } D3D11_BOX;
#define D3D11CalcSubresource(mip, slice, levels) ((mip) + (slice) * (levels))

/* ---- views ---- */
typedef enum {
    D3D11_SRV_DIMENSION_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, D3D11_SRV_DIMENSION_TEXTURE2D,
    D3D11_SRV_DIMENSION_TEXTURE2DARRAY, D3D11_SRV_DIMENSION_TEXTURE2DMS, D3D11_SRV_DIMENSION_TEXTURECUBE,
    D3D11_SRV_DIMENSION_BUFFEREX
} D3D11_SRV_DIMENSION;
#define D3D11_BUFFEREX_SRV_FLAG_RAW 0x1
typedef struct { UINT FirstElement, NumElements; } D3D11_BUFFER_SRV;
typedef struct { UINT FirstElement, NumElements, Flags; } D3D11_BUFFEREX_SRV;
typedef struct { UINT MostDetailedMip, MipLevels; } D3D11_TEX2D_SRV;
typedef struct { UINT MostDetailedMip, MipLevels, FirstArraySlice, ArraySize; } D3D11_TEX2D_ARRAY_SRV;
typedef struct { UINT MostDetailedMip, MipLevels; } D3D11_TEXCUBE_SRV;
typedef struct D3D11_SHADER_RESOURCE_VIEW_DESC {
    DXGI_FORMAT Format; D3D11_SRV_DIMENSION ViewDimension;
    union { D3D11_BUFFER_SRV Buffer; D3D11_BUFFEREX_SRV BufferEx; D3D11_TEX2D_SRV Texture2D;
            D3D11_TEX2D_ARRAY_SRV Texture2DArray; D3D11_TEXCUBE_SRV TextureCube; };
} D3D11_SHADER_RESOURCE_VIEW_DESC;
typedef enum { D3D11_RTV_DIMENSION_UNKNOWN, D3D11_RTV_DIMENSION_TEXTURE2D, D3D11_RTV_DIMENSION_TEXTURE2DMS } D3D11_RTV_DIMENSION;
typedef struct D3D11_RENDER_TARGET_VIEW_DESC {
    DXGI_FORMAT Format; D3D11_RTV_DIMENSION ViewDimension; union { struct { UINT MipSlice; } Texture2D; };
} D3D11_RENDER_TARGET_VIEW_DESC;
typedef enum { D3D11_DSV_DIMENSION_UNKNOWN, D3D11_DSV_DIMENSION_TEXTURE2D, D3D11_DSV_DIMENSION_TEXTURE2DMS } D3D11_DSV_DIMENSION;
typedef struct D3D11_DEPTH_STENCIL_VIEW_DESC {
    DXGI_FORMAT Format; D3D11_DSV_DIMENSION ViewDimension; UINT Flags;
    union { struct { UINT MipSlice; } Texture2D; struct { UINT UnusedField_NothingToDefine; } Texture2DMS; };
} D3D11_DEPTH_STENCIL_VIEW_DESC;
typedef enum { D3D11_UAV_DIMENSION_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER, D3D11_UAV_DIMENSION_TEXTURE2D,
               D3D11_UAV_DIMENSION_TEXTURE2DARRAY } D3D11_UAV_DIMENSION;
typedef struct D3D11_UNORDERED_ACCESS_VIEW_DESC {
    DXGI_FORMAT Format; D3D11_UAV_DIMENSION ViewDimension;
    union { struct { UINT FirstElement, NumElements, Flags; } Buffer; struct { UINT MipSlice; } Texture2D;
            struct { UINT MipSlice, FirstArraySlice, ArraySize; } Texture2DArray; };
} D3D11_UNORDERED_ACCESS_VIEW_DESC;

/* ---- pipeline state ---- */
typedef enum { D3D11_INPUT_PER_VERTEX_DATA, D3D11_INPUT_PER_INSTANCE_DATA } D3D11_INPUT_CLASSIFICATION;
#define D3D11_APPEND_ALIGNED_ELEMENT 0xffffffffu
typedef struct D3D11_INPUT_ELEMENT_DESC {
    LPCSTR SemanticName; UINT SemanticIndex; DXGI_FORMAT Format; UINT InputSlot, AlignedByteOffset;
    D3D11_INPUT_CLASSIFICATION InputSlotClass; UINT InstanceDataStepRate;
} D3D11_INPUT_ELEMENT_DESC;
typedef struct D3D11_SO_DECLARATION_ENTRY {
    UINT Stream; LPCSTR SemanticName; UINT SemanticIndex; BYTE StartComponent, ComponentCount, OutputSlot;
} D3D11_SO_DECLARATION_ENTRY;
#define D3D11_SO_NO_RASTERIZED_STREAM 0xffffffffu

typedef enum {
    D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED = 0, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST = 1, D3D11_PRIMITIVE_TOPOLOGY_LINELIST = 2,
    D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP = 3, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST = 4,
    D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP = 5
} D3D11_PRIMITIVE_TOPOLOGY;

typedef enum {
    D3D11_BLEND_ZERO = 1, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_SRC_ALPHA,
    D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_DEST_COLOR,
    D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_SRC_ALPHA_SAT, D3D11_BLEND_BLEND_FACTOR = 14, D3D11_BLEND_INV_BLEND_FACTOR
} D3D11_BLEND;
typedef enum { D3D11_BLEND_OP_ADD = 1, D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN,
               D3D11_BLEND_OP_MAX } D3D11_BLEND_OP;
enum { D3D11_COLOR_WRITE_ENABLE_RED = 1, D3D11_COLOR_WRITE_ENABLE_GREEN = 2, D3D11_COLOR_WRITE_ENABLE_BLUE = 4,
       D3D11_COLOR_WRITE_ENABLE_ALPHA = 8, D3D11_COLOR_WRITE_ENABLE_ALL = 15 };
typedef struct D3D11_RENDER_TARGET_BLEND_DESC {
    BOOL BlendEnable; D3D11_BLEND SrcBlend, DestBlend; D3D11_BLEND_OP BlendOp;
    D3D11_BLEND SrcBlendAlpha, DestBlendAlpha; D3D11_BLEND_OP BlendOpAlpha; UINT8 RenderTargetWriteMask;
} D3D11_RENDER_TARGET_BLEND_DESC;
typedef struct D3D11_BLEND_DESC {
    BOOL AlphaToCoverageEnable, IndependentBlendEnable; D3D11_RENDER_TARGET_BLEND_DESC RenderTarget[8];
} D3D11_BLEND_DESC;

typedef enum {
    D3D11_COMPARISON_NEVER = 1, D3D11_COMPARISON_LESS, D3D11_COMPARISON_EQUAL, D3D11_COMPARISON_LESS_EQUAL,
    D3D11_COMPARISON_GREATER, D3D11_COMPARISON_NOT_EQUAL, D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_ALWAYS
} D3D11_COMPARISON_FUNC;
typedef enum { D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_DEPTH_WRITE_MASK_ALL } D3D11_DEPTH_WRITE_MASK;
typedef enum {
    D3D11_STENCIL_OP_KEEP = 1, D3D11_STENCIL_OP_ZERO, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR_SAT,
    D3D11_STENCIL_OP_DECR_SAT, D3D11_STENCIL_OP_INVERT, D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_DECR
} D3D11_STENCIL_OP;
typedef struct D3D11_DEPTH_STENCILOP_DESC {
    D3D11_STENCIL_OP StencilFailOp, StencilDepthFailOp, StencilPassOp; D3D11_COMPARISON_FUNC StencilFunc;
} D3D11_DEPTH_STENCILOP_DESC;
typedef struct D3D11_DEPTH_STENCIL_DESC {
    BOOL DepthEnable; D3D11_DEPTH_WRITE_MASK DepthWriteMask; D3D11_COMPARISON_FUNC DepthFunc;
    BOOL StencilEnable; UINT8 StencilReadMask, StencilWriteMask;
    D3D11_DEPTH_STENCILOP_DESC FrontFace, BackFace;
} D3D11_DEPTH_STENCIL_DESC;

typedef enum { D3D11_FILL_WIREFRAME = 2, D3D11_FILL_SOLID = 3 } D3D11_FILL_MODE;
typedef enum { D3D11_CULL_NONE = 1, D3D11_CULL_FRONT, D3D11_CULL_BACK } D3D11_CULL_MODE;
typedef struct D3D11_RASTERIZER_DESC {
    D3D11_FILL_MODE FillMode; D3D11_CULL_MODE CullMode; BOOL FrontCounterClockwise;
    INT DepthBias; FLOAT DepthBiasClamp, SlopeScaledDepthBias;
    BOOL DepthClipEnable, ScissorEnable, MultisampleEnable, AntialiasedLineEnable;
} D3D11_RASTERIZER_DESC;

typedef enum { D3D11_FILTER_TYPE_POINT = 0, D3D11_FILTER_TYPE_LINEAR = 1 } D3D11_FILTER_TYPE;
typedef enum { D3D11_FILTER_REDUCTION_TYPE_STANDARD = 0, D3D11_FILTER_REDUCTION_TYPE_COMPARISON = 1 } D3D11_FILTER_REDUCTION_TYPE;
/* D3D11's own bit layout: min 4-5, mag 2-3, mip 0-1, anisotropic 0x40, comparison 0x80 */
#define D3D11_ENCODE_BASIC_FILTER(min, mag, mip, reduction) \
    ((D3D11_FILTER)((((min) & 3) << 4) | (((mag) & 3) << 2) | ((mip) & 3) | (((reduction) & 3) << 7)))
typedef enum {
    D3D11_FILTER_MIN_MAG_MIP_POINT = 0, D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT = 0x14,
    D3D11_FILTER_MIN_MAG_MIP_LINEAR = 0x15, D3D11_FILTER_ANISOTROPIC = 0x55
} D3D11_FILTER;
typedef enum {
    D3D11_TEXTURE_ADDRESS_WRAP = 1, D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_CLAMP,
    D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_MIRROR_ONCE
} D3D11_TEXTURE_ADDRESS_MODE;
typedef struct D3D11_SAMPLER_DESC {
    D3D11_FILTER Filter; D3D11_TEXTURE_ADDRESS_MODE AddressU, AddressV, AddressW;
    FLOAT MipLODBias; UINT MaxAnisotropy; D3D11_COMPARISON_FUNC ComparisonFunc;
    FLOAT BorderColor[4]; FLOAT MinLOD, MaxLOD;
} D3D11_SAMPLER_DESC;

typedef struct D3D11_VIEWPORT { FLOAT TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth; } D3D11_VIEWPORT;
typedef RECT D3D11_RECT;

enum { D3D11_CLEAR_DEPTH = 1, D3D11_CLEAR_STENCIL = 2 };

/* ---- queries ---- */
typedef enum { D3D11_QUERY_EVENT = 0, D3D11_QUERY_OCCLUSION = 1 } D3D11_QUERY;
typedef struct D3D11_QUERY_DESC { D3D11_QUERY Query; UINT MiscFlags; } D3D11_QUERY_DESC;
#define D3D11_ASYNC_GETDATA_DONOTFLUSH 0x1

/* ---- free functions ---- */
HRESULT D3D11CreateDevice(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                          const D3D_FEATURE_LEVEL *levels, UINT nlevels, UINT sdk, ID3D11Device **device,
                          D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context);
HRESULT CreateDXGIFactory1(REFIID riid, void **factory);

/* ---- methods ---- */
ULONG vkd_AddRef(VkdObject *o);
ULONG vkd_Release(VkdObject *o);
HRESULT vkd_QueryInterface(VkdObject *o, REFIID riid, void **out);
#define VKD_IUNKNOWN(I) \
    /* each interface's AddRef / Release / QueryInterface */
#define ID3D11Device_AddRef(o) vkd_AddRef(o)
#define ID3D11Device_Release(o) vkd_Release(o)
#define ID3D11Device_QueryInterface(o, r, p) vkd_QueryInterface(o, r, p)
#define ID3D11DeviceContext_Release(o) vkd_Release(o)
#define ID3D11Resource_Release(o) vkd_Release(o)
#define ID3D11Resource_QueryInterface(o, r, p) vkd_QueryInterface(o, r, p)
#define ID3D11Buffer_Release(o) vkd_Release(o)
#define ID3D11Texture2D_Release(o) vkd_Release(o)
#define ID3D11Texture2D_AddRef(o) vkd_AddRef(o)
#define ID3D11Texture2D_QueryInterface(o, r, p) vkd_QueryInterface(o, r, p)
#define ID3D11ShaderResourceView_Release(o) vkd_Release(o)
#define ID3D11ShaderResourceView_AddRef(o) vkd_AddRef(o)
#define ID3D11RenderTargetView_Release(o) vkd_Release(o)
#define ID3D11DepthStencilView_Release(o) vkd_Release(o)
#define ID3D11UnorderedAccessView_Release(o) vkd_Release(o)
#define ID3D11VertexShader_Release(o) vkd_Release(o)
#define ID3D11PixelShader_Release(o) vkd_Release(o)
#define ID3D11GeometryShader_Release(o) vkd_Release(o)
#define ID3D11ComputeShader_Release(o) vkd_Release(o)
#define ID3D11InputLayout_Release(o) vkd_Release(o)
#define ID3D11BlendState_Release(o) vkd_Release(o)
#define ID3D11DepthStencilState_Release(o) vkd_Release(o)
#define ID3D11RasterizerState_Release(o) vkd_Release(o)
#define ID3D11SamplerState_Release(o) vkd_Release(o)
#define ID3D11Query_Release(o) vkd_Release(o)
#define ID3D10Blob_Release(o) vkd_Release(o)
#define IDXGIAdapter_Release(o) vkd_Release(o)
#define IDXGIAdapter_QueryInterface(o, r, p) vkd_QueryInterface(o, r, p)
#define IDXGIAdapter1_Release(o) vkd_Release(o)
#define IDXGIAdapter3_Release(o) vkd_Release(o)
#define IDXGIDevice_Release(o) vkd_Release(o)
#define IDXGIFactory1_Release(o) vkd_Release(o)
#define IDXGIFactory1_QueryInterface(o, r, p) vkd_QueryInterface(o, r, p)
#define IDXGIFactory6_Release(o) vkd_Release(o)
#define IDXGIKeyedMutex_Release(o) vkd_Release(o)
#define IDXGIResource_Release(o) vkd_Release(o)

/* blobs */
void *vkd_Blob_GetBufferPointer(ID3D10Blob *b);
SIZE_T vkd_Blob_GetBufferSize(ID3D10Blob *b);
#define ID3D10Blob_GetBufferPointer(b) vkd_Blob_GetBufferPointer(b)
#define ID3D10Blob_GetBufferSize(b) vkd_Blob_GetBufferSize(b)

/* device */
HRESULT vkd_Device_CreateBuffer(ID3D11Device *d, const D3D11_BUFFER_DESC *desc, const D3D11_SUBRESOURCE_DATA *init,
                                ID3D11Buffer **out);
HRESULT vkd_Device_CreateTexture2D(ID3D11Device *d, const D3D11_TEXTURE2D_DESC *desc,
                                   const D3D11_SUBRESOURCE_DATA *init, ID3D11Texture2D **out);
HRESULT vkd_Device_CreateShaderResourceView(ID3D11Device *d, ID3D11Resource *r,
                                            const D3D11_SHADER_RESOURCE_VIEW_DESC *desc,
                                            ID3D11ShaderResourceView **out);
HRESULT vkd_Device_CreateRenderTargetView(ID3D11Device *d, ID3D11Resource *r,
                                          const D3D11_RENDER_TARGET_VIEW_DESC *desc, ID3D11RenderTargetView **out);
HRESULT vkd_Device_CreateDepthStencilView(ID3D11Device *d, ID3D11Resource *r,
                                          const D3D11_DEPTH_STENCIL_VIEW_DESC *desc, ID3D11DepthStencilView **out);
HRESULT vkd_Device_CreateUnorderedAccessView(ID3D11Device *d, ID3D11Resource *r,
                                             const D3D11_UNORDERED_ACCESS_VIEW_DESC *desc,
                                             ID3D11UnorderedAccessView **out);
HRESULT vkd_Device_CreateVertexShader(ID3D11Device *d, const void *code, SIZE_T n, void *linkage,
                                      ID3D11VertexShader **out);
HRESULT vkd_Device_CreatePixelShader(ID3D11Device *d, const void *code, SIZE_T n, void *linkage,
                                     ID3D11PixelShader **out);
HRESULT vkd_Device_CreateGeometryShader(ID3D11Device *d, const void *code, SIZE_T n, void *linkage,
                                        ID3D11GeometryShader **out);
HRESULT vkd_Device_CreateGeometryShaderWithStreamOutput(ID3D11Device *d, const void *code, SIZE_T n,
                                                        const D3D11_SO_DECLARATION_ENTRY *decl, UINT ndecl,
                                                        const UINT *strides, UINT nstrides, UINT rasterized,
                                                        void *linkage, ID3D11GeometryShader **out);
HRESULT vkd_Device_CreateComputeShader(ID3D11Device *d, const void *code, SIZE_T n, void *linkage,
                                       ID3D11ComputeShader **out);
HRESULT vkd_Device_CreateInputLayout(ID3D11Device *d, const D3D11_INPUT_ELEMENT_DESC *el, UINT n,
                                     const void *code, SIZE_T ncode, ID3D11InputLayout **out);
HRESULT vkd_Device_CreateBlendState(ID3D11Device *d, const D3D11_BLEND_DESC *desc, ID3D11BlendState **out);
HRESULT vkd_Device_CreateDepthStencilState(ID3D11Device *d, const D3D11_DEPTH_STENCIL_DESC *desc,
                                           ID3D11DepthStencilState **out);
HRESULT vkd_Device_CreateRasterizerState(ID3D11Device *d, const D3D11_RASTERIZER_DESC *desc,
                                         ID3D11RasterizerState **out);
HRESULT vkd_Device_CreateSamplerState(ID3D11Device *d, const D3D11_SAMPLER_DESC *desc, ID3D11SamplerState **out);
HRESULT vkd_Device_CreateQuery(ID3D11Device *d, const D3D11_QUERY_DESC *desc, ID3D11Query **out);
HRESULT vkd_Device_CheckMultisampleQualityLevels(ID3D11Device *d, DXGI_FORMAT f, UINT samples, UINT *levels);
HRESULT vkd_Device_GetDeviceRemovedReason(ID3D11Device *d);
D3D_FEATURE_LEVEL vkd_Device_GetFeatureLevel(ID3D11Device *d);
#define ID3D11Device_CreateBuffer vkd_Device_CreateBuffer
#define ID3D11Device_CreateTexture2D vkd_Device_CreateTexture2D
#define ID3D11Device_CreateShaderResourceView vkd_Device_CreateShaderResourceView
#define ID3D11Device_CreateRenderTargetView vkd_Device_CreateRenderTargetView
#define ID3D11Device_CreateDepthStencilView vkd_Device_CreateDepthStencilView
#define ID3D11Device_CreateUnorderedAccessView vkd_Device_CreateUnorderedAccessView
#define ID3D11Device_CreateVertexShader vkd_Device_CreateVertexShader
#define ID3D11Device_CreatePixelShader vkd_Device_CreatePixelShader
#define ID3D11Device_CreateGeometryShader vkd_Device_CreateGeometryShader
#define ID3D11Device_CreateGeometryShaderWithStreamOutput vkd_Device_CreateGeometryShaderWithStreamOutput
#define ID3D11Device_CreateComputeShader vkd_Device_CreateComputeShader
#define ID3D11Device_CreateInputLayout vkd_Device_CreateInputLayout
#define ID3D11Device_CreateBlendState vkd_Device_CreateBlendState
#define ID3D11Device_CreateDepthStencilState vkd_Device_CreateDepthStencilState
#define ID3D11Device_CreateRasterizerState vkd_Device_CreateRasterizerState
#define ID3D11Device_CreateSamplerState vkd_Device_CreateSamplerState
#define ID3D11Device_CreateQuery vkd_Device_CreateQuery
#define ID3D11Device_CheckMultisampleQualityLevels vkd_Device_CheckMultisampleQualityLevels
#define ID3D11Device_GetDeviceRemovedReason vkd_Device_GetDeviceRemovedReason
#define ID3D11Device_GetFeatureLevel vkd_Device_GetFeatureLevel

/* resources and views */
void vkd_Texture2D_GetDesc(ID3D11Texture2D *t, D3D11_TEXTURE2D_DESC *desc);
void vkd_SRV_GetResource(ID3D11ShaderResourceView *v, ID3D11Resource **out);
void vkd_SRV_GetDesc(ID3D11ShaderResourceView *v, D3D11_SHADER_RESOURCE_VIEW_DESC *desc);
#define ID3D11Texture2D_GetDesc vkd_Texture2D_GetDesc
#define ID3D11ShaderResourceView_GetResource vkd_SRV_GetResource
#define ID3D11ShaderResourceView_GetDesc vkd_SRV_GetDesc

/* immediate context */
void vkd_Ctx_IASetInputLayout(ID3D11DeviceContext *c, ID3D11InputLayout *il);
void vkd_Ctx_IASetPrimitiveTopology(ID3D11DeviceContext *c, D3D11_PRIMITIVE_TOPOLOGY t);
void vkd_Ctx_IASetVertexBuffers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11Buffer *const *b,
                                const UINT *strides, const UINT *offsets);
void vkd_Ctx_IASetIndexBuffer(ID3D11DeviceContext *c, ID3D11Buffer *b, DXGI_FORMAT f, UINT offset);
void vkd_Ctx_VSSetShader(ID3D11DeviceContext *c, ID3D11VertexShader *s, void *ci, UINT n);
void vkd_Ctx_PSSetShader(ID3D11DeviceContext *c, ID3D11PixelShader *s, void *ci, UINT n);
void vkd_Ctx_GSSetShader(ID3D11DeviceContext *c, ID3D11GeometryShader *s, void *ci, UINT n);
void vkd_Ctx_CSSetShader(ID3D11DeviceContext *c, ID3D11ComputeShader *s, void *ci, UINT n);
void vkd_Ctx_VSSetConstantBuffers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11Buffer *const *b);
void vkd_Ctx_PSSetConstantBuffers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11Buffer *const *b);
void vkd_Ctx_GSSetConstantBuffers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11Buffer *const *b);
void vkd_Ctx_CSSetConstantBuffers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11Buffer *const *b);
void vkd_Ctx_VSSetShaderResources(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11ShaderResourceView *const *v);
void vkd_Ctx_PSSetShaderResources(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11ShaderResourceView *const *v);
void vkd_Ctx_CSSetShaderResources(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11ShaderResourceView *const *v);
void vkd_Ctx_PSGetShaderResources(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11ShaderResourceView **v);
void vkd_Ctx_PSSetSamplers(ID3D11DeviceContext *c, UINT first, UINT n, ID3D11SamplerState *const *s);
void vkd_Ctx_CSSetUnorderedAccessViews(ID3D11DeviceContext *c, UINT first, UINT n,
                                       ID3D11UnorderedAccessView *const *v, const UINT *counts);
void vkd_Ctx_SOSetTargets(ID3D11DeviceContext *c, UINT n, ID3D11Buffer *const *b, const UINT *offsets);
void vkd_Ctx_RSSetState(ID3D11DeviceContext *c, ID3D11RasterizerState *s);
void vkd_Ctx_RSSetViewports(ID3D11DeviceContext *c, UINT n, const D3D11_VIEWPORT *v);
void vkd_Ctx_RSGetViewports(ID3D11DeviceContext *c, UINT *n, D3D11_VIEWPORT *v);
void vkd_Ctx_RSSetScissorRects(ID3D11DeviceContext *c, UINT n, const D3D11_RECT *r);
void vkd_Ctx_OMSetRenderTargets(ID3D11DeviceContext *c, UINT n, ID3D11RenderTargetView *const *rtv,
                                ID3D11DepthStencilView *dsv);
void vkd_Ctx_OMGetRenderTargets(ID3D11DeviceContext *c, UINT n, ID3D11RenderTargetView **rtv,
                                ID3D11DepthStencilView **dsv);
void vkd_Ctx_OMSetBlendState(ID3D11DeviceContext *c, ID3D11BlendState *s, const FLOAT factor[4], UINT mask);
void vkd_Ctx_OMSetDepthStencilState(ID3D11DeviceContext *c, ID3D11DepthStencilState *s, UINT ref);
void vkd_Ctx_Draw(ID3D11DeviceContext *c, UINT n, UINT first);
void vkd_Ctx_DrawIndexed(ID3D11DeviceContext *c, UINT n, UINT first, INT base);
void vkd_Ctx_Dispatch(ID3D11DeviceContext *c, UINT x, UINT y, UINT z);
void vkd_Ctx_ClearRenderTargetView(ID3D11DeviceContext *c, ID3D11RenderTargetView *v, const FLOAT rgba[4]);
void vkd_Ctx_ClearDepthStencilView(ID3D11DeviceContext *c, ID3D11DepthStencilView *v, UINT flags, FLOAT depth,
                                   UINT8 stencil);
HRESULT vkd_Ctx_Map(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub, D3D11_MAP type, UINT flags,
                    D3D11_MAPPED_SUBRESOURCE *m);
void vkd_Ctx_Unmap(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub);
void vkd_Ctx_UpdateSubresource(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub, const D3D11_BOX *box,
                               const void *data, UINT pitch, UINT slice);
void vkd_Ctx_CopyResource(ID3D11DeviceContext *c, ID3D11Resource *dst, ID3D11Resource *src);
void vkd_Ctx_CopySubresourceRegion(ID3D11DeviceContext *c, ID3D11Resource *dst, UINT dsub, UINT x, UINT y, UINT z,
                                   ID3D11Resource *src, UINT ssub, const D3D11_BOX *box);
void vkd_Ctx_ResolveSubresource(ID3D11DeviceContext *c, ID3D11Resource *dst, UINT dsub, ID3D11Resource *src,
                                UINT ssub, DXGI_FORMAT f);
void vkd_Ctx_GenerateMips(ID3D11DeviceContext *c, ID3D11ShaderResourceView *v);
void vkd_Ctx_Begin(ID3D11DeviceContext *c, ID3D11Asynchronous *q);
void vkd_Ctx_End(ID3D11DeviceContext *c, ID3D11Asynchronous *q);
HRESULT vkd_Ctx_GetData(ID3D11DeviceContext *c, ID3D11Asynchronous *q, void *data, UINT size, UINT flags);
void vkd_Ctx_Flush(ID3D11DeviceContext *c);
#define ID3D11DeviceContext_IASetInputLayout vkd_Ctx_IASetInputLayout
#define ID3D11DeviceContext_IASetPrimitiveTopology vkd_Ctx_IASetPrimitiveTopology
#define ID3D11DeviceContext_IASetVertexBuffers vkd_Ctx_IASetVertexBuffers
#define ID3D11DeviceContext_IASetIndexBuffer vkd_Ctx_IASetIndexBuffer
#define ID3D11DeviceContext_VSSetShader vkd_Ctx_VSSetShader
#define ID3D11DeviceContext_PSSetShader vkd_Ctx_PSSetShader
#define ID3D11DeviceContext_GSSetShader vkd_Ctx_GSSetShader
#define ID3D11DeviceContext_CSSetShader vkd_Ctx_CSSetShader
#define ID3D11DeviceContext_VSSetConstantBuffers vkd_Ctx_VSSetConstantBuffers
#define ID3D11DeviceContext_PSSetConstantBuffers vkd_Ctx_PSSetConstantBuffers
#define ID3D11DeviceContext_GSSetConstantBuffers vkd_Ctx_GSSetConstantBuffers
#define ID3D11DeviceContext_CSSetConstantBuffers vkd_Ctx_CSSetConstantBuffers
#define ID3D11DeviceContext_VSSetShaderResources vkd_Ctx_VSSetShaderResources
#define ID3D11DeviceContext_PSSetShaderResources vkd_Ctx_PSSetShaderResources
#define ID3D11DeviceContext_CSSetShaderResources vkd_Ctx_CSSetShaderResources
#define ID3D11DeviceContext_PSGetShaderResources vkd_Ctx_PSGetShaderResources
#define ID3D11DeviceContext_PSSetSamplers vkd_Ctx_PSSetSamplers
#define ID3D11DeviceContext_CSSetUnorderedAccessViews vkd_Ctx_CSSetUnorderedAccessViews
#define ID3D11DeviceContext_SOSetTargets vkd_Ctx_SOSetTargets
#define ID3D11DeviceContext_RSSetState vkd_Ctx_RSSetState
#define ID3D11DeviceContext_RSSetViewports vkd_Ctx_RSSetViewports
#define ID3D11DeviceContext_RSGetViewports vkd_Ctx_RSGetViewports
#define ID3D11DeviceContext_RSSetScissorRects vkd_Ctx_RSSetScissorRects
#define ID3D11DeviceContext_OMSetRenderTargets vkd_Ctx_OMSetRenderTargets
#define ID3D11DeviceContext_OMGetRenderTargets vkd_Ctx_OMGetRenderTargets
#define ID3D11DeviceContext_OMSetBlendState vkd_Ctx_OMSetBlendState
#define ID3D11DeviceContext_OMSetDepthStencilState vkd_Ctx_OMSetDepthStencilState
#define ID3D11DeviceContext_Draw vkd_Ctx_Draw
#define ID3D11DeviceContext_DrawIndexed vkd_Ctx_DrawIndexed
#define ID3D11DeviceContext_Dispatch vkd_Ctx_Dispatch
#define ID3D11DeviceContext_ClearRenderTargetView vkd_Ctx_ClearRenderTargetView
#define ID3D11DeviceContext_ClearDepthStencilView vkd_Ctx_ClearDepthStencilView
#define ID3D11DeviceContext_Map vkd_Ctx_Map
#define ID3D11DeviceContext_Unmap vkd_Ctx_Unmap
#define ID3D11DeviceContext_UpdateSubresource vkd_Ctx_UpdateSubresource
#define ID3D11DeviceContext_CopyResource vkd_Ctx_CopyResource
#define ID3D11DeviceContext_CopySubresourceRegion vkd_Ctx_CopySubresourceRegion
#define ID3D11DeviceContext_ResolveSubresource vkd_Ctx_ResolveSubresource
#define ID3D11DeviceContext_GenerateMips vkd_Ctx_GenerateMips
#define ID3D11DeviceContext_Begin vkd_Ctx_Begin
#define ID3D11DeviceContext_End vkd_Ctx_End
#define ID3D11DeviceContext_GetData vkd_Ctx_GetData
#define ID3D11DeviceContext_Flush vkd_Ctx_Flush

/* DXGI: one software-free adapter that describes the Vulkan device */
HRESULT vkd_Factory1_EnumAdapters1(IDXGIFactory1 *f, UINT i, IDXGIAdapter1 **out);
HRESULT vkd_Factory6_EnumAdapterByGpuPreference(IDXGIFactory6 *f, UINT i, DXGI_GPU_PREFERENCE p, REFIID riid,
                                                void **out);
HRESULT vkd_Adapter_GetDesc(IDXGIAdapter *a, DXGI_ADAPTER_DESC *d);
HRESULT vkd_Adapter1_GetDesc1(IDXGIAdapter1 *a, DXGI_ADAPTER_DESC1 *d);
HRESULT vkd_Adapter_CheckInterfaceSupport(IDXGIAdapter *a, REFIID riid, LARGE_INTEGER *version);
HRESULT vkd_Adapter3_QueryVideoMemoryInfo(IDXGIAdapter3 *a, UINT node, DXGI_MEMORY_SEGMENT_GROUP g,
                                          DXGI_QUERY_VIDEO_MEMORY_INFO *info);
HRESULT vkd_DXGIDevice_GetAdapter(IDXGIDevice *d, IDXGIAdapter **out);
HRESULT vkd_KeyedMutex_AcquireSync(IDXGIKeyedMutex *m, UINT64 key, DWORD ms);
HRESULT vkd_KeyedMutex_ReleaseSync(IDXGIKeyedMutex *m, UINT64 key);
HRESULT vkd_Resource_GetSharedHandle(IDXGIResource *r, HANDLE *h);
#define IDXGIFactory1_EnumAdapters1 vkd_Factory1_EnumAdapters1
#define IDXGIFactory6_EnumAdapterByGpuPreference vkd_Factory6_EnumAdapterByGpuPreference
#define IDXGIAdapter_GetDesc vkd_Adapter_GetDesc
#define IDXGIAdapter1_GetDesc1 vkd_Adapter1_GetDesc1
#define IDXGIAdapter_CheckInterfaceSupport vkd_Adapter_CheckInterfaceSupport
#define IDXGIAdapter3_QueryVideoMemoryInfo vkd_Adapter3_QueryVideoMemoryInfo
#define IDXGIDevice_GetAdapter vkd_DXGIDevice_GetAdapter
#define IDXGIKeyedMutex_AcquireSync vkd_KeyedMutex_AcquireSync
#define IDXGIKeyedMutex_ReleaseSync vkd_KeyedMutex_ReleaseSync
#define IDXGIResource_GetSharedHandle vkd_Resource_GetSharedHandle

#ifdef __cplusplus
}
#endif
#endif
