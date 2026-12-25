// The engine's AnimationPlayers against Godot's own: tools/godot/anim_ref.gd writes what Godot gives for every
// animated property of a scene at nine moments of every animation; the packed scene must give the same.
// Both come from the player's own game files, so a missing pair is skipped.
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>

#include "check.h"
#include "engine/scene.h"

namespace br {
void* gpuAlloc(size_t n) { return std::malloc(n); }
void gpuFree(void* p) { std::free(p); }
}
using namespace br;

static void compare(const char* scene, const char* ref) {
    FILE* f = std::fopen(ref, "r");
    Scene s;
    if (!f || !s.load(scene)) {
        if (f) std::fclose(f);
        std::printf("  (skipped: no %s or %s)\n", ref, scene);
        return;
    }
    char line[2048], player[600], anim[200], node[600], prop[40];
    std::string at;
    int seen = 0, skipped = 0;
    float worst = 0.f;
    while (std::fgets(line, sizeof line, f)) {
        float t, v[3] = {};
        if (std::sscanf(line, "%599[^\t]\t%199[^\t]\t%f\t%599[^\t]\t%39[^\t]\t%f %f %f", player, anim, &t, node, prop, v, v + 1, v + 2) < 6) continue;
        const int p = s.player(player), n = s.find(node);
        if (p < 0 || n < 0 || s.animLength(p, anim) <= 0.f) { skipped++; continue; }   // not in the packed scene
        const std::string key = std::string(player) + "\t" + anim + "\t" + std::to_string(t);
        if (key != at) {
            // (events on the way would start other animations; nothing listens here)
            at = key;
            s.play(p, anim);
            s.update(0.f);
            // a looping one is at its start again when it ends: a moment before
            const AnimPlayer& ap = s.animPlayer(p);
            const Animation& an = s.animations()[ap.current];
            if (an.loop && t >= an.length) t -= 1e-4f;
            if (t > 0.f) s.update(t / ap.speed);
        }
        const Node& nd = s.node(n);
        const std::string pr = prop;
        const float one[3] = {pr == "fov" ? nd.fov : nd.lightEnergy, 0, 0};
        const Vec3 xyz = pr == "position" ? nd.pos : pr == "rotation" ? nd.rot : nd.scl;
        const float got[3] = {pr == "fov" || pr == "light_energy" ? one[0] : xyz.x, xyz.y, xyz.z};
        const int w = pr == "fov" || pr == "light_energy" ? 1 : 3;
        float off = 0.f;
        for (int c = 0; c < w; c++) {
            float d = std::fabs(got[c] - v[c]);
            if (pr == "rotation") d = std::fabs(std::remainder(d, 2.f * kPi));   // a loop's end is its start, whole turns on
            off = std::max(off, d / std::max(1.f, std::fabs(v[c])));
        }
        worst = std::max(worst, off);
        seen++;
        CHECK(off < 2e-3f);
        if (off >= 2e-3f && g_fail < 12)
            std::printf("    %s | %s @%.3f | %s %s: %.4f %.4f %.4f, Godot %.4f %.4f %.4f\n", player, anim, t, node, prop, got[0], got[1], got[2], v[0], v[1], v[2]);
    }
    std::fclose(f);
    std::printf("  %s: %d values compared (%d not packed), worst difference %.5f\n", scene, seen, skipped, worst);
}

TEST(anim_main) { compare("romfs/scenes/main.bsc", "build/dumpmp/anim_main.txt"); }
TEST(anim_player) { compare("romfs/table/scenes/player.bsc", "build/dumpmp/anim_player.txt"); }
TEST(anim_room) { compare("romfs/table/scenes/room.bsc", "build/dumpmp/anim_room.txt"); }
