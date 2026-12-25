#include "autotest.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <string>
#include <vector>

namespace br::at {
namespace {

struct Cmd { std::string op, a; float x = 0, y = 0; };
std::vector<Cmd> g_cmds;
size_t g_pc = 0;
bool g_on = false, g_done = false;
float g_wait = 0.f, g_speed = 1.f;            // time left on the current wait / hold / tap
u32 g_down = 0, g_held = 0;    // this frame's injected keys
u32 g_holdKeys = 0;            // keys held until g_wait runs out
bool g_touch = false;
u16 g_tx = 0, g_ty = 0;
std::string g_shot, g_state, g_until;
std::vector<std::string> g_give;
float g_untilLeft = 0.f, g_untilMin = 0.f;   // until: the state is read only after g_untilMin (not stale)

u32 keyOf(const std::string& k) {
    static const struct { const char* n; u32 b; } map[] = {
        {"a", KEY_A}, {"b", KEY_B}, {"x", KEY_X}, {"y", KEY_Y}, {"l", KEY_L}, {"r", KEY_R}, {"zl", KEY_ZL},
        {"zr", KEY_ZR}, {"start", KEY_START}, {"select", KEY_SELECT}, {"up", KEY_DUP}, {"down", KEY_DDOWN},
        {"left", KEY_DLEFT}, {"right", KEY_DRIGHT}};
    u32 out = 0;
    size_t i = 0;
    while (i <= k.size()) {
        size_t j = k.find('+', i);
        if (j == std::string::npos) j = k.size();
        std::string part = k.substr(i, j - i);
        for (auto& m : map) if (part == m.n) out |= m.b;
        i = j + 1;
    }
    return out;
}

void finish() {
    if (g_done) return;
    g_done = true;
    if (FILE* f = std::fopen("sdmc:/br3ds/done.txt", "w")) { std::fputs("done\n", f); std::fclose(f); }
}

}  // namespace

bool init() {
    FILE* f = std::fopen("sdmc:/br3ds/test.txt", "r");
    if (!f) return false;
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
        char op[32] = {}, a[96] = {};
        float x = 0, y = 0;
        int n = std::sscanf(line, "%31s %95s %f", op, a, &y);
        if (n < 1 || op[0] == '#') continue;
        Cmd c;
        c.op = op;
        c.a = n >= 2 ? a : "";
        x = (float)std::atof(c.a.c_str());
        c.x = x;
        c.y = n >= 3 ? y : 0.f;
        g_cmds.push_back(c);
    }
    std::fclose(f);
    std::remove("sdmc:/br3ds/done.txt");
    std::remove("sdmc:/br3ds/log.txt");
    mkdir("sdmc:/br3ds/shots", 0777);
    g_on = true;
    return true;
}

bool active() { return g_on; }
bool finished() { return g_done; }
float speed() { return g_speed; }
void log(const char* fmt, ...) {
    if (!g_on) return;
    FILE* f = std::fopen("sdmc:/br3ds/log.txt", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
}
std::string takeGive() {
    if (g_give.empty()) return "";
    std::string s = g_give.front();
    g_give.erase(g_give.begin());
    return s;
}
void setState(const char* s) { g_state = s ? s : ""; }
const char* pendingShot() { return g_shot.empty() ? nullptr : g_shot.c_str(); }
void shotDone() { g_shot.clear(); }

void scan() {
    hidScanInput();
    if (!g_on) return;
    static u64 last = svcGetSystemTick();
    u64 now = svcGetSystemTick();
    float dt = (float)((now - last) / (double)SYSCLOCK_ARM11);
    last = now;
    if (dt > 0.1f) dt = 0.1f;
    dt *= g_speed;   // waits are in game time
    u32 prevHeld = g_held;
    g_down = 0;
    g_held = 0;
    bool wasTouch = g_touch;
    if (g_wait > 0.f) {
        g_wait -= dt;
        if (g_wait > 0.f) { g_held = g_holdKeys; return; }
        g_holdKeys = 0;
        g_touch = false;
    }
    if (!g_until.empty()) {
        g_untilLeft -= dt;
        g_untilMin -= dt;
        if (g_untilMin > 0.f || (g_state != g_until && g_untilLeft > 0.f)) return;
        g_until.clear();
    }
    if (wasTouch) return;   // one frame released after a tap
    (void)prevHeld;
    // run commands until one takes time
    while (g_pc < g_cmds.size() && g_shot.empty()) {
        const Cmd& c = g_cmds[g_pc++];
        if (c.op == "wait") { g_wait = c.x; return; }
        if (c.op == "press" || c.op == "hold") {
            g_holdKeys = keyOf(c.a);
            g_down = g_held = g_holdKeys;
            g_wait = c.op == "hold" ? (c.y > 0 ? c.y : 1.f) : 0.15f;
            return;
        }
        if (c.op == "tap") {
            g_touch = true;
            g_tx = (u16)c.x;
            g_ty = (u16)c.y;
            g_held = KEY_TOUCH;
            g_down = KEY_TOUCH;
            g_holdKeys = KEY_TOUCH;
            g_wait = c.op == "tap" ? 0.15f : 0.f;
            return;
        }
        if (c.op == "speed") { g_speed = c.x > 0 ? c.x : 1.f; continue; }
        if (c.op == "give" || c.op == "givedealer") { g_give.push_back((c.op == "givedealer" ? "@" : "") + c.a); continue; }
        if (c.op == "shot") { g_shot = c.a.empty() ? "shot" : c.a; return; }
        if (c.op == "until") { g_until = c.a; g_untilLeft = c.y > 0 ? c.y : 30.f; g_untilMin = 0.3f; return; }
        if (c.op == "quit") { g_pc = g_cmds.size(); break; }
    }
    if (g_pc >= g_cmds.size() && g_shot.empty() && g_wait <= 0.f) finish();
}

u32 down() { return g_on ? (hidKeysDown() | g_down) : hidKeysDown(); }
u32 held() { return g_on ? (hidKeysHeld() | g_held) : hidKeysHeld(); }

void touchRead(touchPosition* tp) {
    if (g_on && g_touch) { tp->px = g_tx; tp->py = g_ty; return; }
    ::hidTouchRead(tp);
}

}  // namespace br::at
