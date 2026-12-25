#include "engine/scene.h"

#include "engine/busy.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace br {

using namespace fmt;

namespace {

inline float asF(uint32_t w) { float f; std::memcpy(&f, &w, 4); return f; }
inline int32_t asI(uint32_t w) { return (int32_t)w; }

int valueWidth(uint16_t vk) {
    switch (vk) {
        case VK_VEC2: return 2;
        case VK_VEC3: return 3;
        case VK_QUAT:
        case VK_COLOR: return 4;
        default: return 1;
    }
}

// Godot's cubic interpolation between two keys of an animation (Math::cubic_interpolate_in_time, Barry-Goldman): the
// keys around them, with their times counted from `a`'s.
float cubicInTime(float a, float b, float pre, float post, float w, float bT, float preT, float postT) {
    const float t = bT * w;
    const float a1 = lerpf(pre, a, preT == 0.f ? 0.f : (t - preT) / -preT);
    const float a2 = lerpf(a, b, bT == 0.f ? 0.5f : t / bT);
    const float a3 = lerpf(b, post, postT == bT ? 1.f : (t - bT) / (postT - bT));
    const float b1 = lerpf(a1, a2, bT == preT ? 0.f : (t - preT) / (bT - preT));
    const float b2 = lerpf(a2, a3, postT == 0.f ? 1.f : t / postT);
    return lerpf(b1, b2, bT == 0.f ? 0.5f : t / bT);
}

// Decompose an affine matrix into Godot-style position / euler YXZ / scale.
void decompose(const Mat34& m, Vec3& pos, Vec3& rot, Vec3& scl) {
    pos = m.origin();
    Vec3 c0 = m.col(0), c1 = m.col(1), c2 = m.col(2);
    float sx = length(c0), sy = length(c1), sz = length(c2);
    float det = dot(c0, cross(c1, c2));
    if (det < 0) sx = -sx;
    if (std::fabs(sx) < 1e-8f) sx = 1e-8f;
    if (std::fabs(sy) < 1e-8f) sy = 1e-8f;
    if (std::fabs(sz) < 1e-8f) sz = 1e-8f;
    scl = {sx, sy, sz};
    float r[3][3];
    for (int i = 0; i < 3; i++) {
        r[i][0] = m.m[i][0] / sx;
        r[i][1] = m.m[i][1] / sy;
        r[i][2] = m.m[i][2] / sz;
    }
    float m12 = r[1][2];
    if (m12 < 0.9999999f) {
        if (m12 > -0.9999999f) {
            rot = {std::asin(-m12), std::atan2(r[0][2], r[2][2]), std::atan2(r[1][0], r[1][1])};
        } else {
            rot = {kPi / 2, std::atan2(r[0][1], r[0][0]), 0};
        }
    } else {
        rot = {-kPi / 2, -std::atan2(r[0][1], r[0][0]), 0};
    }
}

}  // namespace

void (*Scene::onDestroy)(const Scene*) = nullptr;

Scene::~Scene() {
    if (onDestroy) onDestroy(this);
}

Scene::Data::~Data() {
    std::free(bytes);
    if (verts) gpuFree(verts);
    if (indices) gpuFree(indices);
}

bool Scene::loadShared(const Scene& from) {
    if (!from.shared_) return false;
    shared_ = from.shared_;
    name_ = from.name_;
    build();
    return true;
}

