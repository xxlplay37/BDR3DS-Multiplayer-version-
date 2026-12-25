// Buckshot Roulette 3DS - game rules.
//
// A deterministic model of a match: batches, rounds, shells, items, health, handcuffs and the dealer's
// decisions. No graphics, sound or timing: the game flow layer (src/game/flow) asks this for what
// happens next and animates it. Every random choice goes through Rules::rng, so a seed reproduces a game
// (host tests, dev menu replays).
//
// Behaviour follows the original game's rules, including its quirks; each quirk is noted where it lives
// and listed in docs/rules.md.
#pragma once
#include <cstdint>
#include <vector>

namespace br::game {

// ------------------------------------------------------------------------------------------ basics
enum class Item : uint8_t {
    None = 0, Handsaw, Magnifier, Beer, Cigarettes, Handcuffs, Medicine, Phone, Adrenaline, Inverter, Count,
    // multiplayer only (table_rules.h); the single-player tables stop at Count
    Jammer = Count, Remote, TableCount
};
constexpr int kItemCount = (int)Item::Count;
constexpr int kTableItemCount = (int)Item::TableCount;
const char* itemName(Item it);

enum class Shell : uint8_t { Blank = 0, Live = 1 };
enum class Side : uint8_t { Player = 0, Dealer = 1 };
inline Side other(Side s) { return s == Side::Player ? Side::Dealer : Side::Player; }

enum class Mode : uint8_t { Main = 0, DoubleOrNothing = 1 };

constexpr int kGridSlots = 8;   // item grid per side
constexpr int kBatchRounds = 5;
constexpr int kMainBatches = 3;

// Small, fast, seedable generator (xoshiro128**). Godot's RNG differs; only the distribution matters.
struct Rng {
    uint32_t s[4];
    explicit Rng(uint32_t seed = 0x12345678u) { reseed(seed); }
    void reseed(uint32_t seed);
    uint32_t next();
    int range(int lo, int hi);           // inclusive, like randi_range
    float unit();                        // [0, 1)
    template <class T> void shuffle(std::vector<T>& v) {
        for (int i = (int)v.size() - 1; i > 0; i--) {
            int j = range(0, i);
            T t = v[i]; v[i] = v[j]; v[j] = t;
        }
    }
};

struct RoundDef {
    int startingHealth = 0;      // only the first round of a batch sets health (0 = keep)
    int blanks = 0, lives = 0;
    bool usingItems = false;
    int itemsToGrab = 0;
    bool shuffle = false;        // shuffle when building the sequence
    bool randomInsert = true;    // shuffle again when loading the chamber
    bool bootCounter = false;    // health counter boots (sets health)
};

struct BatchDef { RoundDef rounds[kBatchRounds]; };
extern const BatchDef kBatches[kMainBatches];

// How many of each item the item box can hold for one side ("amount_main" / "amount_don").
int itemPoolMax(Mode mode, Item it);

constexpr float kMedicineHeal = 0.5f;   // expired medicine: chance of +2 rather than -1 (v2.2.0; 0.4 before)

// --------------------------------------------------------------------------------------- events
// Everything that happened, in order, for the flow layer to present. Drained by takeEvents().
enum class Ev : uint8_t {
    BatchStarted,     // a = batch index
    RoundStarted,     // a = round index
    HealthSet,        // side, a = health (counter boot)
    ItemGrabbed,      // side, item, a = slot (player: grabbed into hand before placing)
    NoSpace,          // player grabbed an item but the grid is full; it goes back
    ShellsLoaded,     // a = lives, b = blanks (sequence is hidden)
    TurnStarted,      // side
    CuffSkip,         // side stays cuffed and loses this turn
    CuffBreak,        // side breaks out of handcuffs
    ItemUsed,         // side, item, a = slot, b = 1 if stolen from the other side
    StealStarted,     // player used adrenaline: choose a dealer item
    StealCancelled,   // steal timed out / cancelled
    ShellRevealed,    // side (who learns it), a = index (0 = chamber), shell
    ShellEjected,     // side (who racked it), shell; beer
    ShellInverted,    // side; chamber polarity flipped (the user learns nothing)
    PhoneMessage,     // side, a = index (1..), shell; a = -1 "how unfortunate"
    Healed,           // side, a = amount actually gained
    Hurt,             // side, a = amount lost
    MedicineRoll,     // side, a = 1 heal, 0 lose
    Sawed,            // side; barrel sawn off (damage 2)
    BarrelRegrown,
    Cuffed,           // side cuffed (the target)
    Shot,             // side = shooter, a = 0 self / 1 other, shell, b = damage dealt
    WireCut,          // side; final batch: defibrillator wire cut, health locked to 1
    Died,             // side (dealer: revives in normal batches)
    BatchWon,         // a = batch index that was won
    PlayerDead,       // player out of health: a = 1 true death (wire cut), 0 normal death
    GameWon,          // all batches beaten (main mode) -> ending
    EndlessBatchesWon // double-or-nothing: three batches cleared, offer double or leave
};

struct Event {
    Ev type;
    Side side = Side::Player;
    Item item = Item::None;
    Shell shell = Shell::Blank;
    int a = 0, b = 0;
};

// ------------------------------------------------------------------------------------- inventory
struct Slot {
    Item item = Item::None;
    uint32_t order = 0;          // acquisition order: the dealer scans items in this order
};

struct Inventory {
    Slot slots[kGridSlots];
    int count() const;
    int countOf(Item it) const;
    int firstFree() const;
    void clear();
};

// ---------------------------------------------------------------------------------------- phases
enum class Phase : uint8_t {
    Idle,            // nothing started
    PlayerGrab,      // player is taking items from the box: grabItem()/placeItem()
    PlayerTurn,      // player may use items or shoot
    PlayerSteal,     // adrenaline: pick a dealer item (or cancel)
    DealerTurn,      // call dealerStep() until the phase changes
    RoundOver,       // shells are out: call startRound() for the next load
    BatchOver,       // dealer beaten: call nextBatch()
    PlayerDead,      // player out of health
    GameOver         // main mode won
};

enum class Target : uint8_t { Self = 0, Opponent = 1 };

struct DealerAction {
    enum Kind : uint8_t { UseItem, Shoot, None } kind = None;
    Item item = Item::None;
    bool stolen = false;        // took the item from the player's side with adrenaline
    int slot = -1;              // grid slot it came from (on the side it was on)
    Target target = Target::Self;
};

// ------------------------------------------------------------------------------------------ rules
class Rules {
public:
    Rng rng;

