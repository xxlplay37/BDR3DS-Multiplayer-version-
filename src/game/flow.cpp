// Game flow (see flow.h). Timings and animation names follow the original game's sequences; the text
// comes from the user's own game (romfs/data/text_EN.txt).
#include "game/flow.h"
#if BR3DS_DEV
#include "platform/autotest.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <3ds.h>

namespace br::game {

namespace {

// Node paths in the table scene (names from the original scene).
const char* kShotgunAnim = "tabletop parent/shotgun main parent/anim_shotgun main parent";
const char* kDealerHandsAnim = "dealer hands main1/animator_dealer hands";
const char* kDealerAnim = "dealer model parent/animator_dealer parent";
const char* kPlayerItemsAnim = "player item interaction parent/animator_player items";
const char* kLoadHandAnim = "tabletop parent/shotgun main parent/shotgun parent new/dealer hand_shotgun right/animator_dealer hand shotgun right";
const char* kCompartmentAnim = "tabletop parent/main tabletop/compartment_shells/animator_shell compartment";
const char* kHandL = "tabletop parent/shotgun main parent/shotgun parent new/shotgun-forearm_003/dealer hand shotgun_left";
const char* kHandR = "tabletop parent/shotgun main parent/shotgun parent new/dealer hand_shotgun right";
const char* kCuffBar = "player cuff bar/handcuffs player bar";
const char* kCuffBarAnim = "player cuff bar/animator_handcuffs player bar";
const char* kExamine = "tabletop parent/shotgun main parent/shotgun parent new/shotgun-forearm_003/shotgun_bolt carrier_003/shotgun_pos shell_003/shell parent";
const char* kFlicker[2] = {
    "tabletop parent/main tabletop/health counter/health counter ui parent/health UI_player side/symbol_player1/animator_flicker digit player",
    "tabletop parent/main tabletop/health counter/health counter ui parent/health UI_dealer side/symbol_dealer1/animator_flicker digit enemy"};

Mat34 trs(const Vec3& pos, const Vec3& rotDeg) {
    float R[3][3];
    eulerYXZToBasis({deg2rad(rotDeg.x), deg2rad(rotDeg.y), deg2rad(rotDeg.z)}, R);
    return composeTRS(pos, R, {1, 1, 1});
}

// first mesh node in a small scene, for tinting its surface materials
int firstMeshNode(const Scene& s) {
    for (int i = 0; i < s.nodeCount(); i++)
        if (s.node(i).mesh >= 0) return i;
    return -1;
}

void tintSurface(Scene& s, int node, int surface, const Vec3& rgb) {
    if (node < 0 || s.node(node).mesh < 0) return;
    const Mesh& m = s.meshes()[s.node(node).mesh];
    if (surface >= m.surfaceCount) return;
    int mi = s.surfaces()[m.firstSurface + surface].material;
    if (surface < (int)s.node(node).surfOverride.size() && s.node(node).surfOverride[surface] >= 0) mi = s.node(node).surfOverride[surface];
    if (mi < 0) return;
    Material& mat = s.materials()[mi];
    mat.albedo = {rgb.x, rgb.y, rgb.z, mat.albedo.w};
    mat.albedoTex = -1;
}

// Gives a node its own copy of each surface's material (as its surface override), so that tinting or fading it
// leaves the other meshes that share the material alone. Godot sets these shells' surface overrides per node; here
// the ejected shells and the examined one shared one material, and a shot recoloured every shell on the table.
void ownMaterials(Scene& s, int node) {
    if (node < 0 || s.node(node).mesh < 0) return;
    const Mesh& m = s.meshes()[s.node(node).mesh];
    std::vector<int>& ov = s.node(node).surfOverride;
    if ((int)ov.size() < m.surfaceCount) ov.resize(m.surfaceCount, -1);
    for (int k = 0; k < m.surfaceCount; k++) {
        int mi = ov[k] >= 0 ? ov[k] : s.surfaces()[m.firstSurface + k].material;
        if (mi < 0) continue;
        s.materials().push_back(s.materials()[mi]);
        ov[k] = (int)s.materials().size() - 1;
    }
}

// The original spawns these scenes and then sets the instance root's position and rotation, replacing
// the root's own rotation (scale is kept). Prop transforms here are applied on top of the scene's node
// transforms, so cancel the root's rotation first.
Mat34 rootFix(const Scene& s) {
    for (int i = 0; i < s.nodeCount(); i++) {
        if (s.node(i).parent >= 0) continue;
        float I[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        return composeTRS({0, 0, 0}, I, s.node(i).scl) * inverse(s.localMatrix(s.node(i)));
    }
    return Mat34::identity();
}

} // namespace

// ------------------------------------------------------------------------------------ camera rig
CamSocket CameraRig::current() const {
    if (t_ >= 1.f) return to_;
    float c = godotEase(t_, 0.2f);
    CamSocket s = to_;
    s.pos = lerp(from_.pos, to_.pos, c);
    s.rotDeg = lerp(from_.rotDeg, to_.rotDeg, c);
    s.fov = lerpf(from_.fov, to_.fov, c);
    return s;
}

gfx::CameraView CameraRig::view() const {
    CamSocket s = current();
    gfx::CameraView v;
    v.world = trs(s.pos, s.rotDeg);
    v.fovDeg = s.fov;
    v.cullMask = 0xFFFFF;   // the original camera's cull mask leaves out the high (UI/special) layers
    return v;
}

// ------------------------------------------------------------------------------------------ init
bool Flow::init(Scene& table, const char* romfsDir) {
    table_ = &table;
    std::string dir = romfsDir;
    if (!layout_.load((dir + "/data/layout.txt").c_str())) return false;
    text_.load((dir + "/data/text_EN.txt").c_str());

    auto P = [&](const std::string& p) { return table.player(p); };
    pShotgun_ = P(kShotgunAnim);
    pDealerHands_ = P(kDealerHandsAnim);
    pDealer_ = P(kDealerAnim);
    pPlayerItems_ = P(kPlayerItemsAnim);
    pLoadHand_ = P(kLoadHandAnim);
    pCompartment_ = P(kCompartmentAnim);
    pCuffBar_ = P(kCuffBarAnim);
    pCompartments_ = P("tabletop parent/main tabletop/compartments parent/animator_compartments");
    pDefib_ = P("player defib device parent/animator_player defib device");
    pGridHint_ = P("item grid indicator parent/animator_grid indicator");
    pBriefcase_ = P("tabletop parent/main tabletop/compartments parent/animator_briefcase compartments");
    pGod_ = P("release form_god/animator_god release form");
    {
        const std::string ri = "tabletop parent/main tabletop/health counter/health counter ui parent/round indicator parent";
        nRoundParent_ = table.find(ri);
        nRoundInd_ = table.find(ri + "/round indicator");
        pRoundBlink_ = P(ri + "/animator_round blinker");
    }
    nCamera_ = table.find("Camera");
    // the original's brackets in the scene are clear until pointed at (ui_opacity_inactive 0); here the bottom screen has them
    for (int i = 0; i < table.nodeCount(); i++) {
        const std::string at = table.pathOf(i);
        if (at.find("bracket selection 3d_") != std::string::npos || at.find("3d ui_briefcase intake") != std::string::npos) table.setVisible(i, false);
    }
    pIntro_ = P("intro parent/animator_intro");
    pClubHit_ = P("backroom main parent/club light underside_CLUB/animator_light hit");
    // the brick wall above the defibrillator side (backroom visual parent/Plane_020) faces away from the seat
    // but shows in the original; drawn from both sides (docs/decisions.md)
    if (int w = table.find("backroom visual parent/Plane_020"); w >= 0 && table.node(w).mesh >= 0) {
        const Mesh& m = table.meshes()[table.node(w).mesh];
        for (int k = 0; k < m.surfaceCount; k++) {
            int mi = table.surfaces()[m.firstSurface + k].material;
            if (mi >= 0) table.materials()[mi].flags |= fmt::MF_CULL_NONE;
        }
    }
    // the burner phone's screen quads (phone screen_UI / _UI2, material overrides) face away from the camera here,
    // so their scrolling cracked screen never showed: drawn from both sides
    for (int i = 0; i < table.nodeCount(); i++) {
        const Node& nd = table.node(i);
        if (nd.matOverride < 0 || table.pathOf(i).find("phone screen_UI") == std::string::npos) continue;
        table.materials()[nd.matOverride].flags |= fmt::MF_CULL_NONE;
    }
    {
        const std::string hp = "dealer hands main1/dealer hands parent/";
        nHandsRoot_ = table.find("dealer hands main1/dealer hands parent");
        nHandParent_[0] = table.find(hp + "hand parent left");
        nHandParent_[1] = table.find(hp + "hand parent_right");
        nHandDef_[0] = table.find(hp + "hand parent left/dealer hand left_default");
        nHandDef_[1] = table.find(hp + "hand parent_right/dealer hand right_default");
        for (int& n : nHandItem_) n = -1;
        nHandItem_[(int)Item::Cigarettes] = table.find(hp + "hand parent left/dealer hand left_cigarette pack");
        nHandItem_[(int)Item::Beer] = table.find(hp + "hand parent left/dealer hand left_beer");
        nHandItem_[(int)Item::Medicine] = table.find(hp + "hand parent left/dealer hand left_pill box");
        nHandItem_[(int)Item::Inverter] = table.find(hp + "hand parent left/dealer hand left_inverter");
        nHandItem_[(int)Item::Adrenaline] = table.find(hp + "hand parent left/dealer hand left_adrenaline");
        nHandItem_[(int)Item::Handcuffs] = table.find(hp + "hand parent_right/dealer hand right_handcuffs");
        nHandItem_[(int)Item::Handsaw] = table.find(hp + "hand parent_right/dealer hand right_handsaw");
        nHandItem_[(int)Item::Magnifier] = table.find(hp + "hand parent_right/dealer hand right_magnifying glass");
        nHandItem_[(int)Item::Phone] = table.find(hp + "hand parent_right/dealer hand right_phone");
        // HandManager.parentOriginal_pos/rot (HandFailsafe puts the hands back here)
        handOrigPos_[0] = {0.032f, -0.018f, 2.917f};  handOrigRot_[0] = {0.f, 11.7f, -3.9f};
        handOrigPos_[1] = {-0.032f, -0.018f, -2.834f}; handOrigRot_[1] = {0.f, -12.6f, -2.5f};
        pHeadLook_ = P("dealer model parent/animator_dealer head look");
    }
    nHeadNormal_ = table.find("dealer model parent/dealer head rigged1/Armature/Skeleton3D/dealer head mesh");
    nHeadCrushed_ = table.find("dealer model parent/dealer head rigged1/Armature/Skeleton3D/dealer head mesh/dealer head crushed");
    nSmoker_ = table.find("intro parent/smoker dude revive player1");
    for (const char* p : {"intro parent/bathroom door", "intro parent/backroom door", "intro parent/player leg"}) {
        int n = table.find(p);
        if (n < 0) continue;
        const Node& nd = table.node(n);
        introRest_.push_back({n, nd.pos, nd.rot, nd.scl, nd.quat, nd.useQuat, nd.visible});
    }
    pSmoker_ = P("intro parent/smoker dude revive player1/animator_smoker dude revival");
    if (nSmoker_ >= 0) table.setVisible(nSmoker_, false);
    nClub_.clear();
    for (const char* c : {"backroom main parent/Cube_120_CLUB", "backroom main parent/light main door_CLUB",
                          "backroom main parent/light main door2_CLUB", "backroom main parent/club light underside_CLUB",
                          "restroom_CLUB"})
        if (int n = table.find(c); n >= 0) nClub_.push_back(n);
    blink_.clear();
    for (const Blinker& b : layout_.blinkers) {
        BlinkState st;
        st.node = table.find(b.mesh);
        if (st.node < 0 || table.node(st.node).mesh < 0) continue;
        st.mat[0] = b.mat[0];
        st.mat[1] = b.mat[1];
        st.dmin = b.delayMin;
        st.dmax = b.delayMax;
        blink_.push_back(st);
    }
    for (int s = 0; s < 2; s++) {
        pEject_[s] = P(layout_.eject[s].animator);
        pEjectFade_[s] = P(layout_.eject[s].fader);
        nEjectMesh_[s] = table.find(layout_.eject[s].mesh);
        pFlicker_[s] = P(kFlicker[s]);
        for (int i = 0; i < 7; i++) nHealth_[s][i] = table.find(layout_.health[s][i]);
    }
    nHandL_ = table.find(kHandL);
    nHandR_ = table.find(kHandR);
    nCuffBar_ = table.find(kCuffBar);
    nExamine_ = table.find(kExamine);
    nShellParent_ = table.find(layout_.shellParent);
    nGun_ = table.find("tabletop parent/shotgun main parent/shotgun parent new");
    nMuzzleModel_ = table.find("tabletop parent/shotgun main parent/shotgun parent new/muzzle flash test1/Cylinder");
    nMuzzleLight_ = table.find("tabletop parent/shotgun main parent/light_muzzle flash");
    nSmoke_ = table.find("tabletop parent/shotgun main parent/particle_smoke muzzle");
    nSmokeChamber_ = table.find("tabletop parent/shotgun main parent/particle_smoke chamber");
    {
        const std::string ui = "tabletop parent/main tabletop/health counter/health counter ui parent/";
        nDonScore_ = table.find(ui + "indicator_endless score");
        nDonText_ = table.find(ui + "indicator_double or nothing");
        const std::string km = "double nothing machine1/Cylinder_018/Cylinder_013/Cube_129/";
        nDonMachine_ = table.find("double nothing machine1");
        nPills_ = table.find("restroom_CLUB/pill bottle main");
        nPillYes_ = table.find("restroom_CLUB/pill choice_yes");
        nPillNo_ = table.find("restroom_CLUB/pill choice_no");
        pPillFlicker_ = table.player("restroom_CLUB/pill bottle main/light_pill flicker/anim_pill flicker");
        pLightRevert_ = table.player("intro parent/animator light revert");
        // the CRT behind the bathroom wall (CRT manager's nodes)
        {
            const std::string w = "restroom_CLUB/bathroom wall main_crt hole/", c = w + "crt main parent/", s = c + "crt screen main/";
            nRestroom_ = table.find("restroom_CLUB");
            nCrtWall_ = table.find(w.substr(0, w.size() - 1));
            nCrtMask_ = table.find("light parent/light_crt mask");
            nCrt_ = table.find(c.substr(0, c.size() - 1));
            for (const char* p : {"mirror normal", "Cube_111/faucet tap_normal2", "Cube_111/faucet tap_normal3",
                                  "Cube_111/faucet tap_normal", "faucet parent_normal"})
                crtNormal_.push_back(table.find(std::string("restroom_CLUB/") + p));
            for (const char* p : {"mirror broken", "faucets_crt hole/faucet tap_crt hole", "faucets_crt hole/faucet tap_crt hole_001",
                                  "faucets_crt hole/faucet tap_crt hole_002"})
                crtBroken_.push_back(table.find(w + p));
            const std::string b = s + "crt bootup/";
            for (int i = 1; i <= 7; i++) crtBoot_.push_back(table.find(b + "line" + std::to_string(i)));
            for (int i = 1; i <= 6; i++) {
                nCrtPart_[i - 1] = table.find(b + "part" + std::to_string(i));
                crtBoot_.push_back(nCrtPart_[i - 1]);
            }
            for (const char* p : {"line13_5", "line14", "line15", "line16"}) crtBoot_.push_back(table.find(b + p));
            for (int i = 1; i <= 10; i++) crtLogo_.push_back(table.find(b + "logo boot" + std::to_string(i)));
            const std::string st = s + "crt screen_player stats/";
            static const char* kStat[7][2] = {{"stats text7 shots fired", "stats_shots fired"}, {"stats text1 shells ejected", "stats_shells ejected"},
                                              {"stats text2 doors kicked", "stats_doors kicked"}, {"stats text3 cigs smoked", "stats_cigs smoked"},
                                              {"stats text4 rounds beat", "stats_rounds beat"}, {"stats text5 ml drank", "stats_ml drank"},
                                              {"stats text6 total cash", "stats_total cash"}};
            for (int i = 0; i < 7; i++) {
                crtStats_.push_back(table.find(st + kStat[i][0]));
                nCrtValue_[i] = table.find(st + kStat[i][0] + "/" + kStat[i][1]);
            }
            nCrtStatsParent_ = table.find(s + "crt screen_player stats");
            nCrtBoardParent_ = table.find(s + "crt screen_top leaderboard");
            nCrtNoCon_ = table.find(s + "no connection");
            nCrtScreen_ = table.find(s.substr(0, s.size() - 1));
            static const char* kKey[4] = {"crt button mesh_left", "crt button mesh_right", "crt button mesh_window", "crt button mesh_exit"};
            for (int k = 0; k < 4; k++) nCrtKey_[k] = table.find(c + kKey[k]);
            static const char* kIcon[4] = {"crt icon_top leaderboard", "crt icon_global overview", "crt icon_friends", "crt icon_player stats"};
            for (int k = 0; k < 4; k++) nCrtIcon_[k] = table.find(s + "crt main icons/" + kIcon[k]);
            pCrtIconFade_ = table.player(s + "crt main icons/anim_icon fade");
        }
        // the counter's icons glow at full strength on the display (lit, they came out dim and grey)
        // and so does the CRT's screen text (Label3D draws unshaded)
        for (int root : {table.find(ui.substr(0, ui.size() - 1)), nCrtScreen_}) {
            std::vector<int> stack;
            if (root >= 0) stack.push_back(root);
            while (!stack.empty()) {
                int i = stack.back();
                stack.pop_back();
                const Node& nd = table.node(i);
                for (int c : nd.children) stack.push_back(c);
                if (nd.mesh < 0) continue;
                const Mesh& mm = table.meshes()[nd.mesh];
                for (int k = 0; k < mm.surfaceCount; k++) {
                    int mi = table.surfaces()[mm.firstSurface + k].material;
                    if (k < (int)nd.surfOverride.size() && nd.surfOverride[k] >= 0) mi = nd.surfOverride[k];
                    if (nd.matOverride >= 0) mi = nd.matOverride;
                    if (mi >= 0 && table.materials()[mi].albedoTex >= 0) table.materials()[mi].flags |= fmt::MF_UNSHADED;
                }
            }
        }
        // the pill bottle shines in the original (its plastic's specular under the bathroom lights)
        if (nPills_ >= 0 && table.node(nPills_).mesh >= 0) {
            const Mesh& pm = table.meshes()[table.node(nPills_).mesh];
            for (int k = 0; k < pm.surfaceCount; k++) {
                int mi = table.surfaces()[pm.firstSurface + k].material;
                if (mi >= 0) table.materials()[mi].flags |= fmt::MF_SPECULAR;
            }
        }
        // the pill choice's click targets are not seen (Interaction collision planes)
        if (nPillYes_ >= 0) table.setVisible(nPillYes_, false);
        if (nPillNo_ >= 0) table.setVisible(nPillNo_, false);
        pDonMachine_ = table.player("double nothing machine1/animator_double nothing machine");
        nDonKey_[0] = table.find(km + "double yes mesh");
        nDonKey_[1] = table.find(km + "double no mesh");
        pDonKey_[0] = table.player(km + "double yes mesh/anim_double yes");
        pDonKey_[1] = table.player(km + "double no mesh/anim_double no");
    }
    if (nSmoke_ >= 0) gfx::setPuffMesh(table.node(nSmoke_).pMesh);
    emitters_.clear();
    for (int i = 0; i < table.nodeCount(); i++)
        if (i != nSmoke_ && i != nSmokeChamber_ && table.node(i).pAmount > 0.f) {
            // mat_smoke is lit (per-pixel): the zippo's flame light turns its wisp into the flame, the ember light
            // tints the exhale. The light that belongs to the emitter: a child, else a sibling.
            Emitter e{i};
            for (int c : table.node(i).children)
                if (table.node(c).lightRange > 0.f) e.light = c;
            int par = table.node(i).parent;
            if (e.light < 0 && par >= 0)
                for (int c : table.node(par).children)
                    if (table.node(c).lightRange > 0.f) e.light = c;
            emitters_.push_back(e);
        }
    nDefib_ = table.find("player defib device parent");
    {
        const std::string m = "signature machine2/signature machine main parent/baseplate main/";
        nWaiver_ = table.find("signature machine2/release form on table");
        nWaiverSep_ = table.find("signature machine2/release form signed separate");
        nMachine_ = table.find("signature machine2/signature machine main parent");
        nShotgunParent_ = table.find("tabletop parent/shotgun main parent");
        pWaiver_ = table.player("standalone managers/signature manager/animator_pickup waiver");
        nMarker_ = table.find(m + "screen parent/entry marker");
        for (int i = 0; i < 6; i++) {
            nLetter_[i] = table.find(m + "screen parent/letter_" + std::to_string(i));
            nLed_[i] = table.find(m + "baseplate pivot/hinge lower part/main writer hinge/blinker_writer hinge_00" + std::to_string(i + 1));
            // the baked placeholder letters ("PLAYER") and the signed letters: drawn by the port instead
            nStrip_[i] = table.find(m + "release form1_003/letter_signed_joined_" + std::to_string(i));
            nSigned_[i] = table.find("signature machine2/release form signed separate/letter_signed_separate_" + std::to_string(i));
            for (int n : {nLetter_[i], nStrip_[i], nSigned_[i]})
                if (n >= 0) table.setVisible(n, false);
        }
        if (nMarker_ >= 0) table.setVisible(nMarker_, false);
        if (nMachine_ >= 0) table.setVisible(nMachine_, false);
        const std::string kc = m + "button colliders parent/button colliders sub-parent/button_";
        for (int k = 0; k < 28; k++)
            nKey_[k] = table.find(kc + (k < 26 ? std::string(1, (char)('a' + k)) : k == 26 ? std::string("backspace") : std::string("enter")));
        if (nShotgunParent_ >= 0) shotgunHome_ = table.node(nShotgunParent_).pos;
    }
    nTextYou_ = table.find("ui parent_shooting decision/text you");
    nTextDealer_ = table.find("ui parent_shooting decision/text dealer");
    if (nMuzzleModel_ >= 0) {
        // the cone's material is keyed from alpha 0 by its "fire" animation: give it full alpha here and fade the
        // node's transparency instead (left at 0 the cone never showed)
        ownMaterials(table, nMuzzleModel_);
        const Node& mn = table.node(nMuzzleModel_);
        if (mn.mesh >= 0) {
            const Mesh& me = table.meshes()[mn.mesh];
            for (int k = 0; k < me.surfaceCount; k++) {
                int mi = k < (int)mn.surfOverride.size() && mn.surfOverride[k] >= 0 ? mn.surfOverride[k]
                                                                                    : table.surfaces()[me.firstSurface + k].material;
                if (mi >= 0) table.materials()[mi].albedo.w = 1.f;
            }
        }
        table.setVisible(nMuzzleModel_, false);
    }
    if (nDefib_ >= 0) table.setVisible(nDefib_, false);
    for (int n : {nTextYou_, nTextDealer_})
        if (n >= 0) table.node(n).transparency = 1.f;
    nGridHint_ = table.find("item grid indicator parent");
    if (nGridHint_ >= 0) table.setVisible(nGridHint_, false);
    {
        const char* ui = "tabletop parent/main tabletop/health counter/health counter ui parent/";
        const char* parts[3] = {"health UI_dealer side", "health UI_player side", "health UI_dividing line"};
        for (int i = 0; i < 3; i++) nCounterUi_[i] = table.find((std::string(ui) + parts[i]).c_str());
        nPlayerWin_ = table.find((std::string(ui) + "indicator_player win").c_str());
        if (nPlayerWin_ >= 0) table.setVisible(nPlayerWin_, false);
        nPlayerName_ = table.find((std::string(ui) + "health UI_player side/text_player").c_str());
    }
    {
        // DefibCutter / DefibBlade nodes
        const std::string hc = "health counter main1/main counter/";
        const std::string hp = hc + "health counter parent/";
        pCutter_ = P((hc + "animator_defib cutter").c_str());
        nSkull_.clear();
        for (int k = 0; k < table.nodeCount(); k++) {
            const std::string p = table.pathOf(k);
            if (p.find("health counter ui parent/") != std::string::npos && p.size() > 6 && p.compare(p.size() - 6, 6, " skull") == 0)
                nSkull_.push_back(k);
        }
        static const char* kCon[5] = {"connecting with", "socket calibration 1", "socket calibration 2", "all systems ok",
                                      "awaiting remote access"};
        for (int k = 0; k < 5; k++)
            nConsole_[k] = table.find((hp + "defib cutter parent_player side/defib cutter console ui parent/" + kCon[k]).c_str());
        for (int s = 0; s < 2; s++) {
            const char* w = s == 0 ? "player" : "dealer";
            std::string blade = hp + "defib cutter parent_" + w + " side/defib cutter parent_" + w + " side_hoist parent/defib cutter parent_" +
                                w + " side_blade parent/defib cutter parent_" + w + " side_blade/animator_blade " + w;
            pBlade_[s] = P(blade.c_str());
            nWireNormal_[s] = table.find((hp + "defib wire " + w + " side_normal").c_str());
            nWireBroken_[s] = table.find((hp + "defib wire " + w + " side_broken").c_str());
            nErrorUi_[s] = table.find((hp + "health counter error_" + w).c_str());
        }
    }
    nSegment_ = table.find("tabletop parent/shotgun main parent/shotgun parent new/shotgun cut segment");
    if (nSegment_ >= 0) {
        const Node& sn = table.node(nSegment_);
        segmentMat_ = sn.matOverride;
        if (segmentMat_ < 0 && sn.mesh >= 0) segmentMat_ = table.surfaces()[table.meshes()[sn.mesh].firstSurface].material;
    }
    nItemParent_ = table.find(layout_.itemParent);
    for (int c = 0; c < 4; c++)
        nComp_[c] = table.find("tabletop parent/main tabletop/compartments parent/compartment " + std::to_string(c + 1));
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < kGridSlots; i++) nGrid_[s][i] = table.find(layout_.grid[s][i]);

