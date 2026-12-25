// Buckshot Roulette 3DS - game rules (see rules.h, docs/rules.md).
#include "game/rules.h"

#include <algorithm>

namespace br::game {

// ------------------------------------------------------------------------------------------- data
const char* itemName(Item it) {
    switch (it) {
    case Item::Handsaw: return "handsaw";
    case Item::Magnifier: return "magnifying glass";
    case Item::Beer: return "beer";
    case Item::Cigarettes: return "cigarettes";
    case Item::Handcuffs: return "handcuffs";
    case Item::Medicine: return "expired medicine";
    case Item::Phone: return "burner phone";
    case Item::Adrenaline: return "adrenaline";
    case Item::Inverter: return "inverter";
    case Item::Jammer: return "jammer";
    case Item::Remote: return "remote";
    default: return "none";
    }
}

// {startingHealth, blanks, lives, usingItems, itemsToGrab, shuffle, randomInsert, bootCounter}
const BatchDef kBatches[kMainBatches] = {
    {{{2, 2, 1, false, 0, false, true, true},
      {0, 2, 3, false, 0, false, true, false},
      {0, 2, 3, false, 0, false, true, false},
      {0, 3, 3, false, 0, false, true, false},
      {0, 2, 5, false, 0, false, true, false}}},
    {{{4, 1, 1, true, 2, false, true, true},
      {0, 2, 2, true, 2, false, true, false},
      {0, 2, 3, true, 2, false, true, false},
      {0, 3, 3, true, 2, false, true, false},
      {0, 2, 5, true, 2, false, true, false}}},
    {{{6, 2, 1, true, 4, false, true, true},
      {0, 4, 4, true, 4, true, true, false},
      {0, 2, 3, true, 4, true, true, false},
      {0, 2, 4, true, 4, true, true, false},
      {0, 3, 5, true, 4, true, true, false}}},
};

int itemPoolMax(Mode mode, Item it) {
    //                          -  saw mag beer cig cuff med phone adr inv
    static const int kMain[] = {0, 8, 8, 8, 2, 8, 0, 0, 0, 0};
    static const int kDon[]  = {0, 3, 3, 2, 1, 1, 1, 1, 2, 8};
    int i = (int)it;
    if (i <= 0 || i >= kItemCount) return 0;
    return mode == Mode::Main ? kMain[i] : kDon[i];
}

// -------------------------------------------------------------------------------------------- rng
static uint32_t rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

void Rng::reseed(uint32_t seed) {
    uint32_t z = seed;
    for (int i = 0; i < 4; i++) {     // splitmix32 to fill the state
        z += 0x9E3779B9u;
        uint32_t t = z;
        t = (t ^ (t >> 16)) * 0x85EBCA6Bu;
        t = (t ^ (t >> 13)) * 0xC2B2AE35u;
        s[i] = t ^ (t >> 16);
    }
    if (!(s[0] | s[1] | s[2] | s[3])) s[0] = 1;
}

uint32_t Rng::next() {
    uint32_t r = rotl(s[1] * 5, 7) * 9;
    uint32_t t = s[1] << 9;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 11);
    return r;
}

int Rng::range(int lo, int hi) {
    if (hi <= lo) return lo;
    uint32_t span = (uint32_t)(hi - lo) + 1;
    return lo + (int)((uint64_t)next() * span >> 32);
}

float Rng::unit() { return (next() >> 8) * (1.0f / 16777216.0f); }

// -------------------------------------------------------------------------------------- inventory
int Inventory::count() const {
    int n = 0;
    for (const Slot& s : slots) n += s.item != Item::None;
    return n;
}
int Inventory::countOf(Item it) const {
    int n = 0;
    for (const Slot& s : slots) n += s.item == it;
    return n;
}
int Inventory::firstFree() const {
    for (int i = 0; i < kGridSlots; i++)
        if (slots[i].item == Item::None) return i;
    return -1;
}
void Inventory::clear() {
    for (Slot& s : slots) s = Slot{};
}

// ------------------------------------------------------------------------------------------ setup
void Rules::newGame(Mode mode, uint32_t seed) {
    mode_ = mode;
    rng.reseed(seed);
    events_.clear();
    startBatch(0);
}

