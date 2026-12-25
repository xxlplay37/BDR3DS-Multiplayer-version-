// The table: the scenes, the seats, what moves every frame. What the events show is in table_show.cpp.
#include "game/table_flow.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace br::game {

// -------------------------------------------------------------------------------------- names in the original's scenes
#define GUN "shotgun main parent/shotgun secondary parent/shotgun visible model parent"
#define KICK GUN "/shotgun kickback parent"
#define BODY "user third person view/user model upper parent/user model kickback parent/user model main parent"
#define HANDS "user third person view/user hands main parent"
#define HUD "health indicator ui main parent"
#define FP "user managers/animations_first person/animator_"
#define TP "user managers/animations_third person/animator_"
#define CENTRE "main centerpiece pivot parent/shotgun main parent/shotgun secondary parent"
#define ROOMGUN CENTRE "/shotgun visible model parent/shotgun mesh_base/shotgun mesh_base"
#define INTERIOR "interior environment main1/interior environment parent"

// The item ids of the original's files.
static int itemId(Item it) {
    switch (it) {
    case Item::Handsaw: return 1;
    case Item::Magnifier: return 2;
    case Item::Jammer: return 3;
    case Item::Cigarettes: return 4;
    case Item::Beer: return 5;
    case Item::Phone: return 6;
    case Item::Adrenaline: return 8;
    case Item::Inverter: return 9;
    case Item::Remote: return 10;
    default: return 0;
    }
}
std::string TableFlow::itemKey(Item it) { return "item" + std::to_string(itemId(it)); }

static Mat34 place(const Vec3& pos, const Vec3& deg) {
    float R[3][3];
    eulerYXZToBasis({deg2rad(deg.x), deg2rad(deg.y), deg2rad(deg.z)}, R);
    return composeTRS(pos, R, {1, 1, 1});
}

// ------------------------------------------------------------------------------------------------- the small movers
void TableFlow::Lerp::start(Vec3 fromPos, Vec3 toPos, Vec3 fromRot, Vec3 toRot, float curve, float duration) {
    p0 = fromPos; p1 = toPos; r0 = fromRot; r1 = toRot;
    curveY = curve; dur = duration; t = 0.f; on = true;
}
bool TableFlow::Lerp::step(float dt, Vec3& pos, Vec3& rot) {
    if (!on) return false;
    t += dt;
    if (t > dur) { pos = p1; rot = r1; on = false; return true; }
    const float c = godotEase(clampf(t / dur, 0.f, 1.f), -2.f), cy = godotEase(c, curveY);
    pos = {lerpf(p0.x, p1.x, c), lerpf(p0.y, p1.y, cy), lerpf(p0.z, p1.z, c)};
    rot = lerp(r0, r1, c);
    return true;
}

void TableFlow::Oscillator::update(Scene& s, float dt) {
    if (node < 0 || (!on && !back)) return;
    Vec3 p = s.node(node).pos;
    t += dt;
    if (on) p.y = rest + (std::sin(t * freq) + amp) / off + .18f;
    else {
        const float c = clampf(t / .5f, 0.f, 1.f);
        p.y = lerpf(from, rest, godotEase(c, -3.f));
        if (c >= 1.f) back = false;
    }
    s.setPosition(node, p);
}

// MP_UserLook's curve: (0,0) leaving at 3.45075, (1,1) arriving at .00154, as Godot's Curve samples it
static float lookCurve(float x) {
    const float d = 1.f / 3.f, y1 = 3.45075f * d, y2 = 1.f - .00154f * d, u = 1.f - x;
    return 3 * u * u * x * y1 + 3 * u * x * x * y2 + x * x * x;
}

// ---------------------------------------------------------------------------------------------------------- set-up
int TableFlow::need(const Scene& s, const char* path) const {
    const int n = s.find(path);
    if (n < 0) data_.miss(std::string("node ") + path);
    return n;
}
int TableFlow::needPlayer(const Scene& s, const std::string& path) const {
    const int p = s.player(path);
    if (p < 0) data_.miss("player " + path);
    return p;
}
int TableFlow::swatch(const Scene& s, const char* name) const {
    const int n = need(s, (std::string("swatch ") + name).c_str());
    return n >= 0 && s.node(n).mesh >= 0 ? s.surfaces()[s.meshes()[s.node(n).mesh].firstSurface].material : -1;
}
void TableFlow::paint(Scene& s, int node, int surface, const char* swatchName) {
    if (node < 0 || s.node(node).mesh < 0) return;
    Node& n = s.node(node);
    if ((int)n.surfOverride.size() < s.meshes()[n.mesh].surfaceCount) n.surfOverride.resize(s.meshes()[n.mesh].surfaceCount, -1);
    if (surface < (int)n.surfOverride.size()) n.surfOverride[surface] = swatch(s, swatchName);
}

