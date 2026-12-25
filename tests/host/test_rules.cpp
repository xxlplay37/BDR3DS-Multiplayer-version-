// Host tests for src/game rules + dealer AI. Build: make test (or tools\host_build.cmd).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "check.h"
#include "game/rules.h"
#include "game/text.h"

using namespace br::game;

static const Shell L = Shell::Live, B = Shell::Blank;

static bool hasEvent(const std::vector<Event>& ev, Ev t, Side s) {
    for (const Event& e : ev) if (e.type == t && e.side == s) return true;
    return false;
}

// Batch 0 (no items handed out), player's turn, with chosen shells and health.
static Rules bare(std::vector<Shell> shells, int hpPlayer = 2, int hpDealer = 2, uint32_t seed = 1) {
    Rules r;
    r.newGame(Mode::Main, seed);          // batch 0: no items
    r.devSetShells(shells);
    r.devSetHealth(Side::Player, hpPlayer);
    r.devSetHealth(Side::Dealer, hpDealer);
    r.devSetPhase(Phase::PlayerTurn);
    r.takeEvents();
    return r;
}

// ------------------------------------------------------------------------------------- tables
TEST(batch_tables) {
    Rules r;
    r.newGame(Mode::Main, 7);
    CHECK_EQ(r.batch(), 0);
    CHECK_EQ(r.round(), 0);
    CHECK_EQ(r.health(Side::Player), 2);
    CHECK_EQ(r.health(Side::Dealer), 2);
    CHECK_EQ(r.livesLeft(), 1);
    CHECK_EQ(r.blanksLeft(), 2);
    CHECK(r.phase() == Phase::PlayerTurn);
    CHECK_EQ(r.inventory(Side::Player).count(), 0);
    CHECK_EQ(r.inventory(Side::Dealer).count(), 0);

    r.startBatch(1);
    CHECK(r.phase() == Phase::PlayerGrab);
    CHECK_EQ(r.itemsLeftToGrab(), 2);
    CHECK_EQ(r.health(Side::Player), 4);
    r.startBatch(2);
    CHECK_EQ(r.health(Side::Dealer), 6);
    CHECK_EQ(r.itemsLeftToGrab(), 4);
}

TEST(rounds_advance_then_repeat_last) {
    Rules r = bare({B});
    int expectLives[] = {3, 3, 3, 5, 5, 5};
    int expectBlanks[] = {2, 2, 3, 2, 2, 2};
    for (int k = 0; k < 6; k++) {
        r.devSetShells({B});
        r.devSetPhase(Phase::PlayerTurn);
        CHECK(r.shoot(Target::Opponent));
        CHECK(r.phase() == Phase::RoundOver);
        r.startRound();
        CHECK_EQ(r.round(), k + 1 > 4 ? 4 : k + 1);
        CHECK_EQ(r.livesLeft(), expectLives[k]);
        CHECK_EQ(r.blanksLeft(), expectBlanks[k]);
        CHECK_EQ(r.health(Side::Player), 2);   // only round 0 sets health
    }
}

TEST(item_pools_main_mode) {
    // Main mode never hands out the double-or-nothing items, and at most 2 cigarettes per side.
    for (uint32_t seed = 1; seed < 300; seed++) {
        Rules r;
        r.newGame(Mode::Main, seed);
        r.startBatch(2);
        for (int round = 0; round < 5; round++) {
            while (r.phase() == Phase::PlayerGrab) {
                Item it = r.grabItem();
                if (it == Item::None) { r.endGrabbing(); break; }
                r.placeItem(r.inventory(Side::Player).firstFree());
                if (r.itemsLeftToGrab() == 0) r.endGrabbing();
            }
            for (int s = 0; s < 2; s++) {
                const Inventory& inv = r.inventory((Side)s);
                CHECK(inv.countOf(Item::Medicine) == 0 && inv.countOf(Item::Phone) == 0);
                CHECK(inv.countOf(Item::Adrenaline) == 0 && inv.countOf(Item::Inverter) == 0);
                CHECK(inv.countOf(Item::Cigarettes) <= 2);
                CHECK(inv.count() <= kGridSlots);
            }
            r.devSetShells({B});
            r.devSetPhase(Phase::PlayerTurn);
            r.shoot(Target::Opponent);
            if (r.phase() == Phase::RoundOver) r.startRound();
            else break;
        }
    }
}

