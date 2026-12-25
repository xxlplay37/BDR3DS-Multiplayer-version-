// The multiplayer lobby's buttons: what they change, and that a D-pad alone gets to every one of them.
#include <deque>
#include <set>

#include "check.h"
#include "game/lobby.h"
#include "game/lobby_room.h"
#include "game/player_menu.h"

using namespace br;
using namespace br::game;

static void reachable(Lobby l) {
    std::set<int> seen{l.cursor}, todo{l.cursor};
    while (!todo.empty()) {
        const int from = *todo.begin();
        todo.erase(todo.begin());
        for (int k = 0; k < 4; k++) {
            l.cursor = from;
            l.move(k == 0 ? -1 : k == 1 ? 1 : 0, k == 2 ? -1 : k == 3 ? 1 : 0);
            if (seen.insert(l.cursor).second) todo.insert(l.cursor);
        }
    }
    CHECK(seen.size() == l.controls().size());
}

static void inside(const Lobby& l) {
    const auto all = l.controls();
    for (size_t i = 0; i < all.size(); i++) {
        const auto& a = all[i];
        CHECK(a.x >= 0 && a.y >= 0 && a.x + a.w <= 320 && a.y + a.h <= 240);
        for (size_t k = i + 1; k < all.size(); k++) {
            const auto& b = all[k];
            CHECK(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
        }
    }
}

namespace {
// A console's lobby with made-up connections: what the host opens, a guest finds or reaches by its address.
struct Air { std::deque<std::pair<int, net::Bytes>> up, down; int link = 0; bool shut = false; };
struct Ether { std::vector<std::shared_ptr<Air>> air; bool open = false; int next = 2; };
struct HostEnd : net::Link {
    Ether& e;
    HostEnd(Ether& ether, bool later) : e(ether) { e.open = true; if (!later) opened(); }
    ~HostEnd() override { e.open = false; for (auto& a : e.air) a->shut = true; e.air.clear(); }
    void opened() { state_ = State::Open; address_ = "ABC-DEF"; }
    void update(uint32_t) override {
        if (state_ == State::Opening) opened();
        for (auto& a : e.air) while (!a->up.empty()) { auto p = std::move(a->up.front()); a->up.pop_front(); packet(p.first, p.second.data(), p.second.size()); }
    }
    void send(int l, const uint8_t* d, size_t n) override { for (auto& a : e.air) if (a->link == l) a->down.push_back({l, net::Bytes(d, d + n)}); }
};
struct GuestEnd : net::Link {
    std::shared_ptr<Air> a = std::make_shared<Air>();
    explicit GuestEnd(Ether& e) { a->link = e.next++; e.air.push_back(a); state_ = State::Open; }
    void update(uint32_t) override { while (!a->down.empty()) { auto p = std::move(a->down.front()); a->down.pop_front(); packet(net::kHostLink, p.second.data(), p.second.size()); } }
    void send(int, const uint8_t* d, size_t n) override { a->up.push_back({a->link, net::Bytes(d, d + n)}); }
};
struct Desk {
    Lobby l;
    Rng dice;
    std::string typed;
    std::vector<std::string> near;
    int kept = 0;
    bool looks = false, answers = true;
    int many = 1;                 // tables on the list
    std::string gaveUp;
    std::unique_ptr<LobbyRoom> room;
    Desk(Ether& e, const char* name, uint32_t seed) : dice(seed) {
        LobbyRoom::Doors d;
        d.host = [&e](Lobby::Way w, const std::string&, std::string&) { return std::make_unique<HostEnd>(e, w == Lobby::Way::Online); };
        d.join = [&e](Lobby::Way, const std::string& t, const std::string&, std::string& why) -> LobbyRoom::LinkPtr {
            if (!e.open || t != "ABCDEFGH") { why = "NO TABLE HAS THAT CODE"; return nullptr; }
            return std::make_unique<GuestEnd>(e);
        };
        d.look = [this](Lobby::Way, const std::string&, std::string&) { looks = true; return true; };
        d.looked = [this]() -> LobbyRoom::Doors::Looked { return {answers, gaveUp}; };
        d.stop = [this] { looks = false; };
        d.nearby = [this, &e]() -> const std::vector<std::string>& { near.clear(); if (e.open) near.assign(many, "HOST  1/4"); return near; };
        d.joinNearby = [&e](int, std::string&) { return std::make_unique<GuestEnd>(e); };
        d.type = [this](LobbyRoom::Typed, std::string& t) { if (typed.empty()) return false; t = typed; return true; };
        d.changed = [this] { kept++; };
        room = std::make_unique<LobbyRoom>(l, d, [this] { return dice.next(); }, name);
    }
};
struct Desks {
    Ether e;
    uint32_t now = 1000;
    std::vector<std::unique_ptr<Desk>> d;
    Desk& add(const char* name) { d.push_back(std::make_unique<Desk>(e, name, (uint32_t)d.size() + 5)); return *d.back(); }
    void run(int ms = 400) { for (int t = 0; t < ms; t += 16) { now += 16; for (auto& k : d) k->room->update(now); } }
};
bool there(const Lobby& l, int id) { for (const auto& c : l.controls()) if (c.id == id) return true; return false; }
void sound(const Lobby& l) { reachable(l); inside(l); CHECK(there(l, l.cursor)); }
} // namespace

TEST(lobby_home) {
    Desks w;
    Desk& k = w.add("ME");
    Lobby& l = k.l;
    w.run(50);
    sound(l);
    CHECK(l.cursor == Lobby::Host && !there(l, Lobby::Join) && !there(l, Lobby::Start));
    l.press(Lobby::Host);
    w.run();
    CHECK(l.hosting() && l.count() == 4 && l.canStart && l.cursor == Lobby::Start && l.player[0].name == "YOU" && l.stir);
    sound(l);
    for (int n = 3; n > 0; n--) {
        const int id = Lobby::Kick0 + l.others()[0] - 1;
        l.cursor = id;
        l.press(id);
        w.run();
        CHECK(l.count() == n && there(l, Lobby::Start) == (n > 1) && l.canStart == (n > 1));
        sound(l);
    }
    l.press(Lobby::Add);
    w.run();
    CHECK(l.count() == 2 && l.canStart && l.player[l.others()[0]].bot);
    l.press(Lobby::Start);
    w.run(100);
    CHECK(l.starting);
    k.room->entered();
    w.run(100);
    CHECK(!l.starting && !k.room->another());
    l.press(Lobby::Leave);
    w.run(50);
    CHECK(l.place == Lobby::Place::Nowhere && l.cursor == Lobby::Host && l.count() == 0);
    CHECK(l.press(Lobby::Exit) == Lobby::Act::Exit);
    w.run(1000);
}

TEST(lobby_together) {
    Desks w;
    Desk &h = w.add("HOST"), &g = w.add("ANNA");
    for (Desk* k : {&h, &g}) k->l.way = Lobby::Way::Wireless;
    g.l.press(Lobby::Join);                       // nobody there yet
    w.run();
    CHECK(g.l.page == Lobby::Page::Nearby && g.looks && g.l.tables.empty());
    sound(g.l);
    h.l.press(Lobby::Host);
    w.run();
    CHECK(h.l.hosting() && h.l.count() == 1 && !h.l.canStart && h.l.player[0].name == "HOST" && !h.l.timers);
    sound(h.l);
    CHECK(g.l.tables.size() == 1);
    sound(g.l);
    g.l.press(Lobby::Table0);
    w.run();
    CHECK(g.l.place == Lobby::Place::Guest && g.l.page == Lobby::Page::Home && !g.looks && g.l.me == 1 && g.l.cursor == Lobby::Ready);
    sound(g.l);
    CHECK(h.l.count() == 2 && !h.l.canStart && !h.l.player[1].bot);
    // the guest sees what the host sets, and keeps settings of its own
    h.l.press(Lobby::Customize); h.l.press(Lobby::RoundsMinus); h.l.press(Lobby::Timers); h.l.press(Lobby::Save);
    w.run();
    CHECK(g.l.changes().size() == 4 && g.l.changes()[2] == "NUMBER OF ROUNDS: 2" && g.l.changes()[3] == "TURN TIMERS" && g.l.saved.rounds == 3);
    g.l.press(Lobby::Ready);
    w.run();
    CHECK(h.l.canStart && g.l.player[1].ready);
    g.l.press(Lobby::Ready);
    w.run();
    CHECK(!h.l.canStart);
    g.l.press(Lobby::Ready);
    h.l.press(Lobby::Add);
    w.run();
    CHECK(h.l.canStart && h.l.count() == 3);
    sound(h.l);
    h.l.press(Lobby::Start);
    w.run();
    CHECK(h.l.starting && g.l.starting);
    for (Desk* k : {&h, &g}) k->room->entered();
    // the host goes: the guest hears why
    h.l.press(Lobby::Leave);
    w.run(2000);
    CHECK(g.l.place == Lobby::Place::Nowhere && g.l.note == "THE HOST CLOSED THE TABLE" && g.room->session() == nullptr);
    g.l.press(Lobby::Way0 + (int)Lobby::Way::Online);
    CHECK(g.l.note.empty() && g.l.way == Lobby::Way::Online);
}

TEST(lobby_online) {
    Desks w;
    Desk &h = w.add("HOST"), &g = w.add("ANNA");
    for (Desk* k : {&h, &g}) k->l.way = Lobby::Way::Online;
    w.run(50);
    sound(h.l);
    h.l.press(Lobby::Host);                       // no server, and none typed
    w.run();
    CHECK(h.l.place == Lobby::Place::Nowhere);
    h.typed = "play.example.org";
    h.l.press(Lobby::Host);
    w.run();
    CHECK(h.l.hosting() && h.l.address == "ABC-DEF" && h.l.server == "play.example.org" && h.kept == 1 && h.l.timers);
    g.l.server = "play.example.org";
    g.typed = "WRONG";
    g.l.press(Lobby::Join);
    w.run();
    CHECK(g.l.place == Lobby::Place::Nowhere && g.l.note == "NO TABLE HAS THAT CODE");
    g.typed = "ABCDEFGH";
    g.l.press(Lobby::Join);
    w.run();
    CHECK(g.l.place == Lobby::Place::Guest && h.l.count() == 2);
    h.l.press(Lobby::Kick0);
    w.run(1500);
    CHECK(g.l.note == "THE HOST SENT YOU AWAY" && h.l.count() == 1);
}

TEST(lobby_customize) {
    Lobby l;
    l.place = Lobby::Place::Hosting;
    l.press(Lobby::Customize);
    CHECK(l.page == Lobby::Page::Match);
    reachable(l); inside(l);
    for (int i = 0; i < 9; i++) l.press(Lobby::RoundsMinus);
    CHECK(l.edit.rounds == 1);
    l.press(Lobby::SkipIntro); l.press(Lobby::SkipIntro);
    CHECK(!l.edit.skipIntro);
    l.press(Lobby::SkipIntro);
    CHECK(l.edit.skipIntro && !l.saved.skipIntro);
    l.press(Lobby::EditPlus);
    l.press(Lobby::HealthPlus); l.press(Lobby::HealthPlus);
    CHECK(l.edit.round[1].health == 2 && l.edit.round[0].health == -1);
    l.press(Lobby::TabItems);
    CHECK(l.page == Lobby::Page::Items && l.cursor == Lobby::TabItems);
    reachable(l); inside(l);
    ItemLimit& saw = l.edit.round[1].items[(int)Item::Handsaw];
    CHECK(saw.perPlayer == 2 && saw.onTable == 32 && saw.on);
    l.press(Lobby::ItemFirst); CHECK(saw.perPlayer == 3);
    l.press(Lobby::ItemFirst, true); l.press(Lobby::ItemFirst, true); l.press(Lobby::ItemFirst, true); CHECK(saw.perPlayer == 1);
    l.press(Lobby::ItemFirst + 1); CHECK(saw.onTable == 32);
    l.press(Lobby::ItemFirst + 1, false, true); CHECK(saw.onTable == 1);
    l.press(Lobby::ItemFirst + 2); CHECK(!saw.on);
    l.press(Lobby::TabSequence);
    CHECK(l.page == Lobby::Page::Sequence);
    reachable(l); inside(l);
    auto& load = l.edit.round[1].loads[2];
    const int at = Lobby::LoadFirst + 16;
    l.press(at + Lobby::LivesMinus); CHECK(load.lives == -1);
    l.press(at + Lobby::LivesPlus); CHECK(load.lives == 1 && load.blanks == 0);
    for (int i = 0; i < 12; i++) l.press(at + Lobby::BlanksPlus);
    CHECK(load.lives == 1 && load.lives + load.blanks == kMaxShells);
    l.press(at + Lobby::ItemsPlus); CHECK(load.items == 0);
    for (int i = 0; i < 12; i++) l.press(at + Lobby::ItemsPlus);
    CHECK(load.items == 8);
    CHECK(l.changes().empty());   // nothing counts until it is saved
    l.press(Lobby::Save);
    CHECK(l.page == Lobby::Page::Home && l.saved.rounds == 1 && l.saved.round[1].loads[2].lives == 1 && l.changes().size() == 7 && l.changes()[2] == "SKIP INTRO");
    l.press(Lobby::Customize);
    CHECK(l.edit.rounds == 1 && l.round == 0);
    l.press(Lobby::Revert); l.press(Lobby::TabItems);
    CHECK(l.back() && l.page == Lobby::Page::Match);
    CHECK(l.back() && l.saved.rounds == 1);     // cancelled
    l.press(Lobby::Customize); l.press(Lobby::Revert); l.press(Lobby::Save);
    CHECK(l.changes().empty());
    CHECK(!l.back());
}

TEST(lobby_list) {
    Desks w;
    Desk &h = w.add("HOST"), &g = w.add("ANNA");
    for (Desk* k : {&h, &g}) k->l.way = Lobby::Way::Online;
    w.run(50);
    sound(g.l);
    g.l.press(Lobby::Find);                       // no server, and none typed
    w.run();
    CHECK(g.l.page == Lobby::Page::Home && !g.looks);
    g.l.server = h.l.server = "x";
    g.answers = false;
    g.l.press(Lobby::Find);
    w.run();
    CHECK(g.l.page == Lobby::Page::Nearby && g.looks && g.l.searching && g.l.tables.empty());
    sound(g.l);
    g.gaveUp = "THE SERVER DOESN'T ANSWER";
    w.run();
    CHECK(g.l.page == Lobby::Page::Home && !g.looks && g.l.note == g.gaveUp);
    g.gaveUp.clear();
    g.answers = true;
    h.l.press(Lobby::Host);
    w.run();
    CHECK(h.l.friendsOnly && there(h.l, Lobby::Friends));
    sound(h.l);
    h.l.press(Lobby::Friends);
    w.run();
    CHECK(!h.l.friendsOnly && h.l.status == "THE LOBBY IS PUBLIC: ANYBODY CAN JOIN");
    g.many = 14;
    g.l.press(Lobby::Find);
    w.run();
    CHECK(!g.l.searching && g.l.tables.size() == 14 && !there(g.l, Lobby::PageUp));
    sound(g.l);
    g.l.press(Lobby::PageDown);
    w.run();
    sound(g.l);
    g.l.press(Lobby::PageDown);
    w.run();
    CHECK(g.l.first == 12 && there(g.l, Lobby::Table0 + 1) && !there(g.l, Lobby::Table0 + 2) && !there(g.l, Lobby::PageDown));
    sound(g.l);
    g.many = 3;                                   // the page is gone
    w.run();
    CHECK(g.l.first == 0 && there(g.l, Lobby::Table0 + 2));
    CHECK(g.l.back());
    w.run();
    CHECK(!g.looks && g.l.page == Lobby::Page::Home && g.l.cursor == Lobby::Find);
    g.l.press(Lobby::Find);
    w.run();
    g.l.press(Lobby::Table0 + 1);
    w.run();
    CHECK(g.l.place == Lobby::Place::Guest && !g.looks && h.l.count() == 2);
}

TEST(lobby_limit) {
    Desks w;
    Desk &h = w.add("HOST"), &g = w.add("ANNA"), &g2 = w.add("BEN");
    for (Desk* k : {&h, &g, &g2}) { k->l.way = Lobby::Way::Online; k->l.server = "x"; k->typed = "ABCDEFGH"; }
    h.l.press(Lobby::Host);
    w.run();
    CHECK(h.l.limit == 4);
    h.l.press(Lobby::Limit);                      // 4, 2, 3, 4: the original's order
    CHECK(h.l.limit == 2);
    w.run();
    sound(h.l);
    g.l.press(Lobby::Join);
    w.run();
    CHECK(g.l.place == Lobby::Place::Guest && g.l.limit == 2 && !there(h.l, Lobby::Add));
    CHECK(h.l.status == "WAITING FOR EVERYBODY TO BE READY");
    sound(h.l); sound(g.l);
    g2.l.press(Lobby::Join);                      // one too many
    w.run(1500);
    CHECK(g2.l.place == Lobby::Place::Nowhere && g2.l.note == "THE TABLE IS FULL" && h.l.count() == 2);
    CHECK(g2.room->lastCode == "ABCDEFGH" && g2.kept == 1);
    h.l.press(Lobby::Limit);
    CHECK(h.l.limit == 3);
    w.run();
    g2.l.press(Lobby::Join);
    w.run(1500);
    CHECK(h.l.count() == 3);
    h.l.press(Lobby::Limit); h.l.press(Lobby::Limit);
    CHECK(h.l.limit == 3);                        // round again, but not below who is there
    w.run();
    CHECK(h.l.count() == 3 && !there(h.l, Lobby::Add));
    sound(h.l);
}

TEST(player_menu) {
    using M = PlayerMenu;
    using P = M::Page;
    M m;
    for (int i : {0, 1, 3}) m.player[i] = {true, true, i, "P"};
    CHECK(m.press(M::Disconnect) == M::Act::None && m.page == P::Main);   // closed: nothing
    m.toggle();
    CHECK(m.open && m.cursor == M::Continue && m.buttons() == std::vector<int>({M::Kick1, M::Kick3, M::Volume, M::Continue, M::Disconnect}));
    for (int i = 0; i < 9; i++) m.move(1);
    CHECK(m.cursor == M::Disconnect);
    for (int i = 0; i < 9; i++) m.move(-1);
    CHECK(m.cursor == M::Kick1);
    // a kick is asked about first
    CHECK(m.press(M::Kick2) == M::Act::None && m.page == P::Main);        // nobody there
    CHECK(m.press(M::Yes) == M::Act::None && m.page == P::Main);          // not asked anything
    CHECK(m.press(M::Kick3) == M::Act::None && m.page == P::SureKick && m.cursor == M::No);
    m.press(M::No);
    CHECK(m.page == P::Main && m.cursor == M::Kick3);
    m.press(M::Kick3);
    CHECK(m.press(M::Yes) == M::Act::Kick && m.kicked == 3 && m.open && m.page == P::Main);
    // whoever is asked about leaves by themselves: no question left, and YES does nothing
    m.press(M::Kick1);
    m.player[1].here = false;
    CHECK(m.press(M::Yes) == M::Act::None && m.page == P::Main && m.cursor == M::Continue);
    m.player[3].here = false;
    CHECK(m.buttons() == std::vector<int>({M::Volume, M::Continue, M::Disconnect}));   // only the host is left
    // leaving
    m.press(M::Disconnect);
    CHECK(m.page == P::SureLeave && m.cursor == M::No);
    m.back();
    CHECK(m.open && m.page == P::Main && m.cursor == M::Disconnect);
    m.press(M::Disconnect); m.move(-1);
    CHECK(m.cursor == M::Yes && m.press(M::Yes) == M::Act::Leave && !m.open);
    // the volume goes in tenths and stops at both ends
    CHECK(!m.setVolume(1.2f) && m.setVolume(.84f) && std::fabs(m.volume - .8f) < .001f && !m.setVolume(.81f));
    CHECK(m.setVolume(-1.f) && m.volume == 0.f);
    m.me = 1;                                                             // a guest kicks nobody
    m.player[1] = m.player[2] = {true, true, 2, "P"};
    m.toggle();
    CHECK(m.buttons() == std::vector<int>({M::Volume, M::Continue, M::Disconnect}) && m.press(M::Kick1) == M::Act::None && m.page == P::Main);
    m.press(M::Continue);
    CHECK(!m.open);
}
