// Buckshot Roulette 3DS - what everybody at a multiplayer table can see.
//
// Built only from a snapshot and the events after it, never from the rules, so every console holds the same view and
// none holds a secret (the shells' order isn't here). The referee keeps one too: it is the snapshot it sends.
#pragma once
#include "game/table_rules.h"

namespace br::game {

struct TableView {
    struct Seat {
        bool present = false, jammed = false, taking = false;
        uint8_t hp = 0;
        Item held = Item::None;
        Item items[kGridSlots] = {};
    };
    uint32_t no = 0;             // events applied so far in this match
    uint16_t moment = 0;         // changes whenever the choices open to a player may have; a request names its moment
    TPhase phase = TPhase::Idle;
    int8_t turn = -1;            // -1 while it is nobody's
    int8_t winner = -1;          // of the round, once it is over
    uint8_t round = 0, maxHp = 0;
    uint8_t lives = 0, blanks = 0, shellsLeft = 0;   // as loaded; still in the shotgun
    bool clockwise = true, sawed = false;
    Seat seat[kSeats];

    bool alive(int s) const { return s >= 0 && s < kSeats && seat[s].present && seat[s].hp > 0; }
    // Plays one event. False if it can't follow from this view (then it must be replaced by a snapshot).
    bool apply(const TableEvent& e);
};

// Everyone takes items at once, so these don't make anybody else's request out of date.
bool keepsMoment(TEv t);

} // namespace br::game
