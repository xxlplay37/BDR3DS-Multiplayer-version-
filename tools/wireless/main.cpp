// BR3DS wireless test: is local play good enough between these consoles?
//
// One console hosts, up to three join. They measure the connection for 15 seconds, then play whole matches with
// nobody at the buttons, over the same code the game will use (src/net). A report goes to sdmc:/br3ds/wireless.txt.
#include <3ds.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "net/client.h"
#include "net/host.h"
#include "net/sysrandom.h"
#include "net/uds.h"

using namespace br;
using namespace br::net;
using namespace br::game;

static const char* kLog = "sdmc:/br3ds/wireless.txt";
static PrintConsole g_top, g_bottom;
static uint32_t g_now, g_began;

static void note(const char* f, ...) {
    char s[256];
    va_list a;
    va_start(a, f);
    std::vsnprintf(s, sizeof s, f, a);
    va_end(a);
    consoleSelect(&g_bottom);
    std::printf("%s\n", s);
    if (FILE* o = std::fopen(kLog, "a")) {
        std::fprintf(o, "%7.1f %s\n", (g_now - g_began) / 1000.f, s);
        std::fclose(o);
    }
}

// ------------------------------------------------------------------------------- measuring the air
// A probe goes to the other console and straight back. Three sizes, up to the largest the game sends.
constexpr uint16_t kProbeMagic = 0x5047;
struct Probe { uint16_t magic; uint8_t back, size; uint32_t no, at; };
static const int kSizes[3] = {64, 400, (int)kMaxPacket};

struct Meter {
    uint32_t next = 0;                     // what we send
    uint32_t sent[3] = {}, back[3] = {};
    uint32_t first = 0, last = 0, came = 0;   // what they send
    bool any = false;
    uint32_t slowest = 0;
    uint64_t total = 0;
    uint32_t spread[5] = {};               // round trips under 20, 50, 100, 200 ms, and above
    uint32_t backs() const { return back[0] + back[1] + back[2]; }
    float lostIn() const { const uint32_t n = last - first + 1; return any && n > came ? 100.f * (n - came) / n : 0; }
    float average() const { return backs() ? (float)total / backs() : 0; }
    float lostTrip(int k) const { return sent[k] ? 100.f * (sent[k] - std::min(sent[k], back[k])) / sent[k] : 0; }
};

struct Test {
    Wireless air;
    Meter meter[UDS_MAXNODES + 2];
    uint32_t probeAt = 0, probeGap = 0;
    std::unique_ptr<Host> host;
    std::unique_ptr<Client> me;
    std::string name;
    Rng dice;
    bool hosting = false, started = false;
    uint32_t startAt = 0, showAt = 0, overAt = 0, triedAt = 0;
    int matches = 0, jumps = 0, refused = 0, drops = 0;
    uint32_t awayUntil = 0;
    bool away = false;                     // dropped the connection on purpose
    uint32_t matchBegan = 0;
    bool counted = false, wasLinked = false;
    int partners = 0;

    void probe(int link, int size) {
        static uint8_t b[kMaxPacket];
        Meter& m = meter[link];
        const Probe p{kProbeMagic, 0, (uint8_t)size, m.next++, g_now};
        std::memcpy(b, &p, sizeof p);
        m.sent[size]++;
        air.send(link, b, kSizes[size]);
    }
    void probes() {
        if (g_now - probeAt < probeGap) return;
        probeAt = g_now;
        probeGap = (started || (me && me->state() == Client::State::Match) ? 250 : 60);
        const int size = dice.range(0, 2);
        if (!hosting) { if (air.linked()) probe(kHostLink, size); return; }
        udsConnectionStatus st;
        if (R_FAILED(udsGetConnectionStatus(&st))) return;
        partners = 0;
        for (int i = 1; i < 16; i++) if (st.node_bitmask >> i & 1) { probe(i + 1, size); partners++; }
    }
    void arrived(int link, const uint8_t* d, size_t n) {
        if (link < 1 || link > UDS_MAXNODES) return;
        Probe p;
        if (n >= sizeof p && (std::memcpy(&p, d, sizeof p), p.magic == kProbeMagic)) {
            Meter& m = meter[link];
            if (p.size > 2) return;
            if (p.back) {
                const uint32_t t = g_now - p.at;
                m.back[p.size]++;
                m.total += t;
                m.slowest = std::max(m.slowest, t);
                m.spread[t < 20 ? 0 : t < 50 ? 1 : t < 100 ? 2 : t < 200 ? 3 : 4]++;
            } else {
                if (!m.any || p.no < m.first) { m.first = m.last = p.no; m.came = 0; m.any = true; }
                m.last = std::max(m.last, p.no);
                m.came++;
                std::vector<uint8_t> echo(d, d + n);
                echo[2] = 1;
                air.send(link, echo.data(), n);
            }
            return;
        }
        if (hosting) host->packet(link, d, n, g_now);
        else if (link == kHostLink) me->packet(d, n, g_now);
    }

