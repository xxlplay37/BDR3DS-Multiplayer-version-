#include "gfx/renderer3d.h"

#include "engine/busy.h"
#ifdef BR3DS_DEV
#include "platform/autotest.h"
#endif

#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <tex3ds.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <cstdlib>
#include <string>
#include <vector>

#include "scene3d_shbin.h"
#include "shadow_shbin.h"
#include "shell_shbin.h"

namespace br {
void* gpuAlloc(size_t size) { return linearAlloc(size); }
void gpuFree(void* p) { linearFree(p); }
}  // namespace br

namespace br::gfx {

using namespace fmt;

namespace {

constexpr u32 kDisplayTransferFlags =
    GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
    GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
    GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);

constexpr int kLightSlots = 8;

// A render target's depth format, or none. citro3d's C3D_DEPTHTYPE is a union of an int (negative: no depth) and the
// one-byte GPU_DEPTHBUF, and its enum constructor sets only that byte: the other three kept whatever the register held,
// and when that read negative the target silently came without a depth buffer (the anti-aliased top screen lost the
// table, the gun and the dealer, drawn over by what lies behind). Every byte is set here.
C3D_DEPTHTYPE depthType(GPU_DEPTHBUF fmt) {
    int v = (int)fmt;
    C3D_DEPTHTYPE t(-1);
    static_assert(sizeof t == sizeof v);
    std::memcpy((void*)&t, &v, sizeof v);
    return t;
}
const C3D_DEPTHTYPE kNoDepth(-1);   // an int: (GPU_DEPTHBUF)-1 is the byte 255, a depth buffer after all

DVLB_s* g_dvlb = nullptr;
shaderProgram_s g_prog;
int g_locProj, g_locMV, g_locUV, g_locShadow, g_locColour;
float g_bakedFlicker = 1.f;
Vec3 g_bakedDir, g_bakedMoon, g_bakedLamp, g_bakedLampCol;   // setBakedLights
// the shells' own program: lit per vertex (shell.v.pica), not by the fragment lighting
DVLB_s* g_shellDvlb = nullptr;
shaderProgram_s g_shellProg;
int g_shLocLightPos = -1, g_shLocLightCol = -1, g_shLocDiffuse = -1, g_shLocEmission = -1;
bool g_shellProgOk = false;

DVLB_s* g_shadowDvlb = nullptr;
shaderProgram_s g_shadowProg;
int g_sLocProj, g_sLocMV, g_sLocDepth;
constexpr int kShadowSize = 256;
C3D_Tex g_shadowTex;
C3D_RenderTarget* g_shadowTarget = nullptr;
bool g_shadowActive = false;
float g_shadowRows[3][4];   // world -> (s*d, t*d, d)
Mat34 g_shadowView;
C3D_AttrInfo g_attr;
C3D_RenderTarget* g_top[2] = {nullptr, nullptr};
C3D_RenderTarget* g_bottom = nullptr;
C3D_LightEnv g_lightEnv;
C3D_Light g_lights[kLightSlots];
C3D_LightLutDA g_lutDA[kLightSlots];
int g_slotNode[kLightSlots];
float g_slotE0[kLightSlots];
float g_slotRange[kLightSlots];
float g_slotExposure[kLightSlots];

std::vector<C3D_Tex> g_tex;
std::vector<bool> g_texOk;
C3D_Tex g_white;
fmt::Vertex* g_quad = nullptr;

Settings g_settings;
Stats g_stats;

struct SkinBuf { fmt::Vertex* verts = nullptr; int count = 0; uint32_t serial = ~0u; };
std::unordered_map<const Scene*, std::unordered_map<int, std::vector<SkinBuf>>> g_skin;
uint32_t g_frame = 0;

// ---------------------------------------------------------------- light model
// Godot 4.1 forward renderer, per omni light: albedo_lin * color_lin * energy * NdotL * att(d), with
// att = max(1-(d/r)^4, 0)^2 * d^-decay (the pi in light energy cancels the Lambert 1/pi). Lights are
// summed in linear space, then ACES (white 1.0) clips at 1. PICA sums the lights in its lighting unit
// (clamped to 1), so the DA LUT holds the linear term and the tonemap+sRGB curve is applied once to
// the sum in the combiner as 1-(1-L)^4 (max error 0.06 against srgb(aces(L)), see docs/decisions.md).
float g_lutDecay = 1.f;
float lutFunc(float d, float range, float energy) {
    float nd = range > 0 ? d / range : 1.f;
    nd *= nd;
    nd *= nd;
    nd = std::max(1.f - nd, 0.f);
    nd *= nd;
    float att = nd * std::pow(std::max(d, 0.0001f), -g_lutDecay);
    return std::min(1.f, att * energy * 0.25f);   // lighting unit output is light/4, x4 in the combiner
}
inline float toLinear(float c) { return c <= 0.f ? 0.f : std::pow(c, 2.2f); }

void toC3D(const Mat34& m, C3D_Mtx& out) {
    for (int r = 0; r < 3; r++) {
        out.r[r].x = m.m[r][0];
        out.r[r].y = m.m[r][1];
        out.r[r].z = m.m[r][2];
        out.r[r].w = m.m[r][3];
    }
    out.r[3].x = out.r[3].y = out.r[3].z = 0;
    out.r[3].w = 1;
}
inline u8 u8c(float v) { return (u8)(clampf(v, 0, 1) * 255.f + 0.5f); }
inline u32 rgba(float r, float g, float b, float a) { return ((u32)u8c(a) << 24) | ((u32)u8c(b) << 16) | ((u32)u8c(g) << 8) | u8c(r); }

// ---------------------------------------------------------------- combiner
// Godot order: radiance = tex_lin * sum(lights); out = srgb(aces(radiance)) then brightness/contrast.
// The lighting unit outputs P = sum(lights)/4 (so up to 4x light survives its clamp).
// 0: T  = tex * tex                       (sRGB -> ~linear)        alpha = tex.a * albedo.a
// 1: x  = T * P * 4  (lit)  |  T * albedo_lin (unshaded)          (radiance; ACES white 1.0 clips at 1)
// 2: u2 = (1-x)^2
// 3: u4 = u2^2
// 4: C  = 2 * ((1-u4) * m/2 + o/2) = m*(1-(1-x)^4) + o            (1-(1-x)^4 ~ srgb(aces(x)), err 0.06)
// 5: pass
// Saturation (static per scene, never animated) is applied to light colours instead (assignLights).
struct EnvKey { float m = -1, o = -1, r = -1, g = -1, b = -1; };
EnvKey g_envKey;
int g_stage01 = -1;        // 0 lit, 1 unshaded
bool g_dimTable = false;   // the multiplayer room is being drawn
u32 g_stage0Const = 0, g_stage1Const = 0;

void setupGradingStages(float b, float c, float sat, bool grade) {
    (void)sat;
    float m = b * c, o = 0.5f * (1.f - c);
    float gr = g_settings.gainR, gg = g_settings.gainG, gb = g_settings.gainB;
    if (!grade) { m = 1; o = 0; gr = gg = gb = 1; }
    if (m == g_envKey.m && o == g_envKey.o && gr == g_envKey.r && gg == g_envKey.g && gb == g_envKey.b) return;
    g_envKey = {m, o, gr, gg, gb};
    C3D_TexEnv* e = C3D_GetTexEnv(2);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PRIMARY_COLOR);
    C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);

    e = C3D_GetTexEnv(3);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);

    e = C3D_GetTexEnv(4);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_MULTIPLY_ADD);
    C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_2);
    C3D_TexEnvColor(e, rgba(std::min(1.f, m * 0.5f * gr), std::min(1.f, m * 0.5f * gg), std::min(1.f, m * 0.5f * gb), o * 0.5f));
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);

    e = C3D_GetTexEnv(5);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_Both, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
    C3D_TexEnvBufUpdate(C3D_RGB, 0);
}

float g_gradeB = 1, g_gradeC = 1;
bool g_gradeOn = false;

// Light worked out at pack time: x = T * T * vertex colour * k, into the same curve. k 0: the texture as it is.
void setupBakedStages(float k, float alpha) {
    const int mode = k <= 0.f ? 3 : k < 2.f ? 4 : k < 8.f ? 5 : 6;
    const u32 c0 = rgba(1, 1, 1, alpha);
    if (mode == g_stage01) {
        if (c0 != g_stage0Const) { C3D_TexEnvColor(C3D_GetTexEnv(0), c0); g_stage0Const = c0; }
        return;
    }
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE1, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, mode == 3 ? GPU_REPLACE : GPU_MODULATE);
    if (mode >= 5) C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_4);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE1, GPU_CONSTANT, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_MODULATE);
    C3D_TexEnvColor(e, c0);
    e = C3D_GetTexEnv(1);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE1, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, mode == 3 ? GPU_REPLACE : GPU_MODULATE);
    if (mode == 6) C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_4);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
    if (mode == 3) for (int i = 2; i < 5; i++) {
        e = C3D_GetTexEnv(i);
        C3D_TexEnvInit(e);
        C3D_TexEnvSrc(e, C3D_Both, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
    }
    g_stage01 = mode;
    g_stage0Const = c0;
}

void setupLightStages(bool lit, const Color& albedo) {
    // The multiplayer room is dim: there the light multiplies the texture before it is squared. Squared first, a dark
    // texture is down to a few of the combiner's 256 steps, and each channel's rounding came out as coloured patches.
    const bool dim = lit && g_dimTable;
    int mode = dim ? 2 : lit ? 0 : 1;
    u32 c0 = rgba(1, 1, 1, albedo.w);
    u32 c1 = lit ? 0xFFFFFFFF : rgba(toLinear(albedo.x), toLinear(albedo.y), toLinear(albedo.z), 1);
    if (mode != g_stage01) {
        C3D_TexEnv* e = C3D_GetTexEnv(0);
        C3D_TexEnvInit(e);
        C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE1, GPU_TEXTURE1, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE1, GPU_CONSTANT, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e, C3D_Alpha, GPU_MODULATE);
        C3D_TexEnvColor(e, c0);
        C3D_TexEnv* e1 = C3D_GetTexEnv(1);
        C3D_TexEnvInit(e1);
        if (dim) {
            C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE1, GPU_FRAGMENT_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_4);
            C3D_TexEnvSrc(e1, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE1, GPU_FRAGMENT_SECONDARY_COLOR);
            C3D_TexEnvFunc(e1, C3D_RGB, GPU_MULTIPLY_ADD);
        } else if (lit) {
            // texture x lit colour, plus the specular (the secondary colour: zero unless MF_SPECULAR), x4
            C3D_TexEnvSrc(e1, C3D_RGB, GPU_PREVIOUS, GPU_FRAGMENT_PRIMARY_COLOR, GPU_FRAGMENT_SECONDARY_COLOR);
            C3D_TexEnvFunc(e1, C3D_RGB, GPU_MULTIPLY_ADD);
            C3D_TexEnvScale(e1, C3D_RGB, GPU_TEVSCALE_4);
        } else {
            C3D_TexEnvSrc(e1, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(e1, C3D_RGB, GPU_MODULATE);
        }
        C3D_TexEnvSrc(e1, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e1, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(e1, c1);
        g_stage01 = mode;
        g_stage0Const = c0;
        g_stage1Const = c1;
        return;
    }
    if (c0 != g_stage0Const) { C3D_TexEnvColor(C3D_GetTexEnv(0), c0); g_stage0Const = c0; }
    if (c1 != g_stage1Const) { C3D_TexEnvColor(C3D_GetTexEnv(1), c1); g_stage1Const = c1; }
}

struct Draw {
    const Node* node;
    const Surface* surf;
    const Material* mat;
    const fmt::Vertex* verts;  // static or skinned buffer
    Mat34 world;
    float depth;
    uint32_t lightMask;
    bool under = false;   // below the table top, inside its footprint: every lamp's light is blocked by the table
    bool noShadow = false; // takes no shadow from the map (the shells)
    // lit by the CPU (the shells): the lights' sum at the object's centre, drawn unshaded. On the console the
    // fragment lighting left the shells near black at some camera angles, which the emulator never showed.
    bool cpuLit = false;
    float cpuLight[3] = {0, 0, 0};   // linear, before the albedo
    // lit per vertex (the shell program): up to four lights, their colour already carrying the falloff to the shell
    bool vtxLit = false;
    int vlCount = 0;
    int vlCand[4];
    float vlCol[4][4];
    float area = 0.f;     // fraction of the target its screen bounds cover (the GPU cost estimate)
    // worked out by the first eye and reused by the second (the view is the same; only the projection differs)
    bool cached = false;
    signed char cull = 0;
    C3D_Mtx mv;
    C3D_FVec shadowRows[3];
};
static int g_lightCap = 8;   // lights a draw may take: all the slots, fewer in stereo (drawSceneTo)
static double g_targetPix = 0;   // the pixels of the target being drawn (the cost estimate)

// The fraction of the screen an AABB's projection covers (clipped; corners behind the near plane pulled onto it).
static float screenFraction(const Mat34& vm, const Vec3& lo, const Vec3& hi, float tanX, float tanY, float znear) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int k = 0; k < 8; k++) {
        Vec3 c{k & 1 ? hi.x : lo.x, k & 2 ? hi.y : lo.y, k & 4 ? hi.z : lo.z};
        Vec3 v = vm.xform(c);
        float z = std::max(-v.z, znear);
        float x = v.x / (z * tanX), y = v.y / (z * tanY);
        x0 = std::min(x0, x); x1 = std::max(x1, x);
        y0 = std::min(y0, y); y1 = std::max(y1, y);
    }
    x0 = std::max(x0, -1.f); x1 = std::min(x1, 1.f);
    y0 = std::max(y0, -1.f); y1 = std::min(y1, 1.f);
    if (x1 <= x0 || y1 <= y0) return 0.f;
    return (x1 - x0) * (y1 - y0) * 0.25f;
}

// ns per unit of each GpuFeature. Uncalibrated: cycle-count priors (268 MHz, ~3.7 ns a cycle) with the pixel
// costs scaled so the old settings (2x AA, soft shadows) at the home view give the ~50 ms measured on a New 3DS XL.
// The screen-bounds pixel counts overstate coverage, so the pixel costs come out below a cycle. Refit them from a
// console run with tools/gpufit.py (docs/decisions.md).
static double g_gpuCost[GF_COUNT] = {1.54, 1.42, 1.42, 1.42, 25.0, 2000.0, 25.0, 4.0, 1.0, 8.0, 500000.0};

void loadGpuCostsImpl() {
    FILE* f = std::fopen("sdmc:/br3ds/gpucost.txt", "r");
    if (!f) return;
    double v[GF_COUNT];
    int n = 0;
    while (n < GF_COUNT && std::fscanf(f, "%lf", &v[n]) == 1) n++;
    std::fclose(f);
    if (n == GF_COUNT) for (int i = 0; i < GF_COUNT; i++) g_gpuCost[i] = v[i];
}

float gpuEstimateMsImpl(const Stats& s) {
    double ns = 0;
    for (int i = 0; i < GF_COUNT; i++) ns += s.gpu[i] * g_gpuCost[i];
    return (float)(ns / 1e6);
}
std::vector<Draw> g_opaque, g_alpha;
static C3D_LightLut g_specLut;
static bool g_specOn = false;
static const std::vector<Puff>* g_puffs = nullptr;
static int g_puffMeshes[3] = {-1, -1, -1};
static std::vector<Material> g_puffMats;
static Node g_puffNode;
constexpr float kUnderTable = 0.5f;   // light inside the open table, matched by eye to the original   // light reaching below the table top (matched to the original's dark cavities)   // per light slot: shadowed in general / casts at all (renderTop)
bool g_tableFound = false, g_tableGiven = false;   // given: by setTable, for the multiplayer table
const Scene* g_tableScene = nullptr;   // the scene the table was found in (the title menu has none)
const std::vector<Prop>* g_props = nullptr;
int g_lastEyes = 1;
int g_topWiped = -1;   // the frame that last cleared the top screen

// Frustum test of a world-space AABB (from a local AABB + matrix) in view space.
// How far glowing display colours are mixed toward white (matched by eye to the original's counter).
constexpr float kMint[3] = {.497f, .533f, .516f};   // the multiplayer table's green lights: on screen the single-player counter's 220, 252, 236
constexpr float kPhosphorWhite = 0.51f;

bool visibleAABB(const Mat34& viewModel, const Vec3& lo, const Vec3& hi, float tanY, float tanX, float znear, float zfar, float& depthOut) {
    Vec3 c = (lo + hi) * 0.5f, e = (hi - lo) * 0.5f;
    Vec3 vc = viewModel.xform(c);
    // extents in view space: |M| * e
    Vec3 ve;
    for (int i = 0; i < 3; i++)
        ve[i] = std::fabs(viewModel.m[i][0]) * e.x + std::fabs(viewModel.m[i][1]) * e.y + std::fabs(viewModel.m[i][2]) * e.z;
    depthOut = -vc.z;
    if (-vc.z + ve.z < znear) return false;
    if (-vc.z - ve.z > zfar) return false;
    float zf = -vc.z + ve.z;
    if (std::fabs(vc.x) - ve.x > zf * tanX) return false;
    if (std::fabs(vc.y) - ve.y > zf * tanY) return false;
    return true;
}

