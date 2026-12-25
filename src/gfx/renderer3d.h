#pragma once
#include <cstdint>
#include <vector>

#include "engine/math.h"
#include "engine/scene.h"

typedef struct C3D_RenderTarget_tag C3D_RenderTarget;
#ifdef __3DS__
#include <citro3d.h>
#else
struct C3D_Tex;   // host builds (tests) never call renderIcon
#endif

namespace br::gfx {

struct CameraView {
    Mat34 world = Mat34::identity();
    float fovDeg = 65.5f, znear = 0.05f, zfar = 4000.f;
    uint32_t cullMask = 0xFFFFFFFF;
};

struct Stats {
    int draws = 0, tris = 0, shadowDraws = 0, culled = 0, skinned = 0, lights = 0;
    float renderMs = 0, skinMs = 0, gatherMs = 0, sortMs = 0, submitMs = 0;
    int lutBuilds = 0, labelBuilds = 0, skinAllocs = 0;   // one-off work this frame (the spike log names it)
    // GPU work this frame, for the hardware cost estimate (gpuEstimateMs). Pixels are rasterised pixels from
    // each draw's screen bounds: the PICA has no early depth test, so every one pays its full fragment cost.
    double gpu[11] = {};
};
// the work counters in Stats::gpu
enum GpuFeature {
    GF_FRAG,        // pixels rasterised (all draws)
    GF_FRAG_LIGHT,  // pixels x lights enabled, lit draws
    GF_FRAG_TEX,    // pixels of textured draws
    GF_FRAG_BLEND,  // pixels of blended draws
    GF_VERTS,       // indices submitted (vertex shader work)
    GF_DRAWS,       // draw calls
    GF_SHADOW_VERTS,// shadow-map indices (all passes)
    GF_SHADOW_PIX,  // shadow-map pixels cleared / covered (passes x size^2)
    GF_TARGET_PIX,  // colour+depth target pixels cleared and transferred
    GF_POST_PIX,    // full-screen post passes (posterize)
    GF_FRAME,       // 1 per frame (the bottom screen's 2D, fixed costs)
    GF_COUNT
};
// Estimated hardware GPU time (ms) for the stats: the counters times per-unit costs fitted to New 3DS XL
// measurements (tools/gpufit.py). sdmc:/br3ds/gpucost.txt (11 numbers, ns per unit) overrides the built-in ones.
float gpuEstimateMs(const Stats& s);
float gpuPartMs(const Stats& s, int part);   // one GF_ category of the estimate
void loadGpuCosts();

// Tunables (dev menu)
struct Settings {
    float fogScale = 1.f;        // dev: the environment fog's density scale
    float exposure = 0.6f;       // light energy scale, matched by eye to Godot reference renders (docs/decisions.md)
    float lightGamma = 2.2f;    // sRGB->linear exponent for light colours (tuning knob for hue)
    bool posterize = false;     // the original's "posterization test" screen pass (7 levels per channel; docs/decisions.md)
    bool grading = true;
    float gainR = 1.0f, gainG = 1.0f, gainB = 1.08f;   // colour balance, matched to the original's frames (docs/decisions.md)        // WorldEnvironment brightness / contrast / saturation
    bool lighting = true;
    bool antialias = false;     // supersampled top screen (2x width): doubles the fill, off for hardware speed
    bool shadows = true;
    float shadowBias = 0.004f;  // in units of the light's far distance
    float shadowFov = 120.f;
    int shadowLights = 2;       // how many of the strongest shadow-casting lights the map attenuates
    float shadowSoftness = 1.0f; // penumbra width in shadow-map texels (0 = hard, one pass)
    float shadowCasterNear = 1.5f; // casters closer than this to the light (its own lamp housing) are skipped
    float shadowFar = 14.f;
    int shadowFlip = 0;         // debug: 0 none, 1 flip t, 2 flip s, 3 both, 4 swap
    bool debugLight = false;
    bool shadowNoCasters = false; // debug    // debug: white albedo, no grading (shows lighting x shadow)
    bool wireframeBounds = false;
    bool cullBackfaces = true;
    bool flipCull = false;
    int cullOffBit = -1;        // dev: no culling for table-scene nodes whose index has this bit (finding a mesh)
    float stereoDepth = 0.6f;   // world units of eye separation at full slider
    float focal = 4.0f;         // zero-parallax distance
    bool dealerView = true;     // option: on your turn the top screen looks up at the dealer, the item texts go below
    int stereoLights = 8;       // lights per draw with the 3D slider up. All 8, as in mono: with 4, each draw kept only
                                // the strongest (the shadowed lamps) and lost the fill, so 3D's shadows came out much harsher
    float sliderOverride = -1.f;
    // the shells (the console's fragment lighting left them dark): 0 that lighting, 1 lit flat by the CPU,
    // 2 lit per vertex by their own shader (shell.v.pica), with a highlight
    int shellLight = 2;
    float cpuLitFacing = 0.35f;   // flat: their average facing (N.L) toward a light (matched to the lit draw in the emulator)
    // per vertex: the shells' colours, matched to the original's look on screen (its grading greys the blanks and
    // lifts the live shell); the plastic picked by its hue (blue: blank), the caps (textured) by a gain
    float shellLive[3] = {0.64f, 0.34f, 0.38f};
    float shellBlank[3] = {0.24f, 0.34f, 0.41f};
    float shellCapGain = 0.86f;
    float shellCasingShrink = 0.985f;   // the casing drawn this much thinner, so the brass sleeve lies outside it
    float shellSpec = 0.f;        // per vertex: a highlight (x4 in the combiner); 0 as the original (metallic_specular 0)
    bool costDump = false;      // dev: write the costliest draws to sdmc:/br3ds/costs.txt once   // dev tests: the 3D slider as if set to this (-1: the real slider)
};

// A small scene (shell, item) drawn at a transform inside the main scene, lit by its lights.
struct Prop {
    Scene* scene = nullptr;
    Mat34 world = Mat34::identity();
    bool visible = true;
    // into the shadow map: the shells are not (small and round, each shadowed itself in patches, on the console
    // dark to black, the shadowed light being the one that lights them)
    bool castShadow = true;
    // takes the shadow map's shadow: the shells do not (a shell lying in a caster's shadow read near black on the
    // console, its glossy colour depending on the lights the map darkens)
    bool receiveShadow = true;
};
// The table scene: shadows are drawn on the area between min and max (its top at max.y) from the lamps near `focus`,
// and the puffs belong to it. nullptr: back to the single-player table, which the renderer finds by itself.
void setTable(const Scene* scene, Vec3 focus = {}, Vec3 min = {}, Vec3 max = {});
// Soft smoke sprites (world position, world size, alpha), drawn over the frame by overlay().
struct Puff {
    Vec3 p;
    float size = 1.f, alpha = 0.f;
    Vec3 col{0.42f, 0.4f, 0.38f};   // the muzzle smoke's grey; lit emitter smoke carries its light's colour
    int kind = 0;
    float roll = 0.f;               // turned about the view's axis (radians)
};
void setPuffs(const std::vector<Puff>* puffs);
// the particles' draw pass (the smoke QuadMesh with mat_smoke) in the table scene: puffs are drawn as camera-facing
// quads in the 3D alpha pass, so the cigarette, hands and gun hide them where they are in front
void setPuffMesh(int mesh);
// a quad for each Puff::kind (1 and 2 are the multiplayer's blood)
void setPuffMeshes(int mesh0, int mesh1, int mesh2);
// Text placed in the world (the letters typed on the signature machine), drawn over the top screen.
// Runtime text on a Label3D's spot (baked text can't change): h is the em height in world units;
// font 0 = fake receipt, 1 = DOTMATRI (the counter); align 0 = centre, 2 = right edge at p.
// right / up: the label plane's unit axes in world space; when given, the text lies on that plane (an affine
// fit of the projection at the label), otherwise it faces the screen.
// font: 0 receipt, 1 dot, 2 serif, 3 steelfish. right/up: the label's plane (text drawn on it in perspective).
// bracket: corner brackets around it in this colour (0 none), like the original's selection brackets.
struct TopLabel { Vec3 p; float h; char s[28]; uint32_t color; int font = 0; int align = 0; Vec3 right{0, 0, 0}, up{0, 0, 0}; uint32_t bracket = 0; };
void setTopLabels(const std::vector<TopLabel>* labels);
// Screen text in the original's 960x540 UI space, like a Godot Label: pos is its top-left, scaled by (sx, sy) and
// rotated by rot (radians) about pos + pivot; px is the font size; font as TopLabel. shadow: a black copy offset by
// (shadowX, shadowY) label pixels. chars: how many characters are shown (-1 all). Drawn under the fade to black.
struct Text2D {
    float x = 0, y = 0, sx = 1, sy = 1, rot = 0, pivotX = 0, pivotY = 0, px = 56;
    char s[80] = {0};
    uint32_t color = 0xFFFFFFFFu;
    int font = 0, chars = -1;
    bool shadow = true;
    float shadowX = -3.f, shadowY = 3.f;
    bool center = false;      // x is the line's centre
    float dotsTo = 0.f;       // dots after the text up to this label x (0 = none), then `tail`
    char tail[32] = {0};
    bool overBlack = false;   // drawn over the fade to black (the double or nothing unlock)
};
void setTexts2D(const std::vector<Text2D>* texts);
// Images over the top screen in its 400 x 240 pixels (a romfs t3x, first image), tinted (heaven's DEAD).
struct TopSprite {
    const char* t3x = nullptr;
    float x = 0, y = 0, h = 0;   // centre x, top y, height (width keeps the image's aspect)
    uint32_t color = 0xFFFFFFFFu;
};
void setTopSprites(const std::vector<TopSprite>* sprites);
// Small square specks in the world, one colour (heaven's drifting ash), over the 3D and under the white-out.
struct Speck { Vec3 p; float size; };
void setSpecks(const std::vector<Speck>* specks, uint32_t color = 0xFF000000u);
// The top screen washed toward white (0..1), over the 3D and under the 2D sprites (heaven's white-out).
void setWhiteout(float a);
// A Label3D's text redrawn at runtime (the signed name), in the counter's DOTMATRI, into a texture laid out like
// the pack-time bake (image w x h, raster px, pad, h_align 0/1/2, PIL ascent/descent). Returns a texture id for
// Material::albedoTexOverride; call before drawTop (it renders when the text changes).
int labelTexture(int slot, const char* text, int w, int h, int raster, int pad, int align, int ascent, int descent, int font = 0);
// The blood splatter over the view (additive, as its material): frame 0..3, -1 none.
void setSplatter(int frame, float alpha);

// Props drawn with the next drawTop calls (the vector must stay alive; nullptr = none).
void setProps(const std::vector<Prop>* props);
// An extra contrast about mid grey on the next top-screen frames (1 = none): the muzzle flash's spike.
void setPostContrast(float k);

// The lights the animated people of a scene with baked light stand in (MF_BAKED on a skinned mesh): a far one shining
// along moonDir, and one at lampPos fading with the distance; colours over the texture's own share.
void setBakedLights(Vec3 moonDir, Vec3 moon, Vec3 lampPos, Vec3 lamp);
void setBakedFlicker(float lamp);   // the lamp's strength now, over what was packed (1)

bool init();
void exit();
bool loadTextures(const char* dir, bool lowMemory = false);   // lowMemory: mipmapped textures a size down
void unloadTextures();   // all of them: nothing loaded with them may be drawn after
Settings& settings();
const Stats& stats();

void frameBegin();
// Draws the scene to the top screen (both eyes when the 3D slider is up).
void drawTop(Scene& scene, const CameraView& cam);
// 2D over the top screen after drawTop: black fade (0..1) and the dialogue box, showing the first
// `visibleChars` characters of `text` (typing; < 0 = all).
// `flash` (0..1) washes the frame toward warm white (the revival).
// Called while overlay() draws, for each eye, over the black: 2D drawing of the caller's own on the 400 x 240 top screen,
// every coordinate times sx, sy (the target may be larger). nullptr: nothing.
void setTopDraw(void (*draw)(void* ctx, float sx, float sy), void* ctx = nullptr);
void overlay(const char* text, float black, int visibleChars = -1, float flash = 0.f);
void frameEnd();
void setBrightness(float b);   // multiplies every light (1 normal); stepped by 0.05
bool captureScreens(const char* path);   // dev tests: both screens, raw (see renderer3d.cpp)

// Renders a small scene (an item) at `world`, seen from `cam`, into a square RGBA8 texture (between
// frameBegin and frameEnd). Unlit: the bottom screen tints it to the phosphor colour. Background alpha 0.
bool renderIcon(Scene& scene, const Mat34& world, const CameraView& cam, C3D_Tex* out);

// The lit scene (with props) from `cam` into a square render-target texture, the image stretched to
// `aspect` (drawn back at that aspect). Between frameBegin and frameEnd.
bool renderView(Scene& scene, const CameraView& cam, C3D_Tex* out, float aspect, int isolate = -1);   // isolate: only that node's subtree

C3D_RenderTarget* topTarget(int eye);
C3D_RenderTarget* bottomTarget();
float slider();

}  // namespace br::gfx
