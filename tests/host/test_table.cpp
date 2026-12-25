// Host tests for the multiplayer rules (src/game/table_rules).
#include <algorithm>
#include <set>

#include "check.h"
#include "game/table_rules.h"

using namespace br::game;

static const Shell L = Shell::Live, B = Shell::Blank;

static const TableEvent* find(const std::vector<TableEvent>& ev, TEv t) {
    for (const TableEvent& e : ev) if (e.type == t) return &e;
    return nullptr;
}

// A match at seat `turn`'s turn, no items, with chosen shells and health.
static TableRules table(unsigned seats, int turn, std::vector<Shell> shells, int hp = 3, TableSettings set = {}) {
    TableRules r;
    CHECK(r.newMatch(set, seats, 1));
    r.devSetShells(shells);
    for (int s = 0; s < kSeats; s++) if (r.present(s)) r.devSetHealth(s, hp);
    r.devTurn(turn);
    r.takeEvents();
    return r;
}
static bool fire(TableRules& r, int s, int t) { return r.takeShotgun(s) && r.shoot(s, t); }

// Takes everybody's items, each into the first free slot.
static void takeAll(TableRules& r) {
    for (int guard = 0; r.phase() == TPhase::Grab && guard < 200; guard++)
        for (int s = 0; s < kSeats; s++) {
            if (!r.taking(s)) continue;
            if (r.held(s) == Item::None) r.grab(s);
            else r.place(s, r.inventory(s).firstFree());
        }
}

// ------------------------------------------------------------------------------------------- setup
TEST(table_seats) {
    TableRules r;
    CHECK(!r.newMatch({}, 0b0001, 1));
    CHECK(!r.newMatch({}, 0, 1));
    CHECK(!r.newMatch({}, 0b10011, 1));
    CHECK(r.newMatch({}, 0b1010, 1));
    CHECK_EQ(r.players(), 2);
    CHECK(!r.present(0) && r.present(1) && !r.present(2) && r.present(3));
    CHECK(seatDir(0, 1) == Dir::Left && seatDir(0, 2) == Dir::Forward && seatDir(0, 3) == Dir::Right);
    CHECK(seatDir(3, 0) == Dir::Left && seatDir(1, 0) == Dir::Right && seatDir(2, 2) == Dir::Self);
    for (int s = 0; s < 4; s++) for (int t = 0; t < 4; t++) CHECK_EQ(seatAt(s, seatDir(s, t)), t);
}

TEST(table_random_ranges) {
    const unsigned seats[] = {0b1010, 0b0111, 0b1111};
    const int hp[][2] = {{3, 4}, {4, 5}, {3, 5}}, items[][2] = {{2, 4}, {3, 5}, {3, 4}};
    for (int k = 0; k < 3; k++) {
        std::set<int> hps, grabs, first;
        for (uint32_t seed = 1; seed <= 300; seed++) {
            TableRules r;
            r.newMatch({}, seats[k], seed);
            auto ev = r.takeEvents();
            hps.insert(r.maxHealth());
            grabs.insert(find(ev, TEv::GrabStarted)->a);
            takeAll(r);
            CHECK(r.phase() == TPhase::Turn);
            first.insert(r.turn());
        }
        CHECK_EQ(*hps.begin(), hp[k][0]); CHECK_EQ(*hps.rbegin(), hp[k][1]);
        CHECK_EQ(*grabs.begin(), items[k][0]); CHECK_EQ(*grabs.rbegin(), items[k][1]);
        CHECK_EQ((int)first.size(), k + 2);   // anybody may start
    }
}