void skinNode(const Scene& scene, const Node& n, std::vector<SkinBuf>& bufs) {
    const Mesh& mesh = scene.meshes()[n.mesh];
    if ((int)bufs.size() != mesh.surfaceCount) bufs.resize(mesh.surfaceCount);
    const Node& sk = scene.node(n.skeletonNode);
    bool upToDate = true;
    for (const SkinBuf& b : bufs) upToDate &= (b.verts && b.serial == sk.poseSerial);
    if (upToDate) return;
    u64 ts = svcGetSystemTick();
    const Skin& skin = scene.skins()[n.skin];
    static std::vector<Mat34> pal;
    pal.resize(skin.binds.size());
    for (size_t b = 0; b < skin.binds.size(); b++) {
        int bi = skin.binds[b].bone;
        if (bi < 0 || bi >= (int)sk.bones.size()) {
            pal[b] = skin.binds[b].pose;
            for (size_t k = 0; k < sk.bones.size(); k++)
                if (std::strcmp(sk.bones[k].name, skin.binds[b].name) == 0) { pal[b] = sk.bones[k].global * skin.binds[b].pose; break; }
        } else {
            pal[b] = sk.bones[bi].global * skin.binds[b].pose;
        }
    }
    for (int s = 0; s < mesh.surfaceCount; s++) {
        const Surface& surf = scene.surfaces()[mesh.firstSurface + s];
        SkinBuf& sb = bufs[s];
        if (!sb.verts || sb.count != surf.vtxCount) {
            if (sb.verts) linearFree(sb.verts);
            g_stats.skinAllocs++;
            sb.verts = (fmt::Vertex*)linearAlloc(sizeof(fmt::Vertex) * std::max(1, surf.vtxCount));
            sb.count = surf.vtxCount;
            sb.serial = ~0u;
        }
        if (!sb.verts) { sb.count = 0; continue; }
        if (sb.serial == sk.poseSerial) continue;
        sb.serial = sk.poseSerial;
        if (!surf.skinBones) {
            std::memcpy(sb.verts, surf.verts, sizeof(fmt::Vertex) * surf.vtxCount);
            continue;
        }
        const bool baked = surf.material >= 0 && (scene.materials()[surf.material].flags & MF_BAKED);
        for (int v = 0; v < surf.vtxCount; v++) {
            const fmt::Vertex& src = surf.verts[v];
            const uint8_t* bi = surf.skinBones + v * 4;
            const float* bw = surf.skinWeights + v * 4;
            Vec3 p{src.pos[0], src.pos[1], src.pos[2]};
            Vec3 nn{(float)src.nrm[0], (float)src.nrm[1], (float)src.nrm[2]};
            Vec3 op, on;
            for (int k = 0; k < 4; k++) {
                float w = bw[k];
                if (w <= 0.f || bi[k] >= pal.size()) continue;
                const Mat34& M = pal[bi[k]];
                op += M.xform(p) * w;
                on += M.basis(nn) * w;
            }
            fmt::Vertex& dst = sb.verts[v];
            dst.pos[0] = op.x; dst.pos[1] = op.y; dst.pos[2] = op.z;
            Vec3 nz = normalize(on) * 127.f;
            if (baked) {   // the light on it instead, as the corners of what stands still carry it
                const Vec3 w = normalize(sk.world.basis(on));
                Vec3 to = g_bakedLamp - sk.world.xform(op);
                const float d = std::max(.01f, length(to)), a = std::max(0.f, -dot(w, g_bakedDir)), b = std::max(0.f, dot(w, to) / d) / d;
                Vec3 c = g_bakedMoon * a + g_bakedLampCol * (b * g_bakedFlicker);
                const float grey = (c.x + c.y + c.z) / 3.f;
                for (int k = 0; k < 3; k++) nz[k] = clampf(grey + (c[k] - grey) * .3f, 0.f, 1.f) * 254.f - 127.f;
            }
            dst.nrm[0] = (int8_t)nz.x; dst.nrm[1] = (int8_t)nz.y; dst.nrm[2] = (int8_t)nz.z; dst.nrm[3] = 0;
            dst.uv[0] = src.uv[0]; dst.uv[1] = src.uv[1];
        }
        GSPGPU_FlushDataCache(sb.verts, sizeof(fmt::Vertex) * surf.vtxCount);
        g_stats.skinned++;
    }
    g_stats.skinMs += (float)((svcGetSystemTick() - ts) / (double)CPU_TICKS_PER_MSEC);
}

// Per-scene caches: mesh/light node lists and each light's peak energy (LUTs are built for the peak,
// animated energy scales the light colour so flicker never rebuilds a LUT).
struct SceneCache {
    std::vector<int> meshNodes, lightNodes;
    std::vector<float> peak;   // per node index
};
std::unordered_map<const Scene*, SceneCache> g_cache;

// A scene going away (the title's menu scene is rebuilt on every visit): its cache and skinned vertex buffers with
// it. Kept, they leaked linear memory on each visit, and a new scene at the same address picked up the old cache.
void forgetScene(const Scene* s) {
    auto it = g_skin.find(s);
    if (it != g_skin.end()) {
        for (auto& node : it->second)
            for (SkinBuf& b : node.second) if (b.verts) linearFree(b.verts);
        g_skin.erase(it);
    }
    g_cache.erase(s);
}

SceneCache& cacheFor(const Scene& scene) {
    SceneCache& c = g_cache[&scene];
    if (c.peak.size() != (size_t)scene.nodeCount()) {
        c.meshNodes.clear();
        c.lightNodes.clear();
        c.peak.assign(scene.nodeCount(), 0.f);
        for (int i = 0; i < scene.nodeCount(); i++) {
            const Node& n = scene.node(i);
            if ((n.type == NT_MeshInstance3D || n.type == NT_Label3D) && n.mesh >= 0) c.meshNodes.push_back(i);
            if (n.type == NT_OmniLight3D || n.type == NT_SpotLight3D) c.lightNodes.push_back(i);
        }
    }
    return c;
}

static CameraView g_lastCam;   // the last drawTop camera (overlay projects smoke with it)

// Lights. The PICA has 8 light slots; the rooms have more lights than that, each lighting only some layers.
// Every light reaching the view is a candidate for the frame (assignLights); each object takes the 8 that
// reach it best (lightMaskFor, a mask over the candidates); the draw binds them into slots (applyLights),
// keeping a light in its slot while it is used and preferring a slot whose falloff LUT already fits.
float g_focusDist = 4.f;
float g_boost = 1.f;   // a scene brightness multiplier (adrenaline), stepped so the light LUTs rebuild rarely
constexpr int kMaxCands = 24;
struct LCand {
    int node;            // in its scene; a prop's own light: a number of its own (propLightId)
    const Node* n;
    Mat34 world;
    float peak;
    float lutE, range, atten;
    float cr, cg, cb;
    C3D_FVec vpos;
    Vec3 wpos;
    uint32_t cull;
    bool castShadow, shadow;
    float score;
};
static LCand g_lc[kMaxCands];
static int g_lcCount = 0;
static int g_slotCand[kLightSlots];   // the candidate bound in each slot this frame (-1: stale)

// A number for a prop's light that stays the same from frame to frame (its falloff table is kept under it).
int propLightId(const Scene* s, int node) {
    static std::vector<const Scene*> known;
    size_t k = std::find(known.begin(), known.end(), s) - known.begin();
    if (k == known.size()) known.push_back(s);
    return 0x10000 * (int)(k + 1) + node;
}
void assignLights(Scene& scene, SceneCache& cache, const CameraView& cam, const Mat34& view) {
    Vec3 eye = cam.world.origin();
    Vec3 fwd = normalize(cam.world.basis({0, 0, -1}));
    // what of the view a light reaches: the share of the line of sight (eye to 5x the focus distance) in range
    float L = g_focusDist * 5.f;
    g_lcCount = 0;
    auto offer = [&](int id, const Node& n, const Mat34& world, float& peak) {
        if (!n.visibleInTree || n.lightEnergy <= 0.0001f) return;
        // a light that grows past its peak (the muzzle flash ramping up) gets headroom, so a ramp costs a few
        // LUT rebuilds rather than one a frame; steady lights keep their exact peak
        if (n.lightEnergy > peak) peak = peak <= 0.f ? n.lightEnergy : n.lightEnergy * 2.f;
        Vec3 p = world.origin();
        float tc = dot(p - eye, fwd);
        float d2 = std::max(0.f, dot(p - eye, p - eye) - tc * tc);
        float R = n.lightRange;
        if (d2 >= R * R) return;
        float h = std::sqrt(R * R - d2);
        float cover = (std::min(L, tc + h) - std::max(0.f, tc - h)) / L;
        if (cover <= 0.f) return;
        float score = peak * cover;
        LCand c;
        c.node = id;
        c.n = &n;
        c.world = world;
        c.peak = peak;
        c.score = score;
        if (g_lcCount < kMaxCands) g_lc[g_lcCount++] = c;
        else {
            int w = 0;
            for (int k = 1; k < kMaxCands; k++) if (g_lc[k].score < g_lc[w].score) w = k;
            if (score > g_lc[w].score) g_lc[w] = c;
        }
    };
    for (int i : cache.lightNodes) offer(i, scene.node(i), scene.node(i).world, cache.peak[i]);
    // the lights a prop carries (a held item's back light, the muzzle's); only the table's props have any
    if (g_props && g_tableGiven && g_tableScene == &scene) for (const Prop& p : *g_props) {
        if (!p.visible || !p.scene) continue;
        SceneCache& pc = cacheFor(*p.scene);
        for (int i : pc.lightNodes) {
            const Node& n = p.scene->node(i);
            if (n.visibleInTree && n.lightEnergy > 0.0001f) offer(propLightId(p.scene, i), n, p.world * n.world, pc.peak[i]);
        }
    }
    std::sort(g_lc, g_lc + g_lcCount, [](const LCand& a, const LCand& b) { return a.score > b.score; });
    g_stats.lights = g_lcCount;
    for (int k = 0; k < g_lcCount; k++) {
        LCand& c = g_lc[k];
        const Node& n = *c.n;
        const float peak = c.peak;
        c.lutE = peak * g_settings.exposure * g_boost;
        c.range = n.lightRange;
        c.atten = n.lightAtten;
        float kk = peak > 0 ? n.lightEnergy / peak : 0.f;
        float lg = g_settings.lightGamma;
        float cr = std::pow(n.lightColor.x, lg), cg = std::pow(n.lightColor.y, lg), cb = std::pow(n.lightColor.z, lg);
        if (g_settings.grading && scene.envAdjust) {
            // the scene's (static) post-process saturation, applied to the light instead of the frame
            float sat = scene.envSaturation, mean = (cr + cg + cb) / 3.f;
            cr = mean + (cr - mean) * sat; cg = mean + (cg - mean) * sat; cb = mean + (cb - mean) * sat;
        }
        c.cr = cr * kk; c.cg = cg * kk; c.cb = cb * kk;
        c.wpos = c.world.origin();
        Vec3 vp = view.xform(c.wpos);
        c.vpos = FVec4_New(vp.x, vp.y, vp.z, 1.f);
        c.cull = n.cullMask;
        c.castShadow = n.castShadow;
        c.shadow = false;
    }
    for (int s = 0; s < kLightSlots; s++) g_slotCand[s] = -1;
}

// One map stands in for several lights' shadows: shadowing only the strongest few keeps the shadow partial
// (in the original each light's shadow falls elsewhere and blocks only part of the light).
// Which lights take it is decided by the scene alone, in renderShadowMap: the strongest (by peak) of those hanging
// over the table. It used to be picked from the lights reaching the view, so turning the camera handed the shadow
// to other lights and it came and went (on the console, shells on the table went dark to black).
constexpr int kMaxShadowLights = 4;
int g_shadowNode[kMaxShadowLights];
int g_shadowNodeCount = 0;
void assignShadows() {
    for (int k = 0; k < g_lcCount; k++) {
        LCand& c = g_lc[k];
        c.shadow = false;
        if (!g_shadowActive) continue;
        for (int i = 0; i < g_shadowNodeCount; i++)
            if (g_shadowNode[i] == c.node) { c.shadow = true; break; }
    }
}

// The best 8 candidates for an object (layers, then the light reaching its bounds), as a candidate mask.
uint32_t lightMaskFor(const Scene&, const Node& n, const Mat34& world, const Vec3& bmin, const Vec3& bmax) {
    Vec3 lc = (bmin + bmax) * 0.5f, he = (bmax - bmin) * 0.5f;
    Vec3 c = world.xform(lc);
    float r = length(world.basis(he));
    struct S { int k; float v; } best[kMaxCands];
    int nb = 0;
    for (int k = 0; k < g_lcCount; k++) {
        const LCand& l = g_lc[k];
        if (!(l.cull & n.layers)) continue;
        float d = std::max(0.f, length(l.wpos - c) - r);
        if (d >= l.range) continue;
        best[nb++] = {k, l.lutE * (1.f - d / l.range)};
    }
    if (nb > g_lightCap) {
        std::partial_sort(best, best + g_lightCap, best + nb, [](const S& a, const S& b) { return a.v > b.v; });
        nb = g_lightCap;
    }
    uint32_t mask = 0;
    for (int i = 0; i < nb; i++) mask |= 1u << best[i].k;
    return mask;
}

// Each light's falloff LUT, built once (again only when its energy peak, range or decay change) and shared by
// whichever slot holds the light: swapping lights between slots never rebuilds a LUT.
struct LutEntry { C3D_LightLutDA lut; float e = -1, range = -1, atten = -1; };
static std::unordered_map<int, LutEntry> g_lutCache;   // by light node (node-based map: entries never move)
static const C3D_LightLutDA* g_slotLut[kLightSlots];

static void bindSlot(int s, int k) {
    const LCand& c = g_lc[k];
    LutEntry& le = g_lutCache[c.node];
    if (le.e != c.lutE || le.range != c.range || le.atten != c.atten) {
        le.e = c.lutE; le.range = c.range; le.atten = c.atten;
        g_lutDecay = c.atten;
        g_stats.lutBuilds++;
        LightLutDA_Create(&le.lut, lutFunc, 0.f, std::max(0.01f, c.range), c.range, c.lutE);
        g_slotLut[s] = nullptr;   // rebind: the table changed
    }
    if (g_slotLut[s] != &le.lut) {
        C3D_LightDistAttn(&g_lights[s], &le.lut);
        g_slotLut[s] = &le.lut;
    }
    g_slotE0[s] = c.lutE; g_slotRange[s] = c.range; g_slotExposure[s] = c.atten;
    C3D_LightColor(&g_lights[s], c.cr, c.cg, c.cb);
    C3D_FVec lp = c.vpos;
    C3D_LightPosition(&g_lights[s], &lp);
    C3D_LightShadowEnable(&g_lights[s], c.shadow);
    g_slotNode[s] = c.node;
    g_slotCand[s] = k;
}

// Bind a candidate mask into the slots and enable exactly those.
static void applyLights(uint32_t mask) {
    bool keep[kLightSlots] = {};
    uint32_t todo = mask;
    for (int s = 0; s < kLightSlots; s++)
        if (g_slotCand[s] >= 0 && (mask >> g_slotCand[s]) & 1) { keep[s] = true; todo &= ~(1u << g_slotCand[s]); }
    while (todo) {
        int k = __builtin_ctz(todo);
        todo &= todo - 1;
        const LCand& c = g_lc[k];
        int pick = -1;
        for (int s = 0; s < kLightSlots && pick < 0; s++)
            if (!keep[s] && g_slotE0[s] == c.lutE && g_slotRange[s] == c.range && g_slotExposure[s] == c.atten) pick = s;
        for (int s = 0; s < kLightSlots && pick < 0; s++) if (!keep[s] && g_slotCand[s] < 0) pick = s;
        for (int s = 0; s < kLightSlots && pick < 0; s++) if (!keep[s]) pick = s;
        if (pick < 0) break;
        bindSlot(pick, k);
        keep[pick] = true;
    }
    for (int s = 0; s < kLightSlots; s++) C3D_LightEnable(&g_lights[s], keep[s]);
}

struct DrawState {
    const C3D_Tex* tex = nullptr;
    uint32_t texFlags = ~0u;
    const Material* mat = (const Material*)1;
    float transp = -1;
    uint32_t lightMask = ~0u;
    int cull = -1, blend = -1, depth = -1, atest = -1;
    bool matUnder = false;
    int shadowMode = -1;   // the light environment's shadow mode (-1 unknown)
    float uv[4] = {-1, -1, -1, -1};
    float colour[1] = {-1};   // vtxColour.x (-1 unknown)
    bool lightEnvBound = false;
};
DrawState g_ds;

constexpr int kRuntimeTexSlots = 24;   // 0..1 the counter name, 4..9 the stamped letters, 10..22 the CRT's texts
constexpr int kRuntimeTexBase = 1 << 20;   // ids at and above this are runtime label textures
struct RuntimeTex { C3D_Tex tex; bool ok = false; std::string text; };
static RuntimeTex g_rtTex[kRuntimeTexSlots];

