#include "ui/table_pad.h"

#include <citro3d.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "platform/autotest.h"

namespace br::ui {
using namespace br::game;

static constexpr u32 rgba(int r, int g, int b, int a = 255) { return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24); }
static const u32 kMint = rgba(230, 255, 218), kGreen = rgba(120, 255, 90), kRed = rgba(255, 70, 50);
static u32 faded(u32 c, float a) { return (c & 0x00FFFFFF) | ((u32)(std::clamp(a, 0.f, 1.f) * 255) << 24); }
static constexpr float kAspect = 320.f / 240.f, kUseHold = .6f;

bool TablePad::init() {
    dot_ = C2D_FontLoad("romfs:/fonts/dot.bcfnt");
    steel_ = C2D_FontLoad("romfs:/fonts/steelfish.bcfnt");
    buf_ = C2D_TextBufNew(2048);
    bolt_ = C2D_SpriteSheetLoad("romfs:/ui/charge.t3x");
    face_ = C2D_SpriteSheetLoad("romfs:/table/ui/player.t3x");
    texOk_ = C3D_TexInitVRAM(&tex_, 512, 256, GPU_RGBA8) || C3D_TexInit(&tex_, 512, 256, GPU_RGBA8);
    if (texOk_) C3D_TexSetFilter(&tex_, GPU_LINEAR, GPU_LINEAR);
    return dot_ && steel_ && buf_ && texOk_;
}
void TablePad::exit() {
    if (dot_) C2D_FontFree(dot_);
    if (steel_) C2D_FontFree(steel_);
    if (buf_) C2D_TextBufDelete(buf_);
    if (bolt_) C2D_SpriteSheetFree(bolt_);
    if (face_) C2D_SpriteSheetFree(face_);
    bolt_ = face_ = nullptr;
    if (texOk_) C3D_TexDelete(&tex_);
    dot_ = steel_ = nullptr;
    buf_ = nullptr;
    texOk_ = false;
}

// ---------------------------------------------------------------------------------------------------- the views
// Straight down, the middle of the table up on the screen: from `back` behind the table's middle to `front` beyond it.
void TablePad::frame(View& v, const TableFlow& flow, float back, float front, float side) {
    const Mat34 seat = flow.seatWorld(flow.me());
    const Vec3 dir = normalize(seat.basis({-1, 0, 0})), up{0, 1, 0}, right = cross(dir, up);   // a player sits at +x
    const float halfV = std::max((front - back) * .5f, side / kAspect);
    const float ground = flow.slotWorld(flow.me(), 0).y, h = halfV / std::tan(deg2rad(38.f) * .5f);
    const Vec3 at = seat.origin() + dir * ((back + front) * .5f);
    v.cam.fovDeg = 38.f;
    v.cam.znear = std::max(1.f, h - 6.f);    // under the lamps
    v.cam.zfar = h + 8.f;
    v.cam.cullMask = flow.camera().cullMask;
    for (int r = 0; r < 3; r++) {
        v.cam.world.m[r][0] = right[r];
        v.cam.world.m[r][1] = dir[r];
        v.cam.world.m[r][2] = up[r];
        v.cam.world.m[r][3] = r == 1 ? ground + h : at[r];
    }
    v.sig = 0;
}
bool TablePad::project(const View& v, const Vec3& p, float& x, float& y) const {
    const Vec3 q = inverse(v.cam.world).xform(p);
    if (q.z > -.01f) return false;
    const float tanY = std::tan(deg2rad(v.cam.fovDeg) * .5f), tanX = tanY * kAspect;
    x = 160.f + q.x / -q.z / tanX * 160.f;
    y = 120.f - q.y / -q.z / tanY * 120.f;
    return true;
}
// A slot's square: 2.3 of the table's units, the distance between two neighbours.
TablePad::Rect TablePad::slotRect(const View& v, const TableFlow& flow, int seat, int slot) const {
    const Vec3 p = flow.slotWorld(seat, slot), q = p + v.cam.world.col(0) * 1.1f;
    float x = -99, y = -99, x2 = 0, y2 = 0;
    if (!project(v, p, x, y) || !project(v, q, x2, y2)) return {};
    const float half = std::fabs(x2 - x);
    return {x - half, y - half, half * 2, half * 2};
}
void TablePad::build(const TableFlow& flow) {
    frame(view_[0], flow, -10.6f, .7f, 6.7f);     // your eight places, the shotgun along the top edge
    frame(view_[1], flow, -6.9f, 10.4f, 10.4f);   // everybody else's
    for (int k = 0; k < 2; k++) for (int s = 0; s < kSeats; s++) for (int i = 0; i < kGridSlots; i++) slot_[k][s][i] = slotRect(view_[k], flow, s, i);
    // the shotgun turns with the centrepiece: on your turn its stock is towards you
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const Vec3 mid = flow.seatWorld(flow.me()).origin() + Vec3{0, .75f, 0}, side = view_[0].cam.world.col(0), dir = view_[0].cam.world.col(1);
    project(view_[0], mid - side * 1.1f, x0, y0);
    project(view_[0], mid + side * 1.1f - dir * 5.4f, x1, y1);
    gun_ = {x0, 6.f, x1 - x0, y1 - 6.f};
}

