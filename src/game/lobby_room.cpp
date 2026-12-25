#include "game/lobby_room.h"

#include <algorithm>

namespace br::game {
using net::Client;
using Ask = Lobby::Ask;
using Way = Lobby::Way;
using Place = Lobby::Place;

void LobbyRoom::begin(std::unique_ptr<TableSession> s) {
    closing_.reset();
    session_ = std::move(s);
    fresh_ = true;
    page_.note.clear();
    if (looking_) { doors_.stop(); looking_ = false; }
}

void LobbyRoom::leave(uint32_t now, const std::string& why) {
    if (session_) {
        session_->leave(now);
        closing_ = std::move(session_);                  // it still has to say so
        closeAt_ = now;
    }
    page_.note = why;
}

void LobbyRoom::end(uint32_t now) {
    if (looking_) { doors_.stop(); looking_ = false; }
    leave(now);
    refresh();
}

void LobbyRoom::take(const Lobby::Request& r, uint32_t now) {
    std::string why, text;
    TableSession* s = session_.get();
    switch (r.what) {
    case Ask::Host: {
        if (s) break;
        closing_.reset();                                // (the wireless can only do one thing)
        LinkPtr link;
        if (page_.way == Way::Online && page_.server.empty()) {
            take({Ask::Server}, now);
            if (page_.server.empty()) break;
        }
        if (page_.way != Way::Bots && !(link = doors_.host(page_.way, page_.server, why))) { page_.note = why; break; }
        begin(TableSession::host(random_, page_.way == Way::Bots ? "YOU" : name_, page_.way == Way::Bots ? 3 : 0, std::move(link), now));
        take({Ask::Settings}, now);
        break;
    }
    case Ask::Join: {
        if (s) break;
        closing_.reset();
        if (page_.way == Way::Wireless) {
            looking_ = doors_.look(page_.way, "", why);
            if (!looking_) { page_.page = Lobby::Page::Home; page_.note = why; }
            break;
        }
        if (page_.way == Way::Online && page_.server.empty()) {
            take({Ask::Server}, now);
            if (page_.server.empty()) break;
        }
        const bool online = page_.way == Way::Online;
        text = online ? lastCode : lastAddress;
        if (!doors_.type(online ? Typed::Code : Typed::Address, text) || text.empty()) break;
        (online ? lastCode : lastAddress) = text;
        doors_.changed();
        LinkPtr link = doors_.join(page_.way, text, page_.server, why);
        if (!link) { page_.note = why; break; }
        begin(TableSession::join(random_, name_, std::move(link)));
        break;
    }
    case Ask::Find:
        if (s || looking_) break;
        closing_.reset();
        if (page_.server.empty()) take({Ask::Server}, now);
        looking_ = !page_.server.empty() && doors_.look(page_.way, page_.server, why);
        if (!looking_) { page_.page = Lobby::Page::Home; page_.note = why; }
        break;
    case Ask::Table: {
        if (s || !looking_) break;
        LinkPtr link = doors_.joinNearby(r.n, why);
        if (!link) { page_.note = why; break; }
        begin(TableSession::join(random_, name_, std::move(link)));
        break;
    }
    case Ask::Server:
        text = page_.server;
        if (doors_.type(Typed::Server, text)) { page_.server = text; doors_.changed(); }
        break;
    case Ask::Leave:
        if (looking_) { doors_.stop(); looking_ = false; }
        leave(now);
        break;
    case Ask::Ready:
        if (s && !s->hosting() && s->me().me() >= 0) s->me().ready(!s->me().lobby().player[s->me().me()].ready);
        break;
    case Ask::Start: if (s && s->canStart()) s->me().start(); break;
    case Ask::Kick: if (s) s->kick(r.n); break;
    case Ask::AddBot: if (s) s->addBot(now); break;
    case Ask::Settings:
        if (s && s->hosting()) {
            net::Options o;
            o.timers = page_.timers;
            o.limit = (uint8_t)page_.limit;
            o.table = page_.saved;
            s->options(o);
            s->listed(page_.way == Way::Online && !page_.friendsOnly);
        }
        break;
    case Ask::None: break;
    }
}

void LobbyRoom::entered() {
    fresh_ = false;
    page_.starting = false;
}

void LobbyRoom::update(uint32_t now) {
    std::vector<Lobby::Request> todo;
    todo.swap(page_.requests);
    for (const auto& r : todo) take(r, now);
    if (closing_) {
        closing_->update(now);
        if (now - closeAt_ > 600) closing_.reset();
    }
    if (looking_ && doors_.looked) if (const std::string w = doors_.looked().trouble; !w.empty()) {
        doors_.stop();
        looking_ = false;
        page_.page = Lobby::Page::Home;
        page_.note = w;
    }
    if (session_) {
        session_->update(now);
        if (session_->me().state() == Client::State::Lobby) fresh_ = true;
        if (const char* why = session_->over()) { const std::string w = why; leave(now, w); }
    }
    refresh();
}

void LobbyRoom::refresh() {
    Lobby& p = page_;
    const Place was = p.place;
    const int before = p.count();
    const bool could = p.canStart;
    const TableSession* s = session_.get();
    for (auto& q : p.player) q = {};
    p.canStart = p.starting = false;
    p.address.clear();
    p.tables.clear();
    p.me = 0;
    if (looking_) p.tables = doors_.nearby();
    p.searching = looking_ && doors_.looked && !doors_.looked().answered;
    if (!s) {
        p.place = Place::Nowhere;
        switch (p.way) {
        case Way::Wireless: p.status = p.page == Lobby::Page::Nearby ? "LOOKING FOR TABLES NEARBY ..." : "WITH OTHER CONSOLES IN THE SAME ROOM"; break;
        case Way::Online: p.status = p.searching ? "SEARCHING FOR LOBBIES ..." : "OVER THE INTERNET. NOT ENCRYPTED."; break;
        case Way::Direct: p.status = "STRAIGHT TO THE HOST. NOT ENCRYPTED."; break;
        default: p.status = "THIS CONSOLE ONLY: THE OTHER PLAYERS ARE BOTS"; break;
        }
    } else {
        const Client& c = s->me();
        const bool in = c.state() == Client::State::Lobby || c.state() == Client::State::Match;
        const bool open = !s->link() || s->link()->state() != net::Link::State::Opening;
        p.place = !in || !open ? Place::Opening : s->hosting() ? Place::Hosting : Place::Guest;
        if (in) {
            const net::Lobby& l = c.lobby();
            for (int i = 0; i < Lobby::kPlayers; i++)
                if (l.player[i].here) p.player[i] = {true, l.player[i].ready, s->isBot(i), l.player[i].connected, l.player[i].name};
            p.me = std::max(0, c.me());
            p.hosts = l.options.table;
            p.hostsTimers = l.options.timers;
            if (!s->hosting()) p.limit = l.options.limit;
            p.canStart = s->canStart() && open;
        }
        p.starting = c.state() == Client::State::Match && fresh_;
        const bool playing = c.state() == Client::State::Match && !fresh_;
        if (p.place == Place::Opening) p.status = s->hosting() ? "OPENING THE TABLE ..." : "CONNECTING ...";
        else if (s->away()) p.status = "THE CONNECTION BROKE. COMING BACK ...";
        else if (playing) p.status = "THE OTHERS ARE STILL AT THE TABLE ...";
        else if (p.place == Place::Guest) p.status = p.player[p.me].ready ? "WAITING FOR THE HOST TO START" : "PRESS READY WHEN YOU ARE";
        else if (s->link()) {
            p.address = s->link()->address();
            if (s->link()->state() == net::Link::State::Down) p.status = "THE CONNECTION BROKE. COMING BACK ...";
            else if (p.count() > 1 && !p.canStart && open) p.status = "WAITING FOR EVERYBODY TO BE READY";
            else p.status = p.way == Way::Wireless ? "CONSOLES NEARBY CAN JOIN NOW" : p.way == Way::Online ? (p.friendsOnly ? "THE OTHERS JOIN WITH THIS CODE" : "THE LOBBY IS PUBLIC: ANYBODY CAN JOIN") : "THE OTHERS JOIN WITH THIS ADDRESS";
        } else p.status = "THIS CONSOLE ONLY: THE OTHER PLAYERS ARE BOTS";
    }
    if (p.count() != before) p.stir = true;
    if (p.place != was && p.page == Lobby::Page::Home) p.cursor = -1;                       // to where it begins there
    if (p.canStart && !could && p.way == Way::Bots && p.page == Lobby::Page::Home) p.cursor = Lobby::Start;   // nobody else to wait for
    p.settle();
}

} // namespace br::game