TEST(grid_full_no_space) {
    Rules r;
    r.newGame(Mode::Main, 3);
    r.startBatch(2);
    for (int i = 0; i < kGridSlots; i++) r.devGiveItem(Side::Player, Item::Beer);
    Item it = r.grabItem();
    CHECK(it == Item::None);
    CHECK(hasEvent(r.events(), Ev::NoSpace, Side::Player));
    CHECK_EQ(r.itemsLeftToGrab(), 0);
}

// ----------------------------------------------------------------------------------- shooting
TEST(shoot_blank_self_goes_again) {
    Rules r = bare({B, L});
    CHECK(r.shoot(Target::Self));
    CHECK(r.phase() == Phase::PlayerTurn);
    CHECK(r.turn() == Side::Player);
    CHECK_EQ(r.health(Side::Player), 2);
}

TEST(shoot_live_self_passes_turn) {
    Rules r = bare({L, B});
    CHECK(r.shoot(Target::Self));
    CHECK_EQ(r.health(Side::Player), 1);
    CHECK(r.phase() == Phase::DealerTurn);
}

TEST(shoot_dealer_blank_passes_turn) {
    Rules r = bare({B, B});
    CHECK(r.shoot(Target::Opponent));
    CHECK(r.phase() == Phase::DealerTurn);
    CHECK_EQ(r.health(Side::Dealer), 2);
}

TEST(kill_dealer_wins_batch) {
    Rules r = bare({L, B}, 2, 1);
    CHECK(r.shoot(Target::Opponent));
    CHECK_EQ(r.health(Side::Dealer), 0);
    CHECK(r.phase() == Phase::BatchOver);
    r.nextBatch();
    CHECK_EQ(r.batch(), 1);
}

TEST(player_death) {
    Rules r = bare({L, B}, 1, 2);
    r.shoot(Target::Self);
    CHECK(r.phase() == Phase::PlayerDead);
    auto ev = r.takeEvents();
    bool normal = false;
    for (auto& e : ev) if (e.type == Ev::PlayerDead) normal = e.a == 0;
    CHECK(normal);
}

TEST(last_shell_ends_round) {
    Rules r = bare({B});
    r.shoot(Target::Self);
    CHECK(r.phase() == Phase::RoundOver);
}

// -------------------------------------------------------------------------------------- items
TEST(handsaw_doubles_one_shot) {
    Rules r = bare({L, L, B}, 4, 4);
    r.devGiveItem(Side::Player, Item::Handsaw);
    CHECK(r.useItem(0));
    CHECK(r.sawed());
    CHECK(!r.canUse(0));
    r.shoot(Target::Opponent);
    CHECK_EQ(r.health(Side::Dealer), 2);
    CHECK(!r.sawed());
}

TEST(cannot_saw_twice) {
    Rules r = bare({L, B}, 4, 4);
    r.devGiveItem(Side::Player, Item::Handsaw);
    r.devGiveItem(Side::Player, Item::Handsaw);
    CHECK(r.useItem(0));
    CHECK(!r.canUse(1));
}

