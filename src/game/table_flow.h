// Buckshot Roulette 3DS - the multiplayer table on one console: shows what happened (the events a net::Client hands
// out) with the original's animations, cameras, sounds and waits, and asks this console's player for a choice when it
// is theirs. It decides nothing: every choice is a request to the referee, and the table changes when the event comes.
//
// The room is one scene; the four seats are four copies of the original's player scene, turned to their places. The
// original runs many routines side by side ("await" without waiting for each other): here each is a Seq of its own.
#pragma once
#include <array>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/scene.h"
#include "game/seq.h"
#include "game/table_data.h"
#include "game/table_view.h"
#include "game/text.h"
#include "gfx/renderer3d.h"
#include "net/client.h"

namespace br::game {

class TableFlow {
public:
    // What this console's player may do now.
    enum class Prompt : uint8_t { None, Intake, Place, Turn, Steal, Jammer, Aim };
    struct Input {
        int choose = -1;       // Place: slot. Turn: slot, or kGun. Steal: seat * 8 + slot. Jammer, Aim: a Dir (Self confirms the jammer)
        int hover = -1;        // the same, only pointed at
        bool take = false;     // Intake: take an item
    };
    static constexpr int kGun = kGridSlots;

    // A sound to start, stop or fade. The speaker is a node of the room (seat -1) or of a seat's scene.
    struct Sound {
        enum Kind : uint8_t { Play, Stop, Volume } kind = Play;
        int seat = -1, node = -1;
        int sound = -1;        // Play: not the speaker's own
        float pitch = 1.f, start = 0.f, endTrim = 0.f;
        float gain = 1.f;      // Volume: the speaker's own volume, on top of its place and its bus
    };

    bool init(const std::string& root, uint32_t seed, bool skipIntro, std::string* err = nullptr);
    // Seats this console's player and shows the table empty; the match's events do the rest.
    void begin(int me, const std::array<std::string, kSeats>& names, const TableView& view);
    void update(float dt, net::Client& c, const Input& in);

    // --- what to draw
    Scene& room() { return room_; }
    Scene& stage();                                  // what to draw: the room, or the street or the results' view
    bool atTable() const { return stage_ == Stage::Room; }
    float stageTime() const { return stage_ == Stage::Street ? stageT_ - 1.23f : stageT_; }
    const char* stageName() const {   // for the dev tests: from the moment its camera moves
        return stage_ == Stage::Results ? "results" : stage_ == Stage::Street && beats_ >= 0 ? "street" : nullptr;
    }
    void resultsTexts(std::vector<gfx::Text2D>& out) const;
    const Scene& seatScene(int s) const { return seat_[s].sc; }
    const std::vector<gfx::Prop>& props() const { return props_; }
    const std::vector<gfx::Puff>& puffs() const { return puffs_; }
    const std::vector<gfx::TopLabel>& labels() const { return labels_; }
    int puffMesh(int kind) const { return puffMesh_[kind]; }
    gfx::CameraView camera() const;
    float black() const { return black_; }           // the view blocker over the whole view
    const std::string& dialogue() const { return dialogue_; }
    int dialogueShown() const { return dialogueShown_; }

    // --- what to hear
    std::vector<Sound> takeSounds() { return std::exchange(sounds_, {}); }
    static constexpr int kOutroSpeakers = -2;
    const Scene& speakers(int seat) const { return seat == kOutroSpeakers ? *outro_ : seat < 0 ? room_ : seat_[seat].sc; }
    // A speaker's volume and side for this console's player: its own volume, its distance and its bus.
    void hear(int seat, int node, float& gain, float& pan) const;
    bool polyphonic(int seat, int node) const;       // plays over itself (the original's max_polyphony)
    float musicLowPass() const { return lowPass_; }

