// Buckshot Roulette 3DS - multiplayer messages (see protocol.h).
#include "net/protocol.h"

#include <algorithm>

namespace br::net {

using namespace game;

static Writer start(Msg t) { Writer w; w.u8((unsigned)t); return w; }

// -1 (nobody) or a seat
static int8_t getSeat(Reader& r) {
    const int8_t s = r.i8();
    if (s < -1 || s >= kSeats) { r.ok = false; return -1; }
    return s;
}
static Item getItem(Reader& r) { return (Item)r.below(kTableItemCount); }

Bytes writeSmall(Msg type) { return start(type).b; }
Bytes writeByte(Msg type, uint8_t v) { Writer w = start(type); w.u8(v); return w.b; }
Bytes writeNumber(Msg type, uint32_t v) { Writer w = start(type); w.u32(v); return w.b; }

// ---------------------------------------------------------------------------------- player to host
Bytes Hello::write() const {
    Writer w = start(Msg::Hello);
    w.str(name);
    w.u64(token);
    return w.b;
}
bool Hello::read(Reader& r, Hello& m) {
    m.name = r.str(kMaxName);
    m.token = r.u64();
    return r.done();
}

Bytes Act::write() const {
    Writer w = start(Msg::Act);
    w.u8((unsigned)kind);
    w.u16(moment);
    w.u8(seat);
    w.u8(slot);
    return w.b;
}
bool Act::read(Reader& r, Act& m) {
    m.kind = (ActKind)r.below((unsigned)ActKind::Count);
    m.moment = r.u16();
    m.seat = r.below(kSeats);
    m.slot = r.below(kGridSlots);
    return r.done();
}

void Options::put(Writer& w) const {
    w.u8(timers);
    w.u8(limit);
    w.u8(table.rounds);
    w.u8(table.skipIntro);
    for (const auto& round : table.round) {
        w.i8(round.health);
        for (const ItemLimit& l : round.items) { w.u8(l.on); w.u8(l.perPlayer); w.u8(l.onTable); }
        for (const auto& l : round.loads) { w.i8(l.lives); w.i8(l.blanks); w.i8(l.items); }
    }
}
bool Options::get(Reader& r, Options& o) {
    o.timers = r.flag();
    o.limit = r.u8();
    if (o.limit < 2 || o.limit > kPlayers) r.ok = false;
    o.table.rounds = r.u8();
    o.table.skipIntro = r.flag();
    for (auto& round : o.table.round) {
        round.health = r.i8();
        for (ItemLimit& l : round.items) { l.on = r.flag(); l.perPlayer = r.u8(); l.onTable = r.u8(); }
        for (auto& l : round.loads) { l.lives = r.i8(); l.blanks = r.i8(); l.items = r.i8(); }
    }
    o.table.sanitize();
    return r.ok;
}
Bytes Options::write() const { Writer w = start(Msg::Options); put(w); return w.b; }

// ---------------------------------------------------------------------------------- host to player
Bytes Welcome::write() const {
    Writer w = start(Msg::Welcome);
    w.u8(player);
    w.u64(token);
    return w.b;
}
bool Welcome::read(Reader& r, Welcome& m) {
    m.player = r.below(kPlayers);
    m.token = r.u64();
    return r.done();
}

Bytes Lobby::write() const {
    Writer w = start(Msg::Lobby);
    w.u8(playing);
    w.u8(paused);
    options.put(w);
    for (const Player& p : player) {
        w.u8(p.here);
        if (!p.here) continue;
        w.u8(p.ready);
        w.u8(p.connected);
        w.u8(p.arrived);
        w.i8(p.seat);
        w.str(p.name);
    }
    return w.b;
}
bool Lobby::read(Reader& r, Lobby& m) {
    m.playing = r.flag();
    m.paused = r.flag();
    if (!Options::get(r, m.options)) return false;
    for (Player& p : m.player) {
        p = {};
        p.here = r.flag();
        if (!p.here) continue;
        p.ready = r.flag();
        p.connected = r.flag();
        p.arrived = r.flag();
        p.seat = getSeat(r);
        p.name = cleanName(r.str(kMaxName));
    }
    return r.done();
}

Bytes Clock::write() const { Writer w = start(Msg::Clock); w.u16(tenths); return w.b; }
bool Clock::read(Reader& r, Clock& m) { m.tenths = r.u16(); return r.done(); }

Bytes Results::write() const {
    Writer w = start(Msg::Results);
    for (int8_t s : title) w.i8(s);
    for (uint32_t c : cash) w.u32(c);
    return w.b;
}
bool Results::read(Reader& r, Results& m) {
    for (int8_t& s : m.title) s = getSeat(r);
    for (uint32_t& c : m.cash) c = r.u32();
    return r.done();
}

Bytes writeEvent(uint32_t no, const TableEvent& e) {
    Writer w = start(Msg::Event);
    w.u32(no);
    w.u8((unsigned)e.type);
    w.i8(e.seat);
    w.i8(e.target);
    w.u8((unsigned)e.item);
    w.u8((unsigned)e.shell | (e.hidden ? 2 : 0));
    w.u32((uint32_t)e.a);
    w.i8(e.b);
    return w.b;
}
bool readEvent(Reader& r, uint32_t& no, TableEvent& e) {
    no = r.u32();
    e.type = (TEv)r.below((unsigned)TEv::MatchEnded + 1);
    e.seat = getSeat(r);
    e.target = getSeat(r);
    e.item = getItem(r);
    const uint8_t f = r.below(4);
    e.shell = (Shell)(f & 1);
    e.hidden = f & 2;
    e.a = (int32_t)r.u32();
    e.b = r.i8();
    return r.done();
}

Bytes writeSnapshot(const TableView& v) {
    Writer w = start(Msg::Snapshot);
    w.u32(v.no);
    w.u16(v.moment);
    w.u8((unsigned)v.phase);
    w.i8(v.turn);
    w.i8(v.winner);
    for (unsigned n : {v.round, v.maxHp, v.lives, v.blanks, v.shellsLeft}) w.u8(n);
    w.u8(v.clockwise);
    w.u8(v.sawed);
    for (const TableView::Seat& s : v.seat) {
        w.u8(s.present);
        w.u8(s.jammed);
        w.u8(s.taking);
        w.u8(s.hp);
        w.u8((unsigned)s.held);
        for (Item it : s.items) w.u8((unsigned)it);
    }
    return w.b;
}
bool readSnapshot(Reader& r, TableView& v) {
    v.no = r.u32();
    v.moment = r.u16();
    v.phase = (TPhase)r.below((unsigned)TPhase::MatchOver + 1);
    v.turn = getSeat(r);
    v.winner = getSeat(r);
    v.round = r.below(kTableRounds);
    v.maxHp = r.below(kMaxTableHealth + 1);
    v.lives = r.below(kMaxShells + 1);
    v.blanks = r.below(kMaxShells + 1);
    v.shellsLeft = r.below(kMaxShells + 1);
    v.clockwise = r.flag();
    v.sawed = r.flag();
    for (TableView::Seat& s : v.seat) {
        s.present = r.flag();
        s.jammed = r.flag();
        s.taking = r.flag();
        s.hp = r.below(kMaxTableHealth + 1);
        s.held = getItem(r);
        for (Item& it : s.items) it = getItem(r);
    }
    return r.done();
}

std::string cleanName(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = (uint8_t)s[i];
        const size_t n = c < 0x80 ? 1 : (c >= 0xC2 && c < 0xE0) ? 2 : (c & 0xF0) == 0xE0 ? 3 : 0;   // the console's fonts end at U+FFFF
        bool good = n && i + n <= s.size();
        uint32_t u = n == 1 ? c : n == 2 ? c & 0x1F : c & 0x0F;
        for (size_t k = 1; good && k < n; k++) {
            good = ((uint8_t)s[i + k] & 0xC0) == 0x80;
            u = u << 6 | ((uint8_t)s[i + k] & 0x3F);
        }
        if (!good) { i++; continue; }
        const bool show = u >= 0x20 && !(u >= 0x7F && u < 0xA0) && !(n == 3 && u < 0x800) && !(u >= 0xD800 && u < 0xE000) &&
                          !(u >= 0x200B && u <= 0x200F) && !(u >= 0x2028 && u <= 0x202E) && !(u >= 0x2066 && u <= 0x2069) && u < 0xFFF0;
        if (show && out.size() + n <= kMaxName) out.append(s, i, n);
        i += n;
    }
    const size_t a = out.find_first_not_of(' ');
    return a == std::string::npos ? std::string() : out.substr(a, out.find_last_not_of(' ') - a + 1);
}

} // namespace br::net
