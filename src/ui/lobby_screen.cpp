#include "ui/lobby_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "audio/audio.h"
#include "gfx/renderer3d.h"
#include "platform/autotest.h"

namespace br::ui {
using game::Lobby;
using game::TableSettings;

namespace {
// The pages are drawn in white: what colour they get is up to tape(). Without its textures, plain green.
bool g_white = true;
u32 green(float a) {
    const u8 v = (u8)std::lround(255.f * std::clamp(a, 0.f, 1.f));
    return g_white ? C2D_Color32(255, 255, 255, v) : C2D_Color32(0, 255, 0, v);
}
// a value track with straight lines between its keys
float track(float t, std::initializer_list<std::pair<float, float>> keys) {
    auto a = keys.begin();
    if (t <= a->first) return a->second;
    for (auto b = a + 1; b != keys.end(); a = b++)
        if (t < b->first) return a->second + (b->second - a->second) * (t - a->first) / (b->first - a->first);
    return a->second;
}
// Godot's cubic track between two keys that stand still on both sides
float cubic(float t, float t0, float t1, float a, float b) {
    const float u = std::clamp((t - t0) / (t1 - t0), 0.f, 1.f);
    return a + (b - a) * u * (.5f + u * (1.5f - u));
}
const char* const kBoot[] = {   // "intro parent/main text"
    "KONI Standard Electronics", "Personal Computer Model # 990", "",
    "M-Boot 1999.01-rc1-00194-gfed385acjd (--- 00 - 0000 - 09:20:48 -0800)", "", "DRAM: 128MiB", "MMC:",
    "Using default environment", "", "", "In:    serial ----------", "Out:   serial ----------", "Err:   serial ----------",
    "SCSI:  Net: connection found.", "IDE:   Bus 0: not available", "", "Hit any key to stop autoboot: 0",
    "reading bzImage", "FAT: Misaligned buffer address(00007fbfd94ba008)", "4527888 bytes read in 14 ms (0.3/s)",
    "reading m-boot.dtb", "FAT: Misaligned buffer address(0007fbfd94ba008)", "10389 bytes read in 178ms",
    "setting up image [0 - 452788]", "", "", "## Flattened Device Tree blob at 00c0000",
    "Booting up using the fdt blob at 0xc00000 ..."};
constexpr float kLongReady = 7.1f, kShortReady = 2.6f;   // the cursor comes (0.1 s before the animation, then 7 / 2.5)
constexpr float kStartCut = 3.f, kCut = .6f;             // "outro fade in effect", then "outro cut out"
} // namespace

bool LobbyScreen::init(const game::TableData& data) {
    data_ = &data;
    font_ = C2D_FontLoad("romfs:/fonts/dot.bcfnt");
    buf_ = C2D_TextBufNew(4096);
    bolt_ = C2D_SpriteSheetLoad("romfs:/ui/charge.t3x");
    static const char* const kIcon[Icons] = {"globe", "door", "copy"};
    for (int i = 0; i < Icons; i++) icon_[i] = C2D_SpriteSheetLoad((std::string("romfs:/table/ui/") + kIcon[i] + ".t3x").c_str());
    noise_.resize(512 * 512, 128);
    if (FILE* f = std::fopen("romfs:/table/data/lobby_noise.bin", "rb")) {
        if (std::fread(noise_.data(), 1, noise_.size(), f) != noise_.size()) at::log("lobby: noise cut short");
        std::fclose(f);
    }
    pages_ = topPage_.init(400, 240) && lowPage_.init(320, 240);
    if (!pages_) at::log("lobby: no room for the tape effect");
    g_white = pages_;
    return font_ && buf_;
}
void LobbyScreen::exit() {
    if (font_) C2D_FontFree(font_);
    if (buf_) C2D_TextBufDelete(buf_);
    if (bolt_) C2D_SpriteSheetFree(bolt_);
    for (auto& i : icon_) { if (i) C2D_SpriteSheetFree(i); i = nullptr; }
    font_ = nullptr;
    topPage_.exit();
    lowPage_.exit();
    pages_ = false;
    buf_ = nullptr;
    bolt_ = nullptr;
}

// -------------------------------------------------------------------------------------------------- sound and input
int LobbyScreen::play(const char* name, float pitch, bool loop) {
    const std::string k = std::string("lobby.") + name;
    const int s = data_->s(k);
    return s < 0 ? 0 : audio::play(s, audio::dbToGain(data_->n(k + ".db")), pitch, loop);
}

void LobbyScreen::sounds(const Lobby& l) {
    if (l.sound == Lobby::Sound::Hover) play("hover");
    if (l.sound == Lobby::Sound::Press) play("press");
}
void LobbyScreen::news(Lobby& l) {
    if (std::exchange(l.stir, false)) play("info", .2f + .1f * (float)std::rand() / (float)RAND_MAX);   // somebody came or went
}

void LobbyScreen::act(Lobby& l, int id, bool minus, bool wrap) {
    const Lobby::Act a = l.press(id, minus, wrap);
    sounds(l);
    if (a != Lobby::Act::None) end(a);
}
void LobbyScreen::end(Lobby::Act a) {
    result_ = a;
    stage_ = a == Lobby::Act::Start ? Stage::Starting : Stage::Leaving;
    t_ = 0.f;
    audio::stop(music_);
    play(a == Lobby::Act::Start ? "enter" : "exit");
}

void LobbyScreen::input(Lobby& l, u32 down, u32 held, float dt) {
    if (!l.note.empty()) {   // the popup is in front of everything: whatever is pressed closes it
        touch_ = -1;
        if (down & (KEY_A | KEY_B | KEY_START | KEY_TOUCH)) { l.note.clear(); play("press"); }
        return;
    }
    const std::vector<Lobby::Control> all = l.controls();
    touchPosition tp{};
    at::touchRead(&tp);
    auto under = [&] {
        for (const auto& c : all) if (tp.px >= c.x - 1 && tp.px < c.x + c.w + 1 && tp.py >= c.y - 1 && tp.py < c.y + c.h + 1) return c.id;
        return -1;
    };
    if (down & KEY_TOUCH) {
        touch_ = under();
        if (touch_ >= 0) {
            if (touch_ != l.cursor) play("hover");
            l.cursor = touch_;
            heldFor_ = next_ = 0.f;
            if (Lobby::repeats(touch_)) act(l, touch_, false, true);
        }
    } else if (touch_ >= 0 && !(held & KEY_TOUCH)) {
        // the rest answer when the stylus is lifted off them
        const int id = touch_;
        touch_ = -1;
        if (!Lobby::repeats(id)) act(l, id, false, false);
        return;
    }
    if (held & KEY_TOUCH) {
        if (touch_ >= 0 && under() != touch_) touch_ = -1;
    }
    if (touch_ < 0) {
        const int dx = (down & KEY_DRIGHT ? 1 : 0) - (down & KEY_DLEFT ? 1 : 0), dy = (down & KEY_DDOWN ? 1 : 0) - (down & KEY_DUP ? 1 : 0);
        if (dx || dy) { l.move(dy ? 0 : dx, dy); sounds(l); heldFor_ = next_ = 0.f; return; }
        if (down & KEY_B) { if (l.back()) sounds(l); return; }
        if (down & (KEY_A | KEY_Y)) { heldFor_ = next_ = 0.f; act(l, l.cursor, !(down & KEY_A), false); return; }
    }
    // MP_ButtonClassMain: held for 0.3 s, a number's button goes on every 0.06 s
    const bool minus = touch_ < 0 && (held & KEY_Y) && !(held & KEY_A);
    if (stage_ == Stage::Open && Lobby::repeats(l.cursor) && (touch_ >= 0 || (held & (KEY_A | KEY_Y)))) {
        heldFor_ += dt;
        if (heldFor_ > .3f && heldFor_ >= next_) { next_ = heldFor_ + .06f; act(l, l.cursor, minus, touch_ >= 0); }
    } else heldFor_ = next_ = 0.f;
}

// ------------------------------------------------------------------------------------------------------------ drawing
float LobbyScreen::text(const char* s, float x, float y, float h, float alpha, int align, float sx, float sy, float wide) {
    C2D_Text t;
    const float k = h / C2D_FontGetInfo(font_)->lineFeed;
    float w = 0.f;
    C2D_TextFontParse(&t, font_, buf_, s);
    C2D_TextOptimize(&t);
    C2D_TextGetDimensions(&t, k * wide, k, &w, nullptr);
    if (alpha > 0.f)
        C2D_DrawText(&t, C2D_WithColor, (x - (align == 2 ? w : align == 1 ? w * .5f : 0.f)) * sx, y * sy, .97f, k * wide * sx, k * sy, green(alpha));
    return w;
}
void LobbyScreen::box(float x, float y, float w, float h, float a, float sx, float sy) {
    const u32 c = green(a);
    C2D_DrawRectSolid(x * sx, y * sy, .97f, w * sx, sy, c);
    C2D_DrawRectSolid(x * sx, (y + h - 1) * sy, .97f, w * sx, sy, c);
    C2D_DrawRectSolid(x * sx, y * sy, .97f, sx, h * sy, c);
    C2D_DrawRectSolid((x + w - 1) * sx, y * sy, .97f, sx, h * sy, c);
}

void LobbyScreen::icon(int which, float x, float y, float size, float a, float sx, float sy) {
    if (!icon_[which]) return;
    C2D_Image img = C2D_SpriteSheetGetImage(icon_[which], 0);
    C2D_ImageTint tint;
    C2D_PlainImageTint(&tint, green(a), 1.f);
    C2D_DrawImageAt(img, x * sx, y * sy, .97f, &tint, size * sx / img.subtex->width, size * sy / img.subtex->height);
    C2D_DrawRectSolid(0, 0, .96f, 1, 1, 0);   // back to plain colour mode before the glyphs
}
// The original's message window: a title strip with an x to close it, the words below. It springs open.
void LobbyScreen::popup(const Lobby& l) {
    if (l.note.empty()) return;
    const float k = track(popT_, {{0, 0}, {.08f, 1.2f}, {.13f, 1.f}}), h = 104.f * k, y = 120.f - h * .5f;
    C2D_DrawRectSolid(0, 0, .974f, 320, 240, C2D_Color32(0, 0, 0, (u8)(189.f * std::min(1.f, popT_ / .14f))));
    C2D_DrawRectSolid(22, y, .975f, 276, h, C2D_Color32(0, 0, 0, 255));
    box(22, y, 276, std::max(2.f, h), 1.f);
    if (popT_ < .13f) return;
    box(22, y, 276, 24, 1.f);
    box(273, y, 25, 24, 1.f);
    text("X", 286, y + 3, 18, .75f + .25f * std::sin(age_ * 5.f), 1);
    // as large as it fits, on up to three lines
    std::vector<std::string> lines(1);
    size_t at = 0;
    while (at < l.note.size()) {
        const size_t gap = std::min(l.note.find(' ', at), l.note.size());
        const std::string word = l.note.substr(at, gap - at);
        if (!lines.back().empty() && lines.back().size() + 1 + word.size() > 30) lines.emplace_back();
        lines.back() += (lines.back().empty() ? "" : " ") + word;
        at = gap + 1;
    }
    float ty = y + 24 + (80 - 20.f * lines.size()) * .5f;
    for (const std::string& s : lines) { text(s.c_str(), 160, ty, 20, 1.f, 1); ty += 20.f; }
}

// ------------------------------------------------------------------------------------------------- the tape effect
// The lobby's two full-screen shaders, on a page drawn into a texture. "vhs bleed" (vhs_shader.gdshader) is always
// there: it warms the green and leaves a faint tail to its right. "vhs grain" (vhs3.gdshader) comes and goes with the
// intros and outros: every line steps sideways after a noise texture, the colour lags behind the brightness by one
// pixel of `res` (which runs from 0.105 to 320 pixels a line: at first the picture is all smear), and the texture's
// mip levels blur whatever the steps tear apart. The lobby has its creases, specks and jitter at zero.
bool LobbyScreen::Page::init(int width, int height) {
    w = width;
    h = height;
    for (int i = 0; i < kLevels; i++) {
        const int tw = 512 >> i, th = 256 >> i;   // the picture fills w x h of 512 x 256
        if (!C3D_TexInitVRAM(&tex[i], tw, th, GPU_RGB565)) return false;
        made = i + 1;
        C3D_TexSetFilter(&tex[i], GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&tex[i], GPU_CLAMP_TO_BORDER, GPU_CLAMP_TO_BORDER);
        target[i] = C3D_RenderTargetCreateFromTex(&tex[i], GPU_TEXFACE_2D, 0, -1);
        if (!target[i]) return false;
    }
    return true;
}
void LobbyScreen::Page::exit() {
    for (int i = 0; i < made; i++) {
        if (target[i]) C3D_RenderTargetDelete(target[i]);
        C3D_TexDelete(&tex[i]);
        target[i] = nullptr;
    }
    made = 0;
}
void LobbyScreen::Page::strip(int level, float v0, float v1, float x, float y, float dw, float dh, const C2D_ImageTint& tint) const {
    const Tex3DS_SubTexture sub = {512, 256, 0.f, 1.f - v0 * h / 256.f, w / 512.f, 1.f - v1 * h / 256.f};
    C2D_Image img{const_cast<C3D_Tex*>(&tex[level]), &sub};
    const C2D_DrawParams at = {{x, y, dw, dh}, {0, 0}, .97f, 0.f};
    C2D_DrawImage(img, &at, &tint);
}

void LobbyScreen::render(Page& p, const std::function<void()>& what) {
    for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);   // no depth buffer: later is nearer
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_TargetClear(p.target[0], 0);
    C2D_SceneBegin(p.target[0]);
    what();
    C2D_Flush();
    if (tape_.mix > 0.f) {
        C2D_SetTintMode(C2D_TintMult);
        C2D_ImageTint one;
        C2D_PlainImageTint(&one, C2D_Color32(255, 255, 255, 255), 1.f);
        for (int i = 1; i < Page::kLevels; i++) {
            C2D_TargetClear(p.target[i], 0);
            C2D_SceneBegin(p.target[i]);
            const float k = 1.f / (float)(1 << i);
            p.strip(i - 1, 0, 1, 0, 0, p.w * k, p.h * k, one);
            C2D_Flush();
        }
        C2D_SetTintMode(C2D_TintSolid);
    }
    C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_ALL);
}

