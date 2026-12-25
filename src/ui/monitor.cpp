#include "ui/monitor.h"

#include <citro3d.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "gfx/renderer3d.h"

#include "../platform/autotest.h"
namespace br::ui {

using namespace br::game;

namespace {

constexpr u32 rgba(int r, int g, int b, int a = 255) { return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24); }
// the health counter's phosphor (pale mint) for the few marks drawn over the table
const u32 kMint = rgba(230, 255, 218);
constexpr float kAspect = 320.f / 240.f;
constexpr float kUseHold = 0.6f;   // touching an item shows what it does; holding it this long uses it

// Mint text/lines get a dark halo so they read on the bright felt.
u32 withAlpha(u32 c, float a) { return (c & 0x00FFFFFF) | ((u32)(std::clamp(a, 0.f, 1.f) * 255) << 24); }

}  // namespace

bool Monitor::init() {
    dot_ = C2D_FontLoad("romfs:/fonts/dot.bcfnt");
    receipt_ = C2D_FontLoad("romfs:/fonts/receipt.bcfnt");
    steel_ = C2D_FontLoad("romfs:/fonts/steelfish.bcfnt");
    buf_ = C2D_TextBufNew(8192);
    texOk_ = C3D_TexInitVRAM(&tex_, 512, 256, GPU_RGBA8) || C3D_TexInit(&tex_, 512, 256, GPU_RGBA8);
    if (texOk_) C3D_TexSetFilter(&tex_, GPU_LINEAR, GPU_LINEAR);
    return buf_ != nullptr;
}
Monitor::~Monitor() {
    for (C2D_Font f : {dot_, receipt_, steel_}) if (f) C2D_FontFree(f);
    for (C2D_SpriteSheet s : hvSheet_) if (s) C2D_SpriteSheetFree(s);
    for (C2D_SpriteSheet s : optSheet_) if (s) C2D_SpriteSheetFree(s);
    if (buf_) C2D_TextBufDelete(buf_);
    if (texOk_) C3D_TexDelete(&tex_);
}

// ---------------------------------------------------------------------------------------- framing
// Straight down over one side of the table, "up" on screen pointing at the dealer. The player's view runs
// from just behind the near row of slots to the middle of the table, where the shotgun lies, so its stock
// sits along the top edge. The dealer's view mirrors that on the far side.
void Monitor::frame(View& v, const Flow& flow, int side) {
    Vec3 P{0, 0, 0}, D{0, 0, 0};
    for (int i = 0; i < kGridSlots; i++) {
        P = P + flow.slotWorld(0, i) * (1.f / kGridSlots);
        D = D + flow.slotWorld(1, i) * (1.f / kGridSlots);
    }
    Vec3 dir = D - P;
    dir.y = 0;
    float span = length(dir);   // player row centre to dealer row centre
    if (span < 0.01f) return;
    dir = normalize(dir);
    Vec3 up{0, 1, 0};
    Vec3 right = cross(dir, up);
    Vec3 own = side == 0 ? P : D;
    // lateral spread of this side's slots
    float lat = 0.f, nearest = 0.f, farthest = 0.f;
    for (int i = 0; i < kGridSlots; i++) {
        Vec3 d = flow.slotWorld(side, i) - own;
        lat = std::max(lat, std::fabs(dot(d, right)));
        nearest = std::min(nearest, dot(d, dir));
        farthest = std::max(farthest, dot(d, dir));
    }
    // vertical extent along dir: from behind the near slots to the table's middle
    float back = side == 0 ? nearest - span * 0.12f : -span * 0.5f;
    float front = side == 0 ? span * 0.5f : farthest + span * 0.12f;
    if (side == 0) front = farthest + span * 0.1f;   // your two grids fill the screen; the gun lies between them
    float halfV = (front - back) * 0.5f;
    float halfH = std::max(halfV * kAspect, lat * 1.18f);
    halfV = halfH / kAspect;
    // your side: one screen pixel further over the table (2 halfV span the screen's 240 rows), so the floor's
    // last row past the table's near edge stays out of view
    float mid = (back + front) * 0.5f + (side == 0 ? 2.f * halfV / 240.f : 0.f);
    Vec3 centre = own + dir * mid;
    float fov = 38.f;
    float h = halfV / std::tan(deg2rad(fov) * 0.5f) * 1.15f;   // a little higher: the grids' borders clear the edges
    Vec3 pos = centre + up * h;
    v.cam.fovDeg = fov;
    v.cam.znear = h * 0.3f;
    v.cam.zfar = h * 3.f;
    Mat34 m = Mat34::identity();
    for (int r = 0; r < 3; r++) {
        m.m[r][0] = right[r];
        m.m[r][1] = dir[r];
        m.m[r][2] = up[r];
        m.m[r][3] = pos[r];
    }
    v.cam.world = m;
    v.ground = centre.y;
    // slot rectangles: the projected centres, sized by the spacing to the nearest neighbour
    float sx[kGridSlots], sy[kGridSlots];
    for (int i = 0; i < kGridSlots; i++) project(v, flow.slotWorld(side, i), sx[i], sy[i]);
    for (int i = 0; i < kGridSlots; i++) {
        float dx = 1e9f, dy = 1e9f;
        for (int j = 0; j < kGridSlots; j++) {
            if (j == i) continue;
            float ax = std::fabs(sx[j] - sx[i]), ay = std::fabs(sy[j] - sy[i]);
            if (ay < 8.f) dx = std::min(dx, ax);   // same row
            if (ax < 8.f) dy = std::min(dy, ay);   // same column
        }
        if (dx > 1e8f) dx = dy * 0.8f;
        if (dy > 1e8f) dy = dx * 1.2f;
        float w = dx * 0.94f, hgt = dy * 0.94f;
        v.slot[i] = {sx[i] - w * 0.5f, sy[i] - hgt * 0.5f, w, hgt};
    }
    v.valid = true;
}

void Monitor::buildViews(const Flow& flow) {
    frame(view_[0], flow, 0);
    frame(view_[1], flow, 1);
    // the labels: 232 px Steelfish at Godot's default 0.005 pixel size, times each node's scale
    const Scene* sc = flow.tableScene();
    const char* paths[2] = {"ui parent_shooting decision/text you", "ui parent_shooting decision/text dealer"};
    for (int k = 0; k < 2; k++) {
        int n = sc ? sc->find(paths[k]) : -1;
        if (n < 0) continue;
        const Mat34& w = sc->node(n).world;
        const float h = 232.f * 0.005f;
        float x, y, x0, y0, x1, y1;
        if (!project(view_[0], w.origin(), x, y) || !project(view_[0], w.xform({0, h * 0.5f, 0}), x0, y0) ||
            !project(view_[0], w.xform({0, -h * 0.5f, 0}), x1, y1))
            continue;
        Label& L = label_[k];
        L.px = std::clamp(std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0)), 64.f, 110.f);   // YOU is tiny in the original: keep it readable here
        L.x = std::clamp(x, 60.f, 260.f);
        L.y = std::clamp(y, L.px * 0.5f + 6.f, 234.f - L.px * 0.5f);
        L.ok = true;
    }
    // DEALER and YOU at one size (the larger of the two)
    if (label_[0].ok && label_[1].ok) {
        float px = std::max(label_[0].px, label_[1].px);
        for (Label& L : label_) { L.px = px; L.y = std::clamp(L.y, px * 0.5f + 6.f, 234.f - px * 0.5f); }
    }
    if (label_[0].ok && label_[1].ok && label_[1].y > label_[0].y - 40.f) label_[1].y = std::max(30.f, label_[0].y - 90.f);
}

// The shotgun's outline: its meshes' bounds projected into the player's view.
void Monitor::measureGun(const Flow& flow) {
    const Scene* sc = flow.tableScene();
    gunBox_ = {0, 0, 0, 0};
    if (!sc) return;
    const std::string root = "tabletop parent/shotgun main parent/shotgun parent new";
    float lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
    for (int i = 0; i < sc->nodeCount(); i++) {
        const Node& n = sc->node(i);
        if (n.mesh < 0 || !n.visibleInTree || !(n.layers & 0xFFFFF)) continue;
        if (sc->pathOf(i).compare(0, root.size(), root) != 0) continue;
        const Mesh& m = sc->meshes()[n.mesh];
        for (int c = 0; c < 8; c++) {
            Vec3 p{c & 1 ? m.aabbMax.x : m.aabbMin.x, c & 2 ? m.aabbMax.y : m.aabbMin.y, c & 4 ? m.aabbMax.z : m.aabbMin.z};
            float x, y;
            if (!project(view_[0], n.world.xform(p), x, y)) continue;
            lx = std::min(lx, x); ly = std::min(ly, y); hx = std::max(hx, x); hy = std::max(hy, y);
        }
    }
    if (lx > hx) return;
    // the bounds of a gun lying at an angle are mostly empty table: draw the brackets at 60% of them
    float cx = (lx + hx) * 0.5f, cy = (ly + hy) * 0.5f, w = (hx - lx) * 0.6f, h = (hy - ly) * 0.6f;
    lx = std::max(0.f, cx - w * 0.5f); ly = std::max(0.f, cy - h * 0.5f);
    hx = std::min(320.f, cx + w * 0.5f); hy = std::min(240.f, cy + h * 0.5f);
    gunBox_ = {lx, ly, hx - lx, hy - ly};
}

bool Monitor::project(const View& v, const Vec3& p, float& x, float& y) const {
    Vec3 q = inverse(v.cam.world).xform(p);
    if (q.z > -0.01f) return false;
    float tanY = std::tan(deg2rad(v.cam.fovDeg) * 0.5f), tanX = tanY * kAspect;
    x = 160.f + q.x / -q.z / tanX * 160.f;
    y = 120.f - q.y / -q.z / tanY * 120.f;
    return true;
}

// Anything that changes what the view shows: items, the gun's place, an item in flight.
static void hashSubtree(const Scene* sc, int root, uint32_t& h);

