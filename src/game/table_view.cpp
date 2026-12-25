// Buckshot Roulette 3DS - the shared view of a multiplayer table (see table_view.h).
#include "game/table_view.h"

#include <algorithm>

namespace br::game {

bool keepsMoment(TEv t) {
    return t == TEv::ItemGrabbed || t == TEv::ItemPlaced || t == TEv::ItemReturned || t == TEv::GrabEnded || t == TEv::PlayerLeft;
}

bool TableView::apply(const TableEvent& e) {
    // The event may come from a stranger's console: nothing in it is used as an index unchecked.
    auto ok = [](int s) { return s >= 0 && s < kSeats; };
    const bool noSeat = e.type == TEv::RoundStarted || e.type == TEv::ShellsLoaded || e.type == TEv::BarrelRegrown ||
                        e.type == TEv::LoadEmpty || e.type == TEv::MatchEnded;
    if (!noSeat && !ok(e.seat)) return false;
    Seat* s = noSeat ? nullptr : &seat[e.seat];
    auto dropHands = [this] { for (Seat& o : seat) o.held = Item::None, o.taking = false; };

    switch (e.type) {
    case TEv::RoundStarted:
        if (e.a < 0 || e.a >= kTableRounds || e.b < 1 || e.b > kMaxTableHealth) return false;
        round = (uint8_t)e.a;
        maxHp = (uint8_t)e.b;
        phase = TPhase::Grab;
        turn = winner = -1;
        lives = blanks = shellsLeft = 0;
        clockwise = true;
        sawed = false;
        for (Seat& o : seat) {
            const bool here = o.present;
            o = Seat{};
            o.present = here;
            o.hp = here ? maxHp : 0;
        }
        break;
    case TEv::GrabStarted: phase = TPhase::Grab; turn = -1; s->taking = true; break;
    case TEv::ItemGrabbed: s->held = e.item; break;
    case TEv::ItemPlaced:
        if (e.a < 0 || e.a >= kGridSlots || s->items[e.a] != Item::None) return false;
        s->items[e.a] = e.item;
        s->held = Item::None;
        break;
    case TEv::ItemReturned: s->held = Item::None; break;
    case TEv::GrabEnded: s->taking = false; break;
    case TEv::ShellsLoaded:
        if (e.a < 0 || e.b < 0 || e.a > kMaxShells || e.b > kMaxShells || e.a + e.b > kMaxShells) return false;
        lives = (uint8_t)e.a;
        blanks = (uint8_t)e.b;
        shellsLeft = (uint8_t)(e.a + e.b);
        break;
    case TEv::TurnStarted: phase = TPhase::Turn; turn = e.seat; break;
    case TEv::JamEnded: s->jammed = false; break;
    case TEv::ItemUsed:
        if (!ok(e.target) || e.a < 0 || e.a >= kGridSlots || seat[e.target].items[e.a] != e.item) return false;
        seat[e.target].items[e.a] = Item::None;
        phase = TPhase::Turn;
        break;
    case TEv::ShellEjected:
        if (!shellsLeft) return false;
        shellsLeft--;
        break;
    case TEv::Healed: s->hp = (uint8_t)std::clamp(s->hp + std::clamp(e.a, 0, 1), 0, (int)maxHp); break;
    case TEv::Sawed: sawed = true; break;
    case TEv::StealStarted: phase = TPhase::Steal; break;
    case TEv::JamStarted: phase = TPhase::Jam; break;
    case TEv::ChoiceLost: case TEv::ShotgunDropped: phase = TPhase::Turn; break;
    case TEv::Jammed:
        if (!ok(e.target)) return false;
        seat[e.target].jammed = true;
        phase = TPhase::Turn;
        break;
    case TEv::OrderFlipped: clockwise = e.a != 0; break;
    case TEv::ShotgunTaken: phase = TPhase::Aim; break;
    case TEv::Shot:
        if (!ok(e.target) || !shellsLeft || e.a < 0 || e.a > seat[e.target].hp) return false;
        shellsLeft--;
        seat[e.target].hp = (uint8_t)(seat[e.target].hp - e.a);
        break;
    case TEv::BarrelRegrown: sawed = false; break;
    case TEv::LoadEmpty: phase = TPhase::LoadOver; turn = -1; break;
    case TEv::PlayerLeft:
        s->present = s->taking = false;
        s->hp = 0;
        s->held = Item::None;
        break;
    case TEv::RoundWon: phase = TPhase::RoundOver; turn = -1; winner = e.seat; dropHands(); break;
    case TEv::MatchEnded: phase = TPhase::MatchOver; turn = -1; dropHands(); break;
    case TEv::JamSkip: case TEv::ShellSeen: case TEv::PhoneMessage: case TEv::ShellInverted: case TEv::Died:
    case TEv::TurnTimedOut: break;
    default: return false;
    }
    no++;
    if (!keepsMoment(e.type)) moment++;
    return true;
}

} // namespace br::game
