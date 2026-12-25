// Host tests for the multiplayer connection, referee and player side (src/net), over a simulated bad network.
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>

#include "check.h"
#include "net/client.h"
#include "net/host.h"

using namespace br::game;
using namespace br::net;

// ------------------------------------------------------------------------------------ the bad network
struct Weather { int loss = 0, twice = 0, minMs = 0, maxMs = 0; };   // percent, milliseconds
static const Weather kClear{0, 0, 1, 1}, kRough{20, 10, 5, 180};

struct Flight { uint32_t at; int link; bool toHost; Bytes data; };

struct World {
    uint32_t now = 0xFFFFF000u;            // the clock wraps round soon after the start
    Rng dice;
    Weather weather;
    std::vector<Flight> air;
    std::unique_ptr<Host> host;
    struct Bot {
        std::unique_ptr<Client> c;
        bool cut = false;                  // its wireless is off
        bool idle = false;                 // connected, but its player does nothing
        uint32_t busyUntil = 0;
        int slowness = 300;                // the longest it takes to show an event
        std::vector<TableEvent> seen;
        int refused = 0, jumps = 0, lastLeft = -1;
    };
    Bot bot[5];
    uint64_t steps = 0;
    size_t biggest = 0;

    explicit World(uint32_t seed, Weather w) : dice(seed), weather(w) {
        auto rnd = [this] { return dice.next(); };
        host = std::make_unique<Host>(Host::Config{[this](int link, const uint8_t* d, size_t n) { fly(link, false, d, n); }, rnd});
        for (int i = 0; i < 5; i++)
            bot[i].c = std::make_unique<Client>(Client::Config{[this, i](const uint8_t* d, size_t n) { fly(i, true, d, n); }, rnd});
    }
    void fly(int link, bool toHost, const uint8_t* d, size_t n) {
        biggest = std::max(biggest, n);
        CHECK(n <= kMaxPacket);
        if (bot[link].cut) return;
        const Weather w = link == kLocalLink ? kClear : weather;   // the host's own player isn't on the air
        if (dice.range(0, 99) < w.loss) return;
        const int copies = 1 + (dice.range(0, 99) < w.twice);
        for (int k = 0; k < copies; k++) air.push_back({now + dice.range(w.minMs, w.maxMs), link, toHost, Bytes(d, d + n)});
    }
    void deliver() {
        for (size_t i = 0; i < air.size();) {
            if ((int32_t)(now - air[i].at) < 0) { i++; continue; }
            Flight f = std::move(air[i]);
            air[i] = std::move(air.back());
            air.pop_back();
            if (bot[f.link].cut) continue;
            if (f.toHost) host->packet(f.link, f.data.data(), f.data.size(), now);
            else bot[f.link].c->packet(f.data.data(), f.data.size(), now);
        }
    }
    // One player's console for one frame: shows events, then chooses something.
    void live(int i) {
        Bot& b = bot[i];
        Client& c = *b.c;
        c.update(now);
        if (c.state() != Client::State::Match) { b.busyUntil = 0; return; }
        b.refused += c.refused();
        if (c.jumped()) { b.jumps++; b.busyUntil = 0; c.arrived(); c.finished(); return; }
        if (b.busyUntil) {
            if ((int32_t)(now - b.busyUntil) < 0) return;
            b.busyUntil = 0;
            c.finished();
        }
        TableEvent e;
        if (c.next(e)) {
            b.seen.push_back(e);
            const bool secret = e.type == TEv::ShellSeen || e.type == TEv::PhoneMessage;
            CHECK_EQ(e.hidden, secret && e.seat != c.seat());
            if (e.hidden) CHECK(e.shell == Shell::Blank && e.a == 0);
            b.busyUntil = (now + dice.range(1, b.slowness)) | 1;
            return;
        }
        b.lastLeft = c.secondsLeft(now);
        if (!b.idle && c.canAct()) choose(c);
    }
    void choose(Client& c) {
        const TableView& v = c.view();
        const int s = dice.range(0, 3), k = dice.range(0, 7), me = c.seat();
        switch (v.phase) {
        case TPhase::Grab:
            if (v.seat[me].held == Item::None) c.act(ActKind::Grab);
            else if (v.seat[me].items[k] == Item::None) c.act(ActKind::Place, 0, k);
            break;
        case TPhase::Turn:
            if (v.seat[me].items[k] != Item::None && dice.range(0, 1)) c.act(ActKind::Use, 0, k);
            else c.act(ActKind::Take);
            break;
        case TPhase::Steal: if (v.seat[s].items[k] != Item::None) c.act(ActKind::Steal, s, k); break;
        case TPhase::Jam: if (s != me) c.act(ActKind::Jam, s); break;
        case TPhase::Aim: if (v.alive(s)) c.act(ActKind::Shoot, s); break;
        default: break;
        }
    }
    void step(uint32_t ms = 16) {
        now += ms;
        steps++;
        deliver();
        host->update(now);
        for (int i = 0; i < 5; i++) live(i);
    }
    template <class F> bool until(F f, uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 16) { if (f()) return true; step(); }
        return f();
    }
    void run(uint32_t ms) { until([] { return false; }, ms); }

    // Players 0..n-1 join, get ready, and the host starts.
    bool begin(int n, bool timers = false, int rounds = 3) {
        static const char* kNames[] = {"HOST", "ANNA", "BEN", "CLEO", "DAN"};
        for (int i = 0; i < n; i++) {
            bot[i].c->join(kNames[i], now);
            if (!until([&] { return bot[i].c->state() == Client::State::Lobby; }, 9000)) return false;
            if (i) bot[i].c->ready(true);
        }
        Options o;
        o.timers = timers;
        o.table.rounds = rounds;
        o.table.skipIntro = rounds == 2;
        bot[0].c->options(o);
        if (!until([&] {
                const Lobby& l = bot[0].c->lobby();
                int ready = 0;
                for (const auto& p : l.player) ready += p.here && p.ready;
                return ready == n && l.options.timers == timers && l.options.table.rounds == rounds && l.options.table.skipIntro == (rounds == 2);
            }, 9000)) return false;
        bot[0].c->start();
        return until([&] {
            for (int i = 0; i < n; i++) if (bot[i].c->state() != Client::State::Match) return false;
            return true;
        }, 9000);
    }
    bool over() const { return host->view().phase == TPhase::MatchOver; }
};

