// Buckshot Roulette 3DS - local wireless (the consoles' own local play, libctru's uds): carries net::Host's and
// net::Client's packets between consoles nearby.
//
// A link's number is the console's number in the wireless network: the host is 1, the others 2 and up, so it never
// meets kLocalLink. Packets may be lost; net::Channel deals with that.
#pragma once
#include <3ds.h>

#include <functional>
#include <string>
#include <vector>

#include "net/link.h"

namespace br::net {

// What a host tells everyone around, before they join.
struct Beacon {
    enum Kind : uint8_t { Game = 0, Test = 1 };
    uint8_t version = 0;       // net::kVersion
    Kind kind = Game;
    uint8_t players = 0, limit = 4;
    bool playing = false;
    std::string name;
    bool operator==(const Beacon&) const = default;
};

class Wireless {
public:
    struct Found { udsNetworkStruct net; Beacon beacon; };

    Result init();
    void exit();
    bool ready() const { return ready_; }

    Result open(const Beacon& b);          // become a host
    void announce(const Beacon& b);        // when it changed
    std::vector<Found> scan(Result* why = nullptr);   // hosts nearby; blocks for a moment
    Result join(const Found& f);           // blocks for a moment
    void close();                          // leave, or stop hosting

    bool linked();                         // hosting, or still connected to the host
    void send(int link, const uint8_t* data, size_t size);
    // Hands out what arrived, then the consoles that have gone since.
    void poll(const std::function<void(int link, const uint8_t*, size_t)>& packet, const std::function<void(int link)>& gone);

    struct Stats { uint32_t sent = 0, sendFailed = 0, received = 0, bytesOut = 0, bytesIn = 0; float slowestSendMs = 0; Result lastError = 0; };
    Stats stats;

private:
    enum class Role : uint8_t { None, Host, Guest };
    bool ready_ = false;
    Role role_ = Role::None;
    udsBindContext bind_ = {};
    Beacon beacon_;
    u16 nodes_ = 0;                        // the consoles present, one bit each
    std::vector<uint8_t> buf_;
};

} // namespace br::net