unsigned Monitor::signature(const Flow& flow, int side) const {
    unsigned h = 2166136261u;
    auto mix = [&](unsigned v) { h = (h ^ v) * 16777619u; };
    const Inventory& inv = flow.rules().inventory((Side)side);
    for (int i = 0; i < kGridSlots; i++) mix((unsigned)inv.slots[i].item);
    Vec3 g = flow.gunWorld();
    mix((unsigned)(int)(g.x * 50)); mix((unsigned)(int)(g.y * 50)); mix((unsigned)(int)(g.z * 50));
    mix(flow.itemMoving() ? 1u : 0u);
    mix((unsigned)flow.prompt());
    // the item box (its rise, lid and compartments), the shotgun, and every item prop (lifted from the box,
    // placed, used): the view re-renders when any of them changes
    static int nBox = -2, nGun = -2;
    const Scene* sc = flow.tableScene();
    if (nBox == -2 && sc) {
        nBox = sc->find("tabletop parent/main tabletop/compartments parent");
        nGun = sc->find("tabletop parent/shotgun main parent");
    }
    uint32_t hh = h;
    hashSubtree(sc, nBox, hh);
    hashSubtree(sc, nGun, hh);
    for (const gfx::Prop& pr : flow.props()) {
        const uint8_t* b = (const uint8_t*)&pr.world;
        for (size_t i = 0; i < sizeof pr.world; i++) { hh ^= b[i]; hh *= 16777619u; }
        hh = (hh ^ (pr.visible ? 1u : 0u)) * 16777619u;
    }
    return hh;
}

// SPLIT TABLE: a camera looking across the dealer's half whose bottom edge falls on the line along this screen's top
// edge, at the same scale there (the top screen is 400 px to this one's 320, centred over it), so the table runs on
// across the gap; it looks down 8 degrees, enough to keep the dealer's face in view.
gfx::CameraView Monitor::splitTopCamera() const {
    const View& b = view_[0];
    gfx::CameraView c;
    if (!b.valid) return c;
    const Mat34& w = b.cam.world;
    Vec3 right{w.m[0][0], w.m[1][0], w.m[2][0]}, dir{w.m[0][1], w.m[1][1], w.m[2][1]}, up{0, 1, 0};
    Vec3 pos = w.origin();
    float h = pos.y - b.ground;
    float tanY = std::tan(deg2rad(b.cam.fovDeg) * 0.5f);
    float halfV = h * tanY, halfH = halfV * kAspect;   // the bottom view's half extents on the table
    Vec3 seam = Vec3{pos.x, b.ground, pos.z} + dir * halfV;
    const float fov = 60.f, pitch = 8.f;
    // the seam's half width in the top view (400 x 240) must be 400/320 of the bottom's: at a distance L along the
    // lower frustum edge it is L * sin(fov/2) * (400/240)
    float L = halfH * 1.25f / ((400.f / 240.f) * std::sin(deg2rad(fov) * 0.5f));
    float a = deg2rad(pitch + fov * 0.5f);
    Vec3 cp = seam - dir * (L * std::cos(a)) + up * (L * std::sin(a));
    Vec3 fwd = dir * std::cos(deg2rad(pitch)) - up * std::sin(deg2rad(pitch));
    Vec3 z = fwd * -1.f, x = right, y = cross(z, x);
    Mat34 m = Mat34::identity();
    for (int r = 0; r < 3; r++) { m.m[r][0] = x[r]; m.m[r][1] = y[r]; m.m[r][2] = z[r]; m.m[r][3] = cp[r]; }
    c.world = m;
    c.fovDeg = fov;
    return c;
}

int Monitor::activeView(const Flow& flow) const {
    switch (flow.prompt()) {
    case Prompt::Turn:
    case Prompt::PlaceItem:
    case Prompt::ShootChoice:
    case Prompt::WaiverPickup: return 0;
    case Prompt::Steal: return 1;
    default: return flow.boxOut() ? 0 : -1;   // between items: no fade out and back in
    }
}

Monitor::Rect Monitor::gunRect(const Flow& flow) const {
    (void)flow;
    if (gunBox_.w <= 0) return gunBox_;
    // touch target: the outline, at least a fingertip wide
    Rect r = gunBox_;
    if (r.w < 44) { r.x -= (44 - r.w) * 0.5f; r.w = 44; }
    return r;
}

// Tap above / below the line between the two labels.
Monitor::Rect Monitor::targetButton(int which) const {
    float mid = (label_[0].ok && label_[1].ok) ? (label_[0].y + label_[1].y) * 0.5f : 120.f;
    return which == 1 ? Rect{0.f, 0.f, 320.f, mid} : Rect{0.f, mid, 320.f, 240.f - mid};
}

// ----------------------------------------------------------------------------------------- touch
void Monitor::touch(const Flow& flow, Input& in, float dt) {
    bool touching = (br::at::held() & KEY_TOUCH) != 0;
    bool pressed = touching && !wasTouching_;
    bool released = !touching && wasTouching_;
    touchPosition tp;
    br::at::touchRead(&tp);
    if (touching) { lastX_ = tp.px; lastY_ = tp.py; }
    int x = lastX_, y = lastY_;
    Prompt p = flow.prompt();
    bool shown = fade_ > 0.6f;   // no input while the screen is dark

    if (pressed) {
        downX_ = x; downY_ = y;
        held_ = 0.f;
        inspecting_ = false;
        pressSlot_ = -1;
        pressGun_ = false;
        if (shown && p == Prompt::Turn) {
            for (int i = 0; i < kGridSlots; i++)
                if (view_[0].slot[i].hit(x, y) && flow.rules().inventory(Side::Player).slots[i].item != Item::None) pressSlot_ = i;
            if (pressSlot_ < 0 && gunRect(flow).hit(x, y)) pressGun_ = true;
        }
    }
    if (touching) held_ += dt;

    // the waiver: tap the form to pick it up; the machine's keys type on release over the same key
    for (float& k : keyFlash_) k = std::max(0.f, k - dt * 5.f);
    if (p == Prompt::DoubleOrNothing) {
        // press a key (it lights), release on the same key presses it; the D-pad and A work as well
        if (pressed) {
            donPress_ = -1;
            for (int k = 0; k < 2; k++) if (donOk_ && donBox_[k].hit(x, y)) donPress_ = k;
        }
        if (touching && donPress_ >= 0) in.pick = donPress_;
        if (released) {
            if (donPress_ >= 0 && donBox_[donPress_].hit(x, y)) { in.pick = donPress_; in.a = true; }
            donPress_ = -1;
        }
        wasTouching_ = touching;
        return;
    }
    if (p == Prompt::Crt) {
        // the CRT's keys: press one (it lights), release on it to press it
        if (pressed) {
            crtPress_ = -1;
            for (int k = 0; k < 4; k++)
                if (k != 2 && ((crtOk_ && crtBox_[k].hit(x, y)) || crtButton(k).hit(x, y))) crtPress_ = k;
        }
        if (released) {
            if (crtPress_ >= 0 && (crtBox_[crtPress_].hit(x, y) || crtButton(crtPress_).hit(x, y))) { in.pick = crtPress_; in.a = true; }
            crtPress_ = -1;
        }
        wasTouching_ = touching;
        return;
    }
    if ((p == Prompt::Door && flow.pillsOffered()) || p == Prompt::PillChoice) {
        // DOOR / PILLS / SCREEN, or YES / NO: press one (it lights), release on it to choose
        if (pressed) {
            pairPress_ = -1;
            int nb = p == Prompt::Door ? 3 : 2;
            for (int k = 0; k < nb; k++) if (choiceRect(flow, k).hit(x, y)) pairPress_ = k;
        }
        if (touching && pairPress_ >= 0) in.pick = pairPress_;
        if (released) {
            if (pairPress_ >= 0 && choiceRect(flow, pairPress_).hit(x, y)) { in.pick = pairPress_; in.a = true; }
            pairPress_ = -1;
        }
        wasTouching_ = touching;
        return;
    }
    if (p == Prompt::Door) {   // tap the door button
        if (doorFade_ > 0.6f && released && x >= kDoorX && x < kDoorX + kDoorW && y >= kDoorY && y < kDoorY + kDoorH) in.a = true;
        wasTouching_ = touching;
        return;
    }
    if (p == Prompt::WaiverPickup) {
        if (shown && released) in.a = true;   // tap the release form (anywhere on your side)
        wasTouching_ = touching;
        return;
    }
    if (p == Prompt::Signature) {
        if (waiverFade_ > 0.6f) {
            {
                if (pressed) pressKey_ = keyAt(x, y);
                if (pressKey_ >= 0 && touching) keyFlash_[pressKey_] = 1.f;
                if (released && pressKey_ >= 0 && keyAt(x, y) == pressKey_)
                {
                    in.key = pressKey_ < 26 ? (char)('a' + pressKey_) : pressKey_ == 26 ? '\b' : '\n';
                    br::at::log("key %d at %d,%d down %d,%d real %d", pressKey_, x, y, downX_, downY_, (hidKeysHeld() & KEY_TOUCH) ? 1 : 0);
                }
                if (released) pressKey_ = -1;
            }
        }
        wasTouching_ = touching;
        return;
    }

    if (!shown) { wasTouching_ = touching; return; }
    switch (p) {
    case Prompt::Turn:
        if (touching && pressSlot_ >= 0) {
            in.pick = pressSlot_;   // the item lifts on the top screen while the stylus is on it
            inspecting_ = true;
            if (!view_[0].slot[pressSlot_].hit(x, y)) {
                pressSlot_ = -1;   // slid off: cancel, or slide onto another item to read that one
                for (int i = 0; i < kGridSlots; i++)
                    if (view_[0].slot[i].hit(x, y) && flow.rules().inventory(Side::Player).slots[i].item != Item::None) {
                        pressSlot_ = i;
                        held_ = 0.f;
                    }
            } else if (held_ >= kUseHold) {
                in.a = true;       // held through: use it
                pressSlot_ = -1;
                inspecting_ = false;
            }
        }
        // the gun: touching it reads it (and moves the cursor there), holding it picks it up
        if (touching && pressGun_) {
            in.pick = kGridSlots;
            if (!gunRect(flow).hit(x, y)) pressGun_ = false;   // slid off: cancel
            else if (held_ >= kUseHold) {
                in.a = true;
                pressGun_ = false;
            }
        }
        // swipe up from anywhere on the lower part: pick up the gun
        if (touching && pressSlot_ < 0 && downY_ - y > 60 && std::abs(x - downX_) < 70) {
            in.pick = kGridSlots;
            in.a = true;
            pressGun_ = false;
            downY_ = -1000;   // once per stroke
        }
        if (released) {
            pressSlot_ = -1;
            pressGun_ = false;
            inspecting_ = false;
        }
        break;
    case Prompt::PlaceItem:
        if (pressed)
            for (int i = 0; i < kGridSlots; i++)
                if (view_[0].slot[i].hit(x, y) && flow.rules().inventory(Side::Player).slots[i].item == Item::None) {
                    in.pick = i;
                    in.a = true;
                }
        break;
    case Prompt::Steal:
        if (pressed)
            for (int i = 0; i < kGridSlots; i++)
                if (view_[1].slot[i].hit(x, y) && flow.rules().inventory(Side::Dealer).slots[i].item != Item::None) {
                    in.pick = i;
                    in.a = true;
                }
        break;
    case Prompt::ShootChoice:
        if (touching) {
            if (targetButton(1).hit(x, y)) in.pick = 1;
            else if (targetButton(0).hit(x, y)) in.pick = 0;
        }
        if (released) {
            int t = targetButton(1).hit(x, y) ? 1 : targetButton(0).hit(x, y) ? 0 : -1;
            int d = targetButton(1).hit(downX_, downY_) ? 1 : targetButton(0).hit(downX_, downY_) ? 0 : -1;
            if (t >= 0 && t == d) { in.pick = t; in.a = true; }
        }
        break;
    case Prompt::Continue:
    case Prompt::Briefcase:   // a tap opens the next latch / the lid
        if (pressed) in.a = true;
        break;
    default: break;
    }
    wasTouching_ = touching;
}

