// The multiplayer lobby on both screens (mp_lobby.tscn): green terminal text on black. The original's one page is
// divided: who is at the table (or the half of the match settings not being edited) above, every button below.
#pragma once
#include <3ds.h>
#include <citro2d.h>

#include <functional>
#include <string>
#include <vector>

#include "game/lobby.h"
#include "game/table_data.h"

namespace br::ui {

class LobbyScreen {
public:
    ~LobbyScreen() { exit(); }
    bool init(const game::TableData& data);
    void exit();
    // Shows the lobby until a match is started (Start) or left (Exit). longIntro: the terminal starting up, as on the
    // first visit. None: the program is being closed.
    // each: called every frame, before anything is drawn (the network, and what the buttons asked for).
    game::Lobby::Act run(game::Lobby& lobby, bool longIntro, const std::function<void()>& each);

private:
    using Id = game::Lobby::Id;
    void input(game::Lobby& l, u32 down, u32 held, float dt);
    void act(game::Lobby& l, int id, bool minus, bool wrap);
    void sounds(const game::Lobby& l);
    void news(game::Lobby& l);
    void end(game::Lobby::Act a);
    int play(const char* name, float pitch = 1.f, bool loop = false);
    void bottom(const game::Lobby& l);
    void top(float sx, float sy);
    void bootText(float sx, float sy);
    float text(const char* s, float x, float y, float h, float alpha, int align = 0, float sx = 1.f, float sy = 1.f, float wide = .64f);
    void icon(int which, float x, float y, float size, float alpha, float sx = 1.f, float sy = 1.f);
    void popup(const game::Lobby& l);
    void box(float x, float y, float w, float h, float alpha, float sx = 1.f, float sy = 1.f);

    // a page drawn into a texture, with ever smaller copies of it to blur with
    struct Page {
        static constexpr int kLevels = 5;
        C3D_Tex tex[kLevels];
        C3D_RenderTarget* target[kLevels] = {};
        int w = 0, h = 0, made = 0;
        bool init(int width, int height);
        void exit();
        void strip(int level, float v0, float v1, float x, float y, float dw, float dh, const C2D_ImageTint& tint) const;
    };
    struct Tape { float res = 320.f, intensity = 0.f, mix = 0.f; };
    void tape();
    void render(Page& p, const std::function<void()>& what);
    void show(const Page& p, float sx, float sy);
    float noise(float x, float y) const;

    enum class Stage : uint8_t { LongIntro, ShortIntro, Open, Starting, Leaving };
    const game::TableData* data_ = nullptr;
    const game::Lobby* lobby_ = nullptr;
    C2D_Font font_ = nullptr;
    C2D_TextBuf buf_ = nullptr;
    C2D_SpriteSheet bolt_ = nullptr;
    enum { Globe, Door, Copy, Icons };
    C2D_SpriteSheet icon_[Icons] = {};
    std::string said_;                     // what the popup says, and for how long it has
    float popT_ = 0.f;
    Page topPage_, lowPage_;
    Tape tape_;
    std::vector<uint8_t> noise_;
    bool pages_ = false, hidden_ = false;
    Stage stage_ = Stage::Open;
    float t_ = 0.f, age_ = 0.f;            // since the stage began, since the lobby opened
    float heldFor_ = 0.f, next_ = 0.f;     // a number's button held down
    int touch_ = -1, music_ = 0;
    float shown_ = 0.f;                    // how far the page has come out of the dark
    game::Lobby::Act result_ = game::Lobby::Act::None;
};

} // namespace br::ui
