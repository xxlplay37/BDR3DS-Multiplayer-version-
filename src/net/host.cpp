// Buckshot Roulette 3DS - the multiplayer referee (see host.h).
#include "net/host.h"

#include <algorithm>
#include <utility>

namespace br::net {

using namespace game;

// An honest console sends one message per event shown and per choice: far below this.
constexpr uint32_t kBurst = 400, kPerSecond = 100;

int Host::players() const {
    int n = 0;
    for (const Player& p : player_) n += p.here;
    return n;
}

bool Host::knows(int link) const {
    for (const Peer& p : peer_) if (p.used && p.link == link) return true;
    return false;
}

int Host::seatOwner(int seat) const {
    for (int i = 0; i < kPlayers; i++) if (player_[i].here && player_[i].seat == seat) return i;
    return -1;
}

uint64_t Host::token() {
    for (;;) {
        const uint64_t hi = cfg_.random(), t = hi << 32 | cfg_.random();
        bool used = t == 0;
        for (const Player& p : player_) used |= p.here && p.token == t;
        if (!used) return t;
    }
}

// ------------------------------------------------------------------------------------- connections
void Host::reject(int link, uint32_t cookie, Reason why) {
    Writer w;
    Header::write(w, Kind::Reject, cookie);
    w.u8((unsigned)why);
    cfg_.send(link, w.b.data(), w.b.size());
}

void Host::packet(int link, const uint8_t* data, size_t size, uint32_t now) {
    Reader r(data, size);
    Header h;
    if (size > kMaxPacket || !Header::read(r, h)) return;
    if (h.version != kVersion) { reject(link, h.cookie, Reason::Version); return; }
    if (h.kind != Kind::Data) return;
    for (int i = 0; i < (int)std::size(peer_); i++) {
        Peer& p = peer_[i];
        if (!p.used || p.link != link || p.ch.cookie() != h.cookie) continue;
        std::vector<Bytes> got;
        if (!p.ch.receive(r, now, got)) return;
        for (const Bytes& m : got) {
            if (!p.used || p.ch.cookie() != h.cookie) break;   // the message before closed it
            message(i, m, now);
        }
        return;
    }
    // Late packets of a closed connection don't open it again; its console is told, in case it missed that.
    for (const Closed& c : closed_)
        if (c.link == link && c.cookie == h.cookie) { reject(link, h.cookie, c.why); return; }
    if (shut_) { reject(link, h.cookie, Reason::Closed); return; }
    hello(link, h.cookie, r, now);
}

// A new connection: its first packet has to start with Hello, or it is ignored.
void Host::hello(int link, uint32_t cookie, Reader& r, uint32_t now) {
    Channel ch;
    ch.open(cookie, now);
    std::vector<Bytes> got;
    if (!ch.receive(r, now, got) || got.empty()) return;
    Reader m(got[0]);
    Hello hi;
    if (m.u8() != (uint8_t)Msg::Hello || !Hello::read(m, hi)) return;

    int who = -1;
    if (link == kLocalLink) who = 0;       // the host's player, always the first of the list
    else {
        if (hi.token)
            for (int i = 1; i < kPlayers; i++) if (player_[i].here && player_[i].token == hi.token) who = i;
        if (who < 0) {
            if (playing_) { reject(link, cookie, Reason::Playing); return; }
            for (int i = kPlayers - 1; i > 0; i--) if (!player_[i].here) who = i;
            if (who < 0 || players() >= options_.limit) { reject(link, cookie, Reason::Full); return; }
        }
    }
    // One connection per console and per player: the newer one counts. If this packet was really a late one, the
    // console behind the other is told "Silence", and simply comes back.
    for (int i = 0; i < (int)std::size(peer_); i++) {
        if (!peer_[i].used) continue;
        const int old = peer_[i].player;
        if (old == who) { player_[who].peer = -1; peer_[i].player = -1; drop(i, Reason::Silence, now); }
        else if (peer_[i].link == link) drop(i, Reason::Silence, now);
    }
    int slot = -1;
    for (int i = 0; i < (int)std::size(peer_); i++) if (!peer_[i].used) { slot = i; break; }
    if (slot < 0) return;

    Player& p = player_[who];
    if (!p.here) {
        p = Player{};
        p.here = true;
        p.token = token();
        p.ready = who == 0;
        p.name = cleanName(hi.name);
        if (p.name.empty()) p.name = "PLAYER " + std::to_string(who + 1);
    }
    p.peer = slot;
    p.slow = false;
    p.synced = 0;                          // it has shown nothing yet of the snapshot below
    Peer& c = peer_[slot];
    c = Peer{};
    c.used = true;
    c.link = link;
    c.player = who;
    c.ch = std::move(ch);
    c.budget = kBurst;
    c.budgetAt = now;

    Welcome w;
    w.player = (uint8_t)who;
    w.token = p.token;
    tell(who, w.write());
    lobbyDirty_ = true;
    if (playing_) {
        tell(who, writeSnapshot(view_));
        if (view_.phase == TPhase::MatchOver) sendResults(who);
        if (clockOn_ && clockMs_) {        // the time that is left, not a fresh start
            const uint32_t spent = std::min(now - clockAt_, clockMs_ - 100);
            Clock k;
            k.tenths = (uint16_t)((clockMs_ - spent) / 100);
            tell(who, k.write());
        }
        stepAt_ = now;                     // time to show it
    }
    for (size_t i = 1; i < got.size() && peer_[slot].used; i++) message(slot, got[i], now);
}

void Host::drop(int i, Reason why, uint32_t now) {
    Peer& c = peer_[i];
    if (!c.used) return;
    c.used = false;
    closed_[closedNext_] = {c.link, c.ch.cookie(), why};
    closedNext_ = (closedNext_ + 1) % (int)std::size(closed_);
    reject(c.link, c.ch.cookie(), why);
    const int who = std::exchange(c.player, -1);
    if (who < 0) return;
    player_[who].peer = -1;
    player_[who].acting = false;
    player_[who].awayAt = now;
    lobbyDirty_ = true;
    if (!playing_) removePlayer(who, now); // a seat is only kept during a match
}

void Host::removePlayer(int i, uint32_t now) {
    Player& p = player_[i];
    if (!p.here) return;
    const int seat = p.seat, c = p.peer;
    p = Player{};
    if (c >= 0) { peer_[c].player = -1; drop(c, Reason::Closed, now); }
    lobbyDirty_ = true;
    if (playing_ && seat >= 0 && rules_.leave(seat)) pump(now);
}

void Host::linkLost(int link, uint32_t now) {
    for (int i = 0; i < (int)std::size(peer_); i++)
        if (peer_[i].used && peer_[i].link == link) drop(i, Reason::Silence, now);
}

void Host::close(uint32_t now) {
    shut_ = true;
    playing_ = paused_ = false;
    for (int i = 0; i < (int)std::size(peer_); i++) drop(i, Reason::Closed, now);
    for (Player& p : player_) p = Player{};
}

void Host::tell(int i, Bytes m) {
    if (player_[i].here && player_[i].peer >= 0) peer_[player_[i].peer].ch.send(std::move(m));
}
void Host::tellAll(const Bytes& m) {
    for (int i = 0; i < kPlayers; i++) tell(i, m);
}

// ---------------------------------------------------------------------------------------- messages
void Host::message(int c, const Bytes& m, uint32_t now) {
    Peer& peer = peer_[c];
    const uint32_t earned = (uint32_t)((uint64_t)(now - peer.budgetAt) * kPerSecond / 1000);
    if (earned) { peer.budget = std::min(kBurst, peer.budget + earned); peer.budgetAt = now; }
    if (!peer.budget) { drop(c, Reason::Misbehaved, now); return; }
    peer.budget--;

    const int who = peer.player;
    Player& p = player_[who];
    const bool boss = who == 0;
    Reader r(m);
    const Msg type = (Msg)r.u8();
    switch (type) {
    case Msg::Ready: {
        const bool on = r.flag();
        if (r.done() && !playing_ && !boss && p.ready != on) { p.ready = on; lobbyDirty_ = true; }
        break;
    }
    case Msg::Act: {
        Act a;
        if (Act::read(r, a)) request(who, a);
        break;
    }
    case Msg::Synced: {
        const uint32_t no = r.u32();
        if (r.done() && playing_ && no <= view_.no && no > p.synced) {
            p.synced = no;
            if (no >= stepNo_) p.slow = false;
        }
        break;
    }
    case Msg::Resync:                      // it lost the thread: the whole table again, at most once a second
        if (r.done() && playing_ && (!p.resyncAt || now - p.resyncAt > 1000)) {
            p.resyncAt = now | 1;
            tell(who, writeSnapshot(view_));
        }
        break;
    case Msg::Bye:
        if (!r.done()) break;
        if (boss) close(now);              // no host, no match
        else removePlayer(who, now);
        break;
    case Msg::Options: {
        Options o;
        if (boss && !playing_ && Options::get(r, o) && r.done()) { options_ = o; lobbyDirty_ = true; }
        break;
    }
    case Msg::Start: if (boss && r.done()) start(now); break;
    case Msg::ToLobby:                     // after the end, whoever is still looking at it isn't cut short
        if (!boss || !r.done()) break;
        if (playing_ && view_.phase == TPhase::MatchOver) leaving_ = true; else toLobby(now);
        break;
    case Msg::Arrived: if (r.done() && playing_ && !p.arrived) { p.arrived = true; lobbyDirty_ = true; } break;
    case Msg::Kick: {
        const int k = r.below(kPlayers);
        if (!boss || !r.done() || k == 0 || !player_[k].here) break;
        if (player_[k].peer >= 0) {
            const int kp = std::exchange(player_[k].peer, -1);
            peer_[kp].player = -1;
            drop(kp, Reason::Kicked, now);
        }
        removePlayer(k, now);
        break;
    }
    default: break;                        // unknown, or not a player's to send
    }
}

// ------------------------------------------------------------------------------------------- match
void Host::start(uint32_t now) {
    int who[kPlayers], n = 0;
    for (int i = 0; i < kPlayers; i++) {
        if (!player_[i].here) continue;
        if (!player_[i].ready) return;
        who[n++] = i;
    }
    if (playing_ || n < 2) return;
    // Seats at random; two players sit opposite each other.
    for (int i = n - 1; i > 0; i--) std::swap(who[i], who[cfg_.random() % (unsigned)(i + 1)]);
    unsigned seats = 0;
    for (int i = 0; i < n; i++) {
        Player& p = player_[who[i]];
        p.seat = n == 2 ? 1 + 2 * i : i;
        p.synced = 0;
        p.slow = p.acting = p.arrived = false;
        seats |= 1u << p.seat;
    }
    if (!rules_.newMatch(options_.table, seats, cfg_.random())) return;
    stir();
    playing_ = true;
    paused_ = begun_ = leaving_ = false;
    startedAt_ = now;
    view_ = TableView{};
    for (int s = 0; s < kSeats; s++) view_.seat[s].present = seats >> s & 1;
    lobbyDirty_ = true;
    tellAll(writeSnapshot(view_));
    pump(now);
}

void Host::toLobby(uint32_t now) {
    if (!playing_) return;
    playing_ = paused_ = clockOn_ = leaving_ = false;
    for (int i = 0; i < kPlayers; i++) {
        Player& p = player_[i];
        p.seat = -1;
        p.ready = i == 0;
        p.acting = p.arrived = false;
        if (p.here && p.peer < 0) removePlayer(i, now);
    }
    lobbyDirty_ = true;
}

// The match's generator starts from 32 bits, few enough to try them all against what a player sees. Fresh randomness
// before every load keeps the shells' order out of reach.
void Host::stir() {
    for (uint32_t& s : rules_.rng.s) s ^= cfg_.random();
    if (!(rules_.rng.s[0] | rules_.rng.s[1] | rules_.rng.s[2] | rules_.rng.s[3])) rules_.rng.s[0] = 1;
}

// Sends what the rules just did, to each player as they may see it.
void Host::pump(uint32_t now) {
    for (const TableEvent& e : rules_.takeEvents()) {
        const bool step = !keepsMoment(e.type);
        view_.apply(e);
        for (int i = 0; i < kPlayers; i++)
            if (player_[i].here && player_[i].seat >= 0) tell(i, writeEvent(view_.no, viewFor(e, player_[i].seat)));
        if (step) {
            stepNo_ = view_.no;
            stepAt_ = now;
            clockOn_ = false;
        }
        if (e.type == TEv::MatchEnded) for (int i = 0; i < kPlayers; i++) sendResults(i);
    }
}

void Host::sendResults(int i) {
    const TableResults t = rules_.results();
    Results m;
    const int title[] = {t.mostDamage, t.mostDeaths, t.chimney, t.leastCareful, t.mostResourceful, t.wealthiest};
    for (int k = 0; k < 6; k++) m.title[k] = (int8_t)title[k];
    for (int s = 0; s < kSeats; s++) m.cash[s] = (uint32_t)rules_.stats(s).cash;
    tell(i, m.write());
}

void Host::request(int i, const Act& a) {
    Player& p = player_[i];
    if (!playing_ || p.seat < 0) return;
    if (a.moment != view_.moment || p.acting) { tell(i, writeNumber(Msg::Refused, a.moment)); return; }
    if (a.kind == ActKind::Grab || a.kind == ActKind::Place) {   // everyone at once: nobody waits
        if (paused_ || !perform(p.seat, a)) tell(i, writeNumber(Msg::Refused, a.moment));
        return;                            // update() sends what came of it
    }
    if (rules_.turn() != p.seat) { tell(i, writeNumber(Msg::Refused, a.moment)); return; }
    p.act = a;
    p.acting = true;
}

bool Host::perform(int s, const Act& a) {
    switch (a.kind) {
    case ActKind::Grab: return rules_.grab(s);
    case ActKind::Place: return rules_.place(s, a.slot);
    case ActKind::Use: return rules_.use(s, a.slot);
    case ActKind::Steal: return rules_.steal(s, a.seat, a.slot);
    case ActKind::Jam: return rules_.jam(s, a.seat);
    case ActKind::Take: return rules_.takeShotgun(s);
    case ActKind::Shoot: return rules_.shoot(s, a.seat);
    default: return false;
    }
}

// Has everybody seen the last step? Whoever takes too long isn't waited for again until they have caught up.
bool Host::caughtUp(uint32_t now) {
    const uint32_t limit = view_.phase == TPhase::RoundOver || view_.phase == TPhase::Grab ? kShowRoundMs : kShowMs;
    bool all = true;
    for (Player& p : player_) {
        if (!p.here || p.peer < 0 || p.slow || p.synced >= stepNo_) continue;
        if (now - stepAt_ >= limit) p.slow = true;
        else all = false;
    }
    return all;
}

bool Host::choosing(int s) const {
    if (view_.phase == TPhase::Grab) return rules_.taking(s);
    return view_.phase >= TPhase::Turn && view_.phase <= TPhase::Aim && rules_.turn() == s;
}

void Host::sendClock() {
    Clock c;
    c.tenths = (uint16_t)(clockMs_ / 100);
    tellAll(c.write());
}

// Is somebody's table still loading? Nothing is dealt before everybody sits at theirs.
bool Host::arriving(uint32_t now) {
    if (begun_) return false;
    begun_ = now - startedAt_ >= kArriveMs;
    if (!begun_) {
        begun_ = true;
        for (const Player& p : player_) if (p.here && p.peer >= 0 && !p.arrived) begun_ = false;
    }
    if (begun_) stepAt_ = now;             // the time to show what came first counts from here
    return !begun_;
}

void Host::play(uint32_t now) {
    pump(now);
    for (int i = 0; i < kPlayers; i++) {
        Player& p = player_[i];
        if (p.here && p.peer < 0 && now - p.awayAt >= kAwayMs) removePlayer(i, now);
    }
    if (view_.phase == TPhase::MatchOver) {
        paused_ = false;
        if (leaving_ && caughtUp(now)) toLobby(now);
        return;
    }

    if (arriving(now)) return;

    // With one console left there is nobody to play against: wait for the others.
    int here = 0;
    for (const Player& p : player_) here += p.here && p.peer >= 0;
    if (paused_ != (here < 2)) { paused_ = !paused_; lobbyDirty_ = true; clockOn_ = false; stepAt_ = now; }
    if (paused_ || !caughtUp(now)) return;

    if (view_.phase == TPhase::LoadOver || view_.phase == TPhase::RoundOver) {
        stir();
        if (!rules_.nextLoad()) rules_.nextRound();
        pump(now);
        return;
    }
    if (!clockOn_) {                       // the choice is open from now
        clockOn_ = true;
        clockAt_ = now;
        clockMs_ = 0;
        if (options_.timers) switch (view_.phase) {
        case TPhase::Grab: clockMs_ = kTakeMs; break;
        case TPhase::Turn: clockMs_ = kTurnMs; break;
        case TPhase::Steal: clockMs_ = kStealMs; break;
        case TPhase::Jam: clockMs_ = kJamMs; break;
        case TPhase::Aim: clockMs_ = kAimMs; break;
        default: break;
        }
        sendClock();
    }
    for (int i = 0; i < kPlayers; i++) {   // the action that was waiting
        Player& p = player_[i];
        if (!p.acting) continue;
        p.acting = false;
        if (p.act.moment != view_.moment || !perform(p.seat, p.act)) tell(i, writeNumber(Msg::Refused, p.act.moment));
        pump(now);
        return;
    }
    const uint32_t spent = now - clockAt_;
    const bool late = clockMs_ && spent >= clockMs_;
    bool acted = false;
    for (int s = 0; s < kSeats; s++) {
        if (!choosing(s)) continue;
        const int o = seatOwner(s);
        const bool away = o < 0 || (player_[o].peer < 0 && now - player_[o].awayAt >= kAwayPassMs);
        if (!late && !(away && spent >= kAwayPassMs)) continue;
        acted |= rules_.timeOut(s);
        if (view_.phase != TPhase::Grab) break;
    }
    if (acted) pump(now);
}

void Host::update(uint32_t now) {
    for (int i = 0; i < (int)std::size(peer_); i++)
        if (peer_[i].used && peer_[i].ch.dead(now)) drop(i, Reason::Silence, now);
    if (playing_) play(now);
    if (lobbyDirty_) {
        lobbyDirty_ = false;
        Lobby l;
        l.playing = playing_;
        l.paused = paused_;
        l.options = options_;
        for (int i = 0; i < kPlayers; i++) {
            const Player& p = player_[i];
            l.player[i] = {p.here, p.ready, p.peer >= 0, p.arrived, (int8_t)p.seat, p.name};
        }
        tellAll(l.write());
    }
    for (Peer& c : peer_) {
        Bytes out;
        while (c.used && c.ch.update(now, out)) cfg_.send(c.link, out.data(), out.size());
    }
}

} // namespace br::net