static bool same(const TableView& a, const TableView& b) { return writeSnapshot(a) == writeSnapshot(b); }

// The view everybody shares says the same as the rules it came from.
static void agrees(const Host& h) {
    const TableRules& r = h.rules();
    const TableView& v = h.view();
    CHECK(v.phase == r.phase());
    CHECK_EQ(v.round, r.round());
    CHECK_EQ(v.maxHp, r.maxHealth());
    CHECK_EQ(v.clockwise, r.clockwise());
    CHECK_EQ(v.sawed, r.sawed());
    if (v.phase >= TPhase::Turn && v.phase <= TPhase::Aim) {
        CHECK_EQ(v.turn, r.turn());
        CHECK_EQ(v.shellsLeft, r.shells().size());
    }
    for (int s = 0; s < kSeats; s++) {
        CHECK_EQ(v.seat[s].present, r.present(s));
        CHECK_EQ(v.seat[s].hp, r.health(s));
        CHECK_EQ(v.seat[s].jammed, r.jammed(s));
        CHECK_EQ(v.seat[s].taking, r.taking(s));
        CHECK(v.seat[s].held == r.held(s));
        for (int k = 0; k < kGridSlots; k++) CHECK(v.seat[s].items[k] == r.inventory(s).slots[k].item);
    }
}