    Beacon beacon() const {
        Beacon b;
        b.version = kVersion;
        b.kind = Beacon::Test;
        b.players = host ? host->players() : 0;
        b.playing = host && host->playing();
        b.name = name;
        return b;
    }

    bool beHost() {
        hosting = true;
        Result r = air.open(beacon());
        if (R_FAILED(r)) { note("Couldn't host: %08lX", r); return false; }
        host = std::make_unique<Host>(Host::Config{
            [this](int link, const uint8_t* d, size_t n) {
                if (link == kLocalLink) me->packet(d, n, g_now);
                else air.send(link, d, n);
            }, systemRandom});
        me = std::make_unique<Client>(Client::Config{
            [this](const uint8_t* d, size_t n) { host->packet(kLocalLink, d, n, g_now); }, systemRandom});
        me->join(name, g_now);
        Options o;
        o.table.rounds = 1;
        me->update(g_now);
        host->update(g_now);
        me->options(o);
        u8 ch = 0;
        udsGetChannel(&ch);
        note("Hosting on channel %d", ch);
        return true;
    }

    void gone(int link) {
        host->linkLost(link, g_now);
        int on = 0;                        // consoles still on the air, us included
        udsConnectionStatus st;
        if (R_SUCCEEDED(udsGetConnectionStatus(&st))) on = __builtin_popcount(st.node_bitmask);
        const bool lost = host->players() > on;   // one that said goodbye has no place any more
        drops += lost;
        note(lost ? "Console %d: connection lost" : "Console %d left", link);
    }
    void dropOnPurpose() {
        if (hosting || !air.linked()) return;
        note("Connection dropped on purpose for 3 s");
        air.close();
        me->linkLost(g_now);
        wasLinked = false;
        away = true;
        awayUntil = g_now + 3000;
    }

    // Finds a host and connects; tried again every second until it works.
    void seek() {
        if (away) { if ((int32_t)(g_now - awayUntil) < 0) return; away = false; }
        if (g_now - triedAt < 1000) return;
        Result r = 0;
        for (const auto& f : air.scan(&r)) {
            if (f.beacon.kind != Beacon::Test) continue;
            if (f.beacon.version != kVersion) { note("%s has another version", f.beacon.name.c_str()); continue; }
            r = air.join(f);
            if (R_FAILED(r)) { note("Couldn't connect: %08lX", r); continue; }
            note("Connected to %s", f.beacon.name.c_str());
            g_now = (uint32_t)osGetTime();
            for (Meter& m : meter) m.any = false;
            break;
        }
        if (R_FAILED(r) && !air.linked()) note("Scan: %08lX", r);
        triedAt = g_now = (uint32_t)osGetTime();
    }

    void beGuest() {
        me = std::make_unique<Client>(Client::Config{
            [this](const uint8_t* d, size_t n) { air.send(kHostLink, d, n); }, systemRandom});
        note("Looking for a host...");
    }