TEST(table_loads_dont_repeat) {
    TableRules r;
    TableSettings set;
    for (auto& l : set.round[0].loads) l.items = 0;
    r.newMatch(set, 0b0101, 5);
    std::set<std::pair<int, int>> seen;
    for (int k = 0; k < 9; k++) {   // two players: nine different loads
        auto ev = r.takeEvents();
        const TableEvent* e = find(ev, TEv::ShellsLoaded);
        CHECK(e != nullptr);
        if (!e) return;
        CHECK_EQ((int)r.shells().size(), e->a + e->b);
        CHECK_EQ((int)std::count(r.shells().begin(), r.shells().end(), L), e->a);
        CHECK(seen.insert({e->a, e->b}).second);
        r.devSetShells({B});
        fire(r, r.turn(), r.nextSeat(r.turn()));
        CHECK(r.nextLoad());
    }
}

TEST(table_custom_settings) {
    TableSettings set;
    set.rounds = 1;
    set.round[0].health = 6;
    for (int i = 0; i < 4; i++) set.round[0].loads[i] = {i + 1, i, i};
    TableRules r;
    r.newMatch(set, 0b1111, 3);
    CHECK_EQ(r.maxHealth(), 6);
    for (int k = 0; k < 6; k++) {   // four loads, then round again
        auto ev = r.takeEvents();
        const TableEvent* g = find(ev, TEv::GrabStarted);
        CHECK_EQ(g ? g->a : 0, k % 4);
        takeAll(r);
        CHECK_EQ((int)r.shells().size(), 2 * (k % 4) + 1);
        const int s = r.turn();
        for (int v = 0; v < 4; v++) CHECK(r.inventory(v).count() <= kGridSlots);
        r.devSetShells({B});
        r.devTurn(s);   // clears the items: room for the next load's
        fire(r, s, r.nextSeat(s));
        CHECK(r.phase() == TPhase::LoadOver);
        r.takeEvents();
        r.nextLoad();
    }
}

TEST(table_settings_from_strangers) {
    TableSettings s;
    s.rounds = 99;
    s.round[0].health = 100000;
    s.round[1].health = -7;
    s.round[0].loads[0] = {1000, 1000, 1000};
    s.round[0].loads[1] = {0, 5, 2};
    s.round[0].loads[2] = {3, -1, -9};
    s.round[0].loads[3] = {2, 100, 0};
    s.round[0].items[(int)Item::Handcuffs] = {true, 8, 32};
    s.round[0].items[(int)Item::Beer] = {true, -5, 9999};
    s.sanitize();
    CHECK_EQ(s.rounds, 3);
    CHECK_EQ(s.round[0].health, kMaxTableHealth);
    CHECK_EQ(s.round[1].health, -1);
    CHECK(s.round[0].loads[0].lives == kMaxShells && s.round[0].loads[0].blanks == 0 && s.round[0].loads[0].items == 8);
    CHECK(s.round[0].loads[1].lives == -1 && s.round[0].loads[1].blanks == -1);   // never all blanks
    CHECK(s.round[0].loads[2].lives == -1 && s.round[0].loads[2].items == -1);
    CHECK(s.round[0].loads[3].lives == 2 && s.round[0].loads[3].blanks == kMaxShells - 2);
    CHECK(!s.round[0].items[(int)Item::Handcuffs].on);
    CHECK(s.round[0].items[(int)Item::Beer].perPlayer == 0 && s.round[0].items[(int)Item::Beer].onTable == 32);
}

// ------------------------------------------------------------------------------------------- items
TEST(table_item_limits) {
    for (uint32_t seed = 1; seed <= 200; seed++) {
        const unsigned seats = seed % 3 == 0 ? 0b1010 : seed % 3 == 1 ? 0b1011 : 0b1111;
        TableRules r;
        TableSettings set;
        for (auto& l : set.round[0].loads) l.items = 8;
        r.newMatch(set, seats, seed);
        takeAll(r);
        CHECK(r.phase() == TPhase::Turn);
        for (int i = 1; i < kTableItemCount; i++) {
            int total = 0;
            for (int s = 0; s < kSeats; s++) {
                const int n = r.inventory(s).countOf((Item)i);
                CHECK(n <= set.round[0].items[i].perPlayer);
                total += n;
            }
            CHECK(total <= set.round[0].items[i].onTable);
            CHECK_EQ(total, r.itemsOnTable((Item)i));
        }
        CHECK_EQ(r.itemsOnTable(Item::Medicine) + r.itemsOnTable(Item::Handcuffs), 0);
        if (r.players() == 2) CHECK_EQ(r.itemsOnTable(Item::Remote), 0);
        for (int s = 0; s < kSeats; s++) if (r.present(s)) CHECK_EQ(r.inventory(s).count(), 8);
    }
}