bool TableFlow::init(const std::string& root, uint32_t seed, bool skipIntro, std::string* err) {
    skipIntro_ = skipIntro;
    rng_.reseed(seed);
    if (!data_.load(root + "/data/table.txt")) { if (err) *err = "table.txt"; return false; }
    if (!text_.load((root + "/data/text_EN.txt").c_str())) { if (err) *err = "text_EN.txt"; return false; }
    if (!room_.load((root + "/scenes/room.bsc").c_str(), err)) return false;
    if (!seat_[0].sc.load((root + "/scenes/player.bsc").c_str(), err)) return false;
    for (int s = 1; s < kSeats; s++) if (!seat_[s].sc.loadShared(seat_[0].sc)) { if (err) *err = "player copy"; return false; }
    if (!remover_[0].sc.load((root + "/scenes/remover.bsc").c_str(), err)) return false;
    for (int s = 1; s < kSeats; s++) if (!remover_[s].sc.loadShared(remover_[0].sc)) { if (err) *err = "remover copy"; return false; }
    for (int i = 1; i < kTableItemCount; i++) {
        const int id = itemId((Item)i);
        if (!id) continue;
        auto sc = std::make_unique<Scene>();
        if (!sc->load((root + "/scenes/item_" + data_.w(itemKey((Item)i) + ".name") + ".bsc").c_str(), err)) return false;
        sc->setPosition(0, {0, 0, 0});     // the root's own place is the item scene's, not the table's
        sc->setRotationDeg(0, {0, 0, 0});
        sc->update(0.f);
        itemScene_[i] = std::move(sc);
    }
    for (int s = 0; s < kSeats; s++) {
        seat_[s].world = place({0, 0, 0}, data_.v("user instance handler.socketArray_rotation", s));
        remover_[s].world = place({0, 0, 0}, data_.v("item remover manager.socket_rotation_array", s));
        setUpSeat(s);
        Remover& r = remover_[s];
        r.player = needPlayer(r.sc, "animator_item remover");
        r.carriage = need(r.sc, "item remover guide rail parent/item remover carriage parent/item remover carriage_grabbed items parent");
        for (int i = 0; i < r.sc.nodeCount(); i++) {
            const Node& n = r.sc.node(i);
            if (n.mesh >= 0 && (std::strstr(n.name, "joined lamps") || std::strstr(n.name, "electronics_indicator"))) r.lamps.push_back(i);
        }
    }

    nPivot_ = need(room_, "main centerpiece pivot parent");
    nRoomGun_[0] = need(room_, ROOMGUN);
    nRoomGun_[1] = need(room_, CENTRE "/rotator arm parent_fore stock/shotgun forestock");
    nRoomGun_[2] = need(room_, CENTRE "/rotator arm parent_fore stock/shotgun forestock/shotgun window");
    nRoomGun_[3] = need(room_, ROOMGUN "/shotgun cut segment parent/shotgun mesh_cut segment");
    nRoomCut_ = need(room_, ROOMGUN "/shotgun cut segment parent");
    nRoomModel_ = need(room_, CENTRE "/shotgun visible model parent");
    pRoomCut_ = needPlayer(room_, ROOMGUN "/shotgun cut segment parent/shotgun mesh_cut segment/animator_shotgun cut segment fade global");
    pDock_[0] = needPlayer(room_, "main centerpiece pivot parent/animator_loading dock fore stock");
    pDock_[1] = needPlayer(room_, "main centerpiece pivot parent/animator_loading dock rear stock");
    arm_[0].node = need(room_, CENTRE "/rotator arm parent_fore stock/rotator arm_fore stock base/rotator arm_fore stock arm");
    arm_[1].node = need(room_, CENTRE "/rotato arm parent_rear stock/rotator arm_rear stock base/rotator arm_rear stock arm");
    for (int i = 0; i < 2; i++) if (arm_[i].node >= 0) {
        arm_[i].closed = room_.rotationDeg(arm_[i].node);
        arm_[i].pos = room_.node(arm_[i].node).pos;
        arm_[i].open = data_.v(i ? "centerpiece manager.rot_rear_open" : "centerpiece manager.rot_fore_open");
    }
    nTurn_ = need(room_, "turn order indicator parent");
    pTurn_ = needPlayer(room_, "turn order indicator parent/animator_turn order indicator");
    if (pTurn_ >= 0) ringSpeed_ = room_.animPlayer(pTurn_).speed;
    pMachine_ = needPlayer(room_, "shell sequence machine main parent/animator_shell sequene machine");
    pFlashEnv_ = needPlayer(room_, "WorldEnvironment/animator_environment_muzzle flash");
    pReviveEnv_ = needPlayer(room_, "WorldEnvironment/animator_environment_revive");
    pMover_ = needPlayer(room_, "light parent/light_interior environment mask/animator_light interior mover");
    for (int i = 0; i < room_.nodeCount(); i++) {
        const Node& n = room_.node(i);
        int k;
        if (std::sscanf(n.name, "single shell parent_segment%d", &k) == 1 && k >= 0 && k < 10) nShells_[k] = i;
    }
    nCentreLight_ = need(room_, "light parent/light_center");
    if (nCentreLight_ >= 0) centreLight_ = room_.node(nCentreLight_).lightEnergy;
    nWall_ = need(room_, "light parent/light_exterior wall");
    nShow_ = need(room_, "winner light show parent");
    nShowSub_[0] = need(room_, "winner light show parent/winner light show sub state1");
    nShowSub_[1] = need(room_, "winner light show parent/winner light show sub state2");
    nNeedle_ = need(room_, INTERIOR "/device voltmeter/arrow subparent/voltmeter arrow parent");
    nBlinker_ = need(room_, "tabletop blockout/tabletop main parent_001/tabletop main padding2/item remover lower part blinker");
    if (nBlinker_ >= 0) room_.setVisible(nBlinker_, false);
    for (int s = 0; s < kSeats; s++)
        cover_[s].node = need(room_, ("tabletop blockout/tabletop main parent_001/tabletop main padding2/tabletop item remover port covers parent/"
                                      "item remover port cover parent_socket_" + std::to_string(s)).c_str());
    for (const TableData::Lamp& l : data_.lamps) {
        const int n = room_.find(l.node);
        if (n >= 0) lamps_.push_back({n, l.r1, l.r2, 0.f}); else data_.miss("lamp " + l.node);
    }
    for (int b = 0; b < 2; b++) for (int k = 0; k < 10; k++) nMeter_[b][k] = need(room_, data_.meters[b][k].c_str());
    const char* kPuffs[3] = {"swatch smoke", "swatch blood1", "swatch blood2"};
    for (int i = 0; i < 3; i++) { const int n = need(room_, kPuffs[i]); if (n >= 0) puffMesh_[i] = room_.node(n).mesh; }
    room_.play(room_.player(INTERIOR "/wall shelf/lintmakk parent/animator_lintmakk"), "loop reels");
    saturation_ = room_.envSaturation;
    lpDur_ = data_.n("filter controller.panDuration", 4.f);
    lowPass_ = trackHz_ = data_.n("filter controller.lowPassDefaultValue", 416.f);
    shakeFor_ = data_.n("user_camera shaker.duration", .3f);
    shakeBy_ = data_.n("user_camera shaker.intensity", 1.f);
    return loadEnds(root, err);
}