// ------------------------------------------------------------------------------------------ draw
void Monitor::drawText(C2D_Font font, const char* s, float x, float y, float scale, u32 color, int align) {
    if (!s || !*s) return;
    C2D_Text t;
    C2D_TextFontParse(&t, font, buf_, s);
    C2D_TextOptimize(&t);
    u32 flags = C2D_WithColor | (align == 1 ? C2D_AlignCenter : align == 2 ? C2D_AlignRight : C2D_AlignLeft);
    // a one-pixel dark halo keeps it legible on the felt
    u32 shadow = rgba(0, 0, 0, (color >> 24) * 3 / 4);
    for (int k = 0; k < 4; k++)
        C2D_DrawText(&t, flags, x + (k == 0 ? 1 : k == 1 ? -1 : 0), y + (k == 2 ? 1 : k == 3 ? -1 : 0), 0.6f, scale, scale, shadow);
    C2D_DrawText(&t, flags, x, y, 0.61f, scale, scale, color);
}

// Corner brackets, like the original's selection brackets.
void Monitor::drawFrame(const Rect& r, u32 color, float t) {
    float l = std::min(r.w, r.h) * 0.28f, o = 1.5f * std::sin(t * 6.f);
    float x0 = r.x - o, y0 = r.y - o, x1 = r.x + r.w + o, y1 = r.y + r.h + o;
    const float k = 2.f;
    C2D_DrawRectSolid(x0, y0, 0.55f, l, k, color); C2D_DrawRectSolid(x0, y0, 0.55f, k, l, color);
    C2D_DrawRectSolid(x1 - l, y0, 0.55f, l, k, color); C2D_DrawRectSolid(x1 - k, y0, 0.55f, k, l, color);
    C2D_DrawRectSolid(x0, y1 - k, 0.55f, l, k, color); C2D_DrawRectSolid(x0, y1 - l, 0.55f, k, l, color);
    C2D_DrawRectSolid(x1 - l, y1 - k, 0.55f, l, k, color); C2D_DrawRectSolid(x1 - k, y1 - l, 0.55f, k, l, color);
}

// A small CRT card: the item's name in the counter's dot font, its description in the receipt font.
void Monitor::drawTooltip(const Flow& flow, Item it, const Rect& near) {
    const Text& tx = flow.text();
    std::string name = tx(itemTextKey(it));
    std::string desc = tx((std::string(itemTextKey(it)) + " DESC").c_str());
    for (size_t at; (at = desc.find("\\n")) != std::string::npos;) desc.replace(at, 2, "\n");   // the texts' line breaks
    drawTooltipText(name.c_str(), desc.c_str(), near);
}

void Monitor::drawDescStrip(const std::string& name, std::string desc) {
    C2D_Font font = receipt_;   // the dialogue / description font
    if (!font) return;
    for (size_t at; (at = desc.find("\\n")) != std::string::npos;) desc.replace(at, 2, "\n");
    std::vector<std::string> lines;
    for (size_t a = 0; a <= desc.size();) {
        size_t b = desc.find('\n', a);
        if (b == std::string::npos) b = desc.size();
        if (b > a) lines.push_back(desc.substr(a, b - a));
        a = b + 1;
    }
    // the top screen's sizes (Flow::itemTexts: 34 and 24 px of 540) at this screen's 240 rows
    const float lf = C2D_FontGetInfo(font)->lineFeed;
    const float namePx = 34.f * 240.f / 540.f * 1.1f, descPx = 24.f * 240.f / 540.f * 1.1f;
    const float descGap = descPx * 1.2f;
    float y = 236.f - descGap * lines.size() - namePx * 1.15f;
    // a soft dark band under the text, so it reads over the table
    for (int i = 0; i < 8; i++)
        C2D_DrawRectSolid(0, y - 6 + i * 2, 0.58f, 320, 240 - (y - 6 + i * 2), rgba(0, 0, 0, 14));
    auto line = [&](const std::string& s, float yy, float px, float sh) {
        C2D_Text t;
        C2D_TextFontParse(&t, font, buf_, s.c_str());
        C2D_TextOptimize(&t);
        float sc = px / lf;
        float tw, th;
        C2D_TextGetDimensions(&t, sc, sc, &tw, &th);
        if (tw > 312.f) sc *= 312.f / tw;   // a long line is narrowed to fit
        C2D_DrawText(&t, C2D_WithColor | C2D_AlignCenter, 160.f - sh, yy + sh, 0.6f, sc, sc, rgba(0, 0, 0, 255));
        C2D_DrawText(&t, C2D_WithColor | C2D_AlignCenter, 160.f, yy, 0.61f, sc, sc, rgba(255, 255, 255, 255));
    };
    line(name, y, namePx, 1.f);
    y += namePx * 1.15f;
    for (const std::string& l : lines) { line(l, y, descPx, 1.f); y += descGap; }
}

void Monitor::drawTooltipText(const char* name, const char* desc, const Rect& near) {
    const float w = 200.f, h = 62.f;
    float x = std::clamp(near.x + near.w * 0.5f - w * 0.5f, 6.f, 314.f - w);
    float y = near.y > 120.f ? near.y - h - 6.f : near.y + near.h + 6.f;
    y = std::clamp(y, 4.f, 236.f - h);
    C2D_DrawRectSolid(x, y, 0.58f, w, h, rgba(4, 8, 6, 235));
    for (float sy = y + 1; sy < y + h; sy += 3) C2D_DrawRectSolid(x, sy, 0.585f, w, 1, rgba(230, 255, 218, 10));
    C2D_DrawRectSolid(x, y, 0.59f, w, 1, withAlpha(kMint, 0.6f));
    C2D_DrawRectSolid(x, y + h - 1, 0.59f, w, 1, withAlpha(kMint, 0.6f));
    drawText(dot_, name, x + w * 0.5f, y + 4, 0.55f, kMint, 1);
    drawText(receipt_, desc, x + w * 0.5f, y + 24, 0.42f, withAlpha(kMint, 0.85f), 1);
}