TEST(handcuffs_skip_one_dealer_turn) {
    Rules r = bare({B, B, B, L}, 2, 2);
    r.devGiveItem(Side::Player, Item::Handcuffs);
    r.devGiveItem(Side::Player, Item::Handcuffs);
    CHECK(r.useItem(0));
    CHECK(r.cuffed(Side::Dealer));
    CHECK(!r.canUse(1));                       // already cuffed
    r.shoot(Target::Opponent);                 // blank: turn would pass, dealer skips
    CHECK(r.phase() == Phase::PlayerTurn);
    CHECK(hasEvent(r.events(), Ev::CuffSkip, Side::Dealer));
    r.shoot(Target::Opponent);                 // dealer breaks free this time
    CHECK(r.phase() == Phase::DealerTurn);
    CHECK(!r.cuffed(Side::Dealer));
    CHECK(hasEvent(r.events(), Ev::CuffBreak, Side::Dealer));
}

TEST(beer_racks_shell) {
    Rules r = bare({L, B});
    r.devGiveItem(Side::Player, Item::Beer);
    CHECK(r.useItem(0));
    CHECK_EQ((int)r.shells().size(), 1);
    CHECK(r.shells()[0] == B);
    CHECK(r.phase() == Phase::PlayerTurn);
}

TEST(beer_on_last_shell_ends_round) {
    Rules r = bare({L});
    r.devGiveItem(Side::Player, Item::Beer);
    CHECK(r.useItem(0));
    CHECK(r.phase() == Phase::RoundOver);
}

TEST(magnifier_reveals_chamber) {
    Rules r = bare({L, B});
    r.devGiveItem(Side::Player, Item::Magnifier);
    r.useItem(0);
    bool seen = false;
    for (auto& e : r.events()) if (e.type == Ev::ShellRevealed && e.side == Side::Player) seen = e.shell == L && e.a == 0;
    CHECK(seen);
}

TEST(inverter_flips) {
    Rules r = bare({L, B});
    r.devGiveItem(Side::Player, Item::Inverter);
    r.useItem(0);
    CHECK(r.shells()[0] == B);
}

TEST(cigarettes_cap_at_max) {
    Rules r = bare({L, B}, 2, 2);
    r.devGiveItem(Side::Player, Item::Cigarettes);
    r.useItem(0);
    CHECK_EQ(r.health(Side::Player), 2);       // already at max
    r.devSetHealth(Side::Player, 1);
    r.devGiveItem(Side::Player, Item::Cigarettes);
    r.useItem(0);
    CHECK_EQ(r.health(Side::Player), 2);
}

TEST(medicine_odds) {
    int heals = 0, n = 4000;
    for (int i = 0; i < n; i++) {
        Rules r = bare({L, B}, 2, 2, 1000 + i);
        r.devSetHealth(Side::Player, 1);
        r.devGiveItem(Side::Player, Item::Medicine);
        r.useItem(0);
        if (r.health(Side::Player) == 2) heals++;      // +2 capped at max 2
        else CHECK(r.phase() == Phase::PlayerDead);    // 1 - 1 = dead
    }
    float p = heals / (float)n;
    CHECK(p > 0.47f && p < 0.53f);
}

TEST(no_handsaw_on_first_load_at_two_health) {
    int sawsAtTwo = 0, sawsAbove = 0, sawsLater = 0;
    for (uint32_t seed = 1; seed < 1500; seed++) {
        Rules r;
        r.newGame(Mode::DoubleOrNothing, seed);
        bool two = r.roundDef().startingHealth == 2;
        for (int round = 0; round < 2; round++) {
            while (r.phase() == Phase::PlayerGrab) {
                if (r.itemsLeftToGrab() > 0 && r.grabItem() != Item::None) r.placeItem(r.inventory(Side::Player).firstFree());
                else r.endGrabbing();
            }
            int saws = r.inventory(Side::Player).countOf(Item::Handsaw) + r.inventory(Side::Dealer).countOf(Item::Handsaw);
            if (round == 0) (two ? sawsAtTwo : sawsAbove) += saws;
            else if (two) sawsLater += saws;
            r.devSetShells({B});
            r.devSetPhase(Phase::PlayerTurn);
            r.shoot(Target::Opponent);
            if (r.phase() == Phase::RoundOver) r.startRound();
        }
    }
    CHECK_EQ(sawsAtTwo, 0);
    CHECK(sawsAbove > 0 && sawsLater > 0);
}