    // --- setup
    void newGame(Mode mode, uint32_t seed);       // batch 0 (main) or endless batches
    void startBatch(int index);                   // also used to retry a batch after a normal death
    void startRound();                            // load the next shells (and grab items if the round uses them)
    void nextBatch();
    void restartBatches() { startBatch(0); }   // double or nothing: YES, the three batches again                             // after BatchOver

    // --- item grabbing (player); the dealer grabs automatically in startRound()
    int itemsLeftToGrab() const { return grabLeft_; }
    Item grabItem();                              // random item into the hand; Item::None if grid full (ends grabbing)
    bool placeItem(int slot);                     // put the held item in a free slot
    void endGrabbing();                           // load shells and start the player's turn

    // --- player turn
    bool canUse(int slot) const;
    bool useItem(int slot);                       // false if not allowed
    bool canSteal(int dealerSlot) const;
    bool stealItem(int dealerSlot);               // during PlayerSteal: use the dealer's item
    void cancelSteal();                           // steal timer ran out
    bool shoot(Target t);

    // --- dealer turn: one decision per call (item use or shot)
    DealerAction dealerStep();

    // --- queries
    Phase phase() const { return phase_; }
    Mode mode() const { return mode_; }
    bool endless() const { return mode_ == Mode::DoubleOrNothing; }
    int batch() const { return batch_; }
    int round() const { return round_; }
    const RoundDef& roundDef() const { return rounds_[round_]; }
    int health(Side s) const { return hp_[(int)s]; }
    int maxHealth() const { return rounds_[0].startingHealth; }
    bool wireCut(Side s) const { return wireCut_[(int)s]; }
    bool cuffed(Side s) const { return cuffed_[(int)s]; }
    bool sawed() const { return sawed_; }
    int damage() const { return sawed_ ? 2 : 1; }
    const std::vector<Shell>& shells() const { return shells_; }
    int livesLeft() const;
    int blanksLeft() const;
    const Inventory& inventory(Side s) const { return inv_[(int)s]; }
    Item heldItem() const { return held_; }
    int pool(Side s, Item it) const { return amount_[(int)s][(int)it]; }
    Side turn() const { return turn_; }