void Monitor::draw(const Flow& flow, float dt, const char* devLine) {
    t_ += dt;
    Prompt p = flow.prompt();
    int want = activeView(flow);
    // fade: out quickly when the moment passes, in a beat after it's yours
    // a death blacks out the whole view (DeathManager's viewblocker), this screen with it
    float target = want >= 0 && !flow.blackout() ? 1.f : 0.f;
    // in: a linear 0.45 s rise out of black (eased when drawn); out: quick
    if (target > fade_) fade_ = std::min(target, fade_ + dt / 0.45f);
    else fade_ += (target - fade_) * std::min(1.f, dt * 8.f);
    if (want >= 0 && want != shownView_) {
        if (fade_ < 0.05f) shownView_ = want;   // switch views while dark
        else fade_ = std::max(0.f, fade_ - dt * 8.f);
    }
    View& v = view_[shownView_];

    C2D_TextBufClear(buf_);
    C2D_TargetClear(gfx::bottomTarget(), rgba(0, 0, 0));
    C2D_SceneBegin(gfx::bottomTarget());
    // double or nothing: the machine's keys face on, a frame on each, the one chosen bright; YES / NO under them
    {
        bool on = p == Prompt::DoubleOrNothing;
        donFade_ += ((on ? 1.f : 0.f) - donFade_) * std::min(1.f, dt * (on ? 3.f : 8.f));
        if (donFade_ > 0.01f && donShown_) {
            C2D_Image img{&tex_, &sub_};
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, rgba(0, 0, 0, 255), 1.f - donFade_);
            C2D_DrawImageAt(img, 0, 0, 0.1f, &tint, 320.f / 512.f, 240.f / 256.f);
            C2D_DrawRectSolid(0, 0, 0.11f, 1, 1, 0);   // back to plain colour mode before the glyphs
            if (donOk_) {
                static const char* kWord[2] = {"YES", "NO"};
                for (int k = 0; k < 2; k++) {
                    bool sel = flow.donCursor() == k || donPress_ == k;
                    float a = (sel ? 0.95f : 0.3f + 0.1f * std::sin(t_ * 3.f)) * donFade_;
                    drawFrame(donBox_[k], withAlpha(kMint, a), sel ? t_ : 0.f);
                    const Rect& r = donBox_[k];
                    drawText(steel_ ? steel_ : dot_, kWord[k], r.x + r.w * 0.5f, std::min(214.f, r.y + r.h + 4), 0.6f,
                             withAlpha(kMint, (sel ? 1.f : 0.55f) * donFade_), 1);
                }
            }
            return;
        }
    }
    // the bathroom CRT: its keys face on, a frame on each (lit as pressed), its word under it
    {
        bool on = p == Prompt::Crt;
        crtFade_ += ((on ? 1.f : 0.f) - crtFade_) * std::min(1.f, dt * (on ? 3.f : 8.f));
        if (crtFade_ > 0.01f && crtShown_) {
            C2D_Image img{&tex_, &sub_};
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, rgba(0, 0, 0, 255), 1.f - crtFade_);
            C2D_DrawImageAt(img, 0, 0, 0.1f, &tint, 320.f / 512.f, 240.f / 256.f);
            C2D_DrawRectSolid(0, 0, 0.11f, 1, 1, 0);   // back to plain colour mode before the glyphs
            // the key strip in a band at the top; below it a plain panel of four buttons, one per key
            // the band ends just under the keys (the flesh hanging below them is cut off)
            crtBand_ = 104.f;
            if (crtOk_) {
                float b = 0.f;
                for (int k = 0; k < 4; k++) b = std::max(b, crtBox_[k].y + crtBox_[k].h);
                crtBand_ = std::clamp(b + 4.f, 40.f, 120.f);
            }
            C2D_DrawRectSolid(0, crtBand_, 0.12f, 320, 240 - crtBand_, rgba(0, 0, 0, (int)(255 * crtFade_)));
            C2D_DrawRectSolid(14, crtBand_, 0.13f, 292, 1, withAlpha(kMint, 0.25f * crtFade_));
            static const char* kWord[4] = {"<", ">", "WINDOW", "EXIT"};
            static const char* kHint[4] = {"LEFT", "RIGHT", "A", "B"};
            for (int k = 0; k < 4; k++) {
                if (k == 2) continue;   // no WINDOW button: left / right cycle the windows
                float lit = std::max(flow.crtFlash(k), crtPress_ == k ? 1.f : 0.f);
                // the 3D key: a faint frame, bright as it is pressed
                if (crtOk_)
                    drawFrame(crtBox_[k], withAlpha(kMint, (0.2f + 0.75f * lit) * crtFade_), lit > 0.f ? t_ : 0.f);
                Rect r = crtButton(k);
                float a = (0.4f + 0.55f * lit + 0.06f * std::sin(t_ * 3.f + k)) * crtFade_;
                if (lit > 0.f) C2D_DrawRectSolid(r.x + 3, r.y + 3, 0.14f, r.w - 6, r.h - 6, withAlpha(kMint, 0.12f * lit * crtFade_));
                drawFrame(r, withAlpha(kMint, std::min(1.f, a)), lit > 0.f ? t_ : 0.f);
                drawText(steel_ ? steel_ : dot_, kWord[k], r.x + r.w * 0.5f, r.y + (k < 2 ? 8 : 16), k < 2 ? 1.3f : 0.5f,
                         withAlpha(kMint, (0.7f + 0.3f * lit) * crtFade_), 1);
                drawText(dot_, kHint[k], r.x + r.w * 0.5f, r.y + r.h - 18, 0.32f, withAlpha(kMint, 0.5f * crtFade_), 1);
            }
            return;
        }
    }
    // the waiver owns the screen from the pickup until the machine shuts down
    // the machine shows on the bottom once the pickup animation is over (the Signature prompt), and stays
    // until it shuts down after the name is punched
    if (p == Prompt::Signature) machineReady_ = true;
    if (!flow.signatureScreenOn()) machineReady_ = false;
    bool waiver = machineReady_;
    waiverFade_ += ((waiver ? 1.f : 0.f) - waiverFade_) * std::min(1.f, dt * (waiver ? 4.f : 8.f));
    if (waiverFade_ > 0.01f) {
        drawWaiver(flow);
        if (devLine && *devLine) {
            char l2[64];
            std::snprintf(l2, sizeof l2, "machine ok%d shown%d keyR %.0f a %.0f,%.0f", machineOk_, machineShown_, keyR_, keyX_[0], keyY_[0]);
            drawText(dot_, l2, 4, 218, 0.32f, rgba(196, 160, 92, 200), 0);
            drawText(dot_, devLine, 4, 228, 0.32f, rgba(196, 160, 92, 200), 0);
        }
        return;
    }
    // the intro: brackets around a door button, like the original's selection brackets on the door
    doorFade_ += ((p == Prompt::Door ? 1.f : 0.f) - doorFade_) * std::min(1.f, dt * (p == Prompt::Door ? 3.f : 8.f));
    bool pair = flow.pillsOffered() || p == Prompt::PillChoice;
    if (doorFade_ > 0.01f && !pair) {
        float a = (0.55f + 0.25f * std::sin(t_ * 3.f)) * doorFade_;
        drawFrame({kDoorX, kDoorY, kDoorW, kDoorH}, withAlpha(kMint, a), t_);
        drawText(steel_ ? steel_ : dot_, flow.introStage() == 0 ? "DOOR" : "BACKROOM", 160, 106, 0.7f, withAlpha(kMint, doorFade_), 1);
    }
    // the bathroom with the pills: DOOR or PILLS; then CONSUME PILLS? YES or NO
    {
        bool on = (p == Prompt::Door && pair) || p == Prompt::PillChoice;
        pillFade_ += ((on ? 1.f : 0.f) - pillFade_) * std::min(1.f, dt * (on ? 3.f : 8.f));
        if (pillFade_ > 0.01f) {
            bool choice = p == Prompt::PillChoice;
            static const char* kDoorPills[3] = {"DOOR", "PILLS", "SCREEN"};
            static const char* kYesNo[2] = {"YES", "NO"};
            int cur = choice ? flow.pillCursor() : flow.doorCursor();
            for (int k = 0; k < (choice ? 2 : 3); k++) {
                bool sel = pairPress_ == k || cur == k;
                float a = (sel ? 0.85f + 0.15f * std::sin(t_ * 3.f) : 0.3f) * pillFade_;
                Rect r = choice ? pairRect(k) : choiceRect(flow, k);
                drawFrame(r, withAlpha(kMint, a), sel ? t_ : 0.f);
                drawText(steel_ ? steel_ : dot_, (choice ? kYesNo : kDoorPills)[k], r.x + r.w * 0.5f, r.y + r.h * 0.5f - 14, 0.7f,
                         withAlpha(kMint, (sel ? 1.f : 0.6f) * pillFade_), 1);
            }
        }
    }
    if (v.sig && texView_ == shownView_ && fade_ > 0.01f) {
        C2D_Image img{&tex_, &sub_};
        C2D_DrawImageAt(img, 0, 0, 0.1f, nullptr, 320.f / 512.f, 240.f / 256.f);
    }

    const Inventory& pinv = flow.rules().inventory(Side::Player);
    const Inventory& dinv = flow.rules().inventory(Side::Dealer);
    if (fade_ > 0.01f) {
        switch (p) {
        case Prompt::WaiverPickup: {
            // brackets on the release form where it lies
            const Scene* sc = flow.tableScene();
            int n = sc ? sc->find("signature machine2/release form on table") : -1;
            float x, y;
            if (n >= 0 && project(view_[0], sc->node(n).world.origin(), x, y)) {
                float a = 0.45f + 0.3f * std::sin(t_ * 3.f);
                drawFrame({x - 34, y - 40, 68, 80}, withAlpha(kMint, a * fade_), t_);
            }
            break;
        }
        case Prompt::Turn: {
            if (pressSlot_ >= 0) drawFrame(v.slot[pressSlot_], kMint, t_);
            else if (flow.cursor() >= 0 && flow.cursor() < kGridSlots && pinv.slots[flow.cursor()].item != Item::None)
                drawFrame(v.slot[flow.cursor()], withAlpha(kMint, 0.45f), t_);
            Rect g = gunRect(flow);
            bool gunCursor = pressSlot_ < 0 && flow.cursor() == kGridSlots;
            if (gunBox_.w > 0) {
                float a = pressGun_ ? 0.95f : gunCursor ? 0.6f : 0.22f + 0.12f * std::sin(t_ * 3.f);
                drawFrame(gunBox_, withAlpha(kMint, a), pressGun_ || gunCursor ? t_ : 0.f);
            }
            if (pressGun_ || gunCursor) {
                // the shotgun reads like an item: its name and SHOTGUN DESC, and the hold bar while pressed
                Rect gr = gunBox_.w > 0 ? gunBox_ : g;
                if (pressGun_) {
                    float k = std::min(1.f, held_ / kUseHold);
                    C2D_DrawRectSolid(gr.x, gr.y + gr.h - 3, 0.57f, gr.w, 3, rgba(0, 0, 0, 160));
                    C2D_DrawRectSolid(gr.x, gr.y + gr.h - 3, 0.575f, gr.w * k, 3, kMint);
                }

            }
            if (pressSlot_ >= 0) {
                const Rect& r = v.slot[pressSlot_];
                float k = std::min(1.f, held_ / kUseHold);
                C2D_DrawRectSolid(r.x, r.y + r.h - 3, 0.57f, r.w, 3, rgba(0, 0, 0, 160));
                C2D_DrawRectSolid(r.x, r.y + r.h - 3, 0.575f, r.w * k, 3, kMint);
            }
            // the name and description: on the top screen (Flow::itemTexts), or here with DEALER VIEW on
            if (gfx::settings().dealerView) {
                int s = pressSlot_ >= 0 ? pressSlot_ : pressGun_ ? kGridSlots : flow.cursor();
                if (s >= 0 && s < kGridSlots && pinv.slots[s].item != Item::None) {
                    const char* key = itemTextKey(pinv.slots[s].item);
                    drawDescStrip(flow.text()(key), flow.text()((std::string(key) + " DESC").c_str()));
                } else if (s == kGridSlots) drawDescStrip("SHOTGUN", flow.text()("SHOTGUN DESC"));
            }
            break;
        }
        case Prompt::PlaceItem: {
            float a = 0.35f + 0.35f * (0.5f + 0.5f * std::sin(t_ * 5.f));
            for (int i = 0; i < kGridSlots; i++)
                if (pinv.slots[i].item == Item::None) drawFrame(v.slot[i], withAlpha(kMint, a), 0.f);
            break;
        }
        case Prompt::Steal: {
            for (int i = 0; i < kGridSlots; i++)
                if (dinv.slots[i].item != Item::None && dinv.slots[i].item != Item::Adrenaline)
                    drawFrame(v.slot[i], withAlpha(kMint, 0.5f + 0.3f * std::sin(t_ * 5.f + i)), t_);
            if (gfx::settings().dealerView) {
                int s = flow.cursor();
                if (s >= 0 && s < kGridSlots && dinv.slots[s].item != Item::None) {
                    const char* key = itemTextKey(dinv.slots[s].item);
                    drawDescStrip(flow.text()(key), flow.text()((std::string(key) + " DESC").c_str()));
                }
            }
            float left = std::max(0.f, flow.stealTimeLeft());
            C2D_DrawRectSolid(0, 0, 0.56f, 320.f * left / 7.f, 2, withAlpha(kMint, 0.8f));
            break;
        }
        case Prompt::ShootChoice: {
            // the gun is in your hands: the table dims a little and DEALER / YOU fade in where they lie on
            // it, in the original's Steelfish, the one you point at brightening (0.4 -> 1.0)
            float f = flow.decisionFade();
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, rgba(0, 0, 0, (int)(90 * f)));
            for (int k = 0; k < 2; k++) {
                const Label& L = label_[k];
                float tint = flow.decisionTint(k);
                int c = (int)(255 * tint);
                u32 col = rgba(c, c, c, (int)(255 * f));
                const char* word = k == 1 ? "DEALER" : "YOU";
                C2D_Font font = steel_ ? steel_ : dot_;
                float scale = L.px / C2D_FontGetInfo(font)->lineFeed * 1.25f;
                C2D_Text t;
                C2D_TextFontParse(&t, font, buf_, word);
                C2D_TextOptimize(&t);
                float tw, th;
                C2D_TextGetDimensions(&t, scale, scale, &tw, &th);
                // the word stays on the screen: no wider than 150 px, slid in from the edges
                if (tw > 130.f) { scale *= 130.f / tw; th *= 130.f / tw; tw = 130.f; }
                const float m = 4.f;   // margin from the screen edge
                Rect r{L.x - tw * 0.5f - 10, L.y - L.px * 0.62f - 4, tw + 20, th + 8};
                float dx = std::clamp(r.x, m, 320.f - m - r.w) - r.x, dy = std::clamp(r.y, m, 240.f - m - r.h) - r.y;
                r.x += dx;
                r.y += dy;
                C2D_DrawText(&t, C2D_WithColor | C2D_AlignCenter, L.x + dx, L.y - L.px * 0.62f + dy, 0.6f, scale, scale, col);
            }
            break;
        }
        default: break;
        }
        // the fade itself: black over everything
        float k = fade_ * fade_ * (3.f - 2.f * fade_);   // eased, so the view rises out of black smoothly
        if (k < 0.999f) C2D_DrawRectSolid(0, 0, 0.9f, 320, 240, rgba(0, 0, 0, (int)((1.f - k) * 255)));
    }
    if (devLine && *devLine) {
        char l2[96];
        std::snprintf(l2, sizeof l2, "view %d/%d ok%d sig%u fade%.2f L%d %.0f,%.0f,%.0f L%d %.0f,%.0f,%.0f", shownView_, texView_, texOk_ ? 1 : 0, v.sig & 0xFFFF, fade_, label_[0].ok, label_[0].x, label_[0].y, label_[0].px, label_[1].ok, label_[1].x, label_[1].y, label_[1].px);
        drawText(dot_, l2, 4, 218, 0.32f, rgba(196, 160, 92, 200), 0);
        drawText(dot_, devLine, 4, 228, 0.32f, rgba(196, 160, 92, 200), 0);
    }
}

}  // namespace br::ui