TEST(table_last_item_taken_by_another) {
    // Only one item exists: whoever draws it ends it for the others, and nobody is left waiting.
    TableSettings set;
    for (ItemLimit& l : set.round[0].items) l.on = false;
    set.round[0].items[(int)Item::Jammer] = {true, 1, 1};
    TableRules r;
    r.newMatch(set, 0b1111, 2);
    CHECK(r.grab(2));
    CHECK(!r.taking(0) && !r.taking(1) && r.taking(2) && !r.taking(3));
    CHECK(!r.grab(2));                 // hands full
    CHECK(!r.place(2, 8) && !r.place(2, -1) && !r.place(0, 0));
    CHECK(r.place(2, 7));
    CHECK(r.phase() == TPhase::Turn);
    CHECK(r.inventory(2).slots[7].item == Item::Jammer);
}

TEST(table_grab_timeout_returns_item) {
    TableRules r;
    r.newMatch({}, 0b1010, 4);
    CHECK(r.grab(1));
    const Item it = r.held(1);
    CHECK_EQ(r.itemsOnTable(it), 1);
    r.takeEvents();
    CHECK(r.timeOut(1));
    auto ev = r.takeEvents();
    CHECK(find(ev, TEv::ItemReturned) && find(ev, TEv::GrabEnded));
    CHECK_EQ(r.itemsOnTable(it), 0);
    CHECK(!r.taking(1) && r.taking(3) && r.phase() == TPhase::Grab);
    CHECK(r.timeOut(3));
    CHECK(r.phase() == TPhase::Turn);
}

TEST(table_items) {
    TableRules r = table(0b1111, 0, {L, B, B, L}, 3);
    for (Item it : {Item::Magnifier, Item::Inverter, Item::Handsaw, Item::Handsaw, Item::Beer, Item::Cigarettes, Item::Cigarettes}) r.devGive(0, it);
    CHECK(r.use(0, 0));
    auto ev = r.takeEvents();
    CHECK(find(ev, TEv::ShellSeen)->shell == L);
    CHECK(r.use(0, 1));
    CHECK(r.shells()[0] == B);
    CHECK(r.use(0, 2));
    CHECK(r.sawed() && !r.canUse(0, 3));   // once is enough
    CHECK(r.use(0, 4));
    CHECK_EQ((int)r.shells().size(), 3);
    ev = r.takeEvents();
    CHECK(find(ev, TEv::ShellEjected)->shell == B);
    CHECK(r.sawed() && r.turn() == 0);
    r.devSetHealth(0, r.maxHealth() - 1);
    CHECK(r.use(0, 5));
    CHECK_EQ(r.health(0), r.maxHealth());
    CHECK(r.use(0, 6));                    // allowed at full health, wasted
    CHECK_EQ(r.health(0), r.maxHealth());
    CHECK_EQ(r.stats(0).itemsUsed, 6);
    CHECK_EQ(r.stats(0).cigarettes, 2);
    CHECK(!r.use(0, 0));                   // empty slot
}

TEST(table_beer_on_last_shell_gives_turn_away) {
    TableRules r = table(0b1111, 1, {L});
    r.devGive(1, Item::Beer);
    CHECK(r.use(1, 0));
    CHECK(r.phase() == TPhase::LoadOver);
    CHECK_EQ(r.turn(), 2);
}