void bindTexture(const Material* m) {
    int t = m ? (m->albedoTexOverride >= 0 ? m->albedoTexOverride : m->albedoTex) : -1;
    C3D_Tex* tex = (t >= 0 && t < (int)g_tex.size() && g_texOk[t]) ? &g_tex[t] : &g_white;
    if (t >= kRuntimeTexBase && t < kRuntimeTexBase + kRuntimeTexSlots && g_rtTex[t - kRuntimeTexBase].ok) tex = &g_rtTex[t - kRuntimeTexBase].tex;
    uint32_t fl = m ? (m->flags & (MF_NEAREST | MF_CLAMP)) : 0;
    if (tex == g_ds.tex && fl == g_ds.texFlags) return;
    if (tex != &g_white) {
        bool nearest = (fl & MF_NEAREST) != 0;
        C3D_TexSetFilter(tex, nearest ? GPU_NEAREST : GPU_LINEAR, nearest ? GPU_NEAREST : GPU_LINEAR);
        bool clamp = (fl & MF_CLAMP) != 0;
        C3D_TexSetWrap(tex, clamp ? GPU_CLAMP_TO_EDGE : GPU_REPEAT, clamp ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
    }
    C3D_TexBind(1, tex);
    g_ds.tex = tex;
    g_ds.texFlags = fl;
}

// a thick fog standing in for Godot's HDR fog (drawTop): unshaded materials (the title's logo) are kept out of it
static bool g_fogThick = false;

void drawList(Scene& scene, std::vector<Draw>& list, const Mat34& view, bool alpha) {
    int fogState = -1;
    for (Draw& d : list) {
        const Material* m = d.mat;
        if (g_fogThick) {
            int want = (m && (m->flags & MF_UNSHADED)) ? 0 : 1;
            if (want != fogState) {
                C3D_FogGasMode(want ? GPU_FOG : GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
                fogState = want;
            }
        }
        bool unshaded = !m || (m->flags & MF_UNSHADED) || !g_settings.lighting;
        // Glowing displays (a flat full-strength emission colour, no emission texture: the health counter's
        // symbols and lines) are dominated by their emission in the original; draw them unshaded in that colour.
        bool glow = m && (m->flags & MF_EMISSION) && m->emissionTex < 0 &&
                    std::max(m->emission.x, std::max(m->emission.y, m->emission.z)) * m->emissionEnergy >= 0.5f;
        if (glow) unshaded = true;
        Color albedo = m ? m->albedo : Color{1, 1, 1, 1};
        static Material dbgMat[2];
        if (g_settings.debugLight) {
            // white, untextured, lit; keep the cull/alpha flags so geometry stays the same
            Material& dm = dbgMat[alpha ? 1 : 0];
            dm.flags = m ? (m->flags & (MF_CULL_NONE | MF_CULL_FRONT | MF_ALPHA | MF_ADD | MF_SCISSOR | MF_NO_DEPTH)) : 0;
            dm.albedoTex = -1;
            m = &dm;
            unshaded = false;
            albedo = {1, 1, 1, 1};
        }
        // an opaque material ignores its colour's alpha, as Godot does (the ejected shells' "fade out shell" keys
        // the alpha of opaque materials: they stay solid); at 0 it is gone
        if (m && !(m->flags & (MF_ALPHA | MF_ADD | MF_ALPHA_HASH))) {
            if (albedo.w < 0.01f) continue;
            albedo.w = 1.f;
        }
        albedo.w *= (1.f - d.node->transparency);
        if (d.node->tint != 1.f) { albedo.x *= d.node->tint; albedo.y *= d.node->tint; albedo.z *= d.node->tint; }
        // under the table: the original's lamps each shadow from their own angle, so little reaches down there
        if (d.under && !unshaded) { albedo.x *= kUnderTable; albedo.y *= kUnderTable; albedo.z *= kUnderTable; }
        const bool baked = m && (m->flags & MF_BAKED);
        bool vtx = d.vtxLit && !unshaded && !g_settings.debugLight;
        if (vtx) unshaded = true;
        if (d.cpuLit && !unshaded && !g_settings.debugLight) {
            // what the lit path makes of it: 4 x (emission + albedo x light), the glossy share as emission
            Color a = albedo;
            float lin[3] = {toLinear(a.x), toLinear(a.y), toLinear(a.z)};
            float em[3] = {0, 0, 0};
            if (m && (m->flags & MF_EMISSION))
                for (int c = 0; c < 3; c++) em[c] = toLinear((&m->emission.x)[c]) * m->emissionEnergy * 0.25f;
            if (m && (m->flags & MF_GLOSSY)) for (int c = 0; c < 3; c++) em[c] += lin[c] * 0.12f;
            for (int c = 0; c < 3; c++) {
                float v = clampf(4.f * (em[c] + lin[c] * d.cpuLight[c]), 0.f, 1.f);
                (&albedo.x)[c] = std::pow(v, 1.f / 2.2f);   // the unshaded path linearises the albedo again
            }
            unshaded = true;
        }
        if (!unshaded) {
            if (m != g_ds.mat || d.under != g_ds.matUnder) {
                g_ds.matUnder = d.under;
                C3D_Material mat = {};
                // C3D_Material colours are BGR
                mat.diffuse[0] = toLinear(albedo.z); mat.diffuse[1] = toLinear(albedo.y); mat.diffuse[2] = toLinear(albedo.x);
                if (m && (m->flags & MF_EMISSION)) {
                    float e = m->emissionEnergy;
                    mat.emission[0] = clampf(toLinear(m->emission.z) * e * 0.25f, 0, 1);
                    mat.emission[1] = clampf(toLinear(m->emission.y) * e * 0.25f, 0, 1);
                    mat.emission[2] = clampf(toLinear(m->emission.x) * e * 0.25f, 0, 1);
                }
                bool spec = m && (m->flags & MF_SPECULAR);
                if (spec != g_specOn) {
                    C3D_LightEnvLut(&g_lightEnv, GPU_LUT_D0, GPU_LUTINPUT_NH, false, spec ? &g_specLut : nullptr);
                    g_specOn = spec;
                }
                if (spec) {
                    // Godot's default specular (0.5) on a fairly rough dielectric: a soft white highlight
                    mat.specular0[0] = mat.specular0[1] = mat.specular0[2] = 0.14f;   // x4 in the combiner
                }
                if (m && (m->flags & MF_GLOSSY)) {
                    // Godot's specular and sky reflection on roughness-0 plastic, which the PICA's diffuse
                    // lighting leaves out (the shells read near black): a share of the colour as emission
                    for (int c = 0; c < 3; c++) mat.emission[c] = clampf(mat.emission[c] + mat.diffuse[c] * 0.12f, 0, 1);
                }
                C3D_LightEnvMaterial(&g_lightEnv, &mat);
                g_ds.mat = m;
            }
            int sm = d.noShadow ? 0 : GPU_SHADOW_PRIMARY;
            if (sm != g_ds.shadowMode) {
                C3D_LightEnvShadowMode(&g_lightEnv, sm);
                g_ds.shadowMode = sm;
            }
            if (!g_ds.lightEnvBound) {
                C3D_LightEnvBind(&g_lightEnv);
                g_ds.lightEnvBound = true;
            }
            if (d.lightMask != g_ds.lightMask) {
                applyLights(d.lightMask);
                g_ds.lightMask = d.lightMask;
            }
        } else {
            if (g_ds.lightEnvBound) {
                C3D_LightEnvBind(nullptr);
                g_ds.lightEnvBound = false;
            }
            if (glow) {
                // the original's glow and tonemapping wash the pure emission colour toward white
                const float w = kPhosphorWhite;
                float e[3] = {m->emission.x, m->emission.y, m->emission.z};
                if (g_dimTable) {   // this room's picture keeps 0.3 of its colour (as its textures: pack_table.py, tex_sat)
                    const float grey = (e[0] + e[1] + e[2]) / 3.f;
                    for (float& c : e) c = grey + (c - grey) * .3f;
                }
                const bool green = m->emission.y > m->emission.x && m->emission.y > m->emission.z;
                for (float& c : e) c = std::min(1.f, c * m->emissionEnergy) * (1 - w) + w;
                if (g_dimTable && green) { e[0] = kMint[0]; e[1] = kMint[1]; e[2] = kMint[2]; }
                albedo = {e[0], e[1], e[2], albedo.w};
            } else if (m && (m->flags & MF_EMISSION)) {
                albedo.x = std::max(albedo.x, m->emission.x * m->emissionEnergy);
                albedo.y = std::max(albedo.y, m->emission.y * m->emissionEnergy);
                albedo.z = std::max(albedo.z, m->emission.z * m->emissionEnergy);
            }
        }
        if (vtx) {
            C3D_BindProgram(&g_shellProg);
            // stage 0: the texture squared (linear, as the lit path); stage 1: (that x the vertex colour + the
            // highlight, the vertex alpha, in white) x4
            C3D_TexEnv* e = C3D_GetTexEnv(0);
            C3D_TexEnvInit(e);
            C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE1, GPU_TEXTURE1, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
            C3D_TexEnvSrc(e, C3D_Alpha, GPU_CONSTANT, GPU_CONSTANT, GPU_CONSTANT);
            C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
            C3D_TexEnvColor(e, rgba(1, 1, 1, albedo.w));
            C3D_TexEnv* e1 = C3D_GetTexEnv(1);
            C3D_TexEnvInit(e1);
            C3D_TexEnvSrc(e1, C3D_RGB, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvOpRgb(e1, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
            C3D_TexEnvFunc(e1, C3D_RGB, GPU_MULTIPLY_ADD);
            C3D_TexEnvScale(e1, C3D_RGB, GPU_TEVSCALE_4);
            C3D_TexEnvSrc(e1, C3D_Alpha, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PREVIOUS);
            C3D_TexEnvFunc(e1, C3D_Alpha, GPU_REPLACE);
            g_stage01 = -1;   // the next ordinary draw sets its stages again
            Color sa = albedo;
            if (m && (m->flags & MF_GLOSSY)) {
                const float* t = sa.z > sa.x ? g_settings.shellBlank : g_settings.shellLive;
                sa.x = t[0]; sa.y = t[1]; sa.z = t[2];
            } else {
                sa.x *= g_settings.shellCapGain; sa.y *= g_settings.shellCapGain; sa.z *= g_settings.shellCapGain;
            }
            float lin[3] = {toLinear(sa.x), toLinear(sa.y), toLinear(sa.z)};
            float em[3] = {0, 0, 0};
            if (m && (m->flags & MF_EMISSION))
                for (int c = 0; c < 3; c++) em[c] = toLinear((&m->emission.x)[c]) * m->emissionEnergy * 0.25f;
            if (m && (m->flags & MF_GLOSSY)) for (int c = 0; c < 3; c++) em[c] += lin[c] * 0.12f;
            C3D_FVUnifSet(GPU_VERTEX_SHADER, g_shLocDiffuse, lin[0], lin[1], lin[2], 1.f);
            C3D_FVUnifSet(GPU_VERTEX_SHADER, g_shLocEmission, em[0], em[1], em[2], 0.f);
            C3D_FVec* lp = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_shLocLightPos, 4);
            C3D_FVec* lc = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_shLocLightCol, 4);
            for (int i = 0; i < 4; i++) {
                if (i < d.vlCount) {
                    lp[i] = g_lc[d.vlCand[i]].vpos;
                    lc[i] = FVec4_New(d.vlCol[i][0], d.vlCol[i][1], d.vlCol[i][2], d.vlCol[i][3] * g_settings.shellSpec);
                } else {
                    lp[i] = FVec4_New(0, 0, 0, 1);
                    lc[i] = FVec4_New(0, 0, 0, 0);
                }
            }
            if (g_ds.lightEnvBound) { C3D_LightEnvBind(nullptr); g_ds.lightEnvBound = false; }
        } else if (baked) {
            const float k = m->emissionEnergy;
            setupBakedStages(k, albedo.w);
            const float t = d.node->tint * (k >= 16.f ? 1.f : k >= 4.f ? k / 4.f : 1.f);
            if (g_ds.colour[0] != t / 254.f) {
                g_ds.colour[0] = t / 254.f;
                C3D_FVUnifSet(GPU_VERTEX_SHADER, g_locColour, t / 254.f, t * .5f, (g_bakedFlicker - 1.f) / 127.f, 0.f);
            }
        } else {
            setupGradingStages(g_gradeB, g_gradeC, 1.f, g_gradeOn);
            setupLightStages(!unshaded, albedo);
        }
        if (!vtx && !baked && g_ds.colour[0] != 0.f) {
            g_ds.colour[0] = 0.f;
            C3D_FVUnifSet(GPU_VERTEX_SHADER, g_locColour, 0.f, 1.f, 0.f, 0.f);
        }
        bindTexture(m);
        if (!d.cached) {
            int cull = 0;
            bool bitOff = g_settings.cullOffBit >= 0 && d.node >= &scene.node(0) && d.node < &scene.node(0) + scene.nodeCount() &&
                          (((d.node - &scene.node(0)) >> g_settings.cullOffBit) & 1);
            if (g_settings.cullBackfaces && !bitOff && !(m && (m->flags & MF_CULL_NONE)) && !glow) {
                bool front = m && (m->flags & MF_CULL_FRONT);
                if (g_settings.flipCull) front = !front;
                // a mirrored transform (negative scale) turns the winding over: cull the other side
                const Mat34& w = d.world;
                Vec3 bx = w.basis({1, 0, 0}), by = w.basis({0, 1, 0}), bz = w.basis({0, 0, 1});
                if (dot(bx, cross(by, bz)) < 0.f) front = !front;
                cull = front ? 2 : 1;
            }
            d.cull = (signed char)cull;
            toC3D(view * d.world, d.mv);
            if (g_shadowActive) {
                const Mat34& w = d.world;
                for (int r = 0; r < 3; r++) {
                    const float* R = g_shadowRows[r];
                    float c[4];
                    for (int k = 0; k < 4; k++) c[k] = R[0] * w.m[0][k] + R[1] * w.m[1][k] + R[2] * w.m[2][k];
                    c[3] += R[3];
                    d.shadowRows[r].x = c[0]; d.shadowRows[r].y = c[1]; d.shadowRows[r].z = c[2]; d.shadowRows[r].w = c[3];
                }
            }
            d.cached = true;
        }
        const int cull = d.cull;
        if (cull != g_ds.cull) {
            // Godot's front faces wind clockwise: "front" for the PICA is the counter-clockwise side, so its names are
            // the other way round (BACK_CCW threw away the very side to be seen: the table's health symbols)
            C3D_CullFace(cull == 0 ? GPU_CULL_NONE : cull == 2 ? GPU_CULL_BACK_CCW : GPU_CULL_FRONT_CCW);
            g_ds.cull = cull;
        }
        int blend = !alpha ? 0 : (m && (m->flags & MF_ADD)) ? 2 : 1;
        if (blend != g_ds.blend) {
            if (blend == 2) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
            else if (blend == 1) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
            else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
            g_ds.blend = blend;
        }
        int depth = !alpha ? 0 : (m && (m->flags & MF_NO_DEPTH)) ? 2 : 1;
        if (depth != g_ds.depth) {
            if (depth == 0) C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
            else C3D_DepthTest(depth == 1, GPU_GREATER, GPU_WRITE_COLOR);
            g_ds.depth = depth;
        }
        bool scissor = m && (m->flags & MF_SCISSOR);
        int atest = scissor ? (int)(m->scissor * 255) : alpha ? 0 : -2;
        if (atest != g_ds.atest) {
            C3D_AlphaTest(atest != -2, GPU_GREATER, atest < 0 ? 0 : atest);
            g_ds.atest = atest;
        }
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locMV, &d.mv);
        if (g_shadowActive) {
            C3D_FVec* u = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_locShadow, 3);
            u[0] = d.shadowRows[0]; u[1] = d.shadowRows[1]; u[2] = d.shadowRows[2];
        }
        float uv[4] = {m ? m->uvScale[0] : 1.f, m ? -m->uvScale[1] : -1.f, m ? m->uvOffset[0] : 0.f, m ? 1.f - m->uvOffset[1] : 1.f};
        if (std::memcmp(uv, g_ds.uv, sizeof uv) != 0) {
            C3D_FVUnifSet(GPU_VERTEX_SHADER, g_locUV, uv[0], uv[1], uv[2], uv[3]);
            std::memcpy(g_ds.uv, uv, sizeof uv);
        }
        if (!d.verts) continue;   // a skinned buffer that could not be allocated
        C3D_BufInfo* bi = C3D_GetBufInfo();
        BufInfo_Init(bi);
        BufInfo_Add(bi, d.verts, sizeof(fmt::Vertex), 3, 0x210);
        C3D_DrawElements(GPU_TRIANGLES, d.surf->idxCount, C3D_UNSIGNED_SHORT, d.surf->indices);
        if (vtx) { C3D_BindProgram(&g_prog); g_ds.colour[0] = -1.f; }   // the shells' program has lights in that register
        {
            double px = d.area * g_targetPix;
            bool litDraw = g_settings.lighting && !(m && (m->flags & MF_UNSHADED));
            g_stats.gpu[GF_FRAG] += px;
            if (litDraw) g_stats.gpu[GF_FRAG_LIGHT] += px * std::min(kLightSlots, __builtin_popcount(d.lightMask));
            if (m && m->albedoTex >= 0) g_stats.gpu[GF_FRAG_TEX] += px;
            if (alpha) g_stats.gpu[GF_FRAG_BLEND] += px;
            g_stats.gpu[GF_VERTS] += d.surf->idxCount;
            g_stats.gpu[GF_DRAWS] += 1;
        }
        g_stats.draws++;
        g_stats.tris += d.surf->idxCount / 3;
    }
}