float LobbyScreen::noise(float x, float y) const {   // 512 x 512, repeated, between its pixels
    x = (x - std::floor(x)) * 512.f - .5f;
    y = (y - std::floor(y)) * 512.f - .5f;
    const int xi = (int)std::floor(x), yi = (int)std::floor(y);
    const float fx = x - xi, fy = y - yi;
    auto at = [&](int a, int b) { return (float)noise_[(size_t)((b & 511) * 512 + (a & 511))]; };
    return ((at(xi, yi) * (1 - fx) + at(xi + 1, yi) * fx) * (1 - fy) + (at(xi, yi + 1) * (1 - fx) + at(xi + 1, yi + 1) * fx) * fy) / 255.f;
}

// Puts a page on the screen being drawn.
void LobbyScreen::show(const Page& p, float sx, float sy) {
    constexpr int kRows = 240;
    const float W = p.w * sx, H = p.h * sy;
    C2D_SetTintMode(C2D_TintMult);
    C2D_Flush();
    auto colour = [](float r, float g, float b) {
        auto v = [](float c) { return (u8)std::lround(255.f * std::clamp(c, 0.f, 1.f)); };
        C2D_ImageTint t;
        C2D_PlainImageTint(&t, C2D_Color32(v(r), v(g), v(b), 255), 1.f);
        return t;
    };
    auto add = [] { C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE); };
    const float m = tape_.mix;
    if (m > 0.f) {
        struct Row { float x; int level; };
        static Row row[kRows];
        const float perLine = 1.f / tape_.res;   // one of its pixels, in widths of the screen
        auto step = [&](float y) {               // "tape wave"
            return ((noise(y / 10.f, age_ / 10.f) - .5f) + (noise(y, age_ * 10.f) - .5f)) * perLine * tape_.intensity;
        };
        for (int i = 0; i < kRows; i++) {
            const float y = (i + .5f) / kRows, x = step(y);
            // the mip level the original's 960 x 540 picture reads there, for pages this much smaller
            const float torn = std::fabs(step(y + 1.f / 540.f) - x) * p.w;
            row[i] = {-x * W, std::clamp((int)std::lround(std::log2(std::max(1.f, torn))), 0, Page::kLevels - 1)};
        }
        auto pass = [&](const C2D_ImageTint& t, float lag) {
            for (int i = 0; i < kRows; i++) {
                const float x = row[i].x + lag;
                if (x < W && x > -W) p.strip(row[i].level, (float)i / kRows, (float)(i + 1) / kRows, x, H * i / kRows, W, H / kRows, t);
            }
            C2D_Flush();
        };
        // Y, then I and Q one pixel later, times the shader's (0.9, 1.1, 1.5), for the green the bleed leaves
        add();
        pass(colour(.577f * m, .577f * m, .577f * m), 0.f);
        C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
        pass(colour(.627f * m, 0, 1.f * m), perLine * W);
        add();
        pass(colour(0, .521f * m, 0), perLine * W);
    }
    add();
    if (m < 1.f) {
        const float k = 1.f - m;
        p.strip(0, 0, 1, 0, 0, W, H, colour(.18f * k, .9f * k, 0));
        p.strip(0, 0, 1, 1.2f * sx, 0, W, H, colour(0, .16f * k, 0));   // the tail
        C2D_Flush();
    }
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_SetTintMode(C2D_TintSolid);
}

