// Buckshot Roulette 3DS - the simple players a host can put on empty seats (game/table_session.h). A bot knows only
// what its net::Client was told, like any player.
#pragma once

#include "game/rules.h"
#include "game/table_view.h"
#include "net/client.h"

namespace br::game {

class TableBot {
public:
    const char* name = "";
    // Watches an event go by (its own copy, secrets of others removed).
    void see(const TableEvent& e, int me);
    // Chooses something for `me`. `c` can act.
    void choose(net::Client& c, Rng& dice);

private:
    int lives_ = 0, blanks_ = 0;           // still in the shotgun, as far as the bot can count
    int known_ = -1;                       // the shell in the chamber: 0 blank, 1 live, -1 unknown
    int ahead_[8] = {-1, -1, -1, -1, -1, -1, -1, -1};   // what a phone told about later ones
    void racked(Shell s);
};

} // namespace br::game
