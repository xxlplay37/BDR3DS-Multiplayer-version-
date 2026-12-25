// The multiplayer table's bottom screen: your side of the table from straight above (as in the single-player game),
// everybody's items when stealing, and buttons where the original has its on-table arrows: the shotgun's targets, the
// jammer's keys. Taking an item from the briefcase is a touch anywhere (or A), without a prompt. Touch as in single-player: rest the stylus on an item to read it, keep it
// there to use it. The D-pad and A do the same.
#pragma once
#include <3ds.h>
#include <citro2d.h>

#include <string>
#include <vector>

#include "game/player_menu.h"
#include "game/table_flow.h"

namespace br::ui {

class TablePad {
public:
    ~TablePad() { exit(); }
    bool init();
    void exit();
    void build(const game::TableFlow& flow);         // once everybody sits
    game::TableFlow::Input input(const game::TableFlow& flow, u32 down, float dt);
    void prerender(game::TableFlow& flow);           // the 3D view: before the top screen's pass
    int menuInput(game::PlayerMenu& menu, u32 down);   // the button chosen, or -1; while the menu is open instead of input()
    void menuTop(const game::PlayerMenu& menu, float sx, float sy);   // its half of the top screen (gfx::setTopDraw)
    void draw(const game::TableFlow& flow, const game::PlayerMenu& menu, int secondsLeft, float dt, const char* devLine);
    // The item text of the original's screen (name and description), for the top screen.
    void itemTexts(const game::TableFlow& flow, std::vector<gfx::Text2D>& out) const;

private:
    using Prompt = game::TableFlow::Prompt;
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        bool hit(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
        float cx() const { return x + w * .5f; }
        float cy() const { return y + h * .5f; }
    };
    struct View { gfx::CameraView cam; uint32_t sig = 0; };
    struct Target { int value; Rect r; bool open; };   // value: what Input::choose gets
    void frame(View& v, const game::TableFlow& flow, float back, float front, float side);
    bool project(const View& v, const Vec3& p, float& x, float& y) const;
    Rect slotRect(const View& v, const game::TableFlow& flow, int seat, int slot) const;
    std::vector<Target> targets(const game::TableFlow& flow) const;
    uint32_t signature(const game::TableFlow& flow) const;
    void text(C2D_Font f, const char* s, float x, float y, float scale, u32 color, int align);
    void brackets(const Rect& r, u32 color, float t, float z = .55f);
    static Rect menuRect(const game::PlayerMenu& menu, int id);
    void drawMenu(const game::PlayerMenu& menu, const game::TableFlow& flow);
    float line(const char* s, float x, float y, float h, float alpha, int align = 0, float sx = 1.f, float sy = 1.f);

    C2D_Font dot_ = nullptr, steel_ = nullptr;
    C2D_TextBuf buf_ = nullptr;
    C2D_SpriteSheet bolt_ = nullptr, face_ = nullptr;
    C3D_Tex tex_ = {};
    bool texOk_ = false;
    int texView_ = -1;
    Tex3DS_SubTexture sub_ = {512, 256, 0.f, 1.f, 1.f, 0.f};
    View view_[2];             // your side, the whole table
    Rect slot_[2][game::kSeats][game::kGridSlots];
    Rect gun_;
    Prompt prompt_ = Prompt::None, last_ = Prompt::None;   // last_: still shown while it fades
    float fade_ = 0.f, t_ = 0.f, held_ = 0.f;
    int cursor_ = -1, press_ = -1, menuPress_ = -1;
    bool touching_ = false, keys_ = false;                 // keys_: the D-pad was used last
    int x_ = 0, y_ = 0, downX_ = 0, downY_ = 0;
    u64 rendered_ = 0;
};

} // namespace br::ui