// What can be pointed at now.
std::vector<TablePad::Target> TablePad::targets(const TableFlow& flow) const {
    std::vector<Target> out;
    const int me = flow.me();
    switch (last_) {
    case Prompt::Turn:
        for (int i = 0; i < kGridSlots; i++) if (flow.itemAt(me, i) != Item::None) out.push_back({i, slot_[0][me][i], flow.canTake(me, i)});
        out.push_back({TableFlow::kGun, gun_, true});
        break;
    case Prompt::Place:
        for (int i = 0; i < kGridSlots; i++) if (flow.itemAt(me, i) == Item::None) out.push_back({i, slot_[0][me][i], true});
        break;
    case Prompt::Steal:
        for (int s = 0; s < kSeats; s++) if (s != me) for (int i = 0; i < kGridSlots; i++)
            if (flow.itemAt(s, i) != Item::None) out.push_back({s * 8 + i, slot_[1][s][i], flow.canTake(s, i)});
        break;
    case Prompt::Intake: out.push_back({0, {0, 0, 320, 240}, true}); break;   // the briefcase: a touch anywhere, or A
    case Prompt::Aim: case Prompt::Jammer: {
        // where they sit: across, to the left and the right, yourself (or the jammer's key) nearest
        static const Rect at[4] = {{104, 164, 112, 62}, {8, 84, 112, 62}, {104, 10, 112, 62}, {200, 84, 112, 62}};
        for (int d = 0; d < 4; d++) {
            const bool jam = last_ == Prompt::Jammer;
            const bool there = flow.shown().seat[seatAt(me, (Dir)d)].present;
            if (jam && d == 0) out.push_back({0, at[0], flow.jamChoice() > 0 && flow.canAim((Dir)flow.jamChoice())});
            else if (there) out.push_back({d, at[d], jam || flow.canAim((Dir)d)});   // the jammer says itself who cannot be jammed
        }
        break;
    }
    default: break;
    }
    return out;
}