void TableFlow::setUpSeat(int s) {
    Seat& p = seat_[s];
    Scene& c = p.sc;
    p.nLook = need(c, BODY "/user model secondary parent/user model look parent");
    p.nHead = need(c, BODY "/user model secondary parent");
    p.body.node = need(c, BODY);
    p.hands.node = need(c, HANDS);
    p.gun.node = need(c, "shotgun main parent");
    for (Oscillator* o : {&p.body, &p.hands, &p.gun}) {
        const std::string k = o == &p.body ? "oscillate branch_user model." : o == &p.hands ? "oscillate branch_user hands." : "oscillate branch_user shotgun.";
        o->amp = data_.n(k + "amplitude");
        o->off = data_.n(k + "offset", 1.f);
        o->rest = o->node >= 0 ? c.node(o->node).pos.y : 0.f;
    }
    for (int h = 0; h < 2; h++) {
        const char L = h ? 'L' : 'R';
        p.hand[h].main = need(c, (std::string(HANDS "/user hands secondary parent/main parent hand ") + L).c_str());
        p.hand[h].rest = need(c, (std::string(HANDS "/user hands secondary parent/main parent hand ") + L + "/hand parent_" + L + "_default").c_str());
        p.hand[h].pos0 = data_.v(std::string("user_hand manager.default_pos_") + L);
        p.hand[h].rot0 = data_.v(std::string("user_hand manager.default_rot_") + L);
    }
    for (int i = 0; i < 6; i++) {
        p.nCharge[0][i] = need(c, (HUD "/health indicator ui parent/charge" + std::to_string(i)).c_str());
        p.nCharge[1][i] = need(c, (HUD "/health indicator ui parent temp/charge" + std::to_string(i) + "_temp").c_str());
    }
    p.nUi = need(c, HUD);
    p.nLed = need(c, HUD "/health indicator ui parent/health counter_led parent");
    p.nDivider[0] = need(c, HUD "/health indicator ui parent/divider_upper");
    p.nDivider[1] = need(c, HUD "/health indicator ui parent/divider_lower");
    p.pDividers = needPlayer(c, HUD "/health indicator ui parent/animator_health indicator dividers");
    p.nRoundBase = need(c, HUD "/round indicator/round indicator ui base");
    p.nRoundSel = need(c, HUD "/round indicator/round indicator_ui selector");
    p.pSelector = needPlayer(c, HUD "/round indicator/animator_round indicator selector");
    for (int i = 0; i < 3; i++) p.nRoundPos[i] = need(c, (HUD "/round indicator/round indicator index pos" + std::to_string(i)).c_str());
    p.nWinner = need(c, HUD "/health indicator winner parent");
    p.nGun = need(c, "shotgun main parent");
    p.nWindowShell = need(c, KICK "/shotgun parent/shotgun window empty parent/single shell parent/shell parent");
    p.nEjectShell = need(c, "single shell parent_shell ejection/shell parent");
    p.nFlashPlane = need(c, GUN "/muzzle flash plane main");
    p.nCut = need(c, KICK "/shotgun parent/shotgun mesh_base/shotgun cut segment parent");
    p.nHeld[0] = need(c, KICK "/main parent hand_shotgun holding R");
    p.nHeld[1] = need(c, KICK "/shotgun parent/shotgun forestock empty parent/parent hand L_shotgun holding");
    p.nName = need(c, BODY "/user model secondary parent/user model look parent/placeholder visual model/temporary nametag/temp nametag ui");
    p.nCamera = need(c, "camera main parent");
    p.nDefib = need(c, "camera main parent/camera secondary parent/camera sub parent/defibrillator parent");
    p.nModel = need(c, BODY "/user model secondary parent/user model look parent/placeholder visual model");
    p.pGun[0] = needPlayer(c, FP "shotgun");
    p.pGun[1] = needPlayer(c, TP "shotgun third person");
    p.pRecoil[0] = needPlayer(c, FP "recoil first person");
    p.pRecoil[1] = needPlayer(c, TP "recoil third person");
    p.pBox[0] = needPlayer(c, FP "item briefcase");
    p.pBox[1] = needPlayer(c, TP "item briefcase third person");
    p.pItems[0] = needPlayer(c, FP "items");
    p.pItems[1] = needPlayer(c, TP "items third person");
    p.pMachine[0] = needPlayer(c, FP "briefcase machine");
    p.pMachine[1] = needPlayer(c, TP "briefcase machine third person");
    p.pEject = needPlayer(c, "user managers/animations/animator_shell ejection");
    p.pFade = needPlayer(c, "user managers/animations/animator_shell ejection fade out");
    p.pDeath = needPlayer(c, TP "death third person");
    p.pDrop = needPlayer(c, TP "drop shotgun");
    p.pCone = needPlayer(c, GUN "/muzzle flash cone/animator_muzzle flash cone");
    p.pFlash = needPlayer(c, GUN "/light_muzzle flash/animator_muzzle flash");
    p.pCut = needPlayer(c, KICK "/shotgun parent/shotgun mesh_base/shotgun cut segment parent/shotgun mesh_cut segment/animator_shotgun cut segment fade local");
    p.pDefib = needPlayer(c, "camera main parent/camera secondary parent/camera sub parent/defibrillator parent/animator_defib device");

    // the looks go by the seat: the mask, and the gloves of each hand
    static const char* kMask[kSeats] = {"gas mask", "respirator", "gas mask", "welding mask"};
    static const int kGlove[2][kSeats] = {{1, 1, 1, 2}, {1, 1, 2, 2}};
    for (const char* m : {"gas mask", "respirator", "welding mask"}) {
        const int n = need(c, (std::string(BODY "/user model secondary parent/user model look parent/placeholder visual model/") + m).c_str());
        if (n >= 0) c.setVisible(n, std::strcmp(m, kMask[s]) == 0);
    }
    for (int i = 0; i < c.nodeCount(); i++) {
        const Node& n = c.node(i);
        if (std::strcmp(n.name, "skin1") && std::strcmp(n.name, "skin2")) continue;
        // "…hand parent_R_default/main hand instance/skin1": which hand is in the parent's name
        const char* hold = c.node(c.node(n.parent).parent).name;
        const bool left = std::strstr(hold, "L_") || std::strstr(hold, " L");
        c.setVisible(i, n.name[4] - '0' == kGlove[left][s]);
    }
    c.onMethod = [this, s](const MethodCall& m) { onMethod(s, m); };
    c.onAudio = [this, s](int node, int sound, float start, float trim) {
        Sound x; x.seat = s; x.node = node; x.sound = sound; x.start = start; x.endTrim = trim;
        sounds_.push_back(x);
    };
}

