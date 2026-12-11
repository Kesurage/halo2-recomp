/*
 * D3DCompile for the Vulkan build: HLSL to SPIR-V with glslang's HLSL front end.
 *
 * The renderer's shaders are generated HLSL (rc_hlsl.c, vsh_hlsl.c) plus a few
 * fixed ones (FXAA, SMAA, the scale blits). glslang compiles all of them; this
 * file adds what D3D11 does implicitly and Vulkan does not:
 *
 *  - Stages link by semantic in D3D11 and by location in Vulkan. Every
 *    varying is given the location its semantic has in one table shared by all
 *    shaders, so a vertex shader's TEXCOORD0 meets the pixel shader's TEXCOORD0
 *    whatever order the two structs declare them in.
 *  - Registers become bindings: b<n>, s<n>, t<n>, u<n> of each stage land in
 *    that stage's own range (VKD_BIND_*), so one push-descriptor set serves a
 *    whole pipeline.
 *  - SV_ClipDistance becomes an ordinary varying when the device has no clip
 *    distances (Mali-G57): see VKD_CLIP_SEMANTIC.
 *
 * The blob D3DCompile returns is a VkdShaderBlob: a small header with what the
 * device code needs to know (stage, vertex inputs, descriptor bindings) and
 * the SPIR-V.
 */
#include <glslang/Public/ShaderLang.h>
#ifdef VKD_SHADERC
/* Android: glslang from the NDK's shaderc sources, whose default limits live in shaderc_util */
#include <libshaderc_util/resources.h>
static const TBuiltInResource *GetDefaultResources() { return &shaderc_util::kDefaultTBuiltInResource; }
#else
#include <glslang/Public/ResourceLimits.h>
#endif
#include <SPIRV/GlslangToSpv.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <mutex>

#include "vk_shader.h"

namespace {

std::mutex g_lock;          /* glslang's global state; and the semantic table */
bool g_init;
int g_clip_emulate = -1;    /* set by the device: 1 when it has no shaderClipDistance */

/* One location per varying semantic, shared by every shader. */
/* Fixed locations for every varying the renderer's shaders use, so a shader compiled in one run (the shader
 * cache, data/shader-cache) agrees with one compiled in another. Handed out first-come, a cached vertex shader
 * and a fresh pixel shader disagreed and the screen stayed grey (2026-12-10). Others are added after these. */
std::vector<std::string> g_semantics = {
    "COLOR0", "COLOR1", "FOG0", "FOG1", "TEXCOORD0", "TEXCOORD1", "TEXCOORD2", "TEXCOORD3", "TEXCOORD4",
    "TEXCOORD5", "TEXCOORD6", "TEXCOORD7", "TRIA0", "TRIB0", "TRIC0", "BCOLOR0", "BCOLOR1", "VKDCLIP0",
    "POSITION0", "NORMAL0", "VKDPOS0",
};

int semantic_location(const char *name)
{
    std::string s(name);
    for (auto &c : s) c = (char)toupper((unsigned char)c);
    if (!s.empty() && !isdigit((unsigned char)s.back()))
        s += "0";                      /* TEXCOORD == TEXCOORD0 */
    for (size_t i = 0; i < g_semantics.size(); i++)
        if (g_semantics[i] == s) return (int)i;
    g_semantics.push_back(s);
    if (g_semantics.size() > 30)
        fprintf(stderr, "[VKD] warning: %zu varying semantics in use (device limit is about 32)\n",
                g_semantics.size());
    return (int)g_semantics.size() - 1;
}

EShLanguage stage_of(const char *target, uint32_t *stage)
{
    switch (target[0]) {
    case 'v': *stage = VKD_STAGE_VS; return EShLangVertex;
    case 'p': *stage = VKD_STAGE_PS; return EShLangFragment;
    case 'g': *stage = VKD_STAGE_GS; return EShLangGeometry;
    default:  *stage = VKD_STAGE_CS; return EShLangCompute;
    }
}

std::string replace_all(std::string s, const std::string &from, const std::string &to)
{
    size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        s.replace(at, from.size(), to);
        at += to.size();
    }
    return s;
}