bool Scene::load(const char* path, std::string* err) {
    busy();
    auto fail = [&](const char* m) {
        if (err) *err = std::string(m) + ": " + path;
        return false;
    };
    FILE* f = std::fopen(path, "rb");
    if (!f) return fail("cannot open");
    std::fseek(f, 0, SEEK_END);
    size_t fileSize = (size_t)std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    Header h;
    if (fileSize < sizeof(Header) || std::fread(&h, 1, sizeof h, f) != sizeof h) { std::fclose(f); return fail("short read"); }
    if (std::memcmp(h.magic, "BRSC", 4) != 0) { std::fclose(f); return fail("bad magic"); }
    if (h.version != kVersion) { std::fclose(f); return fail("version mismatch (re-run make assets)"); }
    // The vertices and indices go straight to GPU memory: the heap keeps everything else. The packer writes them
    // as the file's last blocks but the skin attributes; those come up to where the vertices began. (Another layout:
    // the whole file is read and they are copied, as before.)
    shared_ = std::make_shared<Data>();
    vsize_ = shared_->vsize = h.verts.count;
    isize_ = shared_->isize = h.indices.count;
    vblob_ = shared_->verts = (uint8_t*)gpuAlloc(vsize_ ? vsize_ : 16);
    iblob_ = shared_->indices = (uint8_t*)gpuAlloc(isize_ ? isize_ : 16);
    if (!vblob_ || !iblob_) { std::fclose(f); return fail("out of GPU memory"); }
    // (in that order, each after the last with at most alignment padding between, the skin attributes ending the file;
    // every other block starts before the vertices)
    bool split = h.indices.offset >= h.verts.offset + h.verts.count && h.indices.offset <= h.verts.offset + h.verts.count + 16 &&
                 h.skinAttr.offset >= h.indices.offset + h.indices.count && h.skinAttr.offset <= h.indices.offset + h.indices.count + 16 &&
                 (size_t)h.skinAttr.offset + h.skinAttr.count == fileSize;
    for (const Section* o : {&h.strings, &h.nodes, &h.meshes, &h.surfaces, &h.materials, &h.players, &h.anims, &h.tracks, &h.skins, &h.pool})
        if (o->offset >= h.verts.offset) split = false;
    size_ = split ? (size_t)h.verts.offset + h.skinAttr.count : fileSize;
    shared_->size = size_;
    data_ = shared_->bytes = (uint8_t*)std::malloc(size_ ? size_ : 16);
    if (!data_) { std::fclose(f); return fail("out of memory"); }
    std::fseek(f, 0, SEEK_SET);
    bool okRead;
    if (split) {
        okRead = std::fread(data_, 1, h.verts.offset, f) == h.verts.offset &&
                 std::fread(vblob_, 1, vsize_, f) == vsize_ &&
                 std::fseek(f, h.indices.offset, SEEK_SET) == 0 && std::fread(iblob_, 1, isize_, f) == isize_ &&
                 std::fseek(f, h.skinAttr.offset, SEEK_SET) == 0 &&
                 std::fread(data_ + h.verts.offset, 1, h.skinAttr.count, f) == h.skinAttr.count;
        ((Header*)data_)->skinAttr.offset = h.verts.offset;   // where they now are in data_
    } else {
        okRead = std::fread(data_, 1, size_, f) == size_;
        if (okRead) {
            std::memcpy(vblob_, data_ + h.verts.offset, vsize_);
            std::memcpy(iblob_, data_ + h.indices.offset, isize_);
        }
    }
    std::fclose(f);
    if (!okRead) return fail("short read");
    name_ = path;
    build();
    return true;
}