// ------------------------------------------------------------------------------------------ channel
TEST(net_channel) {
    // 2,000 messages each way over terrible air: all there, once, in order.
    Rng dice(3);
    Channel a, b;
    uint32_t now = 0xFFFFFF00u;
    a.open(77, now);
    b.open(77, now);
    std::vector<std::pair<uint32_t, std::pair<int, Bytes>>> air;
    int sent[2] = {0, 0}, got[2] = {0, 0};
    for (int step = 0; step < 200000 && (got[0] < 2000 || got[1] < 2000); step++, now += 16) {
        for (int s = 0; s < 2; s++) {
            Channel& c = s ? b : a;
            for (int k = c.idle() || !dice.range(0, 30) ? dice.range(1, 12) : 0; k > 0 && sent[s] < 2000; k--) {
                Writer w;
                w.u32(sent[s]++);
                w.b.resize(4 + dice.range(0, 300), (uint8_t)s);
                c.send(w.b);
            }
            Bytes p;
            while (c.update(now, p)) {
                CHECK(p.size() <= kMaxPacket);
                for (int n = dice.range(0, 9) < 4 ? 0 : dice.range(1, 2); n > 0; n--) air.push_back({now + dice.range(0, 400), {1 - s, p}});
            }
        }
        for (size_t i = 0; i < air.size();) {
            if ((int32_t)(now - air[i].first) < 0) { i++; continue; }
            auto f = air[i];
            air.erase(air.begin() + i);
            Reader r(f.second.second);
            Header h;
            std::vector<Bytes> in;
            CHECK(Header::read(r, h) && h.cookie == 77);
            CHECK((f.second.first ? b : a).receive(r, now, in));
            for (const Bytes& m : in) { Reader q(m); CHECK_EQ(q.u32(), got[f.second.first]++); }
        }
        CHECK(!a.dead(now) && !b.dead(now));
    }
    CHECK_EQ(got[0], 2000);
    CHECK_EQ(got[1], 2000);
    now += kSilenceMs + 1;
    CHECK(a.dead(now));
}

TEST(net_messages_round_trip) {
    TableView v;
    v.no = 123456; v.moment = 60000; v.phase = TPhase::Aim; v.turn = 3; v.lives = 4; v.blanks = 3; v.shellsLeft = 5; v.maxHp = 5;
    v.clockwise = false;
    v.seat[3].present = true; v.seat[3].hp = 5; v.seat[3].items[7] = Item::Remote;
    const Bytes b = writeSnapshot(v);
    Reader r(b.data() + 1, b.size() - 1);
    TableView w;
    CHECK(readSnapshot(r, w));
    CHECK(same(v, w) && w.seat[3].items[7] == Item::Remote);
    TableEvent e{TEv::RoundWon, 2, -1, Item::None, Shell::Live, 80000, -3, true}, f;
    uint32_t no;
    const Bytes c = writeEvent(9, e);
    Reader q(c.data() + 1, c.size() - 1);
    CHECK(readEvent(q, no, f));
    CHECK(no == 9 && f.type == e.type && f.seat == 2 && f.target == -1 && f.a == 80000 && f.b == -3 && f.hidden && f.shell == Shell::Live);
    Options o;
    o.timers = true;
    o.table.rounds = 2;
    o.table.round[1].loads[2] = {3, 1, 4};
    Lobby l;
    l.options = o;
    for (int i = 0; i < 4; i++) l.player[i] = {true, true, true, false, (int8_t)i, std::string(kMaxName, 'W')};
    const Bytes d = l.write();
    CHECK(d.size() <= kMaxMessage);
    Reader z(d.data() + 1, d.size() - 1);
    Lobby m;
    CHECK(Lobby::read(z, m));
    CHECK(m.write() == d);
}

TEST(net_names) {
    CHECK(cleanName("  ANNA ") == "ANNA");
    CHECK(cleanName("A\nB\x01\x7f") == "AB");
    CHECK(cleanName("\xC5\xBDofie") == "\xC5\xBDofie");
    CHECK(cleanName("\xFF\xC5") == "");
    CHECK(cleanName("\xE2\x80\xAE" "evil") == "evil");          // no turning the text round
    CHECK(cleanName("\xC0\x80\xE0\x80\x80x") == "x");            // no overlong forms
    std::string many;
    for (int i = 0; i < 40; i++) many += "\xE3\x81\x82";
    CHECK(cleanName(many).size() == 30);
}

