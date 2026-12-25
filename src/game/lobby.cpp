#include "game/lobby.h"

#include <algorithm>
#include <cmath>

namespace br::game {

const Item Lobby::kItem[kRows] = {Item::Handsaw, Item::Magnifier, Item::Jammer, Item::Cigarettes, Item::Beer,
                                  Item::Phone, Item::Adrenaline, Item::Inverter, Item::Remote};
const char* const Lobby::kItemName[kRows] = {"HANDSAW", "MAGNIFYING GLASS", "JAMMER", "CIGARETTES", "BEER",
                                             "BURNER PHONE", "ADRENALINE", "INVERTER", "REMOTE"};

std::vector<Lobby::Control> Lobby::controls() const {
    std::vector<Control> c;
    if (page == Page::Home) {
        if (place == Place::Nowhere) {
            c.push_back({Host, 12, 10, 144, 24});
            if (way == Way::Online) c.push_back({Find, 160, 10, 148, 24});
            if (way != Way::Bots) c.push_back({Join, 12, 36, 144, 24});
            for (int i = 0; i < (int)Way::Count; i++) c.push_back({Way0 + i, 12, 88.f + 23.f * i, 296, 22});
            if (way == Way::Online) c.push_back({Server, 12, 184, 296, 22});
        } else {
            // the rows of the list and what stands beside them, as in the original
            const std::vector<int> all = others();
            if (place == Place::Hosting) {
                for (size_t i = 0; i < all.size(); i++) c.push_back({Kick0 + all[i] - 1, kKickX, kListY + kRowH * i, 320 - 12 - kKickX, kRowH});
                if ((int)all.size() < limit - 1) c.push_back({Add, kKickX, kListY + kRowH * all.size(), 320 - 12 - kKickX, kRowH});
            }
            c.push_back({Leave, 12, 100, 180, 24});
            if (place == Place::Guest) c.push_back({Ready, 12, 126, 180, 24});
            if (place == Place::Hosting) {
                if (canStart) c.push_back({Start, 12, 126, 180, 24});
                c.push_back({Customize, 12, 160, 230, 22});
                c.push_back({Limit, 12, 183, 146, 22});
                if (way == Way::Online) c.push_back({Friends, 170, 183, 138, 22});
            }
        }
        c.push_back({Exit, 142, 212, 166, 22});
        return c;
    }
    if (page == Page::Nearby) {
        for (int i = 0; i < std::min<int>(kTables, (int)tables.size() - first); i++) c.push_back({Table0 + i, 12, 36.f + kRowH * i, 296, kRowH});
        if (first > 0) c.push_back({PageUp, 12, 212, 26, 22});
        if (first + kTables < (int)tables.size()) c.push_back({PageDown, 41, 212, 26, 22});
        c.push_back({Back, 220, 212, 88, 22});
        return c;
    }
    for (int i = 0; i < 3; i++) c.push_back({TabMatch + i, 8.f + 102.f * i, 4, 100, 22});
    if (page == Page::Match) {
        c.push_back({RoundsMinus, 8, 36, 26, 22});
        c.push_back({RoundsPlus, 37, 36, 26, 22});
        c.push_back({EditMinus, 8, 61, 26, 22});
        c.push_back({EditPlus, 37, 61, 26, 22});
        c.push_back({HealthMinus, 8, 86, 26, 22});
        c.push_back({HealthPlus, 37, 86, 26, 22});
        c.push_back({HealthRandom, 66, 86, 26, 22});
        c.push_back({SkipIntro, 8, 116, 26, 22});
        c.push_back({Timers, 164, 116, 26, 22});
        c.push_back({Revert, 8, 152, 180, 22});
        c.push_back({Cancel, 8, 175, 180, 22});
        c.push_back({Save, 8, 208, 240, 24});
        return c;
    }
    if (page == Page::Items) {
        for (int r = 0; r < kRows; r++) for (int k = 0; k < 3; k++)
            c.push_back({ItemFirst + r * 3 + k, 8.f + 29.f * k, 46.f + 21.f * r, 26, 19});
        c.push_back({EditMinus, 222, 46, 26, 22});
        c.push_back({EditPlus, 251, 46, 26, 22});
        c.push_back({Save, 222, 196, 92, 38});
        return c;
    }
    for (int s = 0; s < kLoadsPerRound; s++) {
        const float x = 6.f + 157.f * (s & 1), y = 48.f + 84.f * (s >> 1);
        auto at = [&](int part, float px, float py, float h = 19.f) { c.push_back({LoadFirst + s * 8 + part, x + px, y + py, 22, h}); };
        at(BlanksMinus, 74, 0); at(BlanksPlus, 98, 0);
        at(LivesMinus, 74, 21); at(LivesPlus, 98, 21);
        at(ShellsRandom, 122, 0, 40);
        at(ItemsMinus, 74, 42); at(ItemsPlus, 98, 42); at(ItemsRandom, 122, 42);
    }
    c.push_back({EditMinus, 6, 206, 26, 22});
    c.push_back({EditPlus, 35, 206, 26, 22});
    c.push_back({Save, 222, 198, 92, 38});
    return c;
}

void Lobby::go(Page p, int at) {
    page = p;
    cursor = at;
}

std::vector<int> Lobby::others() const {
    std::vector<int> v;
    for (int i = 0; i < kPlayers; i++) if (i != me && player[i].here) v.push_back(i);
    return v;
}
int Lobby::count() const {
    int n = 0;
    for (const Player& p : player) n += p.here;
    return n;
}

int Lobby::home() const {
    switch (place) {
    case Place::Nowhere: return Host;
    case Place::Hosting: return canStart ? Start : count() < limit ? Add : Leave;
    case Place::Guest: return Ready;
    default: return Leave;
    }
}

void Lobby::settle() {
    while (first > 0 && first >= (int)tables.size()) first -= kTables;
    if (page == Page::Nearby && place != Place::Nowhere) go(Page::Home, home());
    if (customizing() && place != Place::Hosting) go(Page::Home, home());
    for (const Control& c : controls()) if (c.id == cursor) return;
    cursor = page == Page::Nearby ? (int)Back : home();
}

bool Lobby::repeats(int id) {
    return id >= LoadFirst ? true : id >= ItemFirst ? (id - ItemFirst) % 3 != 2 : id >= RoundsMinus && id <= HealthPlus;
}

Lobby::Act Lobby::press(int id, bool minus, bool wrap) {
    sound = Sound::Press;
    note.clear();
    TableSettings::Round& r = edit.round[round];
    if (id >= LoadFirst) {
        TableSettings::Load& l = r.loads[(id - LoadFirst) / 8];
        const int part = (id - LoadFirst) % 8, sum = l.lives + l.blanks;
        switch (part) {
        case BlanksPlus:
            if (l.blanks < 0) { l.blanks = 1; l.lives = 0; } else if (sum < kMaxShells) l.blanks++;
            break;
        case LivesPlus:
            if (l.lives < 0) { l.lives = 1; l.blanks = 0; } else if (sum < kMaxShells) l.lives++;
            break;
        case BlanksMinus: if (l.blanks > 0 && sum != 1) l.blanks--; break;
        case LivesMinus: if (l.lives > 0 && sum != 1) l.lives--; break;
        case ShellsRandom: l.lives = l.blanks = -1; break;
        case ItemsPlus: l.items = std::min(8, l.items + 1); break;
        case ItemsMinus: if (l.items > 0) l.items--; break;
        case ItemsRandom: l.items = -1; break;
        }
        return Act::None;
    }
    if (id >= Table0 && id < Table0 + kTables) { ask(Ask::Table, first + id - Table0); return Act::None; }
    if (id >= ItemFirst) {
        ItemLimit& l = r.items[(int)kItem[(id - ItemFirst) / 3]];
        const int part = (id - ItemFirst) % 3;
        if (part == 2) { l.on = !l.on; return Act::None; }
        int& n = part ? l.onTable : l.perPlayer;
        const int most = part ? 32 : 8;
        n = minus ? std::max(1, n - 1) : n < most ? n + 1 : wrap ? 1 : most;
        return Act::None;
    }
    if (id >= Way0 && id < Way0 + (int)Way::Count) { way = (Way)(id - Way0); return Act::None; }
    if (minus && id != RoundsMinus && id != RoundsPlus) { sound = Sound::None; return Act::None; }
    switch (id) {
    case Host: limit = kPlayers; friendsOnly = true; timers = way == Way::Online || way == Way::Direct; ask(Ask::Host); break;   // (somebody far away may just stop)
    case Find: first = 0; go(Page::Nearby, Back); ask(Ask::Find); break;
    case Friends: friendsOnly = !friendsOnly; ask(Ask::Settings); break;
    case PageUp: first = std::max(0, first - kTables); break;
    case PageDown: if (first + kTables < (int)tables.size()) first += kTables; break;
    case Join: first = 0; if (way == Way::Wireless) go(Page::Nearby, Back); ask(Ask::Join); break;
    case Server: ask(Ask::Server); break;
    case Leave: ask(Ask::Leave); break;
    case Ready: ask(Ask::Ready); break;
    case Start: if (canStart) ask(Ask::Start); break;
    case Kick0: case Kick1: case Kick2: ask(Ask::Kick, id - Kick0 + 1); break;
    case Add: ask(Ask::AddBot); break;
    case Back: ask(Ask::Leave); go(Page::Home, way == Way::Online ? Find : Join); break;
    case Customize: round = 0; edit = saved; editTimers = timers; go(Page::Match, RoundsMinus); break;
    case Limit:                            // round and round, but nobody is sent away by it
        limit = limit >= kPlayers ? std::max(2, count()) : limit + 1;
        ask(Ask::Settings);
        break;
    case TabMatch: go(Page::Match, id); break;
    case TabItems: go(Page::Items, id); break;
    case TabSequence: go(Page::Sequence, id); break;
    case Exit: ask(Ask::Leave); cursor = Host; return Act::Exit;
    case RoundsMinus: edit.rounds = std::max(1, edit.rounds - 1); break;
    case RoundsPlus: edit.rounds = std::min(3, edit.rounds + 1); break;
    case EditMinus: round = std::max(0, round - 1); break;
    case EditPlus: round = std::min(kTableRounds - 1, round + 1); break;
    case HealthMinus: if (r.health > 1) r.health--; break;
    case HealthPlus: r.health = r.health < 1 ? 1 : std::min(6, r.health + 1); break;
    case HealthRandom: r.health = -1; break;
    case Timers: editTimers = !editTimers; break;
    case SkipIntro: edit.skipIntro = !edit.skipIntro; break;
    case Revert: edit = TableSettings(); editTimers = false; break;
    case Cancel: go(Page::Home, Customize); break;
    case Save: saved = edit; timers = editTimers; saved.sanitize(); ask(Ask::Settings); go(Page::Home, Customize); break;
    }
    return Act::None;
}

bool Lobby::back() {
    if (page == Page::Home) return false;
    press(page == Page::Nearby ? Back : page == Page::Match ? Cancel : TabMatch);
    return true;
}

void Lobby::move(int dx, int dy) {
    const std::vector<Control> all = controls();
    const Control* from = nullptr;
    for (const Control& c : all) if (c.id == cursor) from = &c;
    sound = Sound::None;
    if (all.empty()) return;
    if (!from) { cursor = all[0].id; return; }
    const float x = from->x + from->w * .5f, y = from->y + from->h * .5f;
    float best = 1e9f;
    int to = cursor;
    for (const Control& c : all) {
        if (&c == from) continue;
        // the gap that way counts once, the step aside three times; what lies beside the button counts as straight on
        const float cx = c.x + c.w * .5f, cy = c.y + c.h * .5f;
        const float along = dx ? (cx - x) * dx : (cy - y) * dy;
        if (along < 4.f) continue;
        const float aside = dx ? std::max(0.f, std::fabs(cy - y) - (c.h + from->h) * .5f + 4.f)
                               : std::max({0.f, c.x - (from->x + from->w), from->x - (c.x + c.w)});
        const float score = along + 3.f * aside + .01f * std::fabs(dx ? cy - y : cx - x);
        if (score < best) { best = score; to = c.id; }
    }
    if (to != cursor) { cursor = to; sound = Sound::Hover; }
}

std::vector<std::string> Lobby::changes() const {
    const TableSettings plain;
    const TableSettings& saved = place == Place::Guest ? hosts : this->saved;
    const bool timers = place == Place::Guest ? hostsTimers : this->timers;
    bool items = false, health = false, loads = false;
    for (int i = 0; i < kTableRounds; i++) {
        const TableSettings::Round &a = saved.round[i], &b = plain.round[i];
        health |= a.health != b.health;
        for (int k = 0; k < kTableItemCount; k++)
            items |= a.items[k].on != b.items[k].on || a.items[k].perPlayer != b.items[k].perPlayer || a.items[k].onTable != b.items[k].onTable;
        for (int k = 0; k < kLoadsPerRound; k++)
            loads |= a.loads[k].lives != b.loads[k].lives || a.loads[k].blanks != b.loads[k].blanks || a.loads[k].items != b.loads[k].items;
    }
    if (!timers && !saved.skipIntro && saved.rounds == plain.rounds && !items && !health && !loads) return {};
    std::vector<std::string> out{"CUSTOMIZED MATCH SETTINGS:", ""};
    if (saved.skipIntro) out.push_back("SKIP INTRO");
    out.push_back("NUMBER OF ROUNDS: " + std::to_string(saved.rounds));
    if (timers) out.push_back("TURN TIMERS");
    if (items) out.push_back("ITEM DISTRIBUTION");
    if (health) out.push_back("STARTING HEALTH");
    if (loads) out.push_back("SEQUENCE");
    return out;
}

} // namespace br::game
