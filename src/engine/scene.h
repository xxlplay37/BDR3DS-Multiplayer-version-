#pragma once
#include <cstring>
// Runtime scene: the node tree packed by tools/pack.py, plus Godot-style AnimationPlayers.
// Portable C++ (no 3DS dependency) so the host test build can run the same game flow.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/math.h"
#include "engine/scene_format.h"

namespace br {

struct Bone {
    const char* name = "";
    int parent = -1;
    Vec3 pos;
    Quat rot;
    Vec3 scl{1, 1, 1};
    Mat34 rest;
    Mat34 global;  // skeleton space
};

struct Node {
    int index = -1;
    int parent = -1;
    std::vector<int> children;
    uint16_t type = 0;
    const char* name = "";
    const char* path = "";
    const fmt::NodeRec* rec = nullptr;

    // local transform
    Vec3 pos, rot, scl{1, 1, 1};
    Quat quat;
    bool useQuat = false;
    bool useMatrix = false;
    Mat34 matrix = Mat34::identity();
    bool topLevel = false;

    bool visible = true;      // own flag (Godot `visible`)
    bool visibleInTree = true;
    uint32_t layers = 1;
    float transparency = 0;
    float tint = 1.f;            // runtime brightness multiplier (decision text hover)
    bool shellLit = false;       // drawn as the shells are: lit per vertex, no shadow (the ejected and examined shells)
    Mat34 world = Mat34::identity();
    bool localDirty = true;    // local transform/visibility changed since the last updateTransforms
    bool subtreeDirty = true;  // some descendant has localDirty
    uint32_t poseSerial = 0;   // Skeleton: bumps whenever bone globals are recomputed

    int mesh = -1, matOverride = -1;
    std::vector<int> surfOverride;
    int skin = -1, skeletonNode = -1;

    // type-specific runtime properties (animated or set by game code)
    Color lightColor{1, 1, 1, 1};
    float lightEnergy = 0, lightRange = 0, lightAtten = 1;
    bool castShadow = false;
    uint32_t cullMask = 0xFFFFFFFF;
    float fov = 75, znear = 0.05f, zfar = 4000;
    Color modulate{1, 1, 1, 1}, selfModulate{1, 1, 1, 1}, color{1, 1, 1, 1};
    bool emitting = false;
    // GPUParticles3D + its ParticleProcessMaterial (pack.py): amount over lifetime, explosiveness, emission
    // direction / spread (degrees), initial speed range, gravity, scale range
    int pMesh = -1;
    float pCurve0 = 1, pCurve1 = 1, pAmount = 0, pLife = 1, pExpl = 0, pSpread = 45, pVmin = 0, pVmax = 0, pSmin = 1, pSmax = 1;
    Vec3 pDir{1, 0, 0}, pGrav{0, -9.8f, 0};
    std::string text;           // Label/Label3D/Button text
    float visibleRatio = 1;
    // Skeleton
    std::vector<Bone> bones;
    // BoneAttachment3D
    int boneIdx = -1;
    // Audio player
    int sound = -1;
    float volumeDb = 0, pitch = 1, maxDb = 3, unitSize = 10;
    bool autoplay = false;
    const char* bus = "";
    // Control rect (960x540 space)
    float rect[4] = {0, 0, 0, 0};
    float fontSize = 16;
    int texture = -1;
    // collision shape
    int shapeKind = 0;
    bool shapeDisabled = false;
    Vec3 shapeSize;
    // user data slot for game code
    int user = 0;
};

struct Material {
    const fmt::MaterialRec* rec = nullptr;
    const char* name = "";
    uint32_t flags = 0;
    Color albedo{1, 1, 1, 1};
    int albedoTex = -1, emissionTex = -1;
    Vec3 emission;
    float emissionEnergy = 0;
    float uvScale[2] = {1, 1}, uvOffset[2] = {0, 0};
    float scissor = 0.5f;
    int priority = 0, nextPass = -1;
    int albedoTexOverride = -1;   // runtime texture swap (blood splatter frames)
};

struct Surface {
    const fmt::SurfaceRec* rec = nullptr;
    int material = -1;
    const fmt::Vertex* verts = nullptr;
    const uint16_t* indices = nullptr;
    int vtxCount = 0, idxCount = 0;
    const uint8_t* skinBones = nullptr;   // u8x4 per vertex
    const float* skinWeights = nullptr;   // f32x4 per vertex
    Vec3 aabbMin, aabbMax;
};

struct Mesh {
    int firstSurface = 0, surfaceCount = 0;
    Vec3 aabbMin, aabbMax;
};

struct SkinBind { int bone; const char* name; Mat34 pose; };
struct Skin { std::vector<SkinBind> binds; };

struct Track {
    const fmt::TrackRec* rec = nullptr;
    const uint32_t* keys = nullptr;  // pool words
    int stride = 0;                  // words per key (value/bezier/audio); 0 = variable (method)
};

struct Animation {
    const char* name = "";
    float length = 0;
    int loop = 0;
    int firstTrack = 0, trackCount = 0;
};

struct AnimPlayer {
    int node = -1;
    std::vector<int> anims;
    std::unordered_map<std::string, int> byName;
    float speed = 1;
    int current = -1;
    float time = 0;
    bool playing = false;
    bool started = false;   // first update after play() still pending
    float customSpeed = 1;
    uint32_t serial = 0;    // increments on every play(); lets waiters detect replacement
};

struct MethodCall {
    int node;            // target node
    const char* method;
    int argc;
    const char* argv[4]; // JSON-encoded args
};

class Scene {
public:
    ~Scene();
    // called as any scene is destroyed, before its data goes: the renderer drops what it keeps per scene
    static void (*onDestroy)(const Scene*);
    bool load(const char* path, std::string* err = nullptr);
    // Another copy of a loaded scene: its own nodes, materials and players over the same file data and vertices
    // (the four seats of the multiplayer table).
    bool loadShared(const Scene& from);
    const char* str(uint32_t i) const { return i < strCount_ ? strBase_ + strOffs_[i] : ""; }