// ------------------------------------------------------------------------------------------- the menu behind START
// The original's page, divided: the portraits above; below, whoever can be sent away and the buttons, where they are
// there.
static constexpr float kBarX = 100.f, kBarW = 150.f;   // the volume's ten steps
static constexpr float kMenuRow = 30.f;
TablePad::Rect TablePad::menuRect(const PlayerMenu& menu, int id) {
    using M = PlayerMenu;
    switch (id) {
    case M::Volume: return {10, 114, 294, 28};
    case M::Continue: return {10, 164, 186, 28};
    case M::Disconnect: return {10, 196, 186, 28};
    case M::Yes: return {10, 196, 86, 28};
    case M::No: return {110, 196, 86, 28};
    default: break;
    }
    int row = 0;
    for (int i = 0; i < id; i++) row += i != menu.me && menu.player[i].here;
    return {230, 10 + kMenuRow * row, 80, 28};
}
int TablePad::menuInput(PlayerMenu& menu, u32 down) {
    using M = PlayerMenu;
    menu.settle();
    const bool touch = (at::held() & KEY_TOUCH) != 0, pressed = touch && !touching_, released = !touch && touching_;
    touching_ = touch;
    if (touch) {
        touchPosition tp;
        at::touchRead(&tp);
        x_ = tp.px;
        y_ = tp.py;
    }
    cursor_ = press_ = -1;
    int under = -1;
    for (int id : menu.buttons()) if ((touch || released) && menuRect(menu, id).hit(x_, y_)) under = id;
    if (pressed) menuPress_ = under;
    if (touch && under >= 0 && under == menuPress_) menu.cursor = under;
    if (touch && menuPress_ == M::Volume) menu.setVolume((x_ - kBarX) / kBarW + .05f);   // the bar follows the stylus
    if (released) { const int was = std::exchange(menuPress_, -1); if (was >= 0 && was == under) return was; }
    const bool sure = menu.page != M::Page::Main;
    const int side = (down & KEY_DRIGHT ? 1 : 0) - (down & KEY_DLEFT ? 1 : 0);
    if (menu.cursor == M::Volume && side) menu.setVolume(menu.volume + side * .1f);
    const int by = (down & KEY_DDOWN ? 1 : 0) - (down & KEY_DUP ? 1 : 0) + (sure ? side : 0);
    if (by) menu.move(by);
    if (down & KEY_B) menu.back();
    return down & KEY_A ? menu.cursor : -1;
}
// The original's white dot letters, `h` pixels a line. Returns the width.
float TablePad::line(const char* s, float x, float y, float h, float alpha, int align, float sx, float sy) {
    C2D_Text t;
    const float k = h / C2D_FontGetInfo(dot_)->lineFeed, wide = k * .72f;
    float w = 0.f;
    C2D_TextFontParse(&t, dot_, buf_, s);
    C2D_TextOptimize(&t);
    C2D_TextGetDimensions(&t, wide, k, &w, nullptr);
    C2D_DrawText(&t, C2D_WithColor, (x - (align == 2 ? w : align == 1 ? w * .5f : 0.f)) * sx, y * sy, .95f, wide * sx, k * sy, faded(rgba(255, 255, 255), alpha));
    return w;
}
void TablePad::drawMenu(const PlayerMenu& menu, const TableFlow& flow) {
    using M = PlayerMenu;
    C2D_DrawRectSolid(0, 0, .92f, 320, 240, rgba(0, 0, 0, 225));
    const bool asks = menu.page != M::Page::Main;
    int row = 0;
    for (int i = 0; i < 4; i++) {
        const M::Player& p = menu.player[i];
        if (!p.here || i == menu.me) continue;
        const float y = 10 + kMenuRow * row++, a = p.connected ? 1.f : .4f;
        const int hp = flow.shown().maxHp ? flow.shown().seat[p.seat].hp : 0;
        line(p.name.substr(0, 14).c_str(), 25, y + 3, 22, a);
        for (int k = 0; bolt_ && k < hp; k++) {   // what is left of them
            C2D_Image img = C2D_SpriteSheetGetImage(bolt_, 0);
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, faded(rgba(255, 255, 255), a), 1.f);
            C2D_DrawImageAt(img, 152.f + 12.f * k, y + 5, .95f, &tint, 10.f / img.subtex->width, 17.f / img.subtex->height);
            C2D_DrawRectSolid(0, 0, .93f, 1, 1, 0);   // back to plain colour mode before the glyphs
        }
    }
    if (asks) {
        const bool kick = menu.page == M::Page::SureKick;
        const std::string who = kick ? menu.player[menu.kicked].name.substr(0, 14) : "";
        line(kick ? ("ARE YOU SURE YOU WANT TO KICK " + who + "?").c_str() : "ARE YOU SURE YOU WANT TO DISCONNECT?", 25, 160, 17, 1.f);
        if (!kick && menu.me == 0) line("YOU ARE THE HOST: IT ENDS FOR EVERYBODY.", 25, 176, 17, .6f);
    }
    static const char* const kText[M::Count] = {"KICK", "KICK", "KICK", "KICK", "VOLUME", "CONTINUE", "DISCONNECT", "YES", "NO"};
    for (int id : menu.buttons()) {
        const Rect r = menuRect(menu, id);
        const bool on = id == menu.cursor;
        const float a = on ? .5f + .5f * std::fabs(std::sin(t_ * 4.f)) : 1.f;   // half transparent under the cursor, as the original's
        line(kText[id], r.x + 15, r.y + 3, 22, a);
        if (id == M::Volume)
            for (int i = 0; i < 10; i++)
                C2D_DrawRectSolid(kBarX + i * kBarW / 10, r.cy() - 8, .94f, kBarW / 10 - 4, 16, faded(rgba(255, 255, 255), i < (int)std::lround(menu.volume * 10) ? a : .2f));
        if (on) brackets(r, rgba(255, 255, 255), t_, .94f);
    }
}
void TablePad::menuTop(const PlayerMenu& menu, float sx, float sy) {
    float y = 38.f;
    for (int i = 0; i < 4; i++) {
        const PlayerMenu::Player& p = menu.player[i];
        if (!p.here) continue;
        const float a = p.connected ? 1.f : .45f;
        if (face_) {
            C2D_Image img = C2D_SpriteSheetGetImage(face_, 0);
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, C2D_Color32(0, 0, 0, 255), 1.f - a);
            C2D_DrawImageAt(img, 30 * sx, y * sy, .94f, &tint, 36.f * sx / img.subtex->width, 36.f * sy / img.subtex->height);
            C2D_DrawRectSolid(0, 0, .93f, 1, 1, 0);
        }
        line(p.name.substr(0, 18).c_str(), 72, y - 4, 25, a, 0, sx, sy);
        std::string role = i == 0 ? "HOST" : "GAMBLER";
        if (!p.connected) role += ", CONNECTION LOST";
        line(role.c_str(), 72, y + 19, 16, a, 0, sx, sy);
        y += 42.f;
    }
}

