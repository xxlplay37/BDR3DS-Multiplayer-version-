// Buckshot Roulette 3DS - what stands behind the lobby's buttons: opens, finds and joins tables, and keeps the page
// (game/lobby) in step with who is there. The connections themselves come from `Doors`: the console's own ones in
// platform/table_main, made-up ones in the tests.
#pragma once
#include "game/lobby.h"
#include "game/table_session.h"

namespace br::game {

class LobbyRoom {
public:
    using LinkPtr = std::unique_ptr<net::Link>;
    enum class Typed : uint8_t { Code, Address, Server };
    struct Doors {
        // Each gives a link that may still be opening, or null and why.
        std::function<LinkPtr(Lobby::Way, const std::string& server, std::string& why)> host;
        std::function<LinkPtr(Lobby::Way, const std::string& target, const std::string& server, std::string& why)> join;
        // Tables nearby, or on the server's list: look() goes on until stop(). nearby() lists what was found last;
        // joinNearby takes one of it. looked: has anything answered yet, and has it given up (why)?
        std::function<bool(Lobby::Way, const std::string& server, std::string& why)> look;
        struct Looked { bool answered = true; std::string trouble; };
        std::function<Looked()> looked;
        std::function<void()> stop;
        std::function<const std::vector<std::string>&()> nearby;
        std::function<LinkPtr(int row, std::string& why)> joinNearby;
        // Asks for a line of text; false: thought better of it.
        std::function<bool(Typed, std::string& text)> type;
        std::function<void()> changed;                   // what was typed: worth keeping
    };

    LobbyRoom(Lobby& page, Doors doors, TableSession::Random random, std::string name)
        : page_(page), doors_(std::move(doors)), random_(std::move(random)), name_(std::move(name)) {}

    void update(uint32_t now);                           // every frame, and while something loads
    TableSession* session() { return session_.get(); }
    void entered();                                      // the match on the table is this one: starting is over
    bool another() const { return fresh_; }              // the table has moved on to the lobby, or to another match, since entered()
    void leave(uint32_t now, const std::string& why = "");
    void end(uint32_t now);                              // leaves for good: call update until quiet()
    bool quiet() const { return !session_ && !closing_; }

    std::string lastAddress, lastCode;                   // typed last, to offer them again

private:
    void take(const Lobby::Request& r, uint32_t now);
    void begin(std::unique_ptr<TableSession> s);
    void refresh();
    Lobby& page_;
    Doors doors_;
    TableSession::Random random_;
    std::string name_;
    std::unique_ptr<TableSession> session_, closing_;
    uint32_t closeAt_ = 0;
    bool looking_ = false, fresh_ = true, optionsSent_ = false;
};

} // namespace br::game