TEST(table_phone) {
    std::set<int> told;
    for (uint32_t seed = 1; seed <= 400; seed++) {
        TableRules r = table(0b1111, 0, {B, L, B, L, B, B, L, B});
        r.rng.reseed(seed);
        r.devGive(0, Item::Phone);
        CHECK(r.use(0, 0));
        auto ev = r.takeEvents();
        const TableEvent* e = find(ev, TEv::PhoneMessage);
        told.insert(e->a);
        CHECK(e->shell == r.shells()[e->a]);
    }
    CHECK(told == (std::set<int>{2, 3, 4, 5, 6}));   // never the second shell, nor the eighth
    TableRules r = table(0b1111, 0, {B, L});
    r.devGive(0, Item::Phone);
    CHECK(r.use(0, 0));
    auto ev = r.takeEvents();
    CHECK_EQ(find(ev, TEv::PhoneMessage)->a, -1);
}

TEST(table_secrets) {
    TableRules r = table(0b1111, 2, {L, L, L, L});
    r.devGive(2, Item::Magnifier);
    r.devGive(2, Item::Phone);
    r.use(2, 0);
    r.use(2, 1);
    auto ev = r.takeEvents();
    int secrets = 0;
    for (const TableEvent& e : ev) {
        if (e.type != TEv::ShellSeen && e.type != TEv::PhoneMessage) continue;
        secrets++;
        for (int s = 0; s < 4; s++) {
            TableEvent v = viewFor(e, s);
            CHECK_EQ(v.hidden, s != 2);
            CHECK(v.shell == (s == 2 ? L : B));
            if (s != 2) CHECK_EQ(v.a, 0);
            CHECK(v.type == e.type && v.seat == 2);   // everyone still sees that it happened
        }
    }
    CHECK_EQ(secrets, 2);
}

TEST(table_adrenaline) {
    TableRules r = table(0b1111, 0, {B, B, B});
    r.devGive(0, Item::Adrenaline);
    CHECK(!r.canUse(0, 0));                       // nothing to steal
    r.devGive(1, Item::Adrenaline);
    CHECK(!r.canUse(0, 0));                       // adrenaline can't be stolen
    r.devGive(2, Item::Handsaw);
    CHECK(r.use(0, 0));
    CHECK(r.phase() == TPhase::Steal);
    CHECK(!r.takeShotgun(0) && !r.steal(0, 1, 0) && !r.steal(0, 0, 0) && !r.steal(1, 2, 0) && !r.steal(0, 2, 1));
    CHECK(r.steal(0, 2, 0));
    CHECK(r.sawed() && r.turn() == 0 && r.phase() == TPhase::Turn);
    CHECK_EQ(r.inventory(2).count(), 0);
    CHECK_EQ(r.itemsOnTable(Item::Handsaw), 0);
    CHECK_EQ(r.stats(0).itemsUsed, 2);
    r.devGive(0, Item::Adrenaline);
    r.devGive(2, Item::Handsaw);
    CHECK(!r.canUse(0, 0));                       // the only thing to steal would be useless
    r.devGive(3, Item::Beer);
    CHECK(r.use(0, 0));
    CHECK(!r.canSteal(0, 2, 0) && r.canSteal(0, 3, 0));
    CHECK(r.timeOut(0));                          // too slow: the adrenaline is gone, the turn isn't
    CHECK(r.phase() == TPhase::Turn && r.turn() == 0);
    CHECK_EQ(r.inventory(0).count(), 0);
    CHECK_EQ(r.inventory(3).count(), 1);
}

TEST(table_steal_from_the_dead) {
    TableRules r = table(0b1111, 0, {L, B, B}, 1);
    r.devGive(1, Item::Beer);
    CHECK(fire(r, 0, 1));
    CHECK_EQ(r.turn(), 2);
    r.devGive(2, Item::Adrenaline);
    CHECK(r.use(2, 0));
    CHECK(r.steal(2, 1, 0));
}

