// Whole tables between several consoles, each with its own TableSession: over a make-believe link that can be cut, over
// real TCP connections, and through the real relay (set BR_RELAY=port to a running server/relay.py; skipped without).
#include <cstring>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "check.h"
#include "game/table_session.h"
#include "net/tcp_link.h"

using namespace br;
using namespace br::game;
using namespace br::net;

namespace {
// A console whose player takes whatever is allowed, a little after everything has been shown.
struct Console {
    std::unique_ptr<TableSession> s;
    Rng dice{1};
    bool holds = false;                    // its table is still loading
    int jumps = 0, matches = 0, showing = 0;
    bool done = false;
    void play() {
        Client& c = s->me();
        if (c.state() == Client::State::Lobby) {
            done = false;
            if (!s->hosting() && c.me() >= 0 && !c.lobby().player[c.me()].ready) c.ready(true);
            return;
        }
        if (c.state() != Client::State::Match || holds) return;
        if (c.jumped()) { jumps++; showing = 0; c.arrived(); c.finished(); return; }
        if (showing && --showing) return;
        TableEvent e;
        if (c.next(e)) { c.finished(); showing = dice.range(1, 3); return; }
        Results r;
        if (c.results(r) && !done) { done = true; matches++; }
        if (!c.canAct()) return;
        const TableView& v = c.view();
        const int me = c.seat(), a = dice.range(0, 3), k = dice.range(0, 7);
        switch (v.phase) {
        case TPhase::Grab:
            if (v.seat[me].held == Item::None) c.act(ActKind::Grab);
            else if (v.seat[me].items[k] == Item::None) c.act(ActKind::Place, 0, k);
            break;
        case TPhase::Turn: if (v.seat[me].items[k] != Item::None && dice.range(0, 1)) c.act(ActKind::Use, 0, k); else c.act(ActKind::Take); break;
        case TPhase::Steal: if (v.seat[a].items[k] != Item::None) c.act(ActKind::Steal, a, k); break;
        case TPhase::Jam: if (a != me) c.act(ActKind::Jam, a); break;
        case TPhase::Aim: if (v.alive(a)) c.act(ActKind::Shoot, a); break;
        default: break;
        }
    }
};

struct Room {
    uint32_t now = 5000;
    std::vector<std::unique_ptr<Console>> c;
    bool real = false;                     // real connections need real time
    Console& add(std::unique_ptr<TableSession> s) {
        c.push_back(std::make_unique<Console>());
        c.back()->dice.reseed((uint32_t)c.size() * 77);
        c.back()->s = std::move(s);
        if (c.back()->s->hosting()) c.back()->s->haste = 20.f;
        return *c.back();
    }
    void step() {
        now += 16;
        if (real) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        for (auto& k : c) { k->s->update(now); k->play(); }
    }
    template <class F> bool until(F f, uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 16) { if (f()) return true; step(); }
        return f();
    }
    int here() const {
        int n = 0;
        for (const auto& p : c[0]->s->me().lobby().player) n += p.here;
        return n;
    }
};

// Two consoles' ends of a link made of thin air.
struct Air { std::deque<std::pair<int, Bytes>> up, down; bool cut = false; int link = 2; };
struct AirHost : Link {
    std::vector<Air*> air;
    AirHost() { state_ = State::Open; }
    void update(uint32_t) override {
        for (Air* a : air) while (!a->up.empty()) { auto p = std::move(a->up.front()); a->up.pop_front(); packet(p.first, p.second.data(), p.second.size()); }
    }
    void send(int l, const uint8_t* d, size_t n) override { for (Air* a : air) if (a->link == l && !a->cut) a->down.push_back({l, Bytes(d, d + n)}); }
};
struct AirGuest : Link {
    Air& a;
    explicit AirGuest(Air& air) : a(air) { state_ = State::Open; }
    void update(uint32_t) override {
        state_ = a.cut ? State::Down : State::Open;
        while (!a.down.empty()) { auto p = std::move(a.down.front()); a.down.pop_front(); packet(kHostLink, p.second.data(), p.second.size()); }
    }
    void send(int, const uint8_t* d, size_t n) override { if (!a.cut) a.up.push_back({a.link, Bytes(d, d + n)}); }
};

Rng g_dice(99);
uint32_t rnd() { return g_dice.next(); }
net::Options shortMatch() { net::Options o; o.table.rounds = 1; o.table.skipIntro = true; return o; }
const uint32_t kLong = 60 * 60 * 1000;
} // namespace