    // --- what to choose
    Prompt prompt() const { return prompt_; }
    int me() const { return me_; }
    const TableView& shown() const { return view_; }  // the table as this console has shown it
    Item itemAt(int seat, int slot) const { return seat >= 0 && slot >= 0 && slot < kGridSlots ? table_[seat][slot].item : Item::None; }
    bool canTake(int seat, int slot) const;           // for the prompt: use it, or steal it
    bool canAim(Dir d) const;                         // for the jammer and the shotgun
    int jamChoice() const { return jamDir_; }         // the Dir on the jammer's screen, -1 none
    const std::string& name(int seat) const { return names_[seat]; }
    Vec3 slotWorld(int seat, int slot) const;
    Mat34 seatWorld(int s) const { return seat_[s].world; }
    std::string itemName(Item it) const, itemText(Item it) const;
    const Text& text() const { return text_; }

    bool ended() const { return ended_; }             // the match is over and the view has gone black
    bool busy() const { return playing_ || seq_.busy(); }
    const TableData& data() const { return data_; }
#if BR3DS_DEV
    void devPose(int id, float t);
    int devView(const std::string& socket);
#endif

private:
    // MP_SeparateLerp: x, z and the turn ease one way, the height another
    struct Lerp {
        Vec3 p0, p1, r0, r1;
        float t = 0.f, dur = .3f, curveY = -2.f;
        bool on = false;
        void start(Vec3 fromPos, Vec3 toPos, Vec3 fromRot, Vec3 toRot, float curve = -2.f, float duration = .3f);
        bool step(float dt, Vec3& pos, Vec3& rot);   // false when it isn't moving
    };
    struct Oscillator {        // MP_Oscillate
        int node = -1;
        float amp = 0.f, off = 1.f, freq = 1.f, rest = 0.f, t = 0.f, from = 0.f;
        bool on = false, back = false;
        void start() { t = 0.f; back = false; on = true; }
        void stop() { on = back = false; }
        void home(const Scene& s) { on = false; from = s.node(node).pos.y; t = 0.f; back = true; }
        void update(Scene& s, float dt);
    };
    struct Hand { int main = -1, rest = -1; Lerp lerp; Vec3 pos0, rot0; };   // 0 right, 1 left
    struct Seat {
        Scene sc;
        Mat34 world = Mat34::identity();
        bool here = false, mine = false, alive = false, jammed = false, checked = false, unjam = false;
        int hp = 0, prevHp = 0, startHp = 0;
        Seq seq;               // taking items: everyone at once
        bool taking = false;
        Item held = Item::None;
        int grabHand = 0;      // the next one (R first set, so the first grab is with L)
        Hand hand[2];
        Lerp head;
        Oscillator body, hands, gun;
        int nHead = -1, nLook = -1;
        float lookT = 1.f, lookFrom = 0.f, lookTo = 0.f;
        bool looking = false;
        int nCharge[2][6] = {}, nLed = -1, nDivider[2] = {}, nRoundBase = -1, nRoundPos[3] = {}, nRoundSel = -1, nUi = -1, nWinner = -1;
        int pDividers = -1, pSelector = -1;
        bool blink = false;
        float blinkT = 0.f;
        int nGun = -1, nWindowShell = -1, nEjectShell = -1, nFlashPlane = -1, nCut = -1, nName = -1;
        int pGun[2] = {}, pRecoil[2] = {}, pBox[2] = {}, pItems[2] = {}, pMachine[2] = {};   // first person, third person
        int pEject = -1, pFade = -1, pDeath = -1, pDrop = -1, pCone = -1, pFlash = -1, pCut = -1, pDefib = -1;
        int nHeld[2] = {-1, -1}, nCamera = -1, nDefib = -1, nModel = -1;   // nHeld: the hands on the shotgun
        bool nameShown = true, cleared = false;
    };
    struct TableItem {         // lying on the table, or on its way
        Item item = Item::None;
        int seat = 0;          // whose frame pos and rot are in
        Vec3 pos, rot;
        Lerp lerp;
        float lift = 0.f;      // how far the pointer has raised it
        bool shown = false, carried = false;   // carried: on the remover's magnet, held to it by `grip`
        Mat34 grip = Mat34::identity();
    };
    struct Particle { Vec3 p, v, g; float size, age, life, roll, spin; int kind; };
    struct Cam {
        std::string socket;            // where it stands, or is going
        TableData::Socket from, to;
        Vec3 defibFrom, defibTo;
        int node = -1, lens = -1, defib = -1;   // "camera main parent" (the animations move it too), "user camera"
        float t = 0.f, dur = .6f;
        bool moving = false, started = false;
        float shake = 0.f, h = 0.f, v = 0.f;
    };
    struct Remover { Scene sc; Mat34 world = Mat34::identity(); bool shown = false; int player = -1, carriage = -1; std::vector<int> lamps; };