// "vhs grain"'s tracks: vhs_resolution (across), intensity and transparency
void LobbyScreen::tape() {
    const float u = t_ - .1f;
    switch (stage_) {
    case Stage::LongIntro:
        tape_ = {cubic(u, 0, 2.5f, .105f, 320), u < 6.22f ? cubic(u, 0, 2.5f, .5f, 1) : cubic(u, 6.22f, 7.64f, 1, 0), track(u, {{6.22f, 1}, {8.64f, 0}})};
        break;
    case Stage::ShortIntro:
        tape_ = {cubic(u, 0, 1.8f, .105f, 320), u < 1.8f ? cubic(u, 0, 1.8f, .5f, 1) : cubic(u, 1.8f, 2.3f, 1, 0), track(u, {{1.8f, 1}, {3.08f, 0}})};
        break;
    case Stage::Starting:
        if (t_ < kStartCut) tape_ = {320, cubic(t_, 0, 3, 0, 1.6f), cubic(t_, 0, 2.2f, 0, 1)};
        else tape_ = {cubic(t_, kStartCut, kStartCut + kCut, 320, .105f), cubic(t_, kStartCut, kStartCut + .5f, 1, .5f), 1};
        break;
    case Stage::Leaving: tape_ = {cubic(t_, 0, kCut, 320, .105f), cubic(t_, 0, .5f, 1, .5f), 1}; break;
    case Stage::Open: tape_ = {}; break;
    }
}