void Scene::build() {
    data_ = shared_->bytes; size_ = shared_->size;
    vblob_ = shared_->verts; vsize_ = shared_->vsize;
    iblob_ = shared_->indices; isize_ = shared_->isize;
    hdr_ = (const Header*)data_;

    strCount_ = hdr_->strings.count;
    strOffs_ = (const uint32_t*)(data_ + hdr_->strings.offset);
    strBase_ = (const char*)(strOffs_ + strCount_);
    pool_ = (const uint32_t*)(data_ + hdr_->pool.offset);

    const uint8_t* sattr = data_ + hdr_->skinAttr.offset;

    // materials
    const MaterialRec* mr = (const MaterialRec*)(data_ + hdr_->materials.offset);
    materials_.resize(hdr_->materials.count);
    for (uint32_t i = 0; i < hdr_->materials.count; i++) {
        Material& m = materials_[i];
        m.rec = &mr[i];
        m.name = str(mr[i].name);
        m.flags = mr[i].flags;
        m.albedo = {mr[i].albedo[0], mr[i].albedo[1], mr[i].albedo[2], mr[i].albedo[3]};
        m.albedoTex = mr[i].albedoTex;
        m.emissionTex = mr[i].emissionTex;
        m.emission = {mr[i].emission[0], mr[i].emission[1], mr[i].emission[2]};
        m.emissionEnergy = mr[i].emissionEnergy;
        m.uvScale[0] = mr[i].uvScale[0];
        m.uvScale[1] = mr[i].uvScale[1];
        m.uvOffset[0] = mr[i].uvOffset[0];
        m.uvOffset[1] = mr[i].uvOffset[1];
        m.scissor = mr[i].scissor;
        m.priority = mr[i].priority;
        m.nextPass = mr[i].nextPass;
    }
    // surfaces & meshes
    const SurfaceRec* sr = (const SurfaceRec*)(data_ + hdr_->surfaces.offset);
    surfaces_.resize(hdr_->surfaces.count);
    for (uint32_t i = 0; i < hdr_->surfaces.count; i++) {
        Surface& s = surfaces_[i];
        s.rec = &sr[i];
        s.material = sr[i].material;
        s.verts = (const Vertex*)(vblob_ + sr[i].vtxOffset);
        s.indices = (const uint16_t*)(iblob_ + sr[i].idxOffset);
        s.vtxCount = (int)sr[i].vtxCount;
        s.idxCount = (int)sr[i].idxCount;
        if (sr[i].skinOffset != 0xFFFFFFFFu) {
            s.skinBones = sattr + sr[i].skinOffset;
            s.skinWeights = (const float*)(sattr + sr[i].skinOffset + 4 * sr[i].vtxCount);
        }
        s.aabbMin = {sr[i].aabb[0], sr[i].aabb[1], sr[i].aabb[2]};
        s.aabbMax = {sr[i].aabb[3], sr[i].aabb[4], sr[i].aabb[5]};
    }
    const MeshRec* mhr = (const MeshRec*)(data_ + hdr_->meshes.offset);
    meshes_.resize(hdr_->meshes.count);
    for (uint32_t i = 0; i < hdr_->meshes.count; i++) {
        meshes_[i].firstSurface = (int)mhr[i].firstSurface;
        meshes_[i].surfaceCount = (int)mhr[i].surfaceCount;
        meshes_[i].aabbMin = {mhr[i].aabb[0], mhr[i].aabb[1], mhr[i].aabb[2]};
        meshes_[i].aabbMax = {mhr[i].aabb[3], mhr[i].aabb[4], mhr[i].aabb[5]};
    }
    // skins
    const uint32_t* skr = (const uint32_t*)(data_ + hdr_->skins.offset);
    skins_.resize(hdr_->skins.count);
    for (uint32_t i = 0; i < hdr_->skins.count; i++) {
        const uint32_t* p = pool_ + skr[i];
        uint32_t n = p[0];
        p++;
        for (uint32_t b = 0; b < n; b++, p += 14) {
            SkinBind sb;
            sb.bone = asI(p[0]);
            sb.name = str(p[1]);
            const float* x = (const float*)(p + 2);
            // dump order: basis col0, col1, col2, origin
            for (int r = 0; r < 3; r++) {
                sb.pose.m[r][0] = x[0 + r];
                sb.pose.m[r][1] = x[3 + r];
                sb.pose.m[r][2] = x[6 + r];
                sb.pose.m[r][3] = x[9 + r];
            }
            skins_[i].binds.push_back(sb);
        }
    }
    // nodes
    const NodeRec* nr = (const NodeRec*)(data_ + hdr_->nodes.offset);
    uint32_t nn = hdr_->nodes.count;
    // exactly the file's nodes: nothing adds any later (a reserve of 4096 more cost ~2 MB of heap per scene, 25 MB in all)
    nodes_.reserve(nn);
    nodes_.resize(nn);
    for (uint32_t i = 0; i < nn; i++) {
        Node& n = nodes_[i];
        n.index = (int)i;
        n.rec = &nr[i];
        buildNode((int)i);
        byPath_[n.path] = (int)i;
    }
    for (uint32_t i = 0; i < nn; i++) {
        if (nodes_[i].parent >= 0) nodes_[nodes_[i].parent].children.push_back((int)i);
        else roots_.push_back((int)i);
    }
    // animations
    const AnimRec* ar = (const AnimRec*)(data_ + hdr_->anims.offset);
    anims_.resize(hdr_->anims.count);
    for (uint32_t i = 0; i < hdr_->anims.count; i++) {
        anims_[i].name = str(ar[i].name);
        anims_[i].length = ar[i].length;
        anims_[i].loop = ar[i].loop;
        anims_[i].firstTrack = (int)ar[i].firstTrack;
        anims_[i].trackCount = (int)ar[i].trackCount;
    }
    const TrackRec* tr = (const TrackRec*)(data_ + hdr_->tracks.offset);
    tracks_.resize(hdr_->tracks.count);
    for (uint32_t i = 0; i < hdr_->tracks.count; i++) {
        Track& t = tracks_[i];
        t.rec = &tr[i];
        t.keys = pool_ + tr[i].keyOffset;
        switch (tr[i].type) {
            case TT_METHOD: t.stride = 0; break;
            case TT_AUDIO: t.stride = 5; break;
            case TT_BEZIER: t.stride = 7; break;
            case TT_ANIMATION: t.stride = 3; break;
            default: t.stride = 2 + valueWidth(tr[i].valueKind); break;
        }
    }
    const PlayerRec* pr = (const PlayerRec*)(data_ + hdr_->players.offset);
    players_.resize(hdr_->players.count);
    for (uint32_t i = 0; i < hdr_->players.count; i++) {
        AnimPlayer& p = players_[i];
        p.node = pr[i].node;
        p.speed = pr[i].speed;
        for (uint32_t a = 0; a < pr[i].animCount; a++) {
            int ai = (int)(pr[i].firstAnim + a);
            p.anims.push_back(ai);
            p.byName[anims_[ai].name] = ai;
        }
        playerByNode_[p.node] = (int)i;
    }
    // script map
    const uint32_t* sv = pool_ + hdr_->scriptVarsOff;
    uint32_t svn = sv[0];
    for (uint32_t i = 0; i < svn; i++) {
        int node = asI(sv[1 + i * 2]);
        if (node >= 0) scriptByNode_[node] = str(sv[2 + i * 2]);
    }
    // environment defaults from the WorldEnvironment node
    for (Node& n : nodes_) {
        if (n.type == NT_WorldEnvironment && n.rec->extra != 0xFFFFFFFFu) {
            const float* e = (const float*)(pool_ + n.rec->extra);
            ambient = {e[0], e[1], e[2], 1};
            ambientEnergy = e[3];
            envAdjust = e[7] > 0.5f;
            envBrightness = e[8];
            envContrast = e[9];
            envSaturation = e[10];
            fogOn = e[11] > 0.5f;
            fogColor = {e[12], e[13], e[14]};
            fogDensity = e[15];
            break;
        }
    }
    // autoplay animations
    for (int i = 0; i < (int)players_.size(); i++) {
        const char* ap = str(pr[i].autoplay);
        if (ap[0]) play(i, ap);
    }
    dirty_ = true;
    updateTransforms();
}

