// Whole matches through the table's flow with the packed scenes: what it shows must agree with what everybody sees,
// nothing of the original's may be missing, and it must never stand still. Skipped without the packed game files.
#include <cmath>
#include <cstdio>
#include <set>

#include "check.h"
#include "game/table_session.h"
#include "game/table_flow.h"

using namespace br;
using namespace br::game;

// nothing is drawn here
namespace br::gfx {
void setBakedLights(Vec3, Vec3, Vec3, Vec3) {}
void setBakedFlicker(float) {}
}

static bool havePack() {
    FILE* f = std::fopen("romfs/table/scenes/player.bsc", "rb");
    if (f) std::fclose(f); else std::printf("  (skipped: no romfs/table)\n");
    return f != nullptr;
}

static void match(int bots, uint32_t seed, int rounds, bool lazy, bool full = false, bool skip = false) {
    Rng dice(seed);
    TableFlow flow;
    std::string err;
    CHECK(flow.init("romfs/table", seed, skip, &err));
    if (!err.empty()) { std::printf("  %s\n", err.c_str()); return; }
    uint32_t now = 1000;
    auto t = TableSession::host([&] { return dice.next(); }, "ME", bots, nullptr, now);
    net::Options o;
    o.table.rounds = rounds;
    if (full) for (auto& r : o.table.round) for (auto& l : r.loads) l = {4, 6, 8};   // as customized: all ten places
    o.timers = lazy;
    t->options(o);
    bool begun = false;
    int lines = 0;
    float still = 0.f, longest = 0.f, seconds = 0.f, thought = 0.f;
    TableFlow::Input in;
    std::set<int> asked;
    std::set<std::string> stages;
    std::set<std::string> silent;           // speakers told to play nothing
    for (int i = 0; i < 30 * 60 * 60 && !flow.ended(); i++) {
        now += 33;
        t->update(now);
        if (!begun) {
            if (t->canStart()) t->me().start();
            if (t->me().state() != net::Client::State::Match) continue;
            t->me().arrived();
            flow.begin(t->me().seat(), t->names(), t->me().view());
            begun = true;
        }
        // this console's player: at random, half a second for each choice; a lazy one often lets the time run out
        in = {};
        const auto p = flow.prompt();
        if (p != TableFlow::Prompt::None) {
            asked.insert((int)p);
            thought += .033f;
            in.hover = dice.range(0, 31);
            if (thought > .5f && !(lazy && dice.range(0, 400))) {
                thought = 0.f;
                in.take = true;
                in.choose = p == TableFlow::Prompt::Steal ? dice.range(0, 31) : p == TableFlow::Prompt::Turn ? dice.range(0, 8) : dice.range(0, 7);
                if (p == TableFlow::Prompt::Jammer) in.choose = flow.jamChoice() > 0 && flow.canAim((Dir)flow.jamChoice()) ? 0 : dice.range(1, 3);
            }
        }
        const bool before = flow.busy();
        flow.update(.033f, t->me(), in);
        for (auto& s : flow.takeSounds()) {
            float g = 0, pan = 0;
            flow.hear(s.seat, s.node, g, pan);
            CHECK(std::isfinite(g) && g >= 0.f && g < 40.f && std::fabs(pan) <= 1.f);
            if (s.kind == TableFlow::Sound::Play && s.sound < 0 && flow.speakers(s.seat).node(s.node).sound < 0) silent.insert(flow.speakers(s.seat).node(s.node).name);
        }
        seconds += .033f;
        if (flow.stageName()) stages.insert(flow.stageName());
        std::vector<gfx::Text2D> texts;
        flow.resultsTexts(texts);
        CHECK(!flow.atTable() || texts.empty());
        lines = std::max(lines, (int)texts.size());
        still = before ? still + .033f : 0.f;
        longest = std::max(longest, still);
        const Mat34 cam = flow.camera().world;
        CHECK(std::isfinite(cam.m[0][0]) && std::isfinite(cam.m[1][3]));
        // at rest, the table on screen is the table of the rules
        if (!flow.busy() && t->me().canAct() && flow.prompt() != TableFlow::Prompt::None) {
            const TableView& v = t->me().view();
            for (int s = 0; s < kSeats; s++) for (int k = 0; k < kGridSlots; k++) {
                if (s != t->me().seat() && v.phase == TPhase::Grab) continue;   // the others' hands are still at it
                CHECK(flow.itemAt(s, k) == v.seat[s].items[k]);
            }
        }
        if (g_fail > 12) return;
    }
    CHECK(flow.ended());
    std::set<std::string> miss(flow.data().missing().begin(), flow.data().missing().end());
    for (const std::string& m : miss) std::printf("  missing: %s\n", m.c_str());
    for (const std::string& m : silent) std::printf("  no sound: %s\n", m.c_str());
    CHECK(miss.empty() && silent.empty());
    CHECK(longest < 60.f);
    CHECK(stages.count("street") == (skip ? 0u : 1u) && stages.count("results") == 1 && lines == 8);   // the title, six awards, the count
    CHECK(asked.count((int)TableFlow::Prompt::Intake) && asked.count((int)TableFlow::Prompt::Place));
    std::printf("  %d bots: %.0f s of play, longest without a choice %.1f s, %d kinds of choice\n", bots, seconds, longest, (int)asked.size());
}

TEST(flow_match_four) { if (havePack()) match(3, 11, 3, false); }
TEST(flow_match_two) { if (havePack()) match(1, 5, 2, false); }
TEST(flow_match_full) { if (havePack()) match(3, 31, 1, false, true, true); }
TEST(flow_match_slow) { if (havePack()) match(2, 23, 1, true); }
