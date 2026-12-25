// Buckshot Roulette 3DS - this console's place at a table, from the lobby through as many matches as are played: its
// player's net::Client, and on the host's console the referee (net::Host) and the bots. The others, if any, come
// through a net::Link. A bot is a client like any console's, so everything runs through the same code.
//
// Give it the time every frame, also while something loads: silence makes the others think this console is gone.
#pragma once
#include <array>
#include <deque>
#include <memory>
#include <string>

#include "game/table_bots.h"
#include "net/client.h"
#include "net/host.h"
#include "net/link.h"

namespace br::game {

class TableSession {
public:
    using Random = std::function<uint32_t()>;
    // A host's random must be unpredictable: it hides the shells' order. link may be null: nobody else can come then.
    static std::unique_ptr<TableSession> host(Random random, const std::string& name, int bots, std::unique_ptr<net::Link> link, uint32_t now);
    static std::unique_ptr<TableSession> join(Random random, const std::string& name, std::unique_ptr<net::Link> link);

    void update(uint32_t now);

    net::Client& me() { return *me_; }
    const net::Client& me() const { return *me_; }
    const net::Link* link() const { return link_.get(); }
    bool hosting() const { return host_ != nullptr; }
    const net::Host& referee() const { return *host_; }

    // Nothing more will come of it: why, for the screen; null while all is well.
    const char* over() const;
    bool away() const;                                   // guest: the connection is down, and may come back
    bool isBot(int player) const;                        // host only knows this

    // --- the host's
    bool addBot(uint32_t now);
    void kick(int player) { me_->kick(player); }
    void listed(bool on) { listed_ = on; }               // on the server's list, for anybody to join
    void options(const net::Options& o);                 // as soon as the lobby is there
    bool canStart() const;                               // two at least, and everybody is ready

    void hangUp(uint32_t now) { if (link_) link_->restart(now); }   // tests: a guest's connection breaks
    void leave(uint32_t now);                            // for good. Keep updating for half a second, so the others hear it
    std::array<std::string, kSeats> names() const;       // by seat
    float haste = 1.f;                                   // tests: bots think this much faster

private:
    explicit TableSession(Random r) : random_(std::move(r)), dice_(random_()) {}
    struct Bot {
        int link;
        std::unique_ptr<net::Client> c;
        TableBot mind;
        uint32_t thinkAt = 0;
        bool thinking = false, grabbing = false;
        uint32_t askedAt = 0;                            // to be ready, in the lobby
    };
    struct Packet { int link; bool toHost; net::Bytes data; };
    static constexpr int kBotLinks = -10;                // downwards: no other link has such a number
    void toGuest(int link, const uint8_t* d, size_t n);
    void deliver(uint32_t now);
    void think(Bot& b, uint32_t now);

    Random random_;
    Rng dice_;
    std::string name_;
    std::unique_ptr<net::Link> link_;
    std::unique_ptr<net::Host> host_;
    std::unique_ptr<net::Client> me_;
    std::deque<Bot> bot_;
    std::deque<Packet> air_;                             // between the players of this console and its referee
    int botsMade_ = 0;
    uint32_t now_ = 0, backAt_ = 0;
    bool wasOpen_ = false, isOpen_ = false, waits_ = false;
    net::Options options_;
    bool optionsDue_ = false, listed_ = false;
};

} // namespace br::game