// ----------------------------------------------------------------------------------------------------- the choice
TableFlow::Input TablePad::input(const TableFlow& flow, u32 down, float dt) {
    TableFlow::Input in;
    prompt_ = flow.prompt();
    if (prompt_ != Prompt::None && prompt_ != last_) {
        // from one to the next: the taking and the placing share the briefcase's rhythm, the rest starts afresh
        last_ = prompt_;
        cursor_ = press_ = -1;
        held_ = 0.f;
        if (texView_ != (last_ == Prompt::Steal)) fade_ = 0.f;
    }
    const bool touch = (at::held() & KEY_TOUCH) != 0, pressed = touch && !touching_, released = !touch && touching_;
    touching_ = touch;
    if (touch) {
        touchPosition tp;
        at::touchRead(&tp);
        x_ = tp.px;
        y_ = tp.py;
    }
    if (prompt_ == Prompt::None) { press_ = -1; return in; }
    const std::vector<Target> all = targets(flow);
    auto find = [&](int value) -> const Target* {
        for (const Target& t : all) if (t.value == value) return &t;
        return nullptr;
    };
    if (cursor_ >= 0 && !find(cursor_)) cursor_ = -1;
    auto pick = [&](int value) {
        const Target* t = find(value);
        if (!t || !t->open) return;
        if (prompt_ == Prompt::Intake) in.take = true;
        else in.choose = value;
        press_ = -1;
        held_ = 0.f;
    };
    const bool reads = prompt_ == Prompt::Turn || prompt_ == Prompt::Steal;   // rest to read, keep to use
    // the D-pad: to the nearest one that way
    int dx = !!(down & KEY_DRIGHT) - !!(down & KEY_DLEFT), dy = !!(down & KEY_DDOWN) - !!(down & KEY_DUP);
    if ((dx || dy) && !all.empty()) {
        keys_ = true;
        const Target* from = find(cursor_);
        if (!from) cursor_ = all.front().value;
        else {
            float best = 1e9f;
            for (const Target& t : all) {
                const float ax = (t.r.cx() - from->r.cx()), ay = (t.r.cy() - from->r.cy());
                const float along = dx ? ax * dx : ay * dy, off = std::fabs(dx ? ay : ax);
                if (&t == from || along < 4.f) continue;
                if (along + off * 2.5f < best) { best = along + off * 2.5f; cursor_ = t.value; }
            }
        }
    }
    if ((down & KEY_A) && all.size() == 1) pick(all[0].value);
    else if (down & KEY_A) { if (cursor_ < 0) { cursor_ = all.empty() ? -1 : all.front().value; keys_ = true; } else pick(cursor_); }
    // the stylus
    int under = -1;
    if (touch || released) for (const Target& t : all) if (t.r.hit(x_, y_)) under = t.value;
    if (pressed) { press_ = under; held_ = 0.f; downX_ = x_; downY_ = y_; keys_ = false; }
    if (touch && fade_ > .5f) {
        if (reads && under != press_) { press_ = under; held_ = 0.f; }
        if (press_ >= 0) {
            cursor_ = press_;
            const Target* t = find(press_);
            if (t && t->open) held_ += dt;
            if (reads && held_ >= kUseHold) pick(press_);
        }
        if (prompt_ == Prompt::Turn && downY_ - y_ > 60 && std::abs(x_ - downX_) < 70) { pick(TableFlow::kGun); downY_ = -1000; }   // swept up
    }
    if (released) {
        if (!reads && press_ >= 0 && under == press_) pick(press_);
        press_ = -1;
        held_ = 0.f;
        if (reads && !keys_) cursor_ = -1;
    }
    in.hover = press_ >= 0 ? press_ : cursor_;
    return in;
}

