// BR3DS entry point: loads the table, runs the game flow, draws the top screen. The bottom screen is a
// text console for now (prompt, items, dev stats) until the bottom-screen UI lands.
#include <3ds.h>
#include <citro3d.h>

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <sys/stat.h>
#include <cctype>
#include <cstdlib>
#include <malloc.h>
#include <string>

#include "audio/audio.h"
#include "engine/scene.h"
#include "game/flow.h"
#include "gfx/renderer3d.h"
#include "ui/monitor.h"
#include "platform/autotest.h"
#include "platform/table_main.h"

using namespace br;

extern "C" {
// The regular heap is fixed and the linear heap takes the rest (libctru fills in a size left 0). The other way round
// (a fixed 76 MB linear heap) panicked in libctru's startup, before main, whenever the console started the game in a
// smaller memory mode (the first launch after installing): the memory check in main never got to say so.
// The game uses ~4 MB of regular heap in play (the scenes' records and the C++ data; their vertices go straight to
// the linear heap): 10 MB leaves room. The linear heap gets the rest: ~114 MB in the 124 MB mode, ~54 MB in 64 MB.
u32 __ctru_heap_size = 10 * 1024 * 1024;
}

namespace {

// dev tests (platform/autotest.h): a requested shot is saved once the frame is finished
void atAfterFrame() {
    if (const char* name = at::pendingShot()) {
        char path[160];
        std::snprintf(path, sizeof path, "sdmc:/br3ds/shots/%s.bin", name);
        gfx::captureScreens(path);
        at::shotDone();
    }
}

} // namespace

#if BR3DS_DEV
// "give set:debugLight=1" in a test script: a renderer setting (at the title and at the table)
static bool g_devHud = true;   // dev: the stats line on the bottom screen (set:hud=0 hides it, for screenshots)

static void devSetting(const std::string& g) {
    // double or nothing unlocked or not (the pills' save file): also given before the title
    if (g == "unlock") { mkdir("sdmc:/br3ds", 0777); if (FILE* f = std::fopen("sdmc:/br3ds/pills.dat", "wb")) std::fclose(f); }
    if (g == "lock") std::remove("sdmc:/br3ds/pills.dat");
    if (g.rfind("set:", 0) != 0) return;
    at::log("setting %s", g.c_str());
    std::string kv = g.substr(4); size_t eq = kv.find('=');
    std::string k = kv.substr(0, eq); float v = eq == std::string::npos ? 1.f : std::strtof(kv.c_str() + eq + 1, nullptr);
    gfx::Settings& gs = gfx::settings();
    if (k == "debugLight") gs.debugLight = v != 0;
    else if (k == "posterize") gs.posterize = v != 0;
    else if (k == "shadows") gs.shadows = v != 0;
    else if (k == "lighting") gs.lighting = v != 0;
    else if (k == "grading") gs.grading = v != 0;
    else if (k == "exposure") gs.exposure = v;
    else if (k == "fogScale") gs.fogScale = v;
    else if (k == "gainR") gs.gainR = v;
    else if (k == "gainG") gs.gainG = v;
    else if (k == "gainB") gs.gainB = v;
    else if (k == "cullBackfaces") gs.cullBackfaces = v != 0;
    else if (k == "cullOffBit") gs.cullOffBit = (int)v;
    else if (k == "slider") gs.sliderOverride = v;
    else if (k == "costDump") gs.costDump = true;
    else if (k == "dealerView") gs.dealerView = v != 0;
    else if (k == "antialias") gs.antialias = v != 0;
    else if (k == "shellLight") gs.shellLight = (int)v;
    else if (k == "shellSpec") gs.shellSpec = v;
    else if (k.size() == 5 && (k.compare(0, 4, "live") == 0 || k.compare(0, 4, "blnk") == 0) && k[4] >= '0' && k[4] <= '2')
        (k[0] == 'l' ? gs.shellLive : gs.shellBlank)[k[4] - '0'] = v;
    else if (k == "capGain") gs.shellCapGain = v;
    else if (k == "casing") gs.shellCasingShrink = v;
    else if (k == "hud") g_devHud = v != 0;
    else if (k == "cpuFacing") gs.cpuLitFacing = v;
}
#endif

// What outlives a change between the single-player game and the multiplayer table.
struct Shared {
    float volume = 1.f;          // the options' master volume
    bool lowMemory = false, texDrop = false;
    TableStart table;
};
enum class Next { Quit, Table };

static void clearFrames() {   // the GPU done with everything drawn so far: its textures and models may go
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C3D_FrameEnd(0);
}

// OptionsManager.SaveSettings
static void saveSettings(float volume) {
    mkdir("sdmc:/br3ds", 0777);
    if (FILE* f = std::fopen("sdmc:/br3ds/settings.txt", "w")) {
        const gfx::Settings& gs = gfx::settings();
        std::fprintf(f, "volume %.2f\nantialias %d\nshadows %d\ndepth %.2f\ndealerview %d\n", volume, gs.antialias ? 1 : 0,
                     !gs.shadows ? 0 : gs.shadowSoftness > 0.f ? 2 : 1, gs.stereoDepth, gs.dealerView ? 1 : 0);
        std::fclose(f);
    }
}