void Rules::generateEndlessBatch() {
    // Double or nothing: every round of every batch is random. Only round 0 boots the counter, so its
    // health is the one that counts.
    for (int i = 0; i < kBatchRounds; i++) {
        RoundDef& r = rounds_[i];
        r = RoundDef{};
        r.startingHealth = rng.range(2, 4);
        int total = rng.range(2, 8);
        r.lives = std::max(1, total / 2);
        r.blanks = total - r.lives;
        r.itemsToGrab = rng.range(2, 5);
        r.usingItems = true;
        r.shuffle = rng.range(0, 1) == 1;
        r.randomInsert = true;
        r.bootCounter = i == 0;
    }
}

void Rules::clearItems() {
    for (int s = 0; s < 2; s++) {
        inv_[s].clear();
        for (int i = 0; i < kItemCount; i++) amount_[s][i] = 0;
    }
    held_ = Item::None;
    dLastList_.clear();
}

void Rules::startBatch(int index) {
    batch_ = index;
    round_ = 0;
    if (endless()) generateEndlessBatch();
    else for (int i = 0; i < kBatchRounds; i++) rounds_[i] = kBatches[index].rounds[i];
    hp_[0] = hp_[1] = 0;
    wireCut_[0] = wireCut_[1] = false;
    cuffed_[0] = cuffed_[1] = false;
    aboutToBreakFree_[0] = aboutToBreakFree_[1] = false;
    // a sawn barrel grows back between batches (EndMainBatch / RestartBatch: GrowBarrel); say so, or the flow
    // never shows it and the barrel stays cut through the next batch
    if (sawed_) { sawed_ = false; emit(Ev::BarrelRegrown); }
    shells_.clear();
    dealerMemory_.clear();
    clearItems();
    dealerResetMemory();
    dAdrenalineSetup_ = false;
    emit(Ev::BatchStarted, Side::Player, Item::None, Shell::Blank, index);
    round_ = -1;
    startRound();
}

void Rules::nextBatch() {
    if (phase_ != Phase::BatchOver) return;
    startBatch(batch_ + 1 >= kMainBatches ? 0 : batch_ + 1);
}

void Rules::startRound() {
    // the first load of a batch uses round 0; later loads advance until the last round, which repeats
    if (round_ < 0) round_ = 0;
    else if (round_ < kBatchRounds - 1) round_++;
    cuffed_[0] = cuffed_[1] = false;
    aboutToBreakFree_[0] = aboutToBreakFree_[1] = false;
    if (sawed_) { sawed_ = false; emit(Ev::BarrelRegrown); }
    emit(Ev::RoundStarted, Side::Player, Item::None, Shell::Blank, round_);
    const RoundDef& r = rounds_[round_];
    if (r.bootCounter) {
        hp_[0] = hp_[1] = r.startingHealth;
        emit(Ev::HealthSet, Side::Player, Item::None, Shell::Blank, hp_[0]);
        emit(Ev::HealthSet, Side::Dealer, Item::None, Shell::Blank, hp_[1]);
    }
    if (r.usingItems) {
        grabLeft_ = r.itemsToGrab;
        held_ = Item::None;
        phase_ = Phase::PlayerGrab;
        return;
    }
    loadShells();
    beginPlayerTurn();
}

// ------------------------------------------------------------------------------------ item grabbing
// The item types this side can still draw (`out` holds kItemCount); returns how many.
int Rules::drawableItems(Side s, Item* out) const {
    // v2.2.0: no handsaw on the first load of a set that starts at 2 health (one sawn live shell would end it)
    bool noSaw = round_ == 0 && rounds_[0].startingHealth == 2;
    int n = 0;
    for (int i = 1; i < kItemCount; i++) {
        if (noSaw && (Item)i == Item::Handsaw) continue;
        int mx = itemPoolMax(mode_, (Item)i);
        if (mx != 0 && amount_[(int)s][i] != mx) out[n++] = (Item)i;
    }
    return n;
}

Item Rules::grabItem() {
    if (phase_ != Phase::PlayerGrab || grabLeft_ <= 0 || held_ != Item::None) return Item::None;
    Item pick[kItemCount];
    int n = drawableItems(Side::Player, pick);
    if (n == 0) { grabLeft_ = 0; return Item::None; }
    Item it = pick[rng.range(0, n - 1)];
    grabLeft_--;
    if (inv_[0].count() == kGridSlots) {
        // the grid is full: the item goes back and grabbing ends
        emit(Ev::NoSpace, Side::Player, it);
        grabLeft_ = 0;
        return Item::None;
    }
    amount_[0][(int)it]++;
    held_ = it;
    emit(Ev::ItemGrabbed, Side::Player, it, Shell::Blank, -1);
    return it;
}