// -------------------------------------------------------------------------------------------- lobby
TEST(net_lobby) {
    World w(1, kClear);
    CHECK(w.begin(2));
    CHECK(w.bot[1].c->lobby().player[1].name == "ANNA");
    CHECK((w.bot[0].c->seat() - w.bot[1].c->seat()) % 2 == 0);    // two players face each other
    w.bot[2].c->join("LATE", w.now);
    CHECK(w.until([&] { return w.bot[2].c->state() == Client::State::Lost; }, 9000));
    CHECK(w.bot[2].c->lostWhy() == Reason::Playing);
}

TEST(net_lobby_rules) {
    World w(2, kClear);
    for (int i = 0; i < 4; i++) { w.bot[i].c->join(i ? "" : "H", w.now); w.run(200); }
    CHECK(w.bot[3].c->lobby().player[3].name == "PLAYER 4");
    w.bot[4].c->join("FIFTH", w.now);
    w.run(500);
    CHECK(w.bot[4].c->state() == Client::State::Lost && w.bot[4].c->lostWhy() == Reason::Full);
    w.bot[0].c->start();                   // nobody is ready
    w.run(300);
    CHECK(!w.host->playing());
    w.bot[1].c->ready(true); w.bot[2].c->ready(true); w.bot[3].c->ready(true);
    w.bot[1].c->start();                   // not the host
    w.bot[1].c->kick(2);
    w.bot[1].c->kick(0);
    w.run(300);
    CHECK(!w.host->playing() && w.host->players() == 4);
    w.bot[0].c->kick(0);                   // not yourself
    w.bot[0].c->kick(2);
    w.run(300);
    CHECK(w.bot[2].c->state() == Client::State::Lost && w.bot[2].c->lostWhy() == Reason::Kicked);
    w.bot[3].c->leave(w.now);
    w.run(300);
    CHECK_EQ(w.host->players(), 2);
    w.bot[0].c->start();
    w.run(300);
    CHECK(w.host->playing());
}

TEST(net_no_host) {
    World w(3, kClear);
    w.bot[1].cut = true;
    w.bot[1].c->join("ALONE", w.now);
    w.run(Client::kJoinMs + 200);
    CHECK(w.bot[1].c->state() == Client::State::Lost && w.bot[1].c->lostWhy() == Reason::NoAnswer);
}

TEST(net_versions) {
    World w(4, kClear);
    Writer x;
    x.u16(kMagic); x.u8(kVersion + 1); x.u8(9); x.u32(5); x.u8(1);
    w.host->packet(1, x.b.data(), x.b.size(), w.now);
    CHECK_EQ((int)w.air.size(), 1);
    CHECK(!w.air.empty() && w.air[0].data.size() == 9 && w.air[0].data[8] == (uint8_t)Reason::Version);
    w.air.clear();
    // and a player meeting a newer host
    Bytes hi;
    Client c({[&](const uint8_t* d, size_t n) { hi.assign(d, d + n); }, [] { return 1234u; }});
    c.join("X", 0);
    c.update(0);
    CHECK(hi.size() > kHeader);
    hi[2] = kVersion + 1;
    c.packet(hi.data(), hi.size(), 5);
    CHECK(c.state() == Client::State::Lost && c.lostWhy() == Reason::Version);
}

