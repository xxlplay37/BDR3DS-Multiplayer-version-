// How a match begins and ends: the way from the street into the cellar (MP_IntroManager.gd) and the results over the
// club by day (MP_OutroManager.gd). Each has a scene of its own beside the room.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "game/table_flow.h"

namespace br::game {

static constexpr float kBeat = .39f;                 // MP_IntroManager.BpmHit
static constexpr const char* kTitles[6] = {"MP_UI MOST DAMAGE", "MP_UI MOST DEATHS", "MP_UI THE CHIMNEY",
                                           "MP_UI LEAST CAREFUL", "MP_UI MOST RESOURCEFUL", "MP_UI THE WEALTHIEST"};
static constexpr float kFireFor[6] = {.6f, .6f, .6f, .6f, .6f, 3.f};
static constexpr float kFireBig = .257f, kFireRest = .165917f;

bool TableFlow::loadEnds(const std::string& root, std::string* err) {
    outro_ = std::make_unique<Scene>();
    if (!outro_->load((root + "/scenes/outro.bsc").c_str(), err)) return false;
    outro_->update(0.f);
    if (skipIntro_) return true;
    outside_ = std::make_unique<Scene>();
    if (!outside_->load((root + "/scenes/outside.bsc").c_str(), err)) return false;
    for (int i = 0; i < outside_->nodeCount(); i++) if (std::strstr(outside_->node(i).name, "joined club")) nClub_.push_back(i);
    for (int i = 0; i < room_.nodeCount(); i++) if (std::strstr(room_.node(i).name, "joined street")) nStreet_.push_back(i);
    gfx::setBakedLights(data_.v("outside.moon"), data_.v("outside.moon_colour"), data_.v("outside.lamp"), data_.v("outside.lamp_colour"));
    outside_->update(0.f);
    return true;
}

// ------------------------------------------------------------------------------------------------------ the intro
void TableFlow::playIntro() {
    if (!outside_) {   // MainIntro_Skip
        seq_.wait(1.f);
        seq_.call([this] { music(0, true, false); lowPassIn(); blackTo(0.f, 0.f, 1.f); });
        seq_.wait(1.f);
        return;
    }
    // MP_IntroManager.SetupDancers: one after the other, two dances in turn
    static const int kOrder[21] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 19, 20, 21, 17, 18};
    for (int i = 0; i < 21; i++) {
        const int p = outside_->player("dancers parent/dancer export" + std::to_string(kOrder[i]) + "/animator_dancer");
        if (p >= 0) after(.1f * (i + 1), [this, p, i] { if (outside_) outside_->play(p, i & 1 ? "dance1" : "dance2"); });
    }
    seq_.wait(1.f);
    seq_.call([this] {
        stage_ = Stage::Street;
        stageT_ = beatT_ = 0.f;
        beats_ = -1;
        for (int n : nStreet_) room_.setVisible(n, false);
        outside_->play(outside_->player("standalone managers/global animations/intro animator"), "RESET");
        snd(-1, "exterior wind ambience");
        after(1.23f, [this] {
            beats_ = 0;
            beatT_ = kBeat;   // the first one now
            music(0, true, false);
            for (const char* n : {"interior vent loop", "fan loop high idle", "fan loop idle", "van engine idle"}) snd(-1, n);
            outside_->play(outside_->player("standalone managers/global animations/intro animator"), "global intro socket " + std::to_string(me_));
            blackTo(0.f, 0.f, 1.f);
            after(9.42f, [this] {
                fade(-1, "exterior wind ambience", 1.f, 0.f, 3.f, true);
                fade(-1, "van engine idle", 1.f, 0.f, 3.f, true);
                lowPassIn();
            });
            after(2.5f, [this] { if (outside_) outside_->play(outside_->player("exterior environment main/animator_hustler"), "hustler inspect vehicle loop"); });
        });
    });
    seq_.wait(16.73f);
    seq_.call([this] { leaveStreet(); });
    seq_.wait(.2f);
}

// The player's own camera again. The street's memory goes a few frames later: the GPU may still be drawing it.
void TableFlow::leaveStreet() {
    if (stage_ == Stage::Street) stage_ = Stage::Room;
    if (!outside_) return;
    for (int n : nStreet_) room_.setVisible(n, true);
    streetGone_ = 4;
}