void TableFlow::begin(int me, const std::array<std::string, kSeats>& names, const TableView& view) {
    me_ = me;
    names_ = names;
    view_ = view;
    room_.onAudio = [this](int node, int sound, float start, float trim) {
        Sound x; x.node = node; x.sound = sound; x.start = start; x.endTrim = trim;
        sounds_.push_back(x);
    };
    for (int s = 0; s < kSeats; s++) {
        Seat& p = seat_[s];
        Scene& c = p.sc;
        p.here = view.seat[s].present;
        p.mine = s == me;
        p.hp = p.prevHp = p.startHp = 100;   // as the original's, until the first round
        for (Oscillator* o : {&p.body, &p.hands, &p.gun}) o->freq = rnd(.5f, 1.f);
        if (p.nCamera >= 0) c.setVisible(p.nCamera, p.mine);
        if (p.nDefib >= 0) c.setVisible(p.nDefib, false);
        if (p.nModel >= 0) c.setVisible(p.nModel, !p.mine);
        if (p.hands.node >= 0) c.setVisible(p.hands.node, !p.mine);
        if (p.nGun >= 0) c.setVisible(p.nGun, false);
        for (int h = 0; h < 2; h++) if (p.hand[h].main >= 0) {
            c.setPosition(p.hand[h].main, p.hand[h].pos0);
            c.setRotationDeg(p.hand[h].main, p.hand[h].rot0);
        }
        p.body.start();
        p.hands.start();
        clearDisplay(s);
    }
    Scene& c = seat_[me].sc;
    cam_ = Cam{};
    cam_.node = seat_[me].nCamera;
    cam_.lens = need(c, "camera main parent/camera secondary parent/camera sub parent/user camera/user camera");
    cam_.defib = seat_[me].nDefib;
    if (nTurn_ >= 0) room_.setVisible(nTurn_, false);

    // the jammer in this player's hands
#define JAM "user first person view/items/jammer interactable parent/mesh_jammer"
    nJamScreen_ = need(c, JAM "/screen");
    if (nJamScreen_ >= 0 && c.node(nJamScreen_).mesh >= 0) nJamGlass_ = c.surfaces()[c.meshes()[c.node(nJamScreen_).mesh].firstSurface].material;
    for (int i = 0; i < 15; i++) {
        nJamLine_[i] = need(c, (JAM "/jammer bootup text/line" + std::to_string(i + 1)).c_str());
        if (nJamLine_[i] >= 0) c.setVisible(nJamLine_[i], false);
    }
    static const char* kLamp[4] = {"left", "forward", "right", "confirm"};
    for (int i = 0; i < 4; i++) nJamLamp_[i] = need(c, (std::string(JAM "/jammer blinker parent/blinker_") + kLamp[i]).c_str());
    nJamName_ = need(c, JAM "/user name screen/label_jammer selected username");

    centreHeard_ = armsHeard_ = false;
    camGo("home");
    centreToDock();
    room_.update(0.f);
}

// ------------------------------------------------------------------------------------------------------ the camera
static Vec3 defibAt(float fov) {   // MP_CameraManager.GetDefibPosition
    if (fov < 41.f) return {.21f, -2.25f, -2.348f};
    if (fov < 45.f) return {.213f, -2.315f, -2.206f};
    if (fov < 55.f) return {.224f, -2.33f, -1.76f};
    if (fov < 65.f) return {.232f, -2.396f, -1.448f};
    return {.239f, -2.385f, -1.18f};
}

void TableFlow::camGo(const std::string& socket, bool slower) {
    if (cam_.node < 0 || cam_.lens < 0 || (cam_.started && socket == cam_.socket)) return;
    if (cam_.started && age_ > 3.f) snd(me_, "camera pan", rnd(.5f, 1.f));
    cam_.started = true;
    cam_.socket = socket;
    const TableData::Socket* to = data_.socket(socket);
    if (!to) return;
    Scene& c = seat_[me_].sc;
    cam_.from = {c.node(cam_.node).pos, c.rotationDeg(cam_.node), c.node(cam_.lens).fov};
    cam_.to = *to;
    if (cam_.defib >= 0) { cam_.defibFrom = c.node(cam_.defib).pos; cam_.defibTo = defibAt(to->fov); }
    cam_.dur = data_.n("user_camera manager.dur", .6f) * (slower ? 1.5f : 1.f);
    cam_.t = 0.f;
    cam_.moving = true;
}

void TableFlow::updateCamera(float dt) {
    if (!cam_.moving || cam_.node < 0) return;
    Scene& c = seat_[me_].sc;
    cam_.t += dt;
    const float k = godotEase(clampf(cam_.t / cam_.dur, 0.f, 1.f), .2f);
    c.setPosition(cam_.node, lerp(cam_.from.pos, cam_.to.pos, k));
    c.setRotationDeg(cam_.node, lerp(cam_.from.rot, cam_.to.rot, k));
    c.node(cam_.lens).fov = lerpf(cam_.from.fov, cam_.to.fov, k);
    if (cam_.defib >= 0) c.setPosition(cam_.defib, lerp(cam_.defibFrom, cam_.defibTo, k));
}

gfx::CameraView TableFlow::camera() const {
    gfx::CameraView v;
    if (cam_.lens < 0) return v;
    const Node& n = seat_[me_].sc.node(cam_.lens);
    v.cullMask = n.cullMask;
    if (stageCamera(v)) return v;
    // the shake moves the view sideways and up in its own plane (Camera3D.h_offset, v_offset)
    float R[3][3];
    eulerYXZToBasis({0, 0, 0}, R);
    v.world = seat_[me_].world * n.world * composeTRS({cam_.h, cam_.v, 0}, R, {1, 1, 1});
    v.fovDeg = n.fov;
    v.znear = n.znear;
    v.zfar = n.zfar;
    v.cullMask = n.cullMask;
    return v;
}