// ------------------------------------------------------------------------------------------ matches
static void wholeMatch(uint32_t seed, Weather air, int n) {
    World w(seed, air);
    CHECK(w.begin(n));
    for (int k = 0; !w.over() && k < 400000; k++) { w.step(); agrees(*w.host); }
    CHECK(w.over());
    CHECK(w.until([&] {
        for (int i = 0; i < n; i++) { Results r; if (w.bot[i].c->behind() || !w.bot[i].c->results(r) || w.bot[i].busyUntil) return false; }
        return true;
    }, 30000));
    for (int i = 0; i < n; i++) {
        CHECK(same(w.bot[i].c->view(), w.host->view()));
        CHECK_EQ(w.bot[i].jumps, 1);       // the first snapshot only: loss alone never costs a resync
        CHECK_EQ(w.bot[i].seen.size(), w.host->view().no);
    }
    Results r;
    w.bot[n - 1].c->results(r);
    CHECK_EQ(r.cash[0] + r.cash[1] + r.cash[2] + r.cash[3], 225000u);
    // and again, from the lobby
    w.bot[0].c->toLobby();
    CHECK(w.until([&] { return w.bot[n - 1].c->state() == Client::State::Lobby; }, 5000));
    for (int i = 1; i < n; i++) w.bot[i].c->ready(true);
    CHECK(w.until([&] {
        for (int i = 0; i < n; i++) if (!w.bot[0].c->lobby().player[i].ready) return false;
        return true;
    }, 5000));
    w.bot[0].c->start();
    CHECK(w.until([&] { return w.host->view().no > 20 && !w.over(); }, 60000));
}

TEST(net_match_clear) { for (uint32_t s = 1; s <= 12; s++) wholeMatch(s, kClear, 2 + s % 3); }
TEST(net_match_rough) { for (uint32_t s = 1; s <= 24; s++) wholeMatch(100 + s, kRough, 2 + s % 3); }

TEST(net_shells_not_guessable_from_seed) {
    // The rules' own 32-bit seed must not decide the shells.
    World w(9, kClear);
    CHECK(w.begin(2));
    CHECK(w.until([&] { return w.host->view().phase == TPhase::Turn; }, 60000));
    int alike = 0;
    for (uint32_t seed = 0; seed < 2000; seed++) {
        Rng r(seed);
        alike += !std::memcmp(r.s, w.host->rules().rng.s, sizeof r.s);
    }
    CHECK_EQ(alike, 0);
}

TEST(net_drop_and_return) {
    // Wireless off for a while, at random moments; everyone ends up with the same table.
    int returns = 0;
    for (uint32_t seed = 1; seed <= 16; seed++) {
        World w(200 + seed, seed % 2 ? kRough : kClear);
        const int n = 2 + seed % 3;
        CHECK(w.begin(n));
        for (int k = 0; k < 6 && !w.over(); k++) {
            w.run(w.dice.range(500, 9000));
            const int who = w.dice.range(1, n - 1), seat = w.bot[who].c->seat(), jumps = w.bot[who].jumps;
            w.bot[who].cut = true;
            w.run(w.dice.range(100, 40000));
            CHECK(w.host->rules().present(seat));      // the seat is kept
            w.bot[who].cut = false;
            CHECK(w.until([&] { return !w.bot[who].c->reconnecting(); }, 8000));
            CHECK(w.bot[who].c->state() == Client::State::Match);
            CHECK_EQ(w.bot[who].c->seat(), seat);
            returns += w.bot[who].jumps > jumps;
            agrees(*w.host);
        }
        CHECK(w.until([&] { return w.over(); }, 4000000));
        CHECK(w.until([&] {
            for (int i = 0; i < n; i++) { Results r; if (w.bot[i].c->behind() || w.bot[i].busyUntil || !w.bot[i].c->results(r)) return false; }
            return true;
        }, 30000));
        for (int i = 0; i < n; i++) CHECK(same(w.bot[i].c->view(), w.host->view()));
    }
    CHECK(returns > 20);
}

TEST(net_gone_for_good) {
    World w(5, kRough);
    CHECK(w.begin(3));
    w.run(3000);
    const int seat = w.bot[2].c->seat();
    w.bot[2].cut = true;
    w.run(30000);
    CHECK(w.host->rules().present(seat) && !w.host->paused());    // two still play
    w.run(40000);
    CHECK(!w.host->rules().present(seat));
    CHECK_EQ(w.host->players(), 2);
    CHECK(w.bot[2].c->state() == Client::State::Lost && w.bot[2].c->lostWhy() == Reason::NoAnswer);
    w.bot[2].cut = false;
    w.bot[2].c->join("BEN", w.now);        // too late
    w.run(3000);
    CHECK(w.bot[2].c->lostWhy() == Reason::Playing);
}