    Seq& go() { par_.emplace_back(); return par_.back(); }   // a routine beside the others
    void after(float seconds, std::function<void()> fn) { Seq& q = go(); q.wait(seconds); q.call(std::move(fn)); }

    // set-up
    static std::string itemKey(Item it);   // "item3": the original's number for it
    int need(const Scene& s, const char* path) const;                // a node the original has; missing ones are noted
    int needPlayer(const Scene& s, const std::string& path) const;
    void setUpSeat(int s);
    // events
    void play(const TableEvent& e);
    void rebuild(const TableView& v);
    void playRoundStart(const TableEvent& e, const TableView& before);
    void playLoad(int lives, int blanks);
    void passTurn(int to, bool skip);
    void playGrabStart(int s);
    void playGrabbed(int s, Item it);
    void playPlaced(int s, Item it, int slot);
    void playReturned(int s, Item it);
    void playGrabEnd(int s);
    void playUse(const TableEvent& use, const TableEvent& effect);
    void playUseMine(const TableEvent& use);
    void playUseOther(const TableEvent& use);
    void playJammed(int by, int target);
    void playChoiceLost(int s);
    void playGunTaken(int s);
    void playGunDropped(int s);
    void playShot(const TableEvent& e);
    void playWin(int s, bool last);
    void playMatchEnd();
    // the match's beginning and end (table_ends.cpp)
    bool loadEnds(const std::string& root, std::string* err);
    void playIntro();
    void playOutro();
    void leaveStreet();
    void updateEnds(float dt);
    bool streetOnly() const;
    bool stageCamera(gfx::CameraView& v) const;
    void sndResults(const char* what, float pitch);
    // the shot
    void shotOutcome(int s);
    void die(int s, Dir from, int hpNow);
    void revive(int s, bool fromSpectating);
    void defibRevive(bool fromSpectating);
    void barrelRemove(int s);
    void barrelGrow(int s);
    void ejectShell(int s);
    void dropHands(int s);
    void smoke(int s, Dir d);
    void blood(int target, Dir from);
    void burst(int s, const char* path, const Mat34& at, int kind, int kinds);
    void showGun(int s, bool inHand);
    int foley(bool first, const char* what) const;
    // the seats
    void onMethod(int s, const MethodCall& m);
    void look(int s, Dir d);
    void clearDisplay(int s, bool turnOrder = true);
    void updateDisplay(int s, bool healing = false);
    void showCharges(int s, int n);
    void stopBlink(int s);
    void errorSound(int s);
    void flicker(int s, int times, bool endOn);
    void jamOn(int s);
    void jamOff(int s);
    void jamCheck(int s);
    void grabWith(int s, int hand, Item it, bool holding);
    void handsRest(int s, int hand);
    void moveHand(int s, int hand, Vec3 pos, Vec3 rot, float curve, float dur);
    void moveHead(int s, Vec3 rot);
    void layItem(int s, int slot, Item it);
    Dir dirTo(int from, int to) const { return seatDir(from, to); }
    // the room
    void centreTo(int seat);
    void centreToDock();
    void moveCentre(float to, float dur, float curve, bool arms);
    void moveCover(int s, float from, float to);
    void armsOpen(bool open);
    void turnOrder(bool clockwise);
    void clearItems(const std::vector<int>& seats);
    void lightShow(bool on);
    // the jammer in this console's player's hands
    void jamBoot();
    void jamScreen(const char* key);
    void jamLamp(int i, const char* colour);   // 0..2 left, forward, right; 3 confirm; -1 all
    void jamPress(int dir);
    void jamReset();
    void jamStop();
    // camera, sound
    void camGo(const std::string& socket, bool slower = false);
    void shake() { cam_.shake = shakeFor_; }
    void lowPassTo(float hz) { lpFrom_ = lowPass_; lpTo_ = hz; lpT_ = 0.f; lpOn_ = true; }
    void lowPassIn() { lowPassTo(trackHz_); }
    void music(int index, bool open, bool fadeIn);
    void snd(int seat, const char* name, float pitch = 1.f, int sound = -1);   // "user speaker_<name>", or a room path
    void sndStop(int seat, const char* name);
    void fade(int seat, const char* name, float from, float to, float dur, bool stopAtEnd = false);
    // frame
    void updateSeat(int s, float dt);
    void updateCamera(float dt);
    void updateSound(float dt);
    void updateCentre(float dt);
    void updateJam(float dt);
    Mat34 itemWorld(const TableItem& t) const;
    int speakerNode(int seat, const char* name) const;
    void updateItems(float dt, const Input& in);
    void updateParts(float dt);
    void updateLamps(float dt);
    void updatePrompt(net::Client& c, const Input& in);
    void collect();
    float rnd(float a, float b) { return a + (b - a) * (rng_.range(0, 10000) / 10000.f); }
    int swatch(const Scene& s, const char* name) const;
    void paint(Scene& s, int node, int surface, const char* swatchName);   // a material only scripts use