TEST(table_jammer) {
    TableRules r = table(0b1111, 0, {B, B, B, B, B, B, B, B});
    r.devGive(0, Item::Jammer);
    CHECK(r.use(0, 0));
    CHECK(!r.jam(0, 0) && !r.jam(1, 2) && !r.jam(0, 4) && !r.jam(0, -1));
    CHECK(r.jam(0, 1));
    CHECK(r.jammed(1) && r.turn() == 0 && r.phase() == TPhase::Turn);
    r.takeEvents();
    fire(r, 0, 2);
    CHECK_EQ(r.turn(), 2);                        // 1 is skipped
    auto ev = r.takeEvents();
    CHECK_EQ(find(ev, TEv::JamSkip)->seat, 1);
    CHECK(r.jammed(1));
    r.devGive(2, Item::Jammer);
    CHECK(r.use(2, 0));
    CHECK(!r.canJam(2, 1) && r.canJam(2, 3));     // not twice before their next turn
    CHECK(r.jam(2, 3));
    fire(r, 2, 0);
    CHECK_EQ(r.turn(), 0);
    fire(r, 0, 2);
    CHECK_EQ(r.turn(), 1);                        // and now they play
    CHECK(!r.jammed(1) && r.jammed(3));
}

TEST(table_jammer_two_players_and_no_targets) {
    TableRules r = table(0b1010, 1, {B, B, B});
    r.devGive(1, Item::Jammer);
    CHECK(r.use(1, 0));
    CHECK(r.jam(1, 3));
    r.devGive(1, Item::Jammer);
    CHECK(!r.canUse(1, 0));                       // the only opponent is jammed already
    fire(r, 1, 3);
    CHECK_EQ(r.turn(), 1);                        // straight back
    fire(r, 1, 3);
    CHECK_EQ(r.turn(), 3);
}

TEST(table_everybody_jammed) {
    TableRules r = table(0b0111, 0, {B, B, B, B});
    r.devGive(0, Item::Jammer); r.devGive(0, Item::Jammer);
    r.use(0, 0); r.jam(0, 1);
    r.use(0, 1); r.jam(0, 2);
    fire(r, 0, 1);
    CHECK_EQ(r.turn(), 0);
    CHECK(r.jammed(1) && r.jammed(2));
}

TEST(table_remote) {
    TableRules r = table(0b1111, 0, {B, B, B, B});
    r.devGive(0, Item::Remote);
    CHECK(r.clockwise());
    CHECK(r.use(0, 0));
    CHECK(!r.clockwise());
    fire(r, 0, 2);
    CHECK_EQ(r.turn(), 3);
    fire(r, 3, 0);
    CHECK_EQ(r.turn(), 2);
}

// ---------------------------------------------------------------------------------------- shooting
TEST(table_shooting) {
    TableRules r = table(0b1111, 0, {B, L, L, B});
    CHECK(!r.shoot(0, 1));                        // take it first
    CHECK(!r.takeShotgun(1));
    CHECK(r.takeShotgun(0));
    CHECK(!r.canUse(0, 0) && !r.takeShotgun(0) && !r.shoot(1, 0) && !r.shoot(0, 4) && !r.shoot(0, -1));
    CHECK(r.shoot(0, 0));
    CHECK_EQ(r.turn(), 0);                        // blank on yourself: again
    CHECK_EQ(r.health(0), 3);
    CHECK(fire(r, 0, 0));
    CHECK_EQ(r.health(0), 2);                     // live on yourself: over
    CHECK_EQ(r.turn(), 1);
    CHECK_EQ(r.stats(0).selfShots, 1);
    r.devGive(1, Item::Handsaw);
    r.use(1, 0);
    CHECK(fire(r, 1, 3));
    CHECK_EQ(r.health(3), 1);
    CHECK(!r.sawed());
    CHECK_EQ(r.stats(1).damage, 2);
    CHECK_EQ(r.stats(3).hits, 1);
    CHECK_EQ(r.turn(), 2);
    CHECK(fire(r, 2, 2));                         // the last shell, blank on yourself: you start the next load
    CHECK(r.phase() == TPhase::LoadOver);
    CHECK_EQ(r.turn(), 2);
    CHECK(!r.takeShotgun(2));
    CHECK(r.nextLoad());
    takeAll(r);
    CHECK_EQ(r.turn(), 2);
}

