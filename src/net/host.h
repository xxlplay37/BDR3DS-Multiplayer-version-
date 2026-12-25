// Buckshot Roulette 3DS - the referee: runs a multiplayer match on the host's console.
//
// It owns the only TableRules. Players' consoles send requests; it checks them, plays them and tells each player what
// they may see. The host's own player is a net::Client like the others, on the link kLocalLink, so there is one path
// to test. Nothing here knows how packets travel: give it what arrives, and send what it hands out.
//
//   lobby -> start() -> match -> results -> toLobby() -> ...
//
// Pace: every action waits until all connected consoles have shown what came before (Msg::Synced), with a limit, so a
// slow console neither falls behind nor holds up the table for good.
#pragma once
#include <functional>

#include "net/channel.h"
#include "net/protocol.h"

namespace br::net {

constexpr int kLocalLink = 0;              // the host's own player; no transport may use this number

class Host {
public:
    struct Config {
        std::function<void(int link, const uint8_t* data, size_t size)> send;
        std::function<uint32_t()> random;  // must be unpredictable (the system's): it makes the seats' tokens and the shells
    };

    explicit Host(Config c) : cfg_(std::move(c)) {}

    void packet(int link, const uint8_t* data, size_t size, uint32_t now);
    void linkLost(int link, uint32_t now); // the transport knows this console is gone
    void update(uint32_t now);             // every frame
    // Ends it for everyone. Keep passing packets and calling update for a second or so, so that all of them hear it.
    void close(uint32_t now);

    bool playing() const { return playing_; }
    bool paused() const { return paused_; }
    int players() const;
    int limit() const { return options_.limit; }
    bool knows(int link) const;            // a player's console is on this link
    const game::TableView& view() const { return view_; }
    const game::TableRules& rules() const { return rules_; }   // SECRET: tests and the dev menu only

    // Limits, in milliseconds. Turn timers are the original's; they only run when the options have them on.
    static constexpr uint32_t kTurnMs = 20000, kTakeMs = 30000, kAimMs = 21000, kJamMs = 12000, kStealMs = 8000;
    static constexpr uint32_t kShowMs = 20000, kShowRoundMs = 65000;   // for consoles to show what happened
    static constexpr uint32_t kArriveMs = 60000;     // for everybody's table to load
    static constexpr uint32_t kAwayPassMs = 3000;    // a disconnected player's turn
    static constexpr uint32_t kAwayMs = 60000;       // how long a seat is kept

private:
    struct Player {
        bool here = false, ready = false, slow = false, acting = false, arrived = false;
        int peer = -1;                     // -1 = away
        int seat = -1;
        uint64_t token = 0;
        std::string name;
        uint32_t synced = 0, awayAt = 0, resyncAt = 0;
        Act act;                           // waiting for the others to catch up
    };
    struct Peer {
        bool used = false;
        int link = 0, player = -1;
        Channel ch;
        uint32_t budget = 0, budgetAt = 0; // messages it may still send
    };
    struct Closed { int link = -1; uint32_t cookie = 0; Reason why = Reason::None; };

    void hello(int link, uint32_t cookie, Reader& r, uint32_t now);
    void message(int peer, const Bytes& m, uint32_t now);
    void reject(int link, uint32_t cookie, Reason why);
    void drop(int peer, Reason why, uint32_t now);
    void removePlayer(int p, uint32_t now);
    void tell(int p, Bytes m);
    void tellAll(const Bytes& m);
    void start(uint32_t now);
    void toLobby(uint32_t now);
    bool arriving(uint32_t now);
    void request(int p, const Act& a);
    bool perform(int seat, const Act& a);
    void play(uint32_t now);
    void pump(uint32_t now);
    void stir();
    bool caughtUp(uint32_t now);
    bool choosing(int seat) const;
    void sendClock();
    void sendResults(int p);
    int seatOwner(int seat) const;
    uint64_t token();

    Config cfg_;
    Peer peer_[kPlayers * 2];              // players, and consoles in the middle of coming back
    Player player_[kPlayers];
    Closed closed_[16];
    int closedNext_ = 0;
    Options options_;
    game::TableRules rules_;
    game::TableView view_;
    bool begun_ = false;                   // everybody has arrived, or had the time to
    bool leaving_ = false;                 // back to the lobby, once everybody has seen the end
    uint32_t startedAt_ = 0;
    bool playing_ = false, paused_ = false, shut_ = false, lobbyDirty_ = false;
    uint32_t stepNo_ = 0, stepAt_ = 0;     // the last event everybody has to see before play goes on, and when it was
    uint32_t clockAt_ = 0, clockMs_ = 0;   // when the choice now open began; its limit, 0 for none
    bool clockOn_ = false;
};

} // namespace br::net