void Scene::buildNode(int i) {
    Node& n = nodes_[i];
    const NodeRec& r = *n.rec;
    n.name = str(r.name);
    n.path = str(r.path);
    n.parent = r.parent;
    n.type = r.type;
    n.pos = {r.pos[0], r.pos[1], r.pos[2]};
    n.rot = {r.rot[0], r.rot[1], r.rot[2]};
    n.scl = {r.scl[0], r.scl[1], r.scl[2]};
    n.visible = (r.flags & NF_VISIBLE) != 0;
    n.topLevel = (r.flags & NF_TOP_LEVEL) != 0;
    n.useMatrix = (r.flags & NF_HAS_MATRIX) != 0;
    if (n.useMatrix && r.matrix != 0xFFFFFFFFu) {
        const float* x = (const float*)(pool_ + r.matrix);
        for (int row = 0; row < 3; row++) {
            n.matrix.m[row][0] = x[0 + row];
            n.matrix.m[row][1] = x[3 + row];
            n.matrix.m[row][2] = x[6 + row];
            n.matrix.m[row][3] = x[9 + row];
        }
    } else {
        n.useMatrix = false;
    }
    n.layers = r.layers;
    n.transparency = r.transparency;
    n.mesh = r.mesh;
    n.matOverride = r.matOverride;
    n.skin = r.skin;
    n.skeletonNode = r.skeleton;
    n.surfOverride.clear();
    if (r.surfOverride != 0xFFFFFFFFu) {
        const uint32_t* p = pool_ + r.surfOverride;
        for (uint32_t k = 0; k < p[0]; k++) n.surfOverride.push_back(asI(p[1 + k]));
    }
    readExtra(n);
}

void Scene::readExtra(Node& n) {
    const NodeRec& r = *n.rec;
    if (r.extra == 0xFFFFFFFFu) return;
    const uint32_t* p = pool_ + r.extra;
    const float* f = (const float*)p;
    switch (n.type) {
        case NT_OmniLight3D:
        case NT_SpotLight3D:
        case NT_DirectionalLight3D:
            n.lightColor = {f[0], f[1], f[2], 1};
            n.lightEnergy = f[3];
            n.lightRange = f[4];
            n.lightAtten = f[5];
            n.cullMask = p[9];
            n.castShadow = p[10] != 0;
            break;
        case NT_Camera3D:
            n.fov = f[0];
            n.znear = f[1];
            n.zfar = f[2];
            n.cullMask = p[5];
            break;
        case NT_Skeleton3D: {
            uint32_t nb = p[0];
            const uint32_t* b = p + 1;
            n.bones.resize(nb);
            for (uint32_t k = 0; k < nb; k++, b += 24) {
                Bone& bone = n.bones[k];
                bone.name = str(b[0]);
                bone.parent = asI(b[1]);
                const float* bf = (const float*)(b + 2);
                bone.pos = {bf[0], bf[1], bf[2]};
                bone.rot = {bf[3], bf[4], bf[5], bf[6]};
                bone.scl = {bf[7], bf[8], bf[9]};
                const float* x = bf + 10;
                for (int row = 0; row < 3; row++) {
                    bone.rest.m[row][0] = x[0 + row];
                    bone.rest.m[row][1] = x[3 + row];
                    bone.rest.m[row][2] = x[6 + row];
                    bone.rest.m[row][3] = x[9 + row];
                }
            }
            break;
        }
        case NT_BoneAttachment3D:
            n.boneIdx = asI(p[1]);
            break;
        case NT_Label3D:
            n.text = str(p[0]);
            n.fontSize = f[2];
            n.modulate = {f[4], f[5], f[6], f[7]};
            break;
        case NT_AudioStreamPlayer:
        case NT_AudioStreamPlayer2D:
        case NT_AudioStreamPlayer3D:
            n.sound = asI(p[0]);
            n.volumeDb = f[1];
            n.pitch = f[2];
            n.autoplay = f[3] > 0.5f;
            n.maxDb = f[4];
            n.unitSize = f[5];
            n.bus = str(p[6]);
            break;
        case NT_GPUParticles3D:
            n.pAmount = f[0]; n.pLife = f[1];
            n.emitting = f[2] > 0.5f;
            n.pExpl = f[4];
            n.pDir = {f[8], f[9], f[10]}; n.pSpread = f[11]; n.pVmin = f[12]; n.pVmax = f[13];
            n.pGrav = {f[14], f[15], f[16]}; n.pSmin = f[17]; n.pSmax = f[18];
            n.pCurve0 = f[26]; n.pCurve1 = f[27];   // f[19..20] damping, [21] draw mesh, [22..25] colour
            n.pMesh = asI(p[21]);
            break;
        case NT_CollisionShape3D:
            n.shapeKind = asI(p[0]);
            n.shapeDisabled = p[1] != 0;
            n.shapeSize = {f[2], f[3], f[4]};
            break;
        case NT_Control:
        case NT_Label:
        case NT_Button:
        case NT_TextureRect:
        case NT_ColorRect:
        case NT_Panel:
            for (int k = 0; k < 4; k++) n.rect[k] = f[k];
            n.modulate = {f[4], f[5], f[6], f[7]};
            n.selfModulate = {f[8], f[9], f[10], f[11]};
            n.color = {f[12], f[13], f[14], f[15]};
            n.fontSize = f[16];
            n.text = str(p[17]);
            n.texture = asI(p[19]);
            break;
        default:
            break;
    }
}