    table.onMethod = [this](const MethodCall& c) { onMethod(c); };

    // the shells the shots tint and fade, each on its own materials (before anything holds a material pointer)
    for (int n : {nEjectMesh_[0], nEjectMesh_[1], nExamine_}) ownMaterials(table, n);
    // ...and drawn as the tray's shells are (lit per vertex, no shadow, the same colours): they and what hangs under them
    for (int i = 0; i < table.nodeCount(); i++)
        for (int a = i; a >= 0; a = table.node(a).parent)
            if (a == nEjectMesh_[0] || a == nEjectMesh_[1] || a == nExamine_) { table.node(i).shellLit = true; break; }

    // prop scenes: shells (one tinted live, one blank) and one scene per item type
    for (int k = 0; k < 2; k++) {
        Scene* s = new Scene();
        if (!s->load((dir + "/scenes/shell.bsc").c_str())) { delete s; return false; }
        tintSurface(*s, firstMeshNode(*s), 1, layout_.shellColor[k]);
        s->updateTransforms();
        shellFix_ = rootFix(*s);
        shellScene_[k] = s;
        owned_.push_back(s);
    }
    for (int i = 0; i < kItemCount; i++) { itemFix_[i] = itemRootInv_[i] = Mat34::identity(); itemRootScl_[i] = {1, 1, 1}; }
    for (int i = 1; i < kItemCount; i++) {
        const std::string& name = layout_.items[0][i].scene;
        if (name.empty()) continue;
        Scene* s = new Scene();
        if (!s->load((dir + "/scenes/" + name + ".bsc").c_str())) { delete s; continue; }
        s->updateTransforms();
        itemFix_[i] = rootFix(*s);
        for (int n = 0; n < s->nodeCount(); n++)
            if (s->node(n).parent < 0) {
                itemRootInv_[i] = inverse(s->localMatrix(s->node(n)));
                itemRootScl_[i] = s->node(n).scl;
                break;
            }
        itemScene_[i] = s;
        owned_.push_back(s);
    }
    nStatueCup_ = table.find("backroom visual parent/Cylinder_007");
    {
        Scene* s = new Scene();   // only packed with the update's files
        if (s->load((dir + "/scenes/statue.bsc").c_str())) { statueScene_ = s; s->updateTransforms(); owned_.push_back(s); }
        else delete s;
    }
    if (const CamSocket* home = layout_.socket("home")) cam_.snap(*home);
    return pShotgun_ >= 0 && pDealerHands_ >= 0;
}

// ---------------------------------------------------------------------------------------- helpers
void Flow::camGo(const char* socket) {
    if (introCam_) releaseIntroCam();   // lerp on from wherever the intro animation left the camera
    const CamSocket* s = layout_.socket(socket);
    if (!s) return;
    if (std::strcmp(socket, "briefcase") == 0) {
        // the item box's view sits a little further over the table than the original's socket, so the table's near
        // edge and the floor past it stay out of view (as the box sinks and slides off toward that edge); the item
        // in hand moves with it (inHand)
        CamSocket b = *s;
        b.pos = b.pos + boxCamShift();
        cam_.go(b);
        return;
    }
    cam_.go(*s);
}

Vec3 Flow::boxCamShift() const {
    const CamSocket* s = layout_.socket("briefcase");
    if (!s) return {};
    float yaw = deg2rad(s->rotDeg.y);
    return Vec3{-std::sin(yaw), 0.f, -std::cos(yaw)} * 0.9f;   // Godot's -Z turned by the yaw, level
}

// where an item is held while the box is open: the original's place, moved with the box camera (in the item parent)
Vec3 Flow::inHand(const ItemPlace& ip) const {
    Mat34 inv = inverse(itemParentWorld());
    Vec3 d = inv.xform(boxCamShift()) - inv.xform(Vec3{});
    return ip.inHandPos + d;
}

void Flow::play(int player, const char* anim) {
    if (player >= 0) table_->play(player, anim);
}

float Flow::animLen(int player, const char* anim) const {
    return player >= 0 ? table_->animLength(player, anim) : 0.f;
}

void Flow::setNodeVisible(const std::string& path, bool v) {
    int n = table_->find(path);
    if (n >= 0) table_->setVisible(n, v);
}

float Flow::blinkRand(float a, float b) {
    blinkRng_ ^= blinkRng_ << 13; blinkRng_ ^= blinkRng_ >> 17; blinkRng_ ^= blinkRng_ << 5;
    return a + (b - a) * ((blinkRng_ >> 8) / 16777216.f);
}

// Each LED shows mat_1 for a random delay, then mat_2 for the same delay, and repeats (BlinkerBranch).
void Flow::updateBlinkers(float dt) {
    for (BlinkState& b : blink_) {
        b.t -= dt;
        if (b.t > 0) continue;
        if (b.on == 0) b.delay = blinkRand(b.dmin, b.dmax);   // a new cycle picks its delay
        b.t = b.delay;
        int m = b.mat[b.on];
        b.on ^= 1;
        if (m < 0) continue;
        Node& n = table_->node(b.node);
        int surfs = table_->meshes()[n.mesh].surfaceCount;
        if ((int)n.surfOverride.size() < surfs) n.surfOverride.resize(surfs, -1);
        n.surfOverride[0] = m;
    }
}

// Compartments closed, briefcase down, round indicator off: the table as a fresh scene shows it.
void Flow::swapSkulls(bool on) {
    skullsSwapped_ = on;
    for (int k : nSkull_) {
        Node& sk = table_->node(k);
        sk.layers = on ? (sk.layers | 1u) : (sk.layers & ~1u);
        if (sk.parent >= 0) {
            Node& par = table_->node(sk.parent);
            par.layers = on ? (par.layers & ~1u) : (par.layers | 1u);
        }
    }
}

void Flow::resetCutter() {
    if (skullsSwapped_) swapSkulls(false);
    cutterReady_ = cutDialogueSent_ = trueDeathSetup_ = false;
    for (int s = 0; s < 2; s++) {
        wireReq_[s] = displayBroken_[s] = false;
        if (nWireNormal_[s] >= 0) table_->setVisible(nWireNormal_[s], true);
        if (nWireBroken_[s] >= 0) table_->setVisible(nWireBroken_[s], false);
        if (nErrorUi_[s] >= 0) table_->setVisible(nErrorUi_[s], false);
        play(pBlade_[s], "RESET");
    }
    for (int n : nConsole_) if (n >= 0) table_->setVisible(n, false);
    play(pCutter_, "RESET");
}

// DefibCutter.PlayError: one of its error beeps at random
void Flow::defibError() {
    if (layout_.defibError.empty()) return;
    sfx("health counter main1/defib_error", 1.f, layout_.defibError[rand() % layout_.defibError.size()]);
}

// RoundManager.StartRound, the final batch (not endless): the dealer's final-showdown lines (once a run;
// later "BETTER NOT"), then DefibCutter.InitialSetup: the cutter rises, its console boots, the blades open
// and slide over both defibrillator wires
void Flow::cutterSetup() {
    seq_.call([this] { camGo("enemy"); });
    seq_.wait(0.6f);
    if (!cutterDialogueRead_) {
        seq_.call([this] { say(text_("FINAL SHOW1")); });
        seq_.wait(4.f);
        seq_.call([this] { say(text_("FINAL SHOW2")); });
        seq_.wait(4.f);
        seq_.call([this] { say(text_("FINAL SHOW3")); });
        seq_.wait(4.8f);
        seq_.call([this] { hush(); cutterDialogueRead_ = true; });
    } else {
        seq_.call([this] { say(text_("BETTER NOT")); });
        seq_.wait(3.f);
        seq_.call([this] { hush(); });
    }
    seq_.call([this] { camGo("defib setup"); });
    seq_.wait(0.6f);
    seq_.call([this] { play(pCutter_, "initial setup"); sfx("health counter main1/defib_motor"); });
    seq_.wait(3.6f);
    seq_.call([this] { camGo("defib console"); sfx("health counter main1/defib_bootup"); });
    seq_.wait(1.9f);
    for (int k = 0; k < 5; k++) {
        seq_.call([this, k] {
            if (nConsole_[k] >= 0) table_->setVisible(nConsole_[k], true);
            sfx("health counter main1/defib_console beep", 0.8f + 0.2f * (float)(rand() % 1000) / 1000.f);
        });
        seq_.wait(0.09f);
    }
    seq_.wait(0.4f);
    seq_.call([this] { camGo("defib setup"); });
    seq_.wait(0.6f);
    seq_.call([this] {
        play(pBlade_[0], "open");
        play(pBlade_[1], "open");
        sfx("health counter main1/defib_blade player", 1.f, layout_.bladeOpen);   // the dealer's opens silently
    });
    seq_.wait(0.5f);
    seq_.call([this] { play(pCutter_, "main setup"); sfx("health counter main1/defib_blade move"); });
    seq_.wait(0.6f);
    seq_.call([this] { camGo("defib blade insert"); });
    seq_.wait(1.8f);
    seq_.call([this] { camGo("home"); });
    seq_.wait(0.6f);
    seq_.call([this] { cutterReady_ = true; });
}

// DefibCutter.CutWire: at the start of the next turn after a side drops to 2 or less in the final batch.
// The dealer (and, the first time, "ARE YOU READY?"), the blade closes on that side's wire, its display
// goes dark, the camera checks the counter (the error light flashes) and goes back.
void Flow::cutWire(int side, const char* backTo) {
    std::string back = backTo;
    seq_.call([this] { camGo("enemy"); });
    seq_.wait(3.f);
    if (!cutDialogueSent_) {
        seq_.call([this] { say(text_("ARE YOU READY")); });
        seq_.wait(4.f);
        seq_.call([this] { hush(); cutDialogueSent_ = true; });
        seq_.wait(0.2f);
    }
    seq_.call([this] { camGo("defib blade insert"); });
    seq_.wait(1.f);
    seq_.call([this, side] {
        play(pBlade_[side], "close");
        sfx(side == 0 ? "health counter main1/defib_blade player" : "health counter main1/defib_blade dealer", 1.f, layout_.bladeClose);
        if (nWireNormal_[side] >= 0) table_->setVisible(nWireNormal_[side], false);
        if (nWireBroken_[side] >= 0) table_->setVisible(nWireBroken_[side], true);
        wireReq_[side] = false;
    });
    seq_.wait(0.05f);
    seq_.call([this, side] {
        // BreakDisplay: that side's charges go dark (and the dividing line once both are)
        displayBroken_[side] = true;
        int ui = side == 0 ? 1 : 0;   // nCounterUi_: dealer, player, divider
        if (nCounterUi_[ui] >= 0) table_->setVisible(nCounterUi_[ui], false);
        if (displayBroken_[0] && displayBroken_[1] && nCounterUi_[2] >= 0) table_->setVisible(nCounterUi_[2], false);
    });
    seq_.wait(0.8f);
    seq_.call([this] { camGo("health counter"); });
    seq_.wait(0.6f);
    // FlashError: on, off, on, off, on, off with its beeps
    const float steps[6] = {0.05f, 0.05f, 0.11f, 0.05f, 0.05f, 0.f};
    for (int k = 0; k < 6; k++) {
        bool on = (k % 2) == 0;
        seq_.call([this, side, on, k] {
            if (nErrorUi_[side] >= 0) table_->setVisible(nErrorUi_[side], on);
            if (on || k == 5) defibError();
        });
        if (steps[k] > 0.f) seq_.wait(steps[k]);
    }
    seq_.wait(0.49f);
    seq_.call([this, back] { camGo(back.c_str()); });
    seq_.wait(1.f);
}

// RESET applies at once but would also be applied again by the next update, over whatever is posed after it (the
// shotgun put under the table for the waiver, the intro's camera): the player is stopped behind it.
void Flow::restPose(int player) {
    if (player < 0) return;
    play(player, "RESET");
    table_->stop(player);
}

// What a run can leave on when it is cut short (START held back to the menu, a death, the ending): the scene and its
// scripts are loaded afresh in the original, here the same Flow starts over.
void Flow::clearRunState() {
    pending_.clear();
    known_.clear();
    announced_ = false;
    onContinue_ = nullptr;
    heavenReq_ = restartReq_ = false;
    blackout_ = speakersOff_ = false;
    snapIn_ = false;
    revivalClicks_ = false;
    timeScale_ = slowPitch_ = 1.f;
    slowT_ = -1.f;
    splatT_ = -1.f; splatFrame_ = -1; splatAlpha_ = 0.f;
    shake_ = revival_ = 0.f;
    revivalT_ = adrT_ = adrBackT_ = cigT_ = indicatorT_ = -1.f;
    cigMed_ = 0;
    muzzleT_ = -1.f;
    if (nMuzzleLight_ >= 0) table_->node(nMuzzleLight_).lightEnergy = 0.f;
    if (nMuzzleModel_ >= 0) table_->setVisible(nMuzzleModel_, false);
    if (nDefib_ >= 0) table_->setVisible(nDefib_, false);
    gridHintT_ = 0.f;
    if (nGridHint_ >= 0) table_->setVisible(nGridHint_, false);
    playerWinOn_ = false;
    if (nPlayerWin_ >= 0) table_->setVisible(nPlayerWin_, false);
    // double or nothing: a doubled score kept its value into the next run (and its ending into the main game's)
    runTime_ = 0.f;
    donDoubling_ = donScoreOn_ = donTextOn_ = endlessEnding_ = false;
    donRounds_ = donPrev_ = donStart_ = donEnd_ = donShown_ = donCursor_ = 0;
    donLerpT_ = -1.f;
    restPose(pDonMachine_);
    // the pill choice, the bathroom's CRT and the signature machine, left while in use
    pillUi_ = pillUiTo_ = 0.f;
    crtOn_ = crtViewing_ = false;
    crtZoom_ = 0.f;
    for (bool& l : crtPartLoop_) l = false;
    for (int n : crtBoot_) if (n >= 0) table_->setVisible(n, false);
    for (int n : crtLogo_) if (n >= 0) table_->setVisible(n, false);
    if (nCrtNoCon_ >= 0) table_->setVisible(nCrtNoCon_, false);
    machineOn_ = false;
    if (nMachine_ >= 0) table_->setVisible(nMachine_, false);
}

void Flow::resetTable() {
    resetCutter();
    // the shotgun and the player's items at rest: a run cut short left the gun in someone's hands, or an item's
    // animation still moving the camera
    if (nGun_ >= 0 && gunShaking_) table_->setPosition(nGun_, gunPos_);
    if (nGun_ >= 0 && gunHover_ > 0.f) {
        Vec3 p = table_->node(nGun_).pos;
        p.x = 0.f;
        table_->setPosition(nGun_, p);
    }
    gunShaking_ = false;
    gunHover_ = 0.f;
    restPose(pPlayerItems_);
    restPose(pShotgun_);
    restPose(pLoadHand_);
    // the scene reloads in the original (a death, a new game): the barrel is whole again, with no regrow to show
    segmentTarget_ = 1.f;
    setSegmentAlpha(1.f);
    regrowPending_ = sawnShown_ = regrowWait2_ = cuffWaitReturn_ = cuffWaitHealth_ = dealerReturnWait_ = false;
    drillSaid_ = false;
    play(pCompartments_, "RESET");
    play(pBriefcase_, "RESET");
    play(pRoundBlink_, "RESET");
    if (nRoundParent_ >= 0) table_->setVisible(nRoundParent_, false);
    itemsHidden_ = true;
    // grabFreeze_ too: a death while the dealer was using an item left it set, and the table kept drawing his
    // inventory from before the death (last life's items over the new batch)
    clearItems_ = freezeItems_ = grabFreeze_ = clearRide_ = compStartPending_ = false;
    for (auto& side : hover_) for (float& h : side) h = 0.f;
    move_.on = false;
    lift_.on = false;
    resetDealerHands();
    // the player's cuff bar off (a death while cuffed left it over the table into the next life) and its check
    if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false);
    play(pCuffBar_, "RESET");
    cuffCheckT_ = -1.f;
    smoke_.clear();
}

// The round number lights up on the counter before a batch (RoundManager.RoundIndicator).
void Flow::roundIndicator() {
    seq_.call([this] {
        // the round display has the screen to itself: the charges boot after it (HealthCounter.Bootup)
        setCounterOn(false);
        if (nRoundInd_ >= 0) table_->setVisible(nRoundInd_, false);
        play(pRoundBlink_, "RESET");
        camGo("health counter");
    });
    seq_.wait(0.8f);
    seq_.call([this] {
        int i = std::min(3, rules_.batch() + 1);
        if (nRoundInd_ >= 0) table_->setPosition(nRoundInd_, layout_.roundPos[i]);
        if (nRoundParent_ >= 0) table_->setVisible(nRoundParent_, true);
        // the hum loops from the moment the display lights until the shutdown (speaker_roundHum.stop())
        sfx("tabletop parent/main tabletop/health counter/speaker_round indicator hum");
    });
    seq_.wait(0.8f);
    seq_.call([this] {
        if (nRoundInd_ >= 0) table_->setVisible(nRoundInd_, true);
        play(pRoundBlink_, "round blinking");
    });
    seq_.wait(2.f);
    seq_.call([this] {
        if (nRoundParent_ >= 0) table_->setVisible(nRoundParent_, false);
        sfxStop("tabletop parent/main tabletop/health counter/speaker_round indicator hum");
        play(pRoundBlink_, "RESET");
        sfx("tabletop parent/main tabletop/health counter/speaker_round indicator shutdown");
    });
}

// Item time (ItemManager.BeginItemGrabbing): last batch's items are cleared off, the first time the
// dealer says there are more interesting things, the briefcase rises and the item compartments open.
void Flow::itemIntro() {
    const bool first = !readSwapIntro_;   // decided now: the flags below change while these steps queue
    seq_.call([this, first] { camGo(first ? "enemy" : "home"); });
    if (clearItems_) {
        seq_.wait(0.8f);
        seq_.call([this] {
            play(pCompartments_, "clear items");
            compStartPending_ = true;   // taken once its first frame has posed the compartments (Flow::update)
        });
        seq_.wait(1.4f);
        seq_.call([this] { clearRide_ = compStartPending_ = false; freezeItems_ = false; syncItemProps(); });
        clearItems_ = false;
    }
    seq_.wait(0.8f);
    if (!readSwapIntro_) {
        seq_.call([this] { say(text_("MORE INTERESTING")); });
        seq_.wait(3.f);
        seq_.call([this] { hush(); camGo("home"); });
        seq_.wait(0.8f);
        readSwapIntro_ = true;
    }
    seq_.call([this] { play(pBriefcase_, "show briefcase"); });
    seq_.wait(0.8f);
    seq_.call([this] {
        if (itemsHidden_) play(pCompartments_, "show items");
        itemsHidden_ = false;
    });
    seq_.wait(0.8f);
    seq_.call([this] { camGo("briefcase"); boxOut_ = true; });
    seq_.wait(0.8f);
    if (!readDistIntro_) {
        seq_.call([this] { say(text_.with("ITEMS EACH", std::to_string(rules_.roundDef().itemsToGrab))); });
        seq_.wait(2.5f);
        seq_.call([this] { say(text_("MORE ITEMS")); });
        seq_.wait(2.5f);
        seq_.call([this] { hush(); });
        readDistIntro_ = true;
    }
    seq_.call([this] { grabNextItem(); });
}

// The counter's display (both sides and the dividing line) is lit at boot and switched off between batches.
void Flow::setCounterOn(bool on) {
    counterOn_ = on;
    for (int i = 0; i < 3; i++) {
        bool broken = i == 0 ? displayBroken_[1] : i == 1 ? displayBroken_[0] : (displayBroken_[0] && displayBroken_[1]);
        if (nCounterUi_[i] >= 0) table_->setVisible(nCounterUi_[i], on && !broken);
    }
}

const char* itemTextKey(Item it) {
    static const char* k[kItemCount] = {"", "HANDSAW", "MAGNIFIER", "BEER", "CIGARETTE", "HANDCUFFS",
                                        "MEDICINE", "PHONE", "ADRENALINE", "INVERTER"};
    return k[(int)it];
}

Mat34 Flow::itemIconWorld(Item it) const { return gridWorld(0, 0, it) * itemFix_[(int)it]; }

// The item's model raised along its pickup axis by `amount` (0..1), in the instance root's frame.
Mat34 Flow::liftFix(int side, Item it, float amount) const {
    if (amount <= 0.f) return itemFix_[(int)it];
    const ItemPlace& ip = layout_.items[side][(int)it];
    Vec3 d{0, 0, 0};
    d[ip.hoverAxis] = (ip.hoverTo - ip.hoverFrom) * amount;
    float I[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    return composeTRS({0, 0, 0}, I, itemRootScl_[(int)it]) * composeTRS(d, I, {1, 1, 1}) * itemRootInv_[(int)it];
}

gfx::CameraView Flow::camera() const {
    gfx::CameraView v = cam_.view();
    if (introCam_ && nCamera_ >= 0) {   // the intro animations move the Camera node itself
        v.world = table_->node(nCamera_).world;
        v.fovDeg = table_->node(nCamera_).fov;
    }
    if (crtZoom_ > 0.001f && nCrtScreen_ >= 0) {
        // centre the CRT's screen in the view and move in on it (the keys are on the bottom screen meanwhile)
        const Node& n = table_->node(nCrtScreen_);
        Vec3 c = n.world.origin();
        if (n.mesh >= 0) {
            const Mesh& me = table_->meshes()[n.mesh];
            c = n.world.xform((me.aabbMin + me.aabbMax) * 0.5f);
        }
        float k = crtZoom_ * crtZoom_ * (3.f - 2.f * crtZoom_);
        Vec3 pos = v.world.origin();
        Vec3 fwd = normalize(Vec3{-v.world.m[0][2], -v.world.m[1][2], -v.world.m[2][2]});
        Vec3 d = c - pos;
        float along = dot(d, fwd);
        Vec3 np = pos + (d - fwd * along) * k + fwd * (along * 0.42f * k);
        for (int r = 0; r < 3; r++) v.world.m[r][3] = np[r];
    }
    if (dealerViewK_ > 0.f && splitCamOk_) {
        // SPLIT TABLE: toward the camera over the dealer's half (Monitor::splitTopCamera)
        float k = dealerViewK_ * dealerViewK_ * (3.f - 2.f * dealerViewK_);
        const Mat34& to = splitCam_.world;
        Mat34 w = v.world;
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 4; c++) w.m[r][c] = v.world.m[r][c] + (to.m[r][c] - v.world.m[r][c]) * k;
        // the lerped basis, made orthonormal again (Gram-Schmidt on the back and up axes)
        Vec3 z = normalize(Vec3{w.m[0][2], w.m[1][2], w.m[2][2]});
        Vec3 y = Vec3{w.m[0][1], w.m[1][1], w.m[2][1]};
        y = normalize(y - z * dot(y, z));
        Vec3 x = cross(y, z);
        for (int r = 0; r < 3; r++) { w.m[r][0] = x[r]; w.m[r][1] = y[r]; w.m[r][2] = z[r]; }
        v.world = w;
        v.fovDeg += (splitCam_.fovDeg - v.fovDeg) * k;
    }
    if (shake_ > 0.f)
        for (int r = 0; r < 3; r++) v.world.m[r][3] += v.world.m[r][0] * shakeH_ + v.world.m[r][1] * shakeV_;
    return v;
}