namespace br::ui {
using namespace br::game;

// ------------------------------------------------------------------------------- the waiver
// The signature machine's keys, as its button colliders lie on the baseplate: eight columns, four rows,
// read down each column (a b / c d e / f g / h i j k ...), backspace and enter in the third row.
namespace {

const u32 kLcd = rgba(222, 255, 236);   // the machine's screen: its Label3D green through the display glow, as the top screen shows it
}  // namespace

// The machine seen straight down onto its face: the keys and its screen fill the bottom screen. The
// camera follows the machine while it is brought up (the pickup animation).
static float keyPitch(const Vec3* kp) { return length(kp[1] - kp[0]); }

// The double nothing machine seen face on, from the side you sit (the "yes no" camera's side): framed on its two
// keys with room around them; each key's box is its mesh bounds as this camera sees them.
void Monitor::frameDouble(const Flow& flow) {
    donOk_ = false;
    const Scene* sc = flow.tableScene();
    if (!sc || flow.donKeyNode(0) < 0 || flow.donKeyNode(1) < 0) return;
    auto centre = [&](int ni) {
        const Node& n = sc->node(ni);
        if (n.mesh < 0) return n.world.origin();
        const Mesh& me = sc->meshes()[n.mesh];
        return n.world.xform((me.aabbMin + me.aabbMax) * 0.5f);
    };
    Vec3 k0 = centre(flow.donKeyNode(0)), k1 = centre(flow.donKeyNode(1));
    Vec3 mid = (k0 + k1) * 0.5f;
    Vec3 eye = flow.camera().world.origin();
    Vec3 back = normalize(eye - mid);            // towards you
    Vec3 right = normalize(k1 - k0);              // YES on the left, NO on the right
    right = normalize(right - back * dot(right, back));
    Vec3 up = cross(back, right);
    float span = length(k1 - k0);
    float fov = 36.f, t = std::tan(deg2rad(fov) * 0.5f);
    float dist = std::max(span * 1.0f / (t * kAspect), span * 0.7f / t);   // the two keys fill most of the width
    Vec3 pos = mid + back * dist;
    Mat34 m = Mat34::identity();
    for (int r = 0; r < 3; r++) {
        m.m[r][0] = right[r];
        m.m[r][1] = up[r];
        m.m[r][2] = back[r];
        m.m[r][3] = pos[r];
    }
    double_.cam.world = m;
    double_.cam.fovDeg = fov;
    double_.cam.znear = dist * 0.2f;
    double_.cam.zfar = dist * 6.f;
    for (int k = 0; k < 2; k++) {
        donBox_[k] = {};
        float lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
        const Node& n = sc->node(flow.donKeyNode(k));
        if (n.mesh < 0) continue;
        const Mesh& me = sc->meshes()[n.mesh];
        for (int c = 0; c < 8; c++) {
            Vec3 q{c & 1 ? me.aabbMax.x : me.aabbMin.x, c & 2 ? me.aabbMax.y : me.aabbMin.y, c & 4 ? me.aabbMax.z : me.aabbMin.z};
            float x, y;
            if (!project(double_, n.world.xform(q), x, y)) continue;
            lx = std::min(lx, x); ly = std::min(ly, y); hx = std::max(hx, x); hy = std::max(hy, y);
        }
        if (lx < hx) donBox_[k] = {lx - 4, ly - 4, hx - lx + 8, hy - ly + 8};
    }
    donOk_ = donBox_[0].w > 0.f && donBox_[1].w > 0.f;
}

// The CRT seen face on from where you stand: its screen and the key strip under it fill the bottom screen; each
// key's box is its mesh bounds as this camera sees them.
void Monitor::frameCrt(const Flow& flow) {
    crtOk_ = false;
    const Scene* sc = flow.tableScene();
    if (!sc || flow.crtNode() < 0) return;
    auto centre = [&](int ni) {
        const Node& n = sc->node(ni);
        if (n.mesh < 0) return n.world.origin();
        const Mesh& me = sc->meshes()[n.mesh];
        return n.world.xform((me.aabbMin + me.aabbMax) * 0.5f);
    };
    for (int k = 0; k < 4; k++) if (flow.crtKeyNode(k) < 0) return;
    Vec3 k0 = centre(flow.crtKeyNode(0)), k3 = centre(flow.crtKeyNode(3));
    Vec3 mid = (k0 + k3) * 0.5f;
    Vec3 eye = flow.camera().world.origin();
    Vec3 back = normalize(eye - mid);            // towards you
    Vec3 right = normalize(k3 - k0);              // the arrows on the left, EXIT on the right
    right = normalize(right - back * dot(right, back));
    Vec3 up = cross(back, right);
    float span = length(k3 - k0);
    float fov = 36.f, t = std::tan(deg2rad(fov) * 0.5f);
    // only the controls: the key strip across the width near the top, the words under it; the screen stays on
    // the top screen
    float dist = span * 0.72f / (t * kAspect);
    Vec3 pos = mid - up * (span * 0.4f) + back * dist;   // the strip near the top, the screen out of view
    Mat34 m = Mat34::identity();
    for (int r = 0; r < 3; r++) {
        m.m[r][0] = right[r];
        m.m[r][1] = up[r];
        m.m[r][2] = back[r];
        m.m[r][3] = pos[r];
    }
    crt_.cam.world = m;
    crt_.cam.fovDeg = fov;
    crt_.cam.znear = dist * 0.2f;
    crt_.cam.zfar = dist * 6.f;
    for (int k = 0; k < 4; k++) {
        crtBox_[k] = {};
        float lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
        const Node& n = sc->node(flow.crtKeyNode(k));
        if (n.mesh < 0) continue;
        const Mesh& me = sc->meshes()[n.mesh];
        for (int c = 0; c < 8; c++) {
            Vec3 q{c & 1 ? me.aabbMax.x : me.aabbMin.x, c & 2 ? me.aabbMax.y : me.aabbMin.y, c & 4 ? me.aabbMax.z : me.aabbMin.z};
            float x, y;
            if (!project(crt_, n.world.xform(q), x, y)) continue;
            lx = std::min(lx, x); ly = std::min(ly, y); hx = std::max(hx, x); hy = std::max(hy, y);
        }
        if (lx < hx) crtBox_[k] = {lx - 4, ly - 4, hx - lx + 8, hy - ly + 8};
    }
    crtOk_ = crtBox_[0].w > 0.f && crtBox_[3].w > 0.f;
}

void Monitor::frameMachine(const Flow& flow) {
    machineOk_ = false;
    const Scene* sc = flow.tableScene();
    if (!sc) return;
    Vec3 kp[28], lp[6];
    for (int k = 0; k < 28; k++) {
        int n = flow.signatureKeyNode(k);
        if (n < 0) return;
        kp[k] = sc->node(n).world.origin();
    }
    for (int i = 0; i < 6; i++) {
        int n = flow.signatureLetterNode(i);
        if (n < 0) return;
        lp[i] = sc->node(n).world.origin();
    }
    Vec3 kc{0, 0, 0}, lc{0, 0, 0};
    for (auto& p : kp) kc = kc + p * (1.f / 28.f);
    for (auto& p : lp) lc = lc + p * (1.f / 6.f);
    // the keypad's plane: along its columns (a -> x) and down its rows (h -> k)
    Vec3 ex = kp['x' - 'a'] - kp[0], ez = kp['k' - 'a'] - kp['h' - 'a'];
    Vec3 nrm = normalize(cross(ex, ez));
    Vec3 eye = flow.camera().world.origin();
    if (dot(nrm, eye - kc) < 0) nrm = -nrm;   // the side you look at it from
    // upright as you would read it: the machine's screen at the top, the key letters the right way up
    Vec3 up = normalize(ex - nrm * dot(ex, nrm)) * -1.f;
    Vec3 right = cross(up, nrm);
    // framed on the keypad and the name strip together (their bounds, centred)
    float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
    Vec3 sp[6];
    int ns = 0;
    for (int i = 0; i < 6; i++) {
        int n = flow.signatureStripNode(i);
        if (n >= 0) sp[ns++] = sc->node(n).world.origin();
    }
    for (int i = 0; i < 34 + ns; i++) {
        Vec3 d = (i < 28 ? kp[i] : i < 34 ? lp[i - 28] : sp[i - 34]) - kc;
        u0 = std::min(u0, dot(d, right)); u1 = std::max(u1, dot(d, right));
        v0 = std::min(v0, dot(d, up)); v1 = std::max(v1, dot(d, up));
    }
    Vec3 mid = kc + right * ((u0 + u1) * 0.5f) + up * ((v0 + v1) * 0.5f);
    float pad = keyPitch(kp) * 0.6f;   // the colliders are key centres: room for the caps
    float hw = (u1 - u0) * 0.5f + pad, hh = (v1 - v0) * 0.5f + pad;
    float fov = 36.f, t = std::tan(deg2rad(fov) * 0.5f);
    float dist = std::max(hh * 1.04f / t, hw * 1.04f / (t * kAspect));
    Vec3 pos = mid + nrm * dist;
    Mat34 m = Mat34::identity();
    for (int r = 0; r < 3; r++) {
        m.m[r][0] = right[r];
        m.m[r][1] = up[r];
        m.m[r][2] = nrm[r];
        m.m[r][3] = pos[r];
    }
    machine_.cam.world = m;
    machine_.cam.fovDeg = fov;
    machine_.cam.znear = dist * 0.3f;
    machine_.cam.zfar = dist * 4.f;
    for (int k = 0; k < 28; k++) project(machine_, kp[k], keyX_[k], keyY_[k]);
    // hitboxes: the 2D bounds of each key's collider mesh (and its child meshes) as this camera sees them
    {
        const Scene* sc = flow.tableScene();
        for (int k = 0; k < 28; k++) {
            keyBox_[k] = {};
            int kn = flow.signatureKeyNode(k);
            if (!sc || kn < 0) continue;
            float lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
            auto add = [&](int ni) {
                const Node& n = sc->node(ni);
                if (n.mesh < 0) return;
                const Mesh& m = sc->meshes()[n.mesh];
                for (int c = 0; c < 8; c++) {
                    Vec3 q{c & 1 ? m.aabbMax.x : m.aabbMin.x, c & 2 ? m.aabbMax.y : m.aabbMin.y, c & 4 ? m.aabbMax.z : m.aabbMin.z};
                    float x, y;
                    if (!project(machine_, n.world.xform(q), x, y)) continue;
                    lx = std::min(lx, x); ly = std::min(ly, y); hx = std::max(hx, x); hy = std::max(hy, y);
                }
            };
            add(kn);
            if (lx > hx) for (int ch : sc->node(kn).children) add(ch);
            if (lx < hx) keyBox_[k] = {lx, ly, hx - lx, hy - ly};
        }
    }
    for (int i = 0; i < 6; i++) project(machine_, lp[i], letX_[i], letY_[i]);
    // a key's reach: half the spacing between neighbouring keys (a -> b)
    keyR_ = 0.5f * std::sqrt((keyX_[1] - keyX_[0]) * (keyX_[1] - keyX_[0]) + (keyY_[1] - keyY_[0]) * (keyY_[1] - keyY_[0]));
    letPx_ = std::sqrt((letX_[1] - letX_[0]) * (letX_[1] - letX_[0]) + (letY_[1] - letY_[0]) * (letY_[1] - letY_[0])) * 0.8f;
    machineOk_ = true;
}

Monitor::Rect Monitor::keyRect(int k) const {
    if (keyBox_[k].w > 0.f) return keyBox_[k];
    return {keyX_[k] - keyR_, keyY_[k] - keyR_, keyR_ * 2, keyR_ * 2};
}

int Monitor::keyAt(int x, int y) const {
    if (!machineOk_) return -1;
    // inside a key's projected collider (the smallest, where neighbours' bounds overlap)
    int in = -1;
    float ia = 1e9f;
    for (int k = 0; k < 28; k++) {
        const Rect& r = keyBox_[k];
        if (r.w > 0.f && r.hit(x, y) && r.w * r.h < ia) { ia = r.w * r.h; in = k; }
    }
    if (in >= 0) return in;
    int best = -1;
    float bd = keyR_ * keyR_ * 1.4f;
    for (int k = 0; k < 28; k++) {
        float d = (x - keyX_[k]) * (x - keyX_[k]) + (y - keyY_[k]) * (y - keyY_[k]);
        if (d < bd) { bd = d; best = k; }
    }
    return best;
}

void Monitor::drawWaiver(const Flow& flow) {
    Prompt p = flow.prompt();
    float f = waiverFade_;
    // the machine, rendered live from above its face (it moves while it is brought up)
    if (flow.signatureScreenOn() && machineShown_) {
        {
            C2D_Image img{&tex_, &sub_};
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, rgba(0, 0, 0, 255), 1.f - f);
            C2D_DrawImageAt(img, 0, 0, 0.1f, &tint, 320.f / 512.f, 240.f / 256.f);
            C2D_DrawRectSolid(0, 0, 0.11f, 1, 1, 0);   // back to plain colour mode before the glyphs
        }
    }
    if (!machineOk_) return;
    // the machine's screen: the typed letters in green, the entry marker blinking (0.3 s)
    const char* L = flow.signatureLetters();
    int marker = flow.signatureMarker();
    bool blinkOn = std::fmod(t_, 0.6f) < 0.3f;
    float scale = receipt_ ? letPx_ / C2D_FontGetInfo(receipt_)->lineFeed * 1.3f : 1.f;
    for (int i = 0; i < 6; i++) {
        char s[2] = {L[i] ? (char)(L[i] - 'a' + 'A') : 0, 0};
        if (!L[i] && i == marker && blinkOn && p == Prompt::Signature) s[0] = '_';
        if (!s[0]) continue;
        C2D_Text t;
        C2D_TextFontParse(&t, receipt_, buf_, s);
        C2D_TextOptimize(&t);
        C2D_DrawText(&t, C2D_WithColor | C2D_AlignCenter, letX_[i], letY_[i] - letPx_ * 0.55f, 0.6f, scale, scale, withAlpha(kLcd, f));
    }
    // the key under the stylus lights up
    for (int k = 0; k < 28; k++)
        if (keyFlash_[k] > 0.f) drawFrame(keyRect(k), withAlpha(kLcd, keyFlash_[k] * f), 0.f);
}