/*
 * Clip distances on a device without them: the vertex program's SV_ClipDistance0 (w, the near plane and the
 * z range, vsh_hlsl.c) becomes the varying VKDCLIP0, and the combiner pixel shader (rc_hlsl.c) discards where
 * any of it is negative. A vertex shader that writes no clip distances (the screen-space one) writes 1s, so
 * the pixel shader always has the input.
 */
void emulate_clip(std::string &text, uint32_t stage)
{
    static const std::string vs_struct = "struct VSOut { float4 p : SV_Position;";
    static const std::string ps_struct = "struct PSIn { float4 p : SV_Position; float4 d0 : COLOR0;";
    static const std::string field = " float4 vkdclip : " VKD_CLIP_SEMANTIC ";";
    text = replace_all(text, "SV_ClipDistance0", VKD_CLIP_SEMANTIC);
    if (stage == VKD_STAGE_VS && text.find(VKD_CLIP_SEMANTIC) == std::string::npos) {
        size_t at = text.find(vs_struct), init = text.find("VSOut o;");
        if (at == std::string::npos || init == std::string::npos) return;
        text.insert(init + 8, " o.vkdclip = float4(1.0, 1.0, 1.0, 1.0);");
        text.insert(at + vs_struct.size(), field);
    } else if (stage == VKD_STAGE_PS) {
        size_t at = text.find(ps_struct), entry = text.find("ps_main(");
        size_t body = entry == std::string::npos ? entry : text.find('{', entry);
        if (at == std::string::npos || body == std::string::npos) return;
        text.insert(body + 1, " if (any(i.vkdclip < 0.0)) discard;");
        text.insert(at + ps_struct.size(), field);
    }
}

/* ---- SPIR-V walking ---- */
enum {
    OpName = 5, OpMemberName = 6, OpEntryPoint = 15, OpTypeVoid = 19, OpTypeImage = 25, OpTypeSampler = 26,
    OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32,
    OpVariable = 59, OpDecorate = 71, OpDecorateString = 5632, OpConstant = 43
};
enum { DecBlock = 2, DecBufferBlock = 3, DecBuiltIn = 11, DecLocation = 30, DecBinding = 33,
       DecDescriptorSet = 34, DecUserSemantic = 5635 };
enum { SCUniformConstant = 0, SCInput = 1, SCUniform = 2, SCOutput = 3, SCStorageBuffer = 12 };

struct Spv {
    std::vector<uint32_t> &w;
    explicit Spv(std::vector<uint32_t> &words) : w(words) {}
    template <class F> void each(F f)
    {
        for (size_t i = 5; i < w.size();) {
            uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
            if (!n) break;
            f(i, op, n);
            i += n;
        }
    }
};

const char *spv_string(const std::vector<uint32_t> &w, size_t at)
{
    return (const char *)&w[at];
}

/* Removes the SPV_GOOGLE_hlsl_functionality1 / SPV_GOOGLE_user_type extensions and their decorations (semantic
 * names, user types, counter buffers) once fix_and_reflect has read them: the device does not enable the
 * matching Vulkan extensions, so they must not reach it. */
static void strip_google_hlsl(std::vector<uint32_t> &w)
{
    std::vector<uint32_t> out(w.begin(), w.begin() + 5);
    for (size_t i = 5; i < w.size();) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) { out.insert(out.end(), w.begin() + i, w.end()); break; }
        bool drop = false;
        if (op == 10 /* OpExtension */) {
            const char *e = (const char *)&w[i + 1];
            drop = !strcmp(e, "SPV_GOOGLE_hlsl_functionality1") || !strcmp(e, "SPV_GOOGLE_user_type");
        } else if (op == 5632 /* OpDecorateString */ && n >= 3) {
            drop = w[i + 2] == 5635 || w[i + 2] == 5636;            /* UserSemantic, UserTypeGOOGLE */
        } else if (op == 5633 /* OpMemberDecorateString */ && n >= 4) {
            drop = w[i + 3] == 5635 || w[i + 3] == 5636;
        } else if (op == 332 /* OpDecorateId */ && n >= 3) {
            drop = w[i + 2] == 5634;                                /* HlslCounterBufferGOOGLE */
        }
        if (!drop) out.insert(out.end(), w.begin() + i, w.begin() + i + n);
        i += n;
    }
    w.swap(out);
}

