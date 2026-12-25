// Buckshot Roulette 3DS - what carries packets between a table's host and its guests: local wireless (uds_link.h), or
// the internet, directly or through a relay (tcp_link.h). Packets may get lost; net::Channel deals with that.
//
// To a guest, the host is link kHostLink. A host's guests have numbers of their own, from 2 up.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace br::net {

constexpr int kHostLink = 1;

class Link {
public:
    // Down: the connection broke, and it is trying to get it back. Failed: it gave up; trouble() says why.
    enum class State : uint8_t { Opening, Open, Down, Failed };
    struct Table { int players = 1, limit = 4; bool playing = false; std::string name; bool listed = false; };   // what a host lets others see before they join

    std::function<void(int link, const uint8_t*, size_t)> packet;   // set by whoever uses it
    std::function<void(int link)> gone;                             // host: that console went away
    std::function<bool(int link)> known;                            // host: does the referee have a player there?

    virtual ~Link() = default;
    virtual void update(uint32_t now) = 0;                          // every frame: hands out what arrived
    virtual void send(int link, const uint8_t* data, size_t size) = 0;
    virtual void announce(const Table&) {}
    virtual void restart(uint32_t) {}                               // guest: nothing comes through any more, start over

    State state() const { return state_; }
    const std::string& trouble() const { return trouble_; }
    const std::string& address() const { return address_; }         // host: what the others have to type, if anything

protected:
    void fail(const std::string& why) { state_ = State::Failed; trouble_ = why; }
    State state_ = State::Opening;
    std::string trouble_, address_;
};

} // namespace br::net
