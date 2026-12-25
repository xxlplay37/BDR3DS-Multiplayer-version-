#include "game/table_session.h"

#include <algorithm>

namespace br::game {
using net::Client;
using net::Link;

std::unique_ptr<TableSession> TableSession::host(Random random, const std::string& name, int bots, std::unique_ptr<Link> link, uint32_t now) {
    std::unique_ptr<TableSession> t(new TableSession(random));
    TableSession* s = t.get();
    s->name_ = name;
    s->now_ = now;
    s->link_ = std::move(link);
    s->host_ = std::make_unique<net::Host>(net::Host::Config{[s](int l, const uint8_t* d, size_t n) { s->toGuest(l, d, n); }, random});
    s->me_ = std::make_unique<Client>(Client::Config{
        [s](const uint8_t* d, size_t n) { s->air_.push_back({net::kLocalLink, true, net::Bytes(d, d + n)}); }, random});
    s->me_->join(name, now);
    if (s->link_) {
        s->link_->packet = [s](int l, const uint8_t* d, size_t n) { if (l > net::kHostLink) s->host_->packet(l, d, n, s->now_); };
        s->link_->gone = [s](int l) { s->host_->linkLost(l, s->now_); };
        s->link_->known = [s](int l) { return s->host_->knows(l); };
    }
    for (int i = 0; i < bots; i++) s->addBot(now);
    return t;
}

std::unique_ptr<TableSession> TableSession::join(Random random, const std::string& name, std::unique_ptr<Link> link) {
    std::unique_ptr<TableSession> t(new TableSession(random));
    TableSession* s = t.get();
    s->name_ = name;
    s->link_ = std::move(link);
    s->me_ = std::make_unique<Client>(Client::Config{[s](const uint8_t* d, size_t n) { s->link_->send(net::kHostLink, d, n); }, random});
    s->link_->packet = [s](int l, const uint8_t* d, size_t n) { if (l == net::kHostLink) s->me_->packet(d, n, s->now_); };
    s->link_->gone = [](int) {};
    s->link_->known = [](int) { return true; };
    return t;
}

void TableSession::toGuest(int l, const uint8_t* d, size_t n) {
    if (l <= net::kLocalLink) air_.push_back({l, false, net::Bytes(d, d + n)});
    else if (link_) link_->send(l, d, n);
}

void TableSession::deliver(uint32_t now) {
    for (size_t n = air_.size(); n > 0; n--) {   // what is sent meanwhile goes next time
        Packet p = std::move(air_.front());
        air_.pop_front();
        if (p.toHost) host_->packet(p.link, p.data.data(), p.data.size(), now);
        else if (p.link == net::kLocalLink) me_->packet(p.data.data(), p.data.size(), now);
        else for (Bot& b : bot_) if (b.link == p.link) b.c->packet(p.data.data(), p.data.size(), now);
    }
}

bool TableSession::addBot(uint32_t now) {
    if (!host_ || host_->playing()) return false;
    // the lobby's list, or before there is one: only bots so far
    int here = 1 + (int)bot_.size();
    if (me_->state() == Client::State::Lobby) {
        int listed = 0;
        for (const auto& p : me_->lobby().player) listed += p.here;
        here = std::max(here, listed);
    }
    if (here >= options_.limit) return false;
    static const char* const kNames[] = {"BOT ONE", "BOT TWO", "BOT THREE"};
    const char* name = kNames[0];
    for (const char* k : kNames) {               // the first that is free
        bool used = false;
        for (const Bot& b : bot_) used |= b.mind.name == k;
        if (!used) { name = k; break; }
    }
    Bot& b = bot_.emplace_back();
    b.link = kBotLinks - botsMade_++;
    b.mind.name = name;
    b.c = std::make_unique<Client>(Client::Config{
        [this, l = b.link](const uint8_t* d, size_t n) { air_.push_back({l, true, net::Bytes(d, d + n)}); }, random_});
    b.c->join(name, now);
    return true;
}

bool TableSession::isBot(int player) const {
    for (const Bot& b : bot_) if (b.c->me() == player) return true;
    return false;
}

void TableSession::options(const net::Options& o) {
    options_ = o;
    optionsDue_ = true;
}

bool TableSession::canStart() const {
    if (!host_ || me_->state() != Client::State::Lobby || optionsDue_) return false;
    if (me_->lobby().options.write() != options_.write()) return false;
    int here = 0, ready = 0;
    for (const auto& p : me_->lobby().player) { here += p.here; ready += p.here && p.ready; }
    return here >= 2 && ready == here;
}

std::array<std::string, kSeats> TableSession::names() const {
    std::array<std::string, kSeats> out;
    for (const auto& p : me_->lobby().player) if (p.here && p.seat >= 0 && p.seat < kSeats) out[p.seat] = p.name;
    return out;
}

void TableSession::think(Bot& b, uint32_t now) {
    Client& c = *b.c;
    if (c.state() == Client::State::Lobby && c.me() >= 0 && !c.lobby().player[c.me()].ready) {
        if (!b.askedAt || now - b.askedAt > 500) { b.askedAt = now | 1; c.ready(true); }
        b.thinking = false;
        return;
    }
    if (c.state() != Client::State::Match) { b.thinking = false; return; }
    if (c.jumped()) { c.arrived(); c.finished(); b.thinking = false; return; }
    TableEvent e;
    while (c.next(e)) {
        if (e.type == TEv::GrabStarted && e.seat == c.seat()) b.grabbing = true;   // the box isn't on the table yet
        b.mind.see(e, c.seat());
        c.finished();
    }
    if (c.refused()) b.thinking = false;
    if (!c.canAct()) { b.thinking = false; return; }
    if (!b.thinking) {
        b.thinking = true;
        const bool grab = c.view().phase == TPhase::Grab;
        const int ms = b.grabbing ? dice_.range(1700, 2600) : grab ? dice_.range(450, 1100) : dice_.range(900, 2200);
        b.grabbing = false;
        b.thinkAt = now + (uint32_t)(ms / haste);
        return;
    }
    if ((int32_t)(now - b.thinkAt) < 0) return;
    b.thinking = false;
    b.mind.choose(c, dice_);
}

void TableSession::update(uint32_t now) {
    now_ = now;
    if (link_) {
        link_->update(now);
        if (!host_) {
            const bool open = link_->state() == Link::State::Open;
            if (open && me_->state() == Client::State::Off && !wasOpen_) me_->join(name_, now);
            if (isOpen_ && !open) me_->linkLost(now);
            isOpen_ = open;
            wasOpen_ |= open;
            // the connection stands, but nothing comes through it: start it over
            if (!open || !me_->reconnecting()) waits_ = false;
            else if (!waits_) { waits_ = true; backAt_ = now; }
            else if (now - backAt_ > 3000) { waits_ = false; link_->restart(now); }
        } else {
            Link::Table t;
            t.players = host_->players();
            t.limit = host_->limit();
            t.playing = host_->playing();
            t.name = name_;
            t.listed = listed_;
            link_->announce(t);
        }
    }
    if (host_) {
        deliver(now);
        host_->update(now);
    }
    me_->update(now);
    for (Bot& b : bot_) { b.c->update(now); think(b, now); }
    if (host_) bot_.erase(std::remove_if(bot_.begin(), bot_.end(), [](const Bot& b) { return b.c->state() == Client::State::Lost; }), bot_.end());
    if (optionsDue_ && me_->state() == Client::State::Lobby) { me_->options(options_); optionsDue_ = false; }
}

bool TableSession::away() const {
    return me_->reconnecting() || (link_ && link_->state() == Link::State::Down);
}

const char* TableSession::over() const {
    if (link_ && link_->state() == Link::State::Failed && !(host_ && host_->playing()))   // (a host goes on with whoever is left)
        return link_->trouble().c_str();
    if (me_->state() != Client::State::Lost) return nullptr;
    switch (me_->lostWhy()) {
    case net::Reason::Version: return "THE HOST HAS ANOTHER VERSION OF THE GAME";
    case net::Reason::Full: return "THE TABLE IS FULL";
    case net::Reason::Playing: return "THEY ARE ALREADY PLAYING";
    case net::Reason::Kicked: return "THE HOST SENT YOU AWAY";
    case net::Reason::Closed: return "THE HOST CLOSED THE TABLE";
    default: return "THE CONNECTION WAS LOST";
    }
}

void TableSession::leave(uint32_t now) {
    me_->leave(now);
}

} // namespace br::game