// CameraShaker: random h/v offset within +-intensity/2 for 0.3 s. ObjectShaker on the held shotgun:
// every 0.05 s it jumps by up to 0.015 on all axes, then back.
void Flow::updateShakes(float dt) {
    if (shake_ > 0.f) {
        shake_ -= dt;
        shakeH_ = blinkRand(-0.5f, 0.5f);
        shakeV_ = blinkRand(-0.5f, 0.5f);
    }
    bool want = prompt_ == Prompt::ShootChoice;
    if (nGun_ >= 0 && want != gunShaking_) {
        if (want) gunPos_ = table_->node(nGun_).pos;
        else table_->setPosition(nGun_, gunPos_);
        gunShaking_ = want;
        gunShakeT_ = 0.f;
    }
    if (gridHintT_ > 0.f && (gridHintT_ -= dt) <= 0.f && nGridHint_ >= 0) table_->setVisible(nGridHint_, false);
    if (gunShaking_) {
        gunShakeT_ -= dt;
        if (gunShakeT_ <= 0.f) {
            gunShakeT_ += 0.05f;
            static bool out = false;
            out = !out;
            float v = blinkRand(0.f, 0.015f);
            table_->setPosition(nGun_, out ? gunPos_ + Vec3{v, v, v} : gunPos_);
        }
    }
    // the shotgun's PickupIndicator: "shotgun parent new" slides along its local x from 0 to 0.4 in 0.05 s while
    // pointed at on the player's turn, back when the cursor leaves; snapped back the moment the turn's choice is made
    if (nGun_ >= 0 && !gunShaking_) {
        bool on = prompt_ == Prompt::Turn && cursor_ == kGridSlots;
        float h = prompt_ == Prompt::Turn ? clampf(gunHover_ + (on ? dt : -dt) / 0.05f, 0.f, 1.f) : 0.f;
        if (h != gunHover_) {
            gunHover_ = h;
            Vec3 p = table_->node(nGun_).pos;
            p.x = 0.4f * h;
            table_->setPosition(nGun_, p);
        }
    }
    // items rise while pointed at: the player's on their turn, the dealer's while stealing
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < kGridSlots; i++) {
            bool on = (s == 0 && prompt_ == Prompt::Turn && cursor_ == i) || (s == 1 && prompt_ == Prompt::Steal && cursor_ == i);
            Item it = rules_.inventory((Side)s).slots[i].item;
            float dur = it != Item::None ? std::max(0.01f, layout_.items[s][(int)it].hoverDur) : 0.1f;
            hover_[s][i] = clampf(hover_[s][i] + (on ? dt : -dt) / dur, 0.f, 1.f);
        }
}

// ShotgunShooting.PlayShootingSound (live): "muzzle flash fire" (the orange light 199 -> 0 in 0.1 s, the
// environment's contrast 2.65 -> 0.8 cubic over 0.3 s), the cone's "fire" (alpha 1 -> 0 in 0.04 s) and
// SmokeController's 82-puff barrel smoke. Each starts at full on the first frame drawn after the shot, whatever dt.
int Flow::musicSound() const {
    if (!musicOn_) return -1;
    const MusicTrack& t = layout_.music[std::min(2, std::max(0, rules_.batch()))];
    return revivalMusic_ && t.secondLoop >= 0 ? t.secondLoop : t.sound;
}

// FilterController: the music sits behind a low-pass (156 Hz, 436 in the last batch); the revival pans it
// open from 20 kHz back down.
float Flow::musicLowPass() const {
    float base = layout_.music[std::min(2, std::max(0, rules_.batch()))].lowPass;
    float v = base + (20000.f - base) * revival_ * revival_;
    if (filterT_ >= 0.f) {   // a door kick: the music opens up to 20 kHz, the backroom closes it again
        float c = godotEase(clampf(filterT_ / 5.f, 0.f, 1.f), 0.4f);
        float f = filterFrom_ + (filterTo_ - filterFrom_) * c;
        v = std::max(v, f);
    }
    return v;
}

// GPUParticles3D, approximated: while a node emits (and is shown), amount particles per lifetime leave its origin
// along its +X-ish direction (spread degrees), at a random initial speed, pulled by gravity (world space), sized by
// the scale range; an explosive emitter (explosiveness 1) puts out its whole amount at once when switched on.
// Speeds and sizes follow the node's scale, as the muzzle smoke's do.
void Flow::updateEmitters(float dt) {
    for (Emitter& e : emitters_) {
        const Node& n = table_->node(e.node);
        bool on = n.emitting && n.visibleInTree;
        int count = 0;
        if (on && n.pExpl >= 0.99f) {
            if (!e.was) count = (int)n.pAmount;
        } else if (on) {
            e.acc += dt * n.pAmount / std::max(0.05f, n.pLife);
            count = (int)e.acc;
            e.acc -= count;
        } else {
            e.acc = 0.f;
        }
        e.was = on;
        if (count <= 0) continue;
        const Mat34& w = n.world;
        Vec3 o = w.origin();
        float sc = length(w.basis({0, 1, 0}));
        Vec3 dir = normalize(w.basis(n.pDir));
        float spread = std::tan(deg2rad(std::min(n.pSpread, 80.f)));
        for (int i = 0; i < count && smoke_.size() < 400; i++) {
            SmokeP p;
            Vec3 j{blinkRand(-spread, spread), blinkRand(-spread, spread), blinkRand(-spread, spread)};
            p.muzzle = false;
            p.p = o;
            p.v = normalize(dir + j) * (blinkRand(n.pVmin, n.pVmax) * sc);
            p.g = n.pGrav;   // world space, not scaled with the node
            p.life = n.pLife;
            p.s0 = blinkRand(n.pSmin, n.pSmax) * sc;
            p.a0 = 0.15f;   // mat_smoke is white at alpha 0.055; that vanishes on the 3DS panel, so 0.15 (docs/decisions.md)
            p.c0 = n.pCurve0; p.c1 = n.pCurve1;
            p.light = e.light;
            smoke_.push_back(p);
        }
    }
}

void Flow::fireLive() {
    muzzleT_ = 0.f;
    muzzleFresh_ = true;
    shake_ = 0.3f;
    if (nMuzzleModel_ >= 0) {
        table_->node(nMuzzleModel_).transparency = 0.f;
        table_->setVisible(nMuzzleModel_, true);
    }
    if (nMuzzleLight_ >= 0) table_->node(nMuzzleLight_).lightEnergy = 199.24f;
    burstSmoke(nSmoke_, 0);
}

// SmokeController.SpawnSmoke: GPUParticles3D.restart() on a one-shot, fully explosive emitter: its last burst is
// gone and all of its particles leave at once from the node, along its +X within 45 degrees, at the process
// material's speed (scaled with the node, 0.408), under its gravity (world space, no damping or turbulence),
// for its whole lifetime (10 s). They grow by the scale curve (0.032 -> 1 over the first 32.6 %, then flat) and
// keep one alpha to the end.
void Flow::burstSmoke(int node, int burst) {
    if (node < 0) return;
    smoke_.erase(std::remove_if(smoke_.begin(), smoke_.end(), [burst](const SmokeP& p) { return p.burst == burst; }), smoke_.end());
    const Node& n = table_->node(node);
    const Mat34& w = n.world;
    Vec3 o = w.origin();
    float sc = length(w.basis({0, 1, 0}));
    Vec3 dir = normalize(w.basis(n.pDir));
    float spread = std::tan(deg2rad(std::min(n.pSpread, 80.f)));
    for (int i = 0; i < (int)n.pAmount; i++) {
        Vec3 j{blinkRand(-spread, spread), blinkRand(-spread, spread), blinkRand(-spread, spread)};
        SmokeP p;
        p.burst = burst;
        p.p = o;
        p.v = normalize(dir + j) * (blinkRand(n.pVmin, n.pVmax) * sc);
        p.g = n.pGrav;
        p.life = n.pLife;
        p.s0 = blinkRand(n.pSmin, n.pSmax) * sc;
        p.a0 = 0.15f;   // mat_smoke's 0.055 doesn't show on the 3DS panel: as the other emitters (docs/decisions.md)
        smoke_.push_back(p);
    }
}

// DeathManager.Kill (player, not dead): black, defib sound at 0.4 s, at 1.25 s the heartbeat, the revival
// brightness, the paddles in view and a camera shake; 0.6 s later they are taken away.
void Flow::queueRevive() {
    seq_.wait(0.48f);
    seq_.call([this] { sfx("speaker parent/defib device_player"); });
    seq_.wait(0.85f);
    seq_.call([this] {
        sfx("speaker parent/heartbeat effect");
        blackout_ = false;
        revival_ = 1.f;
        revivalT_ = 0.f;   // anim_pp "revival brightness"
        snapIn_ = true;    // the view blocker is simply hidden: no fade from black
        shake_ = 0.3f;
        if (nDefib_ >= 0) table_->setVisible(nDefib_, true);
        play(pDefib_, "RESET");
    });
    seq_.wait(0.6f);
    seq_.call([this] { play(pDefib_, "remove defib device"); });
    seq_.wait(0.4f);
    // UpdateDisplayRoutine: the camera to the counter, the loss shown 0.8 s later with its noise, and 0.7 s on,
    // at one charge left, "CAREFUL, NOW ..." for 3 s (once a batch); the caller takes the camera back
    seq_.call([this] {
        if (nDefib_ >= 0) table_->setVisible(nDefib_, false);
        camGo("health counter");
    });
    seq_.wait(0.8f);
    seq_.call([this] {
        refreshHealth();
        sfx("tabletop parent/main tabletop/health counter/speaker_health counter noise");
    });
    seq_.wait(0.7f);
    if (rules_.health(Side::Player) == 1 && !carefulSaid_) {
        carefulSaid_ = true;
        seq_.call([this] { say(text_("CAREFUL")); });
        seq_.wait(3.f);
        seq_.call([this] { hush(); });
    }
}

void Flow::updateEffects(float dt) {
    // BloodSplatter: 0.17 s after the shot the sound (pitch 0.3..0.5) and the first layer, then a new layer
    // every 0.08 s; the plane fades out over 2 s ("fade out": transparency 0 -> 1)
    if (splatT_ >= 0.f) {
        float before = splatT_;
        splatT_ += dt;
        if (before < 0.17f && splatT_ >= 0.17f)
            sfx("Camera/blood splatter plane/speaker_blood splatter", 0.3f + (rand() % 200) / 1000.f);
        float t = splatT_ - 0.17f;
        splatFrame_ = t < 0.f ? -1 : std::min(3, (int)(t / 0.08f));
        // the original fades in linear light before the sRGB output: a linear 50% still reads ~73%, so the
        // blood lingers most of the 2 s; blending here is in sRGB, hence the 1/2.2 power
        splatAlpha_ = t < 0.f ? 0.f : std::pow(clampf(1.f - t / 2.f, 0.f, 1.f), 1.f / 2.2f);
        if (t >= 2.f) { splatT_ = -1.f; splatFrame_ = -1; splatAlpha_ = 0.f; }
    }
    if (muzzleT_ >= 0.f) {
        // the shot's own frame is drawn at full; time runs from the next one
        if (muzzleFresh_) muzzleFresh_ = false;
        else muzzleT_ += dt;
        float t = muzzleT_;
        if (nMuzzleLight_ >= 0) table_->node(nMuzzleLight_).lightEnergy = 199.24f * std::max(0.f, 1.f - t / 0.1f);
        if (nMuzzleModel_ >= 0) {
            if (t >= 0.04f) table_->setVisible(nMuzzleModel_, false);
            else table_->node(nMuzzleModel_).transparency = t / 0.04f;
        }
        if (t >= 0.3f) muzzleT_ = -1.f;
    }
    if (filterT_ >= 0.f && (filterT_ += dt) > 5.f && filterTo_ <= filterFrom_) filterT_ = -1.f;   // closed again: done
    if (introEndT_ >= 0.f && (introEndT_ -= dt) < 0.f && introCam_) releaseIntroCam();
    if (bpmOn_ && (bpmT_ -= dt) <= 0.f) {
        play(pClubHit_, "hit");
        bpmT_ = std::max(0.f, bpmT_ + layout_.music[std::min(2, std::max(0, rules_.batch()))].bpmIncrement);
    }
    if (adrT_ >= 0.f && (adrT_ += dt) > 8.f) adrT_ = -1.f;
    if (adrBackT_ >= 0.f && (adrBackT_ -= dt) < 0.f) {   // FilterController.BeginPan(current cutoff, default)
        adrBackT_ = -1.f;
        panFilter(musicLowPass(), layout_.music[std::min(2, std::max(0, rules_.batch()))].lowPass);
    }
    if (lobbyKickT_ >= 0.f && (lobbyKickT_ -= dt) < 0.f) {
        lobbyKickT_ = -1.f;
        panFilter(layout_.music[0].lowPass, 20000.f);
        sfxStop("speaker parent/ambience_restroom");
    }
    revival_ = std::max(0.f, revival_ - dt / 1.5f);
    if (revivalT_ >= 0.f && (revivalT_ += dt) > 4.f) revivalT_ = -1.f;
    if (ppT_ >= 0.f) { ppT_ += dt; if (ppT_ > 2.f && ppTo_ >= 1.f) ppT_ = -1.f; }
    updateEmitters(dt);
    for (int s = 0; s < 2; s++) {
        if (ejectFadeT_[s] < 0.f) continue;
        ejectFadeT_[s] += dt;
        float k = std::min(1.f, ejectFadeT_[s] / 1.f);   // "fade out shell": alpha 1 -> 0 in 1 s
        setEjectAlpha(s, k);
        if (k >= 1.f) {
            ejectFadeT_[s] = -2.f;   // faded (until the next shell)
            if (nEjectMesh_[s] >= 0) table_->setVisible(nEjectMesh_[s], false);
            setEjectAlpha(s, 0.f);
        }
    }
    if (cigT_ >= 0.f) {
        float t0 = cigT_;
        cigT_ += dt;
        if (t0 < 0.8f && cigT_ >= 0.8f) {
            int s = cigDealer_ ? 1 : 0;
            bool changing = shownHp_[s] != rules_.health((Side)s);
            refreshHealth();
            const char* hc = "tabletop parent/main tabletop/health counter/";
            if (cigMed_ == 2) { if (changing) sfx((std::string(hc) + "speaker_health counter noise").c_str()); }
            else if (changing) sfx((std::string(hc) + "speaker_health counter beep").c_str());
            cigMed_ = 0;
        }
        if (t0 < 1.5f && cigT_ >= 1.5f) {
            cigT_ = -1.f;
            if (cigDealer_) { camGo("enemy"); play(pDealerHands_, "RESET"); }
            else { camGo("home"); play(pPlayerItems_, "player revert cigarette"); }
        }
    }
    // smoke: drag stands in for the original's turbulence keeping the puff near the barrel
    puffs_.clear();
    for (size_t i = 0; i < smoke_.size();) {
        SmokeP& p = smoke_[i];
        p.age += dt;
        if (p.age >= p.life) { p = smoke_.back(); smoke_.pop_back(); continue; }
        p.v = p.v + p.g * dt;   // the process material's gravity, no damping
        p.p = p.p + p.v * dt;
        float t = p.age / p.life;
        // the scale curve: the gun's smoke (0.032 -> 1 by 32.6 % of its life, then flat); the others' two ends
        float grow = p.burst >= 0 ? (t < 0.326f ? 0.032f + (1.f - 0.032f) * (t / 0.326f) : 1.f) : p.c0 + (p.c1 - p.c0) * t;
        gfx::Puff pf{p.p, p.s0 * grow, p.a0};
        if (p.light >= 0) {
            // lit by its light: Godot's omni falloff (1 - d/range), energy scaled to the panel
            const Node& L = table_->node(p.light);
            float d = length(p.p - L.world.origin());
            float k = L.visibleInTree && L.lightRange > 0.f ? std::max(0.f, 1.f - d / L.lightRange) : 0.f;
            float e = std::min(1.5f, L.lightEnergy * k * 0.12f);
            if (e > 0.f) {
                pf.col = Vec3{0.42f, 0.4f, 0.38f} + Vec3{L.lightColor.x, L.lightColor.y, L.lightColor.z} * e;
                float mx = std::max(pf.col.x, std::max(pf.col.y, pf.col.z));
                if (mx > 1.f) pf.col = pf.col * (1.f / mx);   // past white: keep the hue (orange, not yellow)
                pf.alpha = std::min(1.f, pf.alpha * (1.f + 3.f * e));   // the lit quads read as fire, not a haze
            }
        }
        puffs_.push_back(pf);
        i++;
    }
    // decision text: DEALER / YOU fade in over 1 s with the gun in hand; the pointed one brightens (0.1 s)
    bool show = prompt_ == Prompt::ShootChoice;
    textFade_ = clampf(textFade_ + (show ? dt : -dt), 0.f, 1.f);
    int nodes[2] = {nTextYou_, nTextDealer_};
    for (int k = 0; k < 2; k++) {
        float want = show && shootCursor_ == k ? 1.f : 0.4f;
        float step = 0.6f * dt / 0.1f;
        textTint_[k] = textTint_[k] < want ? std::min(want, textTint_[k] + step) : std::max(want, textTint_[k] - step);
        if (nodes[k] >= 0) {
            table_->node(nodes[k]).transparency = 1.f;   // shown on the bottom screen instead
            table_->node(nodes[k]).tint = textTint_[k];
        }
    }
}

void Flow::movePose(Vec3& p, Vec3& r) const {
    float c = godotEase(clampf(move_.t / move_.dur, 0.f, 1.f), 0.4f);
    p = lerp(move_.p0, move_.p1, c);
    r = lerp(move_.r0, move_.r1, c);
}

void Flow::take() {
    for (const Event& e : rules_.takeEvents()) {
        // what the player knows about the remaining shells ([0] = chamber)
        switch (e.type) {
        case Ev::WireCut:
            wireReq_[(int)e.side] = true;
            if (!trueDeathSetup_) {   // HealthCounter: the true-death music once the cutter is armed
                trueDeathSetup_ = true;
                sfx("speaker parent/seaker_main music_true death");
            }
            break;
        case Ev::ShellsLoaded:
            known_.assign(e.a + e.b, Known::Unknown);
            announced_ = false;
            loadLives_ = e.a;
            loadBlanks_ = e.b;
            break;
        case Ev::ShellRevealed:
        case Ev::PhoneMessage:
            if (e.side == Side::Player && e.a >= 0 && e.a < (int)known_.size())
                known_[e.a] = e.shell == Shell::Live ? Known::Live : Known::Blank;
            break;
        case Ev::ShellInverted:
            // seen being used: a known chamber shell flips
            if (!known_.empty() && known_[0] != Known::Unknown)
                known_[0] = known_[0] == Known::Live ? Known::Blank : Known::Live;
            break;
        case Ev::ShellEjected:
        case Ev::Shot:
            if (!known_.empty()) known_.erase(known_.begin());
            break;
        default: break;
        }
        // the ending's stats (PlayerData): live shots you fire, every shell racked out (shots and beer, either
        // side), cigarettes you smoke, 330 ml a beer you drink
        // ShotgunShooting.CheckIfFinalShot (live shots, last batch, not double or nothing): the music stops once
        // when the shooter's own health, less this shot's damage, is 2 or under
        if (e.type == Ev::Shot && e.shell == Shell::Live && !finalShotFired_ && rules_.batch() == 2 && !rules_.endless()) {
            Side shooter = e.side;
            bool hitSelf = e.a == 0;
            int pre = rules_.health(shooter) + (hitSelf ? e.b : 0);   // the health before this shot landed
            int dmg = std::max(1, e.b);
            if (pre - dmg <= 2) { endTrack(); finalShotFired_ = true; }
        }
        if (e.type == Ev::Shot) {
            stats_.ejected++;
            if (e.side == Side::Player && e.shell == Shell::Live) stats_.shots++;
        }
        if (e.type == Ev::ShellEjected) stats_.ejected++;
        if (e.type == Ev::ItemUsed && e.side == Side::Player) {
            if (e.item == Item::Cigarettes) stats_.cigs++;
            if (e.item == Item::Beer) stats_.beerMl += 330;
        }
        if (e.type == Ev::BarrelRegrown) regrowPending_ = true;
        if (e.type == Ev::Sawed) sawnShown_ = true;
        pending_.push_back(e);
    }
}

// The sawn-off segment grows back after the shot, seen from the "grow barrel" socket. RoundManager.EndTurn /
// EndMainBatch: 0.6 s first, 2 s more after a live shot at yourself (waitingForHealthCheck2, which only a regrow
// clears), then SegmentManager.GrowBarrel.
void Flow::queueRegrow() {
    if (!regrowPending_) return;
    regrowPending_ = false;
    if (!sawnShown_) return;
    sawnShown_ = false;
    seq_.wait(0.6f + (regrowWait2_ ? 2.f : 0.f));
    regrowWait2_ = false;
    seq_.call([this] {
        std::string back = cam_.target();
        camGo("grow barrel");
        seq_.wait(0.6f);
        seq_.call([this] { segmentTarget_ = 1.f; sfx("speaker parent/grow barrel"); });   // ShowSegment + speaker.play()
        seq_.wait(1.8f);
        seq_.call([this, back] { camGo(back.c_str()); });
        seq_.wait(0.6f);
    });
}

void Flow::setSegmentAlpha(float a) {
    segmentAlpha_ = a;
    if (segmentMat_ >= 0) table_->materials()[segmentMat_].albedo.w = a;
    if (nSegment_ >= 0) table_->setVisible(nSegment_, a > 0.01f);
}

void Flow::refreshHealth() {
    for (int s = 0; s < 2; s++) {
        shownHp_[s] = rules_.health((Side)s);
        for (int i = 0; i < 7; i++)
            if (nHealth_[s][i] >= 0) table_->setVisible(nHealth_[s][i], i <= shownHp_[s]);   // [0] = blank symbol
        play(pFlicker_[s], shownHp_[s] == 1 ? "flicker digit" : "RESET");
    }
}

Mat34 Flow::itemParentWorld() const {
    return nItemParent_ >= 0 ? table_->node(nItemParent_).world : Mat34::identity();
}

Mat34 Flow::gridWorld(int side, int slot, Item it) const {
    int g = nGrid_[side][slot];
    if (g < 0) return Mat34::identity();
    const ItemPlace& ip = layout_.items[side][(int)it];
    Vec3 pos = table_->node(g).pos + ip.offsetPos;
    Vec3 rot = table_->rotationDeg(g) + ip.offsetRot;
    return itemParentWorld() * trs(pos, rot);
}

// Rebuild the prop list from the rules' inventories (+ the item in hand while placing).
void Flow::syncItemProps() {
    props_.erase(std::remove_if(props_.begin(), props_.end(), [this](const gfx::Prop& p) {
        return p.scene != shellScene_[0] && p.scene != shellScene_[1] && p.scene != statueScene_;
    }), props_.end());
    for (int s = 0; s < 2; s++) {
        const Inventory& inv = freezeItems_ ? frozenInv_[s] : grabFreeze_ ? grabInv_[s] : rules_.inventory((Side)s);
        for (int i = 0; i < kGridSlots; i++) {
            Item it = inv.slots[i].item;
            if (it == Item::None || !itemScene_[(int)it]) continue;
            if (s == 0 && move_.on && move_.slot == i) continue;   // still travelling to its slot
            Mat34 w = gridWorld(s, i, it);
            if (clearRide_ && freezeItems_) {
                // the compartment under it (SetupItemClear: by the sign of its x and z under the intake parent)
                int g = nGrid_[s][i];
                Vec3 lp = g >= 0 ? table_->node(g).pos + layout_.items[s][(int)it].offsetPos : Vec3{};
                int c = lp.x < 0.f ? (lp.z > 0.f ? 0 : 1) : (lp.z > 0.f ? 2 : 3);
                if (nComp_[c] >= 0) w = table_->node(nComp_[c]).world * inverse(compStart_[c]) * w;
            }
            props_.push_back({itemScene_[(int)it], w * liftFix(s, it, hover_[s][i]), true});
        }
    }
    if (lift_.on && itemScene_[(int)lift_.it]) {
        float c = clampf(lift_.t / 0.5f, 0.f, 1.f);   // LerpMovement: linear, no ease
        Vec3 p = lerp(lift_.p0, lift_.p1, c), r = lerp(lift_.r0, lift_.r1, c);
        props_.push_back({itemScene_[(int)lift_.it], itemParentWorld() * trs(p, r) * liftFix(lift_.side, lift_.it, 1.f), true});
    }
    Item moving = move_.on ? move_.it : held_;
    if (moving != Item::None && itemScene_[(int)moving]) {
        const ItemPlace& ip = layout_.items[0][(int)moving];
        Vec3 p = inHand(ip), r = ip.inHandRot;
        if (move_.on) movePose(p, r);
        props_.push_back({itemScene_[(int)moving], itemParentWorld() * trs(p, r) * itemFix_[(int)moving], true});
    }
}

