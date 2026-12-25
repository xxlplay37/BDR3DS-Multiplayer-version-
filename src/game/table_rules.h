// Buckshot Roulette 3DS - the rules of a multiplayer match: 2 to 4 players around the table.
//
// Runs on the host's console only (the referee); the others see its events. Like rules.h it has no graphics, sound,
// timing or network, and every random choice goes through TableRules::rng. Every action names the seat asking and
// returns false, changing nothing, when that seat may not do it now: requests can come from other consoles.
//
// Behaviour follows the original's v2.2.0 multiplayer; docs/rules.md lists it, with the few deliberate differences.
#pragma once
#include "game/rules.h"

namespace br::game {

constexpr int kSeats = 4;
constexpr int kTableRounds = 3;
constexpr int kLoadsPerRound = 4;   // a round's settings cover four loads, then start over
constexpr int kMaxShells = 10;   // the shell machine has ten places; only customized loads use more than eight
constexpr int kMaxTableHealth = 6;  // the most charges the match settings can show

// Where a seat is, seen from another: the seats go round the table in turn order.
enum class Dir : uint8_t { Self = 0, Left, Forward, Right };
inline Dir seatDir(int from, int to) { return (Dir)((to - from) & 3); }
inline int seatAt(int from, Dir d) { return (from + (int)d) & 3; }

// ---------------------------------------------------------------------------------------- settings
struct ItemLimit { bool on = false; int perPlayer = 0, onTable = 0; };

struct TableSettings {
    struct Load { int lives = -1, blanks = -1, items = -1; };   // -1 = random (lives and blanks go together)
    struct Round {
        int health = -1;                  // -1 = random
        ItemLimit items[kTableItemCount];
        Load loads[kLoadsPerRound];
    };
    int rounds = kTableRounds;
    bool skipIntro = false;               // the way from the street into the cellar
    Round round[kTableRounds];

    TableSettings();                      // the original's defaults
    void sanitize();                      // force every value into range (they can come from another console)
};

// ------------------------------------------------------------------------------------------ events
enum class TEv : uint8_t {
    RoundStarted,    // a = round, b = everyone's health
    GrabStarted,     // seat takes items; a = how many at most
    ItemGrabbed,     // seat, item: in the hand
    ItemPlaced,      // seat, item, a = slot
    ItemReturned,    // seat, item: back in the box (time ran out)
    GrabEnded,       // seat
    ShellsLoaded,    // a = lives, b = blanks (the order is secret)
    TurnStarted,     // seat
    JamSkip,         // seat is jammed and misses this turn
    JamEnded,        // seat's jam is over
    ItemUsed,        // seat, item, target = the seat it lay in front of, a = slot
    ShellSeen,       // SECRET shell. seat looked into the chamber
    PhoneMessage,    // SECRET a, shell. a = position (0 = chamber), -1 = "how unfortunate"
    ShellEjected,    // seat racked it, shell
    ShellInverted,   // seat
    Healed,          // seat, a = amount (0 at full health)
    Sawed,           // seat
    StealStarted,    // seat picks another player's item
    JamStarted,      // seat picks a target
    ChoiceLost,      // seat didn't choose in time: the adrenaline or jammer is wasted
    Jammed,          // target, by seat
    OrderFlipped,    // seat used the remote; a = 1 clockwise, 0 the other way
    ShotgunTaken,    // seat
    ShotgunDropped,  // seat (time ran out)
    Shot,            // seat, target, shell, a = damage taken
    BarrelRegrown,
    Died,            // seat, out for the round
    TurnTimedOut,    // seat
    LoadEmpty,       // the shotgun is empty: nextLoad()
    PlayerLeft,      // seat
    RoundWon,        // seat, a = cash
    MatchEnded       // a = 1 played to the end, 0 too few players left
};

struct TableEvent {
    TEv type;
    int8_t seat = -1, target = -1;
    Item item = Item::None;
    Shell shell = Shell::Blank;
    int a = 0, b = 0;
    bool hidden = false;                  // this copy had its secret removed
};

// The event as one seat may see it. Send nothing else to a player: a console must never hold what its player
// isn't meant to know.
TableEvent viewFor(const TableEvent& e, int seat);

// ------------------------------------------------------------------------------------------- state
enum class TPhase : uint8_t {
    Idle,
    Grab,        // everyone taking(): grab() / place()
    Turn,        // turn(): use() or takeShotgun()
    Steal,       // turn(): steal()
    Jam,         // turn(): jam()
    Aim,         // turn(): shoot()
    LoadOver,    // nextLoad()
    RoundOver,   // nextRound()
    MatchOver
};

struct TableStats { int damage = 0, hits = 0, cigarettes = 0, selfShots = 0, itemsUsed = 0, cash = 0; };

// The results screen: a seat for each title, -1 for nobody.
struct TableResults { int mostDamage, mostDeaths, chimney, leastCareful, mostResourceful, wealthiest; };

class TableRules {
public:
    Rng rng;