TEST(table_dead_are_skipped) {
    TableRules r = table(0b1111, 0, {L, B, B, B, B}, 1);
    CHECK(fire(r, 0, 1));
    CHECK(!r.alive(1) && r.present(1));
    CHECK_EQ(r.turn(), 2);
    CHECK(!r.takeShotgun(1));
    CHECK(r.takeShotgun(2) && !r.shoot(2, 1) && r.shoot(2, 0));   // no shooting the dead
    fire(r, 3, 0);
    fire(r, 0, 2);
    CHECK_EQ(r.turn(), 2);
}

TEST(table_shooting_yourself_dead) {
    TableRules r = table(0b0111, 0, {L, L, B}, 1);
    CHECK(fire(r, 0, 0));
    CHECK_EQ(r.turn(), 1);
    CHECK(fire(r, 1, 1));
    CHECK(r.phase() == TPhase::RoundOver);
    CHECK_EQ(r.roundWinner(), 2);
}

// ------------------------------------------------------------------------------------ rounds, match
TEST(table_whole_match) {
    TableRules r = table(0b1111, 0, {L, L, L, L, L}, 1);
    r.devGive(3, Item::Beer);
    CHECK(fire(r, 0, 2));                         // 2 dies first
    CHECK(fire(r, 1, 0));
    CHECK(fire(r, 3, 1));
    CHECK(r.phase() == TPhase::RoundOver);
    CHECK_EQ(r.roundWinner(), 3);
    CHECK_EQ(r.stats(3).cash, 70000);
    CHECK(!r.nextLoad());
    CHECK(r.nextRound());
    CHECK_EQ(r.round(), 1);
    CHECK_EQ(r.playersAlive(), 4);                // everyone is back
    CHECK_EQ(r.itemsOnTable(Item::Beer), 0);
    CHECK_EQ(r.turn(), 2);                        // the first to die starts
    for (int round = 1; round < 3; round++) {
        r.devSetShells({L, L, L, L, L});
        for (int s = 0; s < 4; s++) r.devSetHealth(s, 1);
        r.devTurn(0);
        fire(r, 0, 1); fire(r, 2, 3); fire(r, 0, 2);
        CHECK_EQ(r.roundWinner(), 0);
        if (round == 1) CHECK(r.nextRound());
    }
    CHECK(r.phase() == TPhase::MatchOver);
    CHECK(!r.nextRound() && !r.takeShotgun(0) && !r.leave(0) && !r.timeOut(0));
    CHECK_EQ(r.stats(0).cash, 155000);
    TableResults res = r.results();
    CHECK_EQ(res.wealthiest, 0);
    CHECK_EQ(res.mostDamage, 0);
    CHECK_EQ(res.mostDeaths, 2);                  // 2 and 3 tie at three... the later of the highest
    CHECK_EQ(res.chimney, -1);
    CHECK_EQ(res.leastCareful, -1);
    CHECK_EQ(res.mostResourceful, 3);             // nobody used anything: the last seat
}

TEST(table_turn_timeout) {
    TableRules r = table(0b1111, 0, {B, B, B});
    CHECK(!r.timeOut(1));                         // not theirs
    CHECK(r.timeOut(0));
    CHECK_EQ(r.turn(), 1);
    r.takeShotgun(1);
    CHECK(r.timeOut(1));
    CHECK(r.turn() == 2 && r.phase() == TPhase::Turn);
    CHECK_EQ((int)r.shells().size(), 3);
}