    // lookups
    int find(const std::string& path) const;          // "" or "." = root
    Node& node(int i) { return nodes_[i]; }
    const Node& node(int i) const { return nodes_[i]; }
    int nodeCount() const { return (int)nodes_.size(); }
    Node* get(const std::string& path) { int i = find(path); return i >= 0 ? &nodes_[i] : nullptr; }

    // animation
    int playerAt(int node) const;                     // AnimationPlayer index for a node, or -1
    int player(const std::string& path) const { int n = find(path); return n >= 0 ? playerAt(n) : -1; }
    // a negative speed plays it backwards from its end (Godot's play(name, -1, -speed, true))
    void play(int player, const std::string& anim, float speed = 1.f);
    void stop(int player);
    bool isPlaying(int player) const;
    float animLength(int player, const std::string& anim) const;
    const char* currentAnim(int player) const;
    AnimPlayer& animPlayer(int p) { return players_[p]; }
    int playerCount() const { return (int)players_.size(); }

    // per-frame
    void update(float dt);          // advance players and refresh transforms
    void updateTransforms();
    void markDirty() { dirty_ = true; }
    void touch(int n) { markNode(nodes_[n]); }
    void markNode(Node& n) {
        n.localDirty = true;
        dirty_ = true;
        for (int p = n.parent; p >= 0 && !nodes_[p].subtreeDirty; p = nodes_[p].parent) nodes_[p].subtreeDirty = true;
    }

    // node helpers
    void setVisible(int n, bool v) { nodes_[n].visible = v; touch(n); }
    void setPosition(int n, const Vec3& p) { nodes_[n].pos = p; touch(n); }
    void setRotationDeg(int n, const Vec3& r) {
        nodes_[n].rot = {deg2rad(r.x), deg2rad(r.y), deg2rad(r.z)};
        nodes_[n].useQuat = false;
        touch(n);
    }
    Vec3 rotationDeg(int n) const {
        const Vec3& r = nodes_[n].rot;
        return {r.x * 180.f / kPi, r.y * 180.f / kPi, r.z * 180.f / kPi};
    }
    void reparent(int n, int newParent, bool keepGlobal);
    Mat34 localMatrix(const Node& n) const;

