#pragma once
// The bottom screen: a top-down view of your side of the table, rendered from the real scene (lit, with
// the items in their slots), so the top screen stays clear for the dealer. It fades in when it's your
// move and to black during the camera moves, dialogue and the dealer's turn.
//   Your turn   tap an item to use it, hold it to read it (a CRT tooltip), tap or swipe up on the
//               shotgun's stock at the top edge to pick it up.
//   Placing     tap an empty slot (the free slots pulse).
//   Stealing    the dealer's side, tap the item to take (adrenaline).
//   Gun in hand DEALER (top) and YOU (bottom) over the dimmed table.
#include <3ds.h>
#include <citro2d.h>

#include <string>
#include <vector>

#include "game/flow.h"

namespace br::ui {

class Monitor {
public:
    // the grid slot being read with the stylus (kGridSlots: the shotgun), or -1: the top screen shows its name
    int touchSlot() const { return pressGun_ ? 8 : pressSlot_; }
    bool init();
    ~Monitor();   // its fonts, sheets and texture go with it
    // Frames the two top-down views from the table layout (after the flow is initialised).
    void buildViews(const game::Flow& flow);
    // Touch -> the flow's input. Call once per frame before Flow::update.
    void touch(const game::Flow& flow, game::Input& in, float dt);
    // Re-renders the table view if it changed (inside the frame), then draws the bottom screen.
    void draw(const game::Flow& flow, float dt, const char* devLine);
    // the bottom screen's 3D renders (table view, signature machine): call before the top screen's pass
    void prerender(const game::Flow& flow);
    void prerenderTitle(Scene& bg, const gfx::CameraView& cam, float black);
    // SPLIT TABLE: the top screen's camera over the dealer's half, its bottom edge on this screen's top edge
    gfx::CameraView splitTopCamera() const;

    // The title (MenuManager): START / OPTIONS / CREDITS / EXIT under the logo on the top screen.
    struct TitleMenu {
        int screen = 0;        // 0 main, 1 options (sub options select), 2 credits, 3 audio / video, 4 graphics
        int cursor = 0;
        float volume = 1.f;    // 0..1, steps of 0.1 as the original's slider
        float fade = 0.f;      // buttons fade in with the splash
        bool enabled = false;  // after the splash
        // "show credits": its length, when the backdrop starts to clear, and whether it starts over (v1.2.0) or
        // goes back to the main screen (v2.2.0's ReturnToLastScreen)
        float credLen = 70.f, credClear = 65.6f;
        bool credLoop = true;
    };
    enum class TitleAction { None, Start, StartDouble, Table, Exit, Volume, Settings, Move, Press, ResetProgress };
    // Input (D-pad/A/B and touch) and drawing of the bottom screen on the title. Returns what happened.
    // bg/bgCam: the menu scene seen just below the top screen's view (the shells fall through both)
    TitleAction title(TitleMenu& m, const std::vector<std::string>& credits, u32 down, float dt, const char* devLine,
                      Scene* bg = nullptr, const gfx::CameraView* bgCam = nullptr, float bgBlack = 0.f);

