#pragma once
// Binary scene format written by tools/pack.py. Every struct here must match the struct.pack()
// format string used there (all little endian, 4-byte fields, no implicit padding).
#include <cstdint>

namespace br::fmt {

constexpr uint32_t kVersion = 3;

enum NodeType : uint16_t {
    NT_Node, NT_Node3D, NT_MeshInstance3D, NT_Camera3D, NT_OmniLight3D, NT_SpotLight3D,
    NT_DirectionalLight3D, NT_Skeleton3D, NT_BoneAttachment3D, NT_Label3D, NT_AnimationPlayer,
    NT_AudioStreamPlayer, NT_AudioStreamPlayer2D, NT_AudioStreamPlayer3D, NT_GPUParticles3D,
    NT_StaticBody3D, NT_CollisionShape3D, NT_WorldEnvironment, NT_Control, NT_Label, NT_Button,
    NT_TextureRect, NT_ColorRect, NT_Panel, NT_BackBufferCopy, NT_CanvasLayer, NT_Count
};

enum Prop : uint16_t {
    P_unknown, P_position, P_rotation, P_scale, P_visible, P_light_energy, P_omni_range, P_fov,
    P_mo_albedo, P_mo_emission_energy, P_mo_uv1_offset, P_mo_uv1_scale, P_surf0_albedo,
    P_transparency, P_modulate, P_self_modulate, P_color, P_layers, P_emitting, P_cast_shadow,
    P_env_brightness, P_env_contrast, P_text, P_rotation_x, P_rotation_y, P_rotation_z,
    P_position_x, P_position_y, P_position_z, P_env_saturation, P_visible_ratio, P_light_color,
    P_quaternion, P_nodemat_albedo, P_surf0_uv1_offset
};

enum ValueKind : uint16_t { VK_FLOAT, VK_VEC2, VK_VEC3, VK_QUAT, VK_COLOR, VK_BOOL, VK_STRING, VK_INT };

enum TrackType : uint16_t {
    TT_VALUE = 0, TT_POSITION_3D = 1, TT_ROTATION_3D = 2, TT_SCALE_3D = 3, TT_BLEND_SHAPE = 4,
    TT_METHOD = 5, TT_BEZIER = 6, TT_AUDIO = 7, TT_ANIMATION = 8
};

enum NodeFlags : uint16_t { NF_VISIBLE = 1, NF_TOP_LEVEL = 2, NF_HAS_MATRIX = 4 };

enum MatFlags : uint32_t {
    MF_UNSHADED = 1 << 0, MF_ALPHA = 1 << 1, MF_SCISSOR = 1 << 2, MF_CULL_NONE = 1 << 3,
    MF_CULL_FRONT = 1 << 4, MF_EMISSION = 1 << 5, MF_ADD = 1 << 6, MF_BILLBOARD = 1 << 7,
    MF_NEAREST = 1 << 8, MF_CLAMP = 1 << 9, MF_DEPTH_PREPASS = 1 << 10, MF_NO_DEPTH = 1 << 11,
    MF_ALPHA_HASH = 1 << 12, MF_SHADER = 1 << 13,
    MF_GLOSSY = 1 << 14,  // untextured, roughness < 0.1: the original's reflections lift it (the shells' plastic)
    MF_SPECULAR = 1 << 15, // set at runtime: lit with a specular highlight (Godot's GGX, as a Phong lobe)
    MF_BAKED = 1 << 16    // the light lies in the normals (tools/table_outside.py), over emissionEnergy (1, 4 or 16); 0: a finished picture
};

struct Section { uint32_t count, offset; };

struct Header {
    char magic[4];
    uint32_t version;
    uint32_t scriptVarsOff;  // pool word offset
    uint32_t nodeTypeCount;
    Section strings, nodes, meshes, surfaces, materials, players, anims, tracks, skins, pool, verts, indices, skinAttr;
};
static_assert(sizeof(Header) == 120, "header layout");

struct NodeRec {
    uint32_t name;
    int32_t parent;
    uint16_t type, flags;
    float pos[3], rot[3], scl[3];
    int32_t mesh, matOverride;
    uint32_t surfOverride;  // pool offset or ~0
    int32_t skin, skeleton;
    uint32_t extra;         // pool offset of type-specific data or ~0
    uint32_t layers;
    float transparency;
    uint32_t path;
    uint32_t matrix;        // pool offset of a 12-float matrix (sheared transforms) or ~0
};
static_assert(sizeof(NodeRec) == 88, "node layout");

struct MeshRec { uint32_t firstSurface, surfaceCount; float aabb[6]; };
static_assert(sizeof(MeshRec) == 32, "mesh layout");

struct SurfaceRec {
    int32_t material;
    uint32_t vtxOffset, vtxCount, idxOffset, idxCount, skinOffset;
    float aabb[6];
};
static_assert(sizeof(SurfaceRec) == 48, "surface layout");

struct MaterialRec {
    uint32_t flags;
    float albedo[4];
    int32_t albedoTex;
    float emission[3];
    float emissionEnergy;
    int32_t emissionTex;
    float uvScale[3], uvOffset[3];
    float scissor;
    int32_t priority, nextPass;
    uint32_t name;
};
static_assert(sizeof(MaterialRec) == 84, "material layout");

struct PlayerRec { int32_t node; uint32_t firstAnim, animCount, autoplay; float speed; uint32_t current; };
static_assert(sizeof(PlayerRec) == 24, "player layout");

struct AnimRec { uint32_t name; float length; int32_t loop; uint32_t firstTrack, trackCount; };
static_assert(sizeof(AnimRec) == 20, "anim layout");

struct TrackRec {
    uint16_t type, prop;
    int32_t node;
    uint32_t keyCount, keyOffset;
    uint16_t interp, update;
    uint32_t sub;
    int32_t bone;           // bone index (skeleton tracks) or material index (node material tracks)
    uint16_t valueKind;
    uint8_t enabled, loopWrap;
};
static_assert(sizeof(TrackRec) == 32, "track layout");

// 24-byte static vertex: position, normal (s8 x4), uv
struct Vertex {
    float pos[3];
    int8_t nrm[4];
    float uv[2];
};
static_assert(sizeof(Vertex) == 24, "vertex layout");

}  // namespace br::fmt