    // resources
    std::vector<Material>& materials() { return materials_; }
    const std::vector<Material>& materials() const { return materials_; }
    const std::vector<Mesh>& meshes() const { return meshes_; }
    const std::vector<Surface>& surfaces() const { return surfaces_; }
    const std::vector<Skin>& skins() const { return skins_; }
    const uint8_t* vertexBlob() const { return vblob_; }
    size_t dataBytes() const { return size_; }   // what the heap holds of the file
    size_t vertexBlobSize() const { return vsize_; }
    const uint8_t* indexBlob() const { return iblob_; }
    size_t indexBlobSize() const { return isize_; }

    // environment (WorldEnvironment adjustments, animated)
    float envBrightness = 1, envContrast = 1, envSaturation = 1;
    // the environment's depth fog (fog_light_color x fog_light_energy, fog_density; it covers the sky too)
    bool fogOn = false;
    Vec3 fogColor{0, 0, 0};
    float fogDensity = 0.f;
    bool envAdjust = false;
    Color ambient{0, 0, 0, 1};
    float ambientEnergy = 0;

    // callbacks from animation tracks
    std::function<void(const MethodCall&)> onMethod;
    std::function<void(int node, int sound, float start, float endTrim)> onAudio;   // clip offsets in seconds
    std::function<void(int player, const char* anim)> onFinished;

    const char* name() const { return name_.c_str(); }
    std::string pathOf(int node) const {
        std::string p;
        for (int i = node; i >= 0 && nodes_[i].parent >= 0; i = nodes_[i].parent) p = p.empty() ? nodes_[i].name : std::string(nodes_[i].name) + "/" + p;
        return p;
    }
    const std::vector<AnimPlayer>& players() const { return players_; }
    const std::vector<Animation>& animations() const { return anims_; }
    const std::vector<Track>& tracks() const { return tracks_; }
    int findMaterial(const char* name) const {
        for (size_t i = 0; i < materials_.size(); i++) if (std::strcmp(materials_[i].name, name) == 0) return (int)i;
        return -1;
    }
    std::string scriptOf(int node) const;

private:
    // the file's bytes, vertices and indices; the last scene using them frees them
    struct Data {
        ~Data();
        uint8_t* bytes = nullptr;
        uint8_t* verts = nullptr;   // linear memory on 3DS
        uint8_t* indices = nullptr;
        size_t size = 0, vsize = 0, isize = 0;
    };
    void build();
    void buildNode(int i);
    void applyTrack(AnimPlayer& p, const Track& t, float from, float to, bool first, bool seekOnly);
    void computeWorld(int i, const Mat34& parentWorld, bool parentVisible, bool force);
    void updateSkeleton(Node& n);
    void readExtra(Node& n);

    std::string name_;
    std::shared_ptr<Data> shared_;
    uint8_t* data_ = nullptr;   // shared_'s, as are vblob_ and iblob_
    size_t size_ = 0;
    const fmt::Header* hdr_ = nullptr;
    const char* strBase_ = nullptr;
    const uint32_t* strOffs_ = nullptr;
    uint32_t strCount_ = 0;
    const uint32_t* pool_ = nullptr;

    uint8_t* vblob_ = nullptr;
    uint8_t* iblob_ = nullptr;
    size_t vsize_ = 0, isize_ = 0;

    std::vector<Node> nodes_;
    std::vector<Material> materials_;
    std::vector<Mesh> meshes_;
    std::vector<Surface> surfaces_;
    std::vector<Skin> skins_;
    std::vector<Animation> anims_;
    std::vector<Track> tracks_;
    std::vector<AnimPlayer> players_;
    std::unordered_map<std::string, int> byPath_;
    std::unordered_map<int, int> playerByNode_;
    std::unordered_map<int, std::string> scriptByNode_;
    std::vector<int> roots_;
    bool dirty_ = true;
};

// Allocation hooks: on 3DS, vertex/index data must live in linear (GPU-visible) memory.
void* gpuAlloc(size_t size);
void gpuFree(void* p);

}  // namespace br
