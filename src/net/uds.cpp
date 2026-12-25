// Buckshot Roulette 3DS - local wireless (see uds.h).
#include "net/uds.h"

#include <algorithm>
#include <cstdlib>
#include <malloc.h>

#include "net/channel.h"
#include "net/protocol.h"

namespace br::net {

// Tells our networks from other games' (the title's own unique id is in it).
constexpr u32 kCommId = 0x0B7D5300;
constexpr u8 kDataChannel = 1;
constexpr u32 kReceive = 0x7000, kShared = 0x8000;   // room for ~20 full frames between two polls
static const char kPass[] = "br3ds local play 1";
constexpr u32 kIsHost = 6, kIsGuest = 9;             // udsConnectionStatus::status

static std::vector<uint8_t> pack(const Beacon& b) {
    Writer w;
    w.u16(kMagic);
    w.u8(b.version);
    w.u8(b.kind);
    w.u8(b.players);
    w.u8(b.playing);
    w.str(b.name);
    w.u8(b.limit);
    return w.b;
}

static bool unpack(const uint8_t* p, size_t n, Beacon& b) {
    Reader r(p, n);
    if (r.u16() != kMagic) return false;
    b.version = r.u8();
    b.kind = (Beacon::Kind)r.u8();
    b.players = r.u8();
    b.playing = r.u8() != 0;
    b.name = cleanName(r.str(kMaxName));
    if (!r.ok) return false;
    const uint8_t limit = r.u8();          // (version 3 had none; a later version may add more)
    b.limit = r.ok && limit >= 2 && limit <= kPlayers ? limit : kPlayers;
    return true;
}

Result Wireless::init() {
    if (ready_) return 0;
    const Result r = udsInit(kShared, nullptr);
    ready_ = R_SUCCEEDED(r);
    buf_.resize(UDS_DATAFRAME_MAXSIZE);
    return stats.lastError = r;
}

void Wireless::exit() {
    close();
    if (ready_) udsExit();
    ready_ = false;
}

Result Wireless::open(const Beacon& b) {
    close();
    udsNetworkStruct net;
    udsGenerateDefaultNetworkStruct(&net, kCommId, 0, kPlayers);
    Result r = udsCreateNetwork(&net, kPass, sizeof kPass, &bind_, kDataChannel, kReceive);
    if (R_FAILED(r)) return stats.lastError = r;
    role_ = Role::Host;
    nodes_ = 1;
    beacon_ = b;
    const auto data = pack(b);
    r = udsSetApplicationData(data.data(), data.size());
    if (R_FAILED(r)) { close(); return stats.lastError = r; }
    return 0;
}

void Wireless::announce(const Beacon& b) {
    if (role_ != Role::Host || b == beacon_) return;
    beacon_ = b;
    const auto data = pack(b);
    const Result r = udsSetApplicationData(data.data(), data.size());
    if (R_FAILED(r)) stats.lastError = r;
}

std::vector<Wireless::Found> Wireless::scan(Result* why) {
    std::vector<Found> out;
    if (role_ != Role::None) return out;
    constexpr size_t kSize = 0x4000;
    u8* tmp = (u8*)std::calloc(1, kSize);
    if (!tmp) return out;
    udsNetworkScanInfo* nets = nullptr;
    size_t n = 0;
    const Result r = udsScanBeacons(tmp, kSize, &nets, &n, kCommId, 0, nullptr, false);
    if (why) *why = r;
    if (R_FAILED(r)) stats.lastError = r;
    else for (size_t i = 0; i < n; i++) {
        u8 data[0xC8];
        size_t size = 0;
        Found f;
        f.net = nets[i].network;
        if (R_SUCCEEDED(udsGetNetworkStructApplicationData(&f.net, data, sizeof data, &size)) && size <= sizeof data &&
            unpack(data, size, f.beacon))
            out.push_back(f);
    }
    std::free(nets);
    std::free(tmp);
    return out;
}

Result Wireless::join(const Found& f) {
    close();
    const Result r = udsConnectNetwork(&f.net, kPass, sizeof kPass, &bind_, UDS_BROADCAST_NETWORKNODEID, UDSCONTYPE_Client,
                                       kDataChannel, kReceive);
    if (R_FAILED(r)) return stats.lastError = r;
    role_ = Role::Guest;
    nodes_ = 1;
    return 0;
}

void Wireless::close() {
    if (role_ == Role::None) return;
    if (role_ == Role::Host) udsDestroyNetwork();
    else udsDisconnectNetwork();
    udsUnbind(&bind_);
    role_ = Role::None;
    nodes_ = 0;
}

bool Wireless::linked() {
    if (role_ == Role::None) return false;
    udsConnectionStatus st;
    if (R_FAILED(udsGetConnectionStatus(&st))) return false;
    return st.status == (role_ == Role::Host ? kIsHost : kIsGuest);
}

void Wireless::send(int link, const uint8_t* data, size_t size) {
    if (role_ == Role::None || link < 1 || link > UDS_MAXNODES || size > UDS_DATAFRAME_MAXSIZE) return;
    const u64 t0 = svcGetSystemTick();
    const Result r = udsSendTo((u16)link, kDataChannel, UDS_SENDFLAG_Default, data, size);
    stats.slowestSendMs = std::max(stats.slowestSendMs, (float)((svcGetSystemTick() - t0) / CPU_TICKS_PER_MSEC));
    stats.sent++;
    stats.bytesOut += size;
    if (R_FAILED(r)) {                     // as good as lost: it will be sent again
        stats.sendFailed++;
        if ((u32)r != 0xC86113F0) stats.lastError = r;   // that one is only "busy"
    }
}

void Wireless::poll(const std::function<void(int, const uint8_t*, size_t)>& packet, const std::function<void(int)>& gone) {
    for (int k = 0; k < 64 && role_ != Role::None; k++) {
        size_t size = 0;
        u16 from = 0;
        const Result r = udsPullPacket(&bind_, buf_.data(), buf_.size(), &size, &from);
        if (R_FAILED(r)) { stats.lastError = r; break; }
        if (!size) break;
        stats.received++;
        stats.bytesIn += size;
        packet(from, buf_.data(), size);
    }
    if (role_ != Role::Host) return;
    udsConnectionStatus st;
    if (R_FAILED(udsGetConnectionStatus(&st))) return;
    const u16 left = nodes_ & ~st.node_bitmask;
    nodes_ = st.node_bitmask;
    for (int i = 1; i < 16; i++) if (left >> i & 1) gone(i + 1);
}

} // namespace br::net