    TableData data_;
    Text text_;
    Rng rng_;
    Scene room_;
    Seat seat_[kSeats];
    Remover remover_[kSeats];
    std::map<int, std::unique_ptr<Scene>> itemScene_;
    TableItem table_[kSeats][kGridSlots];
    TableItem loose_[kSeats];          // out of the box or on its way to the hand
    std::vector<gfx::Prop> props_;
    std::vector<gfx::Puff> puffs_;
    std::vector<gfx::TopLabel> labels_;
    std::vector<Particle> parts_;
    int puffMesh_[3] = {-1, -1, -1};
    std::array<std::string, kSeats> names_;
    int me_ = 0;
    TableView view_;

    Seq seq_;                          // the event now shown
    std::list<Seq> par_;
    bool playing_ = false, used_ = false, ended_ = false, introduced_ = false;
    TableEvent use_;                   // waits for the event that says what it did
    Item lastUse_ = Item::None;
    bool anyGrab_ = false, looksHome_ = false, freeTurn_ = false;   // freeTurn_: the same player goes on
    float grabEndAge_ = 0.f;
    TableEvent phone_;
    int rounds_ = 3;

    // the street before the match and the results after it
    enum class Stage : uint8_t { Room, Street, Results } stage_ = Stage::Room;
    std::unique_ptr<Scene> outside_, outro_;
    bool skipIntro_ = false, counting_ = false, concluded_ = false;
    std::vector<int> nClub_, nStreet_;
    int beats_ = -1, streetGone_ = 0, resultsShown_ = -1;
    float stageT_ = 0.f, beatT_ = 0.f, shakeT_ = 0.f, shakeH_ = 0.f, shakeV_ = 0.f;
    float resultsTypeT_ = 0.f, pivotT_ = 0.f, fireT_[6] = {-1, -1, -1, -1, -1, -1}, exitT_ = -1.f, count_ = 10.9f;
    net::Results results_;

    Prompt prompt_ = Prompt::None;
    int hover_ = -1;