// Shells standing in the compartment: lives first, then blanks (as the original lays them out). They
// are children of the compartment, which flips over to drop them, so their transforms follow it.
void Flow::setShellProps(int count, const std::vector<Shell>* seq) {
    shellOrder_.clear();
    if (seq) {
        for (Shell s : *seq) if (s == Shell::Live) shellOrder_.push_back(s);
        for (Shell s : *seq) if (s == Shell::Blank) shellOrder_.push_back(s);
        if ((int)shellOrder_.size() > count) shellOrder_.resize(count);
    }
    placeShellProps();
}

// StatueManager.CheckStatus
void Flow::syncStatue() {
    if (!statueScene_) return;
    const bool want = name_ == "vellon";
    auto it = std::find_if(props_.begin(), props_.end(), [this](const gfx::Prop& p) { return p.scene == statueScene_; });
    if (want == (it != props_.end())) return;
    if (want) props_.push_back({statueScene_, Mat34::identity(), true, false, false});
    else props_.erase(it);
    if (nStatueCup_ >= 0) table_->setVisible(nStatueCup_, !want);
}

void Flow::placeShellProps() {
    props_.erase(std::remove_if(props_.begin(), props_.end(), [this](const gfx::Prop& p) {
        return p.scene == shellScene_[0] || p.scene == shellScene_[1];
    }), props_.end());
    if (nShellParent_ < 0) return;
    Mat34 parent = table_->node(nShellParent_).world;
    for (int i = 0; i < (int)shellOrder_.size() && i < (int)layout_.shellSlots.size(); i++)
        props_.push_back({shellScene_[(int)shellOrder_[i]], parent * trs(layout_.shellSlots[i], {-90, -90, 180}) * shellFix_, true, false, false});
}

void Flow::fadeEject(int side) {
    // FadeOutShell: only a shell lying on the table (once, hasFaded)
    if (nEjectMesh_[side] < 0 || !table_->node(nEjectMesh_[side]).visible) return;
    play(pEjectFade_[side], "fade out shell");
    if (ejectFadeT_[side] < 0.f) ejectFadeT_[side] = 0.f;   // FadeOutShell: once (hasFaded)
}

// the shell and its children (the brass base, the hull) drawn with the transparency (1 = gone)
void Flow::setEjectAlpha(int side, float tr) {
    int root = nEjectMesh_[side];
    if (root < 0) return;
    std::vector<int> stack{root};
    while (!stack.empty()) {
        int i = stack.back();
        stack.pop_back();
        table_->node(i).transparency = tr;
        for (int c : table_->node(i).children) stack.push_back(c);
    }
}

void Flow::tintEject(int side, Shell s) {
    if (nEjectMesh_[side] < 0) return;
    ejectFadeT_[side] = -1.f;   // a new shell comes out solid
    setEjectAlpha(side, 0.f);
    tintSurface(*table_, nEjectMesh_[side], 1, layout_.shellColor[(int)s]);
    table_->setVisible(nEjectMesh_[side], true);
}

// Method keys on the original animations: the moments things happen.
void Flow::onMethod(const MethodCall& c) {
    std::string m = c.method;
    std::string path = table_->pathOf(c.node);
    if (m == "KickDoorLobby") { lobbyKickT_ = 0.25f; return; }   // 0.25 s on: the music opens, the restroom falls quiet
    if (m == "PanFilter") { panFilter(20000.f, layout_.music[0].lowPass); return; }
    if (m == "BeginGame") { beginFromIntro(); return; }
    int side = path.find("enemy side") != std::string::npos ? 1 : 0;
    if (m == "EjectShell") {
        tintEject(side, lastShot_);
        if (lastShot_ == Shell::Live) burstSmoke(nSmokeChamber_, 1);   // ShellEjectManager.EjectShell
        play(pEject_[side], side ? "eject shell" : "ejecting shell_player1");
    } else if (m == "BeerEjection_player" || m == "BeerEjection_dealer") {
        int s = m == "BeerEjection_dealer" ? 1 : 0;
        tintEject(s, lastEjectBeer_);
        play(pEject_[s], s ? "eject shell beer" : "ejecting shell_player1");
    } else if (m == "UseMedicine_Dealer") {
        // the counter follows MedicineManager.UseMedicine_Dealer's own timing (dealerAct)
    } else if (m == "UpdateDisplayRoutineCigarette_Player" || m == "UpdateDisplayRoutineCigarette_Enemy") {
        cigDealer_ = m == "UpdateDisplayRoutineCigarette_Enemy";
        cigT_ = 0.f;
        camGo("health counter");
    } else if (m == "SetupShell") {
        if (nExamine_ >= 0 && !rules_.shells().empty()) {
            // ShellExamine.SetupShell: surface 1 takes mat_shell live / mat_shell blank, plain lit colours. The
            // glowing red "mat_shell emissive" it starts with must not show through (a blank read as pink).
            tintSurface(*table_, nExamine_, 1, layout_.shellColor[(int)rules_.shells()[0]]);
            {
                const Node& en = table_->node(nExamine_);
                const Mesh& mm = table_->meshes()[en.mesh];
                if (mm.surfaceCount > 1) {
                    int mi = table_->surfaces()[mm.firstSurface + 1].material;
                    if (en.surfOverride.size() > 1 && en.surfOverride[1] >= 0) mi = en.surfOverride[1];
                    if (mi >= 0) {
                        Material& mt = table_->materials()[mi];
                        mt.flags &= ~(uint32_t)fmt::MF_EMISSION;
                        mt.emission = {0, 0, 0};
                        mt.emissionEnergy = 0.f;
                    }
                }
            }
            table_->setVisible(nExamine_, true);
        }
    } else if (m == "RevertShell") {
        if (nExamine_ >= 0) table_->setVisible(nExamine_, false);
    } else if (m == "SendDialogue") {
        for (const Event& e : pending_)
            if (e.type == Ev::PhoneMessage) {
                if (e.a < 0) say(text_("UNFORTUNATE"));
                else {
                    static const char* ord[] = {"", "SEQUENCE2", "SEQUENCE3", "SEQUENCE4", "SEQUENCE5", "SEQUENCE6", "SEQUENCE7"};
                    say(text_(ord[std::min(e.a, 6)]) + "\n... " + text_.with(e.shell == Shell::Live ? "LIVEROUND" : "BLANKROUND", ""));
                }
            }
    } else if (m == "ShowDealerInspectionText") {
        say(text_("INTERESTING"));
    } else if (m == "HideText") {
        hush();
    } else if (m == "ClearAllItems") {
        clearRide_ = freezeItems_ = false;
        syncItemProps();
    } else if (m == "HideSegment") {
        segmentTarget_ = 0.f;
        setSegmentAlpha(0.f);
    } else if (m == "AttachHandCuffs") {
        if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, true);
        play(pCuffBar_, "RESET");
    } else if (m == "CheckPlayerHandCuffs_Animation") {
        // the dealer cuffing the player: seen from the cuffs (it played on the bar with the camera on the dealer)
        cuffPrev_ = cam_.target();
        camGo("check handcuffs");
        cuffCheckT_ = 0.f;
    } else if (m == "Animator_GiveHandcuffs") {
        sfx("speaker parent/player give handcuffs");
    } else if (m == "Speaker_DealerArrive" || m == "Speaker_DealerArrive_Cuffed") {
        // DealerIntelligence: the dealer's hands land on the table (cuffed: their own sound), at 0.9..1 pitch
        scriptSfx("dealer intelligence.speaker_dealerarrive",
                  m == "Speaker_DealerArrive" ? "dealer intelligence.sound_dealerarrive" : "dealer intelligence.sound_dealerarriveCuffed",
                  0, 0.9f + 0.1f * (rand() % 1000) / 1000.f);
    } else if (m == "PlaySound_ShowBriefcase" || m == "PlaySound_HideBriefcase") {
        // CompartmentManager: the briefcase's compartment rising / sinking, the item compartments' clear / show / hide
        scriptSfx("compartment manager.speaker_briefcase", "compartment manager.soundArray_briefcase", m == "PlaySound_ShowBriefcase" ? 0 : 1);
    } else if (m == "PlaySound_ClearItems" || m == "PlaySound_ShowItems" || m == "PlaySound_HideItems") {
        scriptSfx("compartment manager.speaker_main", "compartment manager.soundArray_main",
                  m == "PlaySound_ClearItems" ? 0 : m == "PlaySound_ShowItems" ? 1 : 2);
    } else if (m == "Speaker_HandCrack") {
        if (!layout_.cracks.empty()) sfx("speaker parent/dealer hands crack", 1.f, layout_.cracks[rand() % layout_.cracks.size()]);
    } else if (m == "PlaySound_BreakHandcuffs") {
        sfx("speaker parent/player break cuffs");
    } else if (m == "PlayShellDropSound") {
        if (!layout_.shellDrop.empty()) sfx("speaker parent/shell dropping", 1.f, layout_.shellDrop[rand() % layout_.shellDrop.size()]);
    } else if (m == "BeginLerpCutSegment") {
        camGo("dealer cut shotgun");
    } else if (m == "BeginLerpEnemy") {
        camGo("enemy");
    } else if (m == "AdrenalineHit") {
        // anim_pp "adrenaline brightness" and the music opening up for 6 s
        adrT_ = 0.f;
        panFilter(layout_.music[std::min(2, std::max(0, rules_.batch()))].lowPass, 20000.f);
        adrBackT_ = 6.f;
    }
}

// ----------------------------------------------------------------------------------------- begin
void Flow::newRun() {
    signed_ = false;
    name_.clear();
    skipIntro_ = false;
    readSwapIntro_ = readDistIntro_ = false;
    gridHintShown_ = false;
    trueDeathSetup_ = false;
    for (char& c : letters_) c = 0;
    marker_ = 0;
    punched_ = 0;
    for (int i = 0; i < 6; i++) if (nLed_[i] >= 0) table_->setVisible(nLed_[i], true);   // signing hid them
}

void Flow::begin(Mode mode, uint32_t seed) {
    musicOn_ = true;
    cutterDialogueRead_ = false;   // playerData.cutterDialogueRead: once a run
    skipShellDesc_ = false;
    // a new game: no ending, fresh stats, the room's own grade
    if (env0_[0] < 0.f) { env0_[0] = table_->envBrightness; env0_[1] = table_->envContrast; env0_[2] = table_->envSaturation; }
    table_->envBrightness = env0_[0]; table_->envContrast = env0_[1]; table_->envSaturation = env0_[2];
    if (ending_) {
        setNodeVisible("player vehicle backdrop parent", false);
        setNodeVisible("player vehicle parent", false);
        setNodeVisible("briefcase machine parent", false);
        setNodeVisible("briefcase machine eyes", false);
        // and its loops: the car's camera loop kept keying the Camera node, so the bathroom intro after it was
        // seen from the empty street (a blank screen behind the pills choice)
        for (const char* pl : {"player vehicle parent/animator_camera in car", "player vehicle parent/animator_street lights",
                               "player vehicle backdrop parent/animator_vehicle backdrop",
                               "standalone managers/ending manager/animator_camera briefcase pan"})
            table_->stop(table_->player(pl));
    }
    ending_ = endDone_ = endWaitKey_ = carScene_ = false;
    finalShotFired_ = false;
    musicVol_ = 1.f; musicFadeT_ = musicResumeT_ = -1.f;
    endBlack_ = -1.f;
    stats_ = Stats{};
    spookCount_ = 0;      // ItemManager's spook_counter / spook_fired: one game
    spookFired_ = false;
    clearRunState();
    play(pGod_, "RESET");
    boxOut_ = false;
    revivalMusic_ = welcomeBack_ = false;
    greetPending_ = true;
    lowVoice_ = false;
    setDealerCrushed(false);
    ppT_ = -1.f;
    if (nSmoker_ >= 0) table_->setVisible(nSmoker_, false);
    seq_.clear();
    rules_.newGame(mode, seed);
    take();
    held_ = Item::None;
    prompt_ = Prompt::None;
    hush();
    if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
    if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
    if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false);
    if (nExamine_ >= 0) table_->setVisible(nExamine_, false);
    for (int s = 0; s < 2; s++) if (nEjectMesh_[s] >= 0) table_->setVisible(nEjectMesh_[s], false);
    play(pDealerHands_, "hide hands");
    play(pDealer_, "hide dealer");
    segmentTarget_ = 1.f;
    setSegmentAlpha(1.f);
    regrowPending_ = sawnShown_ = false;
    setCounterOn(false);
    resetTable();
    setShellProps(0, nullptr);
    syncItemProps();
    if (!signed_) setupWaiver();   // both modes start with the bathroom and the release form
    else if (nWaiver_ >= 0) table_->setVisible(nWaiver_, false);
    introCam_ = false;
    filterT_ = lobbyKickT_ = -1.f;
    if (!skipIntro_ && pIntro_ >= 0 && nCamera_ >= 0) {
        startIntro();
        return;
    }
    hideClub();
    batchIntro();
}

// ------------------------------------------------------------------------------- the intro
// IntroManager.MainBathroomStart: the idle bathroom camera; the view clears after 0.5 s with the music (behind its
// low-pass) and the restroom ambience; 3 s later the bathroom door can be opened.
void Flow::startIntro() {
    // the bathroom, lobby and club: hidden once a game reaches the table, and the scene is not reloaded when a run
    // goes back to the menu (the original reloads main.tscn), so a second intro walked through them dark, the doors
    // still open from the last walk: both back as the scene loads them, as revivalBathroom does
    for (const NodeRest& r : introRest_) {
        Node& nd = table_->node(r.node);
        nd.pos = r.pos; nd.rot = r.rot; nd.scl = r.scl; nd.quat = r.quat; nd.useQuat = r.useQuat; nd.visible = r.visible;
        table_->touch(r.node);
    }
    showClub();
    introCam_ = true;
    introStage_ = 0;
    blackout_ = true;
    musicOn_ = false;   // MainTrackLoad starts the track with the ambience, as the view clears
    play(pIntro_, "camera idle bathroom");
    seq_.wait(1.f);   // IntroManager._ready's 0.5 s, then MainBathroomStart's 0.5 s
    seq_.call([this] {
        blackout_ = false;
        musicOn_ = true;
        sfx("speaker parent/ambience_restroom");
        bpmOn_ = true; bpmT_ = 0.f;   // MainTrackLoad: BpmLight.BeginMainLoop with the track's bpmIncrement
    });
    // the pill bottle on the sink, once double or nothing is unlocked (Unlocker's save file), on a fresh start
    {
        FILE* f = std::fopen("sdmc:/br3ds/pills.dat", "rb");
        pillsUnlocked_ = f != nullptr;
        if (f) std::fclose(f);
    }
    pillsOn_ = pillsUnlocked_ && rules_.mode() == Mode::Main;
    if (nPills_ >= 0) table_->setVisible(nPills_, pillsOn_);
    if (pillsOn_) play(pPillFlicker_, "flicker pill");
    setCrt(pillsOn_);   // IntroManager: CRT.SetCRT(true) with the pills
    doorCursor_ = 0;
    seq_.wait(3.f);
    seq_.call([this] { prompt_ = Prompt::Door; });
}

// IntroManager.Interaction_PillBottle: the camera to the pills ("camera check pills"), 0.6 s the choice's sound,
// 0.3 s the choice fades in (1 s), 0.7 s on YES / NO take a choice (NO first).
void Flow::takePills() {
    prompt_ = Prompt::None;
    play(pPillFlicker_, "RESET");
    play(pIntro_, "camera check pills");
    seq_.wait(0.6f);
    seq_.call([this] { sfx("speaker parent/pill choice audio"); });
    seq_.wait(0.3f);
    seq_.call([this] { pillUiTo_ = 1.f; });
    seq_.wait(0.7f);
    seq_.call([this] { pillCursor_ = 1; prompt_ = Prompt::PillChoice; });
}

// IntroManager.SelectedPill: the brightness fades out (2 s), the lights revert, the choice fades, its sound stops
// and the select sound plays; 2.05 s on YES takes the pills away and the run becomes double or nothing; back to the
// idle bathroom, the brightness fades in, and 0.6 s later the door can be opened.
void Flow::selectPill(bool yes) {
    prompt_ = Prompt::None;
    if (yes) play(pPillFlicker_, "RESET");
    ppFrom_ = 1.f; ppTo_ = 0.01f / 1.49f; ppT_ = 0.f;
    play(pLightRevert_, "revert");
    pillUiTo_ = 0.f;
    sfxStop("speaker parent/pill choice audio");
    sfx("speaker parent/pill select audio");
    seq_.wait(2.05f);
    seq_.call([this, yes] {
        if (yes) {
            if (nPills_ >= 0) table_->setVisible(nPills_, false);
            pillsOn_ = false;
            rules_.newGame(Mode::DoubleOrNothing, (uint32_t)osGetTime());
            setCrt(false);
        }
        play(pIntro_, "camera idle bathroom");
        ppFrom_ = 0.01f / 1.49f; ppTo_ = 1.f; ppT_ = 0.f;
    });
    seq_.wait(0.6f);
    seq_.call([this, yes] {
        doorCursor_ = 0;
        prompt_ = Prompt::Door;
        if (!yes) play(pPillFlicker_, "flicker pill");   // SelectedPill(false): the bottle flickers again
    });
}

// The pill choice on the top screen (Camera/dialogue UI/pills choice, fake receipt 71 px, white): CONSUME PILLS?,
// MAY IMPAIR YOUR ABILITY TO DRIVE, and YES / NO; the one under the cursor full white.
void Flow::itemTexts(std::vector<gfx::Text2D>& out, int touch) const {
    int slot = -1;
    Side side = Side::Player;
    if (gfx::settings().dealerView) return;   // DEALER VIEW: the bottom screen shows them (Monitor::draw)
    if (prompt_ == Prompt::Turn) slot = touch >= 0 ? touch : cursor_;
    else if (prompt_ == Prompt::Steal) { slot = cursor_; side = Side::Dealer; }
    else return;
    std::string name, desc;
    if (side == Side::Player && slot == kGridSlots) {
        name = "SHOTGUN";
        desc = text_("SHOTGUN DESC");
    } else if (slot >= 0 && slot < kGridSlots) {
        Item it = rules_.inventory(side).slots[slot].item;
        if (it == Item::None) return;
        name = text_(itemTextKey(it));
        desc = text_((std::string(itemTextKey(it)) + " DESC").c_str());
    } else {
        return;
    }
    // Camera/dialogue UI/item description (960 x 540): the name (23 px) centred in y 390..444 with its shadow 1 px
    // down-left, the description (16 px) from y 438, its shadow 2 px down-left; one Text2D a line, each centred
    auto add = [&](const std::string& str, float y, float px, float sh) {
        gfx::Text2D t;
        std::snprintf(t.s, sizeof t.s, "%s", str.c_str());
        t.x = 480.f;
        t.y = y;
        t.px = px;
        t.center = true;
        t.font = 0;
        t.shadow = true;
        t.shadowX = -sh;
        t.shadowY = sh;
        t.color = 0xFFFFFFFFu;
        out.push_back(t);
    };
    // drawn 1.5x the original's size, for the 3DS's small screen, the block raised to keep two lines on screen
    add(name, 372.f, 34.f, 1.5f);
    for (size_t at; (at = desc.find("\\n")) != std::string::npos;) desc.replace(at, 2, "\n");
    float y = 414.f;
    for (size_t a = 0; a <= desc.size();) {
        size_t b = desc.find('\n', a);
        if (b == std::string::npos) b = desc.size();
        if (b > a) add(desc.substr(a, b - a), y, 24.f, 2.f);
        y += 24.f * 1.2f;
        a = b + 1;
    }
}

void Flow::pillTexts(std::vector<gfx::Text2D>& out) const {
    if (pillUi_ <= 0.01f) return;
    auto add = [&](float x, float y, float w, const std::string& str, float px, float a) {
        gfx::Text2D t;
        t.px = px;
        std::snprintf(t.s, sizeof t.s, "%s", str.c_str());
        // centred in its rect (h_align 1): the renderer places by top-left, so offset by an estimate of the width
        float tw = (float)str.size() * px * 0.5f;
        t.x = x + (w - tw) * 0.5f;
        t.y = y;
        uint32_t al = (uint32_t)(255 * std::clamp(a, 0.f, 1.f));
        t.color = (al << 24) | 0x00FFFFFFu;
        t.font = 0;
        t.shadow = false;
        out.push_back(t);
    };
    float a = pillUi_;
    add(-151.f, 25.f, 1254.5f, text_("CONSUME"), 71.f, a);
    add(-76.3f, 112.f, 1116.8f, text_("IMPAIR"), 71.f * 0.39f, a);
    // YES / NO are on the bottom screen only
}

// Interaction_BathroomDoor: the walk out and the lobby door kicked open (its method keys do the rest); the
// backroom door can be kicked 5 s later. Interaction_BackroomDoor: the kick in; BeginGame comes from its keys.
void Flow::introDoor() {
    prompt_ = Prompt::None;
    stats_.doors++;   // IntroManager: the lobby door and the backroom door are kicked
    if (introStage_ == 0) {
        play(pIntro_, "camera exit bathroom");
        seq_.wait(5.f);
        seq_.call([this] {
            introStage_ = 1;
            prompt_ = Prompt::Door;
        });
    } else {
        play(pIntro_, "camera enter backroom");
    }
}

// IntroManager.BeginGame: the club is hidden and MainBatchSetup runs from where the camera stands (the first
// batch does not lerp to the dealer).
void Flow::retryAfterTrueDeath(uint32_t seed) {
    int b = rules_.batch();
    Mode m = rules_.mode();
    begin(m, seed);
    if (b > 0) {
        rules_.startBatch(b);
        take();
        syncItemProps();
    }
    // IntroManager: no pills when entering from a death; DialogueManager.dealerLowPitched for the greeting
    pillsOn_ = false;
    if (nPills_ >= 0) table_->setVisible(nPills_, false);
    lowVoice_ = true;
}

void Flow::beginFromIntro() {
    hideClub();
    introEndT_ = 5.5f - 3.61f;   // "camera enter backroom" runs on 1.89 s past its BeginGame key
    fromIntro_ = true;
    batchIntro();
}

// The player's item animations key the Camera node's rotation and fov (the saw and the pills its position too) on
// top of wherever the camera manager left it: start the node at the rig's pose, follow it while the animation
// runs, then hand back to the rig from where the animation ends.
void Flow::playItemCam(const char* anim) {
    if (nCamera_ >= 0) {
        CamSocket c = cam_.current();
        table_->setPosition(nCamera_, c.pos);
        table_->setRotationDeg(nCamera_, c.rotDeg);
        table_->node(nCamera_).fov = c.fov;
        introCam_ = true;
        introEndT_ = animLen(pPlayerItems_, anim);
    }
    play(pPlayerItems_, anim);
}

// The rig takes over from the Camera node's pose (the end of the intro animation, or wherever it is).
void Flow::releaseIntroCam() {
    if (nCamera_ >= 0) {
        CamSocket s;
        s.name = "intro";
        s.pos = table_->node(nCamera_).pos;
        s.rotDeg = table_->rotationDeg(nCamera_);
        s.fov = table_->node(nCamera_).fov;
        cam_.snap(s);
    }
    introCam_ = false;
    introEndT_ = -1.f;
}

void Flow::showClub() {
    for (int n : nClub_) table_->setVisible(n, true);
}

void Flow::hideClub() {
    for (int n : nClub_) table_->setVisible(n, false);
    bpmOn_ = false;   // the light it drives is gone with the club
}

// ------------------------------------------------------------------------------- the waiver
// SignatureManager.SetupWaiver: the shotgun goes under the table and the release form onto it.
void Flow::setupWaiver() {
    restPose(pWaiver_);   // the machine and the form as before a signing cut short
    if (nShotgunParent_ >= 0) table_->setPosition(nShotgunParent_, {-1.738f, -5.f, -0.041f});
    if (nWaiver_ >= 0) {
        table_->setPosition(nWaiver_, {-29.613f, -35.341f, -6.696f});
        table_->setVisible(nWaiver_, true);
    }
}

// PickUpWaiver: the machine boots, the form comes up to you; the keys work after 2.77 s.
void Flow::pickUpWaiver() {
    prompt_ = Prompt::None;
    sfx("signature machine2/speaker_signature bootup");
    if (nMachine_ >= 0) table_->setVisible(nMachine_, true);
    play(pWaiver_, "pickup waiver");
    for (char& c : letters_) c = 0;
    marker_ = 0;
    machineOn_ = true;
    refreshLeds();
    seq_.wait(2.77f);
    seq_.call([this] { prompt_ = Prompt::Signature; });
}