TEST(text_with_number) {
    // the same lines from either version's text file
    const char* path = "build/host/text_test.txt";
    for (int v = 0; v < 2; v++) {
        FILE* f = std::fopen(path, "wb");
        CHECK(f != nullptr);
        if (!f) return;
        std::fputs(v ? "LIVEROUNDS|%s LIVE ROUNDS.\nBLANKROUND|%s BLANK.\nMEDICINE DESC|50% CHANCE\n"
                     : "LIVEROUNDS|LIVE ROUNDS.\nBLANKROUND|BLANK.\nMEDICINE DESC|40% CHANCE\n", f);
        std::fclose(f);
        Text t;
        CHECK(t.load(path));
        CHECK(t.with("LIVEROUNDS", "3") == "3 LIVE ROUNDS.");
        CHECK(t.with("BLANKROUND", "") == "BLANK.");
        CHECK(t("MEDICINE DESC") == "50% CHANCE");
    }
    std::remove(path);
}

TEST(phone_reports_future_shell) {
    for (uint32_t seed = 1; seed < 200; seed++) {
        Rules r = bare({L, B, L, B, B, L, B, L}, 2, 2, seed);
        r.devGiveItem(Side::Player, Item::Phone);
        r.useItem(0);
        for (auto& e : r.events())
            if (e.type == Ev::PhoneMessage) {
                CHECK(e.a >= 1 && e.a <= 6);   // never the eighth: it has no line
                CHECK(e.shell == r.shells()[e.a]);
            }
    }
    Rules r = bare({L});
    r.devGiveItem(Side::Player, Item::Phone);
    r.useItem(0);
    bool unfortunate = false;
    for (auto& e : r.events()) if (e.type == Ev::PhoneMessage) unfortunate = e.a == -1;
    CHECK(unfortunate);
}

TEST(adrenaline_steal) {
    Rules r = bare({L, B}, 2, 2);
    r.devGiveItem(Side::Player, Item::Adrenaline);
    r.devGiveItem(Side::Dealer, Item::Adrenaline);
    r.devGiveItem(Side::Dealer, Item::Inverter);
    CHECK(r.useItem(0));
    CHECK(r.phase() == Phase::PlayerSteal);
    CHECK(!r.canSteal(0));                     // can't steal adrenaline
    CHECK(r.canSteal(1));
    CHECK(r.stealItem(1));
    CHECK(r.shells()[0] == B);                 // stolen inverter applied
    CHECK_EQ(r.inventory(Side::Dealer).countOf(Item::Inverter), 0);
    CHECK(r.phase() == Phase::PlayerTurn);
}

TEST(adrenaline_timeout) {
    Rules r = bare({L, B});
    r.devGiveItem(Side::Player, Item::Adrenaline);
    r.useItem(0);
    r.cancelSteal();
    CHECK(r.phase() == Phase::PlayerTurn);
    CHECK_EQ(r.inventory(Side::Player).count(), 0);   // adrenaline is spent
}

// -------------------------------------------------------------------------------- final batch
TEST(final_batch_wire_cut) {
    Rules r;
    r.newGame(Mode::Main, 5);
    r.startBatch(2);
    r.endGrabbing();
    r.devSetShells({L, B, B});
    r.devSetHealth(Side::Player, 3);
    r.devSetPhase(Phase::PlayerTurn);
    r.shoot(Target::Self);                     // 3 -> 2 -> wire cut, locked to 1
    CHECK(r.wireCut(Side::Player));
    CHECK_EQ(r.health(Side::Player), 1);
    // cigarettes no longer heal
    r.devSetPhase(Phase::PlayerTurn);
    r.devGiveItem(Side::Player, Item::Cigarettes);
    int slot = -1;
    for (int i = 0; i < kGridSlots; i++) if (r.inventory(Side::Player).slots[i].item == Item::Cigarettes) slot = i;
    r.useItem(slot);
    CHECK_EQ(r.health(Side::Player), 1);
    // death now is the true death
    r.devSetShells({L, B});
    r.devSetPhase(Phase::PlayerTurn);
    r.shoot(Target::Self);
    CHECK(r.phase() == Phase::PlayerDead);
    bool trueDeath = false;
    for (auto& e : r.events()) if (e.type == Ev::PlayerDead) trueDeath = e.a == 1;
    CHECK(trueDeath);
}