// ---------------------------------------------------------------- shadow map
// One perspective shadow map from the table's main overhead light ("light_tabletop interior"), looking
// straight down. Lights that cast shadows in the original are attenuated by it (docs/decisions.md).
struct Caster { const fmt::Vertex* verts; const Surface* surf; Mat34 world; uint32_t serial; };
uint64_t g_shadowHash = 0;
std::vector<Caster> g_casters;
Vec3 g_shadowFocus{-2.f, 0.f, 0.f};   // table centre (top surface)
Vec3 g_tableMin{-14, -1, -11}, g_tableMax{10, 0.05f, 11};

// what lies inside the table, seen when it opens: the interior machinery and its blinkers. Flagged by node when
// the table's scene is first rendered (the title menu, rendered before it, has no table).
std::vector<char> g_underNode;

void renderShadowMap(Scene& scene, SceneCache& cache) {
    g_shadowActive = false;
    if (!g_settings.shadows || !g_shadowTarget) return;
    if (!g_tableGiven && g_tableScene != &scene && scene.find("tabletop parent/main tabletop") >= 0) {
        g_tableFound = true;
        g_tableScene = &scene;
        int t = scene.find("tabletop parent/main tabletop");
        g_underNode.assign(scene.nodeCount(), 0);
        for (const char* root : {"tabletop parent/tabletop interior_table pivot"}) {
            int r = scene.find(root);
            if (r < 0) continue;
            g_underNode[r] = 1;
            for (int k = r + 1; k < scene.nodeCount(); k++)   // children follow their parent in the node list
                if (scene.node(k).parent >= 0 && g_underNode[scene.node(k).parent]) g_underNode[k] = 1;
        }
        // the shadow map keeps its tuned default frame: the tabletop's own bounds reframe it and streak the rim
        if (false && t >= 0 && scene.node(t).mesh >= 0) {
            const Node& tn = scene.node(t);
            const Mesh& m = scene.meshes()[tn.mesh];
            Vec3 a = tn.world.xform(m.aabbMin), b = tn.world.xform(m.aabbMax);
            g_tableMin = {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
            g_tableMax = {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
            g_shadowFocus = (g_tableMin + g_tableMax) * 0.5f;
            g_shadowFocus.y = g_tableMax.y;
        }
    }
    // Virtual light at the energy-weighted centre of the shadow-casting lights that reach the table
    // (layer 1) near the camera focus: one map stands in for the original's per-light cube maps.
    Vec3 acc;
    float wsum = 0;
    struct SL { int node; float peak; } sl[kMaxShadowLights];
    int nsl = 0, want = std::min(kMaxShadowLights, std::max(0, g_settings.shadowLights));
    for (int i : cache.lightNodes) {
        const Node& n = scene.node(i);
        if (!n.visibleInTree || !n.castShadow || n.lightEnergy <= 0.f || !(n.cullMask & 1u)) continue;
        Vec3 o = n.world.origin();
        // only the lights hanging over the table: near it, above it, and actually reaching it
        if (length(o - g_shadowFocus) > std::min(n.lightRange, 15.f) || o.y < g_shadowFocus.y + 1.f) continue;
        acc += o * n.lightEnergy;
        wsum += n.lightEnergy;
        // the strongest few take the map, ranked by peak (steady through a flicker), ties by node
        float pk = std::max(cache.peak[i], n.lightEnergy);
        int at = nsl;
        while (at > 0 && (sl[at - 1].peak < pk || (sl[at - 1].peak == pk && sl[at - 1].node > i))) at--;
        if (at >= want) continue;
        for (int k = std::min(nsl, want - 1); k > at; k--) sl[k] = sl[k - 1];
        sl[at] = {i, pk};
        nsl = std::min(nsl + 1, want);
    }
    g_shadowNodeCount = nsl;
    for (int k = 0; k < nsl; k++) g_shadowNode[k] = sl[k].node;
    if (wsum <= 0.f) return;
    Vec3 lp = acc * (1.f / wsum);
    // light frame: looking down -Y, x along +X
    Mat34 lw = Mat34::identity();
    lw.m[0][0] = 1; lw.m[1][0] = 0; lw.m[2][0] = 0;     // X
    lw.m[0][1] = 0; lw.m[1][1] = 0; lw.m[2][1] = -1;    // Y
    lw.m[0][2] = 0; lw.m[1][2] = 1; lw.m[2][2] = 0;     // Z (camera looks along -Z = down)
    lw.m[0][3] = lp.x; lw.m[1][3] = lp.y; lw.m[2][3] = lp.z;
    g_shadowView = inverse(lw);
    float fov = deg2rad(g_settings.shadowFov), znear = 0.3f, zfar = g_settings.shadowFar;
    float f = 1.f / std::tan(fov * 0.5f);
    float S[3][3] = {{0.5f * f / zfar, 0, -0.5f / zfar}, {0, 0.5f * f / zfar, -0.5f / zfar}, {0, 0, -1.f / zfar}};
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 4; k++)
            g_shadowRows[r][k] = S[r][0] * g_shadowView.m[0][k] + S[r][1] * g_shadowView.m[1][k] + S[r][2] * g_shadowView.m[2][k];

    {
        int fm = g_settings.shadowFlip;
        if (fm == 4) for (int k = 0; k < 4; k++) std::swap(g_shadowRows[0][k], g_shadowRows[1][k]);
        if (fm == 1 || fm == 3) for (int k = 0; k < 4; k++) g_shadowRows[1][k] = g_shadowRows[2][k] - g_shadowRows[1][k];
        if (fm == 2 || fm == 3) for (int k = 0; k < 4; k++) g_shadowRows[0][k] = g_shadowRows[2][k] - g_shadowRows[0][k];
    }
    // casters: opaque/scissor meshes inside the light frustum
    g_casters.clear();
    float tanH = std::tan(fov * 0.5f);
    auto& skinMap = g_skin[&scene];
    for (int i : cache.meshNodes) {
        const Node& n = scene.node(i);
        if (!n.visibleInTree || n.transparency > 0.01f || !(n.layers & 0xFFFFF)) continue;   // layer 0 = hidden
        bool skinned = n.skin >= 0 && n.skeletonNode >= 0;
        const Mat34& world = skinned ? scene.node(n.skeletonNode).world : n.world;
        const Mesh& mesh = scene.meshes()[n.mesh];
        float depth;
        if (!skinned) {
            Mat34 lvm = g_shadowView * world;
            if (!visibleAABB(lvm, mesh.aabbMin, mesh.aabbMax, tanH, tanH, znear, zfar, depth)) continue;
            Vec3 e = (mesh.aabbMax - mesh.aabbMin) * 0.5f;
            float ez = std::fabs(lvm.m[2][0]) * e.x + std::fabs(lvm.m[2][1]) * e.y + std::fabs(lvm.m[2][2]) * e.z;
            if (depth - ez < g_settings.shadowCasterNear) continue;
            // world AABB: must reach above the table surface and overlap the table area
            Vec3 wc = world.xform((mesh.aabbMin + mesh.aabbMax) * 0.5f), we;
            for (int r = 0; r < 3; r++)
                we[r] = std::fabs(world.m[r][0]) * e.x + std::fabs(world.m[r][1]) * e.y + std::fabs(world.m[r][2]) * e.z;
            if (wc.y + we.y < g_tableMax.y + 0.02f) continue;
            if (wc.x + we.x < g_tableMin.x || wc.x - we.x > g_tableMax.x || wc.z + we.z < g_tableMin.z || wc.z - we.z > g_tableMax.z) continue;
            if (we.x > 6.f && we.z > 6.f) continue;   // room-sized geometry (ceilings, the table itself)
        }
        if (skinned) skinNode(scene, n, skinMap[i]);
        for (int s = 0; s < mesh.surfaceCount; s++) {
            const Surface& surf = scene.surfaces()[mesh.firstSurface + s];
            int mi = n.matOverride >= 0 ? n.matOverride
                   : (s < (int)n.surfOverride.size() && n.surfOverride[s] >= 0) ? n.surfOverride[s] : surf.material;
            const Material* m = mi >= 0 ? &scene.materials()[mi] : nullptr;
            if (m && (m->flags & (MF_ALPHA | MF_ADD | MF_SHADER | MF_UNSHADED))) continue;
            const fmt::Vertex* cv = skinned ? skinMap[i][s].verts : surf.verts;
            if (!cv) continue;   // a skinned buffer that could not be allocated
            g_casters.push_back({cv, &surf, world, skinned ? scene.node(n.skeletonNode).poseSerial : 0u});
        }
    }

    if (g_props) {
        for (const Prop& p : *g_props) {
            if (!p.visible || !p.scene || !p.castShadow) continue;
            SceneCache& pc = cacheFor(*p.scene);
            for (int i : pc.meshNodes) {
                const Node& n = p.scene->node(i);
                if (!n.visibleInTree || n.transparency > 0.01f || !(n.layers & 0xFFFFF) || n.shellLit) continue;
                Mat34 world = p.world * n.world;
                const Mesh& mesh = p.scene->meshes()[n.mesh];
                float depth;
                if (!visibleAABB(g_shadowView * world, mesh.aabbMin, mesh.aabbMax, tanH, tanH, znear, zfar, depth)) continue;
                for (int s = 0; s < mesh.surfaceCount; s++) {
                    const Surface& surf = p.scene->surfaces()[mesh.firstSurface + s];
                    int mi = n.matOverride >= 0 ? n.matOverride
                           : (s < (int)n.surfOverride.size() && n.surfOverride[s] >= 0) ? n.surfOverride[s] : surf.material;
                    const Material* m = mi >= 0 ? &p.scene->materials()[mi] : nullptr;
                    if (m && (m->flags & (MF_ALPHA | MF_ADD | MF_SHADER | MF_UNSHADED))) continue;
                    g_casters.push_back({surf.verts, &surf, world, 0u});
                }
            }
        }
    }
    if (g_settings.shadowNoCasters) g_casters.clear();
    // Re-render only when something that casts moved (most frames at the table are static).
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](const void* p, size_t n) {
        const uint8_t* b = (const uint8_t*)p;
        for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    };
    mix(&lp, sizeof lp);
    mix(&g_settings.shadowSoftness, sizeof(float));
    for (const Caster& c : g_casters) {
        mix(&c.surf, sizeof c.surf);
        mix(&c.world, sizeof c.world);
        mix(&c.serial, sizeof c.serial);
    }
    g_shadowActive = true;
    if (h == g_shadowHash) { g_stats.shadowDraws = 0; return; }
    // hardware: the map costs several passes over every caster; when things move (the dealer's idle bob) it is
    // redrawn every other frame, the map a frame behind in between
    static unsigned shadowFrame = 0;
    if ((shadowFrame++ & 1) && g_shadowHash != 0) { g_stats.shadowDraws = 0; return; }
    g_shadowHash = h;

    C3D_RenderTargetClear(g_shadowTarget, C3D_CLEAR_COLOR, 0xFFFFFFFF, 0);
    C3D_FrameDrawOn(g_shadowTarget);
    C3D_BindProgram(&g_shadowProg);
    C3D_SetAttrInfo(&g_attr);
    C3D_LightEnvBind(nullptr);
    C3D_FragOpMode(GPU_FRAGOPMODE_SHADOW);
    C3D_DepthMap(false, -1.0f, 0.0f);     // W-buffer: depth = interpolated clip z (linear)
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnvBufUpdate(C3D_RGB, 0);
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e, C3D_Both, GPU_CONSTANT, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, g_sLocDepth, -1.f / zfar, 0, 0, 0);
    C3D_Mtx base;
    Mtx_Persp(&base, fov, 1.0f, znear, zfar, false);
    // Pass 0 writes depth (green 0 = full shadow). Penumbra passes shift the casters by a few texels in
    // light space and write a partial "lit" intensity (green > 0): the hardware keeps the minimum, and
    // a lit sample returns that intensity, which gives a soft gradient around each shadow.
    struct Pass { float dx, dy; u8 green; };
    float o1 = g_settings.shadowSoftness * 2.f / kShadowSize, o2 = o1 * 2.f;
    const Pass passes[] = {
        {0, 0, 0},
        {o1, 0, 120}, {-o1, 0, 120}, {0, o1, 120}, {0, -o1, 120},
        {o2, o2, 190}, {-o2, o2, 190}, {o2, -o2, 190}, {-o2, -o2, 190},
    };
    // the centre and the four near offsets: the outer ring added little but cost 4 more passes over every caster
    int npass = g_settings.shadowSoftness > 0.f ? 5 : 1;
    int draws = 0;
    for (int pi = 0; pi < npass; pi++) {
        const Pass& ps = passes[pi];
        C3D_TexEnvColor(e, 0xFF000000u | ((u32)ps.green << 8));
        C3D_Mtx proj = base;
        // clip.x += dx * clip.w  (row 3 of a perspective matrix is (0,0,-1,0))
        for (int c = 0; c < 4; c++) {
            proj.r[0].c[3 - c] += ps.dx * proj.r[3].c[3 - c];
            proj.r[1].c[3 - c] += ps.dy * proj.r[3].c[3 - c];
        }
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_sLocProj, &proj);
        for (const Caster& c : g_casters) {
            C3D_Mtx mv;
            toC3D(g_shadowView * c.world, mv);
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_sLocMV, &mv);
            C3D_BufInfo* bi = C3D_GetBufInfo();
            BufInfo_Init(bi);
            BufInfo_Add(bi, c.verts, sizeof(fmt::Vertex), 3, 0x210);
            C3D_DrawElements(GPU_TRIANGLES, c.surf->idxCount, C3D_UNSIGNED_SHORT, c.surf->indices);
            g_stats.gpu[GF_SHADOW_VERTS] += c.surf->idxCount;
            draws++;
        }
    }
    g_stats.shadowDraws = draws;
    g_stats.gpu[GF_SHADOW_PIX] += (double)npass * kShadowSize * kShadowSize;
    C3D_FragOpMode(GPU_FRAGOPMODE_GL);
    C3D_DepthMap(true, -1.0f, 0.0f);
    C3D_TexEnvInit(e);
}

// The muzzle flash's contrast spike (Godot's adjustment_contrast, mix(0.5, colour, c)) on top of the graded frame:
// y = k(x - 0.5) + 0.5 as a reverse-subtract of 0.5 - 0.5/k, then x k by blending with the frame itself (one pass
// per factor of 2). Two or three full-screen fills, only for the 0.3 s after a shot.
float g_postContrast = 1.f;
void contrastPass(float k) {
    C3D_LightEnvBind(nullptr);
    C3D_Mtx ortho, id;
    Mtx_OrthoTilt(&ortho, 0.0, 400.0, 0.0, 240.0, -1.0, 1.0, true);
    Mtx_Identity(&id);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locProj, &ortho);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locMV, &id);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, g_locUV, 1, 1, 0, 0);
    for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnvBufUpdate(C3D_RGB, 0);
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e, C3D_Both, GPU_CONSTANT, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_ColorLogicOp(GPU_LOGICOP_COPY);
    C3D_BufInfo* bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, g_quad, sizeof(fmt::Vertex), 3, 0x210);
    auto grey = [](float v) { u32 c = (u32)(clampf(v, 0.f, 1.f) * 255.f + 0.5f); return 0xFF000000u | c << 16 | c << 8 | c; };
    // frame - (0.5 - 0.5/k), floored at 0 (where the result would clip anyway)
    C3D_TexEnvColor(e, grey(0.5f - 0.5f / k));
    C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
    C3D_DrawArrays(GPU_TRIANGLE_STRIP, 0, 4);
    g_stats.gpu[GF_POST_PIX] += g_targetPix;
    // frame x k: frame + frame x (f - 1) per pass, f <= 2
    int n = k > 2.f ? 2 : 1;
    float f = n == 2 ? std::sqrt(k) : k;
    C3D_TexEnvColor(e, grey(f - 1.f));
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_DST_COLOR, GPU_ONE, GPU_ZERO, GPU_ONE);
    for (int i = 0; i < n; i++) {
        C3D_DrawArrays(GPU_TRIANGLE_STRIP, 0, 4);
        g_stats.gpu[GF_POST_PIX] += g_targetPix;
    }
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_TexEnvInit(e);
    g_ds = DrawState{};
    g_envKey = EnvKey{};
    g_stage01 = -1;
}