void Flow::refreshLeds() {
    for (int i = 0; i < 6; i++)
        if (nLed_[i] >= 0) table_->node(nLed_[i]).transparency = letters_[i] ? 0.f : 1.f;
}

// GetInput: a key press (pitch 0.95..1), then a letter, backspace or enter.
void Flow::signatureKey(char c) {
    sfx("signature machine2/speaker_signature keypress", 0.95f + (rand() % 50) / 1000.f);
    if (c == '\n') { signWaiver(); return; }
    if (c == '\b') {
        if (marker_ > 0) { letters_[marker_ - 1] = 0; marker_--; }
    } else if (marker_ < 6) {
        if (!letters_[marker_]) letters_[marker_] = c;
        marker_++;
    }
    refreshLeds();
}

// Input_Enter: the name is punched into the form letter by letter, the form put away, and the batch begins.
void Flow::signWaiver() {
    std::string s;
    for (char c : letters_) if (c) s += c;
    if (s.empty() || s == "dealer" || s == "god") return;
    prompt_ = Prompt::None;
    name_ = s;
    seq_.wait(0.25f);
    for (size_t i = 0; i < s.size(); i++) {
        seq_.call([this, i] {
            punched_ = (int)i + 1;
            if (nLed_[i] >= 0) table_->setVisible(nLed_[i], false);
        });
        seq_.wait(0.17f);
        seq_.call([this] { sfx("signature machine2/speaker_signature punch", 0.95f + (rand() % 50) / 1000.f); });
    }
    seq_.wait(0.17f);
    seq_.call([this] {
        if (nShotgunParent_ >= 0) table_->setPosition(nShotgunParent_, shotgunHome_);
        play(pWaiver_, "put away waiver");
        sfxStop("signature machine2/speaker_signature bootup");
        sfx("signature machine2/speaker_signature shutdown");
        machineOn_ = false;
        signed_ = true;
    });
    // ReturnToMainBatch after 1.27 s; the machine and the form are gone after 1.72 s and 2.12 s
    seq_.wait(1.27f);
    seq_.call([this] {
        if (rules_.round() == 0) roundIndicator();
        roundStart();
    });
    seq_.wait(0.45f);
    seq_.call([this] {
        if (nMachine_ >= 0) table_->setVisible(nMachine_, false);
        if (nWaiverSep_ >= 0) table_->setVisible(nWaiverSep_, false);
    });
    seq_.wait(0.4f);
    seq_.call([this] { if (nWaiver_ >= 0) table_->setVisible(nWaiver_, false); });
}

void Flow::devSpook() {
    devJumpBatch(1);
    devSpook_ = true;
}

void Flow::devJumpBatch(int batch) {
    seq_.clear();
    boxOut_ = false;
    prompt_ = Prompt::None;
    blackout_ = false;
    speakersOff_ = false;
    runTime_ = 0.f;
    donDoubling_ = donScoreOn_ = donTextOn_ = endlessEnding_ = false;
    donRounds_ = donPrev_ = donStart_ = donEnd_ = donShown_ = donCursor_ = 0;
    donLerpT_ = -1.f;
    play(pDonMachine_, "RESET");
    cigT_ = -1.f;
    cigMed_ = 0;
    held_ = Item::None;
    dealerHolding_ = false;
    hush();
    rules_.startBatch(batch);
    setCounterOn(false);
    resetTable();
    pending_.clear();
    take();
    segmentTarget_ = 1.f;
    setSegmentAlpha(1.f);
    regrowPending_ = sawnShown_ = false;
    setCounterOn(false);
    setShellProps(0, nullptr);
    syncItemProps();
    if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
    if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
    if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false);
    play(pShotgun_, "RESET");
    batchIntro();
}

void Flow::batchIntro() {
    actor_ = 0;
    carefulSaid_ = false;
    const bool stay = fromIntro_;   // MainBatchSetup lerps to the dealer only after the first batch
    fromIntro_ = false;
    seq_.call([this, stay] {
        if (!stay) camGo("enemy");
        fadeEject(0);   // RoundManager: MainBatchSetup / RestartBatch fade both ejected shells
        fadeEject(1);
        refreshHealth();
    });
    seq_.wait(0.5f);
    seq_.call([this] {
        play(pDealerHands_, rules_.cuffed(Side::Dealer) ? "dealer hands on table cuffed" : "dealer hands on table");
        play(pDealer_, "dealer return to table");
    });
    seq_.wait(2.f);
    if (!signed_ && nWaiver_ >= 0 && rules_.batch() == 0 && rules_.round() == 0) {
        // MainBatchSetup before the waiver is signed: "PLEASE SIGN THE WAIVER." and back to your seat
        greetPending_ = false;   // signing the waiver comes back without a greeting (enteringFromWaiver)
        seq_.call([this] { say(text_("WAIVER")); });
        seq_.wait(2.3f);
        seq_.call([this] { hush(); camGo("home"); });
        seq_.wait(0.6f);   // AwaitPickup
        seq_.call([this] { prompt_ = Prompt::WaiverPickup; });
        return;
    }
    if (greetPending_) {
        // MainBatchSetup: the dealer greets once a load: "WELCOME BACK." after a revival, "..." otherwise
        // (low-pitched after the true death)
        greetPending_ = false;
        bool back = welcomeBack_;
        welcomeBack_ = false;
        seq_.call([this, back] { say(back ? text_("WELCOME") : std::string("...")); });
        seq_.wait(2.3f);
        seq_.call([this] { hush(); });
    }
    if (rules_.round() == 0) seq_.call([this] { roundIndicator(); });
    seq_.call([this] { roundStart(); });
}

// ----------------------------------------------------------------------------------- round start
void Flow::roundStart() {
    // health counter shows the batch's health on its first load
    seq_.call([this] {
        if (rules_.roundDef().bootCounter) {
            camGo("health counter");
        }
    });
    seq_.wait(rules_.roundDef().bootCounter ? 0.5f : 0.f);
    if (rules_.roundDef().bootCounter) {
        // HealthCounter.Bootup: names and lines light up, then after 0.85 s a beep and the charges
        seq_.call([this] {
            for (int s = 0; s < 2; s++)
                for (int i = 0; i < 7; i++)
                    if (nHealth_[s][i] >= 0) table_->setVisible(nHealth_[s][i], false);
            setCounterOn(true);
            sfx("tabletop parent/main tabletop/health counter/speaker_health counter bootup");
        });
        seq_.wait(0.85f);
        seq_.call([this] {
            // the final batch: the skulls take the lowest charges' places, the beep pitched far down
            bool fin = rules_.batch() == 2 && !rules_.endless() && !skullsSwapped_;
            if (fin) swapSkulls(true);
            refreshHealth();
            sfx("tabletop parent/main tabletop/health counter/speaker_health counter beep", fin ? 0.09f : 1.f);
        });
        seq_.wait(0.55f);
    } else {
        seq_.call([this] { refreshHealth(); });
    }
    if (rules_.batch() == 2 && !rules_.endless() && !cutterReady_) cutterSetup();
    if (rules_.phase() == Phase::PlayerGrab) {
        seq_.call([this] { itemIntro(); });
        return;
    }
    seq_.call([this] { showShells(); });
}

void Flow::grabNextItem() {
    if (rules_.itemsLeftToGrab() <= 0) {
        seq_.call([this] { dealerItemsAppear(); });
        return;
    }
    if (devSpook_) { devSpook_ = false; spookFired_ = true; grabSpook(); return; }
    if (rules_.batch() == 1 && rules_.round() == 1) {
        if (spookCount_ == 1 && !spookFired_) {
            spookFired_ = true;
            FILE* f = std::fopen("sdmc:/br3ds/god.dat", "rb");
            if (!f) { grabSpook(); return; }
            std::fclose(f);
        }
        spookCount_++;
    }
    Item it = rules_.grabItem();
    auto ev = rules_.takeEvents();
    bool noSpace = false;
    for (const Event& e : ev) noSpace |= e.type == Ev::NoSpace;
    if (it == Item::None) {
        if (noSpace) {
            seq_.call([this] { say(text_("NO SPACE")); });
            seq_.wait(2.f);
            seq_.call([this] { say(text_("UNFORTUNATE")); });
            seq_.wait(2.f);
            seq_.call([this] { hush(); });
        }
        seq_.call([this] { dealerItemsAppear(); });
        return;
    }
    held_ = it;
    const ItemPlace& ip = layout_.items[0][(int)it];
    move_ = ItemMove{true, it, ip.briefcasePos, ip.briefcaseRot, inHand(ip), ip.inHandRot, 0.f, 0.45f, -1};
    grabSound();
    syncItemProps();
    // first free slot as the default; slots can be chosen once the item is nearly in hand
    cursor_ = std::max(0, rules_.inventory(Side::Player).firstFree());
    seq_.wait(0.25f);
    seq_.call([this] {
        prompt_ = Prompt::PlaceItem;
        // the first time, the free slots flash once (1 s)
        if (!gridHintShown_ && nGridHint_ >= 0) {
            gridHintShown_ = true;
            table_->setVisible(nGridHint_, true);
            play(pGridHint_, "show");
            gridHintT_ = 1.f;
        }
    });
}

void Flow::grabSound() {   // ItemManager.PlayItemGrabSound: the grab sounds in turn
    int n = layout_.sndCount("item manager.soundArray_itemGrab");
    if (n > 0) {
        scriptSfx("item manager.speaker_itemgrab", "item manager.soundArray_itemGrab", grabSnd_);
        grabSnd_ = (grabSnd_ + 1) % n;
    }
}

// ItemManager.GrabSpook: the music cuts out, the god sound plays and the form is drawn out; 2.8 s on it goes back,
// the camera returns to the briefcase and the music fades in. Then the grab is made again (it took no item).
void Flow::grabSpook() {
    seq_.call([this] {
        mkdir("sdmc:/br3ds", 0777);
        if (FILE* f = std::fopen("sdmc:/br3ds/god.dat", "wb")) { std::fputs("1\n", f); std::fclose(f); }
        grabSound();
        musicVol_ = 0.f; musicFadeT_ = -1.f;
        sfx("speaker parent/speaker_god");
        play(pGod_, "grab form");
    });
    seq_.wait(2.f + 0.8f);
    seq_.call([this] {
        play(pGod_, "put back");
        grabSound();
        camGo("briefcase");
        sfxStop("speaker parent/speaker_god");
        musicFadeT_ = 0.f;
    });
    seq_.wait(0.8f);
    seq_.call([this] { grabNextItem(); });
}

void Flow::dealerItemsAppear() {
    seq_.call([this] {
        rules_.endGrabbing();
        take();
        syncItemProps();
    });
    seq_.wait(0.45f);
    seq_.call([this] {
        play(pBriefcase_, "hide briefcase");
        boxOut_ = false;
    });
    seq_.wait(1.f);
    seq_.call([this] { camGo("home"); });
    seq_.wait(0.9f);
    seq_.call([this] { showShells(); });
}

// ShellSpawner.PlayLatchSound: the compartment's latch, open and close sounds in turn
void Flow::latchSound() {
    latchTog_ = !latchTog_;
    scriptSfx("shell spawner.speaker_latchOpen", "shell spawner.soundArray_latchOpen", latchTog_ ? 0 : 1);
}

// The shells laid out in the compartment, then hidden and loaded.
void Flow::showShells() {
    // Rules already loaded the sequence (startRound / endGrabbing); show its contents.
    const RoundDef& r = rules_.roundDef();
    int lives = r.lives, blanks = r.blanks;
    seq_.call([this, lives, blanks] {
        actor_ = 0;
        setShellProps(lives + blanks, &rules_.shells());
        camGo("shell compartment");
        play(pCompartment_, "show shells");
        latchSound();
        // ShellSpawner.PlayAudioIndicators: 0.37 s on, one blip per shell 0.07 s apart (lives first, as laid out)
        indicatorT_ = 0.f;
        indicatorLives_ = lives;
        indicatorTotal_ = lives + blanks;
        indicatorDone_ = 0;
    });
    seq_.wait(0.8f);
    if (rules_.batch() == 2 && !rules_.endless()) skipShellDesc_ = true;
    if (rules_.endless()) skipShellDesc_ = drillSaid_ = true;   // EndlessMode.SetupEndless: skippingShellDescription, skipDialoguePresented
    float showFor = 2.5f;
    if (!skipShellDesc_) {
        seq_.call([this, lives, blanks] {
            std::string s = text_.with(lives == 1 ? "LIVEROUND" : "LIVEROUNDS", std::to_string(lives)) + " " +
                            text_.with(blanks == 1 ? "BLANKROUND" : "BLANKROUNDS", std::to_string(blanks));
            say(s);
            announced_ = true;
        });
    } else if (!drillSaid_) {
        drillSaid_ = true;
        seq_.call([this] { say(text_("DRILL")); announced_ = true; });
    } else {
        seq_.call([this] { announced_ = true; });
        showFor = 1.3f;
    }
    seq_.wait(showFor);
    seq_.call([this] {
        hush();
        play(pCompartment_, "hide shells");
        latchSound();
    });
    seq_.wait(1.f);
    seq_.call([this] {
        setShellProps(0, nullptr);
        loadShotgun();
    });
}

void Flow::loadShotgun() {
    int count = (int)rules_.shells().size();
    bool fast = rules_.batch() != 0;
    seq_.call([this] { camGo("enemy"); });
    seq_.wait(fast ? 0.f : 0.8f);
    seq_.call([this] { play(pDealerHands_, "dealer grab shotgun"); });
    seq_.wait(0.45f);
    seq_.call([this] {
        handCrack();   // Speaker_HandCrack
        if (nHandL_ >= 0) table_->setVisible(nHandL_, true);
        if (nHandR_ >= 0) table_->setVisible(nHandR_, true);
    });
    seq_.wait(0.2f);
    seq_.call([this] { play(pShotgun_, "grab shotgun_pointing enemy"); });
    seq_.wait(0.45f);
    for (int i = 0; i < count; i++) {
        seq_.call([this] {
            sfx("speaker parent/load shell");   // ShellLoader: one per shell, with the hand
            play(pLoadHand_, "load single shell");
        });
        seq_.wait(fast ? 0.17f : 0.32f);
    }
    seq_.call([this] {
        play(pLoadHand_, "RESET");
        handCrack();
    });
    seq_.wait(fast ? 0.17f : 0.42f);
    seq_.call([this] { play(pShotgun_, "enemy rack shotgun start"); });
    seq_.wait(0.8f);
    seq_.call([this] {
        play(pShotgun_, "enemy put down shotgun");
        if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
        if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
        play(pDealerHands_, "RESET");
        camGo("home");
    });
    seq_.wait(0.6f);
    seq_.call([this] { afterTurn(); });
}

// --------------------------------------------------------------------------------------- turns
// Decide what comes next from the rules' phase after something resolved.
void Flow::afterTurn() {
    take();
    bool skippedPlayer = false, dealerSkip = false, dealerBreak = false, playerBreak = false;
    for (const Event& e : pending_) {
        if (e.type == Ev::CuffSkip) (e.side == Side::Player ? skippedPlayer : dealerSkip) = true;
        if (e.type == Ev::CuffBreak) (e.side == Side::Player ? playerBreak : dealerBreak) = true;
    }
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [](const Event& e) {
        return e.type == Ev::CuffSkip || e.type == Ev::CuffBreak;
    }), pending_.end());
    queueRegrow();
    if (dealerSkip || dealerBreak) {
        // EndTurn, dealer cuffed: 1.4 s while he sits back down after a shot (waitingForReturn), 1.8 s after
        // your revival (waitingForHealthCheck), then DealerCheckHandCuffs
        float w = (cuffWaitReturn_ ? 1.4f : 0.f) + (cuffWaitHealth_ ? 1.8f : 0.f);
        cuffWaitReturn_ = cuffWaitHealth_ = false;
        if (w > 0.f) seq_.wait(w);
        seq_.call([this] { camGo("enemy cuffs close"); });
        seq_.wait(0.3f);
        seq_.call([this, dealerBreak] {
            play(pDealerHands_, dealerBreak ? "dealer break cuffs" : "dealer check handcuffs");
            sfx(dealerBreak ? "speaker parent/dealer break handcuffs" : "speaker parent/dealer check handcuffs");   // DealerCheckHandCuffs
        });
        seq_.wait(dealerBreak ? 1.2f : 0.9f);
    }
    if (skippedPlayer || playerBreak) {
        // HandcuffManager: the camera turns, 0.6 s later the cuffs are tried, 0.8 s after that it turns back
        seq_.call([this] { camGo("check handcuffs"); });
        seq_.wait(0.6f);
        seq_.call([this, playerBreak] { play(pCuffBar_, playerBreak ? "player break handcuffs" : "check handcuffs"); });
        seq_.wait(0.8f);
        if (playerBreak) seq_.call([this] { if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false); });
    }
    {
        Phase ph = rules_.phase();
        if (ph == Phase::PlayerTurn || ph == Phase::DealerTurn || ph == Phase::RoundOver)
            for (int s = 0; s < 2; s++)
                if (wireReq_[s]) cutWire(s, ph == Phase::DealerTurn ? "enemy" : "home");
    }
    switch (rules_.phase()) {
    case Phase::PlayerTurn:
        seq_.wait(0.6f);   // BeginPlayerTurn: 0.6 s before the controls return
        seq_.call([this] { playerTurn(); });
        break;
    case Phase::DealerTurn:
        seq_.call([this] { camGo("enemy"); });
        seq_.wait(0.6f);
        seq_.call([this] { dealerTurn(); });
        break;
    case Phase::RoundOver:
        // RoundManager.StartRound -> HandcuffManager.RemoveAllCuffsRoutine: whoever is still cuffed when the load
        // runs out breaks free on screen. Skipping the dealer's "break cuffs" left his cuffed hands on the table, and
        // his normal hands came back beside them at his next pickup.
        if (rules_.cuffed(Side::Dealer)) {
            seq_.call([this] { camGo("enemy cuffs close"); });
            seq_.wait(0.3f);
            seq_.call([this] {
                play(pDealerHands_, "dealer break cuffs");
                sfx("speaker parent/dealer break handcuffs");
            });
            seq_.wait(0.47f);
        }
        if (rules_.cuffed(Side::Player)) {
            seq_.call([this] { camGo("check handcuffs"); });
            seq_.wait(0.6f);
            seq_.call([this] { play(pCuffBar_, "player break handcuffs"); });
            seq_.wait(0.8f);
        }
        seq_.call([this] {
            if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false);
            rules_.startRound();
            take();
            roundStart();
        });
        break;
    case Phase::BatchOver: seq_.call([this] { batchWon(); }); break;
    case Phase::PlayerDead: seq_.call([this] { playerDeath(false); }); break;
    default: break;
    }
}

void Flow::playerTurn() {
    actor_ = 1;
    camGo("home");
    hush();
    prompt_ = Prompt::Turn;
    cursor_ = kGridSlots;     // shotgun
}

// Player item use: the item leaves the grid, the hands animation plays, and its moments land through
// the animation's method keys (eject, health, examine, phone text).
void Flow::playerUse(int slot, bool stolen) {
    Item it = stolen ? rules_.inventory(Side::Dealer).slots[slot].item : rules_.inventory(Side::Player).slots[slot].item;
    if (it == Item::None) return;
    int side = stolen ? 1 : 0;
    ItemLift lift;
    if (nGrid_[side][slot] >= 0) {
        const ItemPlace& ip = layout_.items[side][(int)it];
        lift.p0 = table_->node(nGrid_[side][slot]).pos + ip.offsetPos;
        lift.r0 = table_->rotationDeg(nGrid_[side][slot]) + ip.offsetRot;
    }
    if (!rules_.shells().empty()) lastEjectBeer_ = rules_.shells()[0];
    pending_.clear();
    bool ok = stolen ? rules_.stealItem(slot) : rules_.useItem(slot);
    if (!ok) return;
    prompt_ = Prompt::None;
    take();
    // ItemInteraction.PickupItemFromTable: the pickup sound (pitch 0.93..1), the item at its full hover glides
    // toward the hand (pos_hand, or pos_hand_stealing for the dealer's item) over lerpDuration 0.5 s and is gone
    // at 0.4 s; a stolen item then waits for the camera to turn home (0.4 s). Then InteractWith.
    lift.on = true;
    lift.it = it;
    lift.side = side;
    lift.p1 = stolen ? Vec3{1.656f, 1.463f, -0.16f} : Vec3{12.8262f, 1.46311f, -0.159848f};
    lift.r1 = {0.f, 90.f, -90.f};
    lift_ = lift;
    {
        auto ps = layout_.pickupSnd.find(layout_.items[0][(int)it].scene);
        if (ps != layout_.pickupSnd.end())
            sfx("speaker parent/pick up item from table", 0.93f + (rand() % 70) / 1000.f, ps->second);
    }
    syncItemProps();
    seq_.wait(0.4f);
    seq_.call([this] { lift_.on = false; });
    if (stolen) {
        seq_.call([this] { camGo("home"); });
        seq_.wait(0.4f);
    }
    bool medicineHeal = false;
    for (const Event& e : pending_) if (e.type == Ev::MedicineRoll) medicineHeal = e.a == 1;

    switch (it) {
    case Item::Handcuffs:
        seq_.call([this] { play(pDealerHands_, "dealer get handcuffed"); });
        seq_.wait(1.f);
        seq_.call([this] { camGo("enemy"); });
        seq_.wait(1.3f);
        seq_.call([this] { camGo("dealer handcuffs"); });
        seq_.wait(1.3f);
        seq_.call([this] { camGo("home"); });
        seq_.wait(0.6f);
        break;
    case Item::Beer:
        seq_.call([this] { playItemCam("player use beer"); });
        seq_.wait(1.4f);
        seq_.call([this] { fadeEject(0); });   // FadeOutShell 1.4 s in
        seq_.wait(4.2f);
        break;
    case Item::Magnifier:
        seq_.call([this] { playItemCam("player use magnifier"); });
        seq_.wait(animLen(pPlayerItems_, "player use magnifier") + 0.2f);
        break;
    case Item::Cigarettes:
        seq_.call([this] { play(pPlayerItems_, "player use cigarettes"); });
        seq_.wait(5.f);   // ItemInteraction: 5 s before control returns
        break;
    case Item::Handsaw:
        seq_.call([this] { playItemCam("player use handsaw"); });
        seq_.wait(4.48f);
        break;
    case Item::Medicine:
        // MedicineManager.UseMedicine: the pills (3.7 s, the camera with them); at 3.05 s every speaker is cut, 1.35 s
        // later the coin falls. Bad: the death sound and DeathManager.MedicineDeath (view blocked, 0.4 s the defib,
        // 0.85 s the heartbeat, the revival brightness, the paddles in view, a shake, 0.6 s on they are taken away,
        // gone 0.4 s later). Good: the speakers fade back in. Both end with the counter routine (noise / beep).
        seq_.call([this] { sfx("speaker parent/speaker interaction", 1.f, layout_.useMedicine); playItemCam("player use expired pills"); });
        seq_.wait(3.05f);
        seq_.call([this] { speakersOff_ = true; });
        seq_.wait(1.35f);
        if (!medicineHeal) {
            seq_.call([this] {
                sfx("speaker parent/speaker medicine deaths", 1.f, layout_.medDeathPlayer);
                blackout_ = true;
            });
            if (rules_.phase() == Phase::PlayerDead) {
                seq_.wait(0.5f);
                seq_.call([this] { speakersOff_ = false; playerDeath(false); });
                return;
            }
            seq_.wait(0.4f);
            seq_.call([this] { sfx("speaker parent/defib device_player"); });
            seq_.wait(0.85f);
            seq_.call([this] {
                sfx("speaker parent/heartbeat effect");
                revival_ = 1.f;
        revivalT_ = 0.f;   // anim_pp "revival brightness"
        snapIn_ = true;    // the view blocker is simply hidden: no fade from black
                shake_ = 0.3f;
                blackout_ = false;
                speakersOff_ = false;
                if (nDefib_ >= 0) table_->setVisible(nDefib_, true);
                play(pDefib_, "RESET");
                panFilter(20000.f, layout_.music[std::min(2, std::max(0, rules_.batch()))].lowPass);
            });
            seq_.wait(0.6f);
            seq_.call([this] { play(pDefib_, "remove defib device"); });
            seq_.wait(0.4f);
            seq_.call([this] {
                if (nDefib_ >= 0) table_->setVisible(nDefib_, false);
                cigMed_ = 2;
                cigDealer_ = false;
                cigT_ = 0.f;
                camGo("health counter");
            });
            seq_.wait(1.6f);
        } else {
            seq_.call([this] {
                speakersOff_ = false;
                cigMed_ = 1;
                cigDealer_ = false;
                cigT_ = 0.f;
                camGo("health counter");
            });
            seq_.wait(1.6f);
        }
        break;
    case Item::Inverter:
        seq_.call([this] { sfx("speaker parent/speaker interaction", 1.f, layout_.useInverter); playItemCam("player use inverter"); });
        seq_.wait(3.2f);
        break;
    case Item::Phone:
        seq_.call([this] { sfx("speaker parent/speaker interaction", 1.f, layout_.useBurner); playItemCam("player use burner phone"); });
        // BurnerPhone.SendDialogue (keyed at 3.2 s) shows the line, HideText 3 s later; the use runs to 7.9 s
        seq_.wait(6.2f);
        seq_.call([this] { hush(); });
        seq_.wait(1.7f);
        break;
    case Item::Adrenaline:
        seq_.call([this] { sfx("speaker parent/speaker interaction", 1.f, layout_.useAdrenaline); playItemCam("player use adrenaline"); });
        seq_.wait(5.5f);
        seq_.call([this] {
            camGo("enemy items");
            prompt_ = Prompt::Steal;
            stealTimer_ = 7.f;
            cursor_ = 0;
        });
        return;
    default: break;
    }
    seq_.call([this] { afterTurn(); });
}

