// Loads a packed scene and prints a summary; plays an animation to check tracks resolve.
#include <cstdio>
#include "engine/scene.h"
using namespace br;
int main(int argc, char** argv) {
    Scene s;
    std::string err;
    if (!s.load(argc > 1 ? argv[1] : "romfs/scenes/main.bsc", &err)) { std::printf("FAIL %s\n", err.c_str()); return 1; }
    int meshNodes = 0, tris = 0;
    for (int i = 0; i < s.nodeCount(); i++) {
        const Node& n = s.node(i);
        if (n.mesh >= 0) {
            meshNodes++;
            const Mesh& m = s.meshes()[n.mesh];
            for (int k = 0; k < m.surfaceCount; k++) tris += s.surfaces()[m.firstSurface + k].idxCount / 3;
        }
    }
    std::printf("nodes %d meshNodes %d tris(instanced) %d materials %zu players %d\n", s.nodeCount(), meshNodes, tris, s.materials().size(), s.playerCount());
    Node* cam = s.get("Camera");
    if (cam) std::printf("Camera fov %.1f pos %.3f %.3f %.3f\n", cam->fov, cam->world.origin().x, cam->world.origin().y, cam->world.origin().z);
    int calls = 0;
    s.onMethod = [&](const MethodCall& mc) { calls++; std::printf("  method %s on %s\n", mc.method, s.node(mc.node).path); };
    int p = s.player("tabletop parent/shotgun main parent/anim_shotgun main parent");
    std::printf("shotgun player %d len(player shoot self)=%.2f\n", p, s.animLength(p, "player shoot self"));
    s.play(p, "enemy eject shell_from player");
    for (int f = 0; f < 200; f++) s.update(1.f / 60);
    std::printf("method calls %d playing %d\n", calls, (int)s.isPlaying(p));
    std::printf("env adjust %d b %.2f c %.2f s %.2f\n", (int)s.envAdjust, s.envBrightness, s.envContrast, s.envSaturation);
    return 0;
}
