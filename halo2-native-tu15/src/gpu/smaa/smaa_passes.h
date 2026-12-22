/* The SMAA shader's text with our side of its hooks: shared by smaa.c (D3D11) and vk/vk_smaa.c (Vulkan). */
#ifndef H2_SMAA_PASSES_H
#define H2_SMAA_PASSES_H
#include <stdlib.h>
#include <string.h>
#include "smaa_hlsl.h"

static char *s_src_text;             /* the shader source with the preset, built once */
static size_t s_src_len;

/* Our side of SMAA's "custom shading language" hooks: fixed sampler slots, so binding never
 * depends on which samplers a pass happens to use. */
static const char s_head[] =
    "#define SMAA_CUSTOM_SL 1\n"
    "#define SMAA_RT_METRICS g_rt\n"
    "cbuffer SmaaCB : register(b0) { float4 g_rt; };\n"
    "SamplerState LinearSampler : register(s0);\n"
    "SamplerState PointSampler : register(s1);\n"
    "#define SMAATexture2D(tex) Texture2D tex\n"
    "#define SMAATexturePass2D(tex) tex\n"
    "#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(LinearSampler, coord, 0)\n"
    "#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(PointSampler, coord, 0)\n"
    "#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(LinearSampler, coord, 0, offset)\n"
    "#define SMAASample(tex, coord) tex.Sample(LinearSampler, coord)\n"
    "#define SMAASamplePoint(tex, coord) tex.Sample(PointSampler, coord)\n"
    "#define SMAASampleOffset(tex, coord, offset) tex.Sample(LinearSampler, coord, offset)\n"
    "#define SMAAGather(tex, coord) tex.Gather(LinearSampler, coord, 0)\n"
    "#define SMAA_FLATTEN [flatten]\n"
    "#define SMAA_BRANCH [branch]\n";

static const char s_tail[] =
    "\nTexture2D colorTex : register(t0);\n"
    "Texture2D edgesTex : register(t1);\n"
    "Texture2D areaTex : register(t2);\n"
    "Texture2D searchTex : register(t3);\n"
    "Texture2D blendTex : register(t4);\n"
    "float4 fs_pos(uint id, out float2 uv) {\n"
    "  uv = float2((id << 1) & 2, id & 2);\n"
    "  return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);\n"
    "}\n"
    "struct VE { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float4 o0 : TEXCOORD1; float4 o1 : TEXCOORD2; float4 o2 : TEXCOORD3; };\n"
    "VE edge_vs(uint id : SV_VertexID) {\n"
    "  VE o; float4 off[3]; o.pos = fs_pos(id, o.uv);\n"
    "  SMAAEdgeDetectionVS(o.uv, off); o.o0 = off[0]; o.o1 = off[1]; o.o2 = off[2]; return o;\n"
    "}\n"
    "float2 edge_ps(VE i) : SV_TARGET {\n"
    "  float4 off[3] = { i.o0, i.o1, i.o2 };\n"
    "  return SMAALumaEdgeDetectionPS(i.uv, off, colorTex);\n"
    "}\n"
    "struct VW { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float2 pix : TEXCOORD1; float4 o0 : TEXCOORD2; float4 o1 : TEXCOORD3; float4 o2 : TEXCOORD4; };\n"
    "VW weight_vs(uint id : SV_VertexID) {\n"
    "  VW o; float4 off[3]; o.pos = fs_pos(id, o.uv);\n"
    "  SMAABlendingWeightCalculationVS(o.uv, o.pix, off); o.o0 = off[0]; o.o1 = off[1]; o.o2 = off[2]; return o;\n"
    "}\n"
    "float4 weight_ps(VW i) : SV_TARGET {\n"
    "  float4 off[3] = { i.o0, i.o1, i.o2 };\n"
    "  return SMAABlendingWeightCalculationPS(i.uv, i.pix, off, edgesTex, areaTex, searchTex, float4(0, 0, 0, 0));\n"
    "}\n"
    "struct VN { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float4 o : TEXCOORD1; };\n"
    "VN blend_vs(uint id : SV_VertexID) {\n"
    "  VN o; o.pos = fs_pos(id, o.uv); SMAANeighborhoodBlendingVS(o.uv, o.o); return o;\n"
    "}\n"
    "float4 blend_ps(VN i) : SV_TARGET {\n"
    "  return float4(SMAANeighborhoodBlendingPS(i.uv, i.o, colorTex, blendTex).rgb, 1);\n"
    "}\n";

static const char *preset_define(void)
{
    const char *p = getenv("RECOMP_GPU_SMAA_PRESET");
    if (p && !_stricmp(p, "low")) return "#define SMAA_PRESET_LOW 1\n";
    if (p && !_stricmp(p, "medium")) return "#define SMAA_PRESET_MEDIUM 1\n";
    if (p && !_stricmp(p, "ultra")) return "#define SMAA_PRESET_ULTRA 1\n";
    return "#define SMAA_PRESET_HIGH 1\n";
}

static int build_source(void)
{
    const char *preset = preset_define();
    size_t a = strlen(preset), b = sizeof s_head - 1, c = sizeof smaa_hlsl_src, d = sizeof s_tail - 1;
    if (s_src_text)
        return 1;
    s_src_text = (char *)malloc(a + b + c + d + 1);
    if (!s_src_text)
        return 0;
    memcpy(s_src_text, preset, a);
    memcpy(s_src_text + a, s_head, b);
    memcpy(s_src_text + a + b, smaa_hlsl_src, c);
    memcpy(s_src_text + a + b + c, s_tail, d);
    s_src_len = a + b + c + d;
    s_src_text[s_src_len] = 0;
    return 1;
}
#endif
