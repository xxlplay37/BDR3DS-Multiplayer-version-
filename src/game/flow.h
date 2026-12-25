// Game flow: plays a match on the table scene. It asks Rules what happens and stages it with the
// original's animations, camera moves and text, in the same order and with the same pacing.
// Platform-free: the 3DS main loop feeds Input and draws camera(), props() and the text it exposes.
#pragma once
#include <functional>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdlib>

#include "engine/scene.h"
#include "game/layout.h"
#include "game/rules.h"
#include "game/seq.h"
#include "game/text.h"
#include "gfx/renderer3d.h"

namespace br::game {

struct Input {
    bool a = false, b = false, x = false, y = false;
    bool l = false, r = false, start = false, select = false;
    bool up = false, down = false, left = false, right = false;
    // touch: move the prompt's cursor here first (item slot 0..7, 8 = shotgun; shoot: 0 self, 1 dealer);
    // -1 = no touch. Combined with a = true it also confirms.
    int pick = -1;
    // the signature machine's keys: a letter 'a'..'z', '\b' backspace, '\n' enter (0 = none)
    char key = 0;
};

// What the player knows about the shells left in the gun: from the magnifier, the burner phone and the
// inverter (never more than the original lets them deduce).
enum class Known : int8_t { Unknown = -1, Blank = 0, Live = 1 };

// Item keys in the game's own text (names; "<key> DESC" = description).
const char* itemTextKey(Item it);

// What the player is being asked right now (drives the bottom screen and the buttons).
// the lifetime stats file (EndingManager's player stats): shots, ejected, doors, cigs, rounds beat, ml, cash
void readLifetimeStats(int v[7]);
void writeLifetimeStats(const int v[7]);

enum class Prompt : uint8_t {
    None,          // watching
    PlaceItem,     // choose a free grid slot for the item in hand
    Turn,          // pick an item or the shotgun
    ShootChoice,   // shotgun in hand: self or dealer
    Steal,         // adrenaline: pick a dealer item
    Continue,      // press A (death / batch end messages)
    WaiverPickup,  // the release form lies on the table: A / tap picks it up
    Signature,     // the signature machine: type a name (6 letters), enter signs
    Door,          // the intro: open the door in front of you (bathroom, then backroom)
    Briefcase,     // the ending: A opens the left latch, the right latch, then the lid
    DoubleOrNothing,  // the double nothing machine: YES (cursor 0) or NO (1)
    PillChoice,       // the bathroom pills: CONSUME PILLS? YES (0) or NO (1)
    Crt               // the bathroom CRT: its keys < > WINDOW EXIT (pick 0..3)
};

class CameraRig {
public:
    void snap(const CamSocket& s) { from_ = to_ = s; t_ = 1.f; }
    void go(const CamSocket& s, float dur = 0.6f) { from_ = current(); to_ = s; t_ = 0.f; dur_ = dur; }
    void update(float dt) { if (t_ < 1.f) t_ = std::min(1.f, t_ + dt / dur_); }
    bool moving() const { return t_ < 1.f; }
    CamSocket current() const;
    const std::string& target() const { return to_.name; }
    gfx::CameraView view() const;

private:
    CamSocket from_, to_;
    float t_ = 1.f, dur_ = 0.6f;
};

class Flow {
public:
    bool init(Scene& table, const char* romfsDir);
    void begin(Mode mode, uint32_t seed);
    void update(float dt, const Input& inRaw);
    void devJumpBatch(int batch);
    void devSpook();   // dev: batch 2 with the release-form scare on its next grab (god.dat ignored)
    // dev: a live shot's effects, then the defib revival (no rules change)
    void devDie() { seq_.clear(); prompt_ = Prompt::None; blackout_ = true; seq_.wait(1.f); seq_.call([this] { revivalBathroom(); }); }
    void devFire() { fireLive(); sfx("speaker parent/gunshot_live"); seq_.wait(0.08f); seq_.call([this] { blackout_ = true; }); queueRevive(); }
    // dev: the dealer at 1 charge and a live shell in the chamber (testing the killing shot and the win)
    // dev: straight to the final batch (its cutter setup) / a wire cut at the next turn
    void devFinal() {
        seq_.clear();
        prompt_ = Prompt::None;
        rules_.startBatch(2);
        take();
        held_ = Item::None;
        syncItemProps();
        batchIntro();
    }
    void devWire(int side) { wireReq_[side] = true; }
    void devHeaven() { heavenReq_ = true; }
    // DeathManager.MainDeathRoutine after the player's wire was cut: heaven.tscn (run by the app). True once.
    bool takeHeaven() { bool r = heavenReq_; heavenReq_ = false; return r; }
    // ... and after a death in double or nothing: main.tscn reloads as a fresh game (endless is per scene). True once.
    bool takeRestart() { bool r = restartReq_; restartReq_ = false; return r; }
    // Heaven's RETRY (death.tscn -> main.tscn, entering from the true death): the bathroom intro without the pills,
    // the same batch, the dealer greeting with a low-pitched "..."
    void retryAfterTrueDeath(uint32_t seed);
    bool lowVoice() const { return lowVoice_; }   // DialogueManager.dealerLowPitched: the clicks at 0.2 .. 0.3
    // dev: the dealer's sawn-off shot at the player (not lethal). The player on 4 lives, a handsaw for the dealer, a blank then a live: the player's
    // blank at the dealer passes the turn, and the dealer, knowing the last shell is live, saws and shoots the player
    void devSawKill() { rules_.devSetHealth(Side::Player, 4); rules_.devGiveItem(Side::Dealer, Item::Handsaw); rules_.devSetShells({Shell::Blank, Shell::Live, Shell::Blank, Shell::Blank}); rules_.devDealerKnows(1); rules_.devCuff(Side::Player); syncItemProps(); refreshHealth(); }
    void devLethal() { rules_.devLastRound(); rules_.devSetHealth(Side::Dealer, 1); rules_.devSetShells({Shell::Live, Shell::Blank}); refreshHealth(); }
    // the counter's runtime text: the signed name, and "<NAME> WINS!" (tr PLAYERWIN) while it shows
    int playerNameNode() const { return nPlayerName_; }
    int playerWinNode() const { return nPlayerWin_; }
    void devLastShell() { rules_.devSetShells({game::Shell::Blank}); }   // dev: one blank left, so the next shot ends the load
    void devLiveShell() { rules_.devSetShells({game::Shell::Live, game::Shell::Blank, game::Shell::Blank}); }
    // dev: on your turn, give yourself the item and use it at once (as choosing its slot and pressing A)
    void devUse(Item it) {
        if (prompt_ != Prompt::Turn) return;
        rules_.devGiveItem(Side::Player, it);
        syncItemProps();
        for (int s = 0; s < kGridSlots; s++)
            if (rules_.inventory(Side::Player).slots[s].item == it && rules_.canUse(s)) { cursor_ = s; playerUse(s, false); return; }
    }
    // dev: the dealer on his last charge and a live shell up next (a shot at him ends the round)
    void devDealerLast() { rules_.devSetHealth(Side::Dealer, 1); rules_.devSetShells({Shell::Live, Shell::Blank}); refreshHealth(); }
    void devCuffMe() { rules_.devCuff(game::Side::Player); if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, true); play(pCuffBar_, "RESET"); }
    void devCuffEnd() { rules_.devCuff(Side::Dealer); rules_.devSetShells({Shell::Blank}); play(pDealerHands_, "dealer get handcuffed"); }   // dev: the dealer cuffed on the last shell
    // A run started from the title: MenuManager.Start clears the save before main.tscn loads, so the waiver, the
    // name and the first-time introductions all come back. (A retry after death keeps them, as the save does.)
    void newRun();
    void devSigned() { signed_ = true; name_ = "dev"; skipIntro_ = true; }   // dev: skip the intro and the waiver
    int introStage() const { return introStage_; }   // 0 bathroom door, 1 backroom door
    void devGive(Item it, Side who = Side::Player) { rules_.devGiveItem(who, it); syncItemProps(); }   // dev: abandon the current sequence and start a batch