bool Rules::placeItem(int slot) {
    if (phase_ != Phase::PlayerGrab || held_ == Item::None) return false;
    if (slot < 0 || slot >= kGridSlots || inv_[0].slots[slot].item != Item::None) return false;
    inv_[0].slots[slot] = {held_, ++orderCounter_};
    emit(Ev::ItemGrabbed, Side::Player, held_, Shell::Blank, slot);
    held_ = Item::None;
    return true;
}

void Rules::endGrabbing() {
    if (phase_ != Phase::PlayerGrab) return;
    if (held_ != Item::None) {          // never placed: put it back
        amount_[0][(int)held_]--;
        held_ = Item::None;
    }
    grabLeft_ = 0;
    grabDealerItems();
    loadShells();
    beginPlayerTurn();
}

void Rules::grabDealerItems() {
    for (int k = 0; k < rounds_[round_].itemsToGrab; k++) {
        if (inv_[1].count() >= kGridSlots) continue;
        Item pick[kItemCount];
        int n = drawableItems(Side::Dealer, pick);
        if (n == 0) break;
        Item it = pick[rng.range(0, n - 1)];
        amount_[1][(int)it]++;
        int freeSlots[kGridSlots], nf = 0;
        for (int i = 0; i < kGridSlots; i++)
            if (inv_[1].slots[i].item == Item::None) freeSlots[nf++] = i;
        int slot = freeSlots[rng.range(0, nf - 1)];
        inv_[1].slots[slot] = {it, ++orderCounter_};
        dLastList_.push_back(it);
        emit(Ev::ItemGrabbed, Side::Dealer, it, Shell::Blank, slot);
    }
}

// ----------------------------------------------------------------------------------------- shells
void Rules::loadShells() {
    const RoundDef& r = rounds_[round_];
    shells_.clear();
    for (int i = 0; i < r.lives; i++) shells_.push_back(Shell::Live);
    for (int i = 0; i < r.blanks; i++) shells_.push_back(Shell::Blank);
    if (r.shuffle) rng.shuffle(shells_);
    if (r.randomInsert) { rng.shuffle(shells_); rng.shuffle(shells_); }
    dealerMemory_.assign(shells_.size(), false);
    emit(Ev::ShellsLoaded, Side::Player, Item::None, Shell::Blank, r.lives, r.blanks);
}

int Rules::livesLeft() const { return (int)std::count(shells_.begin(), shells_.end(), Shell::Live); }
int Rules::blanksLeft() const { return (int)std::count(shells_.begin(), shells_.end(), Shell::Blank); }

void Rules::ejectChamber() {
    if (shells_.empty()) return;
    shells_.erase(shells_.begin());
    if (!dealerMemory_.empty()) dealerMemory_.erase(dealerMemory_.begin());
}

// ------------------------------------------------------------------------------------------ health
void Rules::checkWire() {
    // Final batch: once a side drops to 2 or less its defibrillator wire is cut and health is locked to 1.
    if (!finalBatch()) return;
    for (int s = 0; s < 2; s++) {
        if (!wireCut_[s] && hp_[s] > 0 && hp_[s] <= 2) {
            wireCut_[s] = true;
            hp_[s] = 1;
            emit(Ev::WireCut, (Side)s);
        }
    }
}

void Rules::changeHealth(Side s, int delta) {
    int& h = hp_[(int)s];
    int before = h;
    h = std::clamp(h + delta, 0, delta > 0 ? std::max(maxHealth(), before) : before);
    if (h > before) emit(Ev::Healed, s, Item::None, Shell::Blank, h - before);
    if (h < before) emit(Ev::Hurt, s, Item::None, Shell::Blank, before - h);
}

void Rules::outOfHealth(Side s) {
    emit(Ev::Died, s);
    if (s == Side::Player) {
        phase_ = Phase::PlayerDead;
        emit(Ev::PlayerDead, Side::Player, Item::None, Shell::Blank, wireCut_[0] && !endless() ? 1 : 0);
        return;
    }
    emit(Ev::BatchWon, Side::Player, Item::None, Shell::Blank, batch_);
    if (batch_ + 1 >= kMainBatches) {
        phase_ = Phase::GameOver;
        emit(endless() ? Ev::EndlessBatchesWon : Ev::GameWon);
        return;
    }
    phase_ = Phase::BatchOver;
}