int Scene::find(const std::string& path) const {
    if (path.empty() || path == ".") return nodes_.empty() ? -1 : 0;
    auto it = byPath_.find(path);
    return it == byPath_.end() ? -1 : it->second;
}

std::string Scene::scriptOf(int node) const {
    auto it = scriptByNode_.find(node);
    return it == scriptByNode_.end() ? std::string() : it->second;
}

int Scene::playerAt(int node) const {
    auto it = playerByNode_.find(node);
    return it == playerByNode_.end() ? -1 : it->second;
}

void Scene::play(int p, const std::string& anim, float speed) {
    if (p < 0 || p >= (int)players_.size()) return;
    AnimPlayer& ap = players_[p];
    auto it = ap.byName.find(anim);
    if (it == ap.byName.end()) {
        std::printf("anim missing: %s on %s\n", anim.c_str(), nodes_[ap.node].path);
        return;
    }
    ap.current = it->second;
    ap.time = speed < 0.f ? anims_[ap.current].length : 0.f;
    ap.playing = true;
    ap.started = true;
    ap.customSpeed = speed;
    ap.serial++;
    // RESET (a pose, no motion) takes effect at once: the game often plays another animation right after it on the
    // same player, which replaced it before the next update ever applied it (the dealer's cuffed hands stayed shown
    // through RESET + "hide hands", and came back beside his free hands in the next round)
    if (anim == "RESET") {
        const Animation& a = anims_[ap.current];
        uint32_t serial = ap.serial;
        for (int t = 0; t < a.trackCount && ap.serial == serial; t++) applyTrack(ap, tracks_[a.firstTrack + t], -1e-4f, 0.f, true, false);
        if (ap.serial == serial) ap.started = false;
    }
}

void Scene::stop(int p) {
    if (p >= 0 && p < (int)players_.size()) players_[p].playing = false;
}

bool Scene::isPlaying(int p) const { return p >= 0 && p < (int)players_.size() && players_[p].playing; }

float Scene::animLength(int p, const std::string& anim) const {
    if (p < 0) return 0;
    auto it = players_[p].byName.find(anim);
    return it == players_[p].byName.end() ? 0.f : anims_[it->second].length;
}

const char* Scene::currentAnim(int p) const {
    if (p < 0 || players_[p].current < 0) return "";
    return anims_[players_[p].current].name;
}

void Scene::update(float dt) {
    for (int pi = 0; pi < (int)players_.size(); pi++) {
        AnimPlayer& p = players_[pi];
        if (!p.playing || p.current < 0) continue;
        const Animation& a = anims_[p.current];
        bool first = p.started;
        float from, to;
        bool finished = false;
        const bool back = p.speed * p.customSpeed < 0.f;
        if (first) {
            from = -1e-4f;
            to = p.time;
            if (back) from = to;   // a pose to start from: no events or steps are crossed yet
            p.started = false;
        } else {
            from = p.time;
            to = p.time + dt * p.speed * p.customSpeed;
        }
        uint32_t serial = p.serial;
        if (back && to <= 0.f && !first) {
            if (a.loop && a.length > 0) { while (to < 0.f) to += a.length; from = to; }
            else { to = 0.f; finished = true; }
        } else if (to >= a.length && !first) {
            if (a.loop && a.length > 0) {
                // events up to the end, then wrap
                for (int t = 0; t < a.trackCount; t++) applyTrack(p, tracks_[a.firstTrack + t], from, a.length, false, false);
                if (p.serial != serial) continue;
                while (to >= a.length) to -= a.length;
                from = -1e-4f;
            } else {
                to = a.length;
                finished = true;
            }
        }
        for (int t = 0; t < a.trackCount; t++) {
            applyTrack(p, tracks_[a.firstTrack + t], from, to, first, false);
            if (p.serial != serial) break;  // a method key started another animation on this player
        }
        if (p.serial != serial) continue;
        p.time = to;
        if (finished) {
            p.playing = false;
            if (onFinished) onFinished(pi, a.name);
        }
    }
    updateTransforms();
}