TEST(table_leaving) {
    TableRules r = table(0b1111, 1, {B, B, B, B});
    r.devGive(1, Item::Beer);
    r.takeShotgun(1);
    CHECK(r.leave(1));                            // mid-aim
    CHECK(!r.leave(1));
    CHECK_EQ(r.turn(), 2);
    CHECK(r.phase() == TPhase::Turn);
    CHECK_EQ(r.itemsOnTable(Item::Beer), 1);      // stays behind, up for grabs
    CHECK(r.leave(0));                            // out of turn
    CHECK_EQ(r.turn(), 2);
    r.devGive(2, Item::Jammer);
    r.use(2, 0);
    CHECK(r.leave(3));                            // one left: over
    CHECK(r.phase() == TPhase::MatchOver);
    auto ev = r.takeEvents();
    CHECK_EQ(find(ev, TEv::MatchEnded)->a, 0);
}

TEST(table_leaving_decides_round) {
    TableRules r = table(0b0111, 0, {L, B, B}, 1);
    fire(r, 0, 1);                                // 1 is dead but watching
    CHECK_EQ(r.turn(), 2);
    CHECK(r.leave(2));
    CHECK(r.phase() == TPhase::RoundOver);
    CHECK_EQ(r.roundWinner(), 0);
    CHECK(r.nextRound());
    CHECK_EQ(r.playersAlive(), 2);
    CHECK_EQ(r.turn(), 1);
}

TEST(table_leaving_while_taking) {
    TableRules r;
    r.newMatch({}, 0b0111, 9);
    r.grab(1);
    const Item it = r.held(1);
    CHECK(r.leave(1));
    CHECK_EQ(r.itemsOnTable(it), 0);
    CHECK(r.phase() == TPhase::Grab);
    r.timeOut(0);
    r.timeOut(2);
    CHECK(r.phase() == TPhase::Turn && r.alive(r.turn()));
}

TEST(table_leaving_ends_round_while_taking) {
    TableRules r = table(0b0111, 0, {L, B}, 1);
    fire(r, 0, 1);                                // 1 is dead, 2 and 0 play on
    fire(r, 2, 0);
    CHECK(r.nextLoad());
    CHECK(r.grab(0));
    const Item it = r.held(0);
    const int left = r.itemsOnTable(it);
    CHECK(r.leave(2));
    CHECK(r.phase() == TPhase::RoundOver && r.roundWinner() == 0);
    CHECK(r.held(0) == Item::None && !r.taking(0));
    CHECK_EQ(r.itemsOnTable(it), left - 1);
}

TEST(table_leaving_jam_target) {
    TableRules r = table(0b0111, 0, {B, B, B}, 1);
    r.devSetHealth(1, 0);                         // 1 is out: 2 is the only target
    r.devGive(0, Item::Jammer);
    CHECK(r.use(0, 0));
    r.leave(1);
    CHECK(r.phase() == TPhase::Jam);
    CHECK(r.jam(0, 2));
}

// ------------------------------------------------------------------------------------ random matches
// Impossible states, checked after every step.
static void sane(const TableRules& r) {
    int total[kTableItemCount] = {};
    for (int s = 0; s < kSeats; s++) {
        CHECK(r.health(s) >= 0 && r.health(s) <= std::max(r.maxHealth(), 0));
        for (const Slot& k : r.inventory(s).slots) total[(int)k.item]++;
        if (r.held(s) != Item::None) { total[(int)r.held(s)]++; CHECK(r.taking(s)); }
    }
    for (int i = 1; i < kTableItemCount; i++) CHECK_EQ(total[i], r.itemsOnTable((Item)i));
    CHECK((int)r.shells().size() <= kMaxShells);
    switch (r.phase()) {
    case TPhase::Turn: case TPhase::Steal: case TPhase::Jam: case TPhase::Aim:
        CHECK(r.alive(r.turn()));
        CHECK(!r.shells().empty());
        CHECK(r.playersAlive() >= 2);
        break;
    case TPhase::Grab: {
        bool any = false;
        for (int s = 0; s < kSeats; s++) any |= r.taking(s);
        CHECK(any);
        break;
    }
    case TPhase::LoadOver: CHECK(r.shells().empty()); CHECK(r.alive(r.turn())); break;
    case TPhase::RoundOver: CHECK(r.alive(r.roundWinner())); CHECK_EQ(r.playersAlive(), 1); break;
    default: break;
    }
}