void LobbyScreen::bootText(float sx, float sy) {
    const float t = t_ - .1f;
    if (t < 0.f || t >= 4.31f) return;
    const int lines = (int)track(t, {{.08f, 0}, {.68f, 13}, {.88f, 13}, {1.38f, 30}});
    const float X = 20.f, Y = 9.f, L = 7.7f, a = 1.f, dim = .55f;   // the original's letters are half this size, and as much fainter for it
    auto px = [&](float x) { return X + (x - 132.f) * .48f; };
    for (int i = 0; i < std::min<int>(lines, (int)(sizeof kBoot / sizeof *kBoot)); i++) text(kBoot[i], X, Y + L * i, 9.5f, dim, 0, sx, sy, .78f);
    // the three bars behind "serial"
    static constexpr float kAt[3] = {.59f, .64f, .68f};
    for (int i = 0; i < 3; i++) {
        const float y = Y + L * (10 + i);
        if (t < kAt[i]) continue;
        C2D_DrawRectSolid(px(252) * sx, y * sy, .971f, (px(396) - px(252)) * sx, L * sy, C2D_Color32(0, 0, 0, 255));
        text("[", px(258), y, 9.5f, dim, 0, sx, sy, .78f);
        text("]", px(388), y, 9.5f, dim, 0, sx, sy, .78f);
        const float c = i == 0 ? track(t, {{3.29f, 0}, {3.4f, 8}, {3.59f, 8}, {3.68f, 30}})
                      : i == 1 ? track(t, {{3.46f, 0}, {3.69f, 13}, {4.15f, 13}, {4.33f, 30}}) : track(t, {{3.14f, 0}, {4.18f, 30}});
        const float step = (px(384) - px(268)) / 15.f;
        for (int k = 0; k < std::min(15, (int)c); k++)
            C2D_DrawRectSolid((px(268) + step * k) * sx, (y + 1.5f) * sy, .972f, step * .65f * sx, (L - 2.f) * sy, green(a));
    }
}

// A name or address as wide as there is room for.
static std::string cut(const std::string& s, size_t most) { return s.size() <= most ? s : s.substr(0, most - 2) + ".."; }
static std::string count(int n) { return n < 0 ? "?" : std::to_string(n); }