// The title and the single-player game, with their own textures and sounds. Ends when the player quits or goes to the
// multiplayer table, which needs the memory for its own.
static Next runGame(Shared& shared) {
    const bool lowMemory = shared.lowMemory;
    float& savedVolume = shared.volume;
    std::printf("BR3DS: loading...\n");
    u64 t0 = svcGetSystemTick();
#if BR3DS_DEV
    auto memStep = [](const char* what) {   // the regular and linear heaps after each load step
        struct mallinfo mi = mallinfo();
        at::log("mem %s heap %luK linear-free %luK", what, (unsigned long)(mi.uordblks / 1024), (unsigned long)(linearSpaceFree() / 1024));
    };
    memStep("start");
#endif
    gfx::loadTextures("romfs:/tex", lowMemory || shared.texDrop);
#if BR3DS_DEV
    memStep("textures");
#endif
    Scene table;
    std::string err;
    bool ok = table.load("romfs:/scenes/main.bsc", &err);
    game::Flow flow;
    bool devQuick = false;   // dev: SELECT on the title skips straight into the game
    game::Mode startMode = game::Mode::Main;   // START or DOUBLE OR NOTHING
#if BR3DS_DEV
    memStep("main.bsc");
#endif
    bool flowOk = ok && flow.init(table, "romfs:");
#if BR3DS_DEV
    memStep("flow");
#endif
    std::printf("load %s %.0f ms\n", ok ? (flowOk ? "ok" : "flow failed") : err.c_str(), (svcGetSystemTick() - t0) / (double)CPU_TICKS_PER_MSEC);
    if (!flowOk) {
        while (aptMainLoop()) {
            at::scan();
            if (at::down() & KEY_START) break;
            gspWaitForVBlank();
        }
        return Next::Quit;
    }
    audio::init(lowMemory);
#if BR3DS_DEV
    memStep("audio");
#endif
    // A speaker node plays one sound at a time, as a Godot AudioStreamPlayer does: play() restarts it. Speakers
    // with max_polyphony > 1 (most effect speakers) let the earlier sound ring on under the new one.
    std::vector<int> nodeVoice(table.nodeCount(), 0);
    std::vector<char> nodePoly(table.nodeCount(), 0);
    for (const std::string& path : flow.layout().polyphonic) {
        int n = table.find(path);
        if (n >= 0) nodePoly[n] = 1;
    }
    struct SpeakerFade {
        int node, handle; float from, to, t, dur;
        float level() const { return from + (to - from) * std::min(1.f, t / dur); }
    };
    std::vector<SpeakerFade> fades;
    auto speak = [&](int node, int sound, float pitch, float start, float endTrim) {
        if (node < 0 || sound < 0) return 0;
        const Node& n = table.node(node);
        if (!nodePoly[node]) audio::stop(nodeVoice[node]);
        nodeVoice[node] = audio::play(sound, audio::dbToGain(n.volumeDb), n.pitch * pitch, audio::loops(sound), start, endTrim);
        return nodeVoice[node];
    };
    auto nodeSound = [&](int node, float pitch, float start) {
        return node >= 0 ? speak(node, table.node(node).sound, pitch, start, 0.f) : 0;
    };
    // animation audio tracks: the clip (with its offsets) through the track's speaker node
    table.onAudio = [&](int node, int sound, float start, float endTrim) { speak(node, sound, 1.f, start, endTrim); };
    // autoplaying speakers: the room's ambience and hums
    for (int i = 0; i < table.nodeCount(); i++) {
        const Node& n = table.node(i);
        if (n.autoplay && n.sound >= 0 && n.visibleInTree) nodeSound(i, 1.f, 0.f);
    }
    int musicHandle = 0, musicSound = -1;
    bool musicMuted = false;
    float musicLp = -1.f, musicGain = -1.f;
    ui::Monitor monitor;
    monitor.init();
    monitor.buildViews(flow);
    flow.setSplitCamera(monitor.splitTopCamera());

    // what the table's frames leave with the renderer, which draws it over any scene: the props, smoke, labels, blood
    // and brightness of the last frame would show on the title and in heaven
    auto clearTableDraws = [&]() {
        gfx::setProps(nullptr);
        gfx::setPuffs(nullptr);
        gfx::setTopLabels(nullptr);
        gfx::setTexts2D(nullptr);
        gfx::setSplatter(-1, 0.f);
        gfx::setBrightness(1.f);
        for (int& v : nodeVoice) v = 0;   // (audio::stopAll has ended them)
        fades.clear();
    };

    // ---- the title (menu.tscn): the logo between the two shell waterfalls on the top screen, the menu
    // buttons on the bottom. MenuManager.Intro: the splash after 0.5 s with the music; Start: the lights
    // die over 4 s ("snap") with the start sound, then the table.
title:   // the ending's exit comes back here (EndingManager.ExitGame -> menu.tscn)
    devQuick = false;   // the dev shortcut is for one start: left set, every later START skipped the intro too
    Scene menu;
    bool menuOk = menu.load("romfs:/scenes/menu.bsc", &err);
    if (menuOk) {
        std::vector<int> menuVoice(menu.nodeCount(), 0);
        auto menuSound = [&](const char* path) {
            int n = menu.find(path);
            if (n < 0 || menu.node(n).sound < 0) return;
            const Node& nd = menu.node(n);
            audio::stop(menuVoice[n]);
            menuVoice[n] = audio::play(nd.sound, audio::dbToGain(nd.volumeDb), nd.pitch, audio::loops(nd.sound));
        };
        auto menuSfx = [&](const char* path, float pitch) {
            int n = menu.find(path);
            if (n >= 0 && menu.node(n).sound >= 0)
                audio::play(menu.node(n).sound, audio::dbToGain(menu.node(n).volumeDb), menu.node(n).pitch * pitch, false);
        };
        menu.onAudio = [&](int node, int sound, float start, float endTrim) {
            audio::stop(menuVoice[node]);
            menuVoice[node] = audio::play(sound, audio::dbToGain(menu.node(node).volumeDb), menu.node(node).pitch, audio::loops(sound), start, endTrim);
        };
        gfx::CameraView mcam;
        int camNode = menu.find("Camera");
        menu.updateTransforms();
        if (camNode >= 0) mcam.world = menu.node(camNode).world;
        mcam.fovDeg = 54.f;
        // the bottom screen looks on down from the same place: pitched down one view height
        gfx::CameraView bcam = mcam;
        {
            float a = -deg2rad(54.f) * 0.98f, c = std::cos(a), s = std::sin(a);
            Mat34 w = mcam.world;
            for (int r = 0; r < 3; r++) {
                float y = w.m[r][1], z = w.m[r][2];
                bcam.world.m[r][1] = y * c + z * s;
                bcam.world.m[r][2] = -y * s + z * c;
            }
        }
        int pIntro = menu.player("animator_intro");
        int nTitle = menu.find("title");
        if (nTitle >= 0 && camNode >= 0) {
            // the logo centred in the narrower 3DS view and a little larger, at the same depth
            const Mat34& cw = menu.node(camNode).world;
            Vec3 co = cw.origin(), fwd = cw.xform({0, 0, -1}) - co;
            Vec3 tp = menu.node(nTitle).world.origin() - co;
            float d = tp.x * fwd.x + tp.y * fwd.y + tp.z * fwd.z;
            // brought nearer (in front of the waterfalls), scaled so it reads 1.25x its original size
            const float near = 0.7f, grow = 1.25f * near;
            d *= near;
            menu.setPosition(nTitle, {co.x + fwd.x * d, co.y + fwd.y * d, co.z + fwd.z * d});
            Node& tn = const_cast<Node&>(menu.node(nTitle));
            tn.scl = {tn.scl.x * grow, tn.scl.y * grow, tn.scl.z * grow};
            menu.touch(nTitle);
            menu.updateTransforms();
        }
        std::vector<std::string> credits;   // data/credits.txt (tools/pack.py export_credits), a line each
        ui::Monitor::TitleMenu tm;
        if (FILE* f = std::fopen("romfs:/data/credits.txt", "rb")) {
            char buf[256];
            int loops = 1;
            if (std::fgets(buf, sizeof buf, f) && std::sscanf(buf, "scroll %f %f %d", &tm.credLen, &tm.credClear, &loops) == 3)
                tm.credLoop = loops != 0;
            while (std::fgets(buf, sizeof buf, f)) {
                size_t n = std::strcspn(buf, "\r\n");
                credits.emplace_back(buf, n);
            }
            std::fclose(f);
        }
        tm.volume = savedVolume;
        audio::setMaster(savedVolume);
        float tt = 0.f, leaving = -1.f;
        bool exiting = false, introOn = false, toTable = false;
        u64 tl = svcGetSystemTick();
        while (aptMainLoop()) {
            at::scan();
            at::setState("title");
            u32 down = at::down();
            u64 now = svcGetSystemTick();
            float dt = std::min(0.1f, (float)((now - tl) / (double)SYSCLOCK_ARM11));
            tl = now;
            tt += dt;
            if (!introOn && tt >= 0.5f) {
                introOn = true;
                menuSound("speaker_music");
                menu.play(pIntro, "splash screen");
            }
            // the view blocker: black, then the title fades in over 4.6 s (the splash's last fade)
            float black = tt < 0.5f ? 1.f : std::clamp(1.f - (tt - 0.5f) / 4.6f, 0.f, 1.f);
            tm.enabled = leaving < 0.f && tt > 3.f;
            tm.fade = leaving < 0.f ? std::clamp((tt - 1.5f) / 2.f, 0.f, 1.f) : std::max(0.f, 1.f - leaving * 4.f);
            if (leaving >= 0.f) {
                leaving += dt;
                black = exiting ? 1.f : std::clamp((leaving - 3.6f) / 0.4f, 0.f, 1.f);
            }
            if (nTitle >= 0) {
                // hidden as MenuManager does, but through transparency: toggling its visibility changes the
                // 3D pass in a way that leaves citro2d's glyphs as solid boxes
                bool show = tm.screen != 2 && !(leaving >= 0.f && !exiting);
                const_cast<Node&>(menu.node(nTitle)).transparency = show ? 0.f : 1.f;
            }
#if BR3DS_DEV
            if (at::active()) for (std::string g = at::takeGive(); !g.empty(); g = at::takeGive()) devSetting(g);
#endif
            menu.update(dt);
            gfx::frameBegin();
            monitor.prerenderTitle(menu, bcam, black);
            gfx::drawTop(menu, mcam);
            gfx::overlay("", black, 0, 0.f);
            char devLine[160] = "";
#if BR3DS_DEV
            std::snprintf(devLine, sizeof devLine, "title t%.1f snd %d/%d lin %luK vram %luK", tt, audio::status().resident, audio::status().sounds,
                          (unsigned long)(linearSpaceFree() / 1024), (unsigned long)(vramSpaceFree() / 1024));
#endif
            ui::Monitor::TitleAction a = monitor.title(tm, credits, down, dt, devLine, &menu, &bcam, black);
            gfx::frameEnd();
        atAfterFrame();
            if (a == ui::Monitor::TitleAction::Move) menuSfx("speaker_hover", 1.f);
            if (a == ui::Monitor::TitleAction::Press || a == ui::Monitor::TitleAction::Volume) menuSfx("speaker_press", 1.f);
            if (a == ui::Monitor::TitleAction::Settings) menuSfx("speaker_press", 1.f);
            if (a == ui::Monitor::TitleAction::Volume) audio::setMaster(tm.volume);
            if (a == ui::Monitor::TitleAction::ResetProgress) {
                // OPTIONS > RESET PROGRESS: double or nothing locked again, the one-time scare back, the bathroom
                // CRT's lifetime stats cleared. Settings are kept.
                std::remove("sdmc:/br3ds/pills.dat");
                std::remove("sdmc:/br3ds/god.dat");
                std::remove("sdmc:/br3ds/playerstats.dat");
                menuSfx("speaker_press", 1.f);
            }
            if (a == ui::Monitor::TitleAction::Volume || a == ui::Monitor::TitleAction::Settings) {
                savedVolume = tm.volume;
                saveSettings(savedVolume);
            }
            if (a == ui::Monitor::TitleAction::Start || a == ui::Monitor::TitleAction::StartDouble) {
                startMode = a == ui::Monitor::TitleAction::StartDouble ? game::Mode::DoubleOrNothing : game::Mode::Main;
                leaving = 0.f;
                for (int& v : menuVoice) { audio::stop(v); v = 0; }
                menu.play(pIntro, "snap");
                menuSound("speaker_start main");
            }
            if (a == ui::Monitor::TitleAction::Table) {   // the same way out as START
                toTable = true;
                leaving = 0.f;
                for (int& v : menuVoice) { audio::stop(v); v = 0; }
                menu.play(pIntro, "snap");
                menuSound("speaker_start main");
            }
            if (a == ui::Monitor::TitleAction::Exit) {
                leaving = 0.f;
                exiting = true;
                for (int& v : menuVoice) { audio::stop(v); v = 0; }
                menu.play(pIntro, "snap2");
            }
            if (leaving >= (exiting ? 0.3f : 4.f)) break;
#if BR3DS_DEV
            // dev: SELECT on the title goes straight into the game, the waiver already signed
            if (down & KEY_SELECT) { devQuick = true; for (int& v : menuVoice) { audio::stop(v); v = 0; } break; }
#endif
        }
        if (exiting || !aptMainLoop()) return Next::Quit;
        if (toTable) {
            audio::stopAll();
            clearTableDraws();
            clearFrames();
            return Next::Table;
        }
    }

    // ---- heaven.tscn (HeavenManager), after a true death: black for 1 s, then the music and the camera's pan down
    // onto the doors; 11.1 s later the door can be chosen ("move": the doors open, the flight into the white-out,
    // DEAD fading in); 15.6 s on, RETRY and EXIT (here on the bottom screen). Either fades to black over 3.12 s:
    // RETRY goes back to the table (death.tscn -> main.tscn), EXIT quits. Returns false to quit.
    auto runHeaven = [&]() -> bool {
        clearTableDraws();
        Scene hv;
        if (!hv.load("romfs:/scenes/heaven.bsc", &err)) return true;
        std::vector<int> hvVoice(hv.nodeCount(), 0);
        auto hvSound = [&](const char* path) -> int {
            int n = hv.find(path);
            if (n < 0 || hv.node(n).sound < 0) return 0;
            const Node& nd = hv.node(n);
            audio::stop(hvVoice[n]);
            return hvVoice[n] = audio::play(nd.sound, audio::dbToGain(nd.volumeDb), nd.pitch, audio::loops(nd.sound));
        };
        hv.onAudio = [&](int node, int sound, float start, float endTrim) {
            audio::stop(hvVoice[node]);
            hvVoice[node] = audio::play(sound, audio::dbToGain(hv.node(node).volumeDb), hv.node(node).pitch, audio::loops(sound), start, endTrim);
        };
        int camNode = hv.find("Camera");
        int pCam = hv.player("animation parent/animator_camera");
        int nBracket = hv.find("bracket selection 3d_door heaven");
        if (nBracket < 0) nBracket = hv.find("MeshInstance3D");   // v2.2.0's scene
        if (nBracket >= 0) hv.setVisible(nBracket, false);
        // v2.2.0's GPUParticles3D ("temp particle1"): black specks blown along the walkway. 1000 at a time in a box
        // around the emitter, each living 1 s from 3.7 m/s within 45 degrees of +x, pulled 28 m/s2 towards -x
        const int nAsh = hv.find("GPUParticles3D");
        const bool ash = nAsh >= 0 && hv.node(nAsh).emitting;
        std::vector<gfx::Speck> specks;
        float ashT = 0.f;
        // the floor: two 150 m triangles reaching behind the camera, which the PICA's culling (decided before its
        // near clip) turns around; a flat floor costs nothing drawn double-sided
        for (const char* fp : {"heaven1/Plane", "heaven1/Plane2"}) {
            int fn = hv.find(fp);
            if (fn >= 0 && hv.node(fn).matOverride >= 0) hv.materials()[hv.node(fn).matOverride].flags |= br::fmt::MF_CULL_NONE;
        }
        gfx::CameraView hcam;
        hcam.fovDeg = 65.5f;
        hcam.znear = 0.1f;
        hcam.zfar = 400.f;   // the whole heaven set; keeps the fog LUT's steps short (about 3 m)
        ui::Monitor::HeavenMenu hm;
        float t = 0.f, flyT = -1.f, leaveT = -1.f, panT = -1.f;
        bool retry = true;
        u64 tl = svcGetSystemTick();
        while (aptMainLoop()) {
            at::scan();
            at::setState(hm.stage == 1 ? "heavendoor" : hm.stage == 3 ? "heaven" : "heavenbusy");
            u32 down = at::down();
            u64 now = svcGetSystemTick();
            float dt = std::min(0.1f, (float)((now - tl) / (double)SYSCLOCK_ARM11));
            tl = now;
            t += dt;
            if (panT < 0.f && t >= 1.f) {   // BeginLoop
                panT = 0.f;
                hvSound("speaker_music");
                hv.play(pCam, "camera pan down");
            }
            if (panT >= 0.f && flyT < 0.f) {
                panT += dt;
                if (panT >= 10.8f && panT - dt < 10.8f) hv.play(pCam, "camera idle");   // animator.queue
                if (hm.stage == 0 && panT >= 11.1f) {
                    hm.stage = 1;
                    if (nBracket >= 0) hv.setVisible(nBracket, true);
                    hvSound("show cursor");
                }
            }
            if (flyT >= 0.f) {
                flyT += dt;
                // "move": DEAD's modulate 13.6 .. 18.7 s, RETRY / EXIT font_color 15.6 .. 18.7 s, buttons at 15.6 s
                hm.text = std::clamp((flyT - 15.6f) / 3.1f, 0.f, 1.f);
                if (hm.stage == 2 && flyT >= 15.6f) { hm.stage = 3; hvSound("show cursor"); }
            }
            // the bottom screen whitens with the top's brightness (adjustment_brightness 1.26 .. 8)
            hm.white = std::clamp((hv.envBrightness - 1.26f) / (4.f - 1.26f), 0.f, 1.f);
            float black = t < 1.f ? 1.f : 0.f;
            if (leaveT >= 0.f) {
                leaveT += dt;
                black = std::clamp((leaveT - 1.6f) / 1.5f, 0.f, 1.f);   // "fade out": the view blocker 1.6 .. 3.1 s
                hm.text = 0.f;
            }
            hv.update(dt);
            if (camNode >= 0) hcam.world = hv.node(camNode).world;
            static std::vector<gfx::TopSprite> sprites;
            sprites.clear();
            if (flyT >= 13.5f && leaveT < 0.f) {
                // "you are dead" (misc/you are dead.png at 0.23132, x 328 of the 960 view, top 40): its letters, cropped
                // by the pack, span y 86.7 .. 264.6 there; faded in over 13.5 .. 18.7 s
                gfx::TopSprite d;
                d.t3x = "romfs:/ui/hv_dead.t3x";
                d.x = 200.f; d.y = 86.7f * 240.f / 540.f; d.h = (264.6f - 86.7f) * 240.f / 540.f;
                d.color = ((u32)std::lround(255.f * std::clamp((flyT - 13.5f) / 5.2f, 0.f, 1.f)) << 24);
                sprites.push_back(d);
            }
            gfx::setTopSprites(&sprites);
            // "move" drives adjustment_brightness 1.26 -> 8 over its last 7 s: the view burns out to white
            if (ash) {
                ashT += dt;
                specks.clear();
                const Vec3 c = hv.node(nAsh).world.origin();
                for (u32 i = 0; i < 1000; i++) {
                    float life = ashT + i / 1000.f;
                    u32 h = i * 7919u + (u32)life * 104729u;   // a new place and heading each life
                    auto rnd = [&h] {
                        h ^= h << 13; h ^= h >> 17; h ^= h << 5;
                        return (h & 0xFFFF) / 65536.f;
                    };
                    h |= 1u;
                    rnd();
                    Vec3 p{c.x + (rnd() * 2.f - 1.f) * 4.245f, c.y + (rnd() * 2.f - 1.f) * 33.74f, c.z + (rnd() * 2.f - 1.f) * 58.1f};
                    float yaw = (rnd() - 0.5f) * 1.5708f, pitch = (rnd() - 0.5f) * 1.5708f, a = life - std::floor(life);
                    p.x += 3.7f * std::cos(yaw) * std::cos(pitch) * a - 13.98f * a * a;
                    p.y += 3.7f * std::sin(pitch) * a;
                    p.z += 3.7f * std::sin(yaw) * std::cos(pitch) * a;
                    if (p.y > -0.3f) specks.push_back({p, 0.1f});   // the floor hides the rest
                }
                gfx::setSpecks(&specks, 0xFF000000u);
            }
            gfx::setWhiteout(std::pow(std::clamp((hv.envBrightness - 1.26f) / (8.f - 1.26f), 0.f, 1.f), 0.6f));
            gfx::frameBegin();
            gfx::drawTop(hv, hcam);
            gfx::overlay("", black, 0, 0.f);
            char devLine[160] = "";
#if BR3DS_DEV
            std::snprintf(devLine, sizeof devLine, "heaven t%.1f fly %.1f st%d br %.2f", t, flyT, hm.stage, hv.envBrightness);
#endif
            ui::Monitor::HeavenAction a = monitor.heaven(hm, leaveT >= 0.f ? 0u : down, dt, devLine);
            gfx::frameEnd();
            atAfterFrame();
            if (a == ui::Monitor::HeavenAction::Door) {   // HeavenManager.Fly
                hm.stage = 2;
                if (nBracket >= 0) hv.setVisible(nBracket, false);
                hv.play(pCam, "move");
                flyT = 0.f;
            }
            if (a == ui::Monitor::HeavenAction::Move) hvSound("show cursor");
            if (a == ui::Monitor::HeavenAction::Retry || a == ui::Monitor::HeavenAction::Exit) {   // Button_Main
                retry = a == ui::Monitor::HeavenAction::Retry;
                hm.stage = 4;
                for (int& v : hvVoice) { audio::stop(v); v = 0; }
                hvSound("speaker_button");
                leaveT = 0.f;
            }
            if (leaveT >= 3.12f) break;
        }
        for (int& v : hvVoice) { audio::stop(v); v = 0; }
        gfx::setTopSprites(nullptr);
        gfx::setSpecks(nullptr);
        gfx::setWhiteout(0.f);
        return retry && aptMainLoop();
    };
    auto startAmbience = [&]() {
        for (int i = 0; i < table.nodeCount(); i++) {
            const Node& n = table.node(i);
            if (n.autoplay && n.sound >= 0 && n.visibleInTree) nodeSound(i, 1.f, 0.f);
        }
    };

    flow.newRun();   // from the title: a fresh save, as MenuManager.Start's ClearSave
    if (devQuick) flow.devSigned();
    flow.begin(startMode, (uint32_t)osGetTime());
    float intoGame = 1.f;   // the view blocker fading out of black into the game (1.2 s)
    gfx::setProps(&flow.props());
    gfx::setPuffs(&flow.puffs());

    // what the labels and the music were last given (the textures are new each time this starts)
    std::string shownName;
    int shownPunched = 0;
    float musicPitch = 1.f;
    int typedSerial = -1;
    float typedTime = 0.f;
    bool devCam = false;
    int devSock = 0;
#if BR3DS_DEV
    // GPU benchmark ("give bench", tools/tests/gpubench.txt; run on the console): camera sockets x GPU settings,
    // each held 1.5 s, the last 1 s averaged: the measured GPU time beside the work counters, one CSV line each,
    // into sdmc:/br3ds/gpubench.csv for tools/gpufit.py
    struct Bench {
        bool on = false;
        int step = 0;
        float t = 0;
        int frames = 0;
        double gpu = 0, cpu = 0, est = 0, f[gfx::GF_COUNT] = {};
        gfx::Settings saved;
        FILE* out = nullptr;
    } bench;
    constexpr int kBenchCfgs = 12, kBenchSocks = 4;
#endif
    int frame = 0;
    u64 last = svcGetSystemTick();
    float exitAllowT = 0.f, exitHoldT = 0.f, exitLabelT = -1.f;   // hold START to exit (ExitManager)
    bool toMenu = false;
    while (aptMainLoop()) {
        at::scan();
        u32 down = at::down();
        u32 held = at::held();
        if ((down & KEY_START) && (held & KEY_SELECT)) break;
        game::Input in;
        in.a = down & KEY_A; in.b = down & KEY_B; in.x = down & KEY_X; in.y = down & KEY_Y;
        in.l = down & KEY_L; in.r = down & KEY_R; in.start = down & KEY_START; in.select = down & KEY_SELECT;
        in.up = down & KEY_DUP; in.down = down & KEY_DDOWN; in.left = down & KEY_DLEFT; in.right = down & KEY_DRIGHT;
#if BR3DS_DEV
        // dev: SELECT toggles the free socket camera (L/R cycle), ZR held = 4x speed
        if (down & KEY_SELECT) devCam = !devCam;
        if (devCam) {
            int n = (int)flow.layout().sockets.size();
            if (down & KEY_R) devSock = (devSock + 1) % n;
            if (down & KEY_L) devSock = (devSock + n - 1) % n;
            if (down & KEY_Y) gfx::settings().debugLight = !gfx::settings().debugLight;
            if (down & KEY_X) gfx::settings().antialias = !gfx::settings().antialias;
            in = game::Input{};
        }
        flow.speed = (held & KEY_ZR) ? 4.f : 1.f;
        // dev: Y gives the player a handsaw (testing the saw / regrow)
        if (!devCam && (down & KEY_Y) && (held & KEY_L)) flow.devLethal();   // dev: L+Y sets up the killing shot
        else if (!devCam && (down & KEY_Y)) flow.devGive(game::Item::Handsaw);
        if (!devCam && (down & KEY_ZL)) flow.devFire();
        if (at::active()) flow.speed = at::speed();
        for (std::string g = at::takeGive(); !g.empty(); g = at::takeGive())   // test scripts: "give beer", "give burner_phone"
            if (std::replace(g.begin(), g.end(), '_', ' '), true) {
                bool dealer = g[0] == '@';   // "givedealer"
                if (dealer) g.erase(0, 1);
                if (g == "die") flow.devDie();
                if (g == "lastshell") flow.devLastShell();
                if (g == "cuffend") flow.devCuffEnd();
                if (g == "cuffme") flow.devCuffMe();
                if (g == "dealerlast") flow.devDealerLast();
                if (g.rfind("use:", 0) == 0)
                    for (int k = 1; k < game::kItemCount; k++)
                        if (g.substr(4) == game::itemName((game::Item)k)) flow.devUse((game::Item)k);
                if (g == "liveshell") flow.devLiveShell();
                if (g == "ending") flow.devEnding();
                if (g == "double") flow.devDouble();
                if (g == "final") flow.devFinal();
                if (g == "wire") flow.devWire(0);
                if (g == "wiredealer") flow.devWire(1);
                if (g == "heaven") flow.devHeaven();
                if (g.rfind("name:", 0) == 0) flow.devName(g.substr(5));
                if (g == "sawkill") flow.devSawKill();
    if (g == "spook") flow.devSpook();
                if (g == "bench" && !bench.on) {
                    bench = Bench{};
                    bench.on = true;
                    bench.saved = gfx::settings();
                    bench.out = std::fopen("sdmc:/br3ds/gpubench.csv", "w");
                    if (bench.out) {
                        std::fputs("sock,aa,shadows,soft,lighting,gpu_ms,cpu_ms,est_ms", bench.out);
                        for (int k = 0; k < gfx::GF_COUNT; k++) std::fprintf(bench.out, ",f%d", k);
                        std::fputs("\n", bench.out);
                    }
                }
                if (g == "unlock") { mkdir("sdmc:/br3ds", 0777); if (FILE* f = std::fopen("sdmc:/br3ds/pills.dat", "wb")) std::fclose(f); }
                if (g == "lock") std::remove("sdmc:/br3ds/pills.dat");
                if (g == "medgood" || g == "medbad") flow.rulesMut().forceMed_ = g == "medgood" ? 1 : 0;
                devSetting(g);
                for (int k = 1; k < game::kItemCount; k++)
                    if (g == game::itemName((game::Item)k)) flow.devGive((game::Item)k, dealer ? game::Side::Dealer : game::Side::Player);
            }
        if (bench.on) {
            // this step's settings and camera
            int n = (int)flow.layout().sockets.size();
            int cfg = bench.step % kBenchCfgs, sk = bench.step / kBenchCfgs;
            gfx::Settings& gs = gfx::settings();
            gs = bench.saved;
            gs.antialias = cfg & 1;
            int sh = (cfg >> 1) % 3;   // 0 off, 1 hard (one pass), 2 soft
            gs.shadows = sh != 0;
            gs.shadowSoftness = sh == 2 ? 1.f : 0.f;
            gs.lighting = cfg < 6;
            devCam = true;
            devSock = (sk * n) / kBenchSocks;
        }
        if (!devCam && (down & KEY_X) && (held & KEY_R)) musicMuted = !musicMuted;   // dev: R+X mutes the music
        // dev: L+R together jumps to the next batch
        if ((held & KEY_L) && (held & KEY_R) && ((down & KEY_L) || (down & KEY_R))) flow.devJumpBatch((flow.rules().batch() + 1) % 3);
#endif
        u64 now = svcGetSystemTick();
        float dt = (float)((now - last) / (double)SYSCLOCK_ARM11);
        last = now;
        if (dt > 0.1f) dt = 0.1f;
        // ExitManager (UserExit.gd): pressing the exit button shows HOLD '...' TO EXIT, fading out over 2.5 s;
        // held for 2 s it goes back to the menu. Allowed 0.5 s after the game starts. START is the button.
        exitAllowT += dt;
        if (exitAllowT > 0.5f) {
            if ((down & KEY_START) && !(held & KEY_SELECT)) exitLabelT = 0.f;
            if (held & KEY_START) exitHoldT += dt;
        }
        if (!(held & KEY_START)) exitHoldT = 0.f;
        if (exitLabelT >= 0.f) exitLabelT += dt;
        if (exitHoldT > 2.f) toMenu = true;
        {
            using game::Prompt;
            Prompt p = flow.prompt();
            at::setState(p == Prompt::Door ? "door" : p == Prompt::WaiverPickup ? "waiver" : p == Prompt::Signature ? "machine"
                         : p == Prompt::Turn ? "play" : p == Prompt::ShootChoice ? "shoot" : p == Prompt::Continue ? "continue" : p == Prompt::Briefcase ? "briefcase" : p == Prompt::DoubleOrNothing ? "double" : p == Prompt::PillChoice ? "pills" : p == Prompt::Steal ? "steal" : p == Prompt::Crt ? "crt" : "busy");
        }
        monitor.touch(flow, in, dt);
        flow.update(dt, in);
        if (flow.takeRestart()) {   // double or nothing ended in a death: a fresh main.tscn
            flow.begin(game::Mode::Main, (uint32_t)osGetTime());
            intoGame = 1.f;
        }
        if (flow.takeHeaven()) {
            if (musicHandle) { audio::stop(musicHandle); musicHandle = 0; musicSound = -1; }
            audio::stopAll();
            for (int& v : nodeVoice) v = 0;
            bool again = runHeaven();
            if (!again) break;
            flow.retryAfterTrueDeath((uint32_t)osGetTime());
            gfx::setProps(&flow.props());
            gfx::setPuffs(&flow.puffs());
            startAmbience();
            intoGame = 1.f;
            last = svcGetSystemTick();
            continue;
        }

        gfx::CameraView cv = flow.camera();
        if (devCam) {
            game::CameraRig rig;
            rig.snap(flow.layout().sockets[devSock]);
            cv = rig.view();
        }
        gfx::frameBegin();
        monitor.prerender(flow);
        // the signed name on the counter and in its win line (HealthCounter.SetupHealth: text_player and
        // tr PLAYERWIN), drawn into the labels' own textures so they light and posterize like DEALER beside them
        if (!flow.playerName().empty() && flow.playerName() != shownName) {   // once per new name
            shownName = flow.playerName();
            std::string up = flow.playerName();
            for (char& c : up) c = (char)std::toupper((unsigned char)c);
            char win[40];
            std::snprintf(win, sizeof win, "%s WINS!", up.c_str());   // text_EN PLAYERWIN "%s WINS!"
            const int nodes[2] = {flow.playerNameNode(), flow.playerWinNode()};
            const std::string texts[2] = {up, win};
            for (int k = 0; k < 2; k++) {
                int n = nodes[k];
                if (n < 0 || table.node(n).matOverride < 0) continue;
                const game::Layout::LabelBake* b = flow.layout().labelBake(table.pathOf(n));
                if (!b) continue;
                int id = gfx::labelTexture(k, texts[k].c_str(), b->w, b->h, b->raster, b->pad, b->align, b->ascent, b->descent);
                if (id >= 0) table.materials()[table.node(n).matOverride].albedoTexOverride = id;
            }
        }
        // the bathroom CRT's numbers and partition counters, in its own font, into the labels' textures
        {
            const auto& cl = flow.crtLabels();
            for (size_t i = 0; i < cl.size() && i < 13; i++) {
                int n = cl[i].node;
                if (n < 0 || table.node(n).matOverride < 0) continue;
                const game::Layout::LabelBake* b = flow.layout().labelBake(table.pathOf(n));
                if (!b) continue;
                int id = gfx::labelTexture(10 + (int)i, cl[i].text.c_str(), b->w, b->h, b->raster, b->pad, b->align, b->ascent, b->descent, 2);
                if (id >= 0) table.materials()[table.node(n).matOverride].albedoTexOverride = id;
            }
        }
        gfx::setPostContrast(flow.muzzleContrast());
        gfx::drawTop(table, cv);
        gfx::setPostContrast(1.f);
        // dialogue typing: one character every 0.02 s (DialogueManager.incrementDelay)
        if (flow.dialogueSerial() != typedSerial) { typedSerial = flow.dialogueSerial(); typedTime = 0.f; }
        typedTime += dt * flow.speed;
        {
            const int clickNode = table.find("speaker parent/dialogue click");
            static int lastTyped = 0;
            int len = (int)flow.dialogue().size();
            int typed = std::min(len, (int)(typedTime / 0.02f) + 1);
            if (typedTime == dt * flow.speed) lastTyped = 0;
            if (len > 0 && typed > lastTyped && lastTyped < len && clickNode >= 0)
            {
                float p = (flow.lowVoice() ? 0.2f : 0.5f) + (rand() % 100) / 1000.f;
                int id = flow.dialogueClickSound();
                if (id >= 0) speak(clickNode, id, p, 0.f, 0.f);
                else nodeSound(clickNode, p, 0.f);
            }
            lastTyped = typed;
        }
        // sounds
        for (const auto& c : flow.takeSounds()) {
#if BR3DS_DEV
            if (at::active()) at::log("sfx %s%s p%.2f", c.stop ? "stop " : "", c.node.c_str(), c.pitch);
#endif
            int n = table.find(c.node);
            if (n < 0) continue;
            if (c.stop) { audio::stop(nodeVoice[n]); nodeVoice[n] = 0; }
            else if (c.fadeTo >= 0.f) {
                // SpeakerController: fade the speaker from where it is; a silent one starts muted
                float from = 1.f;
                for (size_t i = 0; i < fades.size(); i++)
                    if (fades[i].node == n) { from = fades[i].level(); fades.erase(fades.begin() + i); break; }
                if (!nodeVoice[n] || !audio::playing(nodeVoice[n])) {
                    if (c.fadeTo <= 0.f) continue;
                    nodeSound(n, 1.f, 0.f);
                    from = 0.f;
                }
                if (nodeVoice[n]) {
                    fades.push_back({n, nodeVoice[n], from, c.fadeTo, 0.f, std::max(0.01f, c.fadeDur)});
                    audio::setGain(nodeVoice[n], audio::dbToGain(table.node(n).volumeDb) * from);
                }
            }
            else if (c.sound >= 0) speak(n, c.sound, c.pitch, 0.f, 0.f);
            else nodeSound(n, c.pitch, 0.f);
        }
        for (size_t i = 0; i < fades.size();) {
            SpeakerFade& f = fades[i];
            f.t += dt;
            if (nodeVoice[f.node] != f.handle) { fades.erase(fades.begin() + i); continue; }   // restarted or stopped
            audio::setGain(f.handle, audio::dbToGain(table.node(f.node).volumeDb) * f.level());
            if (f.t >= f.dur) {
                if (f.to <= 0.f) { audio::stop(f.handle); nodeVoice[f.node] = 0; }
                fades.erase(fades.begin() + i);
                continue;
            }
            i++;
        }
        if (flow.musicSound() != musicSound) {
            audio::stop(musicHandle);
            musicSound = flow.musicSound();
#if BR3DS_DEV
            if (at::active()) at::log("music %d", musicSound);
#endif
            musicHandle = musicSound >= 0 ? audio::play(musicSound, 1.f, 1.f, true) : 0;
            musicLp = musicGain = -1.f;
        }
        if (musicHandle) {
            float lp = flow.musicLowPass(), g = musicMuted ? 0.f : flow.musicGain();
            if (std::fabs(lp - musicLp) > 1.f) { audio::setLowPass(musicHandle, lp); musicLp = lp; }
            if (g != musicGain) { audio::setGain(musicHandle, g); musicGain = g; }
            if (std::fabs(flow.slowPitch() - musicPitch) > 0.005f) { musicPitch = flow.slowPitch(); audio::setPitch(musicHandle, musicPitch); }
        }
        gfx::setSplatter(flow.splatterFrame(), flow.splatterAlpha());
        gfx::setBrightness(flow.brightness());
        // the letters typed on the signature machine, on its name strip (the baked ones are hidden)
        static std::vector<gfx::TopLabel> labels;
        // the display mint: the colour the counter's own glowing text comes out (its Label3D green through the
        // display glow), so letters drawn at runtime match it
        const u32 kDisplayMint = 0xFFECFFDEu;   // ABGR of (222, 255, 236)
        labels.clear();
        if (flow.signatureScreenOn()) {
            const char* L = flow.signatureLetters();
            for (int i = 0; i < 6; i++) {
                int n = flow.signatureLetterNode(i);
                if (n < 0 || !L[i]) continue;
                const Mat34& w = table.node(n).world;
                Vec3 o = w.origin();
                float h = length(w.xform({0, 1, 0}) - o) * 32.f * 0.005f;   // Label3D: 32 px at 0.005 per pixel
                gfx::TopLabel t{o, h, {(char)std::toupper((unsigned char)L[i]), 0}, kDisplayMint};
                labels.push_back(t);
            }
        }
        // SignatureManager.Input_Enter: each punched letter written into letter_signed_joined_N and
        // letter_signed_separate_N (Averia Serif, black): the baked quads take a runtime texture of the letter
        {
            int punched = std::min(flow.signaturePunched(), (int)flow.playerName().size());
            for (int i = shownPunched; i < punched && i < 6; i++) {
                char letter[2] = {(char)std::toupper((unsigned char)flow.playerName()[i]), 0};
                for (int n : {flow.signatureStripNode(i), flow.signatureSeparateNode(i)}) {
                    if (n < 0 || table.node(n).matOverride < 0) continue;
                    const game::Layout::LabelBake* b = flow.layout().labelBake(table.pathOf(n));
                    if (!b) continue;
                    int id = gfx::labelTexture(4 + i, letter, b->w, b->h, b->raster, b->pad, b->align, b->ascent, b->descent, 1);
                    if (id < 0) continue;
                    table.materials()[table.node(n).matOverride].albedoTexOverride = id;
                    table.setVisible(n, true);
                }
            }
            shownPunched = punched;
        }
        // double or nothing on the counter (Label3D, DOTMATRI 132 px at 0.005, green): the score counting up, then
        // DOUBLE OR / NOTHING? on two lines
        auto counterText = [&](int n, const char* s, float dy) {
            if (n < 0) return;
            const Mat34& w = table.node(n).world;
            Vec3 o = w.origin();
            Vec3 up = w.xform({0, 1, 0}) - o;
            float h = length(up) * 132.f * 0.005f;
            gfx::TopLabel t{o + up * (dy * 132.f * 0.005f), h, {0}, kDisplayMint, 1, 1};
            std::snprintf(t.s, sizeof t.s, "%s", s);
            labels.push_back(t);
        };
        if (flow.donScoreOn()) {
            char sc[16];
            std::snprintf(sc, sizeof sc, "%d", flow.donScore());
            counterText(flow.donScoreNode(), sc, 0.f);
        }
        if (flow.donTextOn()) {
            std::string d = flow.text()("DOUBLE");   // "DOUBLE OR\nNOTHING?"
            size_t nl = d.find('\n');
            if (nl == std::string::npos) counterText(flow.donTextNode(), d.c_str(), 0.f);
            else {
                counterText(flow.donTextNode(), d.substr(0, nl).c_str(), 0.5f);
                counterText(flow.donTextNode(), d.substr(nl + 1).c_str(), -0.5f);
            }
        }
        gfx::setTopLabels(&labels);
        // out of black: the start of the game and every blackout (a death, the revival) ease back into view
        intoGame = flow.blackout() ? 1.f : std::max(0.f, intoGame - dt / 1.2f);
        if (flow.takeSnapIn()) intoGame = 0.f;
        float blackK = intoGame * intoGame * (3.f - 2.f * intoGame);
        if (flow.endingBlack() >= 0.f) blackK = std::max(blackK, flow.endingBlack());
        blackK = std::max(blackK, flow.ppBlack());
        static std::vector<gfx::Text2D> endTexts;
        endTexts.clear();
        flow.endingTexts(endTexts);
        flow.pillTexts(endTexts);
        flow.itemTexts(endTexts, monitor.touchSlot());
        if (exitLabelT >= 0.f && exitLabelT < 2.5f) {
            // Camera/dialogue UI/hold to exit label: fake receipt 23 px at (21, 17), scaled 0.73, its shadow
            // (-2, 3); drawn 1.5x like the item descriptions, for the small screen
            gfx::Text2D t;
            std::string line = flow.text()("HOLD TO EXIT");
            size_t at_ = line.find("%s");
            if (at_ != std::string::npos) line.replace(at_, 2, "START");
            std::snprintf(t.s, sizeof t.s, "%s", line.c_str());
            const float k = 0.728926f * 1.5f;
            t.x = 21.f;
            t.y = 17.f;
            t.px = 23.f * k;
            t.font = 0;
            t.shadow = true;
            t.shadowX = -2.f * k;
            t.shadowY = 3.f * k;
            int a = (int)std::lround(255.f * (1.f - exitLabelT / 2.5f));
            t.color = ((u32)a << 24) | 0xFFFFFFu;
            endTexts.push_back(t);
        }
        gfx::setTexts2D(&endTexts);
        gfx::overlay(flow.dialogue().c_str(), blackK, (int)(typedTime / 0.02f) + 1, 0.f);
        char devLine[160] = "";
#if BR3DS_DEV
        {
            const gfx::Stats& st = gfx::stats();
            const audio::Status& as = audio::status();
            float est = gfx::gpuEstimateMs(st);
            std::snprintf(devLine, sizeof devLine, "draws %d tris %d cpu %.1f gpu %.1f est %.1fms lin %luK snd %d/%d v%d m%d u%d%s%s", st.draws, st.tris,
                          st.renderMs, C3D_GetDrawingTime(), est, (unsigned long)(linearSpaceFree() / 1024), as.resident, as.sounds, as.voices, musicHandle ? 1 : 0, as.underruns, devCam ? "  cam: " : "",
                          devCam ? flow.layout().sockets[devSock].name.c_str() : "");
            // a hitch (over 40 ms and 1.6x the running average) in the log with what one-off work it did
            {
                static u64 lastTick = 0;
                static int lastPlays = 0;
                u64 now = svcGetSystemTick();
                float frameMs = lastTick ? (float)(now - lastTick) * 1000.f / SYSCLOCK_ARM11 : 0.f;
                lastTick = now;
                static float avgMs = 33.f;
                bool hitch = frameMs > std::max(40.f, avgMs * 1.6f);
                if (frameMs > 0.f && frameMs < 500.f) avgMs += (frameMs - avgMs) * 0.05f;
                if (hitch)
                    at::log("spike %.1fms cpu %.1f skin %.1f luts %d labels %d skinalloc %d sfx %d draws %d lin %luK",
                            frameMs, st.renderMs, st.skinMs, st.lutBuilds, st.labelBuilds, st.skinAllocs,
                            as.plays - lastPlays, st.draws, (unsigned long)(linearSpaceFree() / 1024));
                lastPlays = as.plays;
            }
            // once a second in the log, for comparing builds: the frame's draws, CPU / GPU time, free linear memory
            static u64 perfNext = 0;
            if (at::active() && svcGetSystemTick() >= perfNext) {
                perfNext = svcGetSystemTick() + SYSCLOCK_ARM11;
                at::log("perf draws %d tris %d cpu %.1f gpu %.1f est %.1f lin %luK snd %d/%d", st.draws, st.tris, st.renderMs,
                        C3D_GetDrawingTime(), est, (unsigned long)(linearSpaceFree() / 1024), as.resident, as.sounds);
                {
                    struct mallinfo mi = mallinfo();
                    at::log("heap size %luK used %luK peak-arena %luK", (unsigned long)(__ctru_heap_size / 1024),
                            (unsigned long)(mi.uordblks / 1024), (unsigned long)(mi.arena / 1024));
                }
                at::log("perf ms: frag %.1f light %.1f tex %.1f blend %.1f verts %.1f draws %.1f shverts %.1f shpix %.1f target %.1f post %.1f",
                        gfx::gpuPartMs(st, 0), gfx::gpuPartMs(st, 1), gfx::gpuPartMs(st, 2), gfx::gpuPartMs(st, 3), gfx::gpuPartMs(st, 4),
                        gfx::gpuPartMs(st, 5), gfx::gpuPartMs(st, 6), gfx::gpuPartMs(st, 7), gfx::gpuPartMs(st, 8), gfx::gpuPartMs(st, 9));
            }
            if (bench.on) {
                bench.t += dt;
                if (bench.t > 0.5f) {   // settled: the GPU time is the last frame's
                    bench.frames++;
                    bench.gpu += C3D_GetDrawingTime();
                    bench.cpu += st.renderMs;
                    bench.est += est;
                    for (int k = 0; k < gfx::GF_COUNT; k++) bench.f[k] += st.gpu[k];
                }
                if (bench.t >= 1.5f) {
                    const gfx::Settings& gs = gfx::settings();
                    double nf = std::max(1, bench.frames);
                    if (bench.out) {
                        std::fprintf(bench.out, "%s,%d,%d,%d,%d,%.3f,%.3f,%.3f", flow.layout().sockets[devSock].name.c_str(), gs.antialias ? 1 : 0,
                                     gs.shadows ? 1 : 0, gs.shadowSoftness > 0.f ? 1 : 0, gs.lighting ? 1 : 0, bench.gpu / nf, bench.cpu / nf, bench.est / nf);
                        for (int k = 0; k < gfx::GF_COUNT; k++) std::fprintf(bench.out, ",%.1f", bench.f[k] / nf);
                        std::fputs("\n", bench.out);
                    }
                    at::log("bench %d gpu %.2f est %.2f", bench.step, bench.gpu / nf, bench.est / nf);
                    bench.step++;
                    bench.t = 0;
                    bench.frames = 0;
                    bench.gpu = bench.cpu = bench.est = 0;
                    for (double& v : bench.f) v = 0;
                    if (bench.step >= kBenchCfgs * kBenchSocks) {
                        if (bench.out) std::fclose(bench.out);
                        gfx::settings() = bench.saved;
                        devCam = false;
                        bench = Bench{};
                        at::log("bench done");
                    }
                }
                std::snprintf(devLine, sizeof devLine, "BENCH %d/%d  gpu %.1f est %.1fms", bench.step + 1, kBenchCfgs * kBenchSocks,
                              C3D_GetDrawingTime(), est);
            }
        }
#endif
#if BR3DS_DEV
        monitor.draw(flow, dt, g_devHud ? devLine : "");
#else
        monitor.draw(flow, dt, devLine);
#endif
        gfx::frameEnd();
        atAfterFrame();
        frame++;
        if (toMenu) {   // ExitManager.ExitGame: back to the menu
            if (musicHandle) { audio::stop(musicHandle); musicHandle = 0; musicSound = -1; }
            audio::stopAll();
            clearTableDraws();
            goto title;
        }
        if (flow.endingDone()) {
            if (musicHandle) { audio::stop(musicHandle); musicHandle = 0; musicSound = -1; }
            audio::stopAll();
            clearTableDraws();
            goto title;
        }
    }
    return Next::Quit;
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    osSetSpeedupEnable(true);
    // Memory: the New 3DS's extended application memory (the RSF's SystemModeExt 124MB, or the 96 MB a 3dsx gets)
    // holds everything. Anything less (an Old 3DS's 64 MB, or a New 3DS started in its small mode) runs in low
    // memory: the textures load a size down (gfx::loadTextures) and the frame rate is held to 30.
    // The installed title asks for the extended mode in its exheader, but a New 3DS only applies it when the system
    // itself launches the title (FBI's "launch" after installing does not). There it relaunches once through the
    // system, which brings it back with the extended memory; a flag on the SD card stops a loop when even that gets
    // the small mode. (An Old 3DS has no larger mode to get, and a 3dsx cannot be relaunched this way.)
    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    const char* kRelaunchFlag = "sdmc:/br3ds/relaunch.flag";
    if (isNew && osGetMemRegionSize(MEMREGION_APPLICATION) < 90u * 1024 * 1024 && !envIsHomebrew()) {
        FILE* f = std::fopen(kRelaunchFlag, "rb");
        if (!f) {
            mkdir("sdmc:/br3ds", 0777);
            if (FILE* w = std::fopen(kRelaunchFlag, "wb")) { std::fputs("1\n", w); std::fclose(w); }
            aptSetChainloaderToSelf();
            return 0;
        }
        std::fclose(f);
    }
    std::remove(kRelaunchFlag);   // started (or gave up): the next small-mode start may relaunch again
    Shared shared;
    bool& lowMemory = shared.lowMemory;
    lowMemory = osGetMemRegionSize(MEMREGION_APPLICATION) < 90u * 1024 * 1024;
#if BR3DS_DEV
    // dev: sdmc:/br3ds/o3ds64 makes this run in an Old 3DS's 64 MB: the linear heap's surplus is held unused
    if (FILE* f = std::fopen("sdmc:/br3ds/o3ds64", "rb")) {
        std::fclose(f);
        u32 app = osGetMemRegionSize(MEMREGION_APPLICATION);
        if (app > 64u * 1024 * 1024) linearAlloc(app - 64u * 1024 * 1024);   // never freed
        lowMemory = true;
    }
    bool& devTexDrop = shared.texDrop;   // dev: sdmc:/br3ds/texdrop loads the textures a size down with the memory as it is
    if (FILE* f = std::fopen("sdmc:/br3ds/texdrop", "rb")) { std::fclose(f); devTexDrop = true; }
#endif
    if (osGetMemRegionSize(MEMREGION_APPLICATION) < 56u * 1024 * 1024) {
        gfxInitDefault();
        consoleInit(GFX_TOP, nullptr);
        std::printf("\n\n  Not enough memory to start.\n\n"
                    "  Please close this and launch the game\n"
                    "  from the HOME Menu.\n\n"
                    "  (application memory: %lu MB)\n\n"
                    "  Press START to exit.\n", (unsigned long)(osGetMemRegionSize(MEMREGION_APPLICATION) >> 20));
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
        gfxExit();
        return 0;
    }
#if BR3DS_DEV
    at::init();
#endif
    romfsInit();
    if (!gfx::init()) return 1;
    // an Old 3DS's CPU can't hold 60: a steady 30 reads better than an uneven 40
    if (!isNew) C3D_FrameRate(30.f);
    gfx::loadGpuCosts();
    // OptionsManager.LoadSettings: the options as last saved (volume, graphics)
    float& savedVolume = shared.volume;
    {
        gfx::Settings& gs = gfx::settings();
        gs.antialias = false;   // the PERFORMANCE preset until a file says otherwise
        gs.shadows = true;
        gs.shadowSoftness = 0.f;
        if (FILE* f = std::fopen("sdmc:/br3ds/settings.txt", "r")) {
            char key[32];
            float v;
            while (std::fscanf(f, "%31s %f", key, &v) == 2) {
                std::string k = key;
                if (k == "volume") savedVolume = std::clamp(v, 0.f, 1.f);
                else if (k == "antialias") gs.antialias = v != 0.f;
                else if (k == "shadows") { gs.shadows = v > 0.f; gs.shadowSoftness = v > 1.5f ? 1.f : 0.f; }
                else if (k == "depth") gs.stereoDepth = std::clamp(v, 0.f, 1.5f);
                else if (k == "dealerview") gs.dealerView = v != 0.f;
            }
            std::fclose(f);
        }
    }

    // the title's game and the table take turns in memory
    while (runGame(shared) == Next::Table) {
        shared.table.volume = shared.volume;
        shared.table.lowMemory = shared.lowMemory;
        audio::exit();
        gfx::unloadTextures();
        const bool on = runTable(shared.table);
        if (shared.table.volume != shared.volume) saveSettings(shared.volume = shared.table.volume);
        gfx::setPuffMeshes(-1, -1, -1);
        if (!on) break;
    }
    // closed from the HOME Menu (or EXIT in heaven): the audio first. Its streaming thread reads the music from
    // romfs and feeds NDSP; left running past romfsExit it faulted (a data abort on closing the software)
    audio::exit();
    gfx::exit();
    romfsExit();
    return 0;
}