void posterize() {
    C3D_LightEnvBind(nullptr);
    C3D_Mtx ortho, id;
    Mtx_OrthoTilt(&ortho, 0.0, 400.0, 0.0, 240.0, -1.0, 1.0, true);
    Mtx_Identity(&id);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locProj, &ortho);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locMV, &id);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, g_locUV, 1, 1, 0, 0);
    for (int i = 0; i < 6; i++) {
        C3D_TexEnv* e = C3D_GetTexEnv(i);
        C3D_TexEnvInit(e);
    }
    C3D_TexEnvBufUpdate(C3D_RGB, 0);
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e, C3D_Both, GPU_CONSTANT, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
    C3D_TexEnvColor(e, 0xFFE0E0E0);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_ColorLogicOp(GPU_LOGICOP_AND);
    C3D_BufInfo* bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, g_quad, sizeof(fmt::Vertex), 3, 0x210);
    C3D_DrawArrays(GPU_TRIANGLE_STRIP, 0, 4);
    C3D_ColorLogicOp(GPU_LOGICOP_COPY);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    g_ds = DrawState{};
    g_envKey = EnvKey{};
    g_stage01 = -1;
}

}  // namespace

// Top-screen targets. Anti-aliasing renders larger and lets the display transfer downsample:
// half smoothing: 2x along the framebuffer width (480x400 -> 240x400), mono and each stereo eye.
int g_topMode = -1;   // 0 plain mono/stereo, 1 AA mono (2x along one axis)
int g_topEyes = 0;
bool g_aaNoRoom = false;   // the larger target did not fit in VRAM: drawn plain, the player's setting left as it is
void ensureTopTargets(bool stereo) {
    // stereo already draws everything twice: supersampling there would make it four times mono's fill. With the
    // slider up the eyes are plain 400x240.
    int mode = g_settings.antialias && !stereo && !g_aaNoRoom ? 1 : 0;
    int eyes = stereo ? 2 : 1;
    if (mode == g_topMode && (mode != 0 || eyes <= g_topEyes)) return;
    for (int eye = 0; eye < 2; eye++)
        if (g_top[eye]) { C3D_RenderTargetDelete(g_top[eye]); g_top[eye] = nullptr; }
    int w = 240, h = 400;
    u32 scale = GX_TRANSFER_SCALE_NO;
    // half smoothing: 2x along the framebuffer width only (half the fill of 2x2; the 3DS's GPU is the limit)
    if (mode == 1) { w = 480; scale = GX_TRANSFER_SCALE_X; }
    u32 flags = (kDisplayTransferFlags & ~GX_TRANSFER_SCALING(3)) | GX_TRANSFER_SCALING(scale);
    int make = mode == 1 ? 1 : 2;
    for (int eye = 0; eye < make; eye++) {
        g_top[eye] = C3D_RenderTargetCreate(w, h, GPU_RB_RGBA8, depthType(GPU_RB_DEPTH24_STENCIL8));
        if (!g_top[eye] && mode != 0) {        // out of VRAM: fall back to no AA
            g_aaNoRoom = true;
            g_topMode = -1;
            ensureTopTargets(stereo);
            return;
        }
        if (!g_top[eye]) break;                // no right eye: drawTop draws one
        C3D_RenderTargetSetOutput(g_top[eye], GFX_TOP, eye == 0 ? GFX_LEFT : GFX_RIGHT, flags);
    }
    g_topMode = mode;
    g_topEyes = make;
}

Settings& settings() { return g_settings; }
void setProps(const std::vector<Prop>* props) { g_props = props; }
void setPostContrast(float k) { g_postContrast = k; }
void loadGpuCosts() { loadGpuCostsImpl(); }
float gpuEstimateMs(const Stats& s) { return gpuEstimateMsImpl(s); }
float gpuPartMs(const Stats& s, int i) { return i >= 0 && i < GF_COUNT ? (float)(s.gpu[i] * g_gpuCost[i] / 1e6) : 0.f; }

const Stats& stats() { return g_stats; }
C3D_RenderTarget* topTarget(int eye) { return g_top[eye & 1]; }
C3D_RenderTarget* bottomTarget() { return g_bottom; }
float slider() { return g_settings.sliderOverride >= 0.f ? g_settings.sliderOverride : osGet3DSliderState(); }

bool init() {
    Scene::onDestroy = forgetScene;
    gfxInitDefault();
    gfxSet3D(true);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 16);   // heavy frames (shadows + a bottom render) must not run out mid-frame
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS * 4);    // every glyph, puff and shell on both screens shares this per frame
    C2D_Prepare();
    ensureTopTargets(false);
    g_bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    g_dvlb = DVLB_ParseFile((u32*)scene3d_shbin, scene3d_shbin_size);
    shaderProgramInit(&g_prog);
    shaderProgramSetVsh(&g_prog, &g_dvlb->DVLE[0]);
    g_locProj = shaderInstanceGetUniformLocation(g_prog.vertexShader, "projection");
    g_locMV = shaderInstanceGetUniformLocation(g_prog.vertexShader, "modelView");
    g_locUV = shaderInstanceGetUniformLocation(g_prog.vertexShader, "uvXform");

    g_locShadow = shaderInstanceGetUniformLocation(g_prog.vertexShader, "shadowMtx");
    g_locColour = shaderInstanceGetUniformLocation(g_prog.vertexShader, "vtxColour");
    g_shellDvlb = DVLB_ParseFile((u32*)shell_shbin, shell_shbin_size);
    if (g_shellDvlb) {
        shaderProgramInit(&g_shellProg);
        shaderProgramSetVsh(&g_shellProg, &g_shellDvlb->DVLE[0]);
        shaderInstance_s* si = g_shellProg.vertexShader;
        g_shLocLightPos = shaderInstanceGetUniformLocation(si, "lightPos");
        g_shLocLightCol = shaderInstanceGetUniformLocation(si, "lightCol");
        g_shLocDiffuse = shaderInstanceGetUniformLocation(si, "matDiffuse");
        g_shLocEmission = shaderInstanceGetUniformLocation(si, "matEmission");
        // it shares the scene program's projection, model-view and uv registers (set once per eye / per draw)
        g_shellProgOk = shaderInstanceGetUniformLocation(si, "projection") == g_locProj &&
                        shaderInstanceGetUniformLocation(si, "modelView") == g_locMV &&
                        shaderInstanceGetUniformLocation(si, "uvXform") == g_locUV &&
                        shaderInstanceGetUniformLocation(si, "shadowMtx") == g_locShadow && g_shLocLightPos >= 0;
#if BR3DS_DEV
        br::at::log("shell program %s (lightPos %d lightCol %d)", g_shellProgOk ? "ok" : "MISMATCH", g_shLocLightPos, g_shLocLightCol);
#endif
    }
    g_shadowDvlb = DVLB_ParseFile((u32*)shadow_shbin, shadow_shbin_size);
    shaderProgramInit(&g_shadowProg);
    shaderProgramSetVsh(&g_shadowProg, &g_shadowDvlb->DVLE[0]);
    g_sLocProj = shaderInstanceGetUniformLocation(g_shadowProg.vertexShader, "projection");
    g_sLocMV = shaderInstanceGetUniformLocation(g_shadowProg.vertexShader, "modelView");
    g_sLocDepth = shaderInstanceGetUniformLocation(g_shadowProg.vertexShader, "depthParams");
    if (C3D_TexInitShadow(&g_shadowTex, kShadowSize, kShadowSize)) {
        g_shadowTarget = C3D_RenderTargetCreateFromTex(&g_shadowTex, GPU_TEXFACE_2D, 0, kNoDepth);
        C3D_TexSetFilter(&g_shadowTex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&g_shadowTex, GPU_CLAMP_TO_BORDER, GPU_CLAMP_TO_BORDER);
        g_shadowTex.border = 0xFFFFFFFF;
    }

    AttrInfo_Init(&g_attr);
    AttrInfo_AddLoader(&g_attr, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(&g_attr, 1, GPU_BYTE, 4);
    AttrInfo_AddLoader(&g_attr, 2, GPU_FLOAT, 2);

    C3D_LightEnvInit(&g_lightEnv);
    // the specular lobe (D0 on N.H): only materials with a specular colour (MF_SPECULAR) show it
    LightLut_Phong(&g_specLut, 14.f);   // bound only around MF_SPECULAR draws: a LUT costs every lit pixel
    C3D_LightEnvShadowMode(&g_lightEnv, GPU_SHADOW_PRIMARY);
    C3D_LightEnvShadowSel(&g_lightEnv, 0);
    for (int i = 0; i < kLightSlots; i++) {
        C3D_LightInit(&g_lights[i], &g_lightEnv);
        C3D_LightDistAttnEnable(&g_lights[i], true);
        C3D_LightEnable(&g_lights[i], false);
        g_slotNode[i] = -1;
        g_slotE0[i] = -1;
    }

    C3D_TexInit(&g_white, 8, 8, GPU_RGBA8);
    std::vector<u32> white(64, 0xFFFFFFFF);
    C3D_TexUpload(&g_white, white.data());

    g_quad = (fmt::Vertex*)linearAlloc(sizeof(fmt::Vertex) * 4);
    const float qx[4] = {0, 400, 0, 400}, qy[4] = {0, 0, 240, 240};
    for (int i = 0; i < 4; i++) {
        g_quad[i] = {};
        g_quad[i].pos[0] = qx[i];
        g_quad[i].pos[1] = qy[i];
        g_quad[i].pos[2] = 0.5f;
        g_quad[i].nrm[2] = 127;
    }
    GSPGPU_FlushDataCache(g_quad, sizeof(fmt::Vertex) * 4);
    return g_dvlb != nullptr;
}

void setTable(const Scene* scene, Vec3 focus, Vec3 min, Vec3 max) {
    g_tableGiven = g_tableFound = g_dimTable = scene != nullptr;
    g_tableScene = scene;
    g_underNode.clear();
    g_shadowHash = 0;
    if (scene) { g_shadowFocus = focus; g_tableMin = min; g_tableMax = max; }
    else { g_shadowFocus = {-2.f, 0.f, 0.f}; g_tableMin = {-14, -1, -11}; g_tableMax = {10, 0.05f, 11}; }
}

void setBakedLights(Vec3 moonDir, Vec3 moon, Vec3 lampPos, Vec3 lamp) {
    g_bakedDir = normalize(moonDir);
    g_bakedMoon = moon;
    g_bakedLamp = lampPos;
    g_bakedLampCol = lamp;
}

void setBakedFlicker(float lamp) { g_bakedFlicker = lamp; }

void unloadTextures() {
    for (size_t i = 0; i < g_tex.size(); i++)
        if (g_texOk[i]) C3D_TexDelete(&g_tex[i]);
    g_tex.clear();
    g_texOk.clear();
}

void exit() {
    unloadTextures();
    C3D_TexDelete(&g_white);
    if (g_quad) linearFree(g_quad);
    shaderProgramFree(&g_prog);
    if (g_dvlb) DVLB_Free(g_dvlb);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
}

// Low memory (an Old 3DS): a mipmapped texture keeps its levels but the first, each one size down. Its first level
// was the larger part (three quarters of it): the textures take about a quarter of their memory.
static bool dropFirstLevel(C3D_Tex& t) {
    if (t.maxLevel < 1 || t.width < 16 || t.height < 16) return false;
    C3D_Tex n;
    C3D_TexInitParams p{(u16)(t.width / 2), (u16)(t.height / 2), (u8)(t.maxLevel - 1), t.fmt, GPU_TEX_2D, false};
    if (!C3D_TexInitWithParams(&n, nullptr, p)) return false;
    u32 size0 = 0;
    C3D_TexGetImagePtr(&t, t.data, 0, &size0);
    // (a texture's size is its first level's: the chain below it follows on)
    std::memcpy(n.data, (const u8*)t.data + size0, C3D_TexCalcTotalSize(n.size, n.maxLevel));
    n.param = t.param;
    n.border = t.border;
    n.lodBias = t.lodBias;
    GSPGPU_FlushDataCache(n.data, C3D_TexCalcTotalSize(n.size, n.maxLevel));
    C3D_TexDelete(&t);
    t = n;
    return true;
}

bool loadTextures(const char* dir, bool lowMemory) {
    unloadTextures();
    char path[256];
    std::snprintf(path, sizeof path, "%s/index.txt", dir);
    FILE* idx = std::fopen(path, "r");
    if (!idx) return false;
    int id, w, h, a;
    char fmtName[32], src[512];
    std::vector<int> ids;
    std::vector<int> keepSize;   // low memory: textures kept at full size anyway
    while (std::fscanf(idx, "%d %d %d %d %31s %511[^\n]", &id, &w, &h, &a, fmtName, src) == 6) {
        ids.push_back(id);
        // the title logo (thin strokes made for the top screen's 400 x 240: halved they broke into specks) and the
        // printed release forms (read close up)
        if (std::strstr(src, "logo1 main buckshot") || std::strstr(src, "release form")) keepSize.push_back(id);
    }
    std::fclose(idx);
    int maxId = 0;
    for (int i : ids) maxId = std::max(maxId, i);
    g_tex.assign(maxId + 1, C3D_Tex{});
    g_texOk.assign(maxId + 1, false);
    // whole-file reads: one romfs request per texture (stdio import issues many small reads)
    std::vector<uint8_t> buf;
    for (int i : ids) {
        busy();
        std::snprintf(path, sizeof path, "%s/%d.t3x", dir, i);
        FILE* f = std::fopen(path, "rb");
        if (!f) continue;
        std::fseek(f, 0, SEEK_END);
        long sz = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        buf.resize(sz > 0 ? sz : 0);
        size_t got = sz > 0 ? std::fread(buf.data(), 1, sz, f) : 0;
        std::fclose(f);
        if (got != (size_t)sz) continue;
        Tex3DS_Texture t3x = Tex3DS_TextureImport(buf.data(), buf.size(), &g_tex[i], nullptr, false);
        if (t3x) {
            Tex3DS_TextureFree(t3x);
            g_texOk[i] = true;
            if (lowMemory && std::find(keepSize.begin(), keepSize.end(), i) == keepSize.end()) dropFirstLevel(g_tex[i]);
        }
#if BR3DS_DEV
        else br::at::log("tex %d failed (%ld bytes, linear free %luK)", i, sz, (unsigned long)(linearSpaceFree() / 1024));
#endif
    }
    return true;
}

// The slider as frameBegin read it. The system updates the real one at any time, so a second read later in the
// frame can disagree: with anti-aliasing on, the right eye has no target until frameBegin makes one, and
// drawing stereo into it then was a data abort.
static float g_frameSlider = 0.f;

void frameBegin() {
    g_frameSlider = slider();
    ensureTopTargets(g_frameSlider > 0.f);
    g_frame++;
    g_stats = Stats{};
    g_stats.gpu[GF_FRAME] = 1;
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
}

// The scene (and props) seen from `cam` into `eyes` targets (2 = stereo pair) at `aspect`.
static int g_isolate = -1;   // renderView: draw only this node's subtree (-1 all)