    // The player: shows events quickly and presses something.
    void play() {
        Client& c = *me;
        if (c.state() != Client::State::Match) { showAt = 0; return; }
        refused += c.refused();
        if (c.jumped()) {
            c.arrived();
            if (c.view().no) { jumps++; note("The whole table came again (event %lu)", (unsigned long)c.view().no); }
            else { matchBegan = g_now; counted = false; }
            showAt = 0;
            c.finished();
            return;
        }
        if (showAt) {
            if ((int32_t)(g_now - showAt) < 0) return;
            showAt = 0;
            c.finished();
        }
        TableEvent e;
        if (c.next(e)) { showAt = (g_now + dice.range(10, 60)) | 1; return; }
        Results r;
        if (c.results(r) && !counted) {
            counted = true;
            matches++;
            overAt = g_now;
            note("Match %d done: %lu events in %.0f s", matches, (unsigned long)c.view().no, (g_now - matchBegan) / 1000.f);
        }
        if (!c.canAct()) return;
        const TableView& v = c.view();
        const int s = dice.range(0, 3), k = dice.range(0, 7), seat = c.seat();
        switch (v.phase) {
        case TPhase::Grab:
            if (v.seat[seat].held == Item::None) c.act(ActKind::Grab);
            else if (v.seat[seat].items[k] == Item::None) c.act(ActKind::Place, 0, k);
            break;
        case TPhase::Turn:
            if (v.seat[seat].items[k] != Item::None) c.act(ActKind::Use, 0, k);
            else if (dice.range(0, 2) == 0) c.act(ActKind::Take);
            break;
        case TPhase::Steal: if (v.seat[s].items[k] != Item::None) c.act(ActKind::Steal, s, k); break;
        case TPhase::Jam: if (s != seat) c.act(ActKind::Jam, s); break;
        case TPhase::Aim: if (v.alive(s)) c.act(ActKind::Shoot, s); break;
        default: break;
        }
    }

    // The host's player runs the matches one after another.
    void lead() {
        const Lobby& l = me->lobby();
        if (me->state() == Client::State::Match) {
            if (counted && g_now - overAt > 4000) { me->toLobby(); overAt = g_now; startAt = g_now + 3000; }
            return;
        }
        int here = 0, ready = 0;
        for (const auto& p : l.player) { here += p.here; ready += p.here && p.ready; }
        if (started && here < 2) { started = false; note("Everyone has gone: waiting again"); }
        if (started && here == ready && (int32_t)(g_now - startAt) >= 0) { me->start(); startAt = g_now + 2000; }
    }

    void frame() {
        if (!me) return;
        air.poll([this](int l, const uint8_t* d, size_t n) { arrived(l, d, n); },
                 [this](int l) { if (host) gone(l); });
        if (!hosting) {
            const bool linked = air.linked();
            if (wasLinked && !linked) {
                drops++;
                note("Connection lost");
                air.close();
                me->linkLost(g_now);
            }
            wasLinked = linked;
            if (!linked) { if (me->state() != Client::State::Lost) seek(); wasLinked = air.linked(); }
            else if (me->state() == Client::State::Off) me->join(name, g_now);
            if (me->state() == Client::State::Lobby && !me->lobby().player[me->me()].ready && g_now - triedAt > 500) {
                me->ready(true);
                triedAt = g_now;
            }
        }
        probes();
        // Off the air its messages can only wait; time still counts for giving up.
        if (hosting || air.linked()) me->update(g_now);
        if (hosting) {
            host->update(g_now);
            me->update(g_now);
            lead();
            air.announce(beacon());
        }
        play();
    }

