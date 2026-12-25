// Buckshot Roulette 3DS - TCP connections (see tcp.h).
#include "net/tcp.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

#ifdef _WIN32
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#ifdef __3DS__
#include <3ds.h>
#include <malloc.h>
#endif

namespace br::net {

// ------------------------------------------------------------------------------------------- the system's sockets
#ifdef _WIN32
static bool again() { const int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
static void shut(int fd) { closesocket(fd); }
static bool noWait(int fd) { u_long on = 1; return ioctlsocket(fd, FIONBIO, &on) == 0; }
static int waitFor(int fd, short what) { WSAPOLLFD p{(SOCKET)fd, what, 0}; return WSAPoll(&p, 1, 0) > 0 ? p.revents : 0; }
#else
static bool again() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EALREADY || errno == EINTR; }
static void shut(int fd) { ::close(fd); }
static bool noWait(int fd) { const int f = fcntl(fd, F_GETFL, 0); return f >= 0 && fcntl(fd, F_SETFL, f | O_NONBLOCK) == 0; }
static int waitFor(int fd, short what) { pollfd p{fd, what, 0}; return ::poll(&p, 1, 0) > 0 ? p.revents : 0; }
#endif

#ifdef __3DS__
static u32* g_soc = nullptr;
bool internetInit(std::string* why) {
    if (g_soc) return true;
    constexpr size_t kSize = 0x40000;            // the service's buffers: turns are small
    u32 wifi = 0;
    if (R_SUCCEEDED(acInit())) { ACU_GetStatus(&wifi); acExit(); }
    if (wifi == 1) { if (why) *why = "NO INTERNET CONNECTION"; return false; }   // 1: not connected
    g_soc = (u32*)memalign(0x1000, kSize);
    if (g_soc && R_FAILED(socInit(g_soc, kSize))) { std::free(g_soc); g_soc = nullptr; }
    if (!g_soc && why) *why = "NO INTERNET CONNECTION";
    return g_soc != nullptr;
}
void internetExit() {
    if (!g_soc) return;
    socExit();
    std::free(g_soc);
    g_soc = nullptr;
}
std::string ownAddress() { in_addr a; a.s_addr = (in_addr_t)gethostid(); return inet_ntoa(a); }
#else
bool internetInit(std::string*) {
#ifdef _WIN32
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
#else
    return true;
#endif
}
void internetExit() {}
std::string ownAddress() { return "127.0.0.1"; }
#endif

// ------------------------------------------------------------------------------------------------ a connection
Tcp& Tcp::operator=(Tcp&& o) noexcept {
    if (this == &o) return *this;
    close();
    fd_ = std::exchange(o.fd_, -1);
    state_ = std::exchange(o.state_, State::Closed);
    in_ = std::move(o.in_);
    out_ = std::move(o.out_);
    taken_ = std::exchange(o.taken_, 0);
    since_ = o.since_;
    heardAt_ = o.heardAt_;
    found_ = std::move(o.found_);
    foundAt_ = o.foundAt_;
    web_ = o.web_;
    asked_ = o.asked_;
    request_ = std::move(o.request_);
    mask_ = o.mask_;
    return *this;
}

static void soon(int fd) {                       // send small packets at once; no harm if it can't
    int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof on);
}