/* A geometry shader's inputs take the interpolation (Flat, NoPerspective, Centroid, Sample) of its output with the
 * same semantic, which is what the vertex shader before it writes. glslang drops it from geometry-shader inputs (it
 * means nothing there), but the Adreno 6xx Vulkan 1.1 driver links stages as OpenGL ES does, where it must match
 * across each boundary: without it every pipeline with a geometry shader failed ("Failed to link shaders",
 * VK_ERROR_UNKNOWN; moto g 5G 2023, 2026-12-10). Run before the semantic strings are stripped. */
void gs_match_interpolation(std::vector<uint32_t> &w)
{
    Spv spv(w);
    uint32_t bound = w[3];
    std::vector<const char *> sem(bound, nullptr);
    std::vector<uint32_t> sc(bound, 0xFFFFFFFFu), interp(bound, 0);   /* bit per decoration */
    size_t last_dec = 0;
    static const uint32_t decs[4] = { 13 /* NoPerspective */, 14 /* Flat */, 16 /* Centroid */, 17 /* Sample */ };
    spv.each([&](size_t i, uint32_t op, uint32_t n) {
        (void)n;
        if (op == OpDecorate || op == OpDecorateString || op == 72 /* OpMemberDecorate */ || op == 5633) last_dec = i + n;
        if (op == OpDecorate) {
            for (int k = 0; k < 4; k++) if (w[i + 2] == decs[k]) interp[w[i + 1]] |= 1u << k;
        } else if (op == OpDecorateString && w[i + 2] == DecUserSemantic) {
            sem[w[i + 1]] = spv_string(w, i + 3);
        } else if (op == OpVariable) {
            sc[w[i + 2]] = w[i + 3];
        }
    });
    if (!last_dec) return;
    std::vector<uint32_t> add;
    for (uint32_t in = 0; in < bound; in++) {
        if (sc[in] != SCInput || !sem[in]) continue;
        for (uint32_t out = 0; out < bound; out++) {
            if (sc[out] != SCOutput || !sem[out] || strcmp(sem[in], sem[out])) continue;
            for (int k = 0; k < 4; k++)
                if ((interp[out] >> k & 1) && !(interp[in] >> k & 1)) {
                    add.push_back(3u << 16 | OpDecorate);
                    add.push_back(in);
                    add.push_back(decs[k]);
                }
            break;
        }
    }
    if (!add.empty()) w.insert(w.begin() + last_dec, add.begin(), add.end());
}