    gfx::CameraView camera() const;
    const std::vector<gfx::Prop>& props() const { return props_; }
    bool boxOut() const { return boxOut_; }   // item distribution: the bottom screen stays on your table
    const std::string& dialogue() const { return dialogue_; }
    int dialogueSerial() const { return dialogueSerial_; }   // changes whenever a line is (re)shown: restart typing
    bool blackout() const { return blackout_; }
    // the muzzle flash's contrast spike over the frame's own (0.8): 2.65 -> 0.8 on Godot's two-key cubic, as a
    // factor (1 = none)
    float muzzleContrast() const {
        if (muzzleT_ < 0.f || muzzleT_ >= 0.3f) return 1.f;
        float u = muzzleT_ / 0.3f, c = 2.65f + (0.8f - 2.65f) * (0.5f * u + 1.5f * u * u - u * u * u);
        return c / 0.8f;
    }
    // anim_pp "adrenaline brightness": the environment's brightness 1.49 -> 3.49 in 0.4 s, held to 2.7 s, back
    // by 8 s; as a multiplier on the lights (1 = normal)
    float brightness() const {
        float b = 1.f;
        if (adrT_ >= 0.f) {
            float k = adrT_ < 0.4f ? adrT_ / 0.4f : adrT_ < 2.7f ? 1.f : std::max(0.f, 1.f - (adrT_ - 2.7f) / 5.3f);
            b = 1.f + k * (3.49f / 1.49f - 1.f);
        }
        // anim_pp "revival brightness": the environment brightness 5.44 -> 1.49 over 4 s, from the moment you are
        // brought back (the view overexposed, settling)
        if (revivalT_ >= 0.f) b = std::max(b, 1.f + (1.f - revivalT_ / 4.f) * (5.44f / 1.49f - 1.f));
        return b;
    }
    // the view shown at once (DeathManager hides the view blocker; no fade from black). Read once.
    bool takeSnapIn() { bool s = snapIn_; snapIn_ = false; return s; }
    // anim_pp "brightness fade out" / "fade in": the environment brightness 1.49 <-> 0.01 over 2 s. Godot's
    // brightness scales the whole frame, so it is drawn as black over the view: ppBlack() = 1 - ppMul()
    float ppBlack() const { return 1.f - ppMul(); }
    float ppMul() const {
        if (ppT_ < 0.f) return 1.f;
        float k = std::min(1.f, ppT_ / 2.f);
        float v = ppFrom_ + (ppTo_ - ppFrom_) * k;
        return v;
    }
    const std::vector<gfx::Puff>& puffs() const { return puffs_; }
    // sound cues raised since the last call (names from the audio table), oldest first
    struct Cue { std::string node; float pitch = 1.f; int sound = -1; bool stop = false; float fadeTo = -1.f, fadeDur = 0.f; };   // fadeTo >= 0: the speaker's volume fades to that fraction over fadeDur (starting it silent if it is not playing; stopped at 0)   // sound -1: the node's own   // node path of an AudioStreamPlayer in the table scene
    std::vector<Cue> takeSounds() { std::vector<Cue> v; v.swap(sounds_); return v; }
    // MusicManager: the batch's track (sound id, -1 none), its low-pass cutoff and gain (speakers off while dead)
    int musicSound() const;
    float musicLowPass() const;
    float musicGain() const { return blackout_ || speakersOff_ ? 0.f : musicVol_; }
    Prompt prompt() const { return prompt_; }
    // DialogueManager's click: soundArray_clicks[3], or [0] while the bathroom revival talks (IntroManager)
    int dialogueClickSound() const { return layout_.snd("dialogue manager.soundArray_clicks", revivalClicks_ ? 0 : 3); }
    int cursor() const { return cursor_; }
    int shootCursor() const { return shootCursor_; }
    Item heldItem() const { return held_; }
    const Rules& rules() const { return rules_; }
    Rules& rulesMut() { return rules_; }   // dev hooks
    Rules& rulesForDev() { return rules_; }
    float segmentAlpha() const { return segmentAlpha_; }
    float stealTimeLeft() const { return stealTimer_; }
    int shownHealth(Side s) const { return shownHp_[(int)s]; }
    const Text& text() const { return text_; }
    const Layout& layout() const { return layout_; }
    const std::vector<Known>& knownShells() const { return known_; }   // [0] = chamber
    bool shellsAnnounced() const { return announced_; }   // the load's mix has been shown and said
    int actor() const { return actor_; }                  // whose turn is being staged: 0 none, 1 player, 2 dealer
    bool counterOn() const { return counterOn_; }
    // SPLIT TABLE (experimental): the top screen shows the dealer's half, its bottom edge on the bottom screen's top
    // edge (the Monitor works the camera out from its own view of your half)
    void setSplitCamera(const gfx::CameraView& v) { splitCam_ = v; splitCamOk_ = true; }
    bool splitShown() const { return dealerViewK_ > 0.5f; }
    int loadedLives() const { return loadLives_; }
    int loadedBlanks() const { return loadBlanks_; }
    bool playerTurnNow() const { return rules_.turn() == Side::Player && rules_.phase() == Phase::PlayerTurn; }
    Scene* itemScene(Item it) const { return itemScene_[(int)it]; }
    Mat34 itemIconWorld(Item it) const;
    Vec3 slotWorld(int side, int slot) const { return gridWorld(side, slot, Item::None).origin(); }
    Vec3 gunWorld() const { return nGun_ >= 0 ? table_->node(nGun_).world.origin() : Vec3{}; }
    Scene* tableScene() const { return table_; }
    bool itemMoving() const { return move_.on; }
    // the killing shot on the dealer (ShotgunShooting): time slows to 0.2 and eases back to 1 over 7 s
    // (TimeScaleManager, ease 0.4), the speakers pitched with it, and the blood splatter over the view
    float timeScale() const { return timeScale_; }
    int splatterFrame() const { return splatFrame_; }      // -1 none, 0..3 the four layers
    float splatterAlpha() const { return splatAlpha_; }
    // the pitch-shifted speakers (music among them) go 0.1 -> their own pitch on the same ease
    float slowPitch() const { return slowPitch_; }
    // the waiver: the typed letters (0 = empty), the entry marker, the screen's letter nodes (for drawing
    // them over the machine's screen on the top screen) and the signed name
    const char* signatureLetters() const { return letters_; }
    int signatureMarker() const { return marker_; }
    bool signatureScreenOn() const { return machineOn_; }
    int signatureLetterNode(int i) const { return nLetter_[i % 6]; }
    int signatureMarkerNode() const { return nMarker_; }
    // the machine's keys (0..25 a..z, 26 backspace, 27 enter) and its parent, for the bottom screen
    int signatureKeyNode(int k) const { return nKey_[k % 28]; }
    int signatureStripNode(int i) const { return nStrip_[i % 6]; }   // the form's ENTER NAME strip
    int signatureSeparateNode(int i) const { return nSigned_[i % 6]; }   // the same letters on the loose form
    int signatureMachineNode() const { return nMachine_; }
    int signaturePunched() const { return punched_; }
    const std::string& playerName() const { return name_; }
    void devName(const std::string& s) { name_ = s; }
    // DEALER / YOU: fade-in (0..1) and the brightness of each (0 you, 1 dealer; 0.4 .. 1.0)
    float decisionFade() const { return textFade_; }
    float decisionTint(int k) const { return textTint_[k & 1]; }   // how the item sits on the table (player's first slot)
    float speed = 1.f;           // dev: fast-forward