TEST(net_pause_with_one_left) {
    World w(6, kClear);
    CHECK(w.begin(2));
    CHECK(w.until([&] { return w.host->view().phase == TPhase::Turn; }, 60000));
    w.bot[1].cut = true;
    w.run(8000);
    CHECK(w.host->paused() && w.bot[0].c->lobby().paused);
    const uint32_t no = w.host->view().no;
    w.run(20000);
    CHECK_EQ(w.host->view().no, no);       // nothing happens without them
    CHECK(!w.bot[0].c->canAct());
    w.bot[1].cut = false;
    w.run(8000);
    CHECK(!w.host->paused() && w.host->view().no > no);
    w.bot[1].cut = true;                   // and then never again
    w.run(80000);
    CHECK(w.over());
    CHECK(w.bot[0].c->view().phase == TPhase::MatchOver);
}

TEST(net_leaving) {
    World w(7, kClear);
    CHECK(w.begin(3));
    w.run(5000);
    const int seat = w.bot[1].c->seat();
    w.bot[1].c->leave(w.now);
    w.run(500);
    CHECK(!w.host->rules().present(seat) && !w.over());           // right away, no waiting
    w.bot[0].c->leave(w.now);              // the host's player: the end for all
    w.run(500);
    CHECK(!w.host->playing());
    CHECK(w.bot[2].c->state() == Client::State::Lost && w.bot[2].c->lostWhy() == Reason::Closed);
}

TEST(net_timers) {
    World w(8, kClear);
    for (auto& b : w.bot) b.idle = true;   // nobody touches anything
    CHECK(w.begin(3, true));
    CHECK(w.until([&] { return w.bot[1].lastLeft > 0; }, 5000));
    CHECK(w.bot[1].lastLeft == 30);
    CHECK(w.until([&] { return w.host->view().phase == TPhase::Turn; }, 40000));
    const int first = w.host->view().turn;
    CHECK(w.until([&] { return w.host->view().turn != first; }, 25000));
    w.run(500);
    CHECK(w.bot[2].lastLeft <= 20);

    World u(8, kClear);                    // without timers, play waits
    for (auto& b : u.bot) b.idle = true;
    CHECK(u.begin(3, false));
    u.run(300000);
    CHECK(u.host->view().phase == TPhase::Grab);
}

TEST(net_slow_console) {
    // One console takes seconds over every event: the others wait for it, but not for ever.
    World w(10, kClear);
    CHECK(w.begin(3, false, 1));
    w.bot[2].slowness = 3000;
    int worst = 0;
    for (int k = 0; k < 60000 && !w.over(); k++) {
        w.step();
        worst = std::max(worst, (int)(w.host->view().no - w.bot[2].c->view().no));
    }
    CHECK(worst < 40);
    World u(11, kClear);
    CHECK(u.begin(2));
    CHECK(u.until([&] { return u.host->view().phase == TPhase::Turn; }, 60000));
    u.bot[1].busyUntil = u.now + 100000000;   // connected, but stuck
    const uint32_t no = u.host->view().no;
    CHECK(u.until([&] { return u.host->view().no > no + 1 || u.host->view().turn == u.bot[1].c->seat(); }, 60000));
}

TEST(net_cheats) {
    // A modified console sending whatever it likes, whenever: refused, and nobody else notices.
    World w(12, kClear);
    CHECK(w.begin(3));
    w.bot[1].idle = true;
    int asked = 0;
    for (int k = 0; k < 20000 && !w.over(); k++) {
        w.step();
        agrees(*w.host);
        Client& c = *w.bot[1].c;
        if (c.state() != Client::State::Match || k % 7) continue;
        // through the connection itself, past act()'s own checks
        Act a;
        a.kind = (ActKind)w.dice.range(0, (int)ActKind::Count - 1);
        a.moment = w.dice.range(0, 3) ? w.host->view().moment : (uint16_t)w.dice.next();
        a.seat = (uint8_t)w.dice.range(0, 3);
        a.slot = (uint8_t)w.dice.range(0, 7);
        c.sendRaw(a.write());
        if (k % 70 == 0) c.sendRaw(writeNumber(Msg::Synced, w.dice.next()));
        if (k % 140 == 0) { c.start(); c.toLobby(); c.kick(0); c.options({}); }
        asked++;
    }
    CHECK(asked > 500);
    CHECK(w.host->playing());
    CHECK(w.bot[0].c->state() == Client::State::Match && w.bot[2].c->state() == Client::State::Match);
}