void Flow::playerShoot(Target t) {
    prompt_ = Prompt::None;
    bool self = t == Target::Self;
    Shell s = rules_.shells().empty() ? Shell::Blank : rules_.shells()[0];
    lastShot_ = s;
    seq_.call([this] { fadeEject(0); });
    seq_.wait(0.25f);   // ShotgunShooting.Shoot: 0.25 s before the shot animation
    seq_.call([this, self] { play(pShotgun_, self ? "player shoot self" : "player shoot dealer"); });
    seq_.wait(0.5f);
    seq_.call([this] { camGo("enemy"); });
    seq_.wait(2.f);
    seq_.call([this, t, s, self] {
        pending_.clear();
        rules_.shoot(t);
        take();
        sfx(s == Shell::Live ? "speaker parent/gunshot_live" : "speaker parent/gunshot_blank");
        if (s == Shell::Live) fireLive();
        if (s == Shell::Live && self) {
            regrowWait2_ = true;                                        // ShotgunShooting: waitingForHealthCheck2
            dealerReturnWait_ = true;                                   // ShotgunShooting: waitingForDealerReturn
            if (rules_.cuffed(Side::Dealer)) cuffWaitHealth_ = true;    // UpdateDisplayRoutine: waitingForHealthCheck
            // shot yourself (DeathManager.Kill): black screen, the shotgun back to rest and its shell ejected
            // (DeathEjection), then the defibrillator brings you back
            blackout_ = true;
            play(pShotgun_, "RESET");
            tintEject(0, Shell::Live);
            play(pEject_[0], "ejecting shell_player1");
            burstSmoke(nSmokeChamber_, 1);   // DeathEjection: a live shell
        } else if (s == Shell::Live) {
            if (rules_.health(Side::Dealer) == 0) killShot();
            dealerDeath(true);
            return;
        }
        if (s == Shell::Live && self) {
            if (rules_.phase() != Phase::PlayerDead) {
                queueRevive();
                seq_.call([this] { camGo("home"); });
            } else {
                seq_.wait(2.4f);
                seq_.call([this] { blackout_ = false; refreshHealth(); camGo("home"); });
            }
            seq_.wait(1.f);
            seq_.call([this] { afterTurn(); });
            return;
        }
        // blank: eject and put the shotgun down
        seq_.wait(0.3f);
        if (self) {
            seq_.call([this] { play(pShotgun_, "player eject shell"); });
            seq_.wait(0.85f);
            seq_.call([this] { camGo("home"); });
            seq_.wait(1.35f);
        } else {
            seq_.call([this] { play(pShotgun_, "player eject shell2"); });
            seq_.wait(2.f);
        }
        seq_.call([this] { play(pShotgun_, "player place on table after eject"); });
        seq_.wait(0.6f);
        seq_.call([this] { afterTurn(); });
    });
}

// Live shell into the dealer: he flies off and comes back, or the batch is won.
void Flow::killShot() {
    slowT_ = 0.f;
    timeScale_ = 0.2f;
    slowPitch_ = 0.1f;
    splatT_ = 0.f;
}

// DeathManager.Kill("dealer"): he flies off; at 0.4 s the crash (and, shot by you, ShootingDealerEjection:
// "player eject shell2", the gun on the table 2 s later); at 2.2 s UpdateDisplayRoutine takes the camera to
// the counter, shows the loss 0.8 s on, and 0.7 s later goes back; then he returns to the table.
// SwapDealerMesh: layer 1 off on the normal head, on for the crushed one (once; a scene reload undoes it)
void Flow::setDealerCrushed(bool on) {
    if (nHeadNormal_ >= 0) { uint32_t& l = table_->node(nHeadNormal_).layers; l = on ? (l & ~1u) : (l | 1u); }
    if (nHeadCrushed_ >= 0) { uint32_t& l = table_->node(nHeadCrushed_).layers; l = on ? (l | 1u) : (l & ~1u); }
}

void Flow::dealerDeath(bool byPlayer) {
    seq_.call([this, byPlayer] {
        if (!byPlayer) {
            // DeathManager.Kill("dealer", returningShotgun): the shotgun goes back to the table from his hands
            // ("enemy return shotgun self") and his shell is ejected on his side (DeathEjection); nothing puts it
            // down later
            play(pShotgun_, "enemy return shotgun self");
            tintEject(1, Shell::Live);
            play(pEject_[1], "eject shell");
            burstSmoke(nSmokeChamber_, 1);
        }
        setDealerCrushed(true);
        play(pDealer_, "dealer fly away");
        play(pDealerHands_, "hide hands");
        if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
        if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
    });
    bool over = rules_.phase() == Phase::BatchOver || rules_.phase() == Phase::GameOver;
    seq_.wait(0.4f);
    seq_.call([this, byPlayer] {
        sfx("speaker parent/speaker_dealer crash");
        if (byPlayer) play(pShotgun_, "player eject shell2");
    });
    seq_.wait(1.8f);
    if (over) {
        // DeathManager.Kill -> UpdateDisplayRoutine(showPlayerWin): the camera goes to the counter and 0.8 s
        // later it shows the dealer at zero; OutOfHealth waits 1 s before EndMainBatch (from 2.2 s after the shot)
        seq_.call([this] { camGo("health counter"); });
        seq_.wait(0.2f);
        if (byPlayer) seq_.call([this] { play(pShotgun_, "player place on table after eject"); });
        seq_.wait(0.6f);
        seq_.call([this] {
            refreshHealth();
            sfx("tabletop parent/main tabletop/health counter/speaker_health counter noise");
        });
        seq_.wait(0.2f);
        seq_.call([this] { batchWon(); });
        return;
    }
    seq_.call([this] { camGo("health counter"); });
    seq_.wait(0.2f);
    if (byPlayer) seq_.call([this] { play(pShotgun_, "player place on table after eject"); });
    seq_.wait(0.6f);
    seq_.call([this] {
        refreshHealth();
        sfx("tabletop parent/main tabletop/health counter/speaker_health counter noise");
    });
    seq_.wait(0.7f);
    seq_.call([this] { camGo("enemy"); });   // goingToPreviousSocket: where the shot was watched from
    seq_.wait(0.4f);
    seq_.call([this] {
        bool cuffed = rules_.cuffed(Side::Dealer);
        if (cuffed) cuffWaitReturn_ = true;   // DeathManager: waitingForReturn
        else dealerReturnWait_ = true;        // DeathManager: waitingForDealerReturn
        play(pDealerHands_, cuffed ? "dealer hands on table cuffed" : "dealer hands on table");
        play(pDealer_, "dealer return to table");
    });
    seq_.wait(2.f);
    seq_.call([this] { afterTurn(); });
}

void Flow::dealerTurn() {
    actor_ = 2;
    bool holding = dealerHolding_;
    pending_.clear();
    for (int s = 0; s < 2; s++) grabInv_[s] = rules_.inventory((Side)s);
    DealerAction a = rules_.dealerStep();
    if (a.kind == DealerAction::UseItem) grabFreeze_ = true;
    take();
    if (a.kind == DealerAction::None) { afterTurn(); return; }
    if (a.kind == DealerAction::UseItem && holding) {
        dealerHolding_ = false;
        seq_.call([this] {
            if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
            if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
            play(pShotgun_, "enemy put down shotgun");
            play(pDealerHands_, "RESET");
        });
        seq_.wait(0.45f);   // DealerChoice: put down, DealerHandsDropShotgun, 0.45 s
    }
    dealerAct(a);
}

void Flow::dealerAct(const DealerAction& a) {
    if (a.kind == DealerAction::UseItem) {
        // DealerChoice: back at the table after a shot (or you shot yourself), 1.8 s before he reaches for it;
        // only an item use clears waitingForDealerReturn
        if (dealerReturnWait_) { seq_.wait(1.8f); dealerReturnWait_ = false; }
        Item it = a.item;
        bool heal = false;
        for (const Event& e : pending_) if (e.type == Ev::MedicineRoll) heal = e.a == 1;
        for (const Event& e : pending_) if (e.type == Ev::ShellEjected) lastEjectBeer_ = e.shell;
        if (a.stolen) {
            // DealerIntelligence: his own adrenaline first (reached for and used), then the player's item
            int adr = -1;
            const Inventory& now = rules_.inventory(Side::Dealer);
            for (int k = 0; k < kGridSlots && adr < 0; k++)
                if (grabInv_[1].slots[k].item == Item::Adrenaline && now.slots[k].item != Item::Adrenaline) adr = k;
            if (adr >= 0) dealerPickup(Item::Adrenaline, 1, adr, false);
            seq_.call([this] { play(pDealerHands_, "RESET"); play(pDealerHands_, "dealer use adrenaline"); dealerUseSound(Item::Adrenaline); });
            seq_.wait(animLen(pDealerHands_, "dealer use adrenaline"));
            dealerPickup(it, 0, a.slot, true);
        } else {
            dealerPickup(it, 1, a.slot, false);
        }
        std::string anim = std::string("dealer use ") + itemName(it);
        seq_.call([this, anim, it] {
            grabFreeze_ = false;
            syncItemProps();
            play(pDealerHands_, "RESET");
            play(pDealerHands_, anim.c_str());
            dealerUseSound(it);
            if (it == Item::Beer) fadeEject(1);
        });
        float len = animLen(pDealerHands_, anim.c_str());
        if (it == Item::Medicine) {
            // MedicineManager.UseMedicine_Dealer
            if (!heal) {
                seq_.wait(5.f);
                seq_.call([this] {
                    sfx("speaker parent/speaker medicine deaths", 1.f, layout_.medDeathDealer);
                    play(pDealerHands_, "dealer death medicine");
                });
                seq_.wait(0.41f);
                seq_.call([this] { shake_ = 0.3f; });
                seq_.wait(0.6f);
                seq_.call([this] { refreshHealth(); });
                seq_.wait(0.5f);
                seq_.call([this] { play(pDealerHands_, "RESET"); });
                seq_.wait(2.f);
            } else {
                seq_.wait(4.07f);
                seq_.call([this] { refreshHealth(); });
                seq_.wait(2.f);
            }
        } else if (it == Item::Handcuffs) {
            seq_.wait(std::max(len, 0.6f + 1.4f + 0.1f));   // the cuff check (CheckPlayerHandCuffs_Animation)
        } else {
            seq_.wait(len + (it == Item::Cigarettes ? 1.1f : 0.f));
        }
        seq_.call([this] {
            refreshHealth();
            hush();
            if (rules_.phase() == Phase::RoundOver) { afterTurn(); return; }
            dealerTurn();
        });
        return;
    }
    // shoot
    bool self = a.target == Target::Self;
    Shell s = Shell::Blank;
    for (const Event& e : pending_) if (e.type == Ev::Shot) s = e.shell;
    lastShot_ = s;
    // DealerChoice before Shoot: 1.8 s if waitingForDealerReturn (not cleared here: it holds until he next uses
    // an item, as in the original), the grab (GrabShotgun runs alongside the 0.9 + 1 s wait: 1.9 s in all) or,
    // already holding the gun, 1 s
    if (dealerReturnWait_) seq_.wait(1.8f);
    if (!dealerHolding_) {
        dealerHolding_ = true;
        seq_.call([this] { play(pDealerHands_, "dealer grab shotgun"); });
        seq_.wait(0.45f);
        seq_.call([this] {
            handCrack();   // DealerHandsGrabShotgun: Speaker_HandCrack
            if (nHandL_ >= 0) table_->setVisible(nHandL_, true);
            if (nHandR_ >= 0) table_->setVisible(nHandR_, true);
        });
        seq_.wait(0.2f);
        seq_.call([this] { play(pShotgun_, "grab shotgun_pointing enemy"); });
        seq_.wait(1.25f);
    } else {
        seq_.wait(1.f);
    }
    seq_.call([this] { fadeEject(1); });
    if (self) seq_.wait(0.2f);   // Shoot("self") waits 0.2 s; at the player he fires straight away
    seq_.call([this, self] { play(pShotgun_, self ? "enemy shoot self" : "enemy shoot player"); });
    seq_.wait(2.f);
    seq_.call([this, s] { sfx(s == Shell::Live ? "speaker parent/gunshot_live" : "speaker parent/gunshot_blank"); if (s == Shell::Live) fireLive(); });
    if (s == Shell::Live && self) {
        dealerHolding_ = false;
        seq_.call([this] { dealerDeath(); });
        return;
    }
    if (s == Shell::Live) {
        seq_.wait(0.08f);
        seq_.call([this] { blackout_ = true; });
        if (rules_.phase() != Phase::PlayerDead) {
            queueRevive();
        } else {
            seq_.wait(2.4f);
            seq_.call([this] { blackout_ = false; refreshHealth(); });
        }
        if (rules_.phase() == Phase::PlayerDead) {
            seq_.call([this] { playerDeath(false); });
            return;
        }
    }
    seq_.wait(0.4f);
    seq_.call([this, self] { play(pShotgun_, self ? "enemy eject shell_from self" : "enemy eject shell_from player"); });
    seq_.wait(1.7f);
    seq_.call([this] {
        if (rules_.phase() == Phase::DealerTurn) {
            if (regrowPending_ && sawnShown_) {
                // the dealer goes again (the player cuffed) and the sawn barrel grows back: the gun goes down on the
                // table first, as the regrow is seen there, and he picks it up again for his next move
                dealerHolding_ = false;
                seq_.wait(0.5f);
                seq_.call([this] {
                    play(pShotgun_, "enemy put down shotgun");
                    if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
                    if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
                    play(pDealerHands_, "RESET");
                });
                seq_.wait(0.7f);
            }
            seq_.call([this] {
                queueRegrow();
                seq_.call([this] { dealerTurn(); });
            });
            return;
        }
        // turn over: put the shotgun down
        dealerHolding_ = false;
        seq_.wait(0.5f);
        seq_.call([this] {
            camGo("home");
            play(pShotgun_, "enemy put down shotgun");
            if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
            if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
            play(pDealerHands_, "RESET");
        });
        seq_.wait(0.6f);
        seq_.call([this] { afterTurn(); });
    });
}

void Flow::playerDeath(bool) {
    bool trueDeath = false;
    for (const Event& e : pending_) if (e.type == Ev::PlayerDead) trueDeath = e.a == 1;
    blackout_ = true;
    if (pIntro_ >= 0 && nCamera_ >= 0 && (trueDeath || rules_.endless())) {
        // MainDeathRoutine: 0.5 s, then heaven.tscn after the true death, or (double or nothing) death.tscn back
        // into a fresh main.tscn
        seq_.wait(0.5f);
        seq_.call([this, trueDeath] { (trueDeath ? heavenReq_ : restartReq_) = true; });
        return;
    }
    if (!trueDeath && pIntro_ >= 0 && nCamera_ >= 0) {
        // MainDeathRoutine: 0.5 s, the scene reloads (another 0.5 s) and the revival in the bathroom begins
        seq_.wait(1.f);
        seq_.call([this] { revivalBathroom(); });
        return;
    }
    say(trueDeath ? "..." : "");
    prompt_ = Prompt::Continue;
    onContinue_ = [this] {
        // a normal death restarts the batch (the original's death scene returns to the same batch)
        blackout_ = false;
        hush();
        int b = rules_.batch();
        Mode m = rules_.mode();
        uint32_t seed = rules_.rng.next();
        rules_.newGame(m, seed);
        pending_.clear();
        setCounterOn(false);
        resetTable();
        if (b > 0) rules_.startBatch(b);
        take();
        held_ = Item::None;
        syncItemProps();
        play(pDealerHands_, "hide hands");
        play(pDealer_, "hide dealer");
        batchIntro();
    };
}

// IntroManager.RevivalBathroomStart: the table reset to the same batch (the scene reloads), the camera on the
// bathroom floor, the defibrillator 1 s in, 0.85 s later the smoker revives you (a shake, the revival brightness,
// the view clears, the batch's second music loop); "YOU'RE LUCKY ..." 0.5 s on, "GET UP, <name>! / THE NIGHT IS
// YOUNG." 4 s later, gone after 4 more; the brightness fades out (2.05 s), the bathroom idles, fades back in, and
// 3 s later the bathroom door. The dealer greets you with "WELCOME BACK.".
void Flow::revivalBathroom() {
    hush();
    greetPending_ = true;
    lowVoice_ = false;
    drillSaid_ = false;
    int b = rules_.batch();
    Mode m = rules_.mode();
    uint32_t seed = rules_.rng.next();
    rules_.newGame(m, seed);
    pending_.clear();
    setCounterOn(false);
    resetTable();
    if (b > 0) rules_.startBatch(b);
    take();
    held_ = Item::None;
    syncItemProps();
    play(pDealerHands_, "hide hands");
    play(pDealer_, "hide dealer");
    for (int s = 0; s < 2; s++) if (nEjectMesh_[s] >= 0) table_->setVisible(nEjectMesh_[s], false);
    setDealerCrushed(false);   // the scene reloads
    for (const NodeRest& r : introRest_) {
        Node& nd = table_->node(r.node);
        nd.pos = r.pos; nd.rot = r.rot; nd.scl = r.scl; nd.quat = r.quat; nd.useQuat = r.useQuat; nd.visible = r.visible;
        table_->touch(r.node);
    }
    showClub();
    introCam_ = true;
    introStage_ = 0;
    musicOn_ = false;
    table_->setPosition(nCamera_, {-168.471f, -1.749f, 9.269f});
    table_->setRotationDeg(nCamera_, {39.1f, -53.5f, -0.4f});
    if (nSmoker_ >= 0) table_->setVisible(nSmoker_, true);
    seq_.wait(1.f);
    seq_.call([this] { sfx("speaker parent/defib device_player"); });
    seq_.wait(0.85f);
    seq_.call([this] {
        play(pSmoker_, "revive player");
        shake_ = 0.3f;
        revival_ = 1.f;
        revivalT_ = 0.f;   // anim_pp "revival brightness"
        snapIn_ = true;    // the view blocker is simply hidden: no fade from black
        blackout_ = false;
        revivalMusic_ = true;
        musicOn_ = true;
        sfx("speaker parent/ambience_restroom");
        bpmOn_ = true; bpmT_ = 0.f;
    });
    seq_.wait(0.5f);
    seq_.call([this] { revivalClicks_ = true; say(text_("YOURE LUCKY")); });
    seq_.wait(4.f);
    seq_.call([this] {
        std::string g = text_("GET UP");
        size_t at = g.find("%s");
        if (at != std::string::npos) g.replace(at, 2, name_);
        say(g + "\n" + text_("THE NIGHT"));
    });
    seq_.wait(4.f);
    seq_.call([this] { hush(); ppFrom_ = 1.f; ppTo_ = 0.01f / 1.49f; ppT_ = 0.f; });
    seq_.wait(2.05f);
    seq_.call([this] {
        if (nSmoker_ >= 0) table_->setVisible(nSmoker_, false);
        play(pIntro_, "camera idle bathroom");
        ppFrom_ = 0.01f / 1.49f; ppTo_ = 1.f; ppT_ = 0.f;
    });
    seq_.wait(3.f);
    seq_.call([this] { revivalClicks_ = false; welcomeBack_ = true; prompt_ = Prompt::Door; });
}

void Flow::dealerUseSound(Item it) {
    // HandManager.PlaySound: the dealer's own use sounds (not the player's ItemInteraction ones)
    const char* key = it == Item::Adrenaline ? "hand manager.sound_adrenaline" : it == Item::Medicine ? "hand manager.sound_medicine"
                    : it == Item::Phone ? "hand manager.sound_burnerphone" : it == Item::Inverter ? "hand manager.sound_inverter" : nullptr;
    if (key) scriptSfx("hand manager.speaker_interaction", key);
}

// A sound a script sets on one of its speakers before playing it (layout snd / spk lines).
void Flow::scriptSfx(const char* speaker, const char* sound, int k, float pitch) {
    int id = layout_.snd(sound, k);
    std::string path = layout_.spk(speaker);
    if (id < 0 || path.empty()) return;
    sfx(path.c_str(), pitch, id);   // (the cue keeps its own copy of the path)
}

void Flow::dealerPickup(Item it, int side, int slot, bool stealing) {
    int hand = (it == Item::Beer || it == Item::Cigarettes || it == Item::Medicine || it == Item::Inverter ||
                it == Item::Adrenaline) ? 0 : 1;
    Vec3 local = handOrigPos_[hand];
    if (nHandsRoot_ >= 0 && slot >= 0) {
        Vec3 w = gridWorld(side, slot, it).origin();
        local = inverse(table_->node(table_->node(nHandsRoot_).parent >= 0 ? nHandsRoot_ : nHandsRoot_).world).xform(w);
        local.y = -0.587f;   // HandManager.gridOffsetArray: the hands' height over the table
    }
    bool right = local.z < 0.f;   // the grid on the dealer's right
    seq_.call([this, hand, local, right, stealing] {
        handCrack();
        for (int n : nHandItem_) if (n >= 0) table_->setVisible(n, false);
        for (int h = 0; h < 2; h++) if (nHandDef_[h] >= 0) table_->setVisible(nHandDef_[h], true);
        play(pDealerHands_, "RESET");
        if (nHandParent_[hand] >= 0) {
            hl_ = HandLerp{true, hand, table_->node(nHandParent_[hand]).pos, table_->rotationDeg(nHandParent_[hand]), local,
                           right ? Vec3{0.f, -33.f, -2.5f} : Vec3{0.f, 33.f, 2.5f}, 0.f};
        }
        play(pHeadLook_, right ? "dealer look right" : "dealer look left");
        if (stealing) camGo(right ? "player item grid left" : "player item grid right");
    });
    seq_.wait(0.7f - 0.4f);
    seq_.call([this, hand, it, side, slot] {
        if (nHandDef_[hand] >= 0) table_->setVisible(nHandDef_[hand], false);
        handCrack();
        if (nHandItem_[(int)it] >= 0) table_->setVisible(nHandItem_[(int)it], true);
        if (slot >= 0) grabInv_[side].slots[slot].item = Item::None;   // off the table
        syncItemProps();
    });
    seq_.wait(0.2f);
    seq_.call([this, hand, right, stealing] {
        if (nHandParent_[hand] >= 0)
            hl_ = HandLerp{true, hand, table_->node(nHandParent_[hand]).pos, table_->rotationDeg(nHandParent_[hand]),
                           handOrigPos_[hand], handOrigRot_[hand], 0.f};
        if (stealing) camGo("enemy");
        play(pHeadLook_, right ? "dealer look forward from right" : "dealer look forward from left");
    });
    seq_.wait(0.7f + 0.01f);
    seq_.call([this] {   // HandFailsafe
        hl_.on = false;
        for (int h = 0; h < 2; h++)
            if (nHandParent_[h] >= 0) { table_->setPosition(nHandParent_[h], handOrigPos_[h]); table_->setRotationDeg(nHandParent_[h], handOrigRot_[h]); }
    });
}

// The dealer's hands back home, empty and hidden: a death cuts the sequence, and one in the middle of his pickup left
// a hand out over the table holding the item (or the shotgun's hands showing) into the next batch.
void Flow::resetDealerHands() {
    hl_.on = false;
    for (int h = 0; h < 2; h++) {
        if (nHandParent_[h] >= 0) { table_->setPosition(nHandParent_[h], handOrigPos_[h]); table_->setRotationDeg(nHandParent_[h], handOrigRot_[h]); }
        if (nHandDef_[h] >= 0) table_->setVisible(nHandDef_[h], true);
    }
    for (int n : nHandItem_) if (n >= 0) table_->setVisible(n, false);
    if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
    if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
    dealerHolding_ = false;
    play(pDealerHands_, "RESET");
    play(pDealerHands_, "hide hands");
}

