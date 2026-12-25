// Buckshot Roulette 3DS - multiplayer rules (see table_rules.h, docs/rules.md).
#include "game/table_rules.h"

#include <algorithm>

namespace br::game {

// -------------------------------------------------------------------------------------------- data
namespace {
struct Load { int8_t lives, blanks; };
const Load kLoads2[] = {{1, 2}, {2, 1}, {2, 2}, {3, 2}, {1, 1}, {2, 3}, {3, 3}, {3, 1}, {4, 2}};
const Load kLoads3[] = {{2, 3}, {3, 2}, {3, 3}, {4, 3}, {2, 2}, {3, 4}, {4, 4}, {4, 2}, {3, 1}, {1, 1}};
const Load kLoads4[] = {{3, 4}, {3, 2}, {3, 3}, {4, 3}, {2, 2}, {3, 4}, {4, 4}, {4, 2}, {3, 1}, {2, 1}};
struct ByPlayers { int hpLo, hpHi, itemsLo, itemsHi; const Load* loads; int count; };
const ByPlayers kByPlayers[] = {
    {3, 4, 2, 4, kLoads2, (int)std::size(kLoads2)},
    {4, 5, 3, 5, kLoads3, (int)std::size(kLoads3)},
    {3, 5, 3, 4, kLoads4, (int)std::size(kLoads4)},
};
const ByPlayers& byPlayers(int n) { return kByPlayers[std::clamp(n, 2, kSeats) - 2]; }
const int kCash[kTableRounds] = {70000, 75000, 80000};
constexpr int kOnTable = kSeats * kGridSlots;
} // namespace

TableSettings::TableSettings() {
    for (Round& r : round) {
        r.items[(int)Item::Handsaw] = {true, 2, kOnTable};
        r.items[(int)Item::Magnifier] = {true, 2, kOnTable};
        r.items[(int)Item::Jammer] = {true, 1, 1};
        r.items[(int)Item::Cigarettes] = {true, 1, kOnTable};
        r.items[(int)Item::Beer] = {true, 8, kOnTable};
        r.items[(int)Item::Phone] = {true, 8, kOnTable};
        r.items[(int)Item::Adrenaline] = {true, 4, kOnTable};
        r.items[(int)Item::Inverter] = {true, 4, kOnTable};
        r.items[(int)Item::Remote] = {true, 1, 2};
    }
}

void TableSettings::sanitize() {
    rounds = std::clamp(rounds, 1, kTableRounds);
    for (Round& r : round) {
        r.health = r.health < 1 ? -1 : std::min(r.health, kMaxTableHealth);
        for (int i = 0; i < kTableItemCount; i++) {
            ItemLimit& l = r.items[i];
            const Item it = (Item)i;
            if (it == Item::None || it == Item::Handcuffs || it == Item::Medicine) l = {};   // not multiplayer items
            l.perPlayer = std::clamp(l.perPlayer, 0, kGridSlots);
            l.onTable = std::clamp(l.onTable, 0, kOnTable);
        }
        for (Load& l : r.loads) {
            if (l.lives < 0 || l.blanks < 0) l.lives = l.blanks = -1;
            else {
                l.lives = std::min(l.lives, kMaxShells);
                l.blanks = std::min(l.blanks, kMaxShells - l.lives);
                if (l.lives == 0) l.lives = l.blanks = -1;   // a load needs a live shell, or a round might never end
            }
            l.items = l.items < 0 ? -1 : std::min(l.items, kGridSlots);
        }
    }
}

TableEvent viewFor(const TableEvent& e, int seat) {
    TableEvent v = e;
    if ((e.type == TEv::ShellSeen || e.type == TEv::PhoneMessage) && e.seat != seat) {
        v.shell = Shell::Blank;
        v.a = 0;
        v.hidden = true;
    }
    return v;
}

// ----------------------------------------------------------------------------------------- queries
int TableRules::players() const {
    int n = 0;
    for (const Seat& s : seat_) n += s.present;
    return n;
}

int TableRules::playersAlive() const {
    int n = 0;
    for (int s = 0; s < kSeats; s++) n += alive(s);
    return n;
}

int TableRules::nextSeat(int from) const {
    for (int i = 1; i <= kSeats; i++) {
        const int s = (from + (cw_ ? i : -i)) & 3;
        if (alive(s)) return s;
    }
    return from;
}

TableResults TableRules::results() const {
    // Ties go to the later seat, as in the original; nobody gets a title for zero.
    auto most = [&](int TableStats::*f) {
        int best = 0, who = -1;
        for (int s = 0; s < kSeats; s++)
            if (seat_[s].present && seat_[s].stats.*f > 0 && seat_[s].stats.*f >= best) best = seat_[s].stats.*f, who = s;
        return who;
    };
    int fewest = -1;   // "most resourceful": who used the fewest items, zero included
    for (int s = 0; s < kSeats; s++)
        if (seat_[s].present && (fewest < 0 || seat_[s].stats.itemsUsed <= seat_[fewest].stats.itemsUsed)) fewest = s;
    return {most(&TableStats::damage), most(&TableStats::hits), most(&TableStats::cigarettes),
            most(&TableStats::selfShots), fewest, most(&TableStats::cash)};
}

// ----------------------------------------------------------------------------------- match and round
bool TableRules::newMatch(const TableSettings& settings, unsigned seats, uint32_t seed) {
    int n = 0;
    for (int s = 0; s < kSeats; s++) n += seats >> s & 1;
    if (n < 2 || seats >> kSeats) return false;
    set_ = settings;
    set_.sanitize();
    rng.reseed(seed);
    events_.clear();
    batch_.clear();
    batchFor_ = 0;
    order_ = 0;
    firstDead_ = winner_ = -1;
    for (int s = 0; s < kSeats; s++) {
        seat_[s] = Seat{};
        seat_[s].present = seats >> s & 1;
    }
    round_ = 0;
    startRound();
    return true;
}

bool TableRules::nextRound() {
    if (phase_ != TPhase::RoundOver) return false;
    round_++;
    startRound();
    return true;
}

void TableRules::clearItems() {
    for (Seat& s : seat_) {
        s.inv.clear();
        s.held = Item::None;
        std::fill(std::begin(s.count), std::end(s.count), 0);
    }
    std::fill(std::begin(total_), std::end(total_), 0);
}

void TableRules::startRound() {
    const ByPlayers& t = byPlayers(players());
    maxHp_ = settings().health > 0 ? settings().health : rng.range(t.hpLo, t.hpHi);
    // The last round's first to die starts; otherwise anyone.
    if (present(firstDead_)) turn_ = firstDead_;
    else {
        int who[kSeats], n = 0;
        for (int s = 0; s < kSeats; s++) if (present(s)) who[n++] = s;
        turn_ = who[rng.range(0, n - 1)];
    }
    watchDeath_ = true;
    winner_ = -1;
    cw_ = true;
    sawed_ = false;
    load_ = 0;
    shells_.clear();
    clearItems();
    for (Seat& s : seat_) {
        s.jammed = s.jamServed = s.grabbing = false;
        s.hp = s.present ? maxHp_ : 0;
    }
    emit(TEv::RoundStarted, -1, -1, Item::None, Shell::Blank, round_, maxHp_);
    startLoad();
}

bool TableRules::nextLoad() {
    if (phase_ != TPhase::LoadOver) return false;
    load_ = (load_ + 1) % kLoadsPerRound;
    startLoad();
    return true;
}

// ------------------------------------------------------------------------------------- taking items
void TableRules::startLoad() {
    phase_ = TPhase::Grab;
    const ByPlayers& t = byPlayers(players());
    const int fixed = settings().loads[load_].items;
    toGrab_ = fixed >= 0 ? fixed : rng.range(t.itemsLo, t.itemsHi);
    for (int s = 0; s < kSeats; s++) {
        Seat& p = seat_[s];
        p.grabbed = 0;
        p.grabbing = toGrab_ > 0 && alive(s) && p.inv.firstFree() >= 0 && drawable(s, nullptr) > 0;
        if (p.grabbing) emit(TEv::GrabStarted, s, -1, Item::None, Shell::Blank, std::min(toGrab_, kGridSlots - p.inv.count()));
    }
    settleGrab();
}

int TableRules::drawable(int s, Item* out) const {
    int n = 0;
    for (int i = 1; i < kTableItemCount; i++) {
        const ItemLimit& l = settings().items[i];
        if (!l.on || ((Item)i == Item::Remote && players() == 2)) continue;   // the remote does nothing between two
        if (seat_[s].count[i] >= l.perPlayer || total_[i] >= l.onTable) continue;
        if (out) out[n] = (Item)i;
        n++;
    }
    return n;
}

// The item in the hand goes back in the box.
bool TableRules::unhand(int s) {
    Seat& p = seat_[s];
    if (p.held == Item::None) return false;
    p.count[(int)p.held]--;
    total_[(int)p.held]--;
    p.held = Item::None;
    return true;
}

void TableRules::endGrab(int s) {
    seat_[s].grabbing = false;
    emit(TEv::GrabEnded, s);
}

// Ends the taking for those with nothing left to draw, and loads the shotgun after the last one.
void TableRules::settleGrab() {
    bool any = false;
    for (int s = 0; s < kSeats; s++) {
        if (!seat_[s].grabbing) continue;
        if (seat_[s].held == Item::None && drawable(s, nullptr) == 0) endGrab(s);
        else any = true;
    }
    if (!any) loadShells();
}

bool TableRules::grab(int s) {
    if (!valid(s) || !taking(s) || seat_[s].held != Item::None) return false;
    Item pool[kTableItemCount];
    const int n = drawable(s, pool);
    if (!n) return false;
    const Item it = pool[rng.range(0, n - 1)];
    seat_[s].held = it;
    seat_[s].grabbed++;
    seat_[s].count[(int)it]++;
    total_[(int)it]++;
    emit(TEv::ItemGrabbed, s, -1, it);
    settleGrab();   // it may have been the last one another player could draw
    return true;
}

bool TableRules::place(int s, int slot) {
    if (!valid(s) || !taking(s) || seat_[s].held == Item::None || slot < 0 || slot >= kGridSlots) return false;
    Seat& p = seat_[s];
    if (p.inv.slots[slot].item != Item::None) return false;
    p.inv.slots[slot] = {p.held, ++order_};
    emit(TEv::ItemPlaced, s, -1, p.held, Shell::Blank, slot);
    p.held = Item::None;
    if (p.grabbed >= toGrab_ || p.inv.firstFree() < 0) endGrab(s);
    settleGrab();
    return true;
}

void TableRules::loadShells() {
    const TableSettings::Load& fixed = settings().loads[load_];
    int lives = fixed.lives, blanks = fixed.blanks;
    if (lives < 0) {
        const int n = players();
        const ByPlayers& t = byPlayers(n);
        if (batch_.empty() || batchFor_ != n) {   // drawn without repeats until the list runs out
            batch_.clear();
            for (int i = 0; i < t.count; i++) batch_.push_back(i);
            batchFor_ = n;
        }
        const int k = rng.range(0, (int)batch_.size() - 1);
        lives = t.loads[batch_[k]].lives;
        blanks = t.loads[batch_[k]].blanks;
        batch_.erase(batch_.begin() + k);
    }
    shells_.assign(lives, Shell::Live);
    shells_.insert(shells_.end(), blanks, Shell::Blank);
    rng.shuffle(shells_);
    emit(TEv::ShellsLoaded, -1, -1, Item::None, Shell::Blank, lives, blanks);
    startTurn(turn_);
}

// -------------------------------------------------------------------------------------------- turns
void TableRules::startTurn(int s) {
    if (!alive(s)) s = nextSeat(s);
    // A jammed player misses one turn, and stays jammed (so can't be jammed again) until the turn after it.
    while (seat_[s].jammed && !seat_[s].jamServed) {
        seat_[s].jamServed = true;
        emit(TEv::JamSkip, s);
        s = nextSeat(s);
    }
    if (seat_[s].jammed) {
        seat_[s].jammed = false;
        emit(TEv::JamEnded, s);
    }
    turn_ = s;
    phase_ = TPhase::Turn;
    emit(TEv::TurnStarted, s);
}

void TableRules::passOrReload(int s) {
    if (!shells_.empty()) { startTurn(s); return; }
    turn_ = s;
    phase_ = TPhase::LoadOver;
    emit(TEv::LoadEmpty);
}

bool TableRules::usable(int s, Item it) const {
    switch (it) {
    case Item::None: return false;
    case Item::Handsaw: return !sawed_;
    case Item::Jammer: return canJamAny(s);
    case Item::Adrenaline: return canStealAny(s);
    default: return true;
    }
}

bool TableRules::canUse(int s, int slot) const {
    return valid(s) && acting(s, TPhase::Turn) && slot >= 0 && slot < kGridSlots && usable(s, seat_[s].inv.slots[slot].item);
}

bool TableRules::use(int s, int slot) {
    if (!canUse(s, slot)) return false;
    const Item it = seat_[s].inv.slots[slot].item;
    removeItem(s, slot);
    emit(TEv::ItemUsed, s, s, it, Shell::Blank, slot);
    apply(s, it);
    return true;
}

// The items of the dead, and of players who left, can still be stolen.
bool TableRules::canStealAny(int s) const {
    for (int v = 0; v < kSeats; v++) {
        if (v == s) continue;
        for (const Slot& k : seat_[v].inv.slots)
            if (k.item != Item::Adrenaline && usable(s, k.item)) return true;
    }
    return false;
}

bool TableRules::canSteal(int s, int victim, int slot) const {
    if (!valid(s) || !acting(s, TPhase::Steal) || !valid(victim) || victim == s || slot < 0 || slot >= kGridSlots) return false;
    const Item it = seat_[victim].inv.slots[slot].item;
    return it != Item::Adrenaline && usable(s, it);
}

bool TableRules::steal(int s, int victim, int slot) {
    if (!canSteal(s, victim, slot)) return false;
    const Item it = seat_[victim].inv.slots[slot].item;
    removeItem(victim, slot);
    phase_ = TPhase::Turn;
    emit(TEv::ItemUsed, s, victim, it, Shell::Blank, slot);
    apply(s, it);
    return true;
}

void TableRules::removeItem(int s, int slot) {
    Item& it = seat_[s].inv.slots[slot].item;
    seat_[s].count[(int)it]--;
    total_[(int)it]--;
    seat_[s].inv.slots[slot] = Slot{};
}

void TableRules::apply(int s, Item it) {
    Seat& p = seat_[s];
    p.stats.itemsUsed++;
    switch (it) {
    case Item::Handsaw:
        sawed_ = true;
        emit(TEv::Sawed, s);
        break;
    case Item::Magnifier:
        emit(TEv::ShellSeen, s, -1, Item::None, shells_[0]);
        break;
    case Item::Cigarettes: {
        p.stats.cigarettes++;
        const int gain = p.hp < maxHp_ ? 1 : 0;
        p.hp += gain;
        emit(TEv::Healed, s, -1, Item::None, Shell::Blank, gain);
        break;
    }
    case Item::Beer: {
        const Shell sh = shells_[0];
        shells_.erase(shells_.begin());
        emit(TEv::ShellEjected, s, -1, Item::None, sh);
        if (shells_.empty()) passOrReload(nextSeat(s));   // drinking out the last shell gives the turn away
        break;
    }
    case Item::Phone: {
        // The original never tells the second shell: only the third on, and with two or fewer, nothing.
        const int len = (int)shells_.size();
        if (len <= 2) emit(TEv::PhoneMessage, s, -1, Item::None, Shell::Blank, -1);
        else {
            const int i = std::min(rng.range(2, len - 1), 6);   // no line for the eighth shell: it tells the seventh
            emit(TEv::PhoneMessage, s, -1, Item::None, shells_[i], i);
        }
        break;
    }
    case Item::Inverter:
        shells_[0] = shells_[0] == Shell::Live ? Shell::Blank : Shell::Live;
        emit(TEv::ShellInverted, s);
        break;
    case Item::Remote:
        cw_ = !cw_;
        emit(TEv::OrderFlipped, s, -1, Item::None, Shell::Blank, cw_ ? 1 : 0);
        break;
    case Item::Adrenaline:
        phase_ = TPhase::Steal;
        emit(TEv::StealStarted, s);
        break;
    case Item::Jammer:
        phase_ = TPhase::Jam;
        emit(TEv::JamStarted, s);
        break;
    default: break;
    }
}

bool TableRules::canJamAny(int s) const {
    for (int t = 0; t < kSeats; t++)
        if (t != s && alive(t) && !seat_[t].jammed) return true;
    return false;
}

bool TableRules::canJam(int s, int target) const {
    return valid(s) && acting(s, TPhase::Jam) && target != s && alive(target) && !seat_[target].jammed;
}

bool TableRules::jam(int s, int target) {
    if (!canJam(s, target)) return false;
    seat_[target].jammed = true;
    seat_[target].jamServed = false;
    phase_ = TPhase::Turn;
    emit(TEv::Jammed, s, target);
    return true;
}

// ----------------------------------------------------------------------------------------- shooting
bool TableRules::takeShotgun(int s) {
    if (!valid(s) || !acting(s, TPhase::Turn)) return false;
    phase_ = TPhase::Aim;
    emit(TEv::ShotgunTaken, s);
    return true;
}

bool TableRules::canShoot(int s, int target) const { return valid(s) && acting(s, TPhase::Aim) && alive(target); }

bool TableRules::shoot(int s, int target) {
    if (!canShoot(s, target)) return false;
    const Shell sh = shells_[0];
    shells_.erase(shells_.begin());
    const int damage = sawed_ ? 2 : 1;
    Seat& t = seat_[target];
    const int before = t.hp;
    if (sh == Shell::Live) {
        t.hp = std::max(0, t.hp - damage);
        t.stats.hits++;                          // the original's "deaths": every live hit knocks a player out
        seat_[s].stats.damage += damage;         // counted in full, even past zero
        if (target == s) seat_[s].stats.selfShots++;
    }
    emit(TEv::Shot, s, target, Item::None, sh, before - t.hp);
    if (sawed_) {
        sawed_ = false;
        emit(TEv::BarrelRegrown);
    }
    if (before > 0 && t.hp == 0) {
        emit(TEv::Died, target);
        if (watchDeath_) { firstDead_ = target; watchDeath_ = false; }
    }
    if (playersAlive() == 1) {
        winRound(nextSeat(target));
        return true;
    }
    passOrReload(target == s && sh == Shell::Blank ? s : nextSeat(s));
    return true;
}

void TableRules::winRound(int s) {
    winner_ = s;
    seat_[s].stats.cash += kCash[round_];
    phase_ = TPhase::RoundOver;
    emit(TEv::RoundWon, s, -1, Item::None, Shell::Blank, kCash[round_]);
    if (round_ + 1 >= set_.rounds) endMatch(true);
}

void TableRules::endMatch(bool played) {
    phase_ = TPhase::MatchOver;
    emit(TEv::MatchEnded, -1, -1, Item::None, Shell::Blank, played ? 1 : 0);
}

// ------------------------------------------------------------------------------- time and leaving
bool TableRules::timeOut(int s) {
    if (!valid(s)) return false;
    if (taking(s)) {
        const Item it = seat_[s].held;
        if (unhand(s)) emit(TEv::ItemReturned, s, -1, it);
        endGrab(s);
        settleGrab();
        return true;
    }
    if (acting(s, TPhase::Steal) || acting(s, TPhase::Jam)) {   // the item is lost, the turn goes on
        phase_ = TPhase::Turn;
        emit(TEv::ChoiceLost, s);
        return true;
    }
    if (acting(s, TPhase::Turn) || acting(s, TPhase::Aim)) {
        if (phase_ == TPhase::Aim) emit(TEv::ShotgunDropped, s);
        emit(TEv::TurnTimedOut, s);
        startTurn(nextSeat(s));
        return true;
    }
    return false;
}

bool TableRules::leave(int s) {
    if (!present(s) || phase_ == TPhase::Idle || phase_ == TPhase::MatchOver) return false;
    Seat& p = seat_[s];
    const bool wasTaking = taking(s);
    p.present = p.grabbing = false;
    p.hp = 0;
    unhand(s);
    emit(TEv::PlayerLeft, s);
    if (phase_ == TPhase::Grab && playersAlive() < 2) {   // it all ends here, whatever the last one was holding
        for (int o = 0; o < kSeats; o++) {
            unhand(o);
            seat_[o].grabbing = false;
        }
    }
    if (players() < 2) { endMatch(false); return true; }
    if (phase_ == TPhase::RoundOver) return true;
    if (playersAlive() == 1) { winRound(nextSeat(s)); return true; }

    const bool theirTurn = turn_ == s;
    if (theirTurn) turn_ = nextSeat(s);
    switch (phase_) {
    case TPhase::Grab:
        if (wasTaking) settleGrab();
        break;
    case TPhase::Turn: case TPhase::Steal: case TPhase::Jam: case TPhase::Aim:
        if (theirTurn) startTurn(turn_);
        else if (phase_ == TPhase::Jam && !canJamAny(turn_)) timeOut(turn_);   // nobody left to jam
        break;
    default: break;
    }
    return true;
}

// -------------------------------------------------------------------------------------------- tests
void TableRules::devGive(int s, Item it) {
    const int slot = seat_[s].inv.firstFree();
    if (slot < 0) return;
    seat_[s].inv.slots[slot] = {it, ++order_};
    seat_[s].count[(int)it]++;
    total_[(int)it]++;
}

void TableRules::devTurn(int s) {
    clearItems();
    for (Seat& p : seat_) p.grabbing = p.jammed = p.jamServed = false;
    if (shells_.empty()) shells_ = {Shell::Blank};
    startTurn(s);
}

} // namespace br::game