/* Gives every varying the location of its semantic; records vertex inputs and descriptor bindings. */
bool fix_and_reflect(std::vector<uint32_t> &w, uint32_t stage, VkdShaderInfo *info, std::string &err, bool glsl)
{
    Spv spv(w);
    struct Var { uint32_t type = 0, sc = 0; int builtin = 0, binding = -1; const char *sem = nullptr;
                 size_t loc_word = 0; bool is_var = false; };
    uint32_t bound = w[3];
    std::vector<Var> v(bound);
    std::vector<uint32_t> type_op(bound), type_a(bound), type_b(bound), type_c(bound);
    std::vector<int> block(bound), bufblock(bound);
    std::vector<uint32_t> const_val(bound);

    spv.each([&](size_t i, uint32_t op, uint32_t n) {
        switch (op) {
        case OpDecorate:
            if (w[i + 2] == DecBuiltIn) v[w[i + 1]].builtin = 1;
            else if (w[i + 2] == DecLocation) v[w[i + 1]].loc_word = i + 3;
            else if (w[i + 2] == DecBinding) v[w[i + 1]].binding = (int)w[i + 3];
            else if (w[i + 2] == DecBlock) block[w[i + 1]] = 1;
            else if (w[i + 2] == DecBufferBlock) bufblock[w[i + 1]] = 1;
            break;
        case OpDecorateString:
            if (w[i + 2] == DecUserSemantic) v[w[i + 1]].sem = spv_string(w, i + 3);
            break;
        case OpVariable:
            v[w[i + 2]].type = w[i + 1];
            v[w[i + 2]].sc = w[i + 3];
            v[w[i + 2]].is_var = true;
            break;
        case OpTypeImage:      /* result, sampled type, dim, depth, arrayed, ms, sampled, format */
            type_op[w[i + 1]] = op; type_a[w[i + 1]] = w[i + 3]; type_b[w[i + 1]] = w[i + 7];
            break;
        case OpTypePointer:
            type_op[w[i + 1]] = op; type_a[w[i + 1]] = w[i + 3]; type_b[w[i + 1]] = w[i + 2];
            break;
        case OpTypeArray:
            type_op[w[i + 1]] = op; type_a[w[i + 1]] = w[i + 2]; type_c[w[i + 1]] = w[i + 3];
            break;
        case OpTypeRuntimeArray:
            type_op[w[i + 1]] = op; type_a[w[i + 1]] = w[i + 2];
            break;
        case OpTypeSampler: case OpTypeSampledImage: case OpTypeStruct:
            type_op[w[i + 1]] = op;
            break;
        case OpConstant:
            if (n >= 4) const_val[w[i + 2]] = w[i + 3];
            break;
        default:
            break;
        }
    });

    info->ninputs = 0;
    info->nbindings = 0;
    for (uint32_t id = 0; id < bound; id++) {
        Var &x = v[id];
        if (!x.is_var) continue;
        if ((x.sc == SCInput || x.sc == SCOutput) && !x.builtin && x.loc_word) {
            if (!x.sem && glsl) continue;          /* GLSL: its own locations, written to the shared table */
            if (!x.sem) { err = "a varying without a semantic"; return false; }
            if (stage == VKD_STAGE_VS && x.sc == SCInput) {
                if (info->ninputs >= VKD_MAX_INPUTS) { err = "too many vertex inputs"; return false; }
                VkdShaderInput &in = info->inputs[info->ninputs++];
                snprintf(in.semantic, sizeof in.semantic, "%s", x.sem);
                in.location = w[x.loc_word];
            } else if (stage == VKD_STAGE_PS && x.sc == SCOutput) {
                /* SV_Target<n> keeps the location glslang gave it */
            } else {
                w[x.loc_word] = (uint32_t)semantic_location(x.sem);
            }
            continue;
        }
        if (x.binding < 0 || !(x.sc == SCUniformConstant || x.sc == SCUniform || x.sc == SCStorageBuffer))
            continue;
        /* the pointee, through any array */
        uint32_t t = type_op[x.type] == OpTypePointer ? type_a[x.type] : x.type, count = 1;
        if (type_op[t] == OpTypeArray) { count = const_val[type_c[t]] ? const_val[type_c[t]] : 1; t = type_a[t]; }
        uint32_t kind;
        if (type_op[t] == OpTypeSampler) kind = VKD_DESC_SAMPLER;
        else if (type_op[t] == OpTypeImage) {
            uint32_t dim = type_a[t], sampled = type_b[t];
            if (dim == 5 /* Buffer */) kind = sampled == 2 ? VKD_DESC_STORAGE_TEXEL : VKD_DESC_TEXEL;
            else kind = sampled == 2 ? VKD_DESC_STORAGE_IMAGE : VKD_DESC_IMAGE;
        } else if (x.sc == SCStorageBuffer || bufblock[t]) kind = VKD_DESC_SSBO;
        else kind = VKD_DESC_UBO;
        if (info->nbindings >= VKD_MAX_BINDINGS) { err = "too many resources"; return false; }
        info->bindings[info->nbindings].binding = (uint32_t)x.binding;
        info->bindings[info->nbindings].kind = kind;
        info->bindings[info->nbindings].count = count;
        info->nbindings++;
    }
    return true;
}

}  // namespace

extern "C" void vkd_hlsl_set_clip_emulation(int on)
{
    g_clip_emulate = on;
}

