// Buckshot Roulette 3DS - a player's side of a multiplayer match (see client.h).
#include "net/client.h"

#include <algorithm>

namespace br::net {

using namespace game;

void Client::join(const std::string& name, uint32_t now) {
    Config c = std::move(cfg_);
    *this = Client(std::move(c));
    name_ = cleanName(name);
    state_ = State::Joining;
    triedAt_ = now;
    connect(now);
}

void Client::connect(uint32_t now) {
    linked_ = false;
    waiting_ = false;
    uint32_t cookie;
    do cookie = cfg_.random(); while (cookie == ch_.cookie());
    ch_.open(cookie, now);
    Hello h;
    h.name = name_;
    h.token = token_;
    ch_.send(h.write());
}

void Client::lose(Reason why) {
    state_ = State::Lost;
    why_ = why;
    linked_ = false;
}

void Client::linkLost(uint32_t now) {
    if (state_ == State::Off || state_ == State::Lost) return;
    if (linked_) triedAt_ = now;
    connect(now);
}

void Client::leave(uint32_t now) {
    if (state_ == State::Off || state_ == State::Lost) { state_ = State::Off; return; }
    // Said once: if it gets lost, the host notices the silence.
    tell(writeSmall(Msg::Bye));
    Bytes out;
    if (ch_.update(now, out)) cfg_.send(out.data(), out.size());
    state_ = State::Off;
    linked_ = false;
}

void Client::packet(const uint8_t* data, size_t size, uint32_t now) {
    if (state_ == State::Off || state_ == State::Lost) return;
    Reader r(data, size);
    Header h;
    if (size > kMaxPacket || !Header::read(r, h) || h.cookie != ch_.cookie()) return;
    if (h.version != kVersion) { lose(Reason::Version); return; }
    if (h.kind == Kind::Reject) {
        const Reason why = (Reason)r.below((unsigned)Reason::Count);
        if (!r.done()) return;
        if (why == Reason::Silence) linkLost(now);   // the host had given up on us
        else lose(why);
        return;
    }
    std::vector<Bytes> got;
    if (!ch_.receive(r, now, got)) return;
    for (const Bytes& m : got) {
        message(m, now);
        if (state_ == State::Lost) return;
    }
}

void Client::message(const Bytes& m, uint32_t now) {
    Reader r(m);
    const Msg type = (Msg)r.u8();
    if (!linked_ && type != Msg::Welcome) return;
    switch (type) {
    case Msg::Welcome: {
        Welcome w;
        if (!Welcome::read(r, w)) break;
        me_ = w.player;
        token_ = w.token;
        welcomed_ = linked_ = true;
        break;
    }
    case Msg::Lobby: {
        Lobby l;
        if (!Lobby::read(r, l)) break;
        lobby_ = l;
        if (!l.playing) {
            state_ = State::Lobby;
            queue_.clear();
            jumped_ = lost_ = waiting_ = hasResults_ = false;
        } else state_ = State::Match;
        break;
    }
    case Msg::Snapshot: {
        TableView v;
        if (!readSnapshot(r, v)) break;
        view_ = v;
        lastNo_ = v.no;
        queue_.clear();
        jumped_ = true;
        lost_ = waiting_ = false;
        hasResults_ = false;
        clockMs_ = 0;
        break;
    }
    case Msg::Event: {
        uint32_t no;
        TableEvent e;
        const bool good = readEvent(r, no, e);
        if (lost_) break;
        if (!good || no != lastNo_ + 1) { lost_ = true; tell(writeSmall(Msg::Resync)); break; }
        lastNo_ = no;
        queue_.push_back({no, e});
        break;
    }
    case Msg::Refused: {
        const uint32_t moment = r.u32();
        if (r.done() && waiting_ && moment == askedMoment_) { waiting_ = false; refused_ = true; }
        break;
    }
    case Msg::Clock: {
        Clock c;
        if (Clock::read(r, c)) { clockAt_ = now; clockMs_ = c.tenths * 100u; }
        break;
    }
    case Msg::Results: if (Results::read(r, results_)) hasResults_ = true; break;
    default: break;
    }
}

void Client::update(uint32_t now) {
    if (state_ == State::Off || state_ == State::Lost) return;
    if (!linked_ && now - triedAt_ > (welcomed_ ? kReturnMs : kJoinMs)) { lose(Reason::NoAnswer); return; }
    if (ch_.dead(now)) linkLost(now);
    Bytes out;
    while (ch_.update(now, out)) cfg_.send(out.data(), out.size());
}

bool Client::jumped() { return std::exchange(jumped_, false); }

bool Client::next(TableEvent& e) {
    if (jumped_ || queue_.empty()) return false;
    e = queue_.front().second;
    queue_.pop_front();
    if (!view_.apply(e)) {                 // can't be, from an honest host: start over from its table
        queue_.clear();
        lost_ = true;
        tell(writeSmall(Msg::Resync));
        return false;
    }
    if (!keepsMoment(e.type)) { waiting_ = false; clockMs_ = 0; }
    else if (e.seat == seat() && waiting_ &&
             ((asked_ == ActKind::Grab && e.type == TEv::ItemGrabbed) || (asked_ == ActKind::Place && e.type == TEv::ItemPlaced)))
        waiting_ = false;
    return true;
}

void Client::finished() { tell(writeNumber(Msg::Synced, view_.no)); }

int Client::secondsLeft(uint32_t now) const {
    if (!clockMs_) return -1;
    const uint32_t spent = now - clockAt_;
    return spent >= clockMs_ ? 0 : (int)((clockMs_ - spent + 999) / 1000);
}

bool Client::canAct() const {
    const int s = seat();
    if (state_ != State::Match || !linked_ || waiting_ || lost_ || behind() || lobby_.paused || !view_.alive(s)) return false;
    if (view_.phase == TPhase::Grab) return view_.seat[s].taking;
    return view_.phase >= TPhase::Turn && view_.phase <= TPhase::Aim && view_.turn == s;
}

bool Client::act(ActKind kind, int s, int slot) {
    if (!canAct() || s < 0 || s >= kSeats || slot < 0 || slot >= kGridSlots) return false;
    Act a;
    a.kind = asked_ = kind;
    a.moment = askedMoment_ = view_.moment;
    a.seat = (uint8_t)s;
    a.slot = (uint8_t)slot;
    waiting_ = true;
    tell(a.write());
    return true;
}

} // namespace br::net