TEST(beat_final_batch_wins_game) {
    Rules r;
    r.newGame(Mode::Main, 5);
    r.startBatch(2);
    r.endGrabbing();
    r.devSetShells({L, B});
    r.devSetHealth(Side::Dealer, 1);
    r.devSetPhase(Phase::PlayerTurn);
    r.shoot(Target::Opponent);
    CHECK(r.phase() == Phase::GameOver);
    CHECK(hasEvent(r.events(), Ev::GameWon, Side::Player));
}

// ---------------------------------------------------------------------------------- dealer AI
static Rules dealerTurn(std::vector<Shell> shells, std::vector<Item> dealerItems, int hpDealer = 2, uint32_t seed = 1) {
    Rules r = bare(shells, 2, hpDealer, seed);
    for (Item it : dealerItems) r.devGiveItem(Side::Dealer, it);
    r.devSetPhase(Phase::DealerTurn);
    return r;
}

TEST(dealer_magnifier_then_shoots_player_on_live) {
    Rules r = dealerTurn({L, B, B}, {Item::Magnifier});
    DealerAction a = r.dealerStep();
    CHECK(a.kind == DealerAction::UseItem && a.item == Item::Magnifier);
    a = r.dealerStep();
    CHECK(a.kind == DealerAction::Shoot && a.target == Target::Opponent);
    CHECK_EQ(r.health(Side::Player), 1);
    CHECK(r.phase() == Phase::PlayerTurn);
}

TEST(dealer_magnifier_blank_shoots_self_and_goes_again) {
    Rules r = dealerTurn({B, L, B}, {Item::Magnifier});
    r.dealerStep();
    DealerAction a = r.dealerStep();
    CHECK(a.kind == DealerAction::Shoot && a.target == Target::Self);
    CHECK(r.phase() == Phase::DealerTurn);
}

TEST(dealer_inverts_known_blank) {
    Rules r = dealerTurn({B, L, B}, {Item::Magnifier, Item::Inverter});
    CHECK(r.dealerStep().item == Item::Magnifier);
    DealerAction a = r.dealerStep();
    CHECK(a.kind == DealerAction::UseItem && a.item == Item::Inverter);
    CHECK(r.shells()[0] == L);
    a = r.dealerStep();
    CHECK(a.kind == DealerAction::Shoot && a.target == Target::Opponent);
}

TEST(dealer_saws_known_live) {
    Rules r = dealerTurn({L, B, B}, {Item::Magnifier, Item::Handsaw}, 2);
    r.dealerStep();
    DealerAction a = r.dealerStep();
    CHECK(a.item == Item::Handsaw);
    CHECK(r.sawed());
    r.dealerStep();
    CHECK_EQ(r.health(Side::Player), 0);
    CHECK(r.phase() == Phase::PlayerDead);
}

TEST(dealer_smokes_when_hurt) {
    Rules r = dealerTurn({L, B, B}, {Item::Cigarettes}, 1);
    DealerAction a = r.dealerStep();
    CHECK(a.item == Item::Cigarettes);
    CHECK_EQ(r.health(Side::Dealer), 2);
    Rules full = dealerTurn({L, B, B}, {Item::Cigarettes}, 2);
    CHECK(full.dealerStep().kind == DealerAction::Shoot);   // at max: keeps them
}