// ------------------------------------------------------------------------------------------------------- the sound
int TableFlow::speakerNode(int seat, const char* name) const {
    const Scene& s = speakers(seat);
    int n = s.find((seat < 0 ? "speaker parent/speaker_" : "user speakers/user speaker_") + std::string(name));
    if (n < 0 && seat < 0) n = s.find("speaker parent/speakers_interaction/speaker_" + std::string(name));
    if (n < 0) data_.miss(std::string("speaker ") + name);
    return n;
}
void TableFlow::snd(int seat, const char* name, float pitch, int sound) {
    Sound x;
    x.seat = seat;
    x.node = speakerNode(seat, name);
    x.pitch = pitch;
    x.sound = sound;
    if (x.node >= 0) sounds_.push_back(x);
}
void TableFlow::sndStop(int seat, const char* name) {
    Sound x;
    x.kind = Sound::Stop;
    x.seat = seat;
    x.node = speakerNode(seat, name);
    if (x.node >= 0) sounds_.push_back(x);
}
void TableFlow::fade(int seat, const char* name, float from, float to, float dur, bool stopAtEnd) {
    const int node = speakerNode(seat, name);
    std::erase_if(fades_, [&](const Fade& f) { return f.seat == seat && f.node == node; });
    Sound x;
    x.kind = Sound::Volume;
    x.seat = seat;
    x.node = node;
    x.gain = dur > 0.f ? from : to;
    if (node < 0) return;
    sounds_.push_back(x);
    if (dur > 0.f) fades_.push_back({seat, node, from, to, 0.f, dur, stopAtEnd});
}

void TableFlow::hear(int seat, int node, float& gain, float& pan) const {
    const Scene& s = speakers(seat);
    const Node& n = s.node(node);
    const bool music = !std::strncmp(n.bus, "music", 5);
    float db = n.volumeDb;
    pan = 0.f;
    if (n.type == fmt::NT_AudioStreamPlayer3D) {
        const Mat34 at = seat < 0 ? n.world : seat_[seat].world * n.world;
        const Vec3 rel = inverse(camera().world).xform(at.origin());
        const float d = std::max(length(rel), .01f), unit = std::max(n.unitSize, .01f);
        const TableData::Speaker how = data_.speaker(seat < 0, n.name);
        const int model = how.falloff;
        if (model == 0) db += -20.f * std::log10(d / unit);            // Godot: inverse distance
        else if (model == 2) db += -20.f * std::log(d / unit);         // logarithmic
        db = std::min(db, n.maxDb);
        if (how.far > 0.f) db += 20.f * std::log10(std::max(1.f - d / how.far, 1e-4f));   // down to nothing there
        pan = clampf(rel.x / d, -1.f, 1.f);
    }
    // as loud as a channel gets, before any fade is applied: over that a fade-in was done early and a fade-out began late
    gain = std::min(1.f, std::pow(10.f, db / 20.f));
    if (!std::strcmp(n.bus, "interactions") || !std::strcmp(n.bus, "music")) gain *= bus_;   // death mutes these two; the defibrillator is on neither
    if (music) pan = 0.f;
}
bool TableFlow::polyphonic(int seat, int node) const { return data_.speaker(seat < 0, speakers(seat).node(node).name).poly; }

void TableFlow::music(int index, bool open, bool fadeIn) {   // MP_MusicManager.LoadTrack
    const std::string k = "track" + std::to_string(std::clamp(index, 0, 2));
    trackHz_ = data_.n(k + ".defaultLowPassHz", trackHz_);
    lpOn_ = false;
    lowPass_ = open ? 20000.f : trackHz_;
    snd(-1, "music main", 1.f, data_.s(k + ".audiofile"));
    fade(-1, "music main", 0.f, 1.f, fadeIn ? data_.n("speaker controller_music main.fadeDuration", 2.f) : 0.f);
}

void TableFlow::updateSound(float dt) {
    for (size_t i = 0; i < fades_.size();) {
        Fade& f = fades_[i];
        f.t += dt;
        const float c = clampf(f.t / f.dur, 0.f, 1.f);
        Sound x;
        x.kind = Sound::Volume;
        x.seat = f.seat;
        x.node = f.node;
        x.gain = lerpf(f.from, f.to, c);
        sounds_.push_back(x);
        if (c < 1.f) { i++; continue; }
        if (f.stop) { x.kind = Sound::Stop; sounds_.push_back(x); }
        fades_.erase(fades_.begin() + i);
    }
    if (lpOn_) {
        lpT_ += dt;
        const float c = clampf(lpT_ / lpDur_, 0.f, 1.f);
        lowPass_ = lerpf(lpFrom_, lpTo_, godotEase(c, .4f));
        if (c >= 1.f) lpOn_ = false;
    }
    if (busT_ >= 0.f) {
        busT_ += dt;
        bus_ = lerpf(busFrom_, 1.f, clampf(busT_ / 3.f, 0.f, 1.f));
        if (busT_ >= 3.f) busT_ = -1.f;
    }
}

// --------------------------------------------------------------------------------------------------- every frame
void TableFlow::look(int s, Dir d) {
    Seat& p = seat_[s];
    if (p.nLook < 0) return;
    p.lookFrom = p.sc.rotationDeg(p.nLook).y;
    p.lookTo = d == Dir::Left ? data_.v("user_look manager.rot_left").y : d == Dir::Right ? data_.v("user_look manager.rot_right").y : 0.f;
    p.lookT = 0.f;
    p.looking = true;
}