// ------------------------------------------------------------------------------------------- turns
void Rules::beginPlayerTurn() {
    turn_ = Side::Player;
    if (cuffed_[0]) {
        if (!aboutToBreakFree_[0]) {
            // first turn in cuffs is lost
            aboutToBreakFree_[0] = true;
            emit(Ev::CuffSkip, Side::Player);
            beginDealerTurn();
            return;
        }
        cuffed_[0] = false;
        aboutToBreakFree_[0] = false;
        emit(Ev::CuffBreak, Side::Player);
    }
    phase_ = Phase::PlayerTurn;
    emit(Ev::TurnStarted, Side::Player);
}

void Rules::dealerCuffCheck() {
    bool brokeFree = aboutToBreakFree_[1];
    if (brokeFree) cuffed_[1] = false;
    aboutToBreakFree_[1] = !brokeFree;
    if (brokeFree) {
        emit(Ev::CuffBreak, Side::Dealer);
        beginDealerTurn();
    } else {
        emit(Ev::CuffSkip, Side::Dealer);
        beginPlayerTurn();
    }
}

void Rules::beginDealerTurn() {
    turn_ = Side::Dealer;
    phase_ = Phase::DealerTurn;
    dLoopFinished_ = false;
    dUsingHandsaw_ = false;
    dUsingMedicine_ = false;
    emit(Ev::TurnStarted, Side::Dealer);
}

void Rules::endTurn(bool playerNext) {
    if (sawed_) { sawed_ = false; emit(Ev::BarrelRegrown); }
    if (shells_.empty()) {
        phase_ = Phase::RoundOver;
        return;
    }
    if (playerNext) beginPlayerTurn();
    else if (cuffed_[1]) dealerCuffCheck();
    else beginDealerTurn();
}

// ------------------------------------------------------------------------------------------- items
void Rules::removeItem(Side s, int slot) {
    inv_[(int)s].slots[slot] = Slot{};
}

void Rules::sawOff(Side s) {
    sawed_ = true;
    emit(Ev::Sawed, s);
}

bool Rules::canUse(int slot) const {
    if (phase_ != Phase::PlayerTurn || slot < 0 || slot >= kGridSlots) return false;
    Item it = inv_[0].slots[slot].item;
    if (it == Item::None || shells_.empty()) return false;
    if (it == Item::Handcuffs && cuffed_[1]) return false;
    if (it == Item::Handsaw && sawed_) return false;
    return true;
}

bool Rules::canSteal(int dealerSlot) const {
    if (phase_ != Phase::PlayerSteal || dealerSlot < 0 || dealerSlot >= kGridSlots) return false;
    Item it = inv_[1].slots[dealerSlot].item;
    if (it == Item::None || it == Item::Adrenaline) return false;
    if (it == Item::Handcuffs && cuffed_[1]) return false;
    if (it == Item::Handsaw && sawed_) return false;
    return true;
}

// Effects shared by the player's own items and the ones they steal.
void Rules::applyItem(Side user, Item it) {
    switch (it) {
    case Item::Handcuffs:
        cuffed_[(int)other(user)] = true;
        aboutToBreakFree_[(int)other(user)] = false;
        emit(Ev::Cuffed, other(user));
        break;
    case Item::Beer: {
        Shell s = shells_[0];
        ejectChamber();
        emit(Ev::ShellEjected, user, Item::None, s);
        if (shells_.empty()) {
            // racked the last shell: next load
            if (sawed_) { sawed_ = false; emit(Ev::BarrelRegrown); }
            phase_ = Phase::RoundOver;
        }
        break;
    }
    case Item::Magnifier:
        emit(Ev::ShellRevealed, user, Item::None, shells_[0], 0);
        break;
    case Item::Cigarettes:
        if (!wireCut_[(int)user]) changeHealth(user, 1);
        break;
    case Item::Handsaw:
        sawOff(user);
        break;
    case Item::Medicine: {
        // +2 or -1 (the player can kill themself with it)
        bool heal = rng.unit() < kMedicineHeal;
        if (forceMed_ >= 0) { heal = forceMed_ == 1; forceMed_ = -1; }   // dev / tests
        emit(Ev::MedicineRoll, user, Item::None, Shell::Blank, heal ? 1 : 0);
        if (heal) {
            if (!wireCut_[(int)user]) changeHealth(user, 2);
        } else {
            changeHealth(user, -1);
            if (hp_[(int)user] == 0) outOfHealth(user);
        }
        break;
    }
    case Item::Inverter:
        shells_[0] = shells_[0] == Shell::Live ? Shell::Blank : Shell::Live;
        emit(Ev::ShellInverted, user);
        break;
    case Item::Phone: {
        int len = (int)shells_.size();
        if (len == 1) {
            emit(Ev::PhoneMessage, user, Item::None, Shell::Blank, -1);
        } else {
            int idx = rng.range(1, len - 1);
            if (idx >= 7) idx--;   // v2.2.0: there is no line for the eighth shell, so it tells the seventh
            emit(Ev::PhoneMessage, user, Item::None, shells_[idx], idx);
        }
        break;
    }
    case Item::Adrenaline:
        phase_ = Phase::PlayerSteal;
        emit(Ev::StealStarted, user);
        break;
    default: break;
    }
}