    // ------------------------------------------------------------------------------- the screen
    const char* verdict() const {
        float in = 0, avg = 0;
        uint32_t n = 0;
        for (const Meter& m : meter) if (m.any) { in = std::max(in, m.lostIn()); avg = std::max(avg, m.average()); n += m.backs(); }
        if (n < 100) return "measuring...";
        if (avg > 250 || in > 40) return "\x1b[31mBAD\x1b[0m: local play would struggle";
        if (avg > 100 || in > 15 || drops > 0) return "\x1b[33mUSABLE\x1b[0m: slower, but it copes";
        return matches ? "\x1b[32mGOOD\x1b[0m" : "\x1b[32mGOOD\x1b[0m so far: wait for a match to finish";
    }
    void draw() {
        consoleSelect(&g_top);
        std::printf("\x1b[1;1H\x1b[36mBR3DS wireless test\x1b[0m   protocol %d   %s\x1b[K\n\x1b[K\n", kVersion, name.c_str());
        if (!me) {
            std::printf(" A  host (one console)\x1b[K\n B  join (the others)\x1b[K\n\x1b[K\n START  quit\x1b[K\n\x1b[J");
            return;
        }
        static const char* kState[] = {"looking for a host", "joining", "lobby", "playing", "stopped"};
        std::printf("%s, %s%s\x1b[K\n", hosting ? "Host" : "Guest", kState[(int)me->state()],
                    me->lobby().paused ? " (paused: waiting for the others)" : me->reconnecting() ? " (coming back)" : "");
        if (hosting && !started) {
            if (partners) std::printf("%d joined. \x1b[33mPress A when everyone is in.\x1b[0m\x1b[K\n", partners);
            else std::printf("Now press B on the other console.\x1b[K\n");
        } else if (hosting && me->state() == Client::State::Lobby && (int32_t)(startAt - g_now) > 0)
            std::printf("Measuring, match in %ld s\x1b[K\n", (long)((startAt - g_now) / 1000 + 1));
        else std::printf("\x1b[K\n");
        std::printf("\x1b[K\nconsole  lost  back avg/max   lost by size\x1b[K\n");
        for (int i = 1; i <= UDS_MAXNODES; i++) {
            const Meter& m = meter[i];
            if (!m.any && !m.backs()) continue;
            std::printf("  %2d   %4.1f%%  %4.0f/%4lu ms  %3.0f %3.0f %3.0f %%\x1b[K\n", i, m.lostIn(), m.average(),
                        (unsigned long)m.slowest, m.lostTrip(0), m.lostTrip(1), m.lostTrip(2));
        }
        const Wireless::Stats& s = air.stats;
        std::printf("\x1b[K\npackets out %lu  in %lu  refused %lu\x1b[K\n", (unsigned long)s.sent, (unsigned long)s.received, (unsigned long)s.sendFailed);
        std::printf("slowest send %.1f ms   last error %08lX\x1b[K\n", s.slowestSendMs, (unsigned long)s.lastError);
        std::printf("\x1b[K\nmatches finished %d   connections lost %d\x1b[K\n", matches, drops);
        std::printf("tables sent again %d   requests refused %d\x1b[K\n", jumps, refused);
        if (me->state() == Client::State::Match) {
            const TableView& v = me->view();
            std::printf("\x1b[K\nevent %lu, health", (unsigned long)v.no);
            for (const auto& p : v.seat) if (p.present) std::printf(" %d", p.hp);
            std::printf(", %d shells left\x1b[K\n", v.shellsLeft);
        }
        if (!hosting) std::printf("\x1b[K\nX: drop the connection for 3 seconds\x1b[K\n");
        std::printf("\x1b[K\n%s\x1b[K\n\x1b[K\nSTART quits and saves the report\x1b[K\n\x1b[J", verdict());
    }
    void report() {
        if (!me) return;
        for (int i = 1; i <= UDS_MAXNODES; i++) {
            const Meter& m = meter[i];
            if (!m.any && !m.backs()) continue;
            note("Console %d: lost %.1f%% of %lu, back avg %.0f max %lu ms", i, m.lostIn(), (unsigned long)(m.last - m.first + 1), m.average(), (unsigned long)m.slowest);
            note("  under 20/50/100/200/more ms: %lu %lu %lu %lu %lu", (unsigned long)m.spread[0], (unsigned long)m.spread[1],
                 (unsigned long)m.spread[2], (unsigned long)m.spread[3], (unsigned long)m.spread[4]);
            note("  round trips lost, small/middle/large: %.0f %.0f %.0f %%", m.lostTrip(0), m.lostTrip(1), m.lostTrip(2));
        }
        const Wireless::Stats& s = air.stats;
        note("out %lu in %lu refused %lu, slowest send %.1f ms, error %08lX", (unsigned long)s.sent, (unsigned long)s.received,
             (unsigned long)s.sendFailed, s.slowestSendMs, (unsigned long)s.lastError);
        note("matches %d, connections lost %d, tables again %d, refused %d", matches, drops, jumps, refused);
    }
};

