// Buckshot Roulette 3DS - playing over the internet. The host's console runs the match either way:
//   direct: the guests connect to the host's console itself (its address and port; its router has to let them in)
//   relay:  everybody connects out to a small server (server/relay.py), which passes the packets on; the host's
//           table has a code there
#pragma once
#include <map>

#include "net/link.h"
#include "net/tcp.h"

namespace br::net {

constexpr int kDirectPort = 29320, kRelayPort = 29321;
constexpr uint32_t kRetryMs = 2000;
constexpr int kCodeLetters = 6;

// "address" or "address:port"; false if it can't be one.
bool splitAddress(const std::string& typed, int port, std::string& host, int& out);
// A relay's address, which may be a web host's: http:// in front (or https://, ws://, as copied from a browser), port
// 80, or a name under one of the free hosts known here. Then web is set, and the port is 80 unless given.
bool relayAddress(const std::string& typed, std::string& host, int& port, bool& web);
// The code as the relay knows it, from what somebody typed: capitals, no dashes or spaces. (No code has a
// 0, 1, I or O in it.) Empty if it can't be one.
std::string cleanCode(const std::string& typed);
std::string showCode(const std::string& code);   // ABC-DEF

class DirectHost : public Link {
public:
    explicit DirectHost(int port = kDirectPort);
    void update(uint32_t now) override;
    void send(int link, const uint8_t* d, size_t n) override;
    int port() const { return door_.port(); }
private:
    static constexpr int kMost = 8;              // at once: guests, some of them coming back, and strangers
    static constexpr uint32_t kStrangerMs = 8000, kQuietMs = 15000;
    struct Guest { Tcp tcp; uint32_t since; };
    Listener door_;
    std::map<int, Guest> guest_;
    int next_ = 2;
};

class DirectGuest : public Link {
public:
    DirectGuest(const std::string& host, int port) : host_(host), port_(port) {}
    void update(uint32_t now) override;
    void send(int link, const uint8_t* d, size_t n) override;
    void restart(uint32_t now) override;
private:
    std::string host_;
    int port_;
    Tcp tcp_;
    bool tried_ = false, was_ = false;           // was_: it has been open before
    uint32_t triedAt_ = 0;
};

// Relay messages: a letter, then as listed. Relay protocol kRelayVersion.
//   to the relay    H version [code key]   host a table (code and key when coming back to it)
//                   G version code         join one
//                   D link packet          a packet; a guest's link is 0
//                   X link                 close this guest's connection
//                   P                      still here
//                   T players limit playing listed version name     the host's table; shown to all if listed is 1
//                   L version              list the tables; again: L
//   from the relay  R code key             the table is open
//                   O                      joined
//                   E reason               refused (RelayNo)
//                   J link / L link        a guest came / went
//                   D link packet
//                   T count, then for each: code players limit playing version name
constexpr uint8_t kRelayVersion = 3;   // 3: codes of six, not eight
constexpr size_t kKeyBytes = 16;
enum class RelayNo : uint8_t { None, NoTable, Full, Busy, Version, HostAway };

class RelayHost : public Link {
public:
    RelayHost(const std::string& host, int port, bool web = false) : host_(host), port_(port), web_(web) {}
    void update(uint32_t now) override;
    void announce(const Table& t) override;
    void send(int link, const uint8_t* d, size_t n) override;
private:
    static constexpr uint32_t kStrangerMs = 8000, kBeatMs = 5000, kSilentMs = 20000;
    void lost(uint32_t now);
    std::string host_, code_;
    int port_;
    bool web_;
    Bytes key_, about_;                          // about_: what the relay was told last
    Tcp tcp_;
    std::map<int, uint32_t> guest_;              // when each came
    bool tried_ = false;
    uint32_t triedAt_ = 0, beatAt_ = 0, downAt_ = 0;
};

class RelayGuest : public Link {
public:
    RelayGuest(const std::string& host, int port, const std::string& code, bool web = false) : host_(host), code_(code), port_(port), web_(web) {}
    void update(uint32_t now) override;
    void send(int link, const uint8_t* d, size_t n) override;
    void restart(uint32_t now) override;
private:
    std::string host_, code_;
    int port_;
    bool web_;
    Tcp tcp_;
    bool tried_ = false, was_ = false;
    uint32_t triedAt_ = 0;
};

// The tables on a relay whose hosts let anybody in, asked for again every few seconds.
class RelayList {
public:
    struct Row { std::string code, name; int players = 0, limit = 0, version = 0; bool playing = false; };
    RelayList(const std::string& host, int port, bool web) : host_(host), port_(port), web_(web) {}
    void update(uint32_t now);
    const std::vector<Row>& rows() const { return rows_; }
    bool answered() const { return answered_; }
    const std::string& trouble() const { return trouble_; }      // it gave up: why
private:
    static constexpr uint32_t kAgainMs = 4000;
    std::string host_, trouble_;
    int port_;
    bool web_, tried_ = false, answered_ = false;
    uint32_t askedAt_ = 0, triedAt_ = 0;
    Tcp tcp_;
    std::vector<Row> rows_;
};

} // namespace br::net
