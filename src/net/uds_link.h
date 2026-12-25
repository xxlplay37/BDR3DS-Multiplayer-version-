// Buckshot Roulette 3DS - net::Link over local wireless, and the search for tables nearby. Searching and connecting
// take the system half a second or more each: a thread of their own does that, so the picture goes on meanwhile.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

#include "net/link.h"
#include "net/uds.h"

namespace br::net {

// One thing at a time, in the background. The destructor waits for it.
class Job {
public:
    ~Job() { wait(); }
    void start(std::function<void()> f);
    bool busy() const { return thread_ && !done_; }
    bool ended();                                    // once, after it has finished
    void wait();
private:
    std::function<void()> f_;
    Thread thread_ = nullptr;
    std::atomic<bool> done_{false};
};

// The console's wireless, shared by whoever needs it: the search, then the link that came of it.
struct Radio {
    Wireless air;
    Job job;                                         // while it is busy, nobody else touches `air`
    ~Radio() { job.wait(); air.exit(); }
};
std::shared_ptr<Radio> openRadio(std::string& why);  // null: the wireless is off

class Nearby {
public:
    explicit Nearby(std::shared_ptr<Radio> r) : radio_(std::move(r)) {}
    ~Nearby() { radio_->job.wait(); }
    void update(uint32_t now);
    const std::vector<Wireless::Found>& tables() const { return found_; }   // one can join: lobby open, our version, a place free
    std::shared_ptr<Radio> radio() const { return radio_; }
private:
    std::shared_ptr<Radio> radio_;
    std::vector<Wireless::Found> found_, seen_;      // seen_: the thread's
    uint32_t next_ = 0;
    int misses_ = 0;
    bool started_ = false;
};

class WirelessHost : public Link {
public:
    WirelessHost(std::shared_ptr<Radio> r, const std::string& name);
    ~WirelessHost() override { radio_->job.wait(); radio_->air.close(); }
    void update(uint32_t now) override;
    void send(int link, const uint8_t* d, size_t n) override { if (state_ == State::Open) radio_->air.send(link, d, n); }
    void announce(const Table& t) override;
private:
    std::shared_ptr<Radio> radio_;
    Beacon beacon_;
    uint32_t triedAt_ = 0;
    uint32_t checkedAt_ = 0;
};

class WirelessGuest : public Link {
public:
    WirelessGuest(std::shared_ptr<Radio> r, const Wireless::Found& to) : radio_(std::move(r)), to_(to) {}
    ~WirelessGuest() override { radio_->job.wait(); radio_->air.close(); }
    void update(uint32_t now) override;
    void send(int, const uint8_t* d, size_t n) override { if (state_ == State::Open) radio_->air.send(kHostLink, d, n); }
    void restart(uint32_t now) override;
private:
    std::shared_ptr<Radio> radio_;
    Wireless::Found to_;                             // found again by the host console's address, should it have to start over
    bool working_ = false, was_ = false, ok_ = false;
    int tries_ = 0;
    uint32_t next_ = 0, checkedAt_ = 0;
};

} // namespace br::net
