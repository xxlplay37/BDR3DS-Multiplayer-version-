// Buckshot Roulette 3DS - a player's side of a multiplayer match, the host's own player included.
//
// It keeps the connection, comes back to the same seat after a drop, and hands the game what happened one event at a
// time. Each frame the game calls update(), and then, during a match:
//
//   if (c.jumped()) { rebuild the table from c.view(); c.finished(); }
//   else if (nothing is playing && c.next(e)) { play e; ... and when it has been shown: c.finished(); }
//
// view() is the table as shown so far: it moves with next(), not with the network.
#pragma once
#include <deque>
#include <functional>
#include <utility>

#include "net/channel.h"
#include "net/protocol.h"

namespace br::net {

class Client {
public:
    struct Config {
        std::function<void(const uint8_t* data, size_t size)> send;
        std::function<uint32_t()> random;
    };
    enum class State : uint8_t { Off, Joining, Lobby, Match, Lost };

    explicit Client(Config c) : cfg_(std::move(c)) {}

    void join(const std::string& name, uint32_t now);
    void packet(const uint8_t* data, size_t size, uint32_t now);
    void linkLost(uint32_t now);           // the transport knows: start coming back right away
    void update(uint32_t now);
    void leave(uint32_t now);              // for good; the seat is given up

    State state() const { return state_; }
    bool reconnecting() const { return welcomed_ && !linked_ && state_ != State::Lost; }
    Reason lostWhy() const { return why_; }
    int me() const { return me_; }         // in lobby().player
    int seat() const { return me_ >= 0 ? lobby_.player[me_].seat : -1; }
    const Lobby& lobby() const { return lobby_; }

    // --- the lobby
    void ready(bool on) { tell(writeByte(Msg::Ready, on)); }
    void options(const Options& o) { tell(o.write()); }   // these four: the host's player only
    void start() { tell(writeSmall(Msg::Start)); }
    void toLobby() { tell(writeSmall(Msg::ToLobby)); }
    void kick(int player) { tell(writeByte(Msg::Kick, (uint8_t)player)); }

    // --- the match
    void arrived() { tell(writeSmall(Msg::Arrived)); }   // everything is loaded: play may begin
    const game::TableView& view() const { return view_; }
    bool jumped();                         // once: view() was replaced
    bool next(game::TableEvent& e);
    void finished();
    bool behind() const { return !queue_.empty() || jumped_; }
    bool results(Results& r) const { if (hasResults_) r = results_; return hasResults_; }
    int secondsLeft(uint32_t now) const;   // for the choice now open; -1 without a limit

    // May this player choose something now? False while a request is on its way.
    bool canAct() const;
    // Sends a request; false if this isn't the moment. The answer is the events that follow, or refused().
    bool act(ActKind kind, int seat = 0, int slot = 0);
    bool refused() { return std::exchange(refused_, false); }   // once

    void sendRaw(Bytes m) { tell(std::move(m)); }   // tests: whatever a modified console might send

    static constexpr uint32_t kJoinMs = 10000, kReturnMs = 60000;

private:
    void connect(uint32_t now);
    void lose(Reason why);
    void message(const Bytes& m, uint32_t now);
    void tell(Bytes m) { if (linked_) ch_.send(std::move(m)); }

    Config cfg_;
    State state_ = State::Off;
    Reason why_ = Reason::None;
    Channel ch_;
    std::string name_;
    uint64_t token_ = 0;
    bool welcomed_ = false;                // ever
    bool linked_ = false;                  // by the connection now open
    uint32_t triedAt_ = 0;                 // when joining or coming back began
    int me_ = -1;
    Lobby lobby_;
    game::TableView view_;
    std::deque<std::pair<uint32_t, game::TableEvent>> queue_;
    uint32_t lastNo_ = 0;                  // the last event received
    bool jumped_ = false, lost_ = false;   // lost_: a gap; waiting for a snapshot
    bool waiting_ = false, refused_ = false;
    uint16_t askedMoment_ = 0;
    ActKind asked_ = ActKind::Grab;
    Results results_;
    bool hasResults_ = false;
    uint32_t clockAt_ = 0, clockMs_ = 0;
};

} // namespace br::net