void LobbyScreen::top(float sx, float sy) {
    const Lobby& l = *lobby_;
    if (stage_ == Stage::LongIntro) bootText(sx, sy);
    const float a = shown_;
    char s[80];
    if (a > 0.f && (l.page == Lobby::Page::Home || l.page == Lobby::Page::Nearby)) {
        // the original's list, half again as large
        text("HIGH ROLLERS:", 24, 18, 21, a, 0, sx, sy);
        const int places = l.place == Lobby::Place::Nowhere ? 4 : std::max(l.limit, l.count());
        for (int i = 0; i < places; i++) {
            const Lobby::Player& p = l.player[i];
            box(24, 42.f + 23.f * i, 172, 24, a, sx, sy);
            if (p.here) text(cut(p.name, 20).c_str(), 31, 46.f + 23.f * i, 18, p.connected ? a : a * .4f, 0, sx, sy);
            box(24.f + 23.f * i, 144, 15, 15, a, sx, sy);
            if (p.here && p.ready) C2D_DrawCircleSolid((31.5f + 23.f * i) * sx, 151.5f * sy, .97f, 3.2f * sy, green(a));
        }
        float y = 42.f;
        if (l.hosting() || l.place == Lobby::Place::Guest) for (const std::string& line : l.changes()) { text(line.c_str(), 384, y, 17, a, 2, sx, sy); y += 18.f; }
        if (!l.address.empty()) {
            icon(Copy, 24, 175, 24, a, sx, sy);
            text(l.address.c_str(), 54, 171, 32, a, 0, sx, sy);
        }
        text(l.status.c_str(), 24, 208, 18, a, 0, sx, sy);
    } else if (a > 0.f) {
        const TableSettings::Round& r = l.edit.round[l.round];
        // the original's whole page, to read: the round being edited, whichever part of it is open below
        std::snprintf(s, sizeof s, "ROUND %d OF %d", l.round + 1, l.edit.rounds);
        text(s, 16, 10, 22, a, 0, sx, sy);
        text(r.health < 1 ? "STARTING HEALTH: ?" : ("STARTING HEALTH: " + count(r.health)).c_str(), 16, 33, 17, a, 0, sx, sy);
        text("ITEM DISTRIBUTION", 16, 56, 17, a, 0, sx, sy);
        for (int i = 0; i < Lobby::kRows; i++) {
            const game::ItemLimit& q = r.items[(int)Lobby::kItem[i]];
            const float y = 76.f + 16.5f * i, k = q.on ? a : a * .4f;
            box(16, y, 20, 15, k, sx, sy);
            box(38, y, 20, 15, k, sx, sy);
            text(count(q.perPlayer).c_str(), 26, y + .5f, 14, k, 1, sx, sy);
            text(count(q.onTable).c_str(), 48, y + .5f, 14, k, 1, sx, sy);
            text(Lobby::kItemName[i], 64, y - 1, 17, k, 0, sx, sy);
        }
        for (int i = 0; i < game::kLoadsPerRound; i++) {
            const float y = 10.f + 56.f * i;
            const TableSettings::Load& q = r.loads[i];
            std::snprintf(s, sizeof s, "SEQUENCE %d", i + 1);
            text(s, 384, y, 17, a, 2, sx, sy);
            text(("BLANKS: " + count(q.blanks) + "   LIVES: " + count(q.lives)).c_str(), 384, y + 17, 17, a, 2, sx, sy);
            text(("ITEMS: " + count(q.items)).c_str(), 384, y + 34, 17, a, 2, sx, sy);
        }
    }
    if (stage_ == Stage::Starting) {
        // "the game is about to start": its window springs open over a darkened page
        C2D_DrawRectSolid(0, 0, .974f, 400 * sx, 240 * sy, C2D_Color32(0, 0, 0, (u8)(189.f * std::min(1.f, t_ / .14f))));
        const float k = track(t_, {{0, 0}, {.08f, 1.2f}, {.13f, 1.f}});
        C2D_DrawRectSolid(80 * sx, (120 - 27 * k) * sy, .975f, 240 * sx, 54 * k * sy, C2D_Color32(0, 0, 0, 255));
        box(80, 120 - 27 * k, 240, std::max(2.f, 54 * k), 1.f, sx, sy);
        if (t_ > .08f) text("THE GAME IS ABOUT TO START!", 200, 111, 18, 1.f, 1, sx, sy);
    }
}