// --------------------------------------------------------------------------------------------------- the 3D view
uint32_t TablePad::signature(const TableFlow& flow) const {
    uint32_t h = 2166136261u;
    auto mix = [&](const void* p, size_t n) { const uint8_t* b = (const uint8_t*)p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; } };
    for (const gfx::Prop& p : flow.props()) {
        bool seat = false;
        for (int s = 0; s < kSeats; s++) seat |= p.scene == &flow.seatScene(s);
        if (seat || !p.visible) continue;   // the others breathe all the time
        mix(&p.scene, sizeof p.scene);
        mix(&p.world, sizeof p.world);
    }
    return h ? h : 1;
}
void TablePad::prerender(TableFlow& flow) {
    if (prompt_ != Prompt::Turn && prompt_ != Prompt::Place && prompt_ != Prompt::Steal && prompt_ != Prompt::Intake) return;
    const int want = prompt_ == Prompt::Steal;
    View& v = view_[want];
    const uint32_t sig = signature(flow);
    const u64 now = svcGetSystemTick();
    // something moves: at most 15 times a second, a second view of the room is as dear as the first
    if (texView_ == want && (v.sig == sig || now - rendered_ < SYSCLOCK_ARM11 / 15)) return;
    rendered_ = now;
    if (gfx::renderView(flow.room(), v.cam, &tex_, kAspect)) { v.sig = sig; texView_ = want; }
}

