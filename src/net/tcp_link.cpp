// Buckshot Roulette 3DS - playing over the internet (see tcp_link.h).
#include "net/tcp_link.h"

#include <cctype>
#include <cstdlib>

#include "net/channel.h"
#include "net/protocol.h"

namespace br::net {

bool splitAddress(const std::string& typed, int port, std::string& host, int& out) {
    std::string s;
    for (char c : typed) if (c != ' ') s += c;
    const size_t colon = s.find(':');
    host = s.substr(0, colon);
    out = port;
    if (colon != std::string::npos) {
        const std::string p = s.substr(colon + 1);
        if (p.empty() || p.size() > 5 || p.find_first_not_of("0123456789") != std::string::npos) return false;
        out = std::atoi(p.c_str());
    }
    if (host.empty() || host.size() > 100 || out < 1 || out > 65535) return false;
    for (unsigned char c : host) if (!std::isalnum(c) && c != '.' && c != '-') return false;
    return true;
}

bool relayAddress(const std::string& typed, std::string& host, int& port, bool& web) {
    std::string s;
    for (unsigned char c : typed) if (c != ' ') s += (char)std::tolower(c);
    web = false;
    for (const char* k : {"http://", "https://", "ws://", "wss://"})
        if (s.rfind(k, 0) == 0) { s.erase(0, std::string(k).size()); web = true; break; }
    while (!s.empty() && s.back() == '/') s.pop_back();
    const std::string name = s.substr(0, s.find(':'));
    for (const std::string k : {".workers.dev", ".koyeb.app"})
        web |= name.size() > k.size() && name.compare(name.size() - k.size(), k.size(), k) == 0;
    if (!splitAddress(s, web ? 80 : kRelayPort, host, port)) return false;
    web |= port == 80;
    return true;
}

std::string cleanCode(const std::string& typed) {
    std::string s;
    for (unsigned char c : typed) {
        if (c == '-' || c == ' ') continue;
        if (!std::isalnum(c)) return "";
        s += (char)std::toupper(c);
        if (s.back() == '0' || s.back() == '1' || s.back() == 'I' || s.back() == 'O') return "";
    }
    return s.size() == (size_t)kCodeLetters ? s : "";
}
std::string showCode(const std::string& c) { return c.size() == (size_t)kCodeLetters ? c.substr(0, kCodeLetters / 2) + "-" + c.substr(kCodeLetters / 2) : c; }

static Bytes frame(const uint8_t* d, size_t n) { return Bytes(d, d + n); }

// ----------------------------------------------------------------------------------------------------- direct
DirectHost::DirectHost(int port) {
    if (!door_.open(port)) { fail("COULDN'T OPEN THE TABLE"); return; }
    state_ = State::Open;
    address_ = ownAddress() + ":" + std::to_string(door_.port());
}

void DirectHost::update(uint32_t now) {
    if (state_ != State::Open) return;
    for (int fd; (fd = door_.accept()) >= 0;) {
        Tcp t;
        if (!t.adopt(fd) || guest_.size() >= (size_t)kMost) continue;   // (closes itself)
        t.update(now);
        guest_.emplace(next_++, Guest{std::move(t), now});
    }
    for (auto it = guest_.begin(); it != guest_.end();) {
        const int link = it->first;
        Tcp& t = it->second.tcp;
        t.update(now);
        Bytes f;
        for (int k = 0; k < 64 && t.next(f); k++) packet(link, f.data(), f.size());
        // somebody who isn't playing here, and connections nothing comes from
        const bool stranger = now - it->second.since > kStrangerMs && !known(link);
        const bool quiet = now - it->second.since > kQuietMs && now - t.heardAt() > kQuietMs;
        if (t.state() != Tcp::State::Closed && !stranger && !quiet) { ++it; continue; }
        it = guest_.erase(it);
        gone(link);
    }
}

void DirectHost::send(int link, const uint8_t* d, size_t n) {
    const auto it = guest_.find(link);
    if (it != guest_.end()) it->second.tcp.send(frame(d, n));
}

void DirectGuest::update(uint32_t now) {
    if (state_ == State::Failed) return;
    if (tcp_.state() == Tcp::State::Closed) {
        if (state_ == State::Open) { state_ = State::Down; tried_ = false; }
        if (tried_ && !was_) { fail("NO ANSWER FROM THAT ADDRESS"); return; }
        if (tried_ && now - triedAt_ < kRetryMs) return;
        tried_ = true;
        triedAt_ = now;
        if (!tcp_.connect(host_, port_, now) && !was_) { fail("NO SUCH ADDRESS"); return; }
    }
    tcp_.update(now);
    if (tcp_.state() == Tcp::State::Open) { state_ = State::Open; was_ = true; }
    Bytes f;
    for (int k = 0; k < 64 && tcp_.next(f); k++) packet(kHostLink, f.data(), f.size());
}
void DirectGuest::send(int, const uint8_t* d, size_t n) { if (state_ == State::Open) tcp_.send(frame(d, n)); }
void DirectGuest::restart(uint32_t) {
    tcp_.close();
    if (state_ == State::Open) { state_ = State::Down; tried_ = false; }
}

// ------------------------------------------------------------------------------------------------------ relay
static Bytes small(char kind) { return {(uint8_t)kind}; }
static Bytes about(char kind, int link) {
    Writer w;
    w.u8((uint8_t)kind);
    w.u16((unsigned)link);
    return w.b;
}
static Bytes carry(int link, const uint8_t* d, size_t n) {
    Writer w;
    w.u8('D');
    w.u16((unsigned)link);
    w.raw(d, n);
    return w.b;
}
static const char* refusal(RelayNo no) {
    switch (no) {
    case RelayNo::NoTable: return "NO TABLE HAS THAT CODE";
    case RelayNo::Full: return "THE TABLE IS FULL";
    case RelayNo::Version: return "THE SERVER HAS ANOTHER VERSION";
    case RelayNo::HostAway: return "THE HOST IS AWAY";
    default: return "THE SERVER IS BUSY";
    }
}

void RelayHost::announce(const Table& t) {
    if (state_ != State::Open) return;
    Writer w;
    w.u8('T');
    w.u8((unsigned)t.players);
    w.u8((unsigned)t.limit);
    w.u8(t.playing);
    w.u8(t.listed);
    w.u8(kVersion);
    w.str(t.name.substr(0, kMaxName));
    if (w.b == about_) return;
    about_ = w.b;
    tcp_.send(w.b);
}

void RelayHost::lost(uint32_t now) {
    tcp_.close();
    about_.clear();
    std::map<int, uint32_t> was;
    was.swap(guest_);
    for (const auto& [link, at] : was) gone(link);   // the relay closes theirs; they come back by themselves
    if (state_ == State::Open) { state_ = State::Down; downAt_ = now; }
}

void RelayHost::update(uint32_t now) {
    if (state_ == State::Failed) return;
    if (tcp_.state() == Tcp::State::Closed) {
        if (state_ == State::Open) lost(now);
        if (tried_ && code_.empty()) { fail("THE SERVER DOESN'T ANSWER"); return; }
        if (!code_.empty() && now - downAt_ > 60000) { fail("THE SERVER DOESN'T ANSWER"); return; }
        if (tried_ && now - triedAt_ < kRetryMs) return;
        tried_ = true;
        triedAt_ = beatAt_ = now;
        if (!tcp_.connect(host_, port_, now, web_)) { if (code_.empty()) fail("NO SUCH SERVER"); return; }
        Writer w;
        w.u8('H');
        w.u8(kRelayVersion);
        if (!code_.empty()) { w.raw((const uint8_t*)code_.data(), code_.size()); w.raw(key_.data(), key_.size()); }
        tcp_.send(w.b);
    }
    tcp_.update(now);
    Bytes f;
    for (int k = 0; k < 256 && tcp_.next(f); k++) {
        Reader r(f);
        const char kind = (char)r.u8();
        if (kind == 'R') {
            const Bytes c = r.raw(kCodeLetters), key = r.raw(kKeyBytes);
            if (!r.done()) continue;
            code_.assign(c.begin(), c.end());
            key_ = key;
            address_ = showCode(code_);
            state_ = State::Open;
        } else if (kind == 'E') { fail(refusal((RelayNo)r.u8())); tcp_.close(); return; }
        else if (kind == 'J') { const int link = r.u16(); if (r.done() && link > kHostLink) guest_[link] = now; }
        else if (kind == 'L') { const int link = r.u16(); if (r.done() && guest_.erase(link)) gone(link); }
        else if (kind == 'D') { const int link = r.u16(); if (r.ok && guest_.count(link)) packet(link, r.p, r.left()); }
    }
    for (auto it = guest_.begin(); it != guest_.end();) {
        const int link = it->first;
        if (now - it->second <= kStrangerMs || known(link)) { ++it; continue; }
        tcp_.send(about('X', link));
        it = guest_.erase(it);
    }
    if (now - beatAt_ >= kBeatMs) { beatAt_ = now; tcp_.send(small('P')); }
    if (tcp_.state() == Tcp::State::Open && now - tcp_.heardAt() > kSilentMs) lost(now);   // (it answers each P)
}
void RelayHost::send(int link, const uint8_t* d, size_t n) {
    if (state_ == State::Open && guest_.count(link)) tcp_.send(carry(link, d, n));
}

void RelayGuest::update(uint32_t now) {
    if (state_ == State::Failed) return;
    if (tcp_.state() == Tcp::State::Closed) {
        if (state_ == State::Open) { state_ = State::Down; tried_ = false; }
        if (tried_ && !was_) { fail("THE SERVER DOESN'T ANSWER"); return; }
        if (tried_ && now - triedAt_ < kRetryMs) return;
        tried_ = true;
        triedAt_ = now;
        if (!tcp_.connect(host_, port_, now, web_)) { if (!was_) fail("NO SUCH SERVER"); return; }
        Writer w;
        w.u8('G');
        w.u8(kRelayVersion);
        w.raw((const uint8_t*)code_.data(), code_.size());
        tcp_.send(w.b);
    }
    tcp_.update(now);
    Bytes f;
    for (int k = 0; k < 256 && tcp_.next(f); k++) {
        Reader r(f);
        const char kind = (char)r.u8();
        if (kind == 'O') { state_ = State::Open; was_ = true; }
        else if (kind == 'E') {
            const RelayNo no = (RelayNo)r.u8();
            tcp_.close();
            // back in the middle of a match, the host may be on its way back too
            if (!was_ || (no != RelayNo::HostAway && no != RelayNo::Busy)) fail(refusal(no));
            return;
        } else if (kind == 'D') { r.u16(); if (r.ok) packet(kHostLink, r.p, r.left()); }
    }
}
void RelayGuest::send(int, const uint8_t* d, size_t n) { if (state_ == State::Open) tcp_.send(carry(0, d, n)); }
void RelayGuest::restart(uint32_t) {
    tcp_.close();
    if (state_ == State::Open) { state_ = State::Down; tried_ = false; }
}

void RelayList::update(uint32_t now) {
    if (!trouble_.empty()) return;
    if (tcp_.state() == Tcp::State::Closed) {
        if (tried_ && !answered_) { trouble_ = "THE SERVER DOESN'T ANSWER"; return; }
        if (tried_ && now - triedAt_ < kRetryMs) return;
        tried_ = true;
        triedAt_ = askedAt_ = now;
        if (!tcp_.connect(host_, port_, now, web_)) { if (!answered_) trouble_ = "NO SUCH SERVER"; return; }
        tcp_.send({(uint8_t)'L', kRelayVersion});
    }
    tcp_.update(now);
    if (tcp_.state() == Tcp::State::Open && now - askedAt_ > kAgainMs) { askedAt_ = now; tcp_.send(small('L')); }
    Bytes f;
    for (int k = 0; k < 16 && tcp_.next(f); k++) {
        Reader r(f);
        const char kind = (char)r.u8();
        if (kind == 'E') { trouble_ = refusal((RelayNo)r.u8()); tcp_.close(); return; }
        if (kind != 'T') continue;
        std::vector<Row> rows(r.u8());
        for (Row& q : rows) {
            const Bytes c = r.raw(kCodeLetters);
            q.code = cleanCode(std::string(c.begin(), c.end()));
            q.players = r.u8();
            q.limit = r.u8();
            q.playing = r.flag();
            q.version = r.u8();
            q.name = cleanName(r.str(kMaxName));
            if (q.code.empty()) r.ok = false;
        }
        if (!r.done()) continue;
        rows_ = std::move(rows);
        answered_ = true;
    }
}

} // namespace br::net