void LobbyScreen::bottom(const Lobby& l) {
    const float a = stage_ == Stage::Starting ? std::max(.26f, 1.f - .74f * t_ / .14f) : shown_;   // behind the popup's dark
    if (a <= 0.f) return;
    const TableSettings::Round& r = l.edit.round[l.round];
    char s[80];
    auto sign = [&](const Lobby::Control& c, const char* t, float k) { box(c.x, c.y, c.w, c.h, k); text(t, c.x + c.w * .5f, c.y + c.h * .5f - 7.f, 14, k, 1); };
    auto tick = [&](Lobby::Control c, float k) {
        c.x += (c.w - 17.f) * .5f;
        c.y += (c.h - 15.f) * .5f;
        C2D_DrawLine(c.x + 4, c.y + 7, green(k), c.x + 7.5f, c.y + 11, green(k), 1.6f, .97f);
        C2D_DrawLine(c.x + 7.5f, c.y + 11, green(k), c.x + 13, c.y + 3.5f, green(k), 1.6f, .97f);
    };
    for (const Lobby::Control& c : l.controls()) {
        // what the cursor is on turns half transparent, as in the original (the brackets are this version's: a D-pad
        // needs to see where it stands before anything is pressed)
        const bool on = stage_ == Stage::Open && c.id == l.cursor;
        const float k = on ? a * (.5f + .5f * std::fabs(std::sin(age_ * 4.f))) : a;
        auto line = [&](const char* t, float h = 17.f) { text(t, c.x, c.y + c.h * .5f - h * .5f, h, k); };
        if (c.id >= Lobby::LoadFirst) {
            static const char* const kSign[8] = {"-", "+", "-", "+", "?", "-", "+", "?"};
            sign(c, kSign[(c.id - Lobby::LoadFirst) % 8], k);
        } else if (c.id >= Lobby::ItemFirst) {
            const int row = (c.id - Lobby::ItemFirst) / 3, part = (c.id - Lobby::ItemFirst) % 3;
            const game::ItemLimit& q = r.items[(int)Lobby::kItem[row]];
            if (part < 2) sign(c, count(part ? q.onTable : q.perPlayer).c_str(), k);
            else {
                box(c.x, c.y, c.w, c.h, k);
                if (q.on) tick(c, k);
                text(Lobby::kItemName[row], c.x + 32, c.y, 18, a);
            }
        } else switch (c.id) {
        case Lobby::Host: line("HOST TABLE", 21); break;
        case Lobby::Leave: line(l.place == Lobby::Place::Opening ? "CANCEL" : "LEAVE TABLE", 21); break;
        case Lobby::Join: line(l.way == Lobby::Way::Online ? "JOIN WITH CODE" : l.way == Lobby::Way::Direct ? "JOIN BY ADDRESS" : "JOIN TABLE", 21); break;
        case Lobby::Ready: line(l.player[l.me].ready ? "CANCEL READY" : "READY", 21); break;
        case Lobby::Back: text("BACK", c.x + c.w, c.y + 1, 18, k, 2); break;
        case Lobby::Way0: case Lobby::Way0 + 1: case Lobby::Way0 + 2: case Lobby::Way0 + 3: {
            static const char* const kWay[] = {"BOTS ONLY", "LOCAL WIRELESS", "ONLINE", "ONLINE, BY ADDRESS"};
            const int way = c.id - Lobby::Way0;
            box(c.x, c.y + 2, 18, 18, k);
            if ((int)l.way == way) tick({c.id, c.x + .5f, c.y + 3.5f, 17, 17}, k);
            text(kWay[way], c.x + 26, c.y + 1, 19, k);
            break;
        }
        case Lobby::Server: icon(Globe, c.x + 1, c.y + 3, 16, k); text(l.server.empty() ? "SERVER: NOT SET" : ("SERVER: " + cut(l.server, 32)).c_str(), c.x + 26, c.y + 1, 19, k); break;
        case Lobby::Find: icon(Globe, c.x + 1, c.y + 4, 16, k); text("SEARCH FOR LOBBIES", c.x + 21, c.y + 3, 18, k); break;
        case Lobby::Friends:
            box(c.x, c.y + 2, 18, 18, k);
            if (l.friendsOnly) tick({c.id, c.x + .5f, c.y + 3.5f, 17, 17}, k);
            text("FRIENDS ONLY", c.x + 25, c.y + 1, 19, k);
            break;
        case Lobby::PageUp: sign(c, "<", k); break;
        case Lobby::PageDown: sign(c, ">", k); break;
        case Lobby::Limit:
            icon(Door, c.x, c.y + 2, 18, k);
            std::snprintf(s, sizeof s, "PLAYER LIMIT: %d", l.limit);
            text(s, c.x + 24, c.y + 1, 19, k);
            break;
        case Lobby::TabMatch: case Lobby::TabItems: case Lobby::TabSequence: {
            static const char* const kTab[] = {"MATCH", "ITEMS", "SEQUENCE"};
            const int tab = c.id - Lobby::TabMatch;
            const bool open = (int)l.page == (int)Lobby::Page::Match + tab;
            if (open) C2D_DrawRectSolid(c.x, c.y, .969f, c.w, c.h, green(.22f * a));
            box(c.x, c.y, c.w, c.h, k);
            text(kTab[tab], c.x + c.w * .5f, c.y + 2, 18, k, 1);
            break;
        }
        case Lobby::Start: line("START GAME", 21); break;
        case Lobby::Customize: line("CUSTOMIZE MATCH SETTINGS", 19); break;
        case Lobby::Exit: text("RETURN TO MAIN MENU", c.x + c.w, c.y + 1, 18, k, 2); break;
        case Lobby::Kick0: case Lobby::Kick1: case Lobby::Kick2: {
            box(c.x, c.y, c.w, c.h, k);
            text("KICK", c.x + c.w * .5f, c.y + 3, 20, k, 1);
            break;
        }
        case Lobby::Add: box(c.x, c.y, c.w, c.h, k); text("ADD BOT", c.x + c.w * .5f, c.y + 3, 20, k, 1); break;
        case Lobby::RoundsMinus: case Lobby::HealthMinus: sign(c, "-", k); break;
        case Lobby::RoundsPlus: case Lobby::HealthPlus: sign(c, "+", k); break;
        case Lobby::HealthRandom: sign(c, "?", k); break;
        case Lobby::Timers:
            box(c.x, c.y, c.w, c.h, k);
            if (l.editTimers) tick(c, k);
            text("TURN TIMERS", c.x + 33, c.y + 1, 19, a);
            break;
        case Lobby::SkipIntro:
            box(c.x, c.y, c.w, c.h, k);
            if (l.edit.skipIntro) tick(c, k);
            text("SKIP INTRO", c.x + 33, c.y + 1, 19, a);
            break;
        case Lobby::EditMinus: sign(c, "<", k); break;
        case Lobby::EditPlus: sign(c, ">", k); break;
        case Lobby::Revert: line("REVERT TO DEFAULT", 19); break;
        case Lobby::Cancel: line("CANCEL CHANGES", 19); break;
        case Lobby::Save:
            if (l.page == Lobby::Page::Match) { line("SAVE CHANGES AND RETURN", 20); break; }
            text("SAVE CHANGES", c.x, c.y + 2, 18, k);
            text("AND RETURN", c.x, c.y + 19, 18, k);
            break;
        }
        if (c.id >= Lobby::Table0 && c.id < Lobby::Table0 + Lobby::kTables) { box(c.x, c.y, c.w, c.h, k); const std::string& row = l.tables[l.first + c.id - Lobby::Table0]; const size_t gap = row.find('\t');   // left and right of it
            text(row.substr(0, gap).c_str(), c.x + 8, c.y + 3, 19, k); if (gap != std::string::npos) text(row.c_str() + gap + 1, c.x + c.w - 8, c.y + 3, 19, k, 2); }
        if (on) {
            const float o = 1.5f + .8f * std::sin(age_ * 6.f), q = std::min(6.f, c.h * .35f);
            const float x0 = c.x - 2 - o, y0 = c.y - 1 - o, x1 = c.x + c.w + 2 + o, y1 = c.y + c.h + 1 + o;
            for (int i = 0; i < 4; i++) {
                const bool right = i & 1, low = i & 2;
                C2D_DrawRectSolid(right ? x1 - q : x0, low ? y1 - 1 : y0, .975f, q, 1, green(a));
                C2D_DrawRectSolid(right ? x1 - 1 : x0, low ? y1 - q : y0, .975f, 1, q, green(a));
            }
        }
    }
    if (l.page == Lobby::Page::Home && l.place == Lobby::Place::Nowhere) text("PLAY WITH:", 12, 67, 19, a);
    if (l.page == Lobby::Page::Home && (l.hosting() || l.place == Lobby::Place::Guest)) {
        // the original's list, without this player: a row for everybody who may sit here
        const std::vector<int> all = l.others();
        const float w = (l.hosting() ? Lobby::kKickX - 6.f : 308.f) - 12.f;
        for (int i = 0; i < std::max((int)all.size(), l.limit - 1); i++) {
            const float y = Lobby::kListY + Lobby::kRowH * i;
            box(12, y, w, Lobby::kRowH + (i + 1 < std::max((int)all.size(), l.limit - 1) ? 1.f : 0.f), a);
            if (i >= (int)all.size()) continue;
            const Lobby::Player& p = l.player[all[i]];
            text(cut(p.name, 15).c_str(), 19, y + 3, 20, p.connected ? a : a * .4f);
            text(!p.connected ? "AWAY" : p.ready ? "READY" : "NOT READY", 12 + w - 7, y + 5, 16, p.ready ? a : a * .6f, 2);
        }
    }
    if (l.page == Lobby::Page::Nearby) {
        icon(Globe, 12, 11, 18, a);
        const bool online = l.way == Lobby::Way::Online;
        text(online ? "AVAILABLE LOBBIES" : "TABLES NEARBY:", 36, 9, 21, a);
        if (l.tables.empty() && !online) text("NONE YET. THE HOST OPENS ONE WITH HOST TABLE.", 12, 41, 17, a);
        else if (l.tables.empty() && !l.searching) {
            text("NO LOBBIES FOUND.", 12, 41, 19, a);
            text("A TABLE IS LISTED HERE ONCE ITS HOST", 12, 66, 17, a * .7f);
            text("UNTICKS FRIENDS ONLY.", 12, 83, 17, a * .7f);
        } else if (l.searching) text("SEARCHING FOR LOBBIES ...", 12, 41, 19, a);
        if ((int)l.tables.size() > Lobby::kTables) {
            std::snprintf(s, sizeof s, "%d-%d OF %d", l.first + 1, std::min(l.first + Lobby::kTables, (int)l.tables.size()), (int)l.tables.size());
            text(s, 76, 214, 18, a);
        }
    }
    if (l.page == Lobby::Page::Match) {
        std::snprintf(s, sizeof s, "NUMBER OF ROUNDS: %d", l.edit.rounds);
        text(s, 70, 37, 20, a);
        std::snprintf(s, sizeof s, "EDITING ROUND: %d", l.round + 1);
        text(s, 70, 62, 20, a);
        const float w = text(r.health < 1 ? "STARTING HEALTH: ?" : "STARTING HEALTH", 99, 87, 20, a);
        for (int i = 0; bolt_ && i < r.health; i++) {
            C2D_Image img = C2D_SpriteSheetGetImage(bolt_, 0);
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, green(a), 1.f);
            C2D_DrawImageAt(img, 103.f + w + 13.f * i, 88, .97f, &tint, 11.f / img.subtex->width, 18.f / img.subtex->height);
            C2D_DrawRectSolid(0, 0, .96f, 1, 1, 0);   // back to plain colour mode before the glyphs
        }
    } else if (l.page == Lobby::Page::Items) {
        text("(MAX PER PLAYER, MAX ON TABLE, IS IN-GAME)", 8, 29, 15, a);
        std::snprintf(s, sizeof s, "ROUND %d", l.round + 1);
        text(s, 222, 71, 19, a);
        text("A: MORE", 222, 112, 18, a * .7f);
        text("Y: LESS", 222, 130, 18, a * .7f);
    } else if (l.page == Lobby::Page::Sequence) {
        for (int i = 0; i < game::kLoadsPerRound; i++) {
            const float x = 6.f + 157.f * (i & 1), y = 48.f + 84.f * (i >> 1);
            const TableSettings::Load& q = r.loads[i];
            std::snprintf(s, sizeof s, "SEQUENCE %d:", i + 1);
            text(s, x, y - 19, 18, a);
            text(("BLANKS: " + count(q.blanks)).c_str(), x, y + 1, 17, a);
            text(("LIVES: " + count(q.lives)).c_str(), x, y + 22, 17, a);
            text(("ITEMS: " + count(q.items)).c_str(), x, y + 43, 17, a);
        }
        std::snprintf(s, sizeof s, "EDITING ROUND: %d", l.round + 1);
        text(s, 68, 207, 19, a);
    }
    popup(l);
}