// ---------------------------------------------------------------------------------------------------- the screen
void TablePad::text(C2D_Font f, const char* s, float x, float y, float scale, u32 color, int align) {
    if (!s || !*s) return;
    C2D_Text t;
    C2D_TextFontParse(&t, f, buf_, s);
    C2D_TextOptimize(&t);
    const u32 flags = C2D_WithColor | (align == 1 ? C2D_AlignCenter : align == 2 ? C2D_AlignRight : C2D_AlignLeft);
    const u32 shadow = rgba(0, 0, 0, (color >> 24) * 3 / 4);
    for (int k = 0; k < 4; k++) C2D_DrawText(&t, flags, x + (k == 0) - (k == 1), y + (k == 2) - (k == 3), .6f, scale, scale, shadow);
    C2D_DrawText(&t, flags, x, y, .61f, scale, scale, color);
}
void TablePad::brackets(const Rect& r, u32 c, float t, float z) {
    const float l = std::min(r.w, r.h) * .28f, o = 1.5f * std::sin(t * 6.f), k = 2.f;
    const float x0 = r.x - o, y0 = r.y - o, x1 = r.x + r.w + o, y1 = r.y + r.h + o;
    for (int i = 0; i < 4; i++) {
        const bool right = i & 1, low = i & 2;
        C2D_DrawRectSolid(right ? x1 - l : x0, low ? y1 - k : y0, z, l, k, c);
        C2D_DrawRectSolid(right ? x1 - k : x0, low ? y1 - l : y0, z, k, l, c);
    }
}

void TablePad::draw(const TableFlow& flow, const PlayerMenu& menu, int secondsLeft, float dt, const char* devLine) {
    t_ += dt;
    const bool on = prompt_ != Prompt::None;
    fade_ = on ? std::min(1.f, fade_ + dt / .3f) : std::max(0.f, fade_ - dt * 8.f);
    C2D_TextBufClear(buf_);
    C2D_TargetClear(gfx::bottomTarget(), rgba(0, 0, 0));
    C2D_SceneBegin(gfx::bottomTarget());
    if (fade_ > .01f) {
        const bool table = last_ == Prompt::Turn || last_ == Prompt::Place || last_ == Prompt::Steal || last_ == Prompt::Intake;
        if (table && texView_ == (last_ == Prompt::Steal)) {
            C2D_Image img{&tex_, &sub_};
            C2D_DrawImageAt(img, 0, 0, .1f, nullptr, 320.f / 512.f, 240.f / 256.f);
            C2D_DrawRectSolid(0, 0, .11f, 1, 1, 0);   // back to plain colour mode before the glyphs
        }
        const float pulse = .5f + .5f * std::sin(t_ * 5.f);
        for (const Target& t : targets(flow)) {
            const bool chosen = t.value == (press_ >= 0 ? press_ : cursor_);
            const Dir d = (Dir)t.value;
            const std::string who = last_ == Prompt::Aim || (last_ == Prompt::Jammer && t.value) ? flow.name(seatAt(flow.me(), d)) : "";
            switch (last_) {
            case Prompt::Turn: case Prompt::Steal: {
                const float a = !t.open ? (chosen ? .3f : 0.f) : chosen ? .95f : last_ == Prompt::Steal ? .3f + .3f * pulse : t.value == TableFlow::kGun ? .2f + .15f * pulse : 0.f;
                brackets(t.r, faded(t.open ? kMint : kRed, a), chosen ? t_ : 0.f);
                if (press_ == t.value && t.open) {
                    C2D_DrawRectSolid(t.r.x, t.r.y + t.r.h - 3, .57f, t.r.w, 3, rgba(0, 0, 0, 160));
                    C2D_DrawRectSolid(t.r.x, t.r.y + t.r.h - 3, .575f, t.r.w * std::min(1.f, held_ / kUseHold), 3, kMint);
                }
                break;
            }
            case Prompt::Place: brackets(t.r, faded(kMint, chosen ? .95f : .35f + .35f * pulse), chosen ? t_ : 0.f); break;
            case Prompt::Aim: {
                const float a = !t.open ? .2f : chosen ? 1.f : .75f;
                brackets(t.r, faded(kMint, a), chosen && t.open ? t_ : 0.f);
                text(steel_, d == Dir::Self ? "YOU" : who.substr(0, 14).c_str(), t.r.cx(), t.r.cy() - 13, .8f, faded(kMint, a), 1);
                break;
            }
            case Prompt::Jammer: {   // as the keys in your hand: green goes, red does not
                const bool sel = t.value && flow.jamChoice() == t.value;
                static const char* kKey[4] = {"CONFIRM", "LEFT", "FORWARD", "RIGHT"};
                const u32 c = t.value == 0 ? (t.open ? kGreen : kRed) : sel ? (flow.canAim(d) ? kGreen : kRed) : kMint;
                const float a = sel || chosen || (t.value == 0 && t.open) ? 1.f : .75f;
                brackets(t.r, faded(c, a), chosen ? t_ : 0.f);
                text(dot_, kKey[t.value], t.r.cx(), t.r.y + (t.value ? 10 : 20), .55f, faded(c, a), 1);
                if (t.value) text(steel_, who.substr(0, 14).c_str(), t.r.cx(), t.r.y + 28, .7f, faded(c, a), 1);
                break;
            }
            default: break;
            }
        }
        if (secondsLeft >= 0 && on) {   // the referee's clock
            char s[16];
            std::snprintf(s, sizeof s, "%d", secondsLeft);
            text(dot_, s, 312, 216, .7f, secondsLeft <= 5 ? kRed : kMint, 2);
        }
        const float k = fade_ * fade_ * (3.f - 2.f * fade_);
        if (k < .999f) C2D_DrawRectSolid(0, 0, .9f, 320, 240, rgba(0, 0, 0, (int)((1.f - k) * 255)));
    }
    if (menu.open) drawMenu(menu, flow);
    if (devLine && *devLine) text(dot_, devLine, 4, 228, .32f, rgba(196, 160, 92, 200), 0);
}