// A shell (a tray prop, or the ejected / examined shell in the table scene): the lights that reach its centre,
// for its own vertex program, or summed for the flat draw. It takes no shadow.
static void shellLight(Draw& d, Scene& sc, const Node& n, const Mat34& world, const Mesh& mesh, uint32_t lm) {
    d.noShadow = true;
    // the brass sleeve: the non-plastic surface of a mesh that also holds the plastic (not the separate end disc)
    bool glossy = d.mat && (d.mat->flags & MF_GLOSSY), plastic = false;
    for (int k = 0; k < mesh.surfaceCount; k++) {
        // as drawn: the node's overrides first (the ejected shell takes its brass and plastic from them)
        int mi = n.matOverride >= 0 ? n.matOverride
               : (k < (int)n.surfOverride.size() && n.surfOverride[k] >= 0) ? n.surfOverride[k] : sc.surfaces()[mesh.firstSurface + k].material;
        if (mi >= 0 && (sc.materials()[mi].flags & MF_GLOSSY)) plastic = true;
    }
    bool brass = false;
    for (int k = 0; k < mesh.surfaceCount; k++) {
        int mi = n.matOverride >= 0 ? n.matOverride
               : (k < (int)n.surfOverride.size() && n.surfOverride[k] >= 0) ? n.surfOverride[k] : sc.surfaces()[mesh.firstSurface + k].material;
        if (mi >= 0 && !(sc.materials()[mi].flags & MF_GLOSSY)) brass = true;
    }
    // The brass sleeve and the plastic casing coincide where they overlap: on the console the two took turns in
    // front, and a slightly thinner casing was not enough (the depth buffer cannot part them at the table's
    // distance). The casing's part inside the sleeve is hidden by it anyway: it is drawn shortened along its long
    // axis, its end pulled to just inside the sleeve's open edge (its visible length the same), and a little
    // thinner for the short overlap left. No overlap, so nothing to fight; unlike a depth offset, nothing else
    // (the tray's lid flipping over them, the end disc) shows through.
    if (glossy && brass && g_settings.shellCasingShrink < 1.f) {
        Vec3 ext = mesh.aabbMax - mesh.aabbMin, c = (mesh.aabbMin + mesh.aabbMax) * 0.5f;
        int axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : ext.y >= ext.z ? 1 : 2;
        // the casing's and the sleeve's extents along the axis
        float c0 = 1e9f, c1 = -1e9f, b0 = 1e9f, b1 = -1e9f;
        for (int k = 0; k < mesh.surfaceCount; k++) {
            const Surface& sf = sc.surfaces()[mesh.firstSurface + k];
            int mi = n.matOverride >= 0 ? n.matOverride
                   : (k < (int)n.surfOverride.size() && n.surfOverride[k] >= 0) ? n.surfOverride[k] : sf.material;
            bool g = mi >= 0 && (sc.materials()[mi].flags & MF_GLOSSY);
            float lo = (&sf.aabbMin.x)[axis], hi = (&sf.aabbMax.x)[axis];
            if (g) { c0 = std::min(c0, lo); c1 = std::max(c1, hi); }
            else { b0 = std::min(b0, lo); b1 = std::max(b1, hi); }
        }
        float s[3] = {g_settings.shellCasingShrink, g_settings.shellCasingShrink, g_settings.shellCasingShrink};
        float pivot = (&c.x)[axis];
        s[axis] = 1.f;
        float len = c1 - c0, lip = (b1 - b0) * 0.08f;   // how far the casing still reaches into the sleeve
        if (len > 0.f && b1 > b0) {
            if (b0 <= c0 && b1 > c0 && b1 < c1) {   // the sleeve on the low end: keep the high end, pull the low one
                s[axis] = (c1 - (b1 - lip)) / len;
                pivot = c1;
            } else if (b1 >= c1 && b0 < c1 && b0 > c0) {   // on the high end
                s[axis] = ((b0 + lip) - c0) / len;
                pivot = c0;
            }
            s[axis] = std::clamp(s[axis], 0.5f, 1.f);
        }
        Mat34 S = Mat34::identity();
        for (int r = 0; r < 3; r++) {
            float p = r == axis ? pivot : (&c.x)[r];
            S.m[r][r] = s[r];
            S.m[r][3] = p * (1.f - s[r]);
        }
        d.world = world * S;
    }
    if (g_settings.shellLight == 2 && g_shellProgOk) {
        // the four lights reaching the shell's centre most
        d.vtxLit = true;
        Vec3 c = world.xform((mesh.aabbMin + mesh.aabbMax) * 0.5f);
        for (int k = 0; k < g_lcCount; k++) {
            if (!((lm >> k) & 1)) continue;
            const LCand& l = g_lc[k];
            float dist = length(l.wpos - c);
            if (dist >= l.range) continue;
            g_lutDecay = l.atten;
            float f = lutFunc(dist, l.range, l.lutE);
            float w = std::max(l.cr, std::max(l.cg, l.cb)) * f;
            if (w <= 0.f) continue;
            int at = d.vlCount < 4 ? d.vlCount++ : 3;
            if (at == 3 && d.vlCount == 4 && w <= d.vlCol[3][3]) continue;
            while (at > 0 && d.vlCol[at - 1][3] < w) {
                d.vlCand[at] = d.vlCand[at - 1];
                std::memcpy(d.vlCol[at], d.vlCol[at - 1], sizeof d.vlCol[0]);
                at--;
            }
            d.vlCand[at] = k;
            d.vlCol[at][0] = l.cr * f; d.vlCol[at][1] = l.cg * f; d.vlCol[at][2] = l.cb * f; d.vlCol[at][3] = w;
        }
    } else if (g_settings.shellLight >= 1) {   // flat (also if the shell program is missing)
        d.cpuLit = true;
        Vec3 c = world.xform((mesh.aabbMin + mesh.aabbMax) * 0.5f);
        for (int k = 0; k < g_lcCount; k++) {
            if (!((lm >> k) & 1)) continue;
            const LCand& l = g_lc[k];
            float dist = length(l.wpos - c);
            if (dist >= l.range) continue;
            g_lutDecay = l.atten;
            // a round shell: the side facing the light at full, the rest falling off; on average
            // about half the light a surface facing it would take
            float f = lutFunc(dist, l.range, l.lutE) * g_settings.cpuLitFacing;
            d.cpuLight[0] += l.cr * f; d.cpuLight[1] += l.cg * f; d.cpuLight[2] += l.cb * f;
        }
    }
}

static void drawSceneTo(Scene& scene, const CameraView& cam, C3D_RenderTarget* const* tgts, int eyes, float aspect, float sl,
                        bool stats) {
    u64 t0 = svcGetSystemTick();
    Mat34 view = inverse(cam.world);

    // gather draws once (both eyes share culling against a slightly widened frustum)
    g_opaque.clear();
    g_alpha.clear();
    float fovy = deg2rad(cam.fovDeg);
    float tanY = std::tan(fovy * 0.5f) * 1.1f;
    float tanX = tanY * aspect * 1.1f;

    C3D_BindProgram(&g_prog);
    C3D_SetAttrInfo(&g_attr);
    SceneCache& cache = cacheFor(scene);
    assignLights(scene, cache, cam, view);
    // stereo draws everything twice: each draw takes only its strongest few lights (the fragment lighting is the
    // largest share of the GPU's time, and it grows with the lights a draw has on)
    g_lightCap = eyes == 2 ? std::clamp(g_settings.stereoLights, 1, kLightSlots) : kLightSlots;

    auto& skinMap = g_skin[&scene];
    for (int i : cache.meshNodes) {
        const Node& n = scene.node(i);
        if (!n.visibleInTree) continue;
        if (g_isolate >= 0) {   // only the isolated subtree (the signature machine on black)
            int a = i;
            while (a >= 0 && a != g_isolate) a = scene.node(a).parent;
            if (a < 0) continue;
        }
        if (!(n.layers & cam.cullMask)) continue;
        bool skinned = n.skin >= 0 && n.skeletonNode >= 0;
        const Mat34& world = skinned ? scene.node(n.skeletonNode).world : n.world;
        Mat34 vm = view * world;
        const Mesh& mesh = scene.meshes()[n.mesh];
        float depth = 0;
        if (!skinned && !visibleAABB(vm, mesh.aabbMin, mesh.aabbMax, tanY, tanX, cam.znear, cam.zfar, depth)) {
            g_stats.culled++;
            continue;
        }
        if (skinned) {
            Vec3 c = vm.xform(world.origin());
            depth = -c.z;
            skinNode(scene, n, skinMap[i]);
        }
        uint32_t lm = lightMaskFor(scene, n, world, mesh.aabbMin, mesh.aabbMax);
        bool under = &scene == g_tableScene && i < (int)g_underNode.size() && g_underNode[i];
        for (int s = 0; s < mesh.surfaceCount; s++) {
            const Surface& surf = scene.surfaces()[mesh.firstSurface + s];
            int mi = n.matOverride >= 0 ? n.matOverride
                   : (s < (int)n.surfOverride.size() && n.surfOverride[s] >= 0) ? n.surfOverride[s] : surf.material;
            const Material* m = mi >= 0 ? &scene.materials()[mi] : nullptr;
            if (m && (m->flags & MF_SHADER)) continue;
            const fmt::Vertex* verts = skinned ? skinMap[i][s].verts : surf.verts;
            Draw d{&n, &surf, m, verts, world, depth, lm, under};
            if (n.shellLit && !skinned) shellLight(d, scene, n, world, mesh, lm);
            d.area = screenFraction(vm, mesh.aabbMin, mesh.aabbMax, tanX / 1.1f, tanY / 1.1f, cam.znear);
            bool alpha = (m && (m->flags & (MF_ALPHA | MF_ADD | MF_ALPHA_HASH))) || n.transparency > 0.001f || (m && m->albedo.w < 0.999f && (m->flags & MF_ALPHA));
            (alpha ? g_alpha : g_opaque).push_back(d);
        }
    }
    if (g_props) {
        for (const Prop& p : *g_props) {
            if (!p.visible || !p.scene) continue;
            SceneCache& pc = cacheFor(*p.scene);
            for (int i : pc.meshNodes) {
                const Node& n = p.scene->node(i);
                if (!n.visibleInTree || !(n.layers & cam.cullMask)) continue;
                Mat34 world = p.world * n.world;
                Mat34 vm = view * world;
                const Mesh& mesh = p.scene->meshes()[n.mesh];
                float depth = 0;
                if (!visibleAABB(vm, mesh.aabbMin, mesh.aabbMax, tanY, tanX, cam.znear, cam.zfar, depth)) { g_stats.culled++; continue; }
                uint32_t lm = lightMaskFor(scene, n, world, mesh.aabbMin, mesh.aabbMax);
                for (int s = 0; s < mesh.surfaceCount; s++) {
                    const Surface& surf = p.scene->surfaces()[mesh.firstSurface + s];
                    int mi = n.matOverride >= 0 ? n.matOverride
                           : (s < (int)n.surfOverride.size() && n.surfOverride[s] >= 0) ? n.surfOverride[s] : surf.material;
                    const Material* m = mi >= 0 ? &p.scene->materials()[mi] : nullptr;
                    if (m && (m->flags & MF_SHADER)) continue;
                    Draw d{&n, &surf, m, surf.verts, world, depth, lm, false};
                    d.noShadow = !p.receiveShadow;
                    if (!p.receiveShadow || n.shellLit) shellLight(d, *p.scene, n, world, mesh, lm);
                    d.area = screenFraction(vm, mesh.aabbMin, mesh.aabbMax, tanX / 1.1f, tanY / 1.1f, cam.znear);
                    bool alpha = (m && (m->flags & (MF_ALPHA | MF_ADD | MF_ALPHA_HASH))) || n.transparency > 0.001f;
                    (alpha ? g_alpha : g_opaque).push_back(d);
                }
            }
        }
    }
    if (&scene == g_tableScene && g_puffs && !g_puffs->empty()) {
        g_puffMats.clear();
        g_puffMats.reserve(g_puffs->size());   // the draws point into it
        for (int kind = 0; kind < 3; kind++) {
            if (g_puffMeshes[kind] < 0 || g_puffMeshes[kind] >= (int)scene.meshes().size()) continue;
            const Mesh& pm = scene.meshes()[g_puffMeshes[kind]];
            if (pm.surfaceCount <= 0) continue;
            const Surface& surf = scene.surfaces()[pm.firstSurface];
            const Material* base = surf.material >= 0 ? &scene.materials()[surf.material] : nullptr;
            Vec3 rx = normalize(cam.world.basis({1, 0, 0})), ry = normalize(cam.world.basis({0, 1, 0})), rz = normalize(cam.world.basis({0, 0, 1}));
            for (const Puff& f : *g_puffs) {
                if (f.kind != kind || f.alpha <= 0.002f || f.size <= 0.f) continue;
                Vec3 c = view.xform(f.p);
                if (-c.z < cam.znear) continue;
                Material m = base ? *base : Material{};
                // the colour is worked out already (lit by its light, or the muzzle smoke's grey)
                m.flags |= MF_UNSHADED | MF_ALPHA | MF_CULL_NONE;
                m.albedo = {f.col.x, f.col.y, f.col.z, f.alpha};
                g_puffMats.push_back(m);
                Mat34 w = Mat34::identity();
                for (int r = 0; r < 3; r++) {
                    float c = f.roll != 0.f ? std::cos(f.roll) : 1.f, s = f.roll != 0.f ? std::sin(f.roll) : 0.f;
                    w.m[r][0] = (rx[r] * c + ry[r] * s) * f.size;
                    w.m[r][1] = (ry[r] * c - rx[r] * s) * f.size;
                    w.m[r][2] = rz[r];
                    w.m[r][3] = f.p[r];
                }
                g_alpha.push_back(Draw{&g_puffNode, &surf, &g_puffMats.back(), surf.verts, w, -c.z, 0u, false});
                {
                    float r = f.size / (-c.z * tanY / 1.1f);   // its half-size on screen, in NDC
                    g_alpha.back().area = std::min(1.f, r * r * (tanY / tanX));
                }
            }
        }
    }
    u64 t1 = svcGetSystemTick();
    std::sort(g_opaque.begin(), g_opaque.end(), [](const Draw& a, const Draw& b) {
        if (a.mat != b.mat) return a.mat < b.mat;
        return a.depth < b.depth;
    });
    std::sort(g_alpha.begin(), g_alpha.end(), [](const Draw& a, const Draw& b) {
        int pa = a.mat ? a.mat->priority : 0, pb = b.mat ? b.mat->priority : 0;
        if (pa != pb) return pa < pb;
        return a.depth > b.depth;
    });

    renderShadowMap(scene, cache);
    // One map stands in for several lights' shadows: shadowing only the strongest few keeps the shadow
    // partial (in the original each light's shadow falls elsewhere and blocks only part of the light).
    assignShadows();
    u64 t2 = svcGetSystemTick();
    // the environment's fog: exponential in depth toward its colour, which is also what the empty sky shows
    // (fog_sky_affect). Godot grades and tonemaps the fogged frame; the fog here comes after the combiner's
    // grading, so its colour is graded up front (ACES-ish shoulder, then the adjustment's brightness)
    u32 clear = 0x000000FF;
    float fogD = scene.fogDensity * g_settings.fogScale;
    bool fog = scene.fogOn && fogD > 0.f;
    // the fogged depth range: a few times the distance at which the fog is total (99.9 %), not the camera's far
    // plane. The title's thick fog is total by ~11 units of a 4000-unit camera: with that far plane the clip depth
    // (a 24-bit float) resolved only ~0.06 units at the shells and the fog came out as speckle; and the whole fade
    // fell inside one of the LUT's 128 steps.
    g_fogThick = fog && fogD > 0.1f;
    float fogFar = fog ? std::min(cam.zfar, std::max(40.f, 4.f * (cam.znear + 6.9f / fogD))) : cam.zfar;
    // (fogFar is also the projection's far plane in a fogged scene: what lies past it is fog-coloured anyway)
    if (fog) {
        static C3D_FogLut lut;
        static float lutKey[3] = {-1, -1, -1};
        // depth d (W-buffer, below) is the distance fogFar - d * (fogFar - near)
        if (lutKey[0] != fogD || lutKey[1] != cam.znear || lutKey[2] != fogFar) {
            lutKey[0] = fogD; lutKey[1] = cam.znear; lutKey[2] = fogFar;
            float data[256];
            for (int i = 0; i <= 128; i++) {
                float dist = fogFar - (i / 128.f) * (fogFar - cam.znear);
                // Godot mixes fog in HDR before tonemapping: under the title's lights (energy 400) the lit sides
                // stay far above its dark fog and keep their colour, only the dim sides take on the fog. Mixed
                // after grading as here, a thick fog would grey everything: a fog that thick is capped instead
                float v = std::exp(-fogD * dist);
                if (fogD > 0.1f) v = std::max(v, 0.88f);
                if (i < 128) data[i] = v;
                if (i > 0) data[i + 127] = v - data[i - 1];
            }
            FogLut_FromArray(&lut, data);
        }
        float br = scene.envAdjust ? scene.envBrightness : 1.f;
        auto grade = [&](float v) {
            v = v / (1.f + v) * 1.6f;                        // a soft shoulder like the tonemap's
            v = std::pow(clampf(v * br, 0.f, 1.f), 1.f / 2.2f);
            return (u32)std::lround(clampf(v, 0.f, 1.f) * 255.f);
        };
        u32 r = grade(scene.fogColor.x), g = grade(scene.fogColor.y), b = grade(scene.fogColor.z);
        // the empty background takes the fog's colour (fog_sky_affect: heaven's white sky). The title's thick dark
        // fog is the exception: in Godot its dim fog tonemaps to near black, here it would show as a grey wall
        if (!g_fogThick) clear = (r << 24) | (g << 16) | (b << 8) | 0xFF;
        C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false);
        C3D_FogColor(r | (g << 8) | (b << 16));
        C3D_FogLutBind(&lut);
    } else {
        C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
        // the empty background is black graded like any black surface: the grading's contrast lifts black to
        // 0.5 * (1 - contrast) (times the gains), and Godot grades the background with the rest. Cleared to pure
        // black, the gaps between the club's ceiling trusses showed as pitch-black patches in the dark grey
        if (g_settings.grading && scene.envAdjust && !g_settings.debugLight) {
            float o = 0.5f * (1.f - scene.envContrast);
            auto ch = [&](float gain) { return (u32)std::lround(clampf(o * gain, 0.f, 1.f) * 255.f); };
            clear = (ch(g_settings.gainR) << 24) | (ch(g_settings.gainG) << 16) | (ch(g_settings.gainB) << 8) | 0xFF;
        }
    }
    // the usual Z-buffer; a fogged scene draws to a W-buffer scaled to 0 (far) .. 1 (near) instead, so the fog LUT
    // steps evenly in distance
    if (fog) C3D_DepthMap(false, -1.f / cam.znear, 0.f);
    else C3D_DepthMap(true, -1.f, 0.f);
    for (int eye = 0; eye < eyes; eye++) {
        C3D_RenderTarget* tgt = tgts[eye];
        C3D_RenderTargetClear(tgt, C3D_CLEAR_ALL, clear, 0);
        if (tgt == g_top[0]) g_topWiped = g_frame;
        C3D_FrameDrawOn(tgt);
        g_targetPix = (double)tgt->frameBuf.width * tgt->frameBuf.height;
        g_stats.gpu[GF_TARGET_PIX] += g_targetPix;
        if (g_settings.posterize) g_stats.gpu[GF_POST_PIX] += g_targetPix;
        C3D_BindProgram(&g_prog);
        C3D_SetAttrInfo(&g_attr);
        C3D_Mtx proj;
        float iod = eyes == 2 ? (eye == 0 ? -sl : sl) * g_settings.stereoDepth * 0.5f : 0.f;
        if (tgts == g_top)
            Mtx_PerspStereoTilt(&proj, fovy, aspect, cam.znear, fogFar, iod, g_settings.focal, false);
        else
            Mtx_Persp(&proj, fovy, aspect, cam.znear, fogFar, false);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locProj, &proj);
        g_ds = DrawState{};
        g_envKey = EnvKey{};
        g_stage01 = -1;
        C3D_ColorLogicOp(GPU_LOGICOP_COPY);
        C3D_TexBind(0, &g_shadowTex);
        C3D_TexShadowParams(true, g_settings.shadowBias);
        for (int sl = 0; sl < kLightSlots; sl++) { C3D_LightEnable(&g_lights[sl], false); g_slotCand[sl] = -1; }
        g_gradeB = scene.envBrightness;
        g_gradeC = scene.envContrast;
        g_gradeOn = g_settings.grading && scene.envAdjust && !g_settings.debugLight;
        setupGradingStages(g_gradeB, g_gradeC, 1.f, g_gradeOn);
        drawList(scene, g_opaque, view, false);
        drawList(scene, g_alpha, view, true);
        if (g_postContrast > 1.01f) contrastPass(g_postContrast);
        if (g_settings.posterize) posterize();
        for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
        C3D_TexEnvBufUpdate(C3D_RGB, 0);
        C3D_LightEnvBind(nullptr);
        g_envKey = EnvKey{};
        g_stage01 = -1;
    }
    if (fog) C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    g_fogThick = false;
    u64 t3 = svcGetSystemTick();