// ----------------------------------------------------------------------------------------------------------- the loop
Lobby::Act LobbyScreen::run(Lobby& l, bool longIntro, const std::function<void()>& each) {
    lobby_ = &l;
    stage_ = longIntro ? Stage::LongIntro : Stage::ShortIntro;
    t_ = age_ = shown_ = 0.f;
    result_ = Lobby::Act::None;
    touch_ = -1;
    l.page = Lobby::Page::Home;
    l.cursor = -1;
    l.settle();
    bool sounded = false, over = false;
    gfx::setTopDraw([](void* self, float sx, float sy) {
        LobbyScreen& me = *static_cast<LobbyScreen*>(self);
        if (me.hidden_) return;
        if (me.pages_) me.show(me.topPage_, sx, sy); else me.top(sx, sy);
    }, this);
    u64 last = svcGetSystemTick();
    while (!over && aptMainLoop()) {
        at::scan();
        const u32 down = at::down(), held = at::held();
        each();
        const u64 tick = svcGetSystemTick();
        const float dt = std::min(.1f, (float)((tick - last) / (double)SYSCLOCK_ARM11)) * (at::active() ? at::speed() : 1.f);
        last = tick;
        t_ += dt;
        age_ += dt;
        if (!sounded && t_ >= .1f) {
            sounded = true;
            music_ = play("music", 1.f, true);
            if (longIntro) play("intro");
        }
        news(l);
        popT_ = l.note.empty() || l.note != said_ ? 0.f : popT_ + dt;
        said_ = l.note;
        const bool intro = stage_ == Stage::LongIntro || stage_ == Stage::ShortIntro;
        if (intro) {
            // viewblocker: 4.59 .. 6.52 s, or 0.01 .. 0.27 s
            const float u = t_ - .1f;
            shown_ = stage_ == Stage::LongIntro ? track(u, {{4.59f, 0}, {6.52f, 1}}) : track(u, {{.01f, 0}, {.27f, 1}});
            // (the original's cannot be hurried; here a button ends it)
            if (t_ >= (stage_ == Stage::LongIntro ? kLongReady : kShortReady) || (t_ > .5f && (down & (KEY_A | KEY_START | KEY_TOUCH)))) {
                stage_ = Stage::Open;
                shown_ = 1.f;
            }
        } else if (stage_ == Stage::Open) {
            if (l.starting) end(Lobby::Act::Start); else input(l, down, held, dt);
        } else {
            const float cut = stage_ == Stage::Starting ? kStartCut : 0.f;
            if (cut > 0.f && t_ - dt < cut && t_ >= cut) play("exit");
            over = t_ > cut + kCut + .2f;
        }
        at::setState(stage_ != Stage::Open ? "wait" : l.canStart && !l.address.empty() ? "ready" : "lobby");   // ready: everybody who came is
        C2D_TextBufClear(buf_);
        gfx::frameBegin();
        tape();
        const bool gone = stage_ == Stage::Leaving ? t_ > kCut : stage_ == Stage::Starting && t_ > kStartCut + kCut;   // black
        if (pages_ && !gone) {
            render(topPage_, [&] { top(1.f, 1.f); });
            render(lowPage_, [&] { bottom(l); });
        }
        hidden_ = gone;
        gfx::overlay("", 1.f, 0, 0.f);
        C2D_TargetClear(gfx::bottomTarget(), C2D_Color32(0, 0, 0, 255));
        C2D_SceneBegin(gfx::bottomTarget());
        if (pages_ && !gone) show(lowPage_, 1.f, 1.f);
        else if (!gone) bottom(l);
        gfx::frameEnd();
        if (const char* name = at::pendingShot()) {
            char path[160];
            std::snprintf(path, sizeof path, "sdmc:/br3ds/shots/%s.bin", name);
            gfx::captureScreens(path);
            at::shotDone();
        }
    }
    gfx::setTopDraw(nullptr);
    audio::stopAll();
    return over ? result_ : Lobby::Act::None;
}

} // namespace br::ui