static std::string nickname() {
    u16 raw[0x1C / 2] = {};
    char out[64] = {};
    if (R_SUCCEEDED(cfguInit())) {
        CFGU_GetConfigInfoBlk2(0x1C, 0x000A0000, raw);
        cfguExit();
    }
    raw[10] = 0;
    utf16_to_utf8((uint8_t*)out, raw, sizeof out - 1);
    return cleanName(out);
}

int main() {
    gfxInitDefault();
    consoleInit(GFX_TOP, &g_top);
    consoleInit(GFX_BOTTOM, &g_bottom);
    aptSetSleepAllowed(false);             // closing the lid would cut the connection
    mkdir("sdmc:/br3ds", 0777);
    std::remove(kLog);
    g_now = g_began = (uint32_t)osGetTime();

    auto t = std::make_unique<Test>();
    t->dice.reseed((uint32_t)svcGetSystemTick());
    t->name = nickname();
    if (t->name.empty()) t->name = "3DS";
    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    note("%s 3DS, %s", isNew ? "New" : "Old", t->name.c_str());
    const bool random = randomInit();
    if (!random) note("No system randomness: can't host");
    const Result r = t->air.init();
    if (R_FAILED(r)) note("No wireless: %08lX (is it switched on?)", r);

    // For unattended runs: sdmc:/br3ds/wtest.txt holds "host" or "join", the number of players, the seconds to
    // run, and the seconds to wait first, and when to drop the connection (0: never).
    char role[8] = "";
    int want = 2, seconds = 0, wait = 0, dropAt = 0;
    if (FILE* f = std::fopen("sdmc:/br3ds/wtest.txt", "r")) {
        if (std::fscanf(f, "%7s %d %d %d %d", role, &want, &seconds, &wait, &dropAt) < 1) role[0] = 0;
        std::fclose(f);
    }
    while (aptMainLoop()) {
        g_now = (uint32_t)osGetTime();
        hidScanInput();
        u32 down = hidKeysDown();
        if (role[0]) {
            if (!t->me) down |= g_now - g_began < (uint32_t)wait * 1000 ? 0 : role[0] == 'h' ? KEY_A : KEY_B;
            else if (t->hosting && !t->started && t->host->players() >= want) down |= KEY_A;
            if (dropAt && t->me && t->me->state() == Client::State::Match && t->me->view().no > 25 && g_now - g_began > (uint32_t)dropAt * 1000) { down |= KEY_X; dropAt = 0; }
            if (seconds && g_now - g_began > (uint32_t)seconds * 1000) down |= KEY_START;
        }
        if (down & KEY_START) break;
        if (!t->me && t->air.ready()) {
            if (down & KEY_A && random) { if (!t->beHost()) { t->host.reset(); t->me.reset(); t->hosting = false; } }
            else if (down & KEY_B) t->beGuest();
        } else if (t->hosting && !t->started && down & KEY_A && t->host->players() > 1) {
            t->started = true;
            t->startAt = g_now + 15000;
            note("Measuring for 15 seconds");
        }
        if (t->me && down & KEY_X) t->dropOnPurpose();
        t->frame();
        t->draw();
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    t->report();
    if (t->host) {                         // so that the others hear it is over
        t->host->close(g_now);
        for (int k = 0; k < 30; k++) {
            t->air.poll([&](int l, const uint8_t* d, size_t n) { t->host->packet(l, d, n, g_now); }, [](int) {});
            t->host->update(g_now);
            gspWaitForVBlank();
        }
    } else if (t->me) t->me->leave(g_now);
    t->me.reset();
    t->air.exit();
    randomExit();
    gfxExit();
    return 0;
}