// ------------------------------------------------------------------------------- the title
Monitor::Rect Monitor::menuRect(int i, int n) const {
    const float h = 34.f, y0 = 120.f - n * h * 0.5f;
    return {45.f, y0 + i * h, 230.f, h - 4.f};
}

void Monitor::drawOptImage(int i, float x, float y, float w, float h, float alpha) {
    if (!optSheet_[i]) return;
    C2D_Image img = C2D_SpriteSheetGetImage(optSheet_[i], 0);
    C2D_ImageTint tint;
    C2D_PlainImageTint(&tint, rgba(255, 255, 255, (int)(alpha * 255)), 0.f);
    C2D_AlphaImageTint(&tint, alpha);
    C2D_DrawImageAt(img, x, y, 0.3f, &tint, w / img.subtex->width, h / img.subtex->height);
}


Monitor::HeavenAction Monitor::heaven(HeavenMenu& m, u32 down, float dt, const char* devLine) {
    t_ += dt;
    HeavenAction act = HeavenAction::None;
    m.doorFade += ((m.stage == 1 ? 1.f : 0.f) - m.doorFade) * std::min(1.f, dt * (m.stage == 1 ? 3.f : 8.f));
    const Rect door{kDoorX, kDoorY, kDoorW, kDoorH};
    auto optRect = [](int i) { return Rect{90.f, 84.f + i * 42.f, 140.f, 38.f}; };   // RETRY over EXIT, close as text_retry / text_exit
    bool touching = (br::at::held() & KEY_TOUCH) != 0;
    touchPosition tp;
    br::at::touchRead(&tp);
    if (touching) { lastX_ = tp.px; lastY_ = tp.py; }
    if (m.stage == 1) {
        // HeavenManager.Fly: the door, by A or by the stylus
        bool hitDoor = !touching && wasTouching_ && door.hit(lastX_, lastY_);
        if ((down & KEY_A) || hitDoor) act = HeavenAction::Door;
    } else if (m.stage == 3) {
        if (touching && !wasTouching_) {
            heavenPress_ = -1;
            for (int i = 0; i < 2; i++)
                if (optRect(i).hit(lastX_, lastY_)) { heavenPress_ = i; if (m.cursor != i) act = HeavenAction::Move; m.cursor = i; }
        }
        bool tapped = !touching && wasTouching_ && heavenPress_ >= 0 && optRect(heavenPress_).hit(lastX_, lastY_);
        if (down & (KEY_DUP | KEY_DDOWN)) { m.cursor ^= 1; act = HeavenAction::Move; }
        if ((down & KEY_A) || tapped) act = m.cursor == 0 ? HeavenAction::Retry : HeavenAction::Exit;
    }
    wasTouching_ = touching;

    C2D_TextBufClear(buf_);
    float w = std::clamp(m.white, 0.f, 1.f);
    u8 g = (u8)std::lround(255.f * w);
    C2D_TargetClear(gfx::bottomTarget(), rgba(g, g, g));
    C2D_SceneBegin(gfx::bottomTarget());
    if (m.doorFade > 0.01f) {
        float a = (0.55f + 0.25f * std::sin(t_ * 3.f)) * m.doorFade;
        drawFrame(door, withAlpha(kMint, a), t_);
        drawText(steel_ ? steel_ : dot_, "DOOR", 160, 106, 0.7f, withAlpha(kMint, m.doorFade), 1);
    }
    if (m.text > 0.01f) {
        // the death ui's labels: black, OLDSSCH_, the cursor's "<          >" around the chosen one
        if (!hvTried_) {
            hvTried_ = true;
            const char* names[4] = {"hv_retry", "hv_exit", "hv_lt", "hv_gt"};
            for (int k = 0; k < 4; k++) {
                char p[40];
                std::snprintf(p, sizeof p, "romfs:/ui/%s.t3x", names[k]);
                hvSheet_[k] = C2D_SpriteSheetLoad(p);
            }
        }
        u32 c = rgba(0, 0, 0, (u8)std::lround(255.f * m.text));
        auto word = [&](int k, float cx, float top, float h) {
            if (!hvSheet_[k]) return;
            C2D_Image img = C2D_SpriteSheetGetImage(hvSheet_[k], 0);
            float sc = h / img.subtex->height;
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, c, 1.f);
            C2D_DrawImageAt(img, cx - img.subtex->width * sc * 0.5f, top, 0.6f, &tint, sc, sc);
        };
        for (int i = 0; i < 2; i++) {
            Rect r = optRect(i);
            float cx = r.x + r.w * 0.5f;
            word(i, cx, r.y + 6, 28.f);
            if (m.cursor == i && m.stage == 3)   // brackets around the chosen one, like the rest of the UI
                drawFrame(r, rgba(0, 0, 0, (u8)std::lround(255.f * m.text * (0.75f + 0.25f * std::sin(t_ * 3.f)))), t_);
        }
    }
    if (devLine && *devLine) drawText(dot_, devLine, 4, 228, 0.32f, rgba(196, 160, 92, 200), 0);
    return act;
}