struct Tally { int games = 0, steps = 0, left = 0, stolen = 0, jams = 0, longest = 0; };

static std::vector<int> playRandom(uint32_t seed, Tally& t, bool trouble) {
    Rng dice(seed * 7919 + 13);
    static const unsigned kMasks[] = {0b1010, 0b0101, 0b0011, 0b0111, 0b1011, 0b1101, 0b1111, 0b1111};
    TableRules r;
    std::vector<int> log;
    CHECK(r.newMatch({}, kMasks[seed % 8], seed));
    for (int step = 0; step < 20000; step++) {
        sane(r);
        for (const TableEvent& e : r.takeEvents()) {
            log.push_back((int)e.type * 10000 + e.a * 100 + (e.seat + 1) * 10 + (int)e.shell);
            t.stolen += e.type == TEv::ItemUsed && e.seat != e.target;
            t.jams += e.type == TEv::JamSkip;
        }
        if (trouble) {
            // Requests no honest player would send must change nothing.
            const int s = dice.range(-2, 5), a = dice.range(-3, 9), b = dice.range(-3, 9);
            if (s != r.turn()) {
                CHECK(!r.use(s, a) && !r.steal(s, a, b) && !r.jam(s, a) && !r.takeShotgun(s) && !r.shoot(s, a));
            }
            if (dice.range(0, 400) == 0 && r.leave(dice.range(0, 3))) t.left++;
            else if (dice.range(0, 60) == 0) r.timeOut(dice.range(-1, 4));
            sane(r);
        }
        const int s = r.turn();
        switch (r.phase()) {
        case TPhase::Grab: {
            const int g = dice.range(0, 3);
            if (!r.taking(g)) break;
            if (r.held(g) == Item::None) CHECK(r.grab(g));
            else r.place(g, dice.range(0, 7));
            break;
        }
        case TPhase::Turn: {
            const int slot = dice.range(0, 9);
            if (slot < 8 && r.canUse(s, slot)) CHECK(r.use(s, slot));
            else if (slot >= 8) CHECK(r.takeShotgun(s));
            break;
        }
        case TPhase::Steal: r.steal(s, dice.range(0, 3), dice.range(0, 7)); break;
        case TPhase::Jam: r.jam(s, dice.range(0, 3)); break;
        case TPhase::Aim: r.shoot(s, dice.range(0, 3)); break;
        case TPhase::LoadOver: CHECK(r.nextLoad()); break;
        case TPhase::RoundOver: CHECK(r.nextRound()); break;
        case TPhase::MatchOver:
            t.games++;
            t.steps += step;
            t.longest = std::max(t.longest, step);
            if (r.players() >= 2) {
                int cash = 0;
                for (int k = 0; k < kSeats; k++) cash += r.stats(k).cash;
                CHECK_EQ(cash, 225000);
            }
            return log;
        default: CHECK(false); return log;
        }
    }
    CHECK(false);   // never finished
    return log;
}

TEST(table_sim_honest) {
    Tally t;
    for (uint32_t s = 1; s <= 4000; s++) playRandom(s, t, false);
    CHECK_EQ(t.games, 4000);
    CHECK(t.stolen > 100 && t.jams > 100);
    std::printf("  %d matches, %d steps on average (longest %d), %d items stolen, %d turns jammed\n",
                t.games, t.steps / 4000, t.longest, t.stolen, t.jams);
}

TEST(table_sim_trouble) {
    Tally t;
    for (uint32_t s = 1; s <= 4000; s++) playRandom(s, t, true);
    CHECK_EQ(t.games, 4000);
    CHECK(t.left > 100);
    std::printf("  %d matches with bad requests and timeouts, %d players left\n", t.games, t.left);
}

TEST(table_deterministic) {
    Tally t;
    CHECK(playRandom(42, t, true) == playRandom(42, t, true));
    CHECK(playRandom(42, t, true) != playRandom(50, t, true));
}