    // seats: bit n = seat n is taken; 2 to 4 of them. False if not.
    bool newMatch(const TableSettings& settings, unsigned seats, uint32_t seed);
    bool nextLoad();                      // from LoadOver, once everybody has seen the last shell
    bool nextRound();                     // from RoundOver

    // --- taking items, all players at once
    bool grab(int seat);                  // a random item into the hand
    bool place(int seat, int slot);

    // --- the player whose turn it is
    bool canUse(int seat, int slot) const;
    bool use(int seat, int slot);
    bool canSteal(int seat, int victim, int slot) const;
    bool steal(int seat, int victim, int slot);
    bool canJam(int seat, int target) const;
    bool jam(int seat, int target);
    bool takeShotgun(int seat);           // no way back: then shoot()
    bool canShoot(int seat, int target) const;
    bool shoot(int seat, int target);

    // --- from the session
    bool timeOut(int seat);               // the seat took too long over whatever it is doing
    bool leave(int seat);                 // for good; the seat's items stay on the table

    // --- queries
    TPhase phase() const { return phase_; }
    int round() const { return round_; }
    int turn() const { return turn_; }
    bool clockwise() const { return cw_; }
    bool sawed() const { return sawed_; }
    int maxHealth() const { return maxHp_; }
    bool present(int s) const { return valid(s) && seat_[s].present; }
    bool alive(int s) const { return present(s) && seat_[s].hp > 0; }
    int health(int s) const { return seat_[s].hp; }
    bool jammed(int s) const { return seat_[s].jammed; }
    bool taking(int s) const { return present(s) && phase_ == TPhase::Grab && seat_[s].grabbing; }
    Item held(int s) const { return seat_[s].held; }
    const Inventory& inventory(int s) const { return seat_[s].inv; }
    const TableStats& stats(int s) const { return seat_[s].stats; }
    int itemsOnTable(Item it) const { return total_[(int)it]; }
    int players() const;                  // still here, alive or not
    int playersAlive() const;
    int roundWinner() const { return winner_; }
    int nextSeat(int from) const;         // whose turn follows
    TableResults results() const;
    const std::vector<Shell>& shells() const { return shells_; }   // SECRET: the referee and tests only

    std::vector<TableEvent> takeEvents() { std::vector<TableEvent> e; e.swap(events_); return e; }

    // --- tests
    void devSetShells(const std::vector<Shell>& s) { shells_ = s; }
    void devSetHealth(int s, int hp) { seat_[s].hp = hp; }
    void devGive(int s, Item it);
    void devTurn(int s);                  // straight to this seat's turn, everybody's items cleared

private:
    struct Seat {
        bool present = false, jammed = false, jamServed = false, grabbing = false;
        int hp = 0, grabbed = 0;
        Item held = Item::None;
        Inventory inv;
        int count[kTableItemCount] = {};  // on their side or in their hand
        TableStats stats;
    };

    static bool valid(int s) { return s >= 0 && s < kSeats; }
    bool acting(int s, TPhase p) const { return phase_ == p && turn_ == s && alive(s); }
    void emit(TEv t, int seat = -1, int target = -1, Item it = Item::None, Shell sh = Shell::Blank, int a = 0, int b = 0) {
        events_.push_back({t, (int8_t)seat, (int8_t)target, it, sh, a, b});
    }
    const TableSettings::Round& settings() const { return set_.round[round_]; }
    int drawable(int s, Item* out) const;
    bool usable(int s, Item it) const;
    bool canStealAny(int s) const;
    bool canJamAny(int s) const;
    void clearItems();
    void startRound();
    void startLoad();
    bool unhand(int s);
    void endGrab(int s);
    void settleGrab();
    void loadShells();
    void startTurn(int s);
    void passOrReload(int s);
    void removeItem(int s, int slot);
    void apply(int s, Item it);
    void winRound(int s);
    void endMatch(bool played);

    TableSettings set_;
    Seat seat_[kSeats];
    int total_[kTableItemCount] = {};
    TPhase phase_ = TPhase::Idle;
    int round_ = 0, load_ = 0, toGrab_ = 0, maxHp_ = 0;
    int turn_ = -1, firstDead_ = -1, winner_ = -1;
    bool cw_ = true, sawed_ = false, watchDeath_ = false;
    std::vector<Shell> shells_;
    std::vector<int> batch_;              // this player count's loads not drawn yet
    int batchFor_ = 0;
    uint32_t order_ = 0;
    std::vector<TableEvent> events_;
};

} // namespace br::game