void Flow::updateCuffCheck(float dt) {
    if (cuffCheckT_ < 0.f) return;
    float t0 = cuffCheckT_;
    cuffCheckT_ += dt;
    if (t0 < 0.6f && cuffCheckT_ >= 0.6f) play(pCuffBar_, "check handcuffs");
    if (cuffCheckT_ >= 1.4f) {
        cuffCheckT_ = -1.f;
        if (!cuffPrev_.empty()) camGo(cuffPrev_.c_str());
    }
}

// HandManager.LerpHandMovement: 0.7 s, ease(c, 0.2)
void Flow::updateHand(float dt) {
    if (!hl_.on || nHandParent_[hl_.hand] < 0) return;
    hl_.t += dt;
    float c = godotEase(clampf(hl_.t / 0.7f, 0.f, 1.f), 0.2f);
    table_->setPosition(nHandParent_[hl_.hand], hl_.p0 + (hl_.p1 - hl_.p0) * c);
    table_->setRotationDeg(nHandParent_[hl_.hand], hl_.r0 + (hl_.r1 - hl_.r0) * c);
    if (hl_.t >= 0.7f) hl_.on = false;
}

void Flow::batchWon() {
    revivalMusic_ = false;
    // EndMainBatch: 0.8 s, the counter shuts down, 1 s later PLAYER WINS on its screen with the win jingle
    // for 2.33 s, the shutdown blip again, and the next batch is set up straight away
    seq_.wait(0.8f);
    if (rules_.phase() == Phase::GameOver) {
        // EndMainBatch, the last batch: the true-death music stops, the counter goes off, both error lights
        // blip (BlipError_Both), 0.4 s later the ending (or the double-or-nothing score)
        seq_.call([this] {
            sfxStop("speaker parent/seaker_main music_true death");
            setCounterOn(false);
            for (int s2 = 0; s2 < 2; s2++) if (nErrorUi_[s2] >= 0) table_->setVisible(nErrorUi_[s2], true);
            defibError();
        });
        seq_.wait(0.05f);
        seq_.call([this] { for (int s2 = 0; s2 < 2; s2++) if (nErrorUi_[s2] >= 0) table_->setVisible(nErrorUi_[s2], false); });
        seq_.wait(0.05f);
        seq_.call([this] { for (int s2 = 0; s2 < 2; s2++) if (nErrorUi_[s2] >= 0) table_->setVisible(nErrorUi_[s2], true); defibError(); });
        seq_.wait(0.11f);
        seq_.call([this] { for (int s2 = 0; s2 < 2; s2++) if (nErrorUi_[s2] >= 0) table_->setVisible(nErrorUi_[s2], false); defibError(); });
        seq_.wait(0.19f);
        if (rules_.endless()) startDoubleOrNothing();
        else startEnding();
        return;
    }
    const char* hc = "tabletop parent/main tabletop/health counter/";
    seq_.call([this, hc] {
        setCounterOn(false);
        sfx((std::string(hc) + "speaker_round indicator shutdown").c_str());
    });
    seq_.wait(1.f);
    seq_.call([this, hc] {
        sfx((std::string(hc) + "speaker_player win").c_str());
        playerWinOn_ = true;
        if (nPlayerWin_ >= 0) table_->setVisible(nPlayerWin_, true);
    });
    seq_.wait(2.33f);
    seq_.call([this, hc] {
        sfx((std::string(hc) + "speaker_round indicator shutdown").c_str());
        sfxStop((std::string(hc) + "speaker_player win").c_str());
        playerWinOn_ = false;
        if (nPlayerWin_ >= 0) table_->setVisible(nPlayerWin_, false);
        // EndMainBatch: EndTrack with the jingle; LoadTrack_FadeIn 2 s after the next batch is set up (after the
        // barrel grows back, 0.6 s and its regrow, if it was sawn)
        endTrack();
        musicResumeT_ = 2.f + (sawnShown_ ? 0.6f + 3.f : 0.f);
    });
    // EndMainBatch: "REGROW BARREL IF MISSING", 0.6 s then GrowBarrel (to the "grow barrel" socket and back),
    // before MainBatchSetup
    seq_.call([this] {
        if (!sawnShown_) return;
        regrowPending_ = true;
        queueRegrow();
    });
    seq_.call([this] {
        camGo("enemy");   // MainBatchSetup: lerping -> the camera turns to the dealer for the next batch
        {
            for (int s2 = 0; s2 < 2; s2++) frozenInv_[s2] = rules_.inventory((Side)s2);
            bool any = false;
            for (int s2 = 0; s2 < 2; s2++) for (const Slot& sl : frozenInv_[s2].slots) any |= sl.item != Item::None;
            clearItems_ = freezeItems_ = any;
            rules_.nextBatch();
            take();
            syncItemProps();
            // whoever was still cuffed when the round was won is free in the next: the dealer's cuffed pair stayed
            // shown (his free hands came back beside it) and your cuff bar stayed up
            resetDealerHands();
            if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false);
            play(pCuffBar_, "RESET");
            batchIntro();
        }
    });
}

// ------------------------------------------------------------------------------------------ update
void Flow::update(float dt, const Input& inRaw) {
    syncStatue();
#if BR3DS_DEV
    {   // dev: log any frame where one of the dealer's hands shows two hand models at once
        static std::string lastDup[2];
        for (int h = 0; h < 2; h++) {
            std::string dup;
            int n = 0;
            if (nHandParent_[h] >= 0 && table_->node(nHandParent_[h]).visible)
                for (int c : table_->node(nHandParent_[h]).children) {
                    const Node& cn = table_->node(c);
                    if (!cn.visible || std::strncmp(cn.name, "dealer hand", 11) != 0) continue;
                    // shown only if a mesh under it is (the cuffed hands' parent stays visible with both hands hidden)
                    std::vector<int> st{c};
                    bool shown = false;
                    while (!st.empty() && !shown) {
                        const Node& x = table_->node(st.back());
                        st.pop_back();
                        if (!x.visible || std::strcmp(x.name, "dealer handcuffs parent") == 0) continue;   // the cuffs, not a hand
                        if (x.mesh >= 0) shown = true;
                        for (int k : x.children) st.push_back(k);
                    }
                    if (shown) { n++; dup += std::string(" [") + cn.name + "]"; }
                }
            if (n < 2) dup.clear();
            if (dup != lastDup[h]) {
                if (!dup.empty()) at::log("HANDDUP %s:%s", h ? "right" : "left", dup.c_str());
                lastDup[h] = dup;
            }
        }
        // ...and across the two: the cuffed pair (under the left parent) with any other hand model shown
        static std::string lastPair;
        std::string pair;
        auto shownModel = [&](int root) {
            std::vector<int> st{root};
            while (!st.empty()) {
                int i = st.back();
                st.pop_back();
                const Node& x = table_->node(i);
                if (!x.visible || std::strcmp(x.name, "dealer handcuffs parent") == 0) continue;
                if (x.mesh >= 0) return true;
                for (int k : x.children) st.push_back(k);
            }
            return false;
        };
        bool cuffedShown = false;
        std::string others;
        for (int h = 0; h < 2; h++) {
            if (nHandParent_[h] < 0 || !table_->node(nHandParent_[h]).visible) continue;
            for (int c : table_->node(nHandParent_[h]).children) {
                const Node& cn = table_->node(c);
                if (std::strncmp(cn.name, "dealer hand", 11) != 0 || !shownModel(c)) continue;
                if (std::strcmp(cn.name, "dealer hand_handcuffed parent") == 0) cuffedShown = true;
                else others += std::string(" [") + cn.name + "]";
            }
        }
        if (cuffedShown && !others.empty()) pair = others;
        if (pair != lastPair) {
            if (!pair.empty()) at::log("HANDDUP cuffed pair with%s", pair.c_str());
            lastPair = pair;
        }
    }
#endif
    if (slowT_ >= 0.f) {
        slowT_ += dt * speed * timeScale_;   // Godot's process delta is itself scaled by time_scale
        float c = godotEase(clampf(slowT_ / 7.f, 0.f, 1.f), 0.4f);
        timeScale_ = 0.2f + 0.8f * c;
        slowPitch_ = 0.1f + 0.9f * c;
        if (slowT_ >= 7.f) { slowT_ = -1.f; timeScale_ = slowPitch_ = 1.f; }
    }
    dt *= speed * timeScale_;
    cam_.update(dt);
    {
        // SPLIT TABLE: on your turn, with the camera at your seat, the top screen moves over to the dealer's half;
        // it eases back as you act, so the item and shotgun animations start from the view they expect
        bool want = gfx::settings().dealerView && splitCamOk_ && prompt_ == Prompt::Turn && cam_.target() == "home" &&
                    !introCam_ && crtZoom_ < 0.001f && !blackout_;
        dealerViewK_ = clampf(dealerViewK_ + (want ? dt : -dt) / 0.45f, 0.f, 1.f);
    }
    if (indicatorT_ >= 0.f) {
        indicatorT_ += dt;
        while (indicatorDone_ < indicatorTotal_ && indicatorT_ >= 0.37f + 0.07f * indicatorDone_) {
            // soundArray_indicators: 0 blank, 1 live
            scriptSfx("shell spawner.speaker_audioIndicator", "shell spawner.soundArray_indicators", indicatorDone_ < indicatorLives_ ? 1 : 0);
            indicatorDone_++;
        }
        if (indicatorDone_ >= indicatorTotal_) indicatorT_ = -1.f;
    }
    if (musicResumeT_ >= 0.f && (musicResumeT_ -= dt) < 0.f) { musicResumeT_ = -1.f; loadTrackFadeIn(); }
    // double or nothing: the run's clock (RoundManager.initial_time, while the batches are played) and the count
    if (rules_.endless() && !donDoubling_ && !ending_) runTime_ += dt;
    if (donLerpT_ >= 0.f) {
        donLerpT_ += dt;
        float c = std::min(1.f, donLerpT_ / 3.08f);
        donShown_ = (int)(donStart_ + (donEnd_ - donStart_) * c);
        if (c >= 1.f) donLerpT_ = -1.f;
    }
    if (musicFadeT_ >= 0.f) {
        musicFadeT_ += dt;
        musicVol_ = std::min(1.f, musicFadeT_ / 5.f);
        if (musicVol_ >= 1.f) musicFadeT_ = -1.f;
    }

    Input in = inRaw;
    if (in.pick >= 0) {
        bool ok = false;
        switch (prompt_) {
        case Prompt::PlaceItem:
            ok = in.pick < kGridSlots && rules_.inventory(Side::Player).slots[in.pick].item == Item::None;
            break;
        case Prompt::Turn: ok = in.pick == kGridSlots || (in.pick < kGridSlots && rules_.canUse(in.pick)); break;
        case Prompt::ShootChoice: ok = in.pick <= 1; if (ok) shootCursor_ = in.pick; ok = false; break;
        case Prompt::Steal: ok = in.pick < kGridSlots && rules_.canSteal(in.pick); break;
        default: break;
        }
        if (ok) cursor_ = in.pick;
        else if (prompt_ != Prompt::ShootChoice && prompt_ != Prompt::Continue && prompt_ != Prompt::DoubleOrNothing &&
                 prompt_ != Prompt::PillChoice && prompt_ != Prompt::Door && prompt_ != Prompt::Crt) in.a = false;
    }
    if (prompt_ == Prompt::WaiverPickup && in.a) pickUpWaiver();
    if (prompt_ == Prompt::Door && pillsOffered()) {   // DOOR, PILLS, SCREEN
        if (in.pick >= 0 && in.pick <= 2) doorCursor_ = in.pick;
        if (in.left || in.up) doorCursor_ = std::max(0, doorCursor_ - 1);
        if (in.right || in.down) doorCursor_ = std::min(2, doorCursor_ + 1);
    }
    pillUi_ += (pillUiTo_ > pillUi_ ? 1.f : -1.f) * dt;   // anim_pills choice: modulate over 1 s
    pillUi_ = std::clamp(pillUi_, 0.f, 1.f);
    if (prompt_ == Prompt::Door && in.a) {
        if (pillsOffered() && doorCursor_ == 1) takePills();
        else if (pillsOffered() && doorCursor_ == 2) takeCrt();
        else introDoor();
    }
    if (ending_) updateEnding(dt, in);
    if (prompt_ == Prompt::Signature && in.key) signatureKey(in.key);
    switch (prompt_) {
    case Prompt::PlaceItem: {
        const Inventory& inv = rules_.inventory(Side::Player);
        auto step = [&](int d) {
            for (int k = 1; k <= kGridSlots; k++) {
                int c = (cursor_ + d * k + kGridSlots * 2) % kGridSlots;
                if (inv.slots[c].item == Item::None) { cursor_ = c; return; }
            }
        };
        if (in.right || in.down) step(1);
        if (in.left || in.up) step(-1);
        Item placing = held_;
        if (in.a && placing != Item::None && rules_.placeItem(cursor_)) {
            // PlaceDownItem: from where it is now to the slot (grid parent + the item's offset)
            Vec3 p0, r0;
            const ItemPlace& ip = layout_.items[0][(int)placing];
            p0 = inHand(ip); r0 = ip.inHandRot;
            if (move_.on) movePose(p0, r0);
            int g = nGrid_[0][cursor_];
            Vec3 p1 = (g >= 0 ? table_->node(g).pos : Vec3{}) + ip.offsetPos;
            Vec3 r1 = (g >= 0 ? table_->rotationDeg(g) : Vec3{}) + ip.offsetRot;
            move_ = ItemMove{true, placing, p0, r0, p1, r1, 0.f, 0.45f, cursor_};
            sfx("speaker parent/place down item");
            held_ = Item::None;
            rules_.takeEvents();
            prompt_ = Prompt::None;
            syncItemProps();
            seq_.wait(0.45f);
            seq_.call([this] { grabNextItem(); });
        }
        break;
    }
    case Prompt::Turn: {
        // cursor 0..7 = item slots, 8 = shotgun
        auto valid = [&](int c) { return c == kGridSlots || rules_.canUse(c); };
        auto step = [&](int d) {
            for (int k = 1; k <= kGridSlots + 1; k++) {
                int c = (cursor_ + d * k + (kGridSlots + 1) * 2) % (kGridSlots + 1);
                if (valid(c)) { cursor_ = c; return; }
            }
        };
        if (in.right || in.down) step(1);
        if (in.left || in.up) step(-1);
        if (in.a) {
            if (cursor_ == kGridSlots) {
                prompt_ = Prompt::None;
                seq_.call([this] { play(pShotgun_, "player grab shotgun"); });
                seq_.wait(0.5f);
                seq_.call([this] { prompt_ = Prompt::ShootChoice; shootCursor_ = 1; });
            } else if (rules_.canUse(cursor_)) {
                playerUse(cursor_, false);
            }
        }
        break;
    }
    case Prompt::ShootChoice:
        // DEALER lies across the table (the top of the bottom screen), YOU on your side (its foot)
        if (in.up) shootCursor_ = 1;
        if (in.down) shootCursor_ = 0;
        if (in.left || in.right) shootCursor_ ^= 1;
        if (in.a) playerShoot(shootCursor_ == 0 ? Target::Self : Target::Opponent);
        break;
    case Prompt::Steal: {
        stealTimer_ -= dt;
        auto step = [&](int d) {
            for (int k = 1; k <= kGridSlots; k++) {
                int c = (cursor_ + d * k + kGridSlots * 2) % kGridSlots;
                if (rules_.canSteal(c)) { cursor_ = c; return; }
            }
        };
        if (!rules_.canSteal(cursor_)) step(1);
        if (in.right || in.down) step(1);
        if (in.left || in.up) step(-1);
        if (in.a && rules_.canSteal(cursor_)) {
            playerUse(cursor_, true);
        } else if (stealTimer_ <= 0.f || in.b) {
            rules_.cancelSteal();
            take();
            prompt_ = Prompt::None;
            seq_.call([this] { camGo("home"); });
            seq_.wait(0.6f);
            seq_.call([this] { afterTurn(); });
        }
        break;
    }
    case Prompt::Crt:
        // CRT._unhandled_input: left / right page (the port has no window key), cancel leaves; or a key tapped
        if (in.a && in.pick >= 0 && in.pick <= 3) crtPress(in.pick);
        else if (in.left) crtPress(0);
        else if (in.right) crtPress(1);
        else if (in.b) crtPress(3);
        break;
    case Prompt::PillChoice:
        if (in.pick == 0 || in.pick == 1) pillCursor_ = in.pick;
        if (in.left || in.up) pillCursor_ = 0;
        if (in.right || in.down) pillCursor_ = 1;
        if (in.a) selectPill(pillCursor_ == 0);
        else if (in.b) selectPill(false);
        break;
    case Prompt::DoubleOrNothing:
        if (in.pick == 0 || in.pick == 1) donCursor_ = in.pick;
        if (in.left || in.up) donCursor_ = 0;
        if (in.right || in.down) donCursor_ = 1;
        if (in.a) donResponse(donCursor_ == 0);
        else if (in.b) donResponse(false);
        break;
    case Prompt::Continue:
        if (in.a && onContinue_) {
            prompt_ = Prompt::None;
            auto fn = onContinue_;
            onContinue_ = nullptr;
            fn();
        }
        break;
    default: break;
    }

    crtUpdate(dt);
    seq_.update(dt);
    updateBlinkers(dt);
    updateShakes(dt);
    updateHand(dt);
    updateCuffCheck(dt);
    updateEffects(dt);
    if (lift_.on) lift_.t += dt;
    if (move_.on) {
        move_.t += dt;
        if (move_.t >= move_.dur && move_.slot >= 0) move_.on = false;   // landed: drawn from the grid now
    }
    if (segmentAlpha_ != segmentTarget_) {
        float a = segmentAlpha_ < segmentTarget_ ? std::min(segmentTarget_, segmentAlpha_ + dt / 2.f) : segmentTarget_;
        setSegmentAlpha(a);
    }
    table_->update(dt);
    if (compStartPending_) {
        compStartPending_ = false;
        for (int c = 0; c < 4; c++) if (nComp_[c] >= 0) compStart_[c] = table_->node(nComp_[c]).world;
        clearRide_ = freezeItems_;
    }
    if (clearRide_) syncItemProps();   // the items riding the compartments down
    // shells and items sit on table nodes that move: keep their transforms in step
    syncItemProps();
    if (!shellOrder_.empty()) placeShellProps();
}

} // namespace br::game