Monitor::TitleAction Monitor::title(TitleMenu& m, const std::vector<std::string>& credits, u32 down, float dt, const char* devLine,
                                    Scene* bg, const gfx::CameraView* bgCam, float bgBlack) {
    t_ += dt;
    if (!optTried_) {
        optTried_ = true;
        const char* names[5] = {"opt_deck", "opt_mon0", "opt_mon1", "opt_bracket", "opt_bracket2"};
        for (int k = 0; k < 5; k++) {
            char p[48];
            std::snprintf(p, sizeof p, "romfs:/ui/%s.t3x", names[k]);
            optSheet_[k] = C2D_SpriteSheetLoad(p);
        }
    }
    gfx::Settings& gs = gfx::settings();
    TitleAction act = TitleAction::None;
    // the buttons of each screen (the original's labels; GRAPHICS is ours)
    static const char* kMain[] = {"START", "MULTIPLAYER", "OPTIONS", "CREDITS", "EXIT"};
    static const char* kSub[] = {"AUDIO/VIDEO", "GRAPHICS", "RESET PROGRESS", "RETURN"};
    static const char* kCred[] = {"RETURN"};
    static const char* kGfx[] = {"ANTI-ALIASING", "SHADOWS", "3D DEPTH", "SPLIT TABLE", "RETURN"};
    const int counts[5] = {5, 4, 1, 3, 5};
    int n = counts[m.screen];
    // the audio / video page (menu.tscn options_audio video, fitted to 320 x 240): the deck at the top with its
    // + and - keys, RETURN below it (the original's two monitors, our graphics presets, are gone: GRAPHICS has
    // each setting)
    const float dk = 256.f / 393.f, dx = 32.f, dy = 4.f;   // the deck image's scale and place
    auto rectOf = [&](int i) -> Rect {
        switch (m.screen) {
        case 2: return {110.f, 192.f, 100.f, 30.f};
        case 3:
            if (i == 0) return {dx + 322 * dk, dy + 47 * dk, 60 * dk, 40 * dk};    // +
            if (i == 1) return {dx + 322 * dk, dy + 95 * dk, 60 * dk, 38 * dk};    // -
            return {120.f, 150.f, 80.f, 18.f};
        case 4: return i < 4 ? Rect{20.f, 28.f + i * 36.f, 280.f, 32.f} : Rect{110.f, 200.f, 100.f, 30.f};
        default: return menuRect(i, n);
        }
    };
    if (m.cursor >= n) m.cursor = 0;

    // a graphics setting stepped by d (A / right +1, left -1)
    auto stepGfx = [&](int i, int d) {
        if (i == 0) gs.antialias = !gs.antialias;
        else if (i == 1) {
            int sh = !gs.shadows ? 0 : gs.shadowSoftness > 0.f ? 2 : 1;
            sh = (sh + d + 3) % 3;
            gs.shadows = sh != 0;
            gs.shadowSoftness = sh == 2 ? 1.f : 0.f;
        } else if (i == 2) {
            static const float depths[3] = {0.35f, 0.6f, 0.9f};
            int k = gs.stereoDepth < 0.45f ? 0 : gs.stereoDepth < 0.75f ? 1 : 2;
            gs.stereoDepth = depths[(k + d + 3) % 3];
        } else if (i == 3) gs.dealerView = !gs.dealerView;
        act = TitleAction::Settings;
    };
    auto press = [&](int i) {
        act = TitleAction::Press;
        switch (m.screen) {
        case 0:
            if (i == 0) act = TitleAction::Start;
            else if (i == 1) act = TitleAction::Table;
            else if (i == 2) { m.screen = 1; m.cursor = 0; }
            else if (i == 3) { m.screen = 2; m.cursor = 0; }
            else act = TitleAction::Exit;
            break;
        case 1:
            if (i == 0) { m.screen = 3; m.cursor = 0; }
            else if (i == 1) { m.screen = 4; m.cursor = 0; }
            else if (i == 2) {
                // RESET PROGRESS: a second press confirms
                if (resetArmed_) { resetArmed_ = false; resetDone_ = 2.f; act = TitleAction::ResetProgress; }
                else resetArmed_ = true;
            } else { m.screen = 0; m.cursor = 2; }
            break;
        case 3:
            // OptionsManager.Adjust: 5% a press, clamped
            if (i == 0) { m.volume = std::min(1.f, m.volume + 0.05f); act = TitleAction::Volume; }
            else if (i == 1) { m.volume = std::max(0.f, m.volume - 0.05f); act = TitleAction::Volume; }
            else { m.screen = 1; m.cursor = 0; }
            break;
        case 4:
            if (i < 4) stepGfx(i, 1);
            else { m.screen = 1; m.cursor = 1; }
            break;
        default: m.screen = 0; m.cursor = 3; break;
        }
    };
    if (m.enabled) {
        // stylus: press highlights, release on the same button activates
        bool touching = (br::at::held() & KEY_TOUCH) != 0;
        touchPosition tp;
        br::at::touchRead(&tp);
        if (touching) { lastX_ = tp.px; lastY_ = tp.py; }
        if (touching && !wasTouching_) {
            pressKey_ = -1;
            for (int i = 0; i < n; i++)
                if (rectOf(i).hit(lastX_, lastY_)) { pressKey_ = i; if (m.cursor != i) act = TitleAction::Move; m.cursor = i; }
        }
        if (!touching && wasTouching_ && pressKey_ >= 0 && rectOf(pressKey_).hit(lastX_, lastY_)) press(pressKey_);
        wasTouching_ = touching;
        if (m.screen == 3 && (down & (KEY_DLEFT | KEY_DRIGHT))) {
            // left / right: between the monitors, or the volume down / up
            if (m.cursor <= 1) press((down & KEY_DRIGHT) ? 0 : 1);
        } else if (m.screen == 4 && (down & (KEY_DLEFT | KEY_DRIGHT)) && m.cursor < 4) {
            stepGfx(m.cursor, (down & KEY_DRIGHT) ? 1 : -1);
        }
        if (down & (KEY_DUP | KEY_DDOWN)) {
            m.cursor = (m.cursor + ((down & KEY_DDOWN) ? 1 : n - 1)) % n;
            act = TitleAction::Move;
        }
        if (down & KEY_A) press(m.cursor);
        else if ((down & KEY_B) && m.screen != 0) {
            int back = m.screen == 3 || m.screen == 4 ? 1 : 0;
            m.cursor = m.screen == 3 ? 0 : m.screen == 4 ? 1 : m.screen == 1 ? 2 : 3;
            m.screen = back;
            act = TitleAction::Press;
        }
    }
    n = counts[m.screen];
    if (m.screen != 1 || m.cursor != 2) resetArmed_ = false;   // moving off RESET PROGRESS cancels it
    if (resetDone_ > 0.f) resetDone_ -= dt;

    (void)bgCam;
    // the credits' clock (from when the screen opened) and their backdrop: to black over 1.7 s, back at the end
    static int credLast = -1;
    static float credStart = 0.f;
    if (m.screen == 2 && credLast != 2) credStart = t_;
    credLast = m.screen;
    if (m.screen == 2 && !m.credLoop && t_ - credStart >= m.credLen) { m.screen = 0; m.cursor = 3; credLast = 0; }
    const float credT = std::fmod(t_ - credStart, m.credLen);
    const float credBackdrop = credT < 1.7f ? credT / 1.7f : credT < m.credClear ? 1.f : 1.f - (credT - m.credClear) / (m.credLen - m.credClear);
    bool bgOk = bg && titleBg_ && bgBlack < 0.999f;
    C2D_TextBufClear(buf_);
    C2D_TargetClear(gfx::bottomTarget(), rgba(0, 0, 0));
    C2D_SceneBegin(gfx::bottomTarget());
    if (bgOk) {
        // the shells pour down past the top screen; dimmed behind the buttons on the menu screens
        C2D_Image img{&tex_, &sub_};
        C2D_ImageTint tint;
        float dim = std::max(bgBlack, m.screen == 0 ? 0.35f : m.screen >= 3 ? 0.8f : 0.7f);
        if (m.screen == 2) dim = std::max(dim, credBackdrop);
        C2D_PlainImageTint(&tint, rgba(0, 0, 0, 255), dim);
        C2D_DrawImageAt(img, 0, 0, 0.1f, &tint, 320.f / 512.f, 240.f / 256.f);
        C2D_DrawRectSolid(0, 0, 0.11f, 1, 1, 0);   // back to plain colour mode before the glyphs
    }
    float f = m.fade;
    const u32 white = rgba(255, 255, 255);
    // the original's selection brackets (bracket selection menu_*), fitted around a button
    auto bracket = [&](const Rect& r, int img) {
        float o = 1.5f * std::sin(t_ * 6.f);
        if (optSheet_[img]) drawOptImage(img, r.x - 4 - o, r.y - 4 - o, r.w + 8 + 2 * o, r.h + 8 + 2 * o, f * 0.95f);
        else drawFrame(r, withAlpha(white, f * 0.9f), t_);
    };
    if (f > 0.f) {
        if (m.screen == 2) {
            // "show credits": the list rises from below the screen to past its top over the
            // animation's length (the original's 580 -> -1378 on its 540-line screen)
            float content = 0.f;
            for (const auto& line : credits) content += line.empty() ? 6.f : 13.f;
            float y = 248.f + (-content - 248.f) * (credT / m.credLen);
            for (const auto& line : credits) {
                float h = line.empty() ? 6.f : 13.f;
                if (y > -h && y < 240.f && !line.empty()) {
                    C2D_Text ct;   // plain (no halo): the credits are many glyphs
                    C2D_TextFontParse(&ct, receipt_, buf_, line.c_str());
                    C2D_TextOptimize(&ct);
                    float w = 0.f;
                    C2D_TextGetDimensions(&ct, 0.5f, 0.5f, &w, nullptr);
                    float k = w > 304.f ? 304.f / w : 1.f;   // a long line shrunk to the screen's width
                    C2D_DrawText(&ct, C2D_WithColor | C2D_AlignCenter, 160, y + (1.f - k) * 6.f, 0.6f, 0.5f * k, 0.5f * k,
                                 withAlpha(rgba(220, 220, 220), f));
                }
                y += h;
            }
        }
        if (m.screen == 3) {
            // the deck, its readout in the dot-matrix green (ui_master volume text)
            drawOptImage(0, dx, dy, 393 * dk, 190 * dk, f);
            char v[16];
            std::snprintf(v, sizeof v, "%d%%", (int)std::lround(m.volume * 100));
            drawText(dot_, v, dx + 184 * dk, dy + 98 * dk, 0.62f, withAlpha(rgba(198, 223, 97), f), 1);
            Rect rr = rectOf(2);
            drawText(receipt_, "RETURN", rr.x + rr.w * 0.5f, rr.y, 0.7f, withAlpha(white, f * (m.cursor == 2 ? 1.f : 0.55f)), 1);
            if (m.enabled) bracket(rectOf(m.cursor), 3);
        } else if (m.screen == 4) {
            drawText(receipt_, "GRAPHICS", 160, 6, 0.8f, withAlpha(white, f), 1);
            const char* vals[4];
            static const char* kSh[3] = {"OFF", "HARD", "SOFT"};
            static const char* kDepth[3] = {"LOW", "MEDIUM", "HIGH"};
            vals[0] = gs.antialias ? "ON" : "OFF";
            vals[1] = kSh[!gs.shadows ? 0 : gs.shadowSoftness > 0.f ? 2 : 1];
            vals[2] = kDepth[gs.stereoDepth < 0.45f ? 0 : gs.stereoDepth < 0.75f ? 1 : 2];
            vals[3] = gs.dealerView ? "ON" : "OFF";
            for (int i = 0; i < 5; i++) {
                Rect r = rectOf(i);
                bool on = m.enabled && m.cursor == i;
                float a = f * (on ? 1.f : 0.55f);
                if (i < 4) {
                    bool longLabel = std::strlen(kGfx[i]) > 14;
                    drawText(receipt_, kGfx[i], r.x + 8, r.y + (longLabel ? 9 : 6), longLabel ? 0.56f : 0.8f, withAlpha(white, a), 0);
                    char val[24];
                    std::snprintf(val, sizeof val, on ? "< %s >" : "%s", vals[i]);
                    drawText(dot_, val, r.x + r.w - 8, r.y + 8, 0.6f, withAlpha(rgba(198, 223, 97), a), 2);
                } else {
                    drawText(receipt_, kGfx[i], r.x + r.w * 0.5f, r.y + 4, 0.95f, withAlpha(white, a), 1);
                }
                if (on) bracket(r, 4);
            }
            if (m.cursor < 4) {
                static const char* kHelp[4] = {"SMOOTHER EDGES. COSTS THE MOST. OFF IN 3D.", "SOFT EDGES COST MORE THAN HARD.",
                                               "STRENGTH OF THE 3D SLIDER.", "EXPERIMENTAL: DEALER ABOVE, YOU BELOW."};
                drawText(receipt_, kHelp[m.cursor], 160, 176, 0.5f, withAlpha(rgba(200, 200, 200), f), 1);
            }
        } else {
            const char* const* items = m.screen == 0 ? kMain : m.screen == 1 ? kSub : kCred;
            for (int i = 0; i < n; i++) {
                Rect r = rectOf(i);
                bool on = m.enabled && m.cursor == i;
                const char* label = items[i];
                if (m.screen == 1 && i == 2) label = resetArmed_ ? "ARE YOU SURE?" : resetDone_ > 0.f ? "PROGRESS RESET" : label;
                drawText(receipt_, label, r.x + r.w * 0.5f, r.y + (std::strlen(label) > 12 ? 7 : 4), std::strlen(label) > 12 ? 0.72f : 0.95f, withAlpha(white, f * (on ? 1.f : 0.55f)), 1);
                if (on) {
                    // the frame around the label itself, 28 px clear each side (a fixed inset left a short
                    // button's frame narrower than its word)
                    C2D_Text lt;
                    C2D_TextFontParse(&lt, receipt_, buf_, label);
                    float lw = 0.f, sc = std::strlen(label) > 12 ? 0.72f : 0.95f;
                    C2D_TextGetDimensions(&lt, sc, sc, &lw, nullptr);
                    float fw = std::min(r.w + 24.f, std::max(r.w - 60.f, lw + 56.f));
                    drawFrame({r.x + (r.w - fw) * 0.5f, r.y - 2, fw, r.h + 2}, withAlpha(white, f * 0.9f), t_);
                }
            }
        }
    }
    if (devLine && *devLine) drawText(dot_, devLine, 4, 228, 0.32f, rgba(196, 160, 92, 200), 0);
    return act;
}

}  // namespace br::ui