TEST(net_flood) {
    World w(13, kClear);
    CHECK(w.begin(3));
    for (int k = 0; k < 40; k++) { for (int i = 0; i < 40; i++) w.bot[1].c->sendRaw(writeSmall(Msg::Resync)); w.step(); }
    w.run(1000);
    CHECK(w.bot[1].c->state() == Client::State::Lost && w.bot[1].c->lostWhy() == Reason::Misbehaved);
    CHECK(w.bot[2].c->state() == Client::State::Match);
}

TEST(net_garbage) {
    // Random bytes, and real packets with bytes changed, into both sides in the middle of a match. Nothing may crash
    // or leave the referee's table and rules apart. The changed packets keep their cookie: worse than any outsider.
    size_t fed = 0;
    for (uint32_t seed = 1; seed <= 12; seed++) {
        World w(300 + seed, kRough);
        CHECK(w.begin(4));
        for (int k = 0; k < 4000; k++) {
            w.step();
            if (w.host->playing()) agrees(*w.host);
            Bytes junk;
            if (!w.air.empty() && w.dice.range(0, 3)) {
                junk = w.air[w.dice.range(0, (int)w.air.size() - 1)].data;
                for (int c = w.dice.range(1, 4); c > 0; c--) junk[w.dice.range(8, (int)junk.size() - 1)] = (uint8_t)w.dice.next();
                if (w.dice.range(0, 3) == 0) junk.resize(w.dice.range(0, (int)junk.size()));
            } else {
                junk.resize(w.dice.range(0, 1500));
                for (uint8_t& b : junk) b = (uint8_t)w.dice.next();
                if (junk.size() > 4 && w.dice.range(0, 1)) { junk[0] = 0x42; junk[1] = 0x52; junk[2] = kVersion; junk[3] = 0; }
            }
            fed++;
            const int link = w.dice.range(1, 6);
            if (w.dice.range(0, 1)) w.host->packet(link, junk.data(), junk.size(), w.now);
            else w.bot[w.dice.range(1, 4)].c->packet(junk.data(), junk.size(), w.now);
        }
        CHECK(w.bot[0].c->state() == Client::State::Match);
    }
    // every kind of message, with random content
    Rng dice(5);
    Client c({[](const uint8_t*, size_t) {}, [&] { return dice.next(); }});
    TableView v;
    for (int k = 0; k < 300000; k++) {
        Bytes b(dice.range(0, 120));
        for (uint8_t& x : b) x = (uint8_t)(dice.range(0, 2) ? dice.range(0, 4) : dice.next());
        uint32_t no; TableEvent e; Hello h; Act a; Lobby l; Results s; TableView t; Welcome wl; Clock cl; Options o;
        { Reader r(b); Hello::read(r, h); } { Reader r(b); Act::read(r, a); } { Reader r(b); Lobby::read(r, l); }
        { Reader r(b); Results::read(r, s); } { Reader r(b); Welcome::read(r, wl); } { Reader r(b); Clock::read(r, cl); }
        { Reader r(b); Options::get(r, o); }
        { Reader r(b); if (readSnapshot(r, t)) v = t; }
        b.resize(17);
        { Reader r(b); if (readEvent(r, no, e)) v.apply(e); }
        for (const auto& p : v.seat) CHECK(p.hp <= kMaxTableHealth && (int)p.held < kTableItemCount);
        CHECK(v.shellsLeft <= kMaxShells);
    }
    std::printf("  %d bad packets\n", (int)fed);
}
