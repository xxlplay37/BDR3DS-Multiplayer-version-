// Buckshot Roulette 3DS - reliable, ordered messages (see channel.h).
#include "net/channel.h"

#include <algorithm>

namespace br::net {

bool Header::read(Reader& r, Header& h) {
    if (r.u16() != kMagic) return false;
    h.version = r.u8();
    const uint8_t k = r.u8();
    h.cookie = r.u32();
    if (!r.ok) return false;
    h.kind = (Kind)k;
    return h.version != kVersion || k <= (uint8_t)Kind::Reject;
}

void Header::write(Writer& w, Kind k, uint32_t cookie) {
    w.u16(kMagic);
    w.u8(kVersion);
    w.u8((unsigned)k);
    w.u32(cookie);
}

void Channel::open(uint32_t cookie, uint32_t now) {
    *this = Channel{};
    cookie_ = cookie;
    heard_ = sentAt_ = now;
}

void Channel::send(Bytes message) {
    if (overflow_ || message.size() > kMaxMessage || queue_.size() >= 1024) { overflow_ = true; return; }   // the other side stopped listening
    queue_.push_back(std::move(message));
    fresh_ = true;
}

bool Channel::receive(Reader& r, uint32_t now, std::vector<Bytes>& out) {
    const uint16_t next = r.u16();
    const uint16_t confirmed = (uint16_t)(next - base_);
    // A late packet confirms less than is known already: harmless. More than was ever sent: not ours.
    const bool late = confirmed >= 0x8000;
    if (!r.ok || (!late && confirmed > tried_)) return false;
    std::vector<Bytes> got;
    uint16_t want = want_;
    bool any = false;
    while (r.left()) {
        const uint16_t no = r.u16(), n = r.u16();
        if (n > kMaxMessage) return false;
        Bytes m = r.raw(n);
        if (!r.ok) return false;
        any = true;
        if (no == want) { want++; got.push_back(std::move(m)); }
    }
    heard_ = now;
    if (!late && confirmed) {
        queue_.erase(queue_.begin(), queue_.begin() + confirmed);
        base_ = next;
        tried_ -= confirmed;
        if (tried_ < queue_.size()) fresh_ = true;
    }
    want_ = want;
    if (any) ackDue_ = true;               // repeats too: our last answer may have been lost
    for (Bytes& m : got) out.push_back(std::move(m));
    return true;
}

bool Channel::update(uint32_t now, Bytes& packet) {
    const uint32_t since = now - sentAt_;
    if (!first_ && !fresh_ && !ackDue_ && since < (queue_.empty() ? kIdleMs : kResendMs)) return false;
    Writer w;
    Header::write(w, Kind::Data, cookie_);
    w.u16(want_);
    size_t n = 0;
    for (const Bytes& m : queue_) {
        if (w.b.size() + 4 + m.size() > kMaxPacket) break;
        w.u16((uint16_t)(base_ + n));
        w.u16((unsigned)m.size());
        w.raw(m.data(), m.size());
        n++;
    }
    tried_ = std::max(tried_, n);
    fresh_ = ackDue_ = first_ = false;
    sentAt_ = now;
    packet = std::move(w.b);
    return true;
}

} // namespace br::net