TEST(session_bots) {
    Room r;
    Console& me = r.add(TableSession::host(rnd, "YOU", 3, nullptr, r.now));
    me.s->options(shortMatch());
    CHECK(r.until([&] { return me.s->canStart(); }, 5000) && r.here() == 4);
    CHECK(!me.s->addBot(r.now));
    for (int i = 1; i < 4; i++) CHECK(me.s->isBot(i));
    CHECK(!me.s->isBot(0));
    me.s->kick(2);
    CHECK(r.until([&] { return r.here() == 3; }, 2000) && !me.s->isBot(2));
    CHECK(me.s->addBot(r.now) && r.until([&] { return r.here() == 4 && me.s->canStart(); }, 3000));
    CHECK(me.s->me().lobby().player[2].name == "BOT TWO");
    for (int match = 1; match <= 2; match++) {   // two, one after the other, at the same table
        me.s->me().start();
        CHECK(r.until([&] { return me.matches == match; }, kLong));
        me.s->me().toLobby();
        CHECK(r.until([&] { return me.s->canStart(); }, 60000));
    }
    CHECK(me.s->over() == nullptr);
}

TEST(session_link) {
    Air a, b;
    b.link = 3;
    Room r;
    auto door = std::make_unique<AirHost>();
    door->air = {&a, &b};
    Console& host = r.add(TableSession::host(rnd, "HOST", 1, std::move(door), r.now));
    host.s->options(shortMatch());
    Console& anna = r.add(TableSession::join(rnd, "ANNA", std::make_unique<AirGuest>(a)));
    Console& ben = r.add(TableSession::join(rnd, "BEN", std::make_unique<AirGuest>(b)));
    CHECK(r.until([&] { return r.here() == 4 && host.s->canStart(); }, 5000));
    CHECK(anna.s->me().lobby().options.table.rounds == 1);

    // nothing is dealt while a table is still loading
    ben.holds = true;
    host.s->me().start();
    r.until([] { return false; }, 5000);
    CHECK(host.s->me().state() == Client::State::Match && host.s->me().lobby().player[anna.s->me().me()].arrived);
    CHECK(!host.s->me().canAct() || host.s->me().view().phase == TPhase::Grab);
    const uint32_t shown = host.s->me().view().no;
    ben.holds = false;
    CHECK(r.until([&] { return host.s->me().view().no > shown + 12; }, 60000));

    // the connection breaks in the middle, and comes back to the same seat
    const int seat = anna.s->me().seat();
    a.cut = true;
    r.until([] { return false; }, 7000);
    CHECK(anna.s->away());
    a.cut = false;
    CHECK(r.until([&] { return !anna.s->away(); }, 8000) && anna.s->me().seat() == seat && anna.jumps == 2);
    CHECK(r.until([&] { return host.matches == 1 && anna.matches == 1 && ben.matches == 1; }, kLong));
    CHECK(writeSnapshot(anna.s->me().view()) == writeSnapshot(host.s->me().view()));

    host.s->me().toLobby();
    CHECK(r.until([&] { return host.s->canStart(); }, 90000) && r.here() == 4);
    host.s->kick(ben.s->me().me());
    CHECK(r.until([&] { return ben.s->over() != nullptr; }, 3000));
    CHECK(std::string(ben.s->over()) == "THE HOST SENT YOU AWAY");
    host.s->leave(r.now);
    CHECK(r.until([&] { return anna.s->over() != nullptr; }, 3000));
    CHECK(std::string(anna.s->over()) == "THE HOST CLOSED THE TABLE");
}

TEST(session_addresses) {
    std::string h;
    int p = 0;
    CHECK(splitAddress("192.168.1.20", 5, h, p) && h == "192.168.1.20" && p == 5);
    CHECK(splitAddress(" play.example.org:8000 ", 5, h, p) && h == "play.example.org" && p == 8000);
    for (const char* bad : {"", ":5", "a:", "a:0", "a:70000", "a b/c", "a:5:6", "a:-1"}) CHECK(!splitAddress(bad, 5, h, p));
    CHECK(cleanCode("abc-def") == "ABCDEF" && cleanCode(" ab cd 23") == "ABCD23");
    for (const char* bad : {"", "ABC", "ABCDEFG", "ABCDEFGH", "ABC_EF", "ABCDE0"}) CHECK(cleanCode(bad).empty());
    CHECK(showCode("ABCDEF") == "ABC-DEF");
}

// The same over real connections: join, play, drop out and come back, finish, go home.
static void overWire(Room& r, Console& host, const std::function<std::unique_ptr<Link>()>& in) {
    host.s->options(shortMatch());
    Console& anna = r.add(TableSession::join(rnd, "ANNA", in()));
    Console& ben = r.add(TableSession::join(rnd, "BEN", in()));
    CHECK(r.until([&] { return r.here() == 3 && host.s->canStart(); }, 60000));
    if (g_fail) { std::printf("  %s\n", anna.s->over() ? anna.s->over() : "nobody came"); return; }
    host.s->me().start();
    CHECK(r.until([&] { return ben.s->me().view().no > 15; }, 200000));
    // the line breaks: it calls again
    const int seat = ben.s->me().seat();
    ben.s->hangUp(r.now);
    CHECK(r.until([&] { return ben.jumps == 2 && ben.s->me().seat() == seat; }, 200000));
    CHECK(r.until([&] { return host.matches == 1 && anna.matches == 1 && ben.matches == 1; }, kLong));
    CHECK(writeSnapshot(anna.s->me().view()) == writeSnapshot(host.s->me().view()));
    host.s->me().toLobby();
    CHECK(r.until([&] { return host.s->canStart(); }, 200000));
    anna.s->leave(r.now);
    CHECK(r.until([&] { return r.here() == 2; }, 60000));
    host.s->leave(r.now);
    CHECK(r.until([&] { return ben.s->over() != nullptr; }, 60000));
}

