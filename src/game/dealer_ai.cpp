// Buckshot Roulette 3DS - the dealer's decisions (see docs/rules.md, "Dealer").
//
// Each dealerStep() is one pass of the dealer's thinking: it scans its items in the order they reached
// the table and uses the first one whose condition holds; when nothing applies it shoots. The dealer
// only knows the chamber shell when it looked (magnifier), when one shell is left, or (double or
// nothing) when it can work it out from what it has learnt.
#include "game/rules.h"

#include <algorithm>

namespace br::game {

namespace {

struct Entry {
    Item item;
    Side side;
    int slot;
    uint32_t order;
};

void collect(const Inventory& inv, Side side, std::vector<Entry>& out) {
    size_t first = out.size();
    for (int i = 0; i < kGridSlots; i++)
        if (inv.slots[i].item != Item::None) out.push_back({inv.slots[i].item, side, i, inv.slots[i].order});
    std::sort(out.begin() + first, out.end(), [](const Entry& a, const Entry& b) { return a.order < b.order; });
}

int firstSlotOf(const Inventory& inv, Item it) {
    int best = -1;
    uint32_t bestOrder = 0;
    for (int i = 0; i < kGridSlots; i++)
        if (inv.slots[i].item == it && (best < 0 || inv.slots[i].order < bestOrder)) { best = i; bestOrder = inv.slots[i].order; }
    return best;
}

} // namespace

DealerAction Rules::dealerStep() {
    DealerAction act;
    if (phase_ != Phase::DealerTurn) return act;
    if (shells_.empty()) { phase_ = Phase::RoundOver; return act; }

    const int kLive = (int)Shell::Live, kBlank = (int)Shell::Blank;
    auto knowChamber = [&] {
        dKnown_ = (int)shells_[0];
        dTarget_ = dKnown_ == kLive ? (int)Target::Opponent : (int)Target::Self;
        dKnows_ = true;
    };

    // Double or nothing: the dealer works out the chamber from the shells it has learnt.
    if (endless() && !dKnows_) {
        bool known = !dealerMemory_.empty() && dealerMemory_[0];
        if (!known) {
            int lives = livesLeft(), blanks = blanksLeft();
            if (lives == 0 || blanks == 0) known = true;
            for (size_t i = 0; i < shells_.size() && !known; i++)
                if (dealerMemory_[i]) (shells_[i] == Shell::Live ? lives : blanks)--;
            if (lives == 0 || blanks == 0) known = true;
        }
        if (known) knowChamber();
    }
    if (shells_.size() == 1) knowChamber();

    // Quirk kept: "has cigarettes" is read from the previous scan, before this one is built.
    bool hasCigs = std::find(dLastList_.begin(), dLastList_.end(), Item::Cigarettes) != dLastList_.end();

    std::vector<Entry> list;
    collect(inv_[1], Side::Dealer, list);
    bool usingAdrenaline = inv_[1].countOf(Item::Adrenaline) > 0;
    if (usingAdrenaline) {
        dAdrenalineSetup_ = true;
        collect(inv_[0], Side::Player, list);   // with adrenaline the player's items count as its own
    }
    dLastList_.clear();
    for (const Entry& e : list) dLastList_.push_back(e.item);

    Item want = Item::None;
    bool medicineHeal = false;
    int phoneIndex = -1;
    const int size = (int)shells_.size();
    for (const Entry& e : list) {
        Item it = e.item;
        if (it == Item::Magnifier && !dKnows_ && size != 1) {
            want = it;
            knowChamber();
            break;
        }
        if (it == Item::Cigarettes && hp_[1] < maxHealth()) {
            want = it;
            hasCigs = false;
            break;
        }
        if (it == Item::Medicine && hp_[1] < maxHealth() && !hasCigs && !dUsingMedicine_ && hp_[1] != 1) {
            want = it;
            dUsingMedicine_ = true;
            break;
        }
        if (it == Item::Beer && dKnown_ != kLive && size != 1) {
            want = it;
            if (endless()) { dKnows_ = false; dKnown_ = -1; }
            break;
        }
        if (it == Item::Handcuffs && !cuffed_[0] && size != 1) {
            want = it;
            break;
        }
        if (it == Item::Handsaw && !sawed_ && dKnown_ == kLive) {
            want = it;
            dUsingHandsaw_ = true;
            break;
        }
        if (it == Item::Phone && size > 2) {
            phoneIndex = rng.range(1, size - 1);
            if (phoneIndex == 8) phoneIndex = 7;
            want = it;
            break;
        }
        if (it == Item::Inverter && dKnows_ && dKnown_ == kBlank) {
            want = it;
            break;
        }
    }
    if (want == Item::None) dLoopFinished_ = true;

    auto coinFlip = [&]() -> int {
        if (!endless()) return rng.range(0, 1);
        int lives = livesLeft(), blanks = blanksLeft();
        if (lives == blanks) return rng.range(0, 1);
        return lives > blanks ? 1 : 0;
    };

    // Nothing else to do but holding a saw and not sure it's a blank: flip for it.
    bool hasHandsaw = false;
    for (const Entry& e : list) hasHandsaw |= e.item == Item::Handsaw;
    if (dLoopFinished_ && !dUsingHandsaw_ && hasHandsaw && !sawed_ && dKnown_ != kBlank) {
        if (coinFlip() == 0) {
            dTarget_ = (int)Target::Self;
        } else {
            dTarget_ = (int)Target::Opponent;
            want = Item::Handsaw;
            dUsingHandsaw_ = true;
        }
    }

    if (want != Item::None) {
        if (want == Item::Medicine) medicineHeal = rng.unit() < kMedicineHeal;
        amount_[1][(int)want]--;
        int dealerSlot = firstSlotOf(inv_[1], want);
        bool stealing = dealerSlot < 0 && want != Item::Adrenaline && dAdrenalineSetup_ && firstSlotOf(inv_[0], want) >= 0;
        if (stealing) {
            int adr = firstSlotOf(inv_[1], Item::Adrenaline);
            if (adr >= 0) {
                removeItem(Side::Dealer, adr);
                emit(Ev::ItemUsed, Side::Dealer, Item::Adrenaline, Shell::Blank, adr, 0);
            }
            dAdrenalineSetup_ = false;
            // Quirk kept: the original only returns the stolen item to the player's pool when it is the
            // handsaw (its amount loop stops after the first entry).
            if (want == Item::Handsaw) amount_[0][(int)want]--;
            act.slot = firstSlotOf(inv_[0], want);
            removeItem(Side::Player, act.slot);
        } else if (dealerSlot >= 0) {
            act.slot = dealerSlot;
            removeItem(Side::Dealer, dealerSlot);
        }
        auto li = std::find(dLastList_.begin(), dLastList_.end(), want);
        if (li != dLastList_.end()) dLastList_.erase(li);

        act.kind = DealerAction::UseItem;
        act.item = want;
        act.stolen = stealing;
        emit(Ev::ItemUsed, Side::Dealer, want, Shell::Blank, act.slot, stealing ? 1 : 0);

        switch (want) {
        case Item::Magnifier:
            emit(Ev::ShellRevealed, Side::Dealer, Item::None, shells_[0], 0);
            break;
        case Item::Cigarettes:
            if (!wireCut_[1]) changeHealth(Side::Dealer, 1);
            break;
        case Item::Medicine:
            emit(Ev::MedicineRoll, Side::Dealer, Item::None, Shell::Blank, medicineHeal ? 1 : 0);
            if (!wireCut_[1]) changeHealth(Side::Dealer, medicineHeal ? 2 : -1);
            break;
        case Item::Beer: {
            Shell s = shells_[0];
            ejectChamber();
            emit(Ev::ShellEjected, Side::Dealer, Item::None, s);
            // Quirk kept: outside double or nothing the dealer keeps what it knew about the shell it
            // just racked out, and acts on it for the next shell.
            break;
        }
        case Item::Handcuffs:
            cuffed_[0] = true;
            aboutToBreakFree_[0] = false;
            emit(Ev::Cuffed, Side::Player);
            break;
        case Item::Handsaw:
            sawOff(Side::Dealer);
            break;
        case Item::Phone:
            if (phoneIndex >= 0 && phoneIndex < (int)dealerMemory_.size()) dealerMemory_[phoneIndex] = true;
            break;
        case Item::Inverter:
            shells_[0] = Shell::Live;
            dKnown_ = kLive;
            dKnows_ = true;
            dTarget_ = (int)Target::Opponent;
            emit(Ev::ShellInverted, Side::Dealer);
            break;
        default: break;
        }
        if (shells_.empty()) {
            if (sawed_) { sawed_ = false; emit(Ev::BarrelRegrown); }
            phase_ = Phase::RoundOver;
        }
        return act;
    }

    // No item: shoot.
    act.kind = DealerAction::Shoot;
    act.target = dTarget_ >= 0 ? (Target)dTarget_ : (coinFlip() == 0 ? Target::Self : Target::Opponent);
    dealerShoot(act.target);
    return act;
}

} // namespace br::game