bool Tcp::connect(const std::string& host, int port, uint32_t now, bool web) {
    close();
    web_ = web;
    if (web) {
        mask_ ^= now;
        request_ = "GET / HTTP/1.1\r\nHost: " + host + (port == 80 ? "" : ":" + std::to_string(port)) +
                   "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: QlIzRFMtcmVsYXktMTIzNA==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = inet_addr(host.c_str());
    if (a.sin_addr.s_addr == INADDR_NONE) {
        // Looking a name up stops everything until the answer is there: only once, not again for every reconnection.
        if (found_ != host) {
            const hostent* h = gethostbyname(host.c_str());
            if (!h || h->h_addrtype != AF_INET || !h->h_addr_list[0]) return false;
            std::memcpy(&foundAt_, h->h_addr_list[0], sizeof foundAt_);
            found_ = host;
        }
        std::memcpy(&a.sin_addr, &foundAt_, sizeof a.sin_addr);
    }
    fd_ = (int)::socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) { fd_ = -1; return false; }
    if (!noWait(fd_)) { close(); return false; }
    soon(fd_);
    if (::connect(fd_, (const sockaddr*)&a, sizeof a) != 0 && !again()) { close(); return false; }
    state_ = State::Connecting;                  // update() sees when it is through
    since_ = heardAt_ = now;
    return true;
}

bool Tcp::adopt(int fd) {
    close();
    if (fd < 0) return false;
    fd_ = fd;
    if (!noWait(fd_)) { close(); return false; }
    soon(fd_);
    state_ = State::Open;
    return true;
}

void Tcp::close() {
    if (fd_ >= 0) shut(fd_);
    fd_ = -1;
    state_ = State::Closed;
    asked_ = false;
    in_.clear();
    out_.clear();
    taken_ = 0;
}

void Tcp::flush() {
    size_t n = 0;
    while (n < out_.size()) {
        const int k = (int)::send(fd_, (const char*)out_.data() + n, (int)std::min<size_t>(out_.size() - n, 4096), 0);
        if (k > 0) { n += (size_t)k; continue; }
        if (k < 0 && again()) break;
        close();
        return;
    }
    out_.erase(out_.begin(), out_.begin() + n);
}

void Tcp::update(uint32_t now) {
    if (state_ == State::Closed) return;
    if (state_ == State::Connecting && !asked_) {
        const int ev = waitFor(fd_, POLLOUT);
        int err = 0;
        socklen_t n = sizeof err;
        if (ev) getsockopt(fd_, SOL_SOCKET, SO_ERROR, (char*)&err, &n);
        if ((ev & (POLLERR | POLLHUP | POLLNVAL)) || err || (!ev && now - since_ > kConnectMs)) { close(); return; }
        if (!(ev & POLLOUT)) return;
        if (web_) {                              // (a new connection takes this much at once)
            if (::send(fd_, request_.data(), (int)request_.size(), 0) != (int)request_.size()) { close(); return; }
            asked_ = true;
            since_ = now;
        } else state_ = State::Open;
        heardAt_ = now;
    }
    if (state_ == State::Open && !out_.empty()) flush();
    if (state_ == State::Closed) return;
    if (taken_) { in_.erase(in_.begin(), in_.begin() + taken_); taken_ = 0; }
    static uint8_t buf[4096];
    while (in_.size() < kMaxWaiting) {
        const int k = (int)::recv(fd_, (char*)buf, sizeof buf, 0);
        if (k > 0) { in_.insert(in_.end(), buf, buf + k); heardAt_ = now; if (k < (int)sizeof buf) break; continue; }
        if (k < 0 && again()) break;
        shut(fd_);                               // over; what came before the end is still handed out
        fd_ = -1;
        state_ = State::Closed;
        return;
    }
    if (state_ == State::Connecting) {           // the web server's answer; "101" is a yes
        static const char kEnd[] = "\r\n\r\n";
        const auto end = std::search(in_.begin(), in_.end(), kEnd, kEnd + 4);
        if (end == in_.end()) { if (now - since_ > kWebMs || in_.size() > 8192) close(); return; }
        if (std::string(in_.begin(), end).compare(0, 12, "HTTP/1.1 101") != 0) { close(); return; }
        in_.erase(in_.begin(), end + 4);
        asked_ = false;
        state_ = State::Open;
        if (!out_.empty()) flush();
    }
}

