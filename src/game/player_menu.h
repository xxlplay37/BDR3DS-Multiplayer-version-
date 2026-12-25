// The menu START opens during a match (MP_IngameLobbyUI.gd): who is at the table, KICK beside everybody if this is the
// host, CONTINUE and DISCONNECT, and the original's question before you go. Added: the same question before a kick (a
// stylus slips), and the volume, which has no other place here. The match goes on behind it. No drawing here
// (ui/table_pad), so the host tests can press it all.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace br::game {

class PlayerMenu {
public:
    enum class Act : uint8_t { None, Kick, Leave, Volume };
    enum class Page : uint8_t { Main, SureKick, SureLeave };
    enum Id : int { Kick0, Kick1, Kick2, Kick3, Volume, Continue, Disconnect, Yes, No, Count };
    struct Player { bool here = false, connected = true; int seat = 0; std::string name; };

    bool open = false;
    Page page = Page::Main;
    int cursor = Continue;
    int kicked = -1;                       // whom SureKick asks about and the last Act::Kick meant
    float volume = 1.f;                    // 0..1, in tenths
    std::array<Player, 4> player;          // as the lobby has them: the host first
    int me = 0;

    void toggle() { open = !open; go(Page::Main, Continue); }
    std::vector<int> buttons() const {     // from the top down
        if (page != Page::Main) return {Yes, No};
        std::vector<int> b;
        if (canKick()) for (int i = 1; i < 4; i++) if (player[i].here) b.push_back(Kick0 + i);
        b.insert(b.end(), {Volume, Continue, Disconnect});
        return b;
    }
    Act press(int id) {
        settle();
        const std::vector<int> b = buttons();
        if (!open || std::find(b.begin(), b.end(), id) == b.end()) return Act::None;
        cursor = id;
        switch (id) {
        case Continue: toggle(); return Act::None;
        case Volume: return Act::None;                     // left and right, or the stylus on the bar
        case Disconnect: go(Page::SureLeave, No); return Act::None;
        case No: back(); return Act::None;
        case Yes: {
            const Act a = page == Page::SureLeave ? Act::Leave : Act::Kick;
            if (a == Act::Leave) open = false;
            go(Page::Main, Continue);
            return a;
        }
        default: kicked = id - Kick0; go(Page::SureKick, No); return Act::None;
        }
    }
    void move(int by) {                    // up and down (YES and NO: left and right too)
        settle();
        const std::vector<int> b = buttons();
        const int at = (int)(std::find(b.begin(), b.end(), cursor) - b.begin());
        cursor = b[std::clamp(at + by, 0, (int)b.size() - 1)];
    }
    bool setVolume(float v) {              // true if that changed it
        v = std::round(std::clamp(v, 0.f, 1.f) * 10.f) / 10.f;
        if (std::fabs(v - volume) < .01f) return false;
        volume = v;
        return true;
    }
    void back() {
        switch (page) {
        case Page::Main: if (open) toggle(); break;
        case Page::SureKick: go(Page::Main, Kick0 + kicked); settle(); break;
        case Page::SureLeave: go(Page::Main, Disconnect); break;
        }
    }
    // Somebody may go while the menu is open: no question about whoever isn't there, no cursor on nothing.
    void settle() {
        if (page == Page::SureKick && (!canKick() || kicked < 1 || !player[kicked].here)) go(Page::Main, Continue);
        const std::vector<int> b = buttons();
        if (std::find(b.begin(), b.end(), cursor) == b.end()) cursor = page == Page::Main ? Continue : No;
    }

private:
    bool canKick() const { return me == 0 && (player[1].here || player[2].here || player[3].here); }
    void go(Page p, int at) { page = p; cursor = at; }
};

} // namespace br::game