// Placed and sized as the single-player game's (Flow::itemTexts).
void TablePad::itemTexts(const TableFlow& flow, std::vector<gfx::Text2D>& out) const {
    if (prompt_ != Prompt::Turn && prompt_ != Prompt::Steal) return;
    const int v = press_ >= 0 ? press_ : cursor_;
    if (v < 0) return;
    std::string name, desc;
    if (prompt_ == Prompt::Turn && v == TableFlow::kGun) {
        name = flow.text()(flow.data().w("mp_pickup indicator shotgun.itemName"));
        desc = flow.text()(flow.data().w("mp_pickup indicator shotgun.itemDescription"));
    } else {
        const Item it = prompt_ == Prompt::Turn ? flow.itemAt(flow.me(), v) : flow.itemAt(v / 8, v % 8);
        name = flow.itemName(it);
        desc = flow.itemText(it);
    }
    auto add = [&](const std::string& s, float y, float px, float sh) {
        gfx::Text2D t;
        std::snprintf(t.s, sizeof t.s, "%s", s.c_str());
        t.x = 480.f;
        t.y = y;
        t.px = px;
        t.center = true;
        t.shadowX = -sh;
        t.shadowY = sh;
        out.push_back(t);
    };
    for (size_t at; (at = desc.find("\\n")) != std::string::npos;) desc.replace(at, 2, "\n");
    add(name, 372.f, 34.f, 1.5f);
    float y = 414.f;
    for (size_t a = 0; a <= desc.size();) {
        size_t b = desc.find('\n', a);
        if (b == std::string::npos) b = desc.size();
        if (b > a) add(desc.substr(a, b - a), y, 24.f, 2.f);
        y += 24.f * 1.2f;
        a = b + 1;
    }
}

} // namespace br::ui