bool Rules::useItem(int slot) {
    if (!canUse(slot)) return false;
    Item it = inv_[0].slots[slot].item;
    amount_[0][(int)it]--;
    removeItem(Side::Player, slot);
    emit(Ev::ItemUsed, Side::Player, it, Shell::Blank, slot, 0);
    applyItem(Side::Player, it);
    return true;
}

bool Rules::stealItem(int dealerSlot) {
    if (!canSteal(dealerSlot)) return false;
    Item it = inv_[1].slots[dealerSlot].item;
    amount_[1][(int)it]--;
    removeItem(Side::Dealer, dealerSlot);
    phase_ = Phase::PlayerTurn;
    emit(Ev::ItemUsed, Side::Player, it, Shell::Blank, dealerSlot, 1);
    applyItem(Side::Player, it);
    return true;
}

void Rules::cancelSteal() {
    if (phase_ != Phase::PlayerSteal) return;
    phase_ = Phase::PlayerTurn;
    emit(Ev::StealCancelled, Side::Player);
}

// ------------------------------------------------------------------------------------------ shooting
bool Rules::shoot(Target t) {
    if (phase_ != Phase::PlayerTurn || shells_.empty()) return false;
    Shell s = shells_[0];
    int dmg = damage();
    ejectChamber();
    Side victim = t == Target::Self ? Side::Player : Side::Dealer;
    emit(Ev::Shot, Side::Player, Item::None, s, (int)t, s == Shell::Live ? dmg : 0);
    if (s == Shell::Live) {
        changeHealth(victim, -dmg);
        if (hp_[(int)victim] == 0) { outOfHealth(victim); return true; }
    }
    checkWire();
    bool again = s == Shell::Blank && t == Target::Self;
    endTurn(again);
    return true;
}

void Rules::dealerResetMemory() {
    dKnows_ = false;
    dKnown_ = -1;
    dTarget_ = -1;
}

void Rules::dealerShoot(Target t) {
    Shell s = shells_[0];
    int dmg = damage();
    ejectChamber();
    Side victim = t == Target::Self ? Side::Dealer : Side::Player;
    emit(Ev::Shot, Side::Dealer, Item::None, s, (int)t, s == Shell::Live ? dmg : 0);
    dealerResetMemory();
    if (s == Shell::Live) {
        changeHealth(victim, -dmg);
        if (hp_[(int)victim] == 0) { outOfHealth(victim); return; }
    }
    checkWire();
    if (s == Shell::Blank && t == Target::Self && !shells_.empty()) {
        // blank on itself: the dealer goes again (the barrel regrows like any shot)
        if (sawed_) { sawed_ = false; emit(Ev::BarrelRegrown); }
        beginDealerTurn();
        return;
    }
    endTurn(true);
}

// --------------------------------------------------------------------------------------- dev hooks
void Rules::devSetShells(const std::vector<Shell>& s) {
    shells_ = s;
    dealerMemory_.assign(s.size(), false);
}
void Rules::devSetHealth(Side s, int hp) { hp_[(int)s] = hp; }
void Rules::devGiveItem(Side s, Item it) {
    int slot = inv_[(int)s].firstFree();
    if (slot < 0) return;
    inv_[(int)s].slots[slot] = {it, ++orderCounter_};
    amount_[(int)s][(int)it]++;
    if (s == Side::Dealer) dLastList_.push_back(it);
}

} // namespace br::game