// ------------------------------------------------------------------------------------------ the ending
namespace br::game {

namespace {
const char* kMachine = "briefcase machine parent";
const char* kHinge = "briefcase machine parent/Plane_005/briefcase parent in vehicle/briefcase hinge";
const char* kEndUi = "Camera/dialogue UI/ending ui/";
const char* kStatNode[6] = {"shots fired", "shells ejected", "doors kicked", "cigarettes smoked", "liters of beer drank", "cash"};
}  // namespace

// EndMainBatch, last batch: the counter dies with an error blip, the camera turns to the dealer's side, then
// BriefcaseMachine.MainRoutine: the machine's sound, its eyes for 1.28 s, then it rises onto the table and the
// view lerps down to the briefcase. The latches and the lid are yours to open.
void Flow::startEnding() {
    ending_ = true;
    endDone_ = endWaitKey_ = carScene_ = false;
    latches_ = 0;
    endBlack_ = -1.f; endBlackT_ = -1.f;
    typeT_ = anyKeyT_ = -1.f; typed_ = 0;
    unlockT_ = unlockFadeT_ = -1.f; unlockTyped_ = 0; unlockFade_ = 1.f;
    for (float& f : fireT_) f = -1.f;
    endAmbT_ = -1.f;
    // EndMainBatch (the blips were batchWon's): the camera to the dealer's side, 0.7 s, BriefcaseMachine.MainRoutine.
    // After double or nothing's NO the camera lerp and the routine start together (RoundManager.Response).
    seq_.call([this] {
        setCounterOn(false);
        // the dealer was shot off the table with the last shell: nothing of him is left where the machine rises
        play(pDealer_, "hide dealer");
        play(pDealerHands_, "hide hands");
        if (nHandL_ >= 0) table_->setVisible(nHandL_, false);
        if (nHandR_ >= 0) table_->setVisible(nHandR_, false);
        camGo("enemy");
    });
    if (!endlessEnding_) seq_.wait(0.7f);
    seq_.call([this] { sfx("speaker parent/briefcase machine_machine main"); });
    seq_.wait(0.42f);
    seq_.call([this] { setNodeVisible("briefcase machine eyes", true); });
    seq_.wait(1.28f);
    seq_.call([this] {
        setNodeVisible("briefcase machine eyes", false);
        setNodeVisible(kMachine, true);
        play(table_->player(std::string(kMachine) + "/briefcase machine animator"), "move to table");
    });
    seq_.wait(5.14f);
    seq_.call([this] { camGo("cash briefcase"); });
    seq_.wait(0.8f);
    seq_.call([this] { prompt_ = Prompt::Briefcase; });
}

// OpenLatch L, R (the lid only 0.3 s after both are up), then OpenLid -> BeginEnding
void Flow::openBriefcase() {
    if (latches_ < 2) {
        const bool left = latches_ == 0;
        sfx(left ? "speaker parent/briefcase machine_latch left" : "speaker parent/briefcase machine_latch right");
        play(table_->player(std::string(kHinge) + (left ? "/briefcase latch_left/animator_latch left" : "/briefcase latch_right/animator_latch right")),
             "raise");
        latches_++;
        if (latches_ == 2) {
            prompt_ = Prompt::None;
            seq_.wait(0.3f);
            seq_.call([this] { prompt_ = Prompt::Briefcase; });
        }
        return;
    }
    prompt_ = Prompt::None;
    play(table_->player(std::string(kHinge) + "/animator_lid"), "open");
    sfx("speaker parent/briefcase machine_lid");
    beginEndingScene();
}

// EndingManager.BeginEnding: the slow pan into the open case with the ending music; at 10.67 s the view snaps to
// black and the drive home is set up (SetupEnding); 1.2 s later it fades in over 6 s. 6 s after the fade starts
// CONGRATULATIONS types out, then the six labels load with a click each and fire one by one.
void Flow::beginEndingScene() {
    // the pan animates the Camera node: start it where the rig is
    if (nCamera_ >= 0) {
        gfx::CameraView v = cam_.view();
        table_->setPosition(nCamera_, v.world.origin());
        table_->setRotationDeg(nCamera_, cam_.current().rotDeg);
    }
    introCam_ = true;
    play(table_->player("standalone managers/ending manager/animator_camera briefcase pan"), "pan to brief");
    musicOn_ = false;
    hush();
    sfx("speaker parent/speaker_main music ending");
    endAmbT_ = 0.f;
    seq_.wait(10.67f);
    seq_.call([this] {
        endBlack_ = 1.f; endBlackT_ = -1.f;   // "snap"
    });
    seq_.wait(0.1f);
    seq_.call([this] {
        // SetupEnding: the car and the street come on, the grade goes bright (5.68 / 1.3 / 0.26), fov 60
        setNodeVisible("player vehicle backdrop parent", true);
        setNodeVisible("player vehicle parent", true);
        setNodeVisible(kMachine, false);
        table_->envBrightness = 5.68f;
        table_->envContrast = 1.3f;
        table_->envSaturation = 0.26f;
        if (nCamera_ >= 0) table_->node(nCamera_).fov = 60.f;
        play(table_->player("player vehicle parent/animator_street lights"), "looping");
        play(table_->player("player vehicle backdrop parent/animator_vehicle backdrop"), "loop exterior");
        play(table_->player("player vehicle parent/animator_camera in car"), "camera loop car");
        carScene_ = true;
        // FinalScore: 70000, less 220 a cigarette and 1.5 a millilitre of beer, and 1000 a door if you kicked
        // more than two
        const Text& tx = text_;
        int cash = 70000 - stats_.cigs * 220 - (int)(stats_.beerMl * 1.5f);
        if (stats_.doors > 2) cash -= stats_.doors * 1000;
        cash = std::max(0, cash);
        if (endlessEnding_) cash = donEnd_;   // EndingManager.endless_overwriting: the double or nothing score
        // EndingManager.IncrementGlobalStats: this run added to the lifetime totals the bathroom CRT shows (the
        // original adds the cigarettes to the previous doors kicked: the cigarettes are added to the cigarettes here)
        {
            int v[7];
            readLifetimeStats(v);
            v[0] += stats_.shots; v[1] += stats_.ejected; v[2] += stats_.doors; v[3] += stats_.cigs;
            v[4] += endlessEnding_ ? donRounds_ : 0; v[5] += stats_.beerMl; v[6] += cash;
            writeLifetimeStats(v);
        }
        char b[96];
        auto line = [&](int i, const char* key, int v) {
            // v2.2.0: the figures in a column of their own, dots up to it (v1.2.0's text brought its own dots)
            std::string s = tx(key);
            while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
            endLine_[i] = s + " ";
            endStat_[i] = std::to_string(v);
        };
        if (endlessEnding_) line(0, "ROUNDS BEAT", donRounds_);
        else line(0, "SHOTS FIRED", stats_.shots);
        line(1, "SHELLS EJECTED", stats_.ejected);
        line(2, "DOORS KICKED", stats_.doors);
        line(3, "CIGS SMOKED", stats_.cigs);
        line(4, "ML DRANK", stats_.beerMl);
        std::snprintf(b, sizeof b, "%s %d $", tx("TOTAL CASH").c_str(), cash);
        endLine_[5] = b;
        std::string fmt = tx("CONGRATULATIONS");
        size_t p = fmt.find("%s");
        endLine_[6] = p == std::string::npos ? fmt : fmt.substr(0, p) + name_ + fmt.substr(p + 2);
        for (char& c : endLine_[6]) c = (char)std::toupper((unsigned char)c);
    });
    seq_.wait(1.2f - 0.1f);   // BeginEnding: 1.2 s from the snap (SetupEnding's 0.1 s runs beside it, not before it)
    seq_.call([this] { endFade(1.f, 0.f, 6.f); });
    seq_.wait(6.f);
    seq_.call([this] { endT_ = 0.f; typeT_ = 0.f; typed_ = 0; });   // the wobble starts with the text
    seq_.wait(2.f);
    for (int i = 0; i < 6; i++) {
        seq_.call([this] { sfx("speaker parent/load shell_ending", 0.95f + 0.05f * blinkRand(0.f, 1.f)); });
        seq_.wait(0.15f);
    }
    seq_.wait(0.5f);
    for (int i = 0; i < 6; i++) {
        if (i == 5) seq_.wait(0.4f);
        seq_.call([this, i] {
            std::string sp = std::string(kEndUi) + kStatNode[i] + "/gunshot_live ending";
            sfx(sp.c_str(), i == 5 ? 0.15f : 0.95f + 0.05f * blinkRand(0.f, 1.f));
            fireT_[i] = 0.f;
        });
        seq_.wait(0.33f);
    }
    seq_.wait(3.f);
    seq_.call([this] { anyKeyT_ = 0.f; });
    seq_.wait(0.8f);
    seq_.call([this] { endWaitKey_ = true; });
}

void Flow::updateEnding(float dt, const Input& in) {
    if (prompt_ == Prompt::Briefcase && in.a) openBriefcase();
    if (endBlackT_ >= 0.f) {
        endBlackT_ += dt;
        float k = std::min(1.f, endBlackT_ / endBlackDur_);
        endBlack_ = endBlackFrom_ + (endBlackTo_ - endBlackFrom_) * k;
        if (k >= 1.f) endBlackT_ = -1.f;
    }
    endT_ += dt;
    if (typeT_ >= 0.f) {
        // DialogueEnding: one character every 0.08 s with a click at 0.8..1 pitch
        typeT_ += dt;
        while (typed_ < (int)endLine_[6].size() && typeT_ >= 0.08f * typed_) {
            typed_++;
            sfx("speaker parent/dialogue click ending", 0.8f + 0.2f * blinkRand(0.f, 1.f), layout_.snd("dialogue manager_ending.soundArray_clicks"));
        }
    }
    if (unlockT_ >= 0.f) {
        // DialogueEnding with overriding: a character every 0.08 s, its click pitched down to 0.2..0.4
        unlockT_ += dt;
        const int n = (int)text_("DOUBLE UNLOCK").size();
        while (unlockTyped_ < n && unlockT_ >= 0.08f * unlockTyped_) {
            unlockTyped_++;
            sfx("speaker parent/dialogue click ending", 0.2f + 0.2f * blinkRand(0.f, 1.f), layout_.snd("dialogue manager_ending.soundArray_clicks"));
        }
    }
    if (unlockFadeT_ >= 0.f) {   // anim unlock "fade": self_modulate alpha 1 -> 0 over 1 s
        unlockFadeT_ += dt;
        unlockFade_ = std::max(0.f, 1.f - unlockFadeT_);
    }
    for (float& f : fireT_) if (f >= 0.f) f += dt;
    if (anyKeyT_ >= 0.f) anyKeyT_ += dt;
    if (endAmbT_ >= 0.f && (endAmbT_ += dt) >= 55.f) {   // AmbienceFade: snapped silent, played, faded in over 8 s
        endAmbT_ = -1.f;
        sfxFade("speaker parent/car drive ambience", 1.f, 8.f);
    }
    if (endWaitKey_ && (in.a || in.b || in.x || in.y || in.l || in.r || in.start || in.select || in.up || in.down || in.left || in.right ||
                        in.pick >= 0)) {
        // ExitGame: fade to black over 3 s with the music, then the menu 4 s on
        endWaitKey_ = false;
        // (the music's SpeakerController fades 3 s, the ambience's set to 3 s too; isActive off: no ambience after)
        endFade(0.f, 1.f, 3.f);
        endAmbT_ = -1.f;
        sfxFade("speaker parent/speaker_main music ending", 0.f, 3.f);
        sfxFade("speaker parent/car drive ambience", 0.f, 3.f);
        seq_.wait(4.f);
        // EndingManager.ExitGame: the first main-game ending unlocks double or nothing (Unlocker.UnlockRoutine): its
        // save file, then 1 s on "DOUBLE OR NOTHING" UNLOCKED typed on the black with low clicks, 4 s, a 1 s fade
        bool first = false;
        if (!endlessEnding_) {
            FILE* f = std::fopen("sdmc:/br3ds/pills.dat", "rb");
            first = !f;
            if (f) std::fclose(f);
        }
        if (first) {
            seq_.call([] {
                mkdir("sdmc:/br3ds", 0777);
                if (FILE* f = std::fopen("sdmc:/br3ds/pills.dat", "wb")) { std::fputs("0\n", f); std::fclose(f); }
            });
            seq_.wait(1.f);
            seq_.call([this] { unlockT_ = 0.f; unlockTyped_ = 0; unlockFade_ = 1.f; });
            seq_.wait(4.f);
            seq_.call([this] { unlockFadeT_ = 0.f; });
            seq_.wait(1.f);
        }
        seq_.call([this] { endDone_ = true; });
    }
}

// The ending UI as the original lays it out (ending ui, 19 px up): the receipt font at 56 px, black shadows at
// (-3, 3). The stats fire in from 2x (TextFire: max scale back to the label's own over 1 s, eased 0.4; the cash
// over 5 s); CONGRATULATIONS and the cash wobble (rotation keys, 1.5 s and 1.4 s loops); PRESS ANY KEY flickers
// over 2 s.
void Flow::endingTexts(std::vector<gfx::Text2D>& out) const {
    if (!ending_ || !carScene_) return;
    // 1.5x the original's sizes: at 400x240 its 56 px receipt text is barely 9 px tall; the stat lines are
    // spaced to match and the cash sits below them
    const float big = 1.5f;
    auto wob = [](float t, float len, float a, float b) {
        float h = 0.7f;
        t = std::fmod(t, len);
        float k = t < h ? t / h : (t - h) / (len - h);
        return t < h ? a + (b - a) * k : b + (a - b) * k;
    };
    if (typeT_ >= 0.f) {
        gfx::Text2D T;
        T.x = -216.f; T.y = 41.f - 19.f; T.sx = 0.379218f; T.sy = 0.794283f;
        T.pivotX = 415.76f; T.pivotY = 35.99f;
        T.rot = wob(endT_, 1.5f, -0.0466471f, 0.0733204f);
        std::snprintf(T.s, sizeof T.s, "%s", endLine_[6].c_str());
        T.chars = typed_;
        T.px *= big;
        out.push_back(T);
    }
    for (int i = 0; i < 6; i++) {
        if (fireT_[i] < 0.f) continue;
        gfx::Text2D T;
        const bool cash = i == 5;
        float ox = cash ? 0.34f : 0.314944f, oy = cash ? 0.608564f : 0.401153f;
        float mx = cash ? 0.834f : 0.634f, my = cash ? 1.11f : 0.91f, dur = cash ? 5.f : 1.f;
        float c = godotEase(std::min(1.f, fireT_[i] / dur), 0.4f);
        T.sx = mx + (ox - mx) * c;
        T.sy = my + (oy - my) * c;
        if (cash) {
            T.x = -255.f; T.y = 125.f + 36.f * 5 + 14.f - 19.f - 30.f; T.pivotX = 449.855f; T.pivotY = 40.53f;
            T.rot = wob(endT_, 1.4f, 0.0324965f, -0.00463545f);
        } else {
            T.x = 42.f; T.y = 125.f + 36.f * i - 19.f;
            T.dotsTo = 1149.f * big;   // the label's width; the figure starts 1159 along
            std::snprintf(T.tail, sizeof T.tail, "%s", endStat_[i].c_str());
        }
        T.px *= big;
        std::snprintf(T.s, sizeof T.s, "%s", endLine_[i].c_str());
        out.push_back(T);
    }
    if (unlockT_ >= 0.f && unlockFade_ > 0.f) {
        // the "double or nothing unlocked" Label: the whole 960 x 541 view, centred, in the receipt font (18 px,
        // at twice that here to read at 400 x 240), over the black
        gfx::Text2D T;
        T.px = 36.f;
        T.x = 480.f;
        T.y = 270.f - T.px * 0.6f;
        T.center = true;
        T.overBlack = true;
        T.shadow = false;
        T.chars = unlockTyped_;
        T.color = ((uint32_t)(unlockFade_ * 255.f) << 24) | 0xFFFFFFu;
        std::snprintf(T.s, sizeof T.s, "%s", text_("DOUBLE UNLOCK").c_str());
        out.push_back(T);
    }
    if (anyKeyT_ >= 0.f) {
        gfx::Text2D T;
        T.x = 47.f; T.y = 497.f - 10.f; T.sx = 0.230838f; T.sy = 0.321989f;
        T.px *= big;
        float t = std::fmod(anyKeyT_, 2.f);
        float a = t < 1.f ? t : 2.f - t;
        T.color = ((uint32_t)(a * 255.f) << 24) | 0xFFFFFFu;
        std::snprintf(T.s, sizeof T.s, "%s", text_("PRESS ANY KEY").c_str());
        out.push_back(T);
    }
}

void Flow::devDouble() {
    seq_.clear();
    prompt_ = Prompt::None;
    startDoubleOrNothing();
}

// RoundManager.EndMainBatch (the third endless batch) and BeginScoreLerp: the counter shuts down with the error
// blip, the music ends; 0.4 s on the slot machine runs and the camera turns to the machine ("yes no"). 1.1 s later
// the score shows on the counter, 0.5 s after that it counts from the last score to the new one (3.08 s): the
// first time 70000 less 40000 per ten minutes played (at least 10), after a YES double the last. 0.46 s on the
// score gives way to DOUBLE OR NOTHING?, the machine rises ("show", with its sound) and 1.5 s later the keys take
// a choice.
void Flow::startDoubleOrNothing() {
    seq_.call([this] {
        setCounterOn(false);
        sfx("player defib device parent/speaker_blip error");
        endTrack();
    });
    seq_.wait(0.4f);
    seq_.call([this] {
        donStart_ = donPrev_;
        if (!donDoubling_) {
            donEnd_ = std::max(10, 70000 - (int)(runTime_ / 600.f * 40000.f));
        } else {
            donEnd_ = donPrev_ * 2;
        }
        donPrev_ = donEnd_;
        donRounds_++;
        donDoubling_ = true;
        sfx("speaker parent/slot machine");
        camGo("yes no");
    });
    seq_.wait(1.1f);
    seq_.call([this] { donShown_ = donStart_; donScoreOn_ = true; });
    seq_.wait(0.5f);
    seq_.call([this] { donLerpT_ = 0.f; });
    seq_.wait(3.08f + 0.46f);
    seq_.call([this] {
        donScoreOn_ = false;
        donTextOn_ = true;
        play(pDonMachine_, "show");
        sfx("speaker parent/speaker_double or show");
    });
    seq_.wait(1.5f);
    seq_.call([this] { donCursor_ = 0; prompt_ = Prompt::DoubleOrNothing; });
}

// RoundManager.Response: the key pressed (its animation and click), 0.4 s the machine sinks ("hide"), 0.4 s the
// slot machine stops; 0.7 s on NO takes the money (the ending, the score as the cash and ROUNDS BEAT), YES plays
// the three batches again for double.
void Flow::donResponse(bool yes) {
    prompt_ = Prompt::None;
    donTextOn_ = false;
    play(pDonKey_[yes ? 0 : 1], "press");
    sfx("signature machine2/speaker_double or key press");
    seq_.wait(0.4f);
    seq_.call([this] { play(pDonMachine_, "hide"); sfx("speaker parent/speaker_double or hide"); });
    seq_.wait(0.4f);
    seq_.call([this] { sfxStop("speaker parent/slot machine"); });
    seq_.wait(0.7f);
    if (!yes) {
        seq_.call([this] {
            endlessEnding_ = true;
            startEnding();
        });
        return;
    }
    // as between batches (batchWon): a sawn barrel grows back first, and nobody is still cuffed
    seq_.call([this] {
        if (!sawnShown_) return;
        regrowPending_ = true;
        queueRegrow();
    });
    seq_.call([this] {
        for (int s2 = 0; s2 < 2; s2++) frozenInv_[s2] = rules_.inventory((Side)s2);
        bool any = false;
        for (int s2 = 0; s2 < 2; s2++) for (const Slot& sl : frozenInv_[s2].slots) any |= sl.item != Item::None;
        clearItems_ = freezeItems_ = any;
        rules_.restartBatches();
        take();
        syncItemProps();
        resetDealerHands();
        if (nCuffBar_ >= 0) table_->setVisible(nCuffBar_, false);
        play(pCuffBar_, "RESET");
        musicResumeT_ = 2.f;
        batchIntro();
    });
}

void Flow::devEnding() {
    seq_.clear();
    prompt_ = Prompt::None;
    startEnding();
}

// ------------------------------------------------------------------------------- the bathroom CRT
// The lifetime stats (EndingManager's player stats save): shots fired, shells ejected, doors kicked, cigarettes,
// rounds beat, ml drank, total cash; one line of numbers in sdmc:/br3ds/playerstats.dat.
void readLifetimeStats(int v[7]) {
    for (int i = 0; i < 7; i++) v[i] = 0;
    if (FILE* f = std::fopen("sdmc:/br3ds/playerstats.dat", "rb")) {
        if (std::fscanf(f, "%d %d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) != 7)
            for (int i = 0; i < 7; i++) v[i] = 0;
        std::fclose(f);
    }
}

void writeLifetimeStats(const int v[7]) {
    mkdir("sdmc:/br3ds", 0777);
    if (FILE* f = std::fopen("sdmc:/br3ds/playerstats.dat", "wb")) {
        std::fprintf(f, "%d %d %d %d %d %d %d\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
        std::fclose(f);
    }
}

// CRT.SetCRT: the wall with the hole and the terminal in it (the plain wall's own mesh off, its mirror and taps
// swapped for the broken ones, the screen's light mask on), or the plain bathroom
void Flow::setCrt(bool hole) {
    if (nRestroom_ >= 0) table_->node(nRestroom_).layers = hole ? 0u : 1u;
    if (nCrtWall_ >= 0) table_->setVisible(nCrtWall_, hole);
    for (int n : crtNormal_) if (n >= 0) table_->setVisible(n, !hole);
    for (int n : crtBroken_) if (n >= 0) table_->setVisible(n, hole);
    if (nCrtMask_ >= 0) table_->setVisible(nCrtMask_, hole);
}

void Flow::crtSetPart(int i, const std::string& s) {
    for (LabelText& l : crtLabels_) if (l.node == nCrtPart_[i]) { l.text = s; return; }
    crtLabels_.push_back({nCrtPart_[i], s});
}

// IntroManager.Interaction_CRT and CRT.Bootup: the walk up to the wall (camera check crt), the boot loop 2.04 s
// in; at 2.6 s the boot text types out line by line with a beep each, the partitions count down, the VOLTA logo
// shows with its melody, the icons fade in and the stats lines come up one by one; then the keys work.
void Flow::takeCrt() {
    prompt_ = Prompt::None;
    play(pPillFlicker_, "RESET");
    sfx("speaker parent/crt_player walk");
    play(pIntro_, "camera check crt");
    seq_.wait(2.04f);
    seq_.call([this] { sfx("speaker parent/crt_bootup loop"); });
    seq_.wait(0.56f);
    seq_.call([this] {
        crtOn_ = true;
        // the stats window, the numbers from the lifetime file (LeaderboardManager.UpdateStats)
        crtWindow_ = 3;
        crtCycleWindow();
        int v[7];
        readLifetimeStats(v);
        for (int i = 0; i < 7; i++) {
            if (nCrtValue_[i] < 0) continue;
            bool found = false;
            for (LabelText& l : crtLabels_) if (l.node == nCrtValue_[i]) { l.text = std::to_string(v[i]); found = true; }
            if (!found) crtLabels_.push_back({nCrtValue_[i], std::to_string(v[i])});
        }
    });
    for (int n : crtBoot_) {
        seq_.call([this, n] { if (n >= 0) table_->setVisible(n, true); });
        seq_.wait(0.07f);
        seq_.call([this] { sfx("speaker parent/crt_nav beep", 1.f); });
    }
    seq_.wait(0.1f);
    for (int i = 0; i < 6; i++) {
        seq_.call([this, i] {   // PartitionBranch.Loop(true): every digit 9, rolling down to 0 at random
            for (int d = 0; d < 8; d++) crtNums_[i][d] = 9;
            crtPartLoop_[i] = true;
            crtPartT_[i] = 0.f;
        });
        seq_.wait(0.04f);
        seq_.call([this] { sfx("speaker parent/crt_nav beep", 0.1f); });
    }
    seq_.wait(1.f);
    seq_.call([this] { for (bool& l : crtPartLoop_) l = false; });
    seq_.wait(1.f);
    seq_.call([this] { for (int n : crtBoot_) if (n >= 0) table_->setVisible(n, false); });
    seq_.wait(0.2f);
    seq_.call([this] { sfx("speaker parent/crt_volta melody", 2.f); });
    for (int n : crtLogo_) {
        seq_.call([this, n] { if (n >= 0) table_->setVisible(n, true); });
        seq_.wait(0.07f);
    }
    seq_.wait(2.f);
    seq_.call([this] {
        for (int n : crtLogo_) if (n >= 0) table_->setVisible(n, false);
        sfxStop("speaker parent/crt_volta melody");
        sfx("speaker parent/crt_volta melody hide");
    });
    seq_.wait(0.5f);
    seq_.call([this] { play(pCrtIconFade_, "fade in"); });
    seq_.wait(0.5f);
    for (int n : crtStats_) {
        seq_.call([this, n] { if (n >= 0) table_->setVisible(n, true); });
        seq_.wait(0.07f);
        seq_.call([this] { sfx("speaker parent/crt_nav beep", 0.5f); });
    }
    seq_.wait(0.3f);
    seq_.call([this] { crtViewing_ = true; prompt_ = Prompt::Crt; });
}

// CRT.Interaction: the key clicks (pitch 0.8 .. 1) and dips (CrtButton.Press); WINDOW cycles, EXIT leaves; the
// arrows only page the online leaderboards
void Flow::crtPress(int k) {
    if (!crtViewing_ || crtKeyT_[k] >= 0.f) return;   // CrtButton: its interaction is off while it moves
    sfx("speaker parent/crt_button press", 0.8f + (rand() % 201) / 1000.f);
    crtKeyT_[k] = 0.f;
    crtFlash_[k] = 1.f;
    if (k == 2) {
        crtWindow_ = (crtWindow_ + 1) % 4;
        crtCycleWindow();
    } else if (k == 3) {
        crtExit();
    }
}

// CRT.CycleWindow: the icon of the window lit; window 3 is the player stats, 0..2 the Steam leaderboards (top,
// global overview, friends), which show NO CONNECTION here as the original does offline
void Flow::crtCycleWindow() {
    for (const Layout::CrtIcon& ic : layout_.crtIcons) {
        int n = table_->find(ic.mesh);
        if (n < 0 || table_->node(n).matOverride < 0) continue;
        table_->materials()[table_->node(n).matOverride].albedoTexOverride = ic.index == crtWindow_ ? ic.active : ic.inactive;
    }
    bool stats = crtWindow_ == 3;
    if (nCrtStatsParent_ >= 0) table_->setVisible(nCrtStatsParent_, stats);
    if (nCrtBoardParent_ >= 0) table_->setVisible(nCrtBoardParent_, false);   // its entries are empty offline
    if (nCrtNoCon_ >= 0) table_->setVisible(nCrtNoCon_, !stats);
}

// CRT.Interaction "exit": LeaderboardManager.TurnOffDisplay (the boot loop stops, the shut-down sound, the boot text
// cleared), then IntroManager.RevertCRT: the brightness fades out, 2.05 s back to the idle bathroom, fades in, and
// 0.6 s later the door prompt again
void Flow::crtExit() {
    crtViewing_ = crtOn_ = false;
    prompt_ = Prompt::None;
    sfxStop("speaker parent/crt_bootup loop");
    sfx("speaker parent/crt_shut down");
    if (nCrtNoCon_ >= 0) table_->setVisible(nCrtNoCon_, false);
    for (int n : crtBoot_) if (n >= 0) table_->setVisible(n, false);
    for (int n : crtLogo_) if (n >= 0) table_->setVisible(n, false);
    for (int i = 0; i < 6; i++) {   // PartitionBranch.ResetPartition
        crtPartLoop_[i] = false;
        crtSetPart(i, "  '   '   '   '   '   '   '  ");
    }
    seq_.wait(0.3f);
    seq_.call([this] { ppFrom_ = 1.f; ppTo_ = 0.01f / 1.49f; ppT_ = 0.f; });
    seq_.wait(2.05f);
    seq_.call([this] {
        play(pIntro_, "camera idle bathroom");
        ppFrom_ = 0.01f / 1.49f; ppTo_ = 1.f; ppT_ = 0.f;
        play(pPillFlicker_, "flicker pill");
    });
    seq_.wait(0.6f);
    seq_.call([this] { doorCursor_ = 0; prompt_ = Prompt::Door; });
}

void Flow::crtUpdate(float dt) {
    crtZoom_ = std::clamp(crtZoom_ + (crtOn_ ? dt : -dt) / 0.8f, 0.f, 1.f);
    // CrtButton.Press: down 1.88 -> 1.737 over 0.06 s, back up over 0.06 s
    for (int k = 0; k < 4; k++) {
        crtFlash_[k] = std::max(0.f, crtFlash_[k] - dt * 4.f);
        if (crtKeyT_[k] < 0.f || nCrtKey_[k] < 0) continue;
        crtKeyT_[k] += dt;
        float t = crtKeyT_[k], c = t < 0.06f ? t / 0.06f : 1.f - std::min(1.f, (t - 0.06f) / 0.06f);
        Vec3 p = table_->node(nCrtKey_[k]).pos;
        p.y = 1.88f + (1.737f - 1.88f) * c;
        table_->setPosition(nCrtKey_[k], p);
        if (t >= 0.12f) crtKeyT_[k] = -1.f;
    }
    // PartitionBranch.LoopPartitions: every 0.1 s the digits not yet 0 roll again, with a click; done at all 0
    for (int i = 0; i < 6; i++) {
        if (!crtPartLoop_[i]) continue;
        crtPartT_[i] -= dt;
        if (crtPartT_[i] > 0.f) continue;
        crtPartT_[i] += 0.1f;
        std::string s;
        bool done = true;
        for (int d = 0; d < 8; d++) {
            if (crtNums_[i][d] != 0) crtNums_[i][d] = rand() % 10;
            if (crtNums_[i][d] != 0) done = false;
            if (d) s += " ' ";
            s += (char)('0' + crtNums_[i][d]);
        }
        crtSetPart(i, s);
        if (nCrtPart_[i] >= 0) {
            std::string sp = table_->pathOf(nCrtPart_[i]) + "/speaker_partition";
            sfx(sp.c_str(), 0.9f + (rand() % 201) / 1000.f);
        }
        if (done) crtPartLoop_[i] = false;
    }
}

}  // namespace br::game
