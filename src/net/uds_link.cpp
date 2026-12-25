// Buckshot Roulette 3DS - local wireless links (see uds_link.h).
#include "net/uds_link.h"

#include <cstring>

#include "net/channel.h"
#include "net/protocol.h"

namespace br::net {

void Job::start(std::function<void()> f) {
    wait();
    f_ = std::move(f);
    done_ = false;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    thread_ = threadCreate([](void* p) { Job& j = *static_cast<Job*>(p); j.f_(); j.done_ = true; }, this, 0x8000, prio + 1, -2, false);
    if (!thread_) { f_(); done_ = true; }            // no thread to be had: then the picture waits
}
void Job::wait() {
    if (thread_) { threadJoin(thread_, U64_MAX); threadFree(thread_); thread_ = nullptr; }
}
bool Job::ended() {
    if (!done_) return false;
    wait();
    done_ = false;
    return true;
}

std::shared_ptr<Radio> openRadio(std::string& why) {
    auto r = std::make_shared<Radio>();
    if (R_FAILED(r->air.init())) { why = "THE WIRELESS IS SWITCHED OFF"; return nullptr; }
    return r;
}

// ------------------------------------------------------------------------------------------------- the search
void Nearby::update(uint32_t now) {
    if (started_ && radio_->job.ended()) {
        started_ = false;
        next_ = now + 1200;
        std::vector<Wireless::Found> open;
        for (const auto& f : seen_) if (f.beacon.kind == Beacon::Game) open.push_back(f);
        // a beacon is missed now and then: an empty answer counts from the third time on
        if (!open.empty() || ++misses_ >= 3) { found_ = std::move(open); misses_ = 0; }
    }
    if (started_ || radio_->job.busy() || (int32_t)(now - next_) < 0) return;
    started_ = true;
    radio_->job.start([this] { seen_ = radio_->air.scan(); });
}

// --------------------------------------------------------------------------------------------------- the host
WirelessHost::WirelessHost(std::shared_ptr<Radio> r, const std::string& name) : radio_(std::move(r)) {
    beacon_.version = kVersion;
    beacon_.players = 1;
    beacon_.name = name;
    radio_->job.wait();
    if (R_FAILED(radio_->air.open(beacon_))) fail("COULDN'T OPEN THE TABLE");
    else state_ = State::Open;
}
void WirelessHost::update(uint32_t now) {
    if (state_ == State::Failed) return;
    if (now - checkedAt_ > 500) {                    // the HOME Menu, for one, may have ended it
        checkedAt_ = now;
        if (state_ == State::Open && !radio_->air.linked()) { state_ = State::Down; radio_->air.close(); }
    }
    if (state_ == State::Down) {
        if (now - triedAt_ < 2000) return;
        triedAt_ = now;
        if (R_FAILED(radio_->air.open(beacon_))) return;
        state_ = State::Open;
    }
    radio_->air.poll(packet, gone);
}
void WirelessHost::announce(const Table& t) {
    beacon_.players = (uint8_t)t.players;
    beacon_.limit = (uint8_t)t.limit;
    beacon_.playing = t.playing;
    if (state_ == State::Open) radio_->air.announce(beacon_);
}

// -------------------------------------------------------------------------------------------------- the guest
void WirelessGuest::update(uint32_t now) {
    if (state_ == State::Failed) return;
    if (working_) {
        if (!radio_->job.ended()) return;
        working_ = false;
        if (ok_) { state_ = State::Open; was_ = true; tries_ = 0; }
        else if (!was_ && ++tries_ >= 3) { fail("COULDN'T CONNECT TO THAT TABLE"); return; }
        next_ = checkedAt_ = now;
        if (!ok_) next_ = now + 1000;
    }
    if (state_ == State::Open) {
        radio_->air.poll(packet, gone);
        if (now - checkedAt_ > 250) {
            checkedAt_ = now;
            if (!radio_->air.linked()) restart(now);
        }
        return;
    }
    if ((int32_t)(now - next_) < 0) return;
    working_ = true;
    ok_ = false;
    radio_->job.start([this] {
        if (was_) {                                  // look for the host again: it may have opened its table anew
            bool there = false;
            for (const auto& f : radio_->air.scan())
                if (f.beacon.kind == Beacon::Game && !std::memcmp(f.net.host_macaddress, to_.net.host_macaddress, sizeof to_.net.host_macaddress)) { to_ = f; there = true; }
            if (!there) return;
        }
        ok_ = R_SUCCEEDED(radio_->air.join(to_));
    });
}
void WirelessGuest::restart(uint32_t now) {
    if (state_ != State::Open) return;
    radio_->air.close();
    state_ = State::Down;
    next_ = now + 300;
}

} // namespace br::net