void TableFlow::updateSeat(int s, float dt) {
    Seat& p = seat_[s];
    if (!p.here) return;
    Scene& c = p.sc;
    if (p.looking) {   // before the animations, as in the original: where both move a part, the animation wins
        p.lookT += dt;
        const float k = clampf(p.lookT / data_.n("user_look manager.dur", 1.f), 0.f, 1.f);
        Vec3 r = c.rotationDeg(p.nLook);
        r.y = lerpf(p.lookFrom, p.lookTo, lookCurve(k));
        c.setRotationDeg(p.nLook, r);
        if (k >= 1.f) p.looking = false;
    }
    if (s == me_) updateCamera(dt);
    c.update(dt);
    for (Oscillator* o : {&p.body, &p.hands, &p.gun}) o->update(c, dt);
    for (Hand& h : p.hand) {
        Vec3 pos, rot;
        if (h.lerp.step(dt, pos, rot)) { c.setPosition(h.main, pos); c.setRotationDeg(h.main, rot); }
    }
    Vec3 pos, rot;
    if (p.head.step(dt, pos, rot)) c.setRotationDeg(p.nHead, rot);
    if (p.blink) {
        p.blinkT += dt;
        const float d = data_.n("user_health counter.charge_blink_delay", .46f);
        const bool on = std::fmod(p.blinkT, d * 2) < d;
        for (int k = 0; k < 2; k++) if (p.nCharge[k][0] >= 0 && c.node(p.nCharge[k][0]).visible != on) c.setVisible(p.nCharge[k][0], on);
    }
    c.updateTransforms();
}

void TableFlow::updateItems(float dt, const Input& in) {
    const float dur = .05f;
    for (int s = 0; s < kSeats; s++) for (int k = 0; k <= kGridSlots; k++) {
        TableItem& t = k < kGridSlots ? table_[s][k] : loose_[s];
        if (!t.shown) continue;
        t.lerp.step(dt, t.pos, t.rot);
        const bool pointed = k < kGridSlots && in.hover >= 0 && !t.lerp.on &&
            ((prompt_ == Prompt::Turn && s == me_ && in.hover == k) || (prompt_ == Prompt::Steal && in.hover == s * 8 + k));
        t.lift = clampf(t.lift + (pointed ? dt : -dt) / dur, 0.f, 1.f);
    }
    if (nRoomModel_ >= 0) {
        gunLift_ = clampf(gunLift_ + (prompt_ == Prompt::Turn && in.hover == kGun ? dt : -dt) / dur, 0.f, 1.f);
        Vec3 p = room_.node(nRoomModel_).pos;
        const float z = lerpf(data_.n("mp_pickup indicator shotgun.originalAxis"), data_.n("mp_pickup indicator shotgun.axisOffset"), gunLift_);
        if (p.z != z) { p.z = z; room_.setPosition(nRoomModel_, p); }
    }
    if (in.hover != hover_) {
        hover_ = in.hover;
        if (hover_ >= 0 && (prompt_ == Prompt::Turn || prompt_ == Prompt::Steal)) snd(-1, "indicator check", rnd(.9f, 1.f));
    }
}

Mat34 TableFlow::itemWorld(const TableItem& t) const {
    if (t.carried) return remover_[t.seat].world * remover_[t.seat].sc.node(remover_[t.seat].carriage).world * t.grip;
    Vec3 p = t.pos;
    if (t.lift > 0.f) {
        const std::string k = itemKey(t.item) + ".hover.";
        p.y += t.lift * (data_.n(k + "axisOffset") - data_.n(k + "originalAxis"));
    }
    return seat_[t.seat].world * place(p, t.rot);
}
Vec3 TableFlow::slotWorld(int seat, int slot) const {
    const TableItem& t = table_[seat][slot];
    if (t.shown) return itemWorld(t).origin();
    return seat_[seat].world.xform(data_.v("item4.pos_grid_offset_array_local", slot));   // an empty place
}

void TableFlow::updateParts(float dt) {
    // the smoke grows from nothing within the first 4% of its life, the blood is at once almost its full size
    for (size_t i = 0; i < parts_.size();) {
        Particle& p = parts_[i];
        p.age += dt;
        if (p.age >= p.life) { p = parts_.back(); parts_.pop_back(); continue; }
        p.v = p.v + p.g * dt;
        p.p = p.p + p.v * dt;
        p.roll += p.spin * dt;
        i++;
    }
    puffs_.clear();
    for (const Particle& p : parts_) {
        const float x = p.age / p.life;
        const float grow = p.kind == 0 ? clampf((x - .00367f) / (.0379f - .00367f), 0.f, 1.f) : lerpf(.747f, 1.032f, clampf(x / .062f, 0.f, 1.f));
        gfx::Puff q;
        q.p = p.p;
        q.size = p.size * grow;
        q.alpha = p.kind == 0 ? .0157f : p.kind == 1 ? .22f : 1.f;
        q.col = {1, 1, 1};
        q.kind = p.kind;
        q.roll = deg2rad(p.roll);
        if (q.size > .01f) puffs_.push_back(q);
    }
}

void TableFlow::updateLamps(float dt) {
    for (RandomLamp& l : lamps_) {
        l.t -= dt;
        if (l.t > 0.f) continue;
        l.t = rnd(l.r1, l.r2);
        room_.setVisible(l.node, !room_.node(l.node).visible);
    }
    if ((meterT_ -= dt) <= 0.f) {   // MP_PropAudioDevice
        meterT_ = std::max(0.f, meterT_ + .2f);
        for (auto& bar : nMeter_) {
            const int level = std::min(9, (int)rnd(0.f, 10.f));
            for (int k = 0; k < 10; k++) if (bar[k] >= 0) room_.setVisible(bar[k], k < level);
        }
    }
    if (nWall_ >= 0 && (wallT_ -= dt) <= 0.f) {
        wallT_ = data_.n("light flicker.delay", .1f);
        room_.node(nWall_).lightEnergy = rnd(data_.n("light flicker.energy_r2"), data_.n("light flicker.energy_r1"));
    }
    if (nNeedle_ >= 0) {   // .3 s to a random place, .3 s back
        needleT_ += dt;
        if (needleT_ >= .6f) { needleT_ = std::fmod(needleT_, .6f); needleTo_ = rnd(-45.f, 42.8f); }
        const float up = needleT_ < .3f ? needleT_ / .3f : 2.f - needleT_ / .3f;
        Vec3 r = room_.rotationDeg(nNeedle_);
        r.y = lerpf(42.8f, needleTo_, up);
        room_.setRotationDeg(nNeedle_, r);
    }
    if (nBlinker_ >= 0 && blinkerT_ >= 0.f) {
        blinkerT_ += dt;
        const bool on = std::fmod(blinkerT_, .1f) >= .05f;
        if (room_.node(nBlinker_).visible != on) room_.setVisible(nBlinker_, on);
    }
    if (showOn_) {
        showT_ += dt;
        const bool second = std::fmod(showT_, .2f) < .1f;
        room_.setVisible(nShowSub_[0], !second);
        room_.setVisible(nShowSub_[1], second);
    }
    if (nCentreLight_ >= 0 && lightT_ < 1.f) {
        lightT_ = std::min(1.f, lightT_ + dt / .8f);
        room_.node(nCentreLight_).lightEnergy = lerpf(lightFrom_, lightTo_, lightT_);
    }
    if (gunFade_ >= 0.f) {
        gunFade_ += dt;
        const float t = 1.f - clampf(gunFade_ / .5f, 0.f, 1.f);
        for (int n : nRoomGun_) if (n >= 0) room_.node(n).transparency = t;
        if (t <= 0.f) gunFade_ = -1.f;
    }
}

