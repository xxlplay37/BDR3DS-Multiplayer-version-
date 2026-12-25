// Buckshot Roulette 3DS - the messages between a player's console and the host's (docs/multiplayer.md).
//
// Each struct writes itself, starting with its type byte, and reads itself back from after that byte. read() checks
// every value's range: what it accepts can be used as an index.
#pragma once
#include "game/table_view.h"
#include "net/wire.h"

namespace br::net {

constexpr int kPlayers = game::kSeats;
constexpr size_t kMaxName = 30;            // bytes; a console's nickname is up to 10 letters of up to 3 bytes

enum class Msg : uint8_t {
    // player to host
    Hello = 1, Ready, Act, Synced, Resync, Bye, Options, Start, ToLobby, Kick,   // the last four: host's player only
    Arrived,                               // this console has loaded the table
    // host to player
    Welcome = 64, Lobby, Snapshot, Event, Refused, Clock, Results
};

// Why a connection was turned away or closed.
enum class Reason : uint8_t { None, Version, Full, Playing, Silence, Kicked, Closed, NoAnswer, Misbehaved, Count };

struct Hello {
    std::string name;
    uint64_t token = 0;                    // from Welcome, to take the same seat again; 0 = new
    Bytes write() const;
    static bool read(Reader& r, Hello& m);
};

enum class ActKind : uint8_t { Grab, Place, Use, Steal, Jam, Take, Shoot, Count };

struct Act {
    ActKind kind = ActKind::Grab;
    uint16_t moment = 0;                   // TableView::moment when the player chose
    uint8_t seat = 0, slot = 0;            // whom, where: as far as the kind needs them
    Bytes write() const;
    static bool read(Reader& r, Act& m);
};

struct Options {
    bool timers = false;
    uint8_t limit = kPlayers;              // the most players let in, bots included (2 and up)
    game::TableSettings table;
    void put(Writer& w) const;
    static bool get(Reader& r, Options& o);
    Bytes write() const;
};

struct Welcome {
    uint8_t player = 0;                    // which of Lobby's players you are
    uint64_t token = 0;
    Bytes write() const;
    static bool read(Reader& r, Welcome& m);
};

struct Lobby {
    struct Player {
        bool here = false, ready = false, connected = false;
        bool arrived = false;              // at the table of this match, loaded
        int8_t seat = -1;                  // during a match
        std::string name;
    };
    bool playing = false, paused = false;  // paused: waiting for somebody to come back
    Options options;
    Player player[kPlayers];               // 0 is the host's own
    Bytes write() const;
    static bool read(Reader& r, Lobby& m);
};

struct Clock {
    uint16_t tenths = 0;                   // time left for whoever is choosing; 0 = no limit
    Bytes write() const;
    static bool read(Reader& r, Clock& m);
};

struct Results {
    int8_t title[6] = {-1, -1, -1, -1, -1, -1};   // seats, in TableResults' order
    uint32_t cash[kPlayers] = {};
    Bytes write() const;
    static bool read(Reader& r, Results& m);
};

Bytes writeSmall(Msg type);                                // no content
Bytes writeByte(Msg type, uint8_t v);                      // Ready, Kick
Bytes writeNumber(Msg type, uint32_t v);                   // Synced, Refused (the moment)
Bytes writeEvent(uint32_t no, const game::TableEvent& e);
bool readEvent(Reader& r, uint32_t& no, game::TableEvent& e);
Bytes writeSnapshot(const game::TableView& v);
bool readSnapshot(Reader& r, game::TableView& v);

// A name fit to show: whole UTF-8 letters, no control characters, no blanks around it. May end up empty.
std::string cleanName(const std::string& s);

} // namespace br::net