    // the ending (BriefcaseMachine, EndingManager)
    bool endingOn() const { return ending_; }
    float endingBlack() const { return endBlack_; }          // the view blocker over everything, 0..1 (-1: not ending)
    bool endingDone() const { return endDone_; }             // faded out after a key: back to the title
    void endingTexts(std::vector<gfx::Text2D>& out) const;   // CONGRATULATIONS, the stats, PRESS ANY KEY
    void devEnding();
    void devDouble();   // dev: straight to the double or nothing machine (as if three endless batches were won)
    // double or nothing (RoundManager.BeginScoreLerp / Response)
    int donCursor() const { return donCursor_; }
    // the bathroom pills (IntroManager): shown once double or nothing is unlocked, not after a death
    bool pillsOffered() const { return pillsOn_ && introStage_ == 0; }
    int doorCursor() const { return doorCursor_; }
    int pillCursor() const { return pillCursor_; }
    float pillUi() const { return pillUi_; }
    bool pillsUnlocked() const { return pillsUnlocked_; }
    void pillTexts(std::vector<gfx::Text2D>& out) const;
    // the item (or the shotgun) pointed at, its name and description over the bottom of the top screen as the
    // original's "item description" labels; touch is the slot read with the stylus, or -1
    void itemTexts(std::vector<gfx::Text2D>& out, int touch) const;
    bool donScoreOn() const { return donScoreOn_; }
    bool donTextOn() const { return donTextOn_; }
    int donScore() const { return donShown_; }
    int donScoreNode() const { return nDonScore_; }
    int donTextNode() const { return nDonText_; }
    int donKeyNode(int k) const { return nDonKey_[k]; }
    int donMachineNode() const { return nDonMachine_; }
    // the bathroom CRT (CRT, IntroManager.Interaction_CRT): an old terminal in the wall with the lifetime stats
    // (the door prompt's third choice, beside the pills); keys 0 left, 1 right, 2 window, 3 exit
    int crtKeyNode(int k) const { return nCrtKey_[k]; }
    int crtNode() const { return nCrt_; }
    float crtFlash(int k) const { return crtFlash_[k]; }
    struct LabelText { int node; std::string text; };
    const std::vector<LabelText>& crtLabels() const { return crtLabels_; }   // runtime texts on the screen's labels                                         // dev: straight to the briefcase machine

private:
    struct Stats { int shots = 0, ejected = 0, doors = 0, cigs = 0, beerMl = 0; } stats_;
    void startEnding();
    void startDoubleOrNothing();
    void donResponse(bool yes);
    void takePills();
    void selectPill(bool yes);
    // the CRT
    void setCrt(bool hole);
    void takeCrt();
    void crtBootup();
    void crtPress(int k);
    void crtCycleWindow();
    void crtExit();
    void crtUpdate(float dt);
    void crtSetPart(int i, const std::string& s);
    int nCrt_ = -1, nCrtWall_ = -1, nRestroom_ = -1, nCrtMask_ = -1, nCrtStatsParent_ = -1, nCrtBoardParent_ = -1;
    int nCrtNoCon_ = -1, nCrtKey_[4] = {-1, -1, -1, -1}, nCrtIcon_[4] = {-1, -1, -1, -1}, pCrtIconFade_ = -1;
    int nCrtPart_[6] = {-1, -1, -1, -1, -1, -1}, nCrtValue_[7] = {-1, -1, -1, -1, -1, -1, -1};
    std::vector<int> crtNormal_, crtBroken_, crtBoot_, crtLogo_, crtStats_;
    float crtFlash_[4] = {}, crtKeyT_[4] = {-1.f, -1.f, -1.f, -1.f}, crtPartT_[6] = {};
    bool crtPartLoop_[6] = {}, crtViewing_ = false, crtOn_ = false;
    float dealerViewK_ = 0.f;   // SPLIT TABLE: how far the top screen has moved to the dealer's half (0..1)
    gfx::CameraView splitCam_;
    bool splitCamOk_ = false;
    float crtZoom_ = 0.f;   // ours: the top view eased in onto the screen while it is on (its text is tiny at 400 x 240)
    int nCrtScreen_ = -1;
    int crtNums_[6][8] = {}, crtWindow_ = 3;
    std::vector<LabelText> crtLabels_;
    bool pillsUnlocked_ = false, pillsOn_ = false;
    int doorCursor_ = 0, pillCursor_ = 1;
    float pillUi_ = 0.f, pillUiTo_ = 0.f;
    int nPills_ = -1, nPillYes_ = -1, nPillNo_ = -1, pPillFlicker_ = -1, pLightRevert_ = -1;
    float runTime_ = 0.f;                 // seconds of play this run (the time-based score)
    bool donDoubling_ = false, donScoreOn_ = false, donTextOn_ = false, endlessEnding_ = false;
    int donRounds_ = 0, donPrev_ = 0, donStart_ = 0, donEnd_ = 0, donShown_ = 0, donCursor_ = 0;
    float donLerpT_ = -1.f;
    int nDonScore_ = -1, nDonText_ = -1, nDonKey_[2] = {-1, -1}, nDonMachine_ = -1;
    int pDonMachine_ = -1, pDonKey_[2] = {-1, -1};
    void openBriefcase();
    void beginEndingScene();
    void updateEnding(float dt, const Input& in);
    bool ending_ = false, endDone_ = false, endWaitKey_ = false, carScene_ = false;
    float endAmbT_ = -1.f;   // EndingManager.AmbienceFade: the car's drive ambience fades in 55 s into the ending
    int latches_ = 0;
    float env0_[3] = {-1, -1, -1};   // the scene's own brightness / contrast / saturation
    float endBlack_ = -1.f, endBlackFrom_ = 0.f, endBlackTo_ = 0.f, endBlackT_ = -1.f, endBlackDur_ = 1.f;
    float endT_ = 0.f, typeT_ = -1.f, anyKeyT_ = -1.f;
    int typed_ = 0;
    float unlockT_ = -1.f, unlockFadeT_ = -1.f, unlockFade_ = 1.f;   // the double or nothing unlock line
    int unlockTyped_ = 0;
    float fireT_[6] = {-1, -1, -1, -1, -1, -1};
    std::string endStat_[5];   // the stats' figures
    std::string endLine_[7];   // 0..5 the stats, 6 congratulations
    void endFade(float from, float to, float dur) { endBlackFrom_ = from; endBlackTo_ = to; endBlackDur_ = dur; endBlackT_ = 0.f; endBlack_ = from; }