// ------------------------------------------------------------------------------------------------------ the outro
void TableFlow::playOutro() {
    seq_.call([this] {
        leaveStreet();
        stage_ = Stage::Results;
        stageT_ = 0.f;
        looksHome_ = false;
        room_.envSaturation = saturation_;
        const char* plane = "exterior environment main/exterior environment parent/airplane/";
        outro_->play(outro_->player(std::string(plane) + "animator_airplane"), "fly");
        outro_->play(outro_->player(std::string(plane) + "animator_plane lights"), "airplane light");
        outro_->play(outro_->player("standalone managers/global animations/outro animator"), "show outro");
        blackTo(0.f, 6.f, -1.8f);
    });
    seq_.wait(5.f);
    seq_.call([this] { resultsShown_ = 0; resultsTypeT_ = 0.f; pivotT_ = 0.f; });
    seq_.wait(1.5f);
    for (int i = 0; i < 6; i++) {
        seq_.call([this] { sndResults("shell", 1.f); });
        seq_.wait(.15f);
    }
    seq_.wait(.3f);
    for (int i = 0; i < 6; i++) {
        if (i == 5) seq_.wait(.7f);
        seq_.call([this, i] {
            fireT_[i] = 0.f;
            sndResults("fire", i == 5 ? .2f : rnd(.95f, 1.f));
        });
        seq_.wait(.3f);
    }
    seq_.wait(2.f);
    seq_.call([this] { exitT_ = 0.f; count_ = 10.9f; });
    seq_.wait(1.5f);
    seq_.call([this] { counting_ = true; });
    seq_.until([this] { return count_ <= 1.f; });
    seq_.call([this] {
        counting_ = false;
        fade(-1, "music resolve", 1.f, 0.f, data_.n("speaker controller_music resolve.fadeDuration", 3.f), true);
        blackTo(1.f, 3.f, -1.8f);
    });
    seq_.wait(3.5f);
    seq_.call([this] { ended_ = true; });
}

void TableFlow::sndResults(const char* what, float pitch) {
    Sound x;
    x.seat = kOutroSpeakers;
    x.node = outro_->find(std::string("speaker results ") + what);
    x.sound = data_.s(std::string("results.") + what, rng_.range(0, 1000));
    x.pitch = pitch;
    if (x.node >= 0) sounds_.push_back(x);
}

// ------------------------------------------------------------------------------------------------------- each frame
void TableFlow::updateEnds(float dt) {
    if (streetGone_ > 0 && --streetGone_ == 0) outside_.reset();
    if (stage_ == Stage::Room) return;
    stageT_ += dt;
    if (stage_ == Stage::Street) {
        if (beats_ >= 0 && (beatT_ += dt) >= kBeat) {   // the club's lights: 300 at the beat, down to 25 in .2 s
            beatT_ -= kBeat;
            if (++beats_ < 7 || beats_ == 1) shakeT_ = data_.n("camera shaker global.duration", .2f);
        }
        const float light = beats_ < 1 ? 114.34f : lerpf(300.f, 25.f, clampf(beatT_ / .2f, 0.f, 1.f));
        for (int n : nClub_) outside_->node(n).tint = light / 300.f;
        gfx::setBakedFlicker(nWall_ >= 0 ? room_.node(nWall_).lightEnergy / 31.249f : 1.f);
        outside_->update(dt);
    } else {
        outro_->update(dt);
        pivotT_ += dt;
        if (resultsShown_ >= 0) {
            const int all = (int)std::string(text_("MP_UI MATCH RESULTS")).size();
            for (resultsTypeT_ -= dt; resultsTypeT_ <= 0.f && resultsShown_ < all; resultsTypeT_ += .07f) {
                resultsShown_++;
                sndResults("click", rnd(.4f, 1.f));
            }
        }
        for (float& t : fireT_) if (t >= 0.f) t += dt;
        if (exitT_ >= 0.f) exitT_ += dt;
        if (counting_) count_ -= dt * .7f;
    }
    shakeH_ = shakeV_ = 0.f;
    if (shakeT_ > 0.f) {
        const float by = data_.n("camera shaker global.intensity", .5f);
        shakeH_ = rnd(-.5f, .5f) * by;
        shakeV_ = rnd(-.5f, .5f) * by;
        shakeT_ -= dt;
    }
}