namespace br::ui {
using namespace br::game;

// 3D renders for the bottom screen, done before the top screen's pass: a 3D pass between citro2d draws
// leaves its texture state stale (glyphs then sample a scene texture).
void Monitor::prerender(const Flow& flow) {
    machineShown_ = false;
    donShown_ = false;
    crtShown_ = false;
    if (!texOk_) return;
    if (flow.prompt() == Prompt::DoubleOrNothing || flow.donTextOn()) {
        frameDouble(flow);
        if (!donOk_) return;
        // re-render only when the machine moved (its rise, a key going down)
        uint32_t h = 2166136261u;
        for (int k = 0; k < 2; k++) {
            int n = flow.donKeyNode(k);
            if (n < 0) continue;
            const uint8_t* b = (const uint8_t*)&flow.tableScene()->node(n).world;
            for (size_t i = 0; i < sizeof(Mat34); i++) { h ^= b[i]; h *= 16777619u; }
        }
        if (h == donSig_ && texView_ == -2) { donShown_ = true; return; }
        if (gfx::renderView(*const_cast<Scene*>(flow.tableScene()), double_.cam, &tex_, kAspect, flow.donMachineNode())) {
            donShown_ = true;
            donSig_ = h;
            texView_ = -2;
            machineSig_ = 0;
        }
        return;
    }
    donSig_ = 0;
    if (flow.prompt() == Prompt::Crt) {
        frameCrt(flow);
        if (!crtOk_) return;
        // re-render only when a key moved or the screen changed (its texts come and go during the boot)
        uint32_t h = 2166136261u;
        for (int k = 0; k < 4; k++) {
            int n = flow.crtKeyNode(k);
            if (n < 0) continue;
            const uint8_t* b = (const uint8_t*)&flow.tableScene()->node(n).world;
            for (size_t i = 0; i < sizeof(Mat34); i++) { h ^= b[i]; h *= 16777619u; }
        }
        for (const auto& l : flow.crtLabels()) for (char c : l.text) { h ^= (uint8_t)c; h *= 16777619u; }
        if (h == crtSig_ && texView_ == -3) { crtShown_ = true; return; }
        if (gfx::renderView(*const_cast<Scene*>(flow.tableScene()), crt_.cam, &tex_, kAspect, flow.crtNode())) {
            crtShown_ = true;
            crtSig_ = h;
            texView_ = -3;
            machineSig_ = 0;
            donSig_ = 0;
        }
        return;
    }
    crtSig_ = 0;
    if (flow.signatureScreenOn() && (machineReady_ || flow.prompt() == Prompt::Signature)) {
        frameMachine(flow);
        if (!machineOk_) return;
        // a second full 3D pass every frame halved the frame rate: render only when the machine changed
        uint32_t sig = machineSignature(flow);
        if (sig == machineSig_ && texView_ == -1) { machineShown_ = true; return; }
        if (gfx::renderView(*const_cast<Scene*>(flow.tableScene()), machine_.cam, &tex_, kAspect, flow.signatureMachineNode())) {
            machineShown_ = true;
            machineSig_ = sig;
            texView_ = -1;   // the table views re-render after this
        }
        return;
    }
    int want = activeView(flow);
    int sv = (want >= 0 && fade_ < 0.05f) ? want : shownView_;
    View& v = view_[sv];
    if (fade_ > 0.01f || want >= 0) {
        unsigned sig = signature(flow, sv);
        // while things move (the gun in a shot) the signature changes every frame: re-render at most ~15 times
        // a second, not every frame (a second full scene render per frame halves the frame rate on hardware)
        static u64 lastRender = 0;
        u64 now = svcGetSystemTick();
        bool due = texView_ != sv || !v.sig || (now - lastRender) >= (u64)(SYSCLOCK_ARM11 / 15);
        if (v.valid && (sig != v.sig || !v.sig || texView_ != sv) && due) {
            lastRender = now;
            if (gfx::renderView(*flow.tableScene(), v.cam, &tex_, kAspect)) {
                v.sig = sig ? sig : 1;
                texView_ = sv;
                if (sv == 0) measureGun(flow);
            }
        }
    }
}

void Monitor::prerenderTitle(Scene& bg, const gfx::CameraView& cam, float black) {
    titleBg_ = texOk_ && black < 0.999f && gfx::renderView(bg, cam, &tex_, kAspect);
    if (titleBg_) { texView_ = -1; machineSig_ = 0; }
}

// FNV-1a over a subtree: transforms, visibility, material swaps.
static void hashSubtree(const Scene* sc, int root, uint32_t& h) {
    auto mix = [&](const void* p, size_t n) {
        const uint8_t* b = (const uint8_t*)p;
        for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    };
    if (!sc || root < 0) return;
    std::vector<char> in(sc->nodeCount(), 0);
    in[root] = 1;
    for (int k = root; k < sc->nodeCount(); k++) {
        const Node& n = sc->node(k);
        if (k != root && (n.parent < 0 || !in[n.parent])) continue;
        in[k] = 1;
        mix(&n.world, sizeof n.world);
        mix(&n.visibleInTree, sizeof n.visibleInTree);
        mix(&n.matOverride, sizeof n.matOverride);
        if (!n.surfOverride.empty()) mix(n.surfOverride.data(), n.surfOverride.size() * sizeof(int));
    }
}

// The machine's subtree (keys, form, LEDs) and the framing.
uint32_t Monitor::machineSignature(const Flow& flow) const {
    uint32_t h = 2166136261u;
    const uint8_t* b = (const uint8_t*)&machine_.cam.world;
    for (size_t i = 0; i < sizeof machine_.cam.world; i++) { h ^= b[i]; h *= 16777619u; }
    hashSubtree(flow.tableScene(), flow.signatureMachineNode(), h);
    return h | 1u;
}

}  // namespace br::ui

namespace br::ui {
Monitor::Rect Monitor::choiceRect(const game::Flow& flow, int k) const {
    return flow.prompt() == game::Prompt::Door ? tripleRect(k) : pairRect(k);
}
}  // namespace br::ui