void TableFlow::updateCentre(float dt) {
    if (centreMoving_) {
        centreT_ += dt;
        const float c = clampf(centreT_ / centreDur_, 0.f, 1.f);
        centreY_ = lerpf(centreFrom_, centreGoal_, godotEase(c, centreCurve_));
        if (c >= 1.f) {
            centreMoving_ = false;
            if (centreY_ == -360.f) centreY_ = 0.f;      // a full turn is where it began
            if (centreY_ == 90.f) centreY_ = -270.f;
        }
        if (nPivot_ >= 0) room_.setRotationDeg(nPivot_, {0, centreY_, 0});
    }
    for (Arm& a : arm_) {
        Vec3 p, r;
        if (a.node >= 0 && a.lerp.step(dt, p, r)) room_.setRotationDeg(a.node, r);
    }
    for (Cover& k : cover_) {
        Vec3 p, r;
        if (k.node >= 0 && k.lerp.step(dt, p, r)) room_.setPosition(k.node, p);
    }
}

void TableFlow::update(float dt, net::Client& c, const Input& in) {
    age_ += dt;
    for (auto it = par_.begin(); it != par_.end();) { it->update(dt); it = it->busy() ? std::next(it) : par_.erase(it); }
    for (Seat& p : seat_) p.seq.update(dt);
    seq_.update(dt);
    if (c.state() == net::Client::State::Match) {
        c.results(results_);
        rounds_ = c.lobby().options.table.rounds;
        if (c.jumped()) { rebuild(c.view()); c.finished(); playing_ = false; }
        for (int guard = 0; guard < 64; guard++) {
            if (playing_) {
                if (seq_.busy()) break;
                playing_ = false;
                c.finished();
            }
            TableEvent e;
            if (!c.next(e)) break;
            playing_ = true;
            play(e);
        }
        if (looksHome_) { looksHome_ = false; if (!view_.seat[me_].taking) camGo("home"); }
    }
    updatePrompt(c, in);
    updateItems(dt, in);
    for (int s = 0; s < kSeats; s++) updateSeat(s, dt);
    for (Remover& r : remover_) if (r.shown) r.sc.update(dt);
    updateCentre(dt);
    updateLamps(dt);
    room_.update(dt);
    updateEnds(dt);
    updateParts(dt);
    updateSound(dt);
    updateJam(dt);
    cam_.h = cam_.v = 0.f;
    if (cam_.shake > 0.f) {
        cam_.h = rnd(-.5f, .5f) * shakeBy_;
        cam_.v = rnd(-.5f, .5f) * shakeBy_;
        cam_.shake -= dt;
    }
    if (blackT_ < blackDur_) {
        blackT_ += dt;
        black_ = lerpf(blackFrom_, blackTo_, godotEase(clampf(blackT_ / blackDur_, 0.f, 1.f), blackCurve_));
    }
    if (dialogueShown_ < (int)dialogue_.size()) {
        dialogueT_ -= dt;
        while (dialogueT_ <= 0.f && dialogueShown_ < (int)dialogue_.size()) {
            dialogueT_ += data_.n("user_dialogue manager.incrementDelay", .02f);
            dialogueShown_++;
            snd(me_, "dialogue click", rnd(.5f, .6f), data_.s("user_dialogue manager.soundArray_clicks", 3));
        }
    }
    collect();
}

// What the renderer draws besides the room.
void TableFlow::collect() {
    props_.clear();
    labels_.clear();
    if (stage_ == Stage::Results || streetOnly()) { puffs_.clear(); return; }
    if (stage_ == Stage::Street) props_.push_back({outside_.get(), Mat34::identity(), true, false, false});
    for (int s = 0; s < kSeats; s++) {
        Seat& p = seat_[s];
        if (!p.here) continue;
        props_.push_back({&p.sc, p.world, true, true, true});
        // (labels are drawn over the picture: none before the camera is through the grating)
        if (!p.mine && p.nameShown && (stage_ != Stage::Street || stageT_ > 1.23f + 11.4f) && p.nName >= 0 && p.sc.node(p.nName).visibleInTree) {
            const Mat34 m = p.world * p.sc.node(p.nName).world;
            gfx::TopLabel l{};
            l.p = m.origin();
            l.right = normalize(m.col(0));
            l.up = normalize(m.col(1));
            l.h = 57 * .005f * length(m.col(1));
            std::snprintf(l.s, sizeof l.s, "%.19s", names_[s].c_str());
            l.color = 0xFFFFFFFFu;
            l.font = 1;
            labels_.push_back(l);
        }
    }
    for (Remover& r : remover_) if (r.shown) props_.push_back({&r.sc, r.world, true, true, true});
    for (int s = 0; s < kSeats; s++) for (int k = 0; k <= kGridSlots; k++) {
        const TableItem& t = k < kGridSlots ? table_[s][k] : loose_[s];
        if (!t.shown) continue;
        auto it = itemScene_.find((int)t.item);
        if (it != itemScene_.end()) props_.push_back({it->second.get(), itemWorld(t), true, true, true});
    }
    if (nJamName_ >= 0 && !jamText_.empty() && seat_[me_].sc.node(nJamName_).visibleInTree) {
        const Mat34 m = seat_[me_].world * seat_[me_].sc.node(nJamName_).world;
        gfx::TopLabel l{};
        l.p = m.origin();
        l.right = normalize(m.col(0));
        l.up = normalize(m.col(1));
        l.h = 43 * .0055f * length(m.col(1));
        std::snprintf(l.s, sizeof l.s, "%s", jamText_.c_str());
        l.color = 0xFF00FF00u;
        l.font = 1;
        l.align = 2;
        labels_.push_back(l);
    }
}

