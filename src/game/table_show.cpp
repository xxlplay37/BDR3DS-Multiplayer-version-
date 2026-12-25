// The table: what each event looks like. The waits are the original's (MP_* scripts in docs/multiplayer.md's list).
#include <algorithm>
#include <cmath>
#include <cstring>

#include "game/table_flow.h"

namespace br::game {

static const char* kDir[4] = {"self", "left", "forward", "right"};
static int gridHand(int slot) { return (slot & 3) < 2; }          // 1: that place is on the left (0, 1, 4, 5)
static float turned(float a) { a = std::fmod(a + 180.f, 360.f); return a < 0 ? a + 180.f : a - 180.f; }

// ---------------------------------------------------------------------------------------------------------- events
void TableFlow::play(const TableEvent& e) {
    const TableView before = view_;
    view_.apply(e);
    if (used_) { used_ = false; playUse(use_, e); return; }
    switch (e.type) {
    case TEv::RoundStarted: playRoundStart(e, before); break;
    case TEv::GrabStarted: playGrabStart(e.seat); break;
    case TEv::ItemGrabbed: playGrabbed(e.seat, e.item); break;
    case TEv::ItemPlaced: playPlaced(e.seat, e.item, e.a); break;
    case TEv::ItemReturned: playReturned(e.seat, e.item); break;
    case TEv::GrabEnded: playGrabEnd(e.seat); break;
    case TEv::ShellsLoaded: playLoad(e.a, e.b); break;
    case TEv::JamSkip: freeTurn_ = false; passTurn(e.seat, true); break;
    case TEv::JamEnded: seat_[e.seat].unjam = true; break;
    case TEv::TurnStarted:
        if (freeTurn_ && e.seat == turnSeat_) freeTurn_ = false;   // a blank at themselves: the turn simply goes on
        else passTurn(e.seat, false);
        break;
    case TEv::ItemUsed: use_ = e; used_ = true; break;             // shown with the event that says what it did
    case TEv::Jammed: playJammed(e.seat, e.target); break;
    case TEv::ChoiceLost: playChoiceLost(e.seat); break;
    case TEv::ShotgunTaken: playGunTaken(e.seat); break;
    case TEv::ShotgunDropped: playGunDropped(e.seat); break;
    case TEv::Shot: playShot(e); break;
    case TEv::RoundWon: playWin(e.seat, view_.round + 1 >= rounds_); break;
    case TEv::MatchEnded: if (e.a == 0) playMatchEnd(); break;
    case TEv::PlayerLeft:
        seat_[e.seat].here = false;
        seat_[e.seat].hp = 0;
        loose_[e.seat].shown = false;
        break;
    default: break;   // the barrel, a death, an empty shotgun: already part of what was shown
    }
}

// The table as it stands, without the way there (joining again, or too far behind).
void TableFlow::rebuild(const TableView& v) {
    view_ = v;
    seq_.clear();
    par_.clear();
    used_ = freeTurn_ = false;
    // a match starts with the empty table too: then the screen stays black and the intro follows
    const bool fresh = v.no == 0;
    introduced_ = !fresh;
    if (!fresh) leaveStreet();
    stage_ = Stage::Room;
    jamStop();
    dialogue_.clear();
    dialogueShown_ = 0;
    blackTo(fresh ? 1.f : 0.f, 0.f, 1.f);
    spectating_ = !fresh && !v.alive(me_);
    room_.envSaturation = spectating_ ? 0.f : saturation_;
    bus_ = 1.f;
    busT_ = -1.f;
    for (int s = 0; s < kSeats; s++) {
        Seat& p = seat_[s];
        p.seq.clear();
        p.here = v.seat[s].present;
        p.hp = p.prevHp = fresh ? 100 : v.seat[s].hp;   // (100: the original's, until the first round. At 0 they lay dead in the intro and were revived)
        p.startHp = v.maxHp;
        p.jammed = v.seat[s].jammed;
        p.checked = p.unjam = false;
        for (int k = 0; k < 2; k++) for (int a : {p.pGun[k], p.pBox[k], p.pItems[k], p.pMachine[k]}) p.sc.play(a, "RESET");
        p.sc.play(p.pDeath, p.hp > 0 ? "RESET" : "user death thirdperson");
        for (int h = 0; h < 2; h++) handsRest(s, h);
        p.head.on = false;
        clearDisplay(s);
        const bool lit = p.hp > 0 && !fresh;
        p.sc.setVisible(p.nLed, lit);
        for (int d : p.nDivider) p.sc.setVisible(d, lit);
        if (lit) { p.sc.play(p.pDividers, "show"); showCharges(s, p.hp); }
        p.blink = p.hp == 1;
        p.sc.setVisible(p.nUi, !p.jammed);
        loose_[s].shown = false;
        for (int k = 0; k < kGridSlots; k++) {
            table_[s][k] = TableItem{};
            if (v.seat[s].items[k] != Item::None) layItem(s, k, v.seat[s].items[k]);
        }
        showGun(s, false);
    }
    sawed_ = v.sawed;
    room_.setVisible(nRoomCut_, !sawed_);
    for (Seat& p : seat_) p.sc.setVisible(p.nCut, !sawed_);
    turnOrder(v.clockwise);
    if (v.phase == TPhase::Turn || v.phase == TPhase::Steal || v.phase == TPhase::Jam || v.phase == TPhase::Aim) {
        fromDock_ = true;
        passTurn(v.turn, false);
        if (v.phase == TPhase::Aim) playGunTaken(v.turn);
        if (v.phase == TPhase::Steal && v.turn == me_) seq_.call([this] { camGo("steal item view"); });
        if (v.phase == TPhase::Jam && v.turn == me_) seq_.call([this] {
            seat_[me_].sc.play(seat_[me_].pItems[0], "use item id 3 first person");
            seq_.wait(2.2f);
        });
    } else camGo("home");
    if (v.phase == TPhase::Grab) for (int s = 0; s < kSeats; s++) if (v.seat[s].taking) {
        playGrabStart(s);
        if (v.seat[s].held != Item::None) playGrabbed(s, v.seat[s].held);
    }
    if (v.phase == TPhase::MatchOver) playMatchEnd();
}

// ------------------------------------------------------------------------------------------------------ the rounds
void TableFlow::playRoundStart(const TableEvent& e, const TableView& before) {
    const int round = e.a, hp = e.b;
    if (!introduced_) {
        introduced_ = true;
        playIntro();
    }
    seq_.call([this] {
        finalShot_ = false;
        for (int s = 0; s < kSeats; s++) if (seat_[s].jammed) jamOff(s);
        bool any = false;
        for (int s = 0; s < kSeats; s++) if (seat_[s].here && seat_[s].hp == 0) { revive(s, true); any = true; }
        if (any) seq_.wait(2.f);
    });
    // which round it is
    seq_.call([this] { camGo("health counter"); });
    seq_.wait(.4f);
    seq_.call([this, round] {
        for (int s = 0; s < kSeats; s++) {
            Seat& p = seat_[s];
            if (round <= 2) p.sc.setPosition(p.nRoundSel, p.sc.node(p.nRoundPos[round]).pos);
            clearDisplay(s);
        }
    });
    seq_.wait(.2f);
    seq_.call([this] {
        snd(me_, "round indicator hum");
        for (Seat& p : seat_) p.sc.setVisible(p.nRoundBase, true);
    });
    seq_.wait(.6f);
    seq_.call([this, round] {
        seat_[me_].sc.play(seat_[me_].pSelector, "loop");
        if (round != 0) music(round, false, true);
        for (Seat& p : seat_) p.sc.setVisible(p.nRoundSel, true);
    });
    seq_.wait(1.4f);
    seq_.call([this] {
        sndStop(me_, "round indicator hum");
        for (int s = 0; s < kSeats; s++) clearDisplay(s);
        snd(me_, "round indicator blank space");
    });
    seq_.wait(.3f);
    // the charges
    seq_.wait(.4f);
    seq_.call([this] {
        sndStop(me_, "round indicator blank space");
        snd(me_, "round indicator horizontal lines bootup");
        for (Seat& p : seat_) {
            p.sc.setVisible(p.nLed, true);
            for (int d : p.nDivider) p.sc.setVisible(d, true);
            p.sc.play(p.pDividers, "show");
        }
    });
    seq_.wait(.5f);
    seq_.call([this, hp] {
        sndStop(me_, "round indicator horizontal lines bootup");
        for (int s = 0; s < kSeats; s++) {
            Seat& p = seat_[s];
            p.hp = p.prevHp = p.startHp = p.here ? hp : 0;
            p.blink = false;
            if (p.here) showCharges(s, hp);
        }
        snd(me_, "main health bootup");
    });
    seq_.wait(.1f);
    seq_.call([this] { turnOrder(true); });
    seq_.wait(.9f);
    // what is left on the table goes
    std::vector<int> full;
    for (int s = 0; s < kSeats; s++) {
        bool any = false;
        for (Item it : before.seat[s].items) any |= it != Item::None;
        if (any) full.push_back(s);
    }
    if (!full.empty()) {
        seq_.call([this, full] { clearItems(full); });
        seq_.wait(3.5f);
    }
}

void TableFlow::clearItems(const std::vector<int>& seats) {   // MP_ItemRemover_Main.RemoveItemsFromSockets
    camGo("home");
    Seq& q = go();
    q.wait(.4f);
    q.call([this, seats] {
        blinkerT_ = 0.f;
        snd(-1, "item remover main");
        for (int s : seats) {
            moveCover(s, .412f, -2.9f);
            Remover& r = remover_[s];
            for (int n : r.lamps) r.sc.setVisible(n, false);
            auto lamps = [this, s](bool on) { return [this, s, on] { for (int n : remover_[s].lamps) remover_[s].sc.setVisible(n, on); }; };
            Seq& l = go();
            l.wait(1.65f);
            l.call(lamps(true));
            l.wait(.05f);
            l.call(lamps(false));
            l.wait(.15f);
            l.call(lamps(true));
        }
    });
    q.wait(.6f);
    q.call([this, seats] {
        for (int s : seats) { remover_[s].shown = true; remover_[s].sc.play(remover_[s].player, "move down"); }
    });
    q.wait(.23f);
    q.call([this] { shake(); });
    q.wait(1.2f);
    q.call([this, seats] {   // the magnet
        for (int s : seats) for (TableItem& t : table_[s]) if (t.shown) {
            Vec3 up = t.pos;
            up.y = data_.n(itemKey(t.item) + ".pos_Y_offset_from_carriage");
            t.lerp.start(t.pos, up, t.rot, t.rot, 4.8f, .3f);
        }
    });
    q.wait(.3f);
    q.call([this, seats] {
        for (int s : seats) {
            Remover& r = remover_[s];
            const Mat34 magnet = r.world * r.sc.node(r.carriage).world;
            for (TableItem& t : table_[s]) if (t.shown) {
                Vec3 p, a;
                while (t.lerp.on) if (t.lerp.step(1.f, p, a)) { t.pos = p; t.rot = a; }
                t.grip = inverse(magnet) * itemWorld(t);
                t.carried = true;
            }
            r.sc.play(r.player, "move up");
        }
        after(1.38f, [this, seats] { for (int s : seats) remover_[s].shown = false; });
    });
    q.wait(.6f);
    q.call([this, seats] { for (int s : seats) moveCover(s, -2.9f, .412f); });
    q.wait(.4f);
    q.call([this, seats] { for (int s : seats) for (TableItem& t : table_[s]) if (t.carried) t = TableItem{}; });
}
void TableFlow::moveCover(int s, float from, float to) {
    Cover& c = cover_[s];
    if (c.node < 0) return;
    Vec3 a = room_.node(c.node).pos, b = a;
    a.y = from;
    b.y = to;
    c.lerp.start(a, b, {}, {}, 1.f, .6f);
}

void TableFlow::playWin(int s, bool last) {   // MP_WinManager.WinRoutine
    seq_.call([this, s] {
        if (s == me_) camGo("home", true);
        snd(s, "winner chime");
    });
    seq_.wait(.5f);
    seq_.call([this] {
        for (int k = 0; k < kSeats; k++) { stopBlink(k); clearDisplay(k); }
        lightShow(true);
    });
    seq_.wait(2.f);
    seq_.call([this, s, last] {
        if (last) {
            Seq& q = go();
            q.wait(1.5f);
            q.call([this] { blackTo(1.f, 6.f, -1.8f); });
            q.wait(7.f);
            q.call([this] { concluded_ = true; });
        }
        Seat& p = seat_[s];
        const bool mine = s == me_;
        if (mine) { camGo("home", true); cam_.moving = false; }
        else {
            camGo(std::string("opponent ") + kDir[(int)dirTo(me_, s)], true);
            Seq& h = go();
            h.wait(2.5f);
            h.call([this, s] { seat_[s].hands.home(seat_[s].sc); });
            h.wait(2.82f);
            h.call([this, s] { seat_[s].hands.start(); });
        }
        auto centre = [this](float to) { if (nCentreLight_ >= 0) { lightFrom_ = room_.node(nCentreLight_).lightEnergy; lightTo_ = to; lightT_ = 0.f; } };
        centre(0.f);
        room_.play(pMover_, "move away");
        snd(s, mine ? "money briefcase machine first person" : "money briefcase machine third person");
        p.sc.play(p.pMachine[!mine], mine ? "receive briefcase first person" : "receive briefcase third person");
        after(6.26f, [this, centre] { room_.play(pMover_, "move back"); centre(centreLight_); });
    });
    seq_.wait(6.4f);
    seq_.call([this] { lightShow(false); });
    seq_.wait(.4f);
    if (last) {
        seq_.until([this] { return concluded_; });
        playOutro();
    }
}
void TableFlow::lightShow(bool on) {
    showOn_ = on;
    showT_ = 0.f;
    room_.setVisible(nShow_, on);
    for (int n : nShowSub_) room_.setVisible(n, false);
}

void TableFlow::playMatchEnd() {   // everybody else has left: nothing of the original's to show here
    fade(-1, "music main", 1.f, 0.f, 2.f);
    blackTo(1.f, 1.5f, 1.f);
    seq_.wait(1.6f);
    seq_.call([this] { ended_ = true; });
}

// ---------------------------------------------------------------------------------------------------- taking items
void TableFlow::layItem(int s, int slot, Item it) {
    TableItem& t = table_[s][slot];
    t = TableItem{};
    t.item = it;
    t.seat = s;
    t.pos = data_.v(itemKey(it) + ".pos_grid_offset_array_local", slot);
    t.rot = data_.v(itemKey(it) + ".rot_grid_offset_array_local", slot);
    t.shown = true;
}

void TableFlow::playGrabStart(int s) {
    looksHome_ = anyGrab_ = true;
    Seat& p = seat_[s];
    p.seq.call([this, s] {
        Seat& p = seat_[s];
        if (s == me_) {
            p.sc.play(p.pBox[0], "place briefcase");
            snd(s, "shotgun foley first person", 1.f, data_.s("user_item manager.sound_fp_place"));
            camGo("item briefcase");
            p.seq.wait(1.1f);
        } else {
            p.sc.play(p.pBox[1], "place briefcase third person");
            snd(s, "shotgun foley third person", 1.f, data_.s("user_item manager.sound_tp_place"));
        }
    });
}

void TableFlow::handsRest(int s, int h) {
    Seat& p = seat_[s];
    p.hand[h].lerp.on = false;
    p.sc.setPosition(p.hand[h].main, p.hand[h].pos0);
    p.sc.setRotationDeg(p.hand[h].main, p.hand[h].rot0);
}
void TableFlow::moveHand(int s, int h, Vec3 pos, Vec3 rot, float curve, float dur) {
    Seat& p = seat_[s];
    p.hand[h].lerp.start(p.sc.node(p.hand[h].main).pos, pos, p.sc.rotationDeg(p.hand[h].main), rot, curve, dur);
}
void TableFlow::moveHead(int s, Vec3 rot) {
    Seat& p = seat_[s];
    p.head.start({}, {}, p.sc.rotationDeg(p.nHead), rot, 4.8f, .2f);
}
// The hand's empty or its holding shape, with the item in it.
void TableFlow::grabWith(int s, int h, Item it, bool holding) {
    Seat& p = seat_[s];
    const std::string root = std::string("user third person view/user hands main parent/user hands secondary parent/main parent hand ") +
        (h ? "L" : "R") + "/hand parent_" + (h ? "L" : "R") + "_grabbing generic" + (it == Item::Beer ? "_cylinder" : "");
    const int shape = need(p.sc, root.c_str());
    const std::string mesh = it == Item::Handsaw ? "handsaw" : data_.w(itemKey(it) + ".name");
    const int item = need(p.sc, (root + "/item visuals parent/mesh_" + mesh).c_str());
    if (shape >= 0) p.sc.setVisible(shape, holding);
    if (item >= 0) p.sc.setVisible(item, holding);
    p.sc.setVisible(p.hand[h].rest, !holding);
}

void TableFlow::playGrabbed(int s, Item it) {
    Seat& p = seat_[s];
    p.seq.call([this, s, it] {
        Seat& p = seat_[s];
        const std::string k = itemKey(it);
        const int pull = data_.s("user_item manager.sounds_grab_item", rng_.next() >> 8);
        p.held = it;
        if (s == me_) {
            TableItem& t = loose_[s];
            t = TableItem{};
            t.item = it;
            t.seat = s;
            t.pos = data_.v(k + ".pos_in_briefcase_local");
            t.rot = data_.v(k + ".rot_in_briefcase_local");
            t.shown = true;
            t.lerp.start(t.pos, data_.v(k + ".pos_out_briefcase_local"), t.rot, data_.v(k + ".rot_out_briefcase_local"));
            snd(s, "grab item first person", rnd(.95f, 1.f), pull);
            p.seq.wait(.3f);
            return;
        }
        p.grabHand ^= 1;
        const int h = p.grabHand;
        const char* L = h ? "L" : "R";
        const Vec3 head = p.sc.rotationDeg(p.nHead);
        moveHand(s, h, data_.v(std::string("user_hand manager.pos_in_briefcase_") + L), data_.v(std::string("user_hand manager.rot_in_briefcase_") + L), 4.8f, .2f);
        moveHead(s, data_.v("user_hand manager.rot_head_grabbing_briefcase"));
        snd(s, "grab item third person", rnd(.95f, 1.f), pull);
        p.seq.wait(.2f);
        p.seq.call([this, s, h, it, head] {
            grabWith(s, h, it, true);
            moveHand(s, h, seat_[s].hand[h].pos0, seat_[s].hand[h].rot0, .2f, .2f);
            moveHead(s, head);
        });
        p.seq.wait(.2f);
    });
}

void TableFlow::playPlaced(int s, Item it, int slot) {
    seat_[s].seq.call([this, s, it, slot] {
        Seat& p = seat_[s];
        const std::string k = itemKey(it);
        p.held = Item::None;
        if (s == me_) {
            snd(s, "place item first person", rnd(.95f, 1.f), data_.s(k + ".sound_place_down_fp"));
            const TableItem from = loose_[s];
            loose_[s].shown = false;
            layItem(s, slot, it);
            TableItem& t = table_[s][slot];
            const Vec3 pos = t.pos, rot = t.rot;
            t.pos = from.pos;
            t.rot = from.rot;
            t.lerp.start(from.pos, pos, from.rot, rot);
            return;
        }
        snd(s, "place item third person", rnd(.95f, 1.f), data_.s(k + ".sound_place_down_tp"));
        const int h = p.grabHand;
        const std::string L = h ? "L" : "R";
        const Vec3 head = p.sc.rotationDeg(p.nHead);
        Vec3 to = data_.v("user_hand manager.pos_grid_offset_array_" + L, slot);
        to.y = data_.at("user_properties.user_item_array_offset_y", (int)data_.n(k + ".item_id"));
        moveHand(s, h, to, data_.v("user_hand manager.rot_grid_offset_array_" + L, slot), 4.8f, .2f);
        moveHead(s, data_.v(gridHand(slot) ? "user_hand manager.rot_head_grid_L" : "user_hand manager.rot_head_grid_R"));
        p.seq.wait(.2f);
        p.seq.call([this, s, h, it, slot, head] {
            grabWith(s, h, it, false);
            layItem(s, slot, it);
            moveHand(s, h, seat_[s].hand[h].pos0, seat_[s].hand[h].rot0, .2f, .2f);
            moveHead(s, head);
        });
        p.seq.wait(.2f);
    });
}

void TableFlow::playReturned(int s, Item it) {   // time ran out with an item in the hand
    seat_[s].seq.call([this, s, it] {
        Seat& p = seat_[s];
        p.held = Item::None;
        if (s != me_) { grabWith(s, p.grabHand, it, false); return; }
        TableItem& t = loose_[s];
        snd(s, "grab item first person", rnd(.95f, 1.f), data_.s("user_item manager.sounds_grab_item", rng_.next() >> 8));
        t.lerp.start(t.pos, data_.v(itemKey(it) + ".pos_in_briefcase_local"), t.rot, data_.v(itemKey(it) + ".rot_in_briefcase_local"));
        after(.4f, [this, s] { loose_[s].shown = false; });
    });
}

void TableFlow::playGrabEnd(int s) {
    seat_[s].seq.call([this, s] {
        Seat& p = seat_[s];
        grabEndAge_ = age_;
        if (s == me_) {
            Seq& q = go();
            q.wait(.4f);
            q.call([this, s] {
                seat_[s].sc.play(seat_[s].pBox[0], "return briefcase");
                snd(s, "shotgun foley first person", 1.f, data_.s("user_item manager.sound_fp_take"));
            });
            q.wait(.3f);
            q.call([this] { camGo("home"); });
            return;
        }
        for (int h = 0; h < 2; h++) handsRest(s, h);
        p.sc.play(p.pBox[1], "return briefcase third person");
        snd(s, "shotgun foley third person", 1.f, data_.s("user_item manager.sound_tp_place"));
    });
}

// ------------------------------------------------------------------------------------------- the shells, the turns
void TableFlow::playLoad(int lives, int blanks) {   // MP_RoundManager.LoadShotgun
    seq_.until([this] {
        for (const Seat& p : seat_) if (p.seq.busy()) return false;
        return !anyGrab_ || age_ - grabEndAge_ >= 2.f;
    });
    seq_.call([this] {
        anyGrab_ = fastRevival_ = false;
        room_.play(pMachine_, "RESET");
        centreToDock();
        camGo("sequence socket_" + std::to_string(me_), true);
    });
    seq_.wait(.7f);
    seq_.call([this, lives, blanks] {
        for (int i = 0; i < 10; i++) {
            const int n = nShells_[9 - i];   // the first one is at the machine's far end
            if (n < 0) continue;
            room_.setVisible(n, i < lives + blanks);
            for (int c : room_.node(n).children) if (room_.node(c).mesh >= 0) paint(room_, c, 1, i < lives ? "live" : "blank");
        }
        room_.play(pMachine_, "move up");
        snd(-1, "shell sequence machine", 1.f, data_.s("round manager.sound_show"));
    });
    seq_.wait(data_.n("game state manager.MAIN_sequence_visible_duration", 5.f));
    seq_.call([this] {
        snd(-1, "shell sequence machine", 1.f, data_.s("round manager.sound_hide"));
        room_.play(pMachine_, "move up", -1.f);
    });
    seq_.wait(1.7f);
    seq_.call([this] { fromDock_ = true; });
}

void TableFlow::passTurn(int to, bool skip) {   // MP_RoundManager.PassTurn
    seq_.call([this, to] {
        if (turnSeat_ != to || fromDock_) centreTo(to);
        turnSeat_ = to;
        fromDock_ = false;
    });
    seq_.wait(.2f);
    seq_.call([this, to] { camGo(to == me_ ? "home" : std::string("opponent ") + kDir[(int)dirTo(me_, to)], true); });
    seq_.wait(.7f);
    seq_.call([this, to, skip] {
        if (skip) { jamCheck(to); seq_.wait(.7f); return; }
        if (seat_[to].unjam) { seat_[to].unjam = false; jamOff(to); }
        if (to == me_) seq_.wait(.3f);
    });
}

// ------------------------------------------------------------------------------------------------- the centrepiece
void TableFlow::centreTo(int seat) {   // MP_CenterPiece.MoveToSocket
    for (int i = 0; i < 2; i++) if (armLocked_[i]) {
        room_.play(pDock_[i], "unlock");
        armLocked_[i] = false;
        if (armsHeard_) snd(-1, "centerpiece arm indent unlock");
        armsHeard_ = true;
    }
    if (armsOpen_) armsOpen(false);
    const int from = centreSeat_;
    bool far = ((from ^ seat) & 1) == 0 && from != seat;
    if (centreY_ == 48.f && seat == 1) far = true;
    if (centreY_ == -132.f && (seat == 0 || seat == 3)) far = true;
    float goal = data_.v("centerpiece manager.socket_rotations", seat).y;
    if (from == 3 && seat == 0) goal = -360.f;
    if (from == 0 && seat == 3) goal = 90.f;
    if (docked_ && from == 0 && seat == 2) centreY_ = -311.f;
    centreSeat_ = seat;
    docked_ = false;
    moveCentre(goal, data_.n("centerpiece manager.dur", .3f) * (far ? 2.f : 1.f), 2.f, true);
}
void TableFlow::centreToDock() {
    if (docked_) return;
    if (armsOpen_) armsOpen(false);
    static const float kDock[kSeats] = {48.f, -132.f, -132.f, -311.f};
    docked_ = true;
    moveCentre(kDock[centreSeat_], data_.n("centerpiece manager.dur", .3f), 4.8f, false);
}
void TableFlow::moveCentre(float to, float dur, float curve, bool arms) {
    centreFrom_ = centreY_;
    centreGoal_ = to;
    centreDur_ = dur;
    centreCurve_ = curve;
    centreT_ = 0.f;
    centreMoving_ = true;
    const unsigned no = ++centreNo_;
    if (centreHeard_) {
        snd(-1, "centerpiece main rotation");
        fade(-1, "centerpiece main rotation", 0.f, 1.f, dur, true);
    }
    Seq& q = go();
    q.wait(dur);
    q.call([this, arms, no, heard = centreHeard_] {
        if (heard) snd(-1, "centerpiece main rotation end hit", rnd(.85f, 1.f));
        if (no != centreNo_) return;   // sent on before it arrived
        if (arms) { after(.2f, [this, no] { if (no == centreNo_) armsOpen(true); }); return; }
        for (int i = 0; i < 2; i++) { room_.play(pDock_[i], "lock"); armLocked_[i] = true; }
        if (armsHeard_) snd(-1, "centerpiece arm indent lock");
        armsHeard_ = true;
    });
    centreHeard_ = true;
}
void TableFlow::armsOpen(bool open) {
    snd(-1, open ? "centerpiece latch open" : "centerpiece latch close");
    for (Arm& a : arm_) if (a.node >= 0)   // both close to the front one's rest, as in the original
        a.lerp.start(a.pos, a.pos, room_.rotationDeg(a.node), open ? a.open : arm_[0].closed, 1.f, data_.n("centerpiece manager.dur_arm_rotation", .1f));
    armsOpen_ = open;
}

void TableFlow::turnOrder(bool clockwise) {   // MP_TurnOrder.StartIndicator
    if (pTurn_ < 0) return;
    room_.animPlayer(pTurn_).speed = 0.f;
    after(.5f, [this, clockwise] {
        snd(-1, "turn order bootup", room_.node(speakerNode(-1, "turn order bootup")).pitch);
        room_.setVisible(nTurn_, true);
        room_.animPlayer(pTurn_).speed = ringSpeed_;
        room_.play(pTurn_, "loop clockwise", clockwise ? 1.f : -1.f);
    });
}

// --------------------------------------------------------------------------------------------------- using an item
void TableFlow::playUse(const TableEvent& use, const TableEvent& effect) {
    const int s = use.seat;
    lastUse_ = use.item;
    seq_.call([this, use, effect, s] {
        Seat& p = seat_[s];
        // what it will change, once the animation gets there
        switch (use.item) {
        case Item::Magnifier: paint(p.sc, p.nWindowShell, 1, effect.hidden ? "unknown inspecting" : effect.shell == Shell::Live ? "live inspecting" : "blank inspecting"); break;
        case Item::Beer: ejected_ = effect.shell; break;
        case Item::Phone: phone_ = effect; break;
        case Item::Cigarettes:
            if (effect.a > 0) {
                p.hp = std::min(p.hp + effect.a, p.startHp);
                after(3.8f, [this, s] { updateDisplay(s, true); });
            }
            break;
        case Item::Adrenaline: if (s != me_) after(1.2f, [this] { camGo("home", true); }); break;
        default: break;
        }
        if (s == me_) playUseMine(use); else playUseOther(use);
    });
}

void TableFlow::playUseMine(const TableEvent& use) {
    Seat& p = seat_[me_];
    const Item it = use.item;
    const std::string k = itemKey(it), id = std::to_string((int)data_.n(k + ".item_id"));
    if (use.target == me_) p.sc.play(p.pItems[0], "RESET");
    else { lowPassIn(); after(.2f, [this] { camGo("home"); }); }
    // to the hand
    snd(me_, "grab item on table first person", 1.f, data_.s(k + ".sound_pick_up_fp"));
    TableItem& t = loose_[me_];
    t = table_[use.target][use.a];
    table_[use.target][use.a] = TableItem{};
    const float turn = data_.v("user instance handler.socketArray_rotation", use.target).y - data_.v("user instance handler.socketArray_rotation", me_).y;
    t.pos = (inverse(p.world) * seat_[use.target].world).xform(t.pos);
    t.rot.y = turned(t.rot.y + turn);
    t.seat = me_;
    t.lift = 0.f;
    const int hand = need(p.sc, "item spawn local parent/pos_item pickup");
    if (hand >= 0) t.lerp.start(t.pos, p.sc.node(hand).pos, t.rot, p.sc.rotationDeg(hand), -2.f, .6f);
    seq_.wait(.6f);
    seq_.call([this, it, k, id] {
        Seat& p = seat_[me_];
        loose_[me_].shown = false;
        const bool gun = it == Item::Handsaw || it == Item::Magnifier || it == Item::Beer;
        if (gun) showGun(me_, true);
        if (it == Item::Jammer) cam_.moving = false;
        snd(me_, "initial item interaction first person", 1.f, data_.s(k + ".sound_initial_interaction_fp"));
        const std::string anim = "use item id " + id + " first person";
        p.sc.play(p.pItems[0], anim);
        if (it == Item::Jammer) { seq_.until([this] { return jamReady_; }); return; }   // MP_Jammer.BootupJammer, started by the animation
        if (it == Item::Adrenaline) { seq_.wait(1.61f + .4f); return; }                 // then the choice is open
        seq_.wait(p.sc.animLength(p.pItems[0], anim));
        seq_.call([this, gun] { if (gun) showGun(me_, false); });
        seq_.wait(.2f);
    });
}

void TableFlow::playUseOther(const TableEvent& use) {   // InteractWithItem_ThirdPerson, Hand_PickupItem
    const int s = use.seat, slot = use.a;
    Seat& p = seat_[s];
    const Item it = use.item;
    const std::string k = itemKey(it), id = std::to_string((int)data_.n(k + ".item_id"));
    const bool stealing = use.target != s;
    const Dir at = dirTo(s, use.target);
    p.sc.play(p.pItems[1], "RESET");
    const int h = data_.w(k + ".which_hand_to_grab_with") == "L";
    const std::string set = std::string(h ? "L" : "R") + (stealing ? std::string("_socket_") + kDir[(int)at] : "");
    const Vec3 head = p.sc.rotationDeg(p.nHead);
    Vec3 to = data_.v("user_hand manager.pos_grid_offset_array_" + set, slot);
    to.y = data_.at("user_properties.user_item_array_offset_y", (int)data_.n(k + ".item_id"));
    moveHand(s, h, to, data_.v("user_hand manager.rot_grid_offset_array_" + set, slot), 4.8f, .3f);
    const bool left = stealing ? at == Dir::Left : gridHand(slot);
    if (!stealing || at != Dir::Forward) moveHead(s, left ? Vec3{10.5f, 9.6f, .2f} : Vec3{10.5f, -9.f, .2f});
    seq_.wait(.34f);
    seq_.call([this, use, s, h, it, k, stealing, head] {
        table_[use.target][use.a] = TableItem{};
        grabWith(s, h, it, true);
        if (stealing) camGo(std::string("opponent ") + kDir[(int)dirTo(me_, s)], true);
        moveHand(s, h, seat_[s].hand[h].pos0, seat_[s].hand[h].rot0, .2f, .3f);
        snd(s, "grab item third person", 1.f, data_.s(k + ".sound_pick_up_tp"));
        moveHead(s, head);
    });
    seq_.wait(.34f);
    seq_.call([this, s, h, it, k, id] {
        Seat& p = seat_[s];
        p.hand[h].lerp.on = false;
        const bool gun = it == Item::Handsaw || it == Item::Beer;
        if (gun) showGun(s, true);
        if (it == Item::Jammer) snd(s, "jammer idle boot third person");
        snd(s, "initial item interaction third person", 1.f, data_.s(k + ".sound_initial_interaction_tp"));
        const std::string anim = "use item id " + id + " third person";
        p.sc.play(p.pItems[1], anim);
        seq_.wait(p.sc.animLength(p.pItems[1], anim));
        if (it == Item::Jammer) { seq_.call([this, s, anim] { seat_[s].sc.play(seat_[s].pItems[1], anim + "_secondary idle"); }); return; }
        seq_.call([this, s, gun] { if (gun) showGun(s, false); });
        seq_.wait(.2f);
    });
}

void TableFlow::playJammed(int by, int target) {
    seq_.call([this, by, target] {
        Seat& p = seat_[by];
        const bool mine = by == me_;
        p.sc.play(p.pItems[!mine], mine ? "use item id 3 first person_secondary exit" : "use item id 3 third person_secondary exit");
        sndStop(by, mine ? "jammer idle boot first person" : "jammer idle boot third person");
        const std::string back = cam_.socket;
        if (target != me_) camGo(std::string("opponent ") + kDir[(int)dirTo(me_, target)]);
        seq_.wait(.4f);
        seq_.call([this, target] { jamOn(target); });
        seq_.wait(.4f);
        seq_.call([this, back] { camGo(back); jamStop(); });
    });
}

void TableFlow::playChoiceLost(int s) {
    seq_.call([this, s] {
        Seat& p = seat_[s];
        const bool mine = s == me_;
        if (lastUse_ == Item::Jammer) {
            sndStop(s, mine ? "jammer idle boot first person" : "jammer idle boot third person");
            jamStop();
            p.sc.play(p.pItems[!mine], mine ? "use item id 3 first person_secondary exit" : "use item id 3 third person_secondary exit");
        } else camGo(mine ? "home" : std::string("opponent ") + kDir[(int)dirTo(me_, s)], !mine);
    });
}

// ----------------------------------------------------------------------------------------------------- the shotgun
void TableFlow::showGun(int s, bool inHand) {
    seat_[s].sc.setVisible(seat_[s].nGun, inHand);
    room_.setVisible(nRoomGun_[0], !inHand);
    room_.setVisible(nRoomGun_[1], !inHand);
}
int TableFlow::foley(bool first, const char* what) const { return data_.s(std::string("shotgun interaction.sound_") + (first ? "fp_" : "tp_") + what); }

void TableFlow::playGunTaken(int s) {
    seq_.call([this, s] {
        Seat& p = seat_[s];
        showGun(s, true);
        if (s == me_) {
            snd(s, "shotgun foley first person", 1.f, foley(true, "pickup_shotgun"));
            p.sc.play(p.pGun[0], "pick up shotgun");
            seq_.wait(1.15f);
            seq_.call([this] { camGo("select opponent"); });
            seq_.wait(.4f);
            return;
        }
        p.hands.home(p.sc);
        p.sc.play(p.pGun[1], "pick up shotgun thirdperson");
        snd(s, "shotgun foley third person", 1.f, foley(false, "pickup_shotgun"));
        seq_.wait(1.55f);
    });
}

void TableFlow::playGunDropped(int s) {
    seq_.call([this, s] {
        Seat& p = seat_[s];
        const bool mine = s == me_;
        p.sc.play(p.pGun[!mine], mine ? "drop shotgun" : "drop shotgun thirdperson");
        if (!mine) p.hands.home(p.sc);
        snd(s, mine ? "shotgun foley first person" : "shotgun foley third person", 1.f, foley(mine, "shotgun_drop"));
        seq_.wait(.39f);
        seq_.call([this, s] { showGun(s, false); });
    });
}

void TableFlow::playShot(const TableEvent& e) {
    shooter_ = e.seat;
    target_ = e.target;
    shell_ = ejected_ = e.shell;
    damage_ = e.a;
    targetHp_ = view_.seat[e.target].hp;
    lastShell_ = view_.shellsLeft == 0;
    int alive = 0;
    for (int s = 0; s < kSeats; s++) alive += view_.alive(s);
    finalShot_ = alive == 1;
    freeTurn_ = e.shell == Shell::Blank && e.seat == e.target && !lastShell_;
    const int s = e.seat;
    seq_.call([this, s] {
        Seat& p = seat_[s];
        const Dir d = dirTo(s, target_);
        const bool mine = s == me_;
        const std::string anim = std::string("user shoot ") + kDir[(int)d];
        const std::string sound = d == Dir::Self ? "shotgun_self_attempt" : std::string("shotgun_") + kDir[(int)d];
        if (!mine) look(s, d);
        p.sc.play(p.pGun[!mine], mine ? anim : anim + " thirdperson");
        snd(s, "shotgun foley third person", 1.f, foley(false, sound.c_str()));   // the third person's sound for both, as the original has it
        if (mine) {
            cam_.moving = false;
            seq_.wait(3.6f);
            seq_.call([this, s] { showGun(s, false); });
            seq_.wait(.2f);
            return;
        }
        seq_.wait(.25f);
        seq_.call([this, s] {
            camBefore_ = cam_.socket;
            camGo(std::string("user shoot ") + kDir[(int)dirTo(me_, s)] + " " + kDir[(int)dirTo(me_, target_)]);
        });
        seq_.wait(1.9f);
        seq_.call([this] { camGo(camBefore_); });
        seq_.wait(1.65f);
        seq_.call([this, s] { showGun(s, false); });
    });
}

void TableFlow::shotOutcome(int s) {   // MP_ShotgunInteraction.ShootingOutcome, called by the animation
    after(.1f, [this, s] {
        if (s != shooter_) return;
        Seat& p = seat_[s];
        const bool mine = s == me_, live = shell_ == Shell::Live, self = target_ == s;
        const Dir d = dirTo(s, target_);
        if (lastShell_) fastRevival_ = true;
        if (live) {
            snd(s, "gunshot live", 1.f, data_.s("shotgun interaction.sounds_live", rng_.next() >> 8));
            p.sc.play(p.pFlash, "flash");
            p.sc.setVisible(p.nFlashPlane, true);
            after(.05f, [this, s] { seat_[s].sc.setVisible(seat_[s].nFlashPlane, false); });
            room_.play(pFlashEnv_, "pp muzzle flash");
            p.sc.play(p.pRecoil[!mine], mine ? "recoil first person" : "recoil third person");
            if (mine || target_ == me_) shake();
            p.sc.play(p.pCone, "flash cone");
            smoke(s, d);
            blood(target_, dirTo(target_, s));
        } else snd(s, "gunshot blank", 1.f, data_.s("shotgun interaction.sounds_blank", rng_.next() >> 8));
        if (self && live) {
            if (mine) {
                p.sc.play(p.pGun[0], "RESET");
                p.gun.home(p.sc);
                barrelGrow(s);
            } else {
                p.sc.play(p.pGun[1], "user shoot self transition_live thirdperson");
                after(.4f, [this, s] {
                    for (int n : nRoomGun_) if (n >= 0) room_.node(n).transparency = 1.f;
                    showGun(s, false);
                    barrelGrow(s);
                    snd(s, "shotgun body grow");
                    gunFade_ = 0.f;
                });
            }
        }
        if (self && !live) {
            snd(s, mine ? "shotgun foley first person" : "shotgun foley third person", 1.f, foley(mine, "shotgun_self_transition"));
            p.sc.play(p.pGun[!mine], mine ? "user shoot self transition_blank" : "user shoot self transition_blank thirdperson");
        }
        if (live) die(target_, dirTo(target_, s), targetHp_);
        if (finalShot_) {
            fade(-1, "music main", 1.f, 0.f, data_.n("speaker controller_music main.fadeDuration", 2.f));
            if (view_.round + 1 >= rounds_) {
                snd(-1, "music resolve");
                for (const char* n : {"fan loop idle", "fan loop high idle", "interior vent loop", "van engine idle"}) sndStop(-1, n);
            }
        }
    });
}

static const Vec3 kSmoke[4] = {{12.091f, 4.061f, -.287f}, {4.802f, 4.605f, 8.245f}, {1.22f, 4.682f, -.7f}, {5.588f, 5.625f, -10.395f}};

// One burst of a GPUParticles3D at `at` (the emitter's own transform included).
void TableFlow::burst(int s, const char* path, const Mat34& at, int kind, int kinds) {
    const int n = need(seat_[s].sc, path);
    if (n < 0) return;
    const Node& e = seat_[s].sc.node(n);
    const Mat34 m = at * seat_[s].sc.localMatrix(e);
    for (int i = 0; i < (int)e.pAmount; i++) {
        // Godot: the direction turned by up to `spread` both ways, drawn evenly over the angles
        const float spread = deg2rad(e.pSpread);
        Vec3 d = normalize(e.pDir);
        const float a1 = rnd(-1.f, 1.f) * spread, a2 = rnd(-1.f, 1.f) * spread;
        const Vec3 local{std::sin(a1), std::sin(a2) * std::cos(a1), std::cos(a1) * std::cos(a2)};
        const Vec3 side = std::fabs(d.y) > .99f ? Vec3{1, 0, 0} : normalize(cross(Vec3{0, 1, 0}, d));
        d = side * local.x + cross(d, side) * local.y + d * local.z;
        Vec3 from{};
        if (kind) {   // the blood's comes from a small ball
            const float z = rnd(-1.f, 1.f), a = rnd(0.f, 2 * kPi), q = std::sqrt(1 - z * z), r = .15f * std::cbrt(rnd(0.f, 1.f));
            from = {q * std::cos(a) * r, q * std::sin(a) * r, z * r};
        }
        Particle p{};
        p.p = m.xform(from);
        p.v = m.basis(d * rnd(e.pVmin, e.pVmax));
        p.g = e.pGrav;
        p.size = rnd(e.pSmin, e.pSmax);
        p.life = e.pLife;
        p.kind = kind;
        if (kind) { p.roll = rnd(-588.2f, 1.f); p.spin = rnd(-493.81f, 0.f); }
        for (int k = 0; k < kinds; k++) { p.kind = kind + k; parts_.push_back(p); }
    }
}
void TableFlow::smoke(int s, Dir d) {
    float R[3][3];
    eulerYXZToBasis({0, 0, 0}, R);
    burst(s, "smoke particle parent/particle_smoke muzzle_parent/particle_smoke muzzle", seat_[s].world * composeTRS(kSmoke[(int)d], R, {1, 1, 1}), 0, 1);
}
void TableFlow::blood(int target, Dir from) {
    float R[3][3];
    eulerYXZToBasis({0, deg2rad(from == Dir::Left ? 47.f : from == Dir::Right ? -55.f : 0.f), 0}, R);
    const int n = need(seat_[target].sc, "smoke particle parent/particle_blood splatter_parent");
    if (n < 0) return;
    burst(target, "smoke particle parent/particle_blood splatter_parent/particle_blood splatter",
          seat_[target].world * composeTRS({14.906f, 5.029f, .302f}, R, seat_[target].sc.node(n).scl), 1, 2);
}

void TableFlow::barrelRemove(int s) {
    room_.setVisible(nRoomCut_, false);
    for (Seat& p : seat_) p.sc.setVisible(p.nCut, false);
    room_.play(pRoomCut_, "barrel remove");
    seat_[s].sc.play(seat_[s].pCut, "barrel remove local");
    sawed_ = true;
}
void TableFlow::barrelGrow(int s) {
    if (!sawed_) return;
    snd(s, "barrel grow");
    room_.setVisible(nRoomCut_, true);
    for (int k = 0; k < kSeats; k++) {   // every seat's copy, so that whoever holds it next holds the same gun
        seat_[k].sc.setVisible(seat_[k].nCut, true);
        seat_[k].sc.play(seat_[k].pCut, "barrel grow local");
    }
    room_.play(pRoomCut_, "barrel grow");
    sawed_ = false;
}
void TableFlow::ejectShell(int s) {
    Seat& p = seat_[s];
    paint(p.sc, p.nEjectShell, 1, ejected_ == Shell::Live ? "live" : "blank");
    p.sc.play(p.pFade, "set visible");
    p.sc.play(p.pEject, "eject shell");
    after(.6f, [this, s] { snd(s, "shell drop", rnd(.9f, 1.f), data_.s("user_shell ejection.sounds_shelldrop", rng_.next() >> 8)); });
}
void TableFlow::dropHands(int s) {   // MP_HandManager.Hands_DropShotgun
    Seat& p = seat_[s];
    for (int h = 0; h < 2; h++) {
        handsRest(s, h);
        p.sc.setVisible(p.hand[h].main, true);
        p.sc.setVisible(p.nHeld[h], false);
    }
    p.sc.play(p.pDrop, "hands drop shotgun");
    p.hands.start();
}

// ----------------------------------------------------------------------------------------------- death, and back
void TableFlow::die(int s, Dir from, int hpNow) {   // MP_DeathManager.DeathRequest
    Seat& p = seat_[s];
    p.hp = hpNow;
    Seq& q = go();
    if (s == me_) {
        q.wait(.1f);
        q.call([this] {
            blackTo(1.f, 0.f, 1.f);
            busT_ = -1.f;
            bus_ = 0.f;
            snd(me_, "death glimpse", rnd(.8f, 1.f));
        });
        q.wait(.7f);
        q.call([this] {
            updateDisplay(me_);
            if (seat_[me_].hp > 0) { revive(me_, false); return; }
            spectating_ = true;
            room_.envSaturation = 0.f;
            after(.7f, [this] {
                busFrom_ = bus_;
                busT_ = 0.f;
                blackTo(0.f, 1.5f, -1.8f);
            });
        });
        return;
    }
    p.sc.play(p.pDeath, std::string("user death third person shot from ") + kDir[(int)(from == Dir::Self ? Dir::Forward : from)]);
    p.nameShown = false;
    after(.3f, [this, s] { snd(s, "death corpse fall", rnd(.9f, 1.f)); });
    q.wait(.7f);
    q.call([this, s] {
        updateDisplay(s);
        if (seat_[s].hp > 0) revive(s, false);
    });
}

void TableFlow::revive(int s, bool fromSpectating) {
    if (s == me_) defibRevive(fromSpectating);
    Seq& q = go();
    if (!fastRevival_) q.wait(1.3f);
    q.call([this, s] {
        Seat& p = seat_[s];
        p.sc.play(p.pDeath, "user return from death thirdperson");
        p.nameShown = true;
        if (s == me_) return;
        p.hands.home(p.sc);
        after(1.9f, [this, s] { seat_[s].hands.start(); });
        snd(s, "revive");
    });
}

void TableFlow::defibRevive(bool fromSpectating) {
    if (fromSpectating) blackTo(1.f, .7f, -1.8f);
    snd(me_, "defib discharge");
    Seq& q = go();
    q.wait(1.1f);
    q.call([this] {
        Seat& p = seat_[me_];
        spectating_ = false;
        room_.envSaturation = saturation_;
        p.sc.node(cam_.lens).fov = 58.5f;
        p.sc.play(p.pDefib, "RESET");
        p.sc.setVisible(p.nDefib, true);
        room_.play(pReviveEnv_, "revive brightness");
        shake();
        blackTo(0.f, 0.f, 1.f);
        lowPass_ = 20000.f;
        busT_ = -1.f;
        bus_ = 1.f;
        lpDur_ = 8.f;   // and stays so
        lowPassIn();
    });
    q.wait(.8f);
    q.call([this] { seat_[me_].sc.play(seat_[me_].pDefib, "move away"); });
}

// --------------------------------------------------------------------------------------------- the health counters
void TableFlow::showCharges(int s, int n) {
    Seat& p = seat_[s];
    for (int k = 0; k < 2; k++) for (int i = 0; i < 6; i++) p.sc.setVisible(p.nCharge[k][i], i < n);
}
void TableFlow::stopBlink(int s) {
    Seat& p = seat_[s];
    p.blink = false;
    for (int k = 0; k < 2; k++) p.sc.setVisible(p.nCharge[k][0], true);
}
void TableFlow::clearDisplay(int s, bool turnOrder) {
    Seat& p = seat_[s];
    if (s == me_ && !p.sc.node(p.nRoundBase).visible && p.cleared) snd(me_, "round indicator shut down");
    p.cleared = true;
    if (turnOrder) room_.setVisible(nTurn_, false);
    p.sc.setVisible(p.nWinner, false);
    showCharges(s, 0);
    p.sc.setVisible(p.nRoundBase, false);
    p.sc.setVisible(p.nRoundSel, false);
    for (int d : p.nDivider) p.sc.setVisible(d, false);
    p.sc.setVisible(p.nLed, false);
    p.sc.play(p.pDividers, "RESET");
    p.sc.play(p.pSelector, "RESET");
}
void TableFlow::updateDisplay(int s, bool healing) {
    Seat& p = seat_[s];
    if (p.hp < p.prevHp && s != me_) snd(s, "reduce health indicator");
    if (healing) snd(s, "add health 3d");
    if (p.hp == 1) { if (!p.blink) { p.blink = true; p.blinkT = 0.f; } } else stopBlink(s);
    p.prevHp = p.hp;
    if (p.hp == 0) { clearDisplay(s, false); return; }
    showCharges(s, p.hp);
}
void TableFlow::errorSound(int s) {
    auto one = [this, s] { snd(s, "health counter error2", 1.f, data_.s("user_jammer.sounds_error", rng_.next() >> 8)); };
    one();
    after(.1f, one);
}
void TableFlow::flicker(int s, int times, bool endOn) {
    Seq& q = go();
    auto set = [this, s](bool on) { return [this, s, on] { seat_[s].sc.setVisible(seat_[s].nUi, on); }; };
    for (int i = 0; i < times; i++) {
        q.call(set(true));
        q.wait(.08f);
        q.call(set(false));
        q.wait(.08f);
    }
    if (endOn) q.call(set(true));
}
void TableFlow::jamOn(int s) {
    seat_[s].jammed = true;
    seat_[s].checked = false;
    seat_[s].sc.setVisible(seat_[s].nUi, false);
    errorSound(s);
}
void TableFlow::jamOff(int s) {
    if (!seat_[s].jammed) return;
    snd(s, "add health 3d");
    seat_[s].jammed = false;
    flicker(s, 2, true);
}
void TableFlow::jamCheck(int s) {
    seat_[s].checked = true;
    errorSound(s);
    flicker(s, 3, false);
}

// ----------------------------------------------------------------------------------------------- the jammer in hand
void TableFlow::jamScreen(const char* key) {
    if (nJamGlass_ >= 0) seat_[me_].sc.materials()[nJamGlass_].albedoTexOverride = data_.t(std::string("user_jammer.screen_") + key);
}
void TableFlow::jamLamp(int i, const char* colour) {
    for (int k = 0; k < 4; k++) if (i < 0 || i == k) paint(seat_[me_].sc, nJamLamp_[k], 0, colour);
}
void TableFlow::jamReset() {
    jamScreen("idle");
    jamDir_ = -1;
    jamText_.clear();
    jamLamp(-1, "void");
    jamLamp(3, "red");
}
void TableFlow::jamStop() { jamLoop_ = -1.f; jamReady_ = false; jamDir_ = jamAsk_ = -1; }

void TableFlow::jamBoot() {   // MP_Jammer.BootupJammer
    static const char* kDots = ". . . . . . . .";
    jamStop();
    jamText_.clear();
    jamScreen("blank");
    Seq& q = go();
    q.wait(.4f);
    q.call([this] { jamScreen("frame"); snd(me_, "jammer idle boot first person"); });
    q.wait(.5f);
    for (int i = 0; i < 15; i++) {
        q.call([this, i] { seat_[me_].sc.setVisible(nJamLine_[i], true); if (i == 8) jamText_ = kDots; });
        if (i == 8) { q.wait(.1f); q.call([this] { jamText_.clear(); }); }
        q.wait(.02f);
    }
    q.wait(.2f);
    q.call([this] { for (int n : nJamLine_) seat_[me_].sc.setVisible(n, false); jamLamp(-1, "green"); });
    q.wait(.4f);
    q.call([this] { jamScreen("tracker"); });
    q.wait(.1f);
    q.call([this] { jamScreen("gridbootup1"); jamText_ = kDots; });
    q.wait(.1f);
    q.call([this] { jamReset(); jamReady_ = true; });
}

void TableFlow::jamPress(int dir) {   // a Dir; Self confirms
    if (dir != 0 && dir == jamDir_) { jamReset(); return; }   // the same again takes it back
    snd(me_, "jammer key press");
    if (dir != 0) {
        const bool can = canAim((Dir)dir);
        jamDir_ = dir;
        jamLamp(-1, "void");
        jamLamp(dir - 1, can ? "green" : "red");
        jamLamp(3, can ? "green" : "red");
        jamText_ = (can ? names_[seatAt(me_, (Dir)dir)].substr(0, 10) : "") + " ...";
        jamScreen(kDir[dir]);
        return;
    }
    if (jamDir_ <= 0 || !canAim((Dir)jamDir_)) return;
    jamReady_ = false;
    const int d = jamDir_;
    Seq& q = go();
    q.wait(.05f);
    q.call([this] { jamLamp(-1, "green"); });
    q.wait(.64f);
    q.call([this] { jamLoop_ = 0.f; jamBeeps_ = 0; });
    q.wait(1.5f - .64f);
    q.call([this, d] { jamAsk_ = seatAt(me_, (Dir)d); });
}

void TableFlow::updateJam(float dt) {   // the chosen screen and an empty one in turn, .1 s each
    if (jamLoop_ < 0.f) return;
    const int due = (int)(jamLoop_ / .1f);
    jamLoop_ += dt;
    if (jamBeeps_ > due) return;
    if (jamBeeps_ < 7) snd(me_, "jammer beep single");
    const bool idle = jamBeeps_ % 2 == 0;
    jamScreen(idle || jamDir_ <= 0 ? "idle" : kDir[jamDir_]);
    jamLamp(-1, idle ? "void" : "green");
    jamBeeps_++;
}

// ----------------------------------------------------------------------------------------- calls from the animations
void TableFlow::onMethod(int s, const MethodCall& m) {
    const std::string f = m.method;
    Seat& p = seat_[s];
    if (f == "ShootingOutcome") shotOutcome(s);
    else if (f == "ShotgunBarrel_Remove") barrelRemove(s);
    else if (f == "ShotgunBarrel_Grow") barrelGrow(s);
    else if (f == "FadeOutShell") p.sc.play(p.pFade, "fade out");
    else if (f == "EjectShell") ejectShell(s);
    else if (f == "Hands_DropShotgun") dropHands(s);
    else if (f == "LookAtDirection_Forward") look(s, Dir::Forward);
    else if (f == "LerpToOriginal") p.gun.home(p.sc);
    else if (f == "StartOscillating") p.gun.start();
    else if (f == "BootupJammer") jamBoot();
    else if (f == "AdrenalineBrightness") room_.play(pReviveEnv_, "adrenaline brightness");
    else if (f == "BeginItemStealing") { lowPassTo(20000.f); camGo("steal item view"); }
    else if (f == "TurnOrderSwapVisuals") {
        const std::string back = cam_.socket;
        camGo("tabletop centerpiece", true);
        Seq& q = go();
        q.wait(.6f);
        q.call([this] { turnOrder(view_.clockwise); });
        q.wait(1.2f);
        q.call([this, back] { camGo(back, true); });
    } else if (f == "ShowBurnerPhoneDialogue") {
        dialogue_ = phone_.a < 0 ? text_("UNFORTUNATE")
            : text_("SEQUENCE" + std::to_string(phone_.a + 1)) + "\n... " + text_.with(phone_.shell == Shell::Live ? "LIVEROUND" : "BLANKROUND", "");
        dialogueShown_ = 0;
        dialogueT_ = 0.f;
    } else if (f == "HideBurnerPhoneDialogue") dialogue_.clear();
}

} // namespace br::game
