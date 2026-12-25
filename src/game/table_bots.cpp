#include "game/table_bots.h"

#include <algorithm>

namespace br::game {

// ------------------------------------------------------------------------------------------------------- one bot
void TableBot::racked(Shell s) {
    int& n = s == Shell::Live ? lives_ : blanks_;
    n = std::max(0, n - 1);
    known_ = ahead_[1];
    for (int i = 0; i + 1 < 8; i++) ahead_[i] = ahead_[i + 1];
    ahead_[7] = -1;
}

void TableBot::see(const TableEvent& e, int me) {
    switch (e.type) {
    case TEv::ShellsLoaded:
        lives_ = e.a;
        blanks_ = e.b;
        known_ = -1;
        std::fill(std::begin(ahead_), std::end(ahead_), -1);
        break;
    case TEv::Shot: case TEv::ShellEjected: racked(e.shell); break;
    case TEv::ShellSeen: if (!e.hidden && e.seat == me) known_ = e.shell == Shell::Live; break;
    case TEv::PhoneMessage: if (!e.hidden && e.seat == me && e.a > 0 && e.a < 8) ahead_[e.a] = e.shell == Shell::Live; break;
    case TEv::ShellInverted:   // everybody sees that it was used; what it now is, only who knew before
        if (known_ >= 0) {
            known_ ^= 1;
            lives_ += known_ ? 1 : -1;
            blanks_ += known_ ? -1 : 1;
        }
        break;
    default: break;
    }
}

void TableBot::choose(net::Client& c, Rng& dice) {
    using net::ActKind;
    const TableView& v = c.view();
    const int me = c.seat();
    const auto& mine = v.seat[me];
    auto have = [&](Item it) {
        for (int k = 0; k < kGridSlots; k++) if (mine.items[k] == it) return k;
        return -1;
    };
    auto someone = [&](auto ok) {   // an opponent that fits, drawn at random
        int pick = -1, n = 0;
        for (int s = 0; s < kSeats; s++) if (s != me && v.alive(s) && ok(s) && dice.range(0, n++) == 0) pick = s;
        return pick;
    };
    // the shell in the chamber is live: for certain, or in how many of 100 cases
    int chance = known_ >= 0 ? known_ * 100 : lives_ + blanks_ > 0 ? lives_ * 100 / (lives_ + blanks_) : 50;
    if (known_ < 0 && blanks_ <= 0) chance = 100;
    if (known_ < 0 && lives_ <= 0) chance = 0;
    const bool sure = chance == 0 || chance == 100;
    auto wants = [&](Item it) {
        switch (it) {
        case Item::Cigarettes: return mine.hp < v.maxHp;
        case Item::Magnifier: return !sure;
        case Item::Handsaw: return !v.sawed && chance >= 60;
        case Item::Inverter: return chance == 0 && v.shellsLeft > 0;
        case Item::Beer: return !sure && chance >= 40 && chance <= 60 && v.shellsLeft > 1;
        case Item::Phone: return !sure && v.shellsLeft > 2;
        case Item::Jammer: return someone([&](int s) { return !v.seat[s].jammed; }) >= 0;
        case Item::Remote: return dice.range(0, 3) == 0;
        default: return false;
        }
    };
    switch (v.phase) {
    case TPhase::Grab: {
        if (mine.held == Item::None) { c.act(ActKind::Grab); return; }
        int k = dice.range(0, kGridSlots - 1);
        for (int i = 0; i < kGridSlots && mine.items[k] != Item::None; i++) k = (k + 1) % kGridSlots;
        c.act(ActKind::Place, 0, k);
        return;
    }
    case TPhase::Turn: {
        for (Item it : {Item::Cigarettes, Item::Magnifier, Item::Phone, Item::Inverter, Item::Beer, Item::Handsaw, Item::Jammer, Item::Remote}) {
            const int k = have(it);
            if (k >= 0 && wants(it) && c.act(ActKind::Use, 0, k)) return;
        }
        const int k = have(Item::Adrenaline);
        if (k >= 0) for (int s = 0; s < kSeats; s++) if (s != me)
            for (Item it : v.seat[s].items) if (it != Item::Remote && wants(it) && c.act(ActKind::Use, 0, k)) return;
        c.act(ActKind::Take);
        return;
    }
    case TPhase::Steal: {
        int spare = -1;
        for (int s = 0; s < kSeats; s++) if (s != me) for (int k = 0; k < kGridSlots; k++) {
            const Item it = v.seat[s].items[k];
            if (it == Item::None || it == Item::Adrenaline || (it == Item::Handsaw && v.sawed)) continue;
            if (it == Item::Jammer && someone([&](int t) { return !v.seat[t].jammed; }) < 0) continue;
            if (wants(it)) { c.act(ActKind::Steal, s, k); return; }
            spare = s * 8 + k;
        }
        if (spare >= 0) c.act(ActKind::Steal, spare / 8, spare % 8);
        return;
    }
    case TPhase::Jam: {
        const int s = someone([&](int t) { return !v.seat[t].jammed; });
        if (s >= 0) c.act(ActKind::Jam, s);
        return;
    }
    case TPhase::Aim: {
        // a blank at oneself keeps the turn
        const bool self = !v.sawed && (chance == 0 || (chance < 35 && dice.range(0, 1)));
        c.act(ActKind::Shoot, self ? me : someone([](int) { return true; }));
        return;
    }
    default: return;
    }
}

} // namespace br::game