// What is drawn as the scene itself. From the grating down it is the room, with the street beside it.
Scene& TableFlow::stage() {
    if (stage_ == Stage::Results) return *outro_;
    return streetOnly() ? *outside_ : room_;
}
bool TableFlow::streetOnly() const { return stage_ == Stage::Street && stageT_ < 1.23f + 9.6f; }

bool TableFlow::stageCamera(gfx::CameraView& v) const {
    const Scene* s = stage_ == Stage::Street ? outside_.get() : stage_ == Stage::Results ? outro_.get() : nullptr;
    const int at = s ? s->find("global camera") : -1;
    if (at < 0) return false;
    const Node& n = s->node(at);
    float R[3][3];
    eulerYXZToBasis({0, 0, 0}, R);
    v.world = n.world * composeTRS({shakeH_, shakeV_, 0}, R, {1, 1, 1});
    v.fovDeg = n.fov;
    v.znear = n.znear;
    v.zfar = n.zfar;
    return true;
}

// The results' labels (mp_main.tscn, "match results ui"), all inside a control scaled by 1.06427.
void TableFlow::resultsTexts(std::vector<gfx::Text2D>& out) const {
    if (stage_ != Stage::Results) return;
    constexpr float kUi = 1.06427f;
    // The original's lines are 9 pixels apart on this screen, unreadable: they rest larger here, with the rows as far apart.
    constexpr float kRest = kFireRest * 1.85f, kRow = 38.f;
    auto swing = [&](float speed, float most) {   // there, back and there again in two seconds, eased (cubic keys)
        const float t = std::fmod(pivotT_ * speed, 2.f), w = t < 1.f ? t : 2.f - t;
        return most * (1.f - 2.f * (w * w * (3.f - 2.f * w)));
    };
    auto label = [&](const std::string& s, float px, float py, float ox, float oy, float scale) {   // a pivot, and the label from there
        gfx::Text2D t;
        std::snprintf(t.s, sizeof t.s, "%s", s.c_str());
        t.x = (px + ox) * kUi;
        t.y = (py + oy) * kUi;
        t.pivotX = -ox * kUi;
        t.pivotY = -oy * kUi;
        t.sx = t.sy = scale * kUi;
        t.px = 86.f;
        t.shadowX = -10.f;
        t.shadowY = 10.f;
        return t;
    };
    if (resultsShown_ > 0) {
        gfx::Text2D t = label(text_("MP_UI MATCH RESULTS"), 132.485f, 36.6448f, -105.485f, -13.6448f, .36f);
        t.rot = swing(.35f, .0523599f);
        t.chars = resultsShown_;
        out.push_back(t);
    }
    for (int i = 0; i < 6; i++) {
        if (fireT_[i] < 0.f) continue;
        const float c = godotEase(clampf(fireT_[i] / kFireFor[i], 0.f, 1.f), .4f);
        gfx::Text2D t = label(text_(kTitles[i]), 26.f, 72.f + kRow * i, 0.f, 0.f, lerpf(i == 5 ? kFireBig + .2f : kFireBig, kRest, c));
        t.dotsTo = 2000.f;   // (2273.77 in the original) the name begins 16 on
        const int who = results_.title[i];
        std::snprintf(t.tail, sizeof t.tail, "%s", who >= 0 && who < kSeats ? names_[who].c_str() : "N/A");
        out.push_back(t);
    }
    if (exitT_ >= 0.f) {
        char s[80], n[8];
        std::snprintf(n, sizeof n, counting_ ? "%02d" : "%d", (int)std::min(count_, 10.f));
        std::snprintf(s, sizeof s, "%s", text_("MP_UI EXITING IN").c_str());
        if (char* at = std::strstr(s, "%s")) {
            const std::string rest = at + 2;
            std::snprintf(at, sizeof s - (at - s), "%s%s", n, rest.c_str());
        }
        gfx::Text2D t = label(count_ <= 1.f ? text_("MP_UI EXITING FINAL") : std::string(s), 91.1421f, 72.f + kRow * 6.f + 24.f, -65.1421f, -7.13678f, kRest);
        t.rot = swing(.7f, -.0349066f);
        t.color = ((uint32_t)std::lround(255.f * clampf(exitT_ / 1.5f, 0.f, 1.f)) << 24) | 0xFFFFFFu;
        out.push_back(t);
    }
}

} // namespace br::game