    // routines (queue steps on seq_)
    void batchIntro();
    void roundStart();
    void grabNextItem();
    void dealerItemsAppear();
    void showShells();
    void loadShotgun();
    void playerTurn();
    void playerUse(int slot, bool stolen);
    void playerShoot(Target t);
    void dealerTurn();
    void dealerAct(const DealerAction& a);
    void afterTurn();
    void playerDeath(bool trueDeath);
    void revivalBathroom();   // IntroManager.RevivalBathroomStart
    // HandManager.PickupItemFromTable: the dealer reaches for an item (side 1 his own, 0 the player's when
    // stealing), holds it in his hand and brings it back; queued on seq_
    void dealerPickup(Item it, int side, int slot, bool stealing);
    void updateHand(float dt);
    void resetDealerHands();
    void dealerUseSound(Item it);
    void showClub();
    void dealerDeath(bool byPlayer = false);
    void batchWon();

    // helpers
    void say(const std::string& s) { dialogue_ = s; dialogueSerial_++; }
    void hush() { dialogue_.clear(); }
    void camGo(const char* socket);
    void play(int player, const char* anim);
    float animLen(int player, const char* anim) const;
    void setNodeVisible(const std::string& path, bool v);
    void refreshHealth();
    void take();
    void setCounterOn(bool on);                 // collect rules events into pending_
    void queueRegrow();
    void setSegmentAlpha(float a);
    void syncItemProps();
    void setShellProps(int count, const std::vector<Shell>* seq);
    void placeShellProps();
    void onMethod(const MethodCall& c);
    void tintEject(int side, Shell s);
    Mat34 itemParentWorld() const;
    Mat34 gridWorld(int side, int slot, Item it) const;