TEST(dealer_cuffs_player) {
    Rules r = dealerTurn({B, B, L}, {Item::Handcuffs});
    DealerAction a = r.dealerStep();
    CHECK(a.item == Item::Handcuffs);
    CHECK(r.cuffed(Side::Player));
    // on the last shell it doesn't bother
    Rules one = dealerTurn({L}, {Item::Handcuffs});
    CHECK(one.dealerStep().kind == DealerAction::Shoot);
}

TEST(dealer_knows_last_shell) {
    Rules r = dealerTurn({L}, {});
    DealerAction a = r.dealerStep();
    CHECK(a.kind == DealerAction::Shoot && a.target == Target::Opponent);
    Rules b = dealerTurn({B}, {});
    a = b.dealerStep();
    CHECK(a.kind == DealerAction::Shoot && a.target == Target::Self);
}

TEST(dealer_scans_items_in_table_order) {
    // Beer before magnifier on the table: with nothing known the beer comes first.
    Rules r = dealerTurn({L, B, B}, {Item::Beer, Item::Magnifier});
    CHECK(r.dealerStep().item == Item::Beer);
    Rules m = dealerTurn({L, B, B}, {Item::Magnifier, Item::Beer});
    CHECK(m.dealerStep().item == Item::Magnifier);
}

TEST(dealer_steals_with_adrenaline) {
    Rules r = bare({L, B, B}, 2, 2);
    r.devGiveItem(Side::Player, Item::Magnifier);
    r.devGiveItem(Side::Dealer, Item::Adrenaline);
    r.devSetPhase(Phase::DealerTurn);
    DealerAction a = r.dealerStep();
    CHECK(a.kind == DealerAction::UseItem && a.item == Item::Magnifier && a.stolen);
    CHECK_EQ(r.inventory(Side::Player).count(), 0);
    CHECK_EQ(r.inventory(Side::Dealer).count(), 0);
}

TEST(dealer_medicine_odds) {
    int heals = 0, n = 4000;
    for (int i = 0; i < n; i++) {
        Rules r;
        r.newGame(Mode::Main, 3000 + i);
        r.startBatch(1);                       // 4 health at most: the dealer only takes it below that
        r.devSetShells({L, B, B});
        r.devSetHealth(Side::Dealer, 2);
        r.devGiveItem(Side::Dealer, Item::Medicine);
        r.devSetPhase(Phase::DealerTurn);
        DealerAction a = r.dealerStep();
        CHECK(a.item == Item::Medicine);
        if (r.health(Side::Dealer) > 2) heals++;
    }
    float p = heals / (float)n;
    CHECK(p > 0.47f && p < 0.53f);
}

TEST(dealer_handsaw_coin_flip) {
    // Unknown shell, holding a saw: half the time it saws and shoots the player, else shoots itself.
    int sawn = 0, n = 2000;
    for (int i = 0; i < n; i++) {
        Rules r = dealerTurn({L, B, B, L}, {Item::Handsaw}, 2, 500 + i);
        DealerAction a = r.dealerStep();
        if (a.kind == DealerAction::UseItem) {
            sawn++;
            CHECK(a.item == Item::Handsaw);
            CHECK(r.dealerStep().target == Target::Opponent);
        } else {
            CHECK(a.target == Target::Self);
        }
    }
    CHECK(sawn > n * 45 / 100 && sawn < n * 55 / 100);
}