/* Returns a malloc'd VkdShaderBlob, or NULL with *log set (malloc'd). */
extern "C" VkdShaderBlob *vkd_hlsl_compile(const char *src, size_t len, const char *name, const char *entry,
                                           const char *target, char **log)
{
    std::lock_guard<std::mutex> hold(g_lock);
    uint32_t stage;
    EShLanguage lang = stage_of(target, &stage);
    std::string text(src, len);
    std::string err;
    *log = nullptr;

    if (!g_init) {
        glslang::InitializeProcess();
        g_init = true;
    }
    /* GLSL (a source starting "#version"): explicit locations and bindings, no semantics */
    const bool glsl = text.compare(0, 8, "#version") == 0;
    if (g_clip_emulate > 0 && !glsl)
        emulate_clip(text, stage);

    glslang::TShader sh(lang);
    const char *strs[1] = { text.c_str() };
    const int lens[1] = { (int)text.size() };
    const char *names[1] = { name ? name : "hlsl" };
    sh.setStringsWithLengthsAndNames(strs, lens, names, 1);
    sh.setEntryPoint("main");          /* the SPIR-V entry point; the pipeline asks for "main" */
    if (!glsl) sh.setSourceEntryPoint(entry);
    sh.setEnvInput(glsl ? glslang::EShSourceGlsl : glslang::EShSourceHlsl, lang, glslang::EShClientVulkan, 100);
    sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    /* The semantic names (SPV_GOOGLE_hlsl_functionality1) are needed by fix_and_reflect, which matches stages by them;
     * strip_google_hlsl removes them afterwards, since the device does not enable VK_GOOGLE_hlsl_functionality1
     * (without the names, every shader failed with "a varying without a semantic": black screen, 2026-12-10). */
    if (!glsl) {
    sh.setEnvTargetHlslFunctionality1();
    sh.setHlslIoMapping(true);
    sh.setAutoMapBindings(true);
    sh.setAutoMapLocations(true);
    }
    if (!glsl) {
        uint32_t base = vkd_stage_binding_base(stage);
        sh.setShiftBinding(glslang::EResUbo, base + VKD_BIND_B);
        sh.setShiftBinding(glslang::EResSampler, base + VKD_BIND_S);
        sh.setShiftBinding(glslang::EResTexture, base + VKD_BIND_T);
        sh.setShiftBinding(glslang::EResSsbo, base + VKD_BIND_T);   /* ByteAddressBuffer is a t register */
        sh.setShiftBinding(glslang::EResUav, base + VKD_BIND_U);
        sh.setShiftBinding(glslang::EResImage, base + VKD_BIND_U);
    }
    EShMessages msg = glsl ? (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules)
                           : (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules | EShMsgReadHlsl |
                                           EShMsgHlslOffsets | EShMsgHlslLegalization);
    if (!sh.parse(GetDefaultResources(), 100, false, msg)) {
        err = std::string("parse: ") + sh.getInfoLog();
    } else {
        glslang::TProgram prog;
        prog.addShader(&sh);
        if (!prog.link(msg) || !prog.mapIO()) {
            err = std::string("link: ") + prog.getInfoLog();
        } else {
            std::vector<uint32_t> spirv;
            glslang::SpvOptions opt;
            opt.disableOptimizer = false;   /* legalisation needs the optimiser for HLSL */
            opt.validate = false;
            glslang::GlslangToSpv(*prog.getIntermediate(lang), spirv, &opt);
            VkdShaderInfo info;
            memset(&info, 0, sizeof info);
            info.stage = stage;
            if (spirv.size() < 5) err = "no SPIR-V";
            else if (fix_and_reflect(spirv, stage, &info, err, glsl)) {
                if (stage == VKD_STAGE_GS && !glsl) gs_match_interpolation(spirv);
                strip_google_hlsl(spirv);
                size_t bytes = sizeof(VkdShaderBlob) + spirv.size() * 4;
                VkdShaderBlob *b = (VkdShaderBlob *)calloc(1, bytes);
                if (!b) return nullptr;
                b->magic = VKD_SHADER_MAGIC;
                b->info = info;
                b->nwords = (uint32_t)spirv.size();
                memcpy(b->words, spirv.data(), spirv.size() * 4);
                if (const char *dd = getenv("VKR_SHADER_DUMP")) {   /* debug: the source, named by its SPIR-V's hash */
                    uint64_t h = 1469598103934665603ull;
                    for (uint32_t w : spirv) h = (h ^ w) * 1099511628211ull;
                    char p[600];
                    snprintf(p, sizeof p, "%s/%016llx_%s.hlsl", dd, (unsigned long long)h, name ? name : "shader");
                    if (FILE *f = fopen(p, "wb")) { fwrite(src, 1, len, f); fclose(f); }
                }
                return b;
            }
        }
    }
    *log = strdup(err.c_str());
    return nullptr;
}
