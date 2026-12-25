// Buckshot Roulette 3DS - one TCP connection that carries packets: each goes with its length before it (two bytes,
// little endian), or as one WebSocket message: free web hosts let nothing else in. Plain http, as nothing here is
// encrypted. Never waits, except for a name to be looked up. The same code runs in the PC tests.
#pragma once
#include <cstdint>
#include <string>

#include "net/wire.h"

namespace br::net {

bool internetInit(std::string* why = nullptr);   // once, before anything here; false without a connection
void internetExit();
std::string ownAddress();                        // in the home network

class Tcp {
public:
    enum class State : uint8_t { Closed, Connecting, Open };
    static constexpr size_t kMaxFrame = 1500, kMaxWaiting = 64 * 1024;
    static constexpr uint32_t kConnectMs = 8000;
    static constexpr uint32_t kWebMs = 30000;    // a web host may have to wake its server first

    Tcp() = default;
    ~Tcp() { close(); }
    Tcp(Tcp&& o) noexcept { *this = std::move(o); }
    Tcp& operator=(Tcp&& o) noexcept;

    bool connect(const std::string& host, int port, uint32_t now, bool web = false);   // starts it; false: no such address
    bool adopt(int fd);                          // one that a Listener took
    void update(uint32_t now);
    bool send(const Bytes& frame);
    bool next(Bytes& frame);                     // what arrived, one packet at a time
    void close();
    State state() const { return state_; }
    uint32_t heardAt() const { return heardAt_; }

private:
    void flush();
    bool nextWeb(Bytes& frame);
    void sendWeb(uint8_t kind, const uint8_t* d, size_t n);
    bool web_ = false, asked_ = false;           // asked_: the request to go from http to WebSocket is out
    std::string request_;
    uint32_t mask_ = 0x9E3779B9u;
    int fd_ = -1;
    State state_ = State::Closed;
    Bytes in_, out_;
    size_t taken_ = 0;                           // of in_, handed out already
    uint32_t since_ = 0, heardAt_ = 0;
    std::string found_;                    // the name looked up last,
    uint32_t foundAt_ = 0;                 // and its address
};

class Listener {
public:
    ~Listener() { close(); }
    bool open(int port);                         // port 0: any (tests)
    int accept();                                // -1: nobody
    void close();
    int port() const { return port_; }
private:
    int fd_ = -1, port_ = 0;
};

} // namespace br::net