// -------------------------------------------------------------------------------- simulations
// Random player against the dealer for whole games: rules never break and games end.
static void simulate(Mode mode, uint32_t seed, int& games, int& wins, int& deaths) {
    Rules r;
    r.newGame(mode, seed);
    Rng pick(seed * 7919u + 1);
    int steps = 0;
    while (steps++ < 20000) {
        for (int s = 0; s < 2; s++) {
            int hp = r.health((Side)s);
            CHECK(hp >= 0 && hp <= r.maxHealth());
            CHECK(r.inventory((Side)s).count() <= kGridSlots);
        }
        switch (r.phase()) {
        case Phase::PlayerGrab:
            if (r.itemsLeftToGrab() > 0 && r.heldItem() == Item::None) {
                if (r.grabItem() != Item::None) r.placeItem(r.inventory(Side::Player).firstFree());
            } else r.endGrabbing();
            break;
        case Phase::PlayerTurn: {
            int choice = pick.range(0, 3);
            if (choice == 0) {
                for (int i = 0; i < kGridSlots; i++) if (r.canUse(i)) { r.useItem(i); break; }
                if (r.phase() == Phase::PlayerTurn) r.shoot(pick.range(0, 1) ? Target::Opponent : Target::Self);
            } else r.shoot(choice == 1 ? Target::Self : Target::Opponent);
            break;
        }
        case Phase::PlayerSteal: {
            bool stole = false;
            for (int i = 0; i < kGridSlots && !stole; i++) if (r.canSteal(i)) stole = r.stealItem(i);
            if (!stole) r.cancelSteal();
            break;
        }
        case Phase::DealerTurn: {
            DealerAction a = r.dealerStep();
            CHECK(a.kind != DealerAction::None || r.phase() != Phase::DealerTurn);
            break;
        }
        case Phase::RoundOver: r.startRound(); break;
        case Phase::BatchOver: r.nextBatch(); break;
        case Phase::PlayerDead: deaths++; games++; return;
        case Phase::GameOver: wins++; games++; return;
        default: CHECK(false); return;
        }
        r.takeEvents();
    }
    CHECK(false);   // never finished
}

TEST(sim_main_mode) {
    int games = 0, wins = 0, deaths = 0;
    for (uint32_t s = 1; s <= 3000; s++) simulate(Mode::Main, s, games, wins, deaths);
    CHECK_EQ(games, 3000);
    std::printf("  main: %d games, random player won %d, died %d\n", games, wins, deaths);
}

TEST(sim_double_or_nothing) {
    int games = 0, wins = 0, deaths = 0;
    for (uint32_t s = 1; s <= 3000; s++) simulate(Mode::DoubleOrNothing, s, games, wins, deaths);
    CHECK_EQ(games, 3000);
    std::printf("  double or nothing: %d games, random player won %d, died %d\n", games, wins, deaths);
}

TEST(deterministic_from_seed) {
    auto run = [](uint32_t seed) {
        Rules r;
        r.newGame(Mode::DoubleOrNothing, seed);
        std::vector<int> log;
        for (int k = 0; k < 400; k++) {
            switch (r.phase()) {
            case Phase::PlayerGrab:
                if (r.itemsLeftToGrab() > 0 && r.grabItem() != Item::None) r.placeItem(r.inventory(Side::Player).firstFree());
                else r.endGrabbing();
                break;
            case Phase::PlayerTurn: r.shoot(Target::Opponent); break;
            case Phase::DealerTurn: r.dealerStep(); break;
            case Phase::RoundOver: r.startRound(); break;
            case Phase::BatchOver: r.nextBatch(); break;
            default: k = 400; break;
            }
            for (auto& e : r.takeEvents()) log.push_back((int)e.type * 1000 + e.a * 10 + (int)e.shell);
        }
        return log;
    };
    CHECK(run(42) == run(42));
    CHECK(run(42) != run(43));
}

int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : nullptr;
    int ran = 0;
    for (auto& t : tests()) {
        if (only && !std::strstr(t.first, only)) continue;
        g_test = t.first;
        int before = g_fail;
        t.second();
        std::printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", t.first);
        ran++;
    }
    std::printf("\n%d tests, %d checks, %d failures\n", ran, g_checks, g_fail);
    return g_fail ? 1 : 0;
}
