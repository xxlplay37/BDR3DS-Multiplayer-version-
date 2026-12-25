// Buckshot Roulette 3DS - one connection between two consoles, over packets that may be lost, repeated, late or out
// of order (local wireless gives no more). Messages arrive once and in order.
//
// A packet holds the header, the number of the next message wanted, and as many waiting messages as fit, oldest first.
// They are repeated until the other side's number passes them. An empty packet goes out now and then, so silence means
// the connection is gone.
#pragma once
#include <deque>

#include "net/wire.h"

namespace br::net {

constexpr uint16_t kMagic = 0x5242;        // "BR"
constexpr uint8_t kVersion = 4;            // both sides must have the same
constexpr size_t kMaxPacket = 1400;        // under a local wireless frame (1478) and an internet packet
constexpr size_t kMaxMessage = 1024;
constexpr size_t kHeader = 10;             // magic, version, kind, cookie, next wanted

// Times are milliseconds, from any starting point; they may wrap round.
constexpr uint32_t kResendMs = 150, kIdleMs = 500, kSilenceMs = 5000;

enum class Kind : uint8_t { Data = 0, Reject = 1 };

// The first eight bytes. They stay the same in every version, so different ones can tell each other apart.
struct Header {
    uint8_t version = 0;
    Kind kind = Kind::Data;
    uint32_t cookie = 0;                   // names this connection; packets of an earlier one are ignored
    static bool read(Reader& r, Header& h);
    static void write(Writer& w, Kind k, uint32_t cookie);
};

class Channel {
public:
    void open(uint32_t cookie, uint32_t now);
    uint32_t cookie() const { return cookie_; }
    void send(Bytes message);
    // The rest of a data packet after its header; the new messages are added to out. False if it made no sense
    // (nothing is taken from it then).
    bool receive(Reader& r, uint32_t now, std::vector<Bytes>& out);
    // Fills packet and returns true when one is due. Call every frame, until it returns false.
    bool update(uint32_t now, Bytes& packet);
    bool dead(uint32_t now) const { return overflow_ || now - heard_ > kSilenceMs; }
    bool idle() const { return queue_.empty(); }

private:
    uint32_t cookie_ = 0, heard_ = 0, sentAt_ = 0;
    std::deque<Bytes> queue_;              // sent or not, not confirmed yet
    uint16_t base_ = 0;                    // the number of queue_'s first
    size_t tried_ = 0;                     // how many of queue_ have gone out at least once
    uint16_t want_ = 0;
    bool fresh_ = false, ackDue_ = false, overflow_ = false, first_ = true;
};

} // namespace br::net