TEST(session_direct) {
    CHECK(internetInit());
    Room r;
    r.real = true;
    auto door = std::make_unique<DirectHost>(0);
    CHECK(door->state() == Link::State::Open);
    const int port = door->port();
    Console& host = r.add(TableSession::host(rnd, "HOST", 0, std::move(door), r.now));
    // strangers: one that says nothing, one that talks nonsense
    Tcp quiet, loud;
    CHECK(quiet.connect("127.0.0.1", port, r.now) && loud.connect("127.0.0.1", port, r.now));
    loud.send(Bytes(300, 0x55));
    overWire(r, host, [&] { return std::make_unique<DirectGuest>("127.0.0.1", port); });
    r.until([&] { quiet.update(r.now); loud.update(r.now); return quiet.state() == Tcp::State::Closed && loud.state() == Tcp::State::Closed; }, 60000);
    CHECK(quiet.state() == Tcp::State::Closed && loud.state() == Tcp::State::Closed);
    // nobody there
    Room e;
    e.real = true;
    Console& lost = e.add(TableSession::join(rnd, "CLEO", std::make_unique<DirectGuest>("127.0.0.1", 1)));
    CHECK(e.until([&] { return lost.s->over() != nullptr; }, 200000));
}

TEST(session_relay_address) {
    std::string h;
    int p = 0;
    bool web = true;
    CHECK(relayAddress("play.example.org", h, p, web) && h == "play.example.org" && p == kRelayPort && !web);
    CHECK(relayAddress("play.example.org:80", h, p, web) && p == 80 && web);
    CHECK(relayAddress(" https://BR3DS-relay.me.workers.dev/ ", h, p, web) && h == "br3ds-relay.me.workers.dev" && p == 80 && web);
    CHECK(relayAddress("br3ds-relay.me.workers.dev", h, p, web) && p == 80 && web);
    CHECK(relayAddress("ws://10.0.0.2:8080", h, p, web) && h == "10.0.0.2" && p == 8080 && web);
    for (const char* bad : {"", "http://", "http://a/b", ".workers.dev:x"}) CHECK(!relayAddress(bad, h, p, web));
}

// BR_RELAY=port, or BR_RELAY=http:port to speak to it as to a web host's
TEST(session_relay) {
    const char* env = std::getenv("BR_RELAY");
    const bool web = env && !std::strncmp(env, "http:", 5);
    if (web) env += 5;
    if (!env) { std::printf("  (skipped: no BR_RELAY)\n"); return; }
    const int port = std::atoi(env);
    CHECK(internetInit());
    Room r;
    r.real = true;
    Console& host = r.add(TableSession::host(rnd, "HOST", 0, std::make_unique<RelayHost>("127.0.0.1", port, web), r.now));
    CHECK(r.until([&] { return host.s->link()->state() == Link::State::Open; }, 60000));
    const std::string code = cleanCode(host.s->link()->address());
    CHECK(code.size() == (size_t)kCodeLetters);
    if (code.empty()) return;
    // on the list only while its host wants that
    RelayList list("127.0.0.1", port, web);
    const auto seen = [&] { list.update(r.now); return list.rows().size(); };
    CHECK(r.until([&] { seen(); return list.answered(); }, 60000) && !seen());
    host.s->listed(true);
    CHECK(r.until([&] { return seen() == 1; }, 60000));
    if (!list.rows().empty()) {
        const auto& q = list.rows()[0];
        CHECK(q.code == code && q.name == "HOST" && q.players == 1 && q.limit == 4 && !q.playing && q.version == kVersion);
    }
    host.s->listed(false);
    CHECK(r.until([&] { return !seen(); }, 60000) && list.trouble().empty());
    overWire(r, host, [&] { return std::make_unique<RelayGuest>("127.0.0.1", port, code, web); });
    Room e;
    e.real = true;
    Console& lost = e.add(TableSession::join(rnd, "CLEO", std::make_unique<RelayGuest>("127.0.0.1", port, "AAAAAA", web)));
    CHECK(e.until([&] { return lost.s->over() != nullptr; }, 60000));
    CHECK(std::string(lost.s->over()) == "NO TABLE HAS THAT CODE");
}