    std::vector<Event> takeEvents() { std::vector<Event> e; e.swap(events_); return e; }
    const std::vector<Event>& events() const { return events_; }

    // --- dev hooks (BR3DS_DEV): force state for testing
    void devSetShells(const std::vector<Shell>& s);
    void devSetHealth(Side s, int hp);
    void devCuff(Side s) { cuffed_[(int)s] = true; aboutToBreakFree_[(int)s] = false; }
    void devDealerKnows(int i) { if (i >= 0 && i < (int)dealerMemory_.size()) dealerMemory_[i] = true; }
    void devGiveItem(Side s, Item it);
    void devSetPhase(Phase p) { phase_ = p; }
    void devLastRound() { round_ = kBatchRounds - 1; }

private:
    void emit(Ev t, Side s = Side::Player, Item it = Item::None, Shell sh = Shell::Blank, int a = 0, int b = 0) {
        events_.push_back({t, s, it, sh, a, b});
    }
    void generateEndlessBatch();
    void clearItems();
    void loadShells();
    void grabDealerItems();
    int drawableItems(Side s, Item* out) const;
    void beginPlayerTurn();
    void beginDealerTurn();
    void dealerCuffCheck();
    void endTurn(bool playerNext);
    void ejectChamber();
    void changeHealth(Side s, int delta);
    void checkWire();
    bool finalBatch() const { return !endless() && batch_ == 2; }
    void outOfHealth(Side s);
    void sawOff(Side s);
    void applyItem(Side user, Item it);
    void removeItem(Side s, int slot);
    void dealerResetMemory();
    void dealerShoot(Target t);

    Mode mode_ = Mode::Main;
    Phase phase_ = Phase::Idle;
  public:
    int forceMed_ = -1;   // dev: the next pill roll (1 heal, 0 lose), then random again
  private:
    int batch_ = 0, round_ = 0;
    RoundDef rounds_[kBatchRounds];
    int hp_[2] = {0, 0};
    bool wireCut_[2] = {false, false};
    bool cuffed_[2] = {false, false};
    bool aboutToBreakFree_[2] = {false, false};
    bool sawed_ = false;
    std::vector<Shell> shells_;
    std::vector<bool> dealerMemory_;    // shells the dealer learnt with the phone (by position)
    Inventory inv_[2];
    int amount_[2][kItemCount] = {};    // items held per side, against itemPoolMax
    uint32_t orderCounter_ = 0;
    Item held_ = Item::None;
    int grabLeft_ = 0;
    Side turn_ = Side::Player;
    std::vector<Event> events_;

    // dealer memory within its turn
    bool dKnows_ = false;
    int dKnown_ = -1;                   // -1 unknown, else (int)Shell
    int dTarget_ = -1;                  // -1 undecided, else (int)Target
    bool dUsingHandsaw_ = false, dUsingMedicine_ = false, dLoopFinished_ = false;
    bool dAdrenalineSetup_ = false;
    std::vector<Item> dLastList_;       // last scanned item list (the stale "has cigarettes" check reads it)
};

} // namespace br::game