// ------------------------------------------------------------------------------------------------- what to choose
bool TableFlow::canTake(int seat, int slot) const {
    if (seat < 0 || seat >= kSeats || slot < 0 || slot >= kGridSlots) return false;
    const Item it = view_.seat[seat].items[slot];
    auto usable = [&](Item i) {
        if (i == Item::None) return false;
        if (i == Item::Handsaw) return !view_.sawed;
        if (i == Item::Jammer) {
            for (int t = 0; t < kSeats; t++) if (t != me_ && view_.alive(t) && !view_.seat[t].jammed) return true;
            return false;
        }
        return true;
    };
    if (view_.phase == TPhase::Steal) return seat != me_ && it != Item::Adrenaline && usable(it);
    if (seat != me_) return false;
    if (it != Item::Adrenaline) return usable(it);
    for (int t = 0; t < kSeats; t++) if (t != me_)
        for (Item i : view_.seat[t].items) if (i != Item::Adrenaline && usable(i)) return true;
    return false;
}
bool TableFlow::canAim(Dir d) const {
    const int s = seatAt(me_, d);
    if (view_.phase == TPhase::Jam) return s != me_ && view_.alive(s) && !view_.seat[s].jammed;
    return view_.alive(s);
}
std::string TableFlow::itemName(Item it) const { return it == Item::None ? "" : text_(data_.w(itemKey(it) + ".hover.itemName")); }
std::string TableFlow::itemText(Item it) const { return it == Item::None ? "" : text_(data_.w(itemKey(it) + ".hover.itemDescription")); }

void TableFlow::updatePrompt(net::Client& c, const Input& in) {
    prompt_ = Prompt::None;
    if (c.state() != net::Client::State::Match) return;
    (void)c.refused();   // the choice simply opens again
    if (jamAsk_ >= 0 && c.canAct()) { c.act(net::ActKind::Jam, jamAsk_); jamAsk_ = -1; }
    if (playing_ || seq_.busy() || seat_[me_].seq.busy() || !c.canAct()) return;
    switch (view_.phase) {
    case TPhase::Grab:
        if (view_.seat[me_].taking) prompt_ = view_.seat[me_].held == Item::None ? Prompt::Intake : Prompt::Place;
        break;
    case TPhase::Turn: if (view_.turn == me_) prompt_ = Prompt::Turn; break;
    case TPhase::Steal: if (view_.turn == me_) prompt_ = Prompt::Steal; break;
    case TPhase::Jam: if (view_.turn == me_ && jamReady_) prompt_ = Prompt::Jammer; break;
    case TPhase::Aim: if (view_.turn == me_) prompt_ = Prompt::Aim; break;
    default: break;
    }
    const int k = in.choose;
    switch (prompt_) {
    case Prompt::Intake: if (in.take) c.act(net::ActKind::Grab); break;
    case Prompt::Place: if (k >= 0 && k < kGridSlots && view_.seat[me_].items[k] == Item::None) c.act(net::ActKind::Place, 0, k); break;
    case Prompt::Turn:
        if (k == kGun) c.act(net::ActKind::Take);
        else if (canTake(me_, k)) c.act(net::ActKind::Use, 0, k);
        break;
    case Prompt::Steal: if (k >= 0 && canTake(k / 8, k % 8)) c.act(net::ActKind::Steal, k / 8, k % 8); break;
    case Prompt::Aim: if (k >= 0 && k < 4 && canAim((Dir)k)) c.act(net::ActKind::Shoot, seatAt(me_, (Dir)k)); break;
    case Prompt::Jammer: if (k >= 0 && k < 4) jamPress(k); break;
    default: break;
    }
}

#if BR3DS_DEV
// Dev tests: this seat's view held at a moment of using an item, to lay beside the original's (tools/godot/shot_mp.gd).
void TableFlow::devPose(int id, float t) {
    Seat& p = seat_[me_];
    const std::string anim = "use item id " + std::to_string(id) + " first person";
    for (int a : {p.pGun[0], p.pBox[0], p.pMachine[0], p.pItems[0]}) p.sc.play(a, "RESET");
    p.sc.update(.01f);   // to their ends, so that none of them runs on over the item's
    p.sc.onMethod = nullptr;
    p.sc.onAudio = nullptr;
    showGun(me_, id == 1 || id == 2 || id == 5);
    p.sc.play(p.pItems[0], anim);
    p.sc.update(0.f);   // the first step only takes up the starting pose
    p.sc.update(t);
    p.sc.updateTransforms();
    if (id == 3) { jamLoop_ = -1.f; jamReset(); }
    collect();
}

// The same for the camera: at one of the original's sockets, with nothing in the hands. Returns this seat's place.
int TableFlow::devView(const std::string& socket) {
    Seat& p = seat_[me_];
    for (int a : {p.pGun[0], p.pBox[0], p.pMachine[0], p.pItems[0]}) p.sc.play(a, "RESET");
    p.sc.update(.01f);
    showGun(me_, false);
    if (const TableData::Socket* to = data_.socket(socket)) {
        p.sc.setPosition(cam_.node, to->pos);
        p.sc.setRotationDeg(cam_.node, to->rot);
        p.sc.node(cam_.lens).fov = to->fov;
        if (cam_.defib >= 0) p.sc.setPosition(cam_.defib, defibAt(to->fov));
    }
    p.sc.updateTransforms();
    collect();
    return me_;
}
#endif

} // namespace br::game