    Cam cam_;
    float shakeFor_ = .3f, shakeBy_ = 1.f, age_ = 0.f;
    float black_ = 1.f, blackFrom_ = 1.f, blackTo_ = 1.f, blackT_ = 0.f, blackDur_ = 0.f, blackCurve_ = 1.f;
    void blackTo(float to, float dur, float curve) { blackFrom_ = black_; blackTo_ = to; blackT_ = 0.f; blackDur_ = dur; blackCurve_ = curve; if (dur <= 0.f) black_ = to; }
    std::string dialogue_;
    int dialogueShown_ = 0;
    float dialogueT_ = 0.f;

    // the shot being shown
    int shooter_ = -1, target_ = -1, damage_ = 0, targetHp_ = 0;
    Shell shell_ = Shell::Blank, ejected_ = Shell::Blank;
    bool lastShell_ = false, sawed_ = false, fastRevival_ = false, spectating_ = false, finalShot_ = false;
    std::string camBefore_;

    // the centrepiece
    int nPivot_ = -1, nRoomGun_[4] = {-1, -1, -1, -1}, nRoomCut_ = -1, pRoomCut_ = -1, pDock_[2] = {-1, -1};
    int centreSeat_ = 0, turnSeat_ = -1;
    bool docked_ = false, armsOpen_ = false, armLocked_[2] = {true, true}, fromDock_ = false, centreHeard_ = false, armsHeard_ = false;
    float centreFrom_ = 0.f, centreGoal_ = 0.f, centreY_ = 0.f;
    unsigned centreNo_ = 0;
    float centreT_ = 0.f, centreDur_ = .3f, centreCurve_ = 2.f;
    bool centreMoving_ = false;
    struct Arm { int node = -1; Vec3 closed, open; Vec3 pos; Lerp lerp; } arm_[2];
    float gunFade_ = -1.f;             // the table's shotgun appearing again

    int nTurn_ = -1, pTurn_ = -1, pMachine_ = -1, pFlashEnv_ = -1, pReviveEnv_ = -1, pMover_ = -1;
    int nShells_[10] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int nCentreLight_ = -1, nShow_ = -1, nShowSub_[2] = {-1, -1}, nWall_ = -1, nNeedle_ = -1, nBlinker_ = -1, nRoomModel_ = -1;
    float gunLift_ = 0.f, saturation_ = 1.f;
    float centreLight_ = 0.f, lightFrom_ = 0.f, lightTo_ = 0.f, lightT_ = 1.f;
    bool showOn_ = false;
    float showT_ = 0.f, wallT_ = 0.f, needleT_ = 0.f, needleFrom_ = 0.f, needleTo_ = 0.f, blinkerT_ = -1.f;
    struct Cover { int node = -1; Lerp lerp; } cover_[kSeats];
    struct RandomLamp { int node = -1; float r1 = 1.f, r2 = 1.f, t = 0.f; };
    std::vector<RandomLamp> lamps_;
    int nMeter_[2][10] = {};
    float meterT_ = 0.f, ringSpeed_ = .1f;

    // sound
    std::vector<Sound> sounds_;
    struct Fade { int seat, node; float from, to, t, dur; bool stop; };
    std::vector<Fade> fades_;
    float lowPass_ = 416.f, lpFrom_ = 0.f, lpTo_ = 0.f, lpT_ = 0.f, lpDur_ = 4.f, trackHz_ = 416.f;
    bool lpOn_ = false;
    float bus_ = 1.f, busFrom_ = 0.f, busT_ = -1.f;   // the interactions and the music: off while dead

    // the jammer
    int nJamScreen_ = -1, nJamLine_[15] = {}, nJamLamp_[4] = {}, nJamName_ = -1;
    int nJamGlass_ = -1;               // the screen's material
    int jamDir_ = -1, jamAsk_ = -1;    // jamAsk_: the seat to ask the referee for
    std::string jamName_;
    float jamLoop_ = -1.f;
    int jamBeeps_ = 0;
    bool jamReady_ = false;
    std::string jamText_;
};

} // namespace br::game
