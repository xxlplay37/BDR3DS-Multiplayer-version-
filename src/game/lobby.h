// The multiplayer lobby's pages (mp_lobby.tscn, MP_LobbyUI.gd and MP_MatchCustomization.gd): what is on them, what
// each button does and where the cursor goes. No drawing here (ui/lobby_screen), so the host tests can press it all.
// Left out: what belongs to Steam (invitations, the player limit). In place of its search: how to play together, and
// JOIN TABLE. What a button wants done outside this page (host, join, start) goes to game/lobby_room as a request.
#pragma once
#include <string>
#include <vector>

#include "game/table_rules.h"

namespace br::game {

class Lobby {
public:
    enum class Page : uint8_t { Home, Match, Items, Sequence, Nearby };   // Match, Items, Sequence: the original's customize page, in three
    enum class Act : uint8_t { None, Start, Exit };
    enum class Way : uint8_t { Bots, Wireless, Online, Direct, Count };
    enum class Place : uint8_t { Nowhere, Opening, Hosting, Guest };
    enum class Ask : uint8_t { None, Host, Join, Find, Table, Server, Leave, Ready, Start, Kick, AddBot, Settings };
    struct Request { Ask what; int n = 0; };
    static constexpr int kTables = 6;      // rows of the list of tables nearby
    static constexpr int kPlayers = 4;
    static constexpr float kListY = 12.f, kRowH = 26.f, kKickX = 216.f;   // the list at the table, on the bottom screen
    enum class Sound : uint8_t { None, Press, Hover };
    enum Id : int {
        Host, Leave, Start, Kick0, Kick1, Kick2 /* players 1, 2, 3 */, Add, Customize, Exit,
        RoundsMinus, RoundsPlus, EditMinus, EditPlus, HealthMinus, HealthPlus, HealthRandom,
        Revert, Cancel, Save, SkipIntro, Timers, Join, Server, Ready, Back, Limit, Find, Friends, PageUp, PageDown,
        TabMatch, TabItems, TabSequence,
        Way0 = 50,            // + Way
        Table0 = 60,          // + row
        ItemFirst = 100,      // + row * 3 + (most per player, most on the table, in the game)
        LoadFirst = 200,      // + sequence * 8 + LoadPart
    };
    enum LoadPart { BlanksMinus, BlanksPlus, LivesMinus, LivesPlus, ShellsRandom, ItemsMinus, ItemsPlus, ItemsRandom };
    static constexpr int kRows = 9;
    static const Item kItem[kRows];               // in the original's order
    static const char* const kItemName[kRows];

    struct Control { int id; float x, y, w, h; };  // bottom screen pixels
    std::vector<Control> controls() const;

    Page page = Page::Home;
    Way way = Way::Bots;
    // --- how things stand (lobby_room.cpp keeps these up to date)
    Place place = Place::Nowhere;
    struct Player { bool here = false, ready = false, bot = false, connected = true; std::string name; };
    Player player[kPlayers];       // the host first
    int me = 0;
    int limit = kPlayers;          // the most players at the table, bots included: the original's PLAYER LIMIT
    bool canStart = false, starting = false;   // starting: the match has begun
    std::vector<std::string> tables;           // nearby, or on the server's list
    int first = 0;                 // of them, the first on the screen
    bool searching = false;        // no answer yet
    bool friendsOnly = true;       // online: not on the server's list, the code is needed (the original's FRIENDS ONLY)
    std::string status;            // the line under the list
    bool stir = false;             // somebody came or went, since this was last cleared
    std::string note;              // what went wrong, until the next press
    std::string address;           // host: what the others type
    std::string server;            // the relay's address
    TableSettings hosts;           // a guest: what the host has set
    bool hostsTimers = false;

    std::vector<Request> requests;             // since they were last taken
    void settle();                 // after a change: the cursor stands on something that is there
    // The players but this one, in the order of the rows below START GAME.
    std::vector<int> others() const;
    int count() const;
    bool hosting() const { return place == Place::Hosting; }

    int cursor = Host;
    int round = 0;                 // the one being edited
    TableSettings saved, edit;
    bool timers = false, editTimers = false;

    // minus: the original's right click (numbers go down). wrap: a stylus has no second button, so past the most a
    // number starts over.
    Act press(int id, bool minus = false, bool wrap = false);
    void move(int dx, int dy);     // to the nearest button that way
    bool back();                   // B; false: nothing to go back to
    static bool repeats(int id);   // held down, it goes on (0.3 s, then every 0.06 s)
    Sound sound = Sound::None;     // what the last call sounded like

    // "customized match settings", one line each; empty while nothing differs from the defaults
    std::vector<std::string> changes() const;

private:
    void go(Page p, int at);
    bool customizing() const { return page == Page::Match || page == Page::Items || page == Page::Sequence; }
    int home() const;              // where the cursor starts on the first page
    void ask(Ask a, int n = 0) { requests.push_back({a, n}); }
};

} // namespace br::game