bool Tcp::send(const Bytes& f) {
    if (state_ == State::Closed || f.size() > kMaxFrame) return false;
    if (out_.size() + f.size() + 8 > kMaxWaiting) { close(); return false; }   // the other side stopped reading
    if (web_) sendWeb(0x82, f.data(), f.size());
    else {
        out_.push_back((uint8_t)f.size());
        out_.push_back((uint8_t)(f.size() >> 8));
        out_.insert(out_.end(), f.begin(), f.end());
    }
    if (state_ == State::Open) flush();
    return state_ != State::Closed;
}

// WebSocket messages (RFC 6455): a kind, a length, and from this side a mask over the content.
void Tcp::sendWeb(uint8_t kind, const uint8_t* d, size_t n) {
    mask_ ^= mask_ << 13; mask_ ^= mask_ >> 17; mask_ ^= mask_ << 5;
    out_.push_back(kind);
    if (n < 126) out_.push_back((uint8_t)(0x80 | n));
    else { out_.push_back(0xFE); out_.push_back((uint8_t)(n >> 8)); out_.push_back((uint8_t)n); }
    for (int i = 0; i < 4; i++) out_.push_back((uint8_t)(mask_ >> (8 * i)));
    for (size_t i = 0; i < n; i++) out_.push_back((uint8_t)(d[i] ^ (mask_ >> (8 * (i & 3)))));
}
bool Tcp::nextWeb(Bytes& f) {
    while (!asked_ && in_.size() - taken_ >= 2) {
        const uint8_t* p = in_.data() + taken_;
        const size_t left = in_.size() - taken_;
        size_t n = p[1], at = 2;
        if (n == 126) { if (left < 4) return false; n = (size_t)(p[2] << 8 | p[3]); at = 4; }
        else if (n > 126) { close(); return false; }                           // far too long, or masked
        if (n > kMaxFrame) { close(); return false; }
        if (left < at + n) return false;
        const Bytes got(p + at, p + at + n);
        const uint8_t kind = p[0];
        taken_ += at + n;
        if (kind == 0x82) { f = got; return true; }
        if (kind == 0x89 && n < 126) { if (state_ == State::Open) sendWeb(0x8A, got.data(), n); }   // a ping (update() sends it)
        else if (kind != 0x8A) { close(); return false; }                      // its goodbye, or nothing of ours
    }
    return false;
}

bool Tcp::next(Bytes& f) {
    if (web_) return nextWeb(f);
    if (in_.size() - taken_ < 2) return false;
    const size_t n = in_[taken_] | in_[taken_ + 1] << 8;
    if (n > kMaxFrame) { close(); return false; }                              // not one of ours
    if (in_.size() - taken_ < 2 + n) return false;
    f.assign(in_.begin() + taken_ + 2, in_.begin() + taken_ + 2 + n);
    taken_ += 2 + n;
    return true;
}

// -------------------------------------------------------------------------------------------------- the host's door
bool Listener::open(int port) {
    close();
    fd_ = (int)::socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) { fd_ = -1; return false; }
#ifndef _WIN32
    int on = 1;
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof on);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
#ifdef __3DS__
    a.sin_addr.s_addr = (in_addr_t)gethostid();
#else
    a.sin_addr.s_addr = htonl(port ? INADDR_ANY : INADDR_LOOPBACK);
#endif
    if (::bind(fd_, (const sockaddr*)&a, sizeof a) != 0 || ::listen(fd_, 4) != 0 || !noWait(fd_)) { close(); return false; }
    socklen_t n = sizeof a;
    port_ = ::getsockname(fd_, (sockaddr*)&a, &n) == 0 && a.sin_port ? ntohs(a.sin_port) : port;
    return true;
}
int Listener::accept() {
    if (fd_ < 0) return -1;
    const int f = (int)::accept(fd_, nullptr, nullptr);
    return f < 0 ? -1 : f;
}
void Listener::close() {
    if (fd_ >= 0) shut(fd_);
    fd_ = -1;
}

} // namespace br::net