#if BR3DS_DEV
    if (g_settings.costDump && stats) {   // dev: the draws costing the most pixels (area x (1 + lights))
        g_settings.costDump = false;
        std::vector<std::pair<float, const Draw*>> v;
        for (auto* L : {&g_opaque, &g_alpha})
            for (const Draw& d : *L) v.push_back({d.area * (1.f + __builtin_popcount(d.lightMask)), &d});
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
        float tot = 0; for (auto& e : v) tot += e.first;
        if (FILE* f = std::fopen("sdmc:/br3ds/costs.txt", "w")) {
            std::fprintf(f, "total %.2f draws %d\n", tot, (int)v.size());
            for (size_t i = 0; i < v.size() && i < 40; i++)
                std::fprintf(f, "%.3f area %.3f L%d %s\n", v[i].first, v[i].second->area, __builtin_popcount(v[i].second->lightMask), v[i].second->node->path);
            std::fclose(f);
        }
    }
#endif
    if (!stats) return;
    auto ms = [](u64 a, u64 b) { return (float)((b - a) / (double)CPU_TICKS_PER_MSEC); };
    g_stats.gatherMs = ms(t0, t1);
    g_stats.sortMs = ms(t1, t2);
    g_stats.submitMs = ms(t2, t3);
    g_stats.renderMs = ms(t0, t3);
}

void drawTop(Scene& scene, const CameraView& cam) {
    float sl = g_frameSlider;
    int eyes = sl > 0.0f && g_top[1] ? 2 : 1;
    g_lastEyes = eyes;
    g_lastCam = cam;
    drawSceneTo(scene, cam, g_top, eyes, C3D_AspectRatioTop, sl, true);
}

// Hand-off to citro2d. C2D_Prepare sets its shader and texenv but not the blender, and the 3D passes leave it
// opaque (ONE/ZERO after posterize) or in logic-op mode (no blending at all): glyph quads then draw as solid
// boxes. Every 2D pass starts with ordinary alpha blending.
static void begin2D() {
    C2D_Prepare();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
}

bool renderView(Scene& scene, const CameraView& cam, C3D_Tex* out, float aspect, int isolate) {
    static std::vector<std::pair<C3D_Tex*, C3D_RenderTarget*>> targets;
    C3D_RenderTarget* tgt = nullptr;
    for (auto& t : targets) if (t.first == out) tgt = t.second;
    if (!tgt) {
        tgt = C3D_RenderTargetCreateFromTex(out, GPU_TEXFACE_2D, 0, depthType(GPU_RB_DEPTH24_STENCIL8));
        if (!tgt) return false;
        targets.push_back({out, tgt});
    }
    C3D_RenderTarget* one[1] = {tgt};
    // a view from high above: pick the lights around what it looks at (the table), not 4 units out
    g_focusDist = cam.znear / 0.3f;
    g_isolate = isolate;
    drawSceneTo(scene, cam, one, 1, aspect, 0.f, false);
    g_isolate = -1;
    g_focusDist = 4.f;
    for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    begin2D();   // the caller's 2D pass follows
    return true;
}

// Top-screen 2D overlay drawn over both eyes: a blackout and the dialogue box. The box follows the
// original's "main dialogue" layout in its 960x540 view (black backdrop 208..752 x 424..494, centred
// "fake receipt" text at 23 px, line spacing 0), scaled to fit the 400x240 screen, with the text
// shaker's 0..1 px jitter every 0.03 s.
C2D_TextBuf g_textBuf = nullptr;
C2D_Font g_dialogueFont = nullptr;
static C2D_Font g_dotFont = nullptr;
static C2D_Font g_serifFont = nullptr;
static C2D_Font g_steelFont = nullptr;
static const std::vector<TopSprite>* g_topSprites = nullptr;
static float g_whiteout = 0.f;
static const std::vector<Speck>* g_specks = nullptr;
static uint32_t g_speckColor = 0;
bool g_fontTried = false;
void setPuffs(const std::vector<Puff>* puffs) { g_puffs = puffs; }
void setPuffMesh(int mesh) { setPuffMeshes(mesh, -1, -1); }
void setPuffMeshes(int mesh0, int mesh1, int mesh2) {
    g_puffMeshes[0] = mesh0;
    g_puffMeshes[1] = mesh1;
    g_puffMeshes[2] = mesh2;
}
static const std::vector<TopLabel>* g_labels = nullptr;
static int g_splatFrame = -1;
static float g_splatAlpha = 0.f;
void setSplatter(int frame, float alpha) { g_splatFrame = frame; g_splatAlpha = alpha; }
void setTopLabels(const std::vector<TopLabel>* labels) { g_labels = labels; }
static const std::vector<Text2D>* g_texts2d = nullptr;
void setTexts2D(const std::vector<Text2D>* texts) { g_texts2d = texts; }


// The counter font's glyphs as the pack rasterised them for the bake (romfs:/ui/counterglyphs.bin).
struct GlyphSet {
    bool tried = false, ok = false;
    int height = 0;
    struct G { int adv = 0, w = 0; std::vector<uint8_t> a; };
    G g[128];
};
static GlyphSet g_glyphSets[3];   // 0: the counter's DOTMATRI, 1: the release form's Averia Serif, 2: the CRT's hydrogen

static void loadGlyphs(int set) {
    GlyphSet& g_glyphs = g_glyphSets[set];
    if (g_glyphs.tried) return;
    g_glyphs.tried = true;
    static const char* kFile[3] = {"romfs:/ui/counterglyphs.bin", "romfs:/ui/serifglyphs.bin", "romfs:/ui/crtglyphs.bin"};
    FILE* f = std::fopen(kFile[set], "rb");
    if (!f) return;
    std::vector<uint8_t> b;
    uint8_t buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
    std::fclose(f);
    if (b.size() < 8 || std::memcmp(b.data(), "BRG1", 4) != 0) return;
    int H = b[4] | b[5] << 8, count = b[6] | b[7] << 8;
    size_t o = 8;
    for (int k = 0; k < count && o + 4 <= b.size(); k++) {
        int ch = b[o], adv = b[o + 1], w = b[o + 2] | b[o + 3] << 8;
        o += 4;
        if (o + (size_t)w * H > b.size()) return;
        if (ch < 128) {
            g_glyphs.g[ch].adv = adv;
            g_glyphs.g[ch].w = w;
            g_glyphs.g[ch].a.assign(b.begin() + o, b.begin() + o + (size_t)w * H);
        }
        o += (size_t)w * H;
    }
    g_glyphs.height = H;
    g_glyphs.ok = true;
}

int labelTexture(int slot, const char* text, int w, int h, int raster, int pad, int align, int ascent, int descent, int font) {
    (void)raster; (void)ascent; (void)descent;
    if (slot < 0 || slot >= kRuntimeTexSlots || w <= 0 || h <= 0 || font < 0 || font > 2) return -1;
    loadGlyphs(font);
    const GlyphSet& g_glyphs = g_glyphSets[font];
    if (!g_glyphs.ok) return -1;
    RuntimeTex& r = g_rtTex[slot];
    constexpr int TW = 256, TH = 64;
    if (!r.ok) {
        // in pages of its own: the emulator tracks memory by 4 KB page, and a texture sharing a page with the
        // vertex data rewritten every frame was re-uploaded every frame (a third of full speed)
        if (!C3D_TexInit(&r.tex, TW, TH, GPU_RGBA8)) return -1;
        void* own = linearMemAlign(TW * TH * 4 + 0x2000, 0x1000);
        if (!own) return -1;
        // C3D_TexInit's own block stays reserved: freed, the dealer's skinned eye buffer landed in it and the
        // emulator kept treating that memory as this texture (the eyes vanished)
        r.tex.data = (uint8_t*)own + 0x1000;
        r.ok = true;
        r.text = "\x01";
    }
    std::string key = std::string(1, (char)('\x02' + font)) + text;
    if (r.text != key) {
        r.text = key;
        g_stats.labelBuilds++;
        // compose like PIL's draw.text at (pad, pad): the glyphs side by side on one line, aligned in the image
        std::vector<uint8_t> img((size_t)w * h, 0);
        int total = 0;
        for (const char* c = text; *c; c++) total += g_glyphs.g[(unsigned char)*c & 127].adv;
        int x = align == 2 ? w - pad - total : align == 0 ? pad : (w - total) / 2;
        for (const char* c = text; *c; c++) {
            const GlyphSet::G& G = g_glyphs.g[(unsigned char)*c & 127];
            for (int gy = 0; gy < g_glyphs.height; gy++)
                for (int gx = 0; gx < G.w; gx++) {
                    int px = x + gx, py = pad + gy;
                    if (px < 0 || px >= w || py < 0 || py >= h) continue;
                    uint8_t a = G.a[(size_t)gy * G.w + gx];
                    if (a > img[(size_t)py * w + px]) img[(size_t)py * w + px] = a;
                }
            x += G.adv;
        }
        // into the texture: the image stretched over it (as the pack stretches the bake), 8x8 Morton tiles,
        // rows from the bottom; RGBA8 is stored A,B,G,R
        uint8_t* d = (uint8_t*)r.tex.data;
        for (int ty = 0; ty < TH; ty++)
            for (int tx = 0; tx < TW; tx++) {
                int ix = tx * w / TW, iy = ty * h / TH;   // the bake's UVs run top-down (bottom-up flipped M/W, V)
                uint8_t a = img[(size_t)iy * w + ix];
                int tile = (ty >> 3) * (TW >> 3) + (tx >> 3);
                int mx = tx & 7, my = ty & 7;
                int m = (mx & 1) | ((my & 1) << 1) | ((mx & 2) << 1) | ((my & 2) << 2) | ((mx & 4) << 2) | ((my & 4) << 3);
                uint8_t* p = d + ((size_t)tile * 64 + m) * 4;
                uint8_t c = font == 1 ? 0 : 255;   // the form's letters are black (Label3D modulate 0,0,0)
                p[0] = a; p[1] = c; p[2] = c; p[3] = c;
            }
        GSPGPU_FlushDataCache(d, TW * TH * 4);
    }
    return kRuntimeTexBase + slot;
}

static void (*g_topDraw)(void*, float, float) = nullptr;
static void* g_topDrawCtx = nullptr;
void setTopDraw(void (*draw)(void* ctx, float sx, float sy), void* ctx) { g_topDraw = draw; g_topDrawCtx = ctx; }

