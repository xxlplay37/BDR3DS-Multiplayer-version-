#include "platform/table_main.h"

#include <3ds.h>
#include <citro3d.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <list>
#include <malloc.h>
#include <memory>
#include <sys/stat.h>

#include "audio/audio.h"
#include "engine/busy.h"
#include "game/lobby.h"
#include "game/lobby_room.h"
#include "game/table_data.h"
#include "game/table_flow.h"
#include "gfx/renderer3d.h"
#include "net/sysrandom.h"
#include "net/tcp_link.h"
#include "net/uds_link.h"
#include "platform/autotest.h"
#include "ui/lobby_screen.h"
#include "ui/table_pad.h"

#ifndef BR3DS_RELAY
#define BR3DS_RELAY ""      // the server offered from the start: make relay=<address>
#endif

namespace br {
using game::TableFlow;

namespace {

// The table's speakers: what plays, where it stands, and how loud and from which side that is.
class Speakers {
public:
    explicit Speakers(TableFlow& f) : flow_(f) {}
    ~Speakers() { audio::stopAll(); }
    void start(int seat, int node, int sound, float pitch, float from, float endTrim, float gain) {
        const Node& n = flow_.speakers(seat).node(node);
        if (sound < 0) sound = n.sound;
        if (sound < 0) return;
        if (!flow_.polyphonic(seat, node)) stop(seat, node);
        Voice v{seat, node, 0, gain, -1.f, 0.f, n.bus && std::string(n.bus) == "music" && audio::streamed(sound)};
        float g, pan;
        flow_.hear(seat, node, g, pan);
        v.handle = audio::play(sound, g * gain, n.pitch * pitch, audio::loops(sound), from, endTrim);
        if (v.handle) voices_.push_back(v);
    }
    void stop(int seat, int node) {
        voices_.remove_if([&](const Voice& v) {
            if (v.seat != seat || v.node != node) return false;
            audio::stop(v.handle);
            return true;
        });
    }
    void update() {
        for (const TableFlow::Sound& s : flow_.takeSounds()) {
            if (s.kind == TableFlow::Sound::Stop) stop(s.seat, s.node);
            else if (s.kind == TableFlow::Sound::Volume) { for (Voice& v : voices_) if (v.seat == s.seat && v.node == s.node) v.gain = s.gain; }
            else start(s.seat, s.node, s.sound, s.pitch, s.start, s.endTrim, s.gain);
        }
        for (auto it = voices_.begin(); it != voices_.end();) {
            Voice& v = *it;
            if (!audio::playing(v.handle)) { it = voices_.erase(it); continue; }
            float g, pan;
            flow_.hear(v.seat, v.node, g, pan);
            g *= v.gain;
            if (std::fabs(g - v.lastGain) > .002f) { audio::setGain(v.handle, g); v.lastGain = g; }
            if (std::fabs(pan - v.lastPan) > .01f) { audio::setPan(v.handle, pan); v.lastPan = pan; }
            if (v.music) audio::setLowPass(v.handle, flow_.musicLowPass());
            ++it;
        }
    }

private:
    struct Voice { int seat, node, handle; float gain, lastGain, lastPan; bool music; };
    TableFlow& flow_;
    std::list<Voice> voices_;
};

void memory(const char* what) {
#if BR3DS_DEV
    const struct mallinfo mi = mallinfo();
    at::log("table mem %s heap %luK linear-free %luK vram %luK", what, (unsigned long)(mi.uordblks / 1024), (unsigned long)(linearSpaceFree() / 1024),
            (unsigned long)(vramSpaceFree() / 1024));
#else
    (void)what;
#endif
}

// ------------------------------------------------------------------------------------- who is here, and how they come
// The console's nickname in letters our fonts have.
std::string nickname() {
    u16 raw[0x1C / 2] = {};
    std::string out;
    if (R_SUCCEEDED(cfguInit())) {
        CFGU_GetConfigInfoBlk2(sizeof raw, 0x000A0000, raw);
        cfguExit();
    }
    for (int i = 0; i < 10 && raw[i]; i++) if (raw[i] >= 0x20 && raw[i] < 0x7F) out += (char)std::toupper((int)raw[i]);
    out = net::cleanName(out);
    return out.empty() ? "3DS" : out;
}

bool typeIn(const char* hint, std::string& text, size_t most) {
#if BR3DS_DEV
    if (at::active()) {   // a test's words: "give type:..."
        const std::string g = at::takeGive();
        if (g.rfind("type:", 0) != 0) return false;
        text = g.substr(5);
        return true;
    }
#endif
    static SwkbdState kb;
    char out[128] = "";
    swkbdInit(&kb, SWKBD_TYPE_QWERTY, 2, (int)std::min(most, sizeof out - 1));
    swkbdSetHintText(&kb, hint);
    swkbdSetInitialText(&kb, text.c_str());
    swkbdSetValidation(&kb, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (swkbdInputText(&kb, out, sizeof out) != SWKBD_BUTTON_RIGHT) return false;
    text = out;
    return true;
}

// The session's clock. It stands while the console sleeps, and a dev test can hurry it - unless other consoles are
// connected: they go by the real time.
class Clock {
public:
    uint32_t tick(bool others) {
        const u64 t = svcGetSystemTick();
        double ms = (t - last_) / (double)SYSCLOCK_ARM11 * 1000.0;
        last_ = t;
        if (!others) ms = std::min(100.0, ms) * (at::active() ? at::speed() : 1.f);
        return (uint32_t)(at_ += ms);
    }
    uint32_t now() const { return (uint32_t)at_; }
private:
    u64 last_ = svcGetSystemTick();
    double at_ = 1000.0;
};

// Everything between the lobby's buttons and the console: its wireless, the internet, the keyboard, what is remembered.
class Club {
public:
    Club() : room(lobby, doors(), [this] { return secure_ ? net::systemRandom() : soft_.next(); }, nickname()) {
        secure_ = net::randomInit();
        soft_.reseed((uint32_t)svcGetSystemTick());
        lobby.way = game::Lobby::Way::Wireless;
        if (!at::active()) lobby.server = BR3DS_RELAY;
        if (FILE* f = std::fopen(kKept, "rb")) {
            char line[128];
            for (int i = 0; i < 4 && std::fgets(line, sizeof line, f); i++) {
                std::string s = line;
                while (!s.empty() && (unsigned char)s.back() <= ' ') s.pop_back();
                if (i == 0 && !s.empty() && s[0] >= '0' && s[0] < '0' + (int)game::Lobby::Way::Count) lobby.way = (game::Lobby::Way)(s[0] - '0');
                std::string host;
                int port;
                bool web;
                if (i == 1 && net::relayAddress(s, host, port, web)) lobby.server = s;
                if (i == 2 && net::splitAddress(s, net::kDirectPort, host, port)) room.lastAddress = s;
                if (i == 3 && !net::cleanCode(s).empty()) room.lastCode = s;
            }
            std::fclose(f);
        }
        if (at::active()) lobby.way = game::Lobby::Way::Bots;
        g_club = this;
        g_busy = [] { g_club->idle(); };
    }
    ~Club() {
        g_busy = nullptr;
        room.end(clock.now());
        while (!room.quiet()) { svcSleepThread(10'000'000); update(); }   // so that the others hear it; then its connection is closed
        keep();
        nearby_.reset();
        list_.reset();
        if (net_) net::internetExit();
        if (secure_) net::randomExit();
        g_club = nullptr;
    }
    void update() {
        game::TableSession* s = room.session();
        const bool others = s && s->link();
        const uint32_t now = clock.tick(others);
        if (nearby_) {
            nearby_->update(now);
            rows_.clear();
            for (const auto& f : nearby_->tables()) rows_.push_back(row(-1, f.beacon.name, f.beacon.players, f.beacon.limit, f.beacon.playing, f.beacon.version));
        }
        if (list_) {
            list_->update(now);
            rows_.clear();
            for (const auto& q : list_->rows()) rows_.push_back(row((int)rows_.size(), q.name, q.players, q.limit, q.playing, q.version));
        }
        room.update(now);
#if BR3DS_DEV
        if (lobby.address != logged_) { logged_ = lobby.address; at::log("address %s", logged_.c_str()); }
        if (lobby.note != noted_) { noted_ = lobby.note; at::log("note %s", noted_.c_str()); }
#endif
        if (others != awake_) { awake_ = others; aptSetSleepAllowed(!others); }   // closing the lid would cut the connection
    }
    // One line of a list of tables; numbered as the original's, if it is the server's.
    static std::string row(int no, const std::string& name, int players, int limit, bool playing, int version) {
        char t[80];
        if (no >= 0) std::snprintf(t, sizeof t, "#_%03d  %s", no + 1, name.substr(0, 12).c_str());
        else std::snprintf(t, sizeof t, "%s", name.substr(0, 16).c_str());
        const char* why = refusal(players, limit, playing, version);
        char u[40];
        std::snprintf(u, sizeof u, "\t%s%d / %d", !why ? "" : version != net::kVersion ? "OTHER VERSION  " : playing ? "PLAYING  " : "FULL  ", players, limit);
        return std::string(t) + u;
    }
    static const char* refusal(int players, int limit, bool playing, int version) {
        return version != net::kVersion ? "THAT TABLE HAS ANOTHER VERSION" : playing ? "THEY ARE ALREADY PLAYING" : players >= limit ? "THE TABLE IS FULL" : nullptr;
    }
    void idle() {
        const u64 t = svcGetSystemTick();
        if (t - busyAt_ < SYSCLOCK_ARM11 / 50) return;
        busyAt_ = t;
        if (room.session() && room.session()->link()) update();
    }

    game::Lobby lobby;
    Clock clock;
    game::LobbyRoom room;

private:
    using Way = game::Lobby::Way;
    static constexpr const char* kKept = "sdmc:/br3ds/online.txt";
    static Club* g_club;
    bool online(std::string& why) { return net_ || (net_ = net::internetInit(&why)); }
    void keep() {
        if (at::active()) return;
        mkdir("sdmc:/br3ds", 0777);
        if (FILE* f = std::fopen(kKept, "wb")) {
            std::fprintf(f, "%d\n%s\n%s\n%s\n", (int)lobby.way, lobby.server.c_str(), room.lastAddress.c_str(), room.lastCode.c_str());
            std::fclose(f);
        }
    }
    game::LobbyRoom::Doors doors() {
        using Link = game::LobbyRoom::LinkPtr;
        game::LobbyRoom::Doors d;
        d.host = [this](Way w, const std::string& server, std::string& why) -> Link {
            if (!secure_) { why = "THIS CONSOLE CAN'T HOST"; return nullptr; }   // the shells' order would show
            if (w == Way::Wireless) {
                if (net_) { net::internetExit(); net_ = false; }
                auto r = net::openRadio(why);
                if (!r) return nullptr;
                auto l = std::make_unique<net::WirelessHost>(r, nickname());
                if (l->state() == net::Link::State::Failed) { why = l->trouble(); return nullptr; }
                return l;
            }
            if (!online(why)) return nullptr;
            if (w == Way::Direct) {
                auto l = std::make_unique<net::DirectHost>();
                if (l->state() == net::Link::State::Failed) { why = l->trouble(); return nullptr; }
                return l;
            }
            std::string host;
            int port;
            bool web;
            if (!net::relayAddress(server, host, port, web)) { why = "THE SERVER'S ADDRESS IS WRONG"; return nullptr; }
            return std::make_unique<net::RelayHost>(host, port, web);
        };
        d.join = [this](Way w, const std::string& target, const std::string& server, std::string& why) -> Link {
            if (!online(why)) return nullptr;
            std::string host;
            int port;
            if (w == Way::Direct) {
                if (!net::splitAddress(target, net::kDirectPort, host, port)) { why = "THAT ISN'T AN ADDRESS"; return nullptr; }
                return std::make_unique<net::DirectGuest>(host, port);
            }
            const std::string code = net::cleanCode(target);
            if (code.empty()) { why = "A CODE HAS 6 LETTERS AND NUMBERS"; return nullptr; }
            bool web;
            if (!net::relayAddress(server, host, port, web)) { why = "THE SERVER'S ADDRESS IS WRONG"; return nullptr; }
            return std::make_unique<net::RelayGuest>(host, port, code, web);
        };
        d.look = [this](Way w, const std::string& server, std::string& why) {
            if (w == Way::Online) {
                std::string host;
                int port;
                bool web;
                if (!online(why)) return false;
                if (!net::relayAddress(server, host, port, web)) { why = "THE SERVER'S ADDRESS IS WRONG"; return false; }
                list_ = std::make_unique<net::RelayList>(host, port, web);
                rows_.clear();
                return true;
            }
            if (net_) { net::internetExit(); net_ = false; }
            auto r = net::openRadio(why);
            if (r) nearby_ = std::make_unique<net::Nearby>(r);
            return r != nullptr;
        };
        d.looked = [this]() -> game::LobbyRoom::Doors::Looked { if (list_) return {list_->answered(), list_->trouble()}; return {}; };
        d.stop = [this] { nearby_.reset(); list_.reset(); rows_.clear(); };
        d.nearby = [this]() -> const std::vector<std::string>& { return rows_; };
        d.joinNearby = [this](int row, std::string& why) -> Link {
            if (list_) {
                if (row < 0 || row >= (int)list_->rows().size()) return nullptr;
                const net::RelayList::Row q = list_->rows()[row];
                if (const char* no = refusal(q.players, q.limit, q.playing, q.version)) { why = no; return nullptr; }
                std::string host;
                int port;
                bool web;
                if (!net::relayAddress(lobby.server, host, port, web)) return nullptr;
                return std::make_unique<net::RelayGuest>(host, port, q.code, web);
            }
            if (!nearby_ || row < 0 || row >= (int)nearby_->tables().size()) return nullptr;
            const net::Wireless::Found& f = nearby_->tables()[row];
            if (const char* no = refusal(f.beacon.players, f.beacon.limit, f.beacon.playing, f.beacon.version)) { why = no; return nullptr; }
            return std::make_unique<net::WirelessGuest>(nearby_->radio(), f);
        };
        d.type = [](game::LobbyRoom::Typed what, std::string& text) {
            using T = game::LobbyRoom::Typed;
            return typeIn(what == T::Code ? "The table's code, like ABC-234" : what == T::Address ? "The host's address, like 192.168.1.20"
                                                                                                    : "The server's address, like play.example.org", text, what == T::Code ? 12 : 100);
        };
        d.changed = [this] { keep(); };
        return d;
    }

    bool secure_ = false, net_ = false, awake_ = false;
    u64 busyAt_ = 0;
    game::Rng soft_;                         // only for matches against bots, without the console's generator
    std::unique_ptr<net::Nearby> nearby_;
    std::unique_ptr<net::RelayList> list_;
    std::vector<std::string> rows_;
    std::string logged_, noted_;             // dev builds
};
Club* Club::g_club = nullptr;

// ------------------------------------------------------------------------------------------------------- one match
bool match(Club& club, float& volume) {
    game::LobbyRoom& room = club.room;
    game::TableSession* session = room.session();
    if (!session) return true;
    room.entered();
    const uint32_t seed = (uint32_t)svcGetSystemTick();
    auto flow = std::make_unique<TableFlow>();
    std::string err;
    // "waiting for players", as the original shows it until everybody's game has loaded (here: until this one has)
    auto waiting = [&](int here, float alpha) {
        gfx::Text2D t;
        std::snprintf(t.s, sizeof t.s, "WAITING FOR PLAYERS (%d/%d)", here, club.lobby.count());
        t.x = 480.5f;
        t.y = 261.f;
        t.px = 30.f;   // the original's 22 is under 10 of this screen's pixels
        t.center = t.overBlack = true;
        t.shadowX = -1.f;
        t.shadowY = 1.f;
        t.color = ((u32)std::lround(255.f * std::clamp(alpha, 0.f, 1.f)) << 24) | 0xFFFFFFu;
        return t;
    };
    {
        const std::vector<gfx::Text2D> one{waiting(0, 1.f)};
        gfx::setTexts2D(&one);
        for (int i = 0; i < 2; i++) {   // both of the screen's buffers
            gfx::frameBegin();
            gfx::overlay("", 1.f, 0, 0.f);
            C2D_TargetClear(gfx::bottomTarget(), 0xFF000000u);
            gfx::frameEnd();
        }
        gfx::setTexts2D(nullptr);
    }
    if (!flow->init("romfs:/table", seed, session->me().lobby().options.table.skipIntro, &err)) { at::log("table: %s", err.c_str()); room.leave(club.clock.now(), "THE TABLE'S FILES ARE MISSING"); return true; }
    memory("scenes");
    ui::TablePad pad;
    if (!pad.init()) { room.leave(club.clock.now()); return true; }
    gfx::setPuffMeshes(flow->puffMesh(0), flow->puffMesh(1), flow->puffMesh(2));

    // Once the table has moved on - back to the lobby, or on to the next match, while the results are still up here -
    // the flow plays out alone, with a client that says nothing.
    net::Client nobody({[](const uint8_t*, size_t) {}, [] { return 0u; }});
    bool alone = false, final = false;
#if BR3DS_DEV
    game::Rng soft(seed);
#endif

    Speakers speakers(*flow);
    std::vector<gfx::Text2D> texts;
    bool begun = false, leave = false;
    float waitT = 0.f, waitedT = 0.f, awayT = 0.f;
    int came = 0;
    game::PlayerMenu menu;
    menu.volume = volume;
    struct MenuTop { ui::TablePad* pad; const game::PlayerMenu* menu; } menuTop{&pad, &menu};
    const auto click = [&](const char* name) {
        const std::string k = std::string("lobby.") + name;
        if (const int s = flow->data().s(k); s >= 0) audio::play(s, audio::dbToGain(flow->data().n(k + ".db")));
    };
#if BR3DS_DEV
    bool autoPlay = false;
    float thought = 0.f;
#endif
    const float gains[2] = {gfx::settings().gainG, gfx::settings().gainB};
    bool posed = false;   // dev tests: the picture stands still
    u64 last = svcGetSystemTick();
    static const char* kState[] = {"wait", "intake", "place", "turn", "steal", "jammer", "aim"};
    while (aptMainLoop()) {
        at::scan();
        const u32 down = at::down();
        const u64 tick = svcGetSystemTick();
        const float real = std::min(.1f, (float)((tick - last) / (double)SYSCLOCK_ARM11));
        last = tick;
        const float dt = real * (at::active() ? at::speed() : 1.f);
        club.update();
        const uint32_t now = club.clock.now();
        if (room.session() != session) {   // over: the lobby says why
            if (!final) break;
            alone = true;
        }
        if (!alone && room.another()) { if (!final) break; alone = true; }
        net::Client& me = alone ? nobody : session->me();
        if (!begun && me.state() == net::Client::State::Match) {
            begun = true;
            flow->begin(me.seat(), session->names(), me.view());
            me.arrived();
            pad.build(*flow);
            // the lamps' shadows fall on the table: everybody's places and a little more
            gfx::setTable(&flow->room(), {0, .2f, 0}, {-11.f, -.6f, -11.f}, {11.f, .22f, 11.f});
            gfx::settings().gainG = 1.06f;   // this room's colour balance, measured against the original's frames
            gfx::settings().gainB = 1.05f;
            gfx::setProps(&flow->props());
            gfx::setPuffs(&flow->puffs());
            gfx::setTopLabels(&flow->labels());
            // the room's own hum
            for (int i = 0; i < flow->room().nodeCount(); i++) {
                const Node& n = flow->room().node(i);
                if (n.autoplay && n.sound >= 0) speakers.start(-1, i, -1, 1.f, 0.f, 0.f, 1.f);
            }
            memory("begun");
        }
        // START: the players' menu, over the match as it goes on
        if (begun && !alone) {
            final |= me.view().phase == game::TPhase::MatchOver;
            came = 0;
            bool all = true;
            for (const auto& p : me.lobby().player) if (p.here) { came += p.arrived; all &= p.arrived || !p.connected; }
            if (waitT > 0.f || (all && me.lobby().player[me.me()].arrived) || waitedT > 61.f) waitT += real;   // (net::Host begins without whoever takes a minute)
            waitedT += real;
            menu.me = me.me();
            for (int i = 0; i < 4; i++) {
                const auto& p = me.lobby().player[i];
                menu.player[i] = {p.here, p.connected, std::clamp((int)p.seat, 0, game::kSeats - 1), p.name};
            }
        }
        if ((down & KEY_START) && begun && waitT >= 2.7f) { menu.toggle(); click("press"); }

        gfx::frameBegin();
        if (begun) {
#if BR3DS_DEV
            // dev tests: "give auto" plays this seat too, choosing at random
            if (at::active()) for (std::string g = at::takeGive(); !g.empty(); g = at::takeGive()) {
                int id = 0;
                float t = 0.f;
                if (g == "auto") autoPlay = true;
                else if (g == "drop") { session->hangUp(now); at::log("dropped, event %lu", (unsigned long)me.view().no); }
                else if (g.rfind("view:", 0) == 0) {
                    std::string v = g.substr(5);
                    std::replace(v.begin(), v.end(), '_', ' ');
                    at::log("view from seat %d", flow->devView(v));
                    posed = true;
                }
                else if (std::sscanf(g.c_str(), "pose:%d:%f", &id, &t) == 2) { flow->devPose(id, t); posed = true; }
            }
            const auto before = flow->prompt();
#endif
            TableFlow::Input in;
            if (menu.open) {
                const int was = menu.cursor, id = pad.menuInput(menu, down);
                if (menu.cursor != was) click("hover");
                if (menu.volume != volume) { volume = menu.volume; audio::setMaster(volume); click("hover"); }
                if (id >= 0) {
                    click("press");
                    const game::PlayerMenu::Act a = menu.press(id);
                    if (a == game::PlayerMenu::Act::Leave) leave = true;
                    if (a == game::PlayerMenu::Act::Kick) me.kick(menu.kicked);
                }
            } else in = pad.input(*flow, down, dt);
#if BR3DS_DEV
            if (autoPlay && flow->prompt() != TableFlow::Prompt::None && (thought += dt) > (flow->prompt() == TableFlow::Prompt::Jammer ? 4.f : .8f)) {
                using P = TableFlow::Prompt;
                const P p = flow->prompt();
                thought = 0.f;
                in.take = true;
                in.choose = p == P::Steal ? soft.range(0, 31) : p == P::Turn ? soft.range(0, 8) : soft.range(0, 7);
                if (p == P::Turn && in.choose == TableFlow::kGun && soft.range(0, 2)) in.choose = soft.range(0, 7);   // items first
                if (p == P::Aim) in.choose = soft.range(0, 3);
                if (p == P::Jammer) in.choose = flow->jamChoice() > 0 && flow->canAim((game::Dir)flow->jamChoice()) ? 0 : soft.range(1, 3);
            }
#endif
            // MP_MemberChecker.MembersArrived: 2.7 s for the label to go, then the match
            if (!posed && waitT >= 2.7f) flow->update(dt, me, in);
            speakers.update();
            at::setState(flow->ended() ? "ended" : flow->stageName() ? flow->stageName() : !flow->dialogue().empty() ? "phone" : kState[(int)flow->prompt()]);
#if BR3DS_DEV
            if (flow->prompt() != before) at::log("prompt %s", kState[(int)flow->prompt()]);
#endif
            pad.prerender(*flow);
            gfx::drawTop(flow->stage(), flow->camera());
            texts.clear();
            flow->resultsTexts(texts);
            pad.itemTexts(*flow, texts);
            if (waitT < 2.7f) texts.push_back(waiting(came, 1.f - (waitT - 1.f) / 1.7f));
            if (menu.open) texts.clear();
            // somebody's connection is down
            const bool here = !alone && session->away(), others = !alone && me.lobby().paused;
            awayT = here || others ? std::min(1.f, awayT + real * 2.f) : 0.f;
            if (awayT > 0.f && waitT >= 2.7f) {
                gfx::Text2D t = waiting(0, awayT);
                std::snprintf(t.s, sizeof t.s, "%s", here ? "THE CONNECTION BROKE. COMING BACK ..." : "WAITING FOR THE OTHERS TO COME BACK ...");
                t.y = 40.f;
                texts.push_back(t);
            }
            if (menu.open) {   // the original's page
                gfx::setTopDraw([](void* p, float sx, float sy) { auto& t = *static_cast<MenuTop*>(p); t.pad->menuTop(*t.menu, sx, sy); }, &menuTop);
            } else gfx::setTopDraw(nullptr);
            gfx::setTexts2D(&texts);
        }
        gfx::overlay(begun && !menu.open ? flow->dialogue().c_str() : "", begun ? std::max(flow->black(), menu.open ? .6f : 0.f) : 1.f, begun ? flow->dialogueShown() : 0, 0.f);
        char dev[160] = "";
#if BR3DS_DEV
        {
            const gfx::Stats& st = gfx::stats();
            std::snprintf(dev, sizeof dev, "draws %d tris %d cpu %.1f gpu %.1f est %.1f lin %luK v%d", st.draws, st.tris, st.renderMs, C3D_GetDrawingTime(),
                          gfx::gpuEstimateMs(st), (unsigned long)(linearSpaceFree() / 1024), audio::status().voices);
            static u64 next = 0;
            if (at::active() && tick >= next) { next = tick + SYSCLOCK_ARM11; at::log("table %s", dev); }
        }
#endif
        pad.draw(*flow, menu, me.secondsLeft(now), real, dev);
        gfx::frameEnd();
        if (const char* name = at::pendingShot()) {
            char path[160];
            std::snprintf(path, sizeof path, "sdmc:/br3ds/shots/%s.bin", name);
            gfx::captureScreens(path);
            at::shotDone();
            if (begun && flow->stageName()) at::log("%s at %.2f s of %s", name, flow->stageTime(), flow->stageName());
            last = svcGetSystemTick();   // the match stood still meanwhile
        }
        if (leave) { room.leave(now); break; }
        if (flow->ended()) { if (!alone && session->hosting()) me.toLobby(); break; }
    }
    // nothing of the table's may be drawn once it is gone
    gfx::setTopDraw(nullptr);
    gfx::setProps(nullptr);
    gfx::setPuffs(nullptr);
    gfx::setTopLabels(nullptr);
    gfx::setTexts2D(nullptr);
    gfx::setTable(nullptr);
    gfx::settings().gainG = gains[0];
    gfx::settings().gainB = gains[1];
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);   // waits for the GPU to be done with all of it
    C3D_FrameEnd(0);
    return aptMainLoop();
}

} // namespace

bool runTable(TableStart& start) {
    memory("start");
    audio::init(start.lowMemory, "romfs:/table/sfx");
    audio::setMaster(start.volume);
    memory("sounds");
    game::TableData data;
    ui::LobbyScreen screen;
    auto club = std::make_unique<Club>();
    bool on = true, first = true, textures = false;
    if (!data.load("romfs:/table/data/table.txt") || !screen.init(data)) at::log("lobby: its files are missing");
    else while (on) {
        const game::Lobby::Act act = screen.run(club->lobby, first, [&] { club->update(); });
        first = false;
        on = act != game::Lobby::Act::None;
        if (act != game::Lobby::Act::Start) break;
        if (!textures) {   // only once somebody plays: the lobby needs none of them
            gfx::loadTextures("romfs:/table/tex", start.lowMemory);
            textures = true;
            memory("textures");
        }
        on = match(*club, start.volume);
    }
    club.reset();
    screen.exit();
    audio::exit();
    if (textures) gfx::unloadTextures();
    memory("end");
    return on;
}

} // namespace br