void Scene::applyTrack(AnimPlayer& p, const Track& t, float from, float to, bool first, bool) {
    const TrackRec& r = *t.rec;
    if (!r.enabled || r.node < 0 || r.keyCount == 0) return;
    Node& n = nodes_[r.node];
    const uint32_t* K = t.keys;
    auto keyT = [&](uint32_t k) { return asF(K[k * t.stride]); };

    if (r.type == TT_METHOD) {
        const uint32_t* q = K;
        for (uint32_t k = 0; k < r.keyCount; k++) {
            float kt = asF(q[0]);
            uint32_t name = q[2], argc = q[3];
            if (kt > from && kt <= to) {
                MethodCall mc{r.node, str(name), (int)argc, {}};
                for (uint32_t a = 0; a < argc && a < 4; a++) mc.argv[a] = str(q[4 + a]);
                if (onMethod) onMethod(mc);
            }
            q += 4 + argc;
        }
        return;
    }
    if (r.type == TT_AUDIO) {
        for (uint32_t k = 0; k < r.keyCount; k++) {
            float kt = keyT(k);
            if (kt > from && kt <= to && onAudio) onAudio(r.node, asI(K[k * 5 + 2]), asF(K[k * 5 + 3]), asF(K[k * 5 + 4]));
        }
        return;
    }
    if (r.type == TT_ANIMATION) return;

    // find segment
    uint32_t k = 0;
    while (k + 1 < r.keyCount && keyT(k + 1) <= to) k++;
    float vals[4] = {0, 0, 0, 0};
    int w = valueWidth(r.valueKind);

    if (r.type == TT_BEZIER) {
        // keys: t, tr, v, in(t,v), out(t,v). Solve the curve's x(t)=time by bisection.
        auto kv = [&](uint32_t i) { return asF(K[i * 7 + 2]); };
        if (to <= keyT(0) || r.keyCount == 1) vals[0] = kv(0);
        else if (k + 1 >= r.keyCount) vals[0] = kv(r.keyCount - 1);
        else {
            float t0 = keyT(k), t1 = keyT(k + 1), v0 = kv(k), v1 = kv(k + 1);
            float ox = asF(K[k * 7 + 5]), oy = asF(K[k * 7 + 6]);
            float ix = asF(K[(k + 1) * 7 + 3]), iy = asF(K[(k + 1) * 7 + 4]);
            float p1x = t0 + ox, p1y = v0 + oy, p2x = t1 + ix, p2y = v1 + iy;
            float lo = 0, hi = 1, s = 0.5f;
            for (int it = 0; it < 16; it++) {
                s = (lo + hi) * 0.5f;
                float u = 1 - s;
                float x = u * u * u * t0 + 3 * u * u * s * p1x + 3 * u * s * s * p2x + s * s * s * t1;
                if (x < to) lo = s; else hi = s;
            }
            float u = 1 - s;
            vals[0] = u * u * u * v0 + 3 * u * u * s * p1y + 3 * u * s * s * p2y + s * s * s * v1;
        }
        w = 1;
    } else {
        bool discrete = (r.type == TT_VALUE && r.update == 1);
        if (discrete) {
            // apply only when a key is crossed (or at start); backwards, what held before the crossed key
            bool crossed = false;
            if (to < from || (first && to > 0.f)) {
                uint32_t i = 0;
                while (i + 1 < r.keyCount && keyT(i + 1) <= to) i++;
                if (!first && !(i + 1 < r.keyCount && keyT(i + 1) <= from) && !(keyT(i) > to)) return;
                for (int c = 0; c < w; c++) vals[c] = asF(K[i * t.stride + 2 + c]);
            } else {
            uint32_t last = 0;
            for (uint32_t i = 0; i < r.keyCount; i++) {
                float kt = keyT(i);
                if ((kt > from && kt <= to) || (first && kt <= 0.f)) { crossed = true; last = i; }
            }
            if (!crossed) return;
            for (int c = 0; c < w; c++) vals[c] = asF(K[last * t.stride + 2 + c]);
            }
        } else {
            auto kv = [&](uint32_t i, int c) { return asF(K[i * t.stride + 2 + c]); };
            if (to <= keyT(0) || r.keyCount == 1) {
                for (int c = 0; c < w; c++) vals[c] = kv(0, c);
            } else if (k + 1 >= r.keyCount) {
                for (int c = 0; c < w; c++) vals[c] = kv(r.keyCount - 1, c);
            } else {
                float t0 = keyT(k), t1 = keyT(k + 1);
                float f = t1 > t0 ? (to - t0) / (t1 - t0) : 0.f;
                float trn = asF(K[k * t.stride + 1]);
                if (r.interp == 0) {
                    f = 0;  // nearest = previous key
                } else if (trn != 1.f) {
                    f = godotEase(f, trn);
                }
                if (r.valueKind == VK_QUAT) {
                    Quat a{kv(k, 0), kv(k, 1), kv(k, 2), kv(k, 3)}, b{kv(k + 1, 0), kv(k + 1, 1), kv(k + 1, 2), kv(k + 1, 3)};
                    Quat q = slerp(a, b, f);
                    vals[0] = q.x; vals[1] = q.y; vals[2] = q.z; vals[3] = q.w;
                } else if (r.valueKind == VK_BOOL || r.valueKind == VK_STRING || r.valueKind == VK_INT) {
                    uint32_t src = f < 0.5f ? k : k + 1;
                    for (int c = 0; c < w; c++) vals[c] = kv(src, c);
                } else if (r.interp == 2) {
                    // the keys on either side; at the ends of a looping animation, those across the seam
                    const Animation& a = anims_[p.current];
                    const bool wrap = a.loop == 1 && r.loopWrap;
                    const uint32_t last = r.keyCount - 1;
                    const uint32_t pre = k > 0 ? k - 1 : wrap ? last : 0;
                    const uint32_t post = k + 2 <= last ? k + 2 : wrap ? 0 : last;
                    const float preT = keyT(pre) - t0 - (pre > k ? a.length : 0.f);
                    const float postT = keyT(post) - t0 + (post <= k ? a.length : 0.f);
                    for (int c = 0; c < w; c++) vals[c] = cubicInTime(kv(k, c), kv(k + 1, c), kv(pre, c), kv(post, c), f, t1 - t0, preT, postT);
                } else {
                    for (int c = 0; c < w; c++) vals[c] = lerpf(kv(k, c), kv(k + 1, c), f);
                }
            }
        }
    }

    // transform tracks on skeleton bones
    if ((r.type == TT_POSITION_3D || r.type == TT_ROTATION_3D || r.type == TT_SCALE_3D)) {
        if (n.type == NT_Skeleton3D) {
            if (r.bone < 0 || r.bone >= (int)n.bones.size()) return;
            Bone& b = n.bones[r.bone];
            if (r.type == TT_POSITION_3D) b.pos = {vals[0], vals[1], vals[2]};
            else if (r.type == TT_ROTATION_3D) b.rot = {vals[0], vals[1], vals[2], vals[3]};
            else b.scl = {vals[0], vals[1], vals[2]};
        } else {
            if (r.type == TT_POSITION_3D) n.pos = {vals[0], vals[1], vals[2]};
            else if (r.type == TT_ROTATION_3D) { n.quat = {vals[0], vals[1], vals[2], vals[3]}; n.useQuat = true; n.useMatrix = false; }
            else n.scl = {vals[0], vals[1], vals[2]};
        }
        markNode(n);
        return;
    }

    auto mat = [&](int mi) -> Material* { return (mi >= 0 && mi < (int)materials_.size()) ? &materials_[mi] : nullptr; };
    Color col{vals[0], vals[1], vals[2], vals[3]};
    switch (r.prop) {
        case P_position: n.pos = {vals[0], vals[1], vals[2]}; n.useMatrix = false; markNode(n); break;
        case P_rotation: n.rot = {vals[0], vals[1], vals[2]}; n.useQuat = false; n.useMatrix = false; markNode(n); break;
        case P_scale: n.scl = {vals[0], vals[1], vals[2]}; n.useMatrix = false; markNode(n); break;
        case P_quaternion: n.quat = {vals[0], vals[1], vals[2], vals[3]}; n.useQuat = true; markNode(n); break;
        case P_position_x: n.pos.x = vals[0]; markNode(n); break;
        case P_position_y: n.pos.y = vals[0]; markNode(n); break;
        case P_position_z: n.pos.z = vals[0]; markNode(n); break;
        case P_rotation_x: n.rot.x = vals[0]; markNode(n); break;
        case P_rotation_y: n.rot.y = vals[0]; markNode(n); break;
        case P_rotation_z: n.rot.z = vals[0]; markNode(n); break;
        case P_visible: n.visible = vals[0] > 0.5f; markNode(n); break;
        case P_light_energy: n.lightEnergy = vals[0]; break;
        case P_omni_range: n.lightRange = vals[0]; break;
        case P_light_color: n.lightColor = col; break;
        case P_fov: n.fov = vals[0]; break;
        case P_mo_albedo: if (Material* m = mat(n.matOverride)) m->albedo = col; break;
        case P_mo_emission_energy: if (Material* m = mat(n.matOverride)) m->emissionEnergy = vals[0]; break;
        case P_mo_uv1_offset: if (Material* m = mat(n.matOverride)) { m->uvOffset[0] = vals[0]; m->uvOffset[1] = vals[1]; } break;
        case P_mo_uv1_scale: if (Material* m = mat(n.matOverride)) { m->uvScale[0] = vals[0]; m->uvScale[1] = vals[1]; } break;
        case P_surf0_albedo:
            if (n.mesh >= 0 && meshes_[n.mesh].surfaceCount > 0) {
                if (Material* m = mat(surfaces_[meshes_[n.mesh].firstSurface].material)) m->albedo = col;
            }
            break;
        case P_surf0_uv1_offset:
            if (n.mesh >= 0 && meshes_[n.mesh].surfaceCount > 0) {
                if (Material* m = mat(surfaces_[meshes_[n.mesh].firstSurface].material)) { m->uvOffset[0] = vals[0]; m->uvOffset[1] = vals[1]; }
            }
            break;
        case P_nodemat_albedo: if (Material* m = mat(r.bone)) m->albedo = col; break;
        case P_transparency: n.transparency = vals[0]; break;
        case P_modulate: n.modulate = col; break;
        case P_self_modulate: n.selfModulate = col; break;
        case P_color: n.color = col; break;
        case P_layers: n.layers = (uint32_t)vals[0]; break;
        case P_emitting: n.emitting = vals[0] > 0.5f; break;
        case P_env_brightness: envBrightness = vals[0]; break;
        case P_env_contrast: envContrast = vals[0]; break;
        case P_env_saturation: envSaturation = vals[0]; break;
        case P_text: n.text = str(K[0]); break;  // (string tracks are rare; first key)
        case P_visible_ratio: n.visibleRatio = vals[0]; break;
        default: break;
    }
}