void overlay(const char* text, float black, int visibleChars, float flash) {
    if (!g_textBuf) g_textBuf = C2D_TextBufNew(4096);
    C2D_TextBufClear(g_textBuf);
    if (!g_fontTried) {
        g_fontTried = true;
        g_dialogueFont = C2D_FontLoad("romfs:/fonts/receipt.bcfnt");
        g_dotFont = C2D_FontLoad("romfs:/fonts/dot.bcfnt");
        g_serifFont = C2D_FontLoad("romfs:/fonts/serif.bcfnt");
        g_steelFont = C2D_FontLoad("romfs:/fonts/steelfish.bcfnt");
    }
    const float k = 400.f / 960.f, oy = (240.f - 540.f * k) * 0.5f;   // Godot view -> 3DS top screen
    // TextShaker: the whole dialogue (box and text) jumps to a random offset of 0..1 px on each axis for
    // 0.03 s, then back to rest for 0.03 s, forever. One Godot pixel is under half a pixel here, so the
    // jump is made in whole screen pixels: the same crisp flicker the original has at its resolution.
    static u64 shakeNext = 0;
    static bool shakeOn = false;
    static float jx = 0, jy = 0;
    u64 now = svcGetSystemTick();
    if (now >= shakeNext) {
        shakeOn = !shakeOn;
        jx = shakeOn ? (float)(rand() % 2) : 0.f;
        jy = shakeOn ? (float)(rand() % 2) : 0.f;
        if (shakeOn && jx == 0.f && jy == 0.f) jx = 1.f;   // a shake frame always moves
        shakeNext = now + (u64)(0.03 * SYSCLOCK_ARM11);
    }
    if (g_topWiped != g_frame) {
        // no room behind it this frame (the lobby, a wait): the last frame, colour and depth, would show through
        g_topWiped = g_frame;
        g_lastEyes = g_frameSlider > 0.f && g_top[1] ? 2 : 1;
        for (int eye = 0; eye < g_lastEyes; eye++)
            if (g_top[eye]) C3D_RenderTargetClear(g_top[eye], C3D_CLEAR_ALL, 0x000000FF, 0);
    }
    begin2D();
    for (int eye = 0; eye < g_lastEyes; eye++) {
        C3D_RenderTarget* t = g_top[eye];
        if (!t) continue;
        C2D_SceneBegin(t);
        // target may be supersampled: C2D coordinates follow the framebuffer, so scale to 400x240
        float sx = t->frameBuf.height / 400.f, sy = t->frameBuf.width / 240.f;
        if (g_splatFrame >= 0 && g_splatAlpha > 0.f) {
            static C2D_SpriteSheet sheets[4] = {};
            static bool tried = false;
            if (!tried) {
                tried = true;
                for (int i = 0; i < 4; i++) {
                    char p[40];
                    std::snprintf(p, sizeof p, "romfs:/ui/splatter%d.t3x", i);
                    sheets[i] = C2D_SpriteSheetLoad(p);
                }
            }
            if (C2D_SpriteSheet sh = sheets[g_splatFrame & 3]) {
                C2D_Image img = C2D_SpriteSheetGetImage(sh, 0);
                C2D_ImageTint tint;
                C2D_PlainImageTint(&tint, C2D_Color32f(1, 1, 1, clampf(g_splatAlpha, 0, 1)), 0.f);
                C2D_Flush();
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);   // blend_mode add
                C2D_DrawImageAt(img, 0, 0, 0.8f, &tint, 400.f * sx / img.subtex->width, 240.f * sy / img.subtex->height);
                C2D_Flush();
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
            }
        }
        if (g_specks && !g_specks->empty()) {
            Mat34 view = inverse(g_lastCam.world);
            float tanY = std::tan(deg2rad(g_lastCam.fovDeg) * 0.5f), tanX = tanY * (400.f / 240.f);
            for (const Speck& s : *g_specks) {
                Vec3 v = view.xform(s.p);
                float d = -v.z;
                if (d < 0.3f) continue;
                float x = 200.f + v.x / d / tanX * 200.f, y = 120.f - v.y / d / tanY * 120.f;
                float h = s.size / d / tanY * 120.f;
                if (h < 0.35f || x < -h || x > 400.f + h || y < -h || y > 240.f + h) continue;
                float a = std::min(1.f, h);   // under a pixel: fainter instead of smaller
                h = std::max(1.f, h);
                C2D_DrawRectSolid((x - h * 0.5f) * sx, (y - h * 0.5f) * sy, 0.77f, h * sx, h * sy,
                                  (g_speckColor & 0xFFFFFFu) | ((u32)(a * (g_speckColor >> 24)) << 24));
            }
        }
        if (g_whiteout > 0.f) C2D_DrawRectSolid(0, 0, 0.78f, 400.f * sx, 240.f * sy, C2D_Color32f(1, 1, 1, g_whiteout));
        if (g_topSprites && !g_topSprites->empty()) {
            static std::map<std::string, C2D_SpriteSheet> sheets;
            for (const TopSprite& S : *g_topSprites) {
                if (!S.t3x || (S.color >> 24) == 0) continue;
                auto it = sheets.find(S.t3x);
                if (it == sheets.end()) it = sheets.emplace(S.t3x, C2D_SpriteSheetLoad(S.t3x)).first;
                if (!it->second) continue;
                C2D_Image img = C2D_SpriteSheetGetImage(it->second, 0);
                float iw = img.subtex->width, ih = img.subtex->height, sc = S.h / ih;
                C2D_ImageTint tint;
                C2D_PlainImageTint(&tint, S.color, 1.f);
                C2D_DrawImageAt(img, (S.x - iw * sc * 0.5f) * sx, S.y * sy, 0.79f, &tint, sc * sx, sc * sy);
            }
        }
        if (g_labels && !g_labels->empty() && g_dialogueFont) {
            Mat34 view = inverse(g_lastCam.world);
            float tanY = std::tan(deg2rad(g_lastCam.fovDeg) * 0.5f), tanX = tanY * (400.f / 240.f);
            auto proj = [&](Vec3 w, float& x, float& y) {
                Vec3 v = view.xform(w);
                if (v.z > -0.05f) return false;
                x = 200.f + v.x / -v.z / tanX * 200.f;
                y = 120.f - v.y / -v.z / tanY * 120.f;
                return true;
            };
            for (const TopLabel& L : *g_labels) {
                if (L.right.x != 0.f || L.right.y != 0.f || L.right.z != 0.f) {
                    // on the label's plane: text space (font pixels, y down) -> screen through the projected axes
                    C2D_Font font = (L.font == 1 && g_dotFont) ? g_dotFont : (L.font == 2 && g_serifFont) ? g_serifFont
                                  : (L.font == 3 && g_steelFont) ? g_steelFont : g_dialogueFont;
                    float lf = C2D_FontGetInfo(font)->lineFeed, k = L.h / lf;
                    float ox, oy, rx, ry, ux, uy;
                    if (!proj(L.p, ox, oy) || !proj(L.p + L.right * L.h, rx, ry) || !proj(L.p + L.up * L.h, ux, uy)) continue;
                    // beside the camera (a player's name while the view leans over the counter): its flat projection
                    // would smear the letters across the whole screen
                    const float half = 0.3f * L.h * (float)std::strlen(L.s);
                    float ex, ey;
                    if (!proj(L.p + L.right * half, ex, ey) || !proj(L.p - L.right * half, ex, ey) ||
                        std::hypot(ux - ox, uy - oy) > 120.f) continue;
                    float ax = (rx - ox) / L.h * k, ay = (ry - oy) / L.h * k;   // per text pixel along x
                    float bx = -(ux - ox) / L.h * k, by = -(uy - oy) / L.h * k;  // per text pixel along y (down)
                    C3D_Mtx saved, m;
                    C2D_ViewSave(&saved);
                    Mtx_Identity(&m);
                    m.r[0].x = ax * sx; m.r[0].y = bx * sx; m.r[0].w = ox * sx;
                    m.r[1].x = ay * sy; m.r[1].y = by * sy; m.r[1].w = oy * sy;
                    C2D_ViewRestore(&m);
                    C2D_Text t;
                    C2D_TextFontParse(&t, font, g_textBuf, L.s);
                    C2D_TextOptimize(&t);
                    C2D_DrawText(&t, C2D_WithColor | (L.align == 2 ? C2D_AlignRight : C2D_AlignCenter), 0.f, -lf * 0.5f, 0.8f, 1.f, 1.f, L.color);
                    C2D_ViewRestore(&saved);
                    if (L.bracket) {
                        // the text's box on the plane, projected; corner brackets around its screen bounds
                        float tw, th;
                        C2D_TextGetDimensions(&t, 1.f, 1.f, &tw, &th);
                        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                        for (int c = 0; c < 4; c++) {
                            float tx = (c & 1 ? 0.5f : -0.5f) * tw, ty = (c & 2 ? 0.5f : -0.5f) * lf * 0.8f;
                            float X = ox + ax * tx + bx * ty, Y = oy + ay * tx + by * ty;
                            x0 = std::min(x0, X); x1 = std::max(x1, X); y0 = std::min(y0, Y); y1 = std::max(y1, Y);
                        }
                        float pad = 4.f;
                        x0 -= pad; y0 -= pad; x1 += pad; y1 += pad;
                        float l = std::min(x1 - x0, y1 - y0) * 0.3f, k2 = 1.5f;
                        auto R = [&](float x, float y, float w, float h) { C2D_DrawRectSolid(x * sx, y * sy, 0.8f, w * sx, h * sy, L.bracket); };
                        R(x0, y0, l, k2); R(x0, y0, k2, l); R(x1 - l, y0, l, k2); R(x1 - k2, y0, k2, l);
                        R(x0, y1 - k2, l, k2); R(x0, y1 - l, k2, l); R(x1 - l, y1 - k2, l, k2); R(x1 - k2, y1 - l, k2, l);
                    }
                    continue;
                }
                Vec3 v = view.xform(L.p);
                if (v.z > -0.05f) continue;
                float d = -v.z;
                float px = 200.f + v.x / d / tanX * 200.f, py = 120.f - v.y / d / tanY * 120.f;
                float h = L.h / d / tanY * 120.f;
                C2D_Font font = (L.font == 1 && g_dotFont) ? g_dotFont : g_dialogueFont;
                float sc = h / C2D_FontGetInfo(font)->lineFeed;   // h is the Label3D's em height
                C2D_Text t;
                C2D_TextFontParse(&t, font, g_textBuf, L.s);
                C2D_TextOptimize(&t);
                C2D_DrawText(&t, C2D_WithColor | (L.align == 2 ? C2D_AlignRight : C2D_AlignCenter), px * sx, (py - h * 0.5f) * sy, 0.8f,
                             sc * sx, sc * sy, L.color);
            }
        }
        auto drawText2D = [&](const Text2D& T) {
            {
                if (!T.s[0] || T.chars == 0) return;
                C2D_Font font = (T.font == 1 && g_dotFont) ? g_dotFont : (T.font == 2 && g_serifFont) ? g_serifFont
                              : (T.font == 3 && g_steelFont) ? g_steelFont : g_dialogueFont;
                float lf = C2D_FontGetInfo(font)->lineFeed, g = T.px / lf;
                char buf[160];
                std::snprintf(buf, sizeof buf, "%s", T.s);
                if (T.chars > 0 && T.chars < (int)sizeof buf) buf[T.chars] = 0;
                if (T.dotsTo > 0.f) {
                    // the original's label is clipped at its right edge: only whole dots here
                    auto width = [&](const char* str) {
                        C2D_Text m;
                        float w = 0.f;
                        C2D_TextFontParse(&m, font, g_textBuf, str);
                        C2D_TextGetDimensions(&m, g, g, &w, nullptr);
                        return w;
                    };
                    float w = width(buf), dot = (width("..........") - width(".....")) / 5.f;
                    size_t n = std::strlen(buf);
                    for (; dot > 0.f && w + dot <= T.dotsTo && n + 1 < sizeof buf; w += dot) buf[n++] = '.';
                    buf[n] = 0;
                }
                C2D_Text t, tail;
                C2D_TextFontParse(&t, font, g_textBuf, buf);
                C2D_TextOptimize(&t);
                // label pixels (u, v) -> Godot view: pos + pivot + R * S * ((u, v) - pivot) -> 3DS pixels
                float c = std::cos(T.rot), s = std::sin(T.rot);
                float a00 = c * T.sx, a01 = -s * T.sy, a10 = s * T.sx, a11 = c * T.sy;
                float tx = T.x + T.pivotX - (a00 * T.pivotX + a01 * T.pivotY);
                float ty = T.y + T.pivotY - (a10 * T.pivotX + a11 * T.pivotY);
                C3D_Mtx saved, m;
                C2D_ViewSave(&saved);
                Mtx_Identity(&m);
                m.r[0].x = a00 * k * sx; m.r[0].y = a01 * k * sx; m.r[0].w = tx * k * sx;
                m.r[1].x = a10 * k * sy; m.r[1].y = a11 * k * sy; m.r[1].w = (ty * k + oy) * sy;
                C2D_ViewRestore(&m);
                // centred: x is the line's middle, laid out as if fully typed
                float cx = 0.f;
                if (T.center) {
                    C2D_Text full;
                    C2D_TextFontParse(&full, font, g_textBuf, T.s);
                    float w, h;
                    C2D_TextGetDimensions(&full, g, g, &w, &h);
                    cx = -w * 0.5f;
                }
                float z = T.overBlack ? 0.96f : 0.86f;   // citro2d tests depth: over the black (0.9) needs to be above it
                if (T.shadow)
                    C2D_DrawText(&t, C2D_WithColor, cx + T.shadowX, T.shadowY, z, g, g, T.color & 0xFF000000u);
                C2D_DrawText(&t, C2D_WithColor, cx, 0.f, z + 0.01f, g, g, T.color);
                if (T.tail[0]) {
                    const float x = T.dotsTo + 16.f;
                    C2D_TextFontParse(&tail, font, g_textBuf, T.tail);
                    C2D_TextOptimize(&tail);
                    if (T.shadow) C2D_DrawText(&tail, C2D_WithColor, x + T.shadowX, T.shadowY, z, g, g, T.color & 0xFF000000u);
                    C2D_DrawText(&tail, C2D_WithColor, x, 0.f, z + 0.01f, g, g, T.color);
                }
                C2D_ViewRestore(&saved);
            }
        };
        if (g_texts2d)
            for (const Text2D& T : *g_texts2d) if (!T.overBlack) drawText2D(T);
        if (flash > 0.f)
            C2D_DrawRectSolid(0, 0, 0.85f, 400 * sx, 240 * sy, C2D_Color32(255, 236, 200, (u8)(clampf(flash, 0, 1) * 150)));
        if (black > 0.f)
            C2D_DrawRectSolid(0, 0, 0.9f, 400 * sx, 240 * sy, C2D_Color32(0, 0, 0, (u8)(clampf(black, 0, 1) * 255)));
        if (g_texts2d)
            for (const Text2D& T : *g_texts2d) if (T.overBlack) drawText2D(T);   // text on the faded-out screen
        if (g_topDraw) g_topDraw(g_topDrawCtx, sx, sy);
        if (text && *text) {
            float ox = jx, oyj = jy;   // 3DS pixels
            // backdrop (ColorRect 38.93x40 at 468,424, scale 13.969 x 1.748 about pivot x 20)
            float bx = 488.f - 20.f * 13.969f, bw = 38.93f * 13.969f, by = 424.f, bh = 40.f * 1.748f;
            C2D_DrawRectSolid((bx * k + ox) * sx, (by * k + oy + oyj) * sy, 0.95f, bw * k * sx, bh * k * sy, C2D_Color32(0, 0, 0, 255));
            C2D_Font font = g_dialogueFont;
            const float px = 23.f * k * 1.25f;   // font size on screen (bcfnt line feed includes leading)
            float scale = font ? px / C2D_FontGetInfo(font)->lineFeed : 0.5f;
            // lines laid out as if fully shown, then only the typed part drawn
            std::string all(text);
            std::vector<std::string> lines;
            size_t st = 0;
            while (true) {
                size_t e = all.find('\n', st);
                lines.push_back(all.substr(st, e == std::string::npos ? std::string::npos : e - st));
                if (e == std::string::npos) break;
                st = e + 1;
            }
            float lineH = px;
            float cy = 458.f * k + oy + oyj;   // label rect 431..485, vertically centred
            float y0 = cy - lineH * lines.size() * 0.5f;
            int left = visibleChars < 0 ? 1 << 30 : visibleChars;
            C2D_TextBufClear(g_textBuf);
            for (size_t i = 0; i < lines.size() && left > 0; i++) {
                C2D_Text full;
                if (font) C2D_TextFontParse(&full, font, g_textBuf, lines[i].c_str());
                else C2D_TextParse(&full, g_textBuf, lines[i].c_str());
                float w = 0, h = 0;
                C2D_TextGetDimensions(&full, scale * sx, scale * sy, &w, &h);
                std::string shown = lines[i].substr(0, std::min<size_t>(lines[i].size(), (size_t)left));
                left -= (int)lines[i].size();
                C2D_Text part;
                if (font) C2D_TextFontParse(&part, font, g_textBuf, shown.c_str());
                else C2D_TextParse(&part, g_textBuf, shown.c_str());
                C2D_TextOptimize(&part);
                float x = (480.f * k + ox) * sx - w * 0.5f;
                C2D_DrawText(&part, C2D_WithColor, x, (y0 + lineH * i) * sy, 1.f, scale * sx, scale * sy, C2D_Color32(255, 255, 255, 255));
            }
        }
        C2D_Flush();
    }
}

void frameEnd() {
    C3D_FrameEnd(0);
}

void setTopSprites(const std::vector<TopSprite>* sprites) { g_topSprites = sprites; }
void setSpecks(const std::vector<Speck>* specks, uint32_t color) { g_specks = specks; g_speckColor = color; }
void setWhiteout(float a) { g_whiteout = clampf(a, 0.f, 1.f); }

void setBrightness(float b) { g_boost = std::round(std::max(0.1f, b) * 20.f) / 20.f; }

// Dev tests: the finished top (left eye) and bottom render targets, untiled by a display transfer into linear
// memory, written raw: "BRS1", then per screen u16 w, u16 h (target layout, rotated) and w*h BGR8 pixels.
bool captureScreens(const char* path) {
    C3D_RenderTarget* ts[2] = {g_top[0], g_bottom};
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    std::fwrite("BRS1", 1, 4, f);
    for (C3D_RenderTarget* t : ts) {
        u16 w = t ? t->frameBuf.width : 0, h = t ? t->frameBuf.height : 0;
        u8* buf = t ? (u8*)linearAlloc((size_t)w * h * 3) : nullptr;
        if (!buf) w = h = 0;
        std::fwrite(&w, 2, 1, f);
        std::fwrite(&h, 2, 1, f);
        if (!buf) continue;
        C3D_SyncDisplayTransfer((u32*)t->frameBuf.colorBuf, GX_BUFFER_DIM(w, h), (u32*)buf, GX_BUFFER_DIM(w, h),
                                GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
                                GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
        GSPGPU_InvalidateDataCache(buf, (u32)w * h * 3);
        std::fwrite(buf, 1, (size_t)w * h * 3, f);
        linearFree(buf);
    }
    std::fclose(f);
    return true;
}

bool renderIcon(Scene& scene, const Mat34& world, const CameraView& cam, C3D_Tex* out) {
    // targets stay alive (the GPU uses them after this returns); one per icon texture
    static std::vector<std::pair<C3D_Tex*, C3D_RenderTarget*>> targets;
    C3D_RenderTarget* tgt = nullptr;
    for (auto& t : targets) if (t.first == out) tgt = t.second;
    if (!tgt) {
        tgt = C3D_RenderTargetCreateFromTex(out, GPU_TEXFACE_2D, 0, depthType(GPU_RB_DEPTH24_STENCIL8));
        if (!tgt) return false;
        targets.push_back({out, tgt});
    }
    Mat34 view = inverse(cam.world);
    g_opaque.clear();
    g_alpha.clear();
    SceneCache& pc = cacheFor(scene);
    for (int i : pc.meshNodes) {
        const Node& n = scene.node(i);
        if (!n.visibleInTree) continue;
        Mat34 w = world * n.world;
        const Mesh& mesh = scene.meshes()[n.mesh];
        for (int s = 0; s < mesh.surfaceCount; s++) {
            const Surface& surf = scene.surfaces()[mesh.firstSurface + s];
            int mi = n.matOverride >= 0 ? n.matOverride : surf.material;
            const Material* m = mi >= 0 ? &scene.materials()[mi] : nullptr;
            if (m && (m->flags & MF_SHADER)) continue;
            Draw d{&n, &surf, m, surf.verts, w, 0.f, 0};
            bool alpha = (m && (m->flags & (MF_ALPHA | MF_ADD | MF_ALPHA_HASH))) || n.transparency > 0.001f;
            (alpha ? g_alpha : g_opaque).push_back(d);
        }
    }
    bool lit = g_settings.lighting, shadowOn = g_shadowActive;
    g_settings.lighting = false;
    g_shadowActive = false;
    C3D_RenderTargetClear(tgt, C3D_CLEAR_ALL, 0x00000000, 0);
    C3D_FrameDrawOn(tgt);
    C3D_BindProgram(&g_prog);
    C3D_SetAttrInfo(&g_attr);
    C3D_Mtx proj;
    Mtx_Persp(&proj, deg2rad(cam.fovDeg), 1.f, cam.znear, cam.zfar, false);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_locProj, &proj);
    g_ds = DrawState{};
    g_envKey = EnvKey{};
    g_stage01 = -1;
    C3D_LightEnvBind(nullptr);
    setupGradingStages(1, 1, 1, false);
    drawList(scene, g_opaque, view, false);
    drawList(scene, g_alpha, view, true);
    for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    g_envKey = EnvKey{};
    g_stage01 = -1;
    g_settings.lighting = lit;
    g_shadowActive = shadowOn;
    g_opaque.clear();
    g_alpha.clear();
    return true;
}

}  // namespace br::gfx