    // Heaven (heaven.tscn, after a true death): first the door (the original's bracket on the door, here a button),
    // then, once the white-out has come, RETRY and EXIT in black on white with the "<          >" cursor brackets.
    // The original draws them on the top screen; here they are the bottom screen's.
    struct HeavenMenu {
        int stage = 0;         // 0 waiting, 1 the door, 2 going through it, 3 retry / exit, 4 leaving
        int cursor = 0;        // 0 retry, 1 exit
        float doorFade = 0.f;  // the door button's fade
        float white = 0.f;     // the bottom screen whitening with the top's brightness
        float text = 0.f;      // RETRY / EXIT fading in (font_color 15.6 .. 18.7 s into "move")
    };
    enum class HeavenAction { None, Door, Retry, Exit, Move };
    HeavenAction heaven(HeavenMenu& m, u32 down, float dt, const char* devLine);

private:
    C2D_SpriteSheet hvSheet_[4] = {};   // heaven's words in OLDSSCH_: RETRY, EXIT, <, >
    bool hvTried_ = false;
    int heavenPress_ = -1;
    C2D_SpriteSheet optSheet_[5] = {};   // deck, monitor (windowed), monitor (fullscreen), bracket, bracket 2
    bool optTried_ = false;
    void drawOptImage(int i, float x, float y, float w, float h, float alpha);
    struct Rect {
        float x, y, w, h;
        bool hit(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    };
    struct View {
        gfx::CameraView cam;
        Rect slot[game::kGridSlots] = {};
        bool valid = false;
        unsigned sig = 0;
        float ground = 0.f;   // the table top's height under the view
    };
    bool project(const View& v, const Vec3& p, float& x, float& y) const;
    // the signature machine's keypad (the original's 8 x 4 layout) and its screen
    Rect keyRect(int k) const;          // k: 0..25 letters, 26 backspace, 27 enter
    int keyAt(int x, int y) const;
    void drawWaiver(const game::Flow& flow);
    // the signature machine itself, rendered on the bottom screen from straight above its face
    View machine_;
    // the double nothing machine: its YES / NO keys seen face on, rendered live like the signature machine
    View double_;
    Rect donBox_[2] = {};
    bool donOk_ = false, donShown_ = false;
    int donPress_ = -1;
    float donFade_ = 0.f;
    uint32_t donSig_ = 0;
    void frameDouble(const game::Flow& flow);
    // the bathroom CRT: its four keys face on, rendered like the double nothing machine
    View crt_;
    Rect crtBox_[4] = {};
    bool crtOk_ = false, crtShown_ = false;
    int crtPress_ = -1;
    float crtFade_ = 0.f;
    uint32_t crtSig_ = 0;
    void frameCrt(const game::Flow& flow);
    float crtBand_ = 104.f;   // the key strip's render above, the buttons below
    Rect crtButton(int k) const { float y = crtBand_ + 18.f; int s = k < 2 ? k : 2;   // three buttons: <, >, EXIT
        return {14.f + s * 100.f, y, 92.f, std::min(96.f, 228.f - y)}; }
    bool machineOk_ = false, machineShown_ = false, titleBg_ = false, machineReady_ = false;
    uint32_t machineSig_ = 0;   // what the machine texture shows (0: not the machine); re-rendered only on change
    uint32_t machineSignature(const game::Flow& flow) const;
    float keyX_[28] = {}, keyY_[28] = {}, keyR_ = 12.f;
    Rect keyBox_[28] = {};   // each key's collider mesh, projected (Backspace is wide, Enter tall)
    float letX_[6] = {}, letY_[6] = {}, letPx_ = 20.f;
    void frameMachine(const game::Flow& flow);
    int pressKey_ = -1;
    float keyFlash_[28] = {};
    float waiverFade_ = 0.f;
    float doorFade_ = 0.f;   // the intro's door button
    static constexpr float kDoorX = 90, kDoorY = 70, kDoorW = 140, kDoorH = 100;
    // with the pills offered (and for their YES / NO): two buttons side by side
    static Rect pairRect(int k) { return {k == 0 ? 22.f : 170.f, 70.f, 128.f, 100.f}; }
    // and with the CRT beside them: DOOR, PILLS, SCREEN in a row
    static Rect tripleRect(int k) { return {8.f + k * 104.f, 70.f, 96.f, 100.f}; }
    Rect choiceRect(const game::Flow& flow, int k) const;
    int pairPress_ = -1;
    float pillFade_ = 0.f;
    Rect menuRect(int i, int n) const;
    void frame(View& v, const game::Flow& flow, int side);
    unsigned signature(const game::Flow& flow, int side) const;
    int activeView(const game::Flow& flow) const;   // -1 = screen dark
    Rect gunRect(const game::Flow& flow) const;
    Rect targetButton(int which) const;            // 0 = you, 1 = dealer

    void drawText(C2D_Font font, const char* s, float x, float y, float scale, u32 color, int align);
    void drawTooltip(const game::Flow& flow, game::Item it, const Rect& near);
    void drawTooltipText(const char* name, const char* desc, const Rect& near);
    // SPLIT TABLE: the name and description as the original's item description lays them out (white, centred, a
    // shadow down-left, the name larger), along the bottom of this screen
    void drawDescStrip(const std::string& name, std::string desc);
    void drawFrame(const Rect& r, u32 color, float t);

    C2D_Font dot_ = nullptr, receipt_ = nullptr, steel_ = nullptr;
    // DEALER / YOU as the original's Label3Ds lie on the table, projected into the player's view
    struct Label { float x = 160, y = 120, px = 40; bool ok = false; };
    Label label_[2];          // 0 you, 1 dealer
    Rect gunBox_ = {0, 0, 0, 0};   // the shotgun's outline in the player's view
    void measureGun(const game::Flow& flow);
    C2D_TextBuf buf_ = nullptr;
    View view_[2];
    // one render texture shared by both views (VRAM is tight): re-rendered when the shown view changes
    C3D_Tex tex_ = {};
    bool texOk_ = false;
    int texView_ = -1;
    Tex3DS_SubTexture sub_ = {512, 256, 0.f, 1.f, 1.f, 0.f};
    float fade_ = 0.f;          // 0 black .. 1 table shown
    int shownView_ = 0;
    float t_ = 0.f;

    // touch
    bool wasTouching_ = false;
    bool resetArmed_ = false;   // OPTIONS > RESET PROGRESS pressed once: the next press confirms
    float resetDone_ = 0.f;     // seconds left showing PROGRESS RESET
    int downX_ = 0, downY_ = 0, lastX_ = 0, lastY_ = 0;
    int pressSlot_ = -1;        // item under the stylus since touch-down
    bool pressGun_ = false;
    float held_ = 0.f;          // seconds the stylus has been down
    bool inspecting_ = false;   // held past the inspect delay: release won't use the item
};

}  // namespace br::ui