Mat34 Scene::localMatrix(const Node& n) const {
    if (n.useMatrix) return n.matrix;
    float R[3][3];
    if (n.useQuat) quatToBasis(n.quat, R);
    else eulerYXZToBasis(n.rot, R);
    return composeTRS(n.pos, R, n.scl);
}

void Scene::updateSkeleton(Node& n) {
    for (size_t i = 0; i < n.bones.size(); i++) {
        Bone& b = n.bones[i];
        float R[3][3];
        quatToBasis(b.rot, R);
        Mat34 local = composeTRS(b.pos, R, b.scl);
        b.global = (b.parent >= 0 && b.parent < (int)i) ? n.bones[b.parent].global * local : local;
    }
}

void Scene::computeWorld(int i, const Mat34& parentWorld, bool parentVisible, bool force) {
    Node& n = nodes_[i];
    bool changed = force || n.localDirty;
    if (changed) {
        if (n.type == NT_BoneAttachment3D && n.parent >= 0 && nodes_[n.parent].type == NT_Skeleton3D) {
            Node& sk = nodes_[n.parent];
            if (n.boneIdx >= 0 && n.boneIdx < (int)sk.bones.size()) n.world = sk.world * sk.bones[n.boneIdx].global;
            else n.world = parentWorld;
        } else {
            Mat34 local = localMatrix(n);
            n.world = n.topLevel ? local : parentWorld * local;
        }
        // CanvasItems/Controls don't hide 3D children and vice versa; plain Nodes pass visibility through.
        n.visibleInTree = parentVisible && n.visible;
        if (n.type == NT_Skeleton3D && n.localDirty) {
            updateSkeleton(n);
            n.poseSerial++;
        }
        n.localDirty = false;
    }
    for (int c : n.children) {
        Node& cn = nodes_[c];
        if (changed || cn.localDirty || cn.subtreeDirty) computeWorld(c, n.world, n.visibleInTree, changed);
    }
    n.subtreeDirty = false;
}

void Scene::updateTransforms() {
    if (!dirty_) return;
    dirty_ = false;
    Mat34 id = Mat34::identity();
    for (int r : roots_) computeWorld(r, id, true, false);
}

void Scene::reparent(int n, int newParent, bool keepGlobal) {
    updateTransforms();
    Node& nd = nodes_[n];
    Mat34 world = nd.world;
    if (nd.parent >= 0) {
        auto& ch = nodes_[nd.parent].children;
        ch.erase(std::remove(ch.begin(), ch.end(), n), ch.end());
    } else {
        roots_.erase(std::remove(roots_.begin(), roots_.end(), n), roots_.end());
    }
    nd.parent = newParent;
    if (newParent >= 0) nodes_[newParent].children.push_back(n);
    else roots_.push_back(n);
    markNode(nd);
    if (keepGlobal) {
        Mat34 pw = newParent >= 0 ? nodes_[newParent].world : Mat34::identity();
        Mat34 local = inverse(pw) * world;
        decompose(local, nd.pos, nd.rot, nd.scl);
        nd.useQuat = false;
        nd.useMatrix = false;
    }
    dirty_ = true;
}

}  // namespace br