    Scene* table_ = nullptr;
    Layout layout_;
    Text text_;
    Rules rules_;
    Seq seq_;
    CameraRig cam_;
    std::vector<gfx::Prop> props_;
    std::vector<Scene*> owned_;
    Scene* shellScene_[2] = {nullptr, nullptr};
    Scene* itemScene_[kItemCount] = {};
    std::string dialogue_;
    bool blackout_ = false;
    bool speakersOff_ = false;   // DeathManager.DisableSpeakers (the pills): music off, the picture kept
    Prompt prompt_ = Prompt::None;
    int cursor_ = 0, shootCursor_ = 1;
    Item held_ = Item::None;
    int shownHp_[2] = {0, 0};
    std::vector<Event> pending_;     // rules events not yet staged
    Shell lastShot_ = Shell::Blank;
    Shell lastEjectBeer_ = Shell::Blank;

    // animation players
    int pShotgun_ = -1, pDealerHands_ = -1, pDealer_ = -1, pPlayerItems_ = -1, pLoadHand_ = -1;
    int pCompartment_ = -1, pEject_[2] = {-1, -1}, pEjectFade_[2] = {-1, -1}, pFlicker_[2] = {-1, -1};
    // ShellEjectManager.FadeOutShell: the ejected shell's materials fade to alpha 0 over 1 s; here the shell node
    float ejectFadeT_[2] = {-1.f, -1.f};
    // DefibCutter (the final batch): the cutter's setup, the wire cuts at the next turn, the broken displays
    bool cutterReady_ = false, cutterDialogueRead_ = false, cutDialogueSent_ = false, trueDeathSetup_ = false;
    bool wireReq_[2] = {}, displayBroken_[2] = {};
    int pCutter_ = -1, pBlade_[2] = {-1, -1}, nConsole_[5] = {-1, -1, -1, -1, -1};
    int nWireNormal_[2] = {-1, -1}, nWireBroken_[2] = {-1, -1}, nErrorUi_[2] = {-1, -1};
    void cutterSetup();
    void cutWire(int side, const char* backTo);
    void defibError();
    void resetCutter();
    // ShellSpawner: from the final batch on (playerData.skippingShellDescription, for the rest of the run) the
    // shell counts are not read out; the first time "DRILL" is (skipDialoguePresented, until the scene reloads)
    bool skipShellDesc_ = false, drillSaid_ = false;
    // HealthCounter.SwapSkullSymbols: the final batch's broken / skull charge symbols (layer 1 on) in place
    // of their bolts (layer 1 off); the skull nodes and their parents
    std::vector<int> nSkull_;
    bool skullsSwapped_ = false;
    void swapSkulls(bool on);
    void fadeEject(int side);
    void setEjectAlpha(int side, float transparency);
    int pCuffBar_ = -1;
    int nHandL_ = -1, nHandR_ = -1, nCuffBar_ = -1, nExamine_ = -1, nEjectMesh_[2] = {-1, -1};
    int nShellParent_ = -1, nItemParent_ = -1, nViewblocker_ = -1;
    // "clear items": SetupItemClear puts each item under the compartment it sits on, which drops into the table
    // with it; the compartments' world at the start, to carry the items by how far each has moved since
    int nComp_[4] = {-1, -1, -1, -1};
    Mat34 compStart_[4];
    bool clearRide_ = false, compStartPending_ = false;
    int nHealth_[2][7];
    int nGrid_[2][kGridSlots];
    float stealTimer_ = 0.f;
    int nSegment_ = -1;
    int dialogueSerial_ = 0;
    // the player's item in motion (ItemManager.LerpItem): briefcase -> hand, then hand -> slot
    struct ItemMove { bool on = false; Item it = Item::None; Vec3 p0, r0, p1, r1; float t = 0, dur = 0.45f; int slot = -1; };
    ItemMove move_;
    // an item being used, gliding from its slot toward the hand (ItemInteraction.PickupItemFromTable)
    struct ItemLift { bool on = false; Item it = Item::None; int side = 0; Vec3 p0, r0, p1, r1; float t = 0; };
    ItemLift lift_;
    float hover_[2][kGridSlots] = {};          // 0..1 lift of each grid item (pointed at)
    float gunHover_ = 0.f;                     // 0..1 the shotgun's slide while pointed at (its PickupIndicator)
    Mat34 itemRootInv_[kItemCount];
    Vec3 itemRootScl_[kItemCount];
    Mat34 liftFix(int side, Item it, float amount) const;
    float shake_ = 0.f, shakeH_ = 0.f, shakeV_ = 0.f;   // CameraShaker (live shot)
    int nGun_ = -1, nGridHint_ = -1, pGridHint_ = -1;
    bool gridHintShown_ = false;
    float gridHintT_ = 0.f;   // ItemGridIndicator: once per session (no save yet)
    Vec3 gunPos_;
    float gunShakeT_ = 0.f;
    bool gunShaking_ = false;
    void updateShakes(float dt);
    // effects
    struct SmokeP { Vec3 p, v; float age = 0, life = 6, s0 = 1; bool muzzle = true; int burst = -1; Vec3 g{0, 0, 0}; float a0 = 0.054f, c0 = 1, c1 = 1; int light = -1; };
    std::vector<SmokeP> smoke_;
    std::vector<gfx::Puff> puffs_;
    // every other smoke emitter (the cigarette's lighter and exhale, the chamber, the smoking man), run from its own
    // process settings while the animations switch it on
    struct Emitter { int node; float acc = 0.f; bool was = false; int light = -1; };   // light: its own OmniLight (child or sibling)
    std::vector<Emitter> emitters_;
    void updateEmitters(float dt);
    // HealthCounter.UpdateDisplayRoutineCigarette: camera to the counter, the new charge 0.8 s on, back 0.7 s later
    float cigT_ = -1.f;
    bool cigDealer_ = false;
    int cigMed_ = 0;   // HealthCounter.overriding_medicine: 1 adding (beep), 2 losing (noise)
    int nMuzzleModel_ = -1, nMuzzleLight_ = -1, nSmoke_ = -1, nSmokeChamber_ = -1, nDefib_ = -1, pDefib_ = -1;
    int nTextYou_ = -1, nTextDealer_ = -1;
    bool muzzleFresh_ = false;
    float revivalT_ = -1.f;
    bool snapIn_ = false;
    float muzzleT_ = -1.f, revival_ = 0.f, textFade_ = 0.f, textTint_[2] = {0.4f, 0.4f};
    std::vector<Cue> sounds_;
    bool musicOn_ = false;
    // MusicManager: EndTrack stops the music; LoadTrack_FadeIn restarts it from silence over 5 s
    float musicVol_ = 1.f, musicFadeT_ = -1.f, musicResumeT_ = -1.f;
    bool finalShotFired_ = false;
    void endTrack() { musicOn_ = false; musicResumeT_ = -1.f; }
    void loadTrackFadeIn() { musicOn_ = true; musicVol_ = 0.f; musicFadeT_ = 0.f; }
    // the intro (IntroManager): the bathroom, then the backroom door; the camera follows the animated Camera node
    int nCamera_ = -1, pIntro_ = -1;
    std::vector<int> nClub_;            // Blockout.objArray_club, hidden when the game begins
    bool introCam_ = false, skipIntro_ = false, fromIntro_ = false;
    int introStage_ = 0;
    float filterT_ = -1.f, filterFrom_ = 0.f, filterTo_ = 0.f;   // FilterController.BeginPan (5 s, ease 0.4)
    float lobbyKickT_ = -1.f;
    float introEndT_ = -1.f;
    int pClubHit_ = -1;          // BpmLight: the club light under the balcony re-hit on every beat
    float bpmT_ = 0.f;
    float adrT_ = -1.f, adrBackT_ = -1.f;   // AdrenalineHit: brightness curve time; the filter's pan back
    bool bpmOn_ = false;
    bool boxOut_ = false;
    int nHeadNormal_ = -1, nHeadCrushed_ = -1;   // DealerIntelligence.SwapDealerMesh: crushed from his first death on
    void setDealerCrushed(bool on);
    // the dealer's hands (HandManager)
    int nHandsRoot_ = -1, nHandParent_[2] = {-1, -1}, nHandDef_[2] = {-1, -1}, pHeadLook_ = -1;
    int nHandItem_[kItemCount];
    Vec3 handOrigPos_[2], handOrigRot_[2];
    struct HandLerp { bool on = false; int hand = 0; Vec3 p0, r0, p1, r1; float t = 0.f; } hl_;
    // HandcuffManager.CheckPlayerHandCuffs_Animation: the camera turns to the player's cuffs, they are tried at
    // 0.6 s, and at 1.4 s the camera turns back to where it was (-1: not running)
    float cuffCheckT_ = -1.f;
    std::string cuffPrev_;
    void updateCuffCheck(float dt);
    bool grabFreeze_ = false;   // the dealer's items stay on the table until his hand reaches them
    Inventory grabInv_[2];
    float ppT_ = -1.f, ppFrom_ = 1.f, ppTo_ = 1.f;
    bool revivalMusic_ = false;   // MusicManager: the batch's second loop, once, after a revival
    bool welcomeBack_ = false;    // MainBatchSetup after a revival: "WELCOME BACK."
    bool greetPending_ = false;   // !dealerHasGreeted: the first batch setup after a (re)load greets ("..." or WELCOME)
    bool heavenReq_ = false, restartReq_ = false, lowVoice_ = false;
    // the nodes the bathroom exit animates (the doors kicked open, the player's leg), as the scene loaded them: a
    // revival puts them back (the original reloads the scene; here the doors stayed open, the bathroom door gone)
    struct NodeRest { int node; Vec3 pos, rot, scl; Quat quat; bool useQuat, visible; };
    std::vector<NodeRest> introRest_;
    int pSmoker_ = -1, nSmoker_ = -1;   // the item box is open: grabbing and placing items   // after BeginGame: the kick-in animation still carries the camera to the table
    void releaseIntroCam();
    void playItemCam(const char* anim);   // a player item animation that moves the Camera node itself
    void startIntro();
    void introDoor();
    void beginFromIntro();
    void hideClub();
    void panFilter(float from, float to) { filterFrom_ = from; filterTo_ = to; filterT_ = 0.f; }
    void sfx(const char* node, float pitch = 1.f, int sound = -1) { sounds_.push_back({node, pitch, sound}); }
    void scriptSfx(const char* speaker, const char* sound, int k = 0, float pitch = 1.f);
    void latchSound();
    int grabSnd_ = 0;
    bool latchTog_ = false;
    float indicatorT_ = -1.f;
    int indicatorLives_ = 0, indicatorTotal_ = 0, indicatorDone_ = 0;
    bool revivalClicks_ = false;
    void restPose(int player);   // its RESET pose, and nothing left playing on it
    void clearRunState();
    void sfxStop(const char* node) { sounds_.push_back({node, 1.f, -1, true}); }
    void sfxFade(const char* node, float to, float dur) { sounds_.push_back({node, 1.f, -1, false, to, dur}); }   // SpeakerController.FadeIn / FadeOut
    float timeScale_ = 1.f, slowT_ = -1.f, slowPitch_ = 1.f;
    bool carefulSaid_ = false;   // HealthCounter.dialogueEntered_player: "CAREFUL, NOW ..." once a batch   // real seconds since the slow-down began (-1 none)
    float splatT_ = -1.f;                     // game seconds since the killing shot (-1 none)
    int splatFrame_ = -1;
    float splatAlpha_ = 0.f;
    void killShot();
    // SignatureManager: the release of liability, once per boot (the original keeps it in the save)
    bool signed_ = false;
    std::string name_;
    Scene* statueScene_ = nullptr;   // v2.2.0: signed "vellon", a statue stands where a cup was
    int nStatueCup_ = -1;
    void syncStatue();
    char letters_[6] = {};
    int marker_ = 0, punched_ = 0;
    bool machineOn_ = false;
    int nWaiver_ = -1, nWaiverSep_ = -1, nMachine_ = -1, nShotgunParent_ = -1, pWaiver_ = -1;
    int nLetter_[6] = {-1, -1, -1, -1, -1, -1}, nLed_[6] = {-1, -1, -1, -1, -1, -1}, nMarker_ = -1;
    int nKey_[28] = {};
    int nStrip_[6] = {-1, -1, -1, -1, -1, -1};
    int nSigned_[6] = {-1, -1, -1, -1, -1, -1};
    Vec3 shotgunHome_;
    void setupWaiver();
    void pickUpWaiver();
    void signatureKey(char c);
    void signWaiver();
    void refreshLeds();
    void handCrack() {
        const auto& c = layout_.cracks;
        if (!c.empty()) sfx("speaker parent/dealer hands crack", 1.f, c[rand() % c.size()]);
    }
    void fireLive();
    void burstSmoke(int node, int burst);
    Vec3 boxCamShift() const;               // the item box camera's offset from the original's socket (world)
    Vec3 inHand(const ItemPlace& ip) const;  // an item held over the open box, moved with that camera   // SmokeController.SpawnSmoke: 0 the barrel, 1 the chamber
    void queueRevive();
    void updateEffects(float dt);
    void movePose(Vec3& p, Vec3& r) const;
    bool announced_ = false, counterOn_ = false;
    int actor_ = 0;
    // background LEDs (BlinkerBranch)
    struct BlinkState { int node = -1; int mat[2] = {-1, -1}; float dmin = 0, dmax = 0, t = 0, delay = 0; int on = 0; };
    std::vector<BlinkState> blink_;
    uint32_t blinkRng_ = 0x9E3779B9u;
    float blinkRand(float a, float b);
    void updateBlinkers(float dt);
    // round indicator and compartments
    int nRoundParent_ = -1, nRoundInd_ = -1, pRoundBlink_ = -1, pCompartments_ = -1, pBriefcase_ = -1;
    // ItemManager.GrabSpook: once per save (god.dat, its playerData.seenGod), the second grab of batch 2's second
    // round pulls out a release form instead of an item
    int pGod_ = -1, spookCount_ = 0;
    bool spookFired_ = false;
    bool devSpook_ = false;
    void grabSpook();
    void grabSound();
    bool itemsHidden_ = true;            // the item grids' compartments are closed (RESET)
    bool readSwapIntro_ = false, readDistIntro_ = false;   // first-time item introductions (per session)
    bool clearItems_ = false;            // a new batch begins with last batch's items still on the table
    bool freezeItems_ = false;           // keep showing last batch's items until "clear items" removes them
    Inventory frozenInv_[2];
    void roundIndicator();
    void resetTable();
    void itemIntro();
    std::vector<Known> known_;
    int loadLives_ = 0, loadBlanks_ = 0;
    int nCounterUi_[3] = {-1, -1, -1};
    int nPlayerWin_ = -1, nPlayerName_ = -1;   // text_player: the name on the counter (HealthCounter.SetupHealth)
    bool playerWinOn_ = false;   // "indicator_player win": PLAYER WINS on the counter screen between batches
    std::vector<Shell> shellOrder_;
    Mat34 shellFix_ = Mat34::identity();
    Mat34 itemFix_[kItemCount];
    float segmentAlpha_ = 1.f, segmentTarget_ = 1.f;
    bool regrowPending_ = false, sawnShown_ = false;
    bool regrowWait2_ = false, cuffWaitReturn_ = false, cuffWaitHealth_ = false, dealerReturnWait_ = false;   // RoundManager.EndTurn delays
    bool dealerHolding_ = false;
    std::function<void()> onContinue_;
    int segmentMat_ = -1;
};

} // namespace br::game
