"""BR3DS asset packer: Godot dump JSON (tools/godot/dump.gd) -> 3DS romfs.

  python -I tools/pack.py <dump_dir> <game_dir> <romfs_dir> [scene ...]

Writes romfs/scenes/<scene>.bsc (binary scene: nodes, meshes, materials, animations; see
docs/formats.md and src/engine/scene_format.h), and queues textures and sounds:
romfs/tex/<id>.t3x (tex3ds) and romfs/sfx/<id>.pcm / romfs/stream/<id>.ogg.

Never writes into the game folder. Only reads the files the dump names.
"""
import json
import glob, zlib, os, struct, sys, math, subprocess, hashlib, shutil
import numpy as np

try:
    import meshoptimizer as mo
except ImportError:
    mo = None

VERSION = 3

# ---- enums shared with src/engine/scene_format.h -------------------------------------------
NODE_TYPES = ["Node", "Node3D", "MeshInstance3D", "Camera3D", "OmniLight3D", "SpotLight3D",
    "DirectionalLight3D", "Skeleton3D", "BoneAttachment3D", "Label3D", "AnimationPlayer",
    "AudioStreamPlayer", "AudioStreamPlayer2D", "AudioStreamPlayer3D", "GPUParticles3D",
    "StaticBody3D", "CollisionShape3D", "WorldEnvironment", "Control", "Label", "Button",
    "TextureRect", "ColorRect", "Panel", "BackBufferCopy", "CanvasLayer"]
NT = {n: i for i, n in enumerate(NODE_TYPES)}

PROPS = ["unknown", "position", "rotation", "scale", "visible", "light_energy", "omni_range", "fov",
    "material_override:albedo_color", "material_override:emission_energy_multiplier",
    "material_override:uv1_offset", "material_override:uv1_scale", "mesh:surface_0/material:albedo_color",
    "transparency", "modulate", "self_modulate", "color", "layers", "emitting", "cast_shadow",
    "environment:adjustment_brightness", "environment:adjustment_contrast", "text",
    "rotation:x", "rotation:y", "rotation:z", "position:x", "position:y", "position:z",
    "environment:adjustment_saturation", "visible_ratio", "light_color", "quaternion",
    "nodemat:albedo_color", "mesh:surface_0/material:uv1_offset"]
PROP = {p: i for i, p in enumerate(PROPS)}

# value kinds stored in keys
VK_FLOAT, VK_VEC2, VK_VEC3, VK_QUAT, VK_COLOR, VK_BOOL, VK_STRING, VK_INT = range(8)

# node flags
NF_VISIBLE, NF_TOP_LEVEL, NF_HAS_MATRIX = 1, 2, 4
# material flags
MF_UNSHADED, MF_ALPHA, MF_SCISSOR, MF_CULL_NONE, MF_CULL_FRONT, MF_EMISSION, MF_ADD, MF_BILLBOARD, \
    MF_NEAREST, MF_CLAMP, MF_DEPTH_PREPASS, MF_NO_DEPTH, MF_ALPHA_HASH, MF_SHADER, MF_GLOSSY = [1 << i for i in range(15)]
MF_BAKED = 1 << 16   # MF_SPECULAR (1 << 15) is the renderer's own

with open(__file__, "rb") as _f:
    SELF = _f.read()   # as it is now running: changed on disk meanwhile, old results would be kept under the new name
TEX_MAX = 256          # max texture edge on 3DS (hero textures may go to 512)
TEX_HERO = 512
# Godot's post-process saturation (0.26 in main) can't run in the PICA combiner together with the
# tonemap curve, so textures are partly desaturated here and light colours at runtime (docs/decisions.md).
TEX_SATURATION = 0.42
# printed documents read on screen (the waiver): uncompressed and up to 512 x 1024
DOC_TEX = ("models/release form",)
# printed in colour (the bloody form of ItemManager.GrabSpook): sized and stored as a document, its colours kept (the
# ink/paper rebuild above would grey the blood). As a plain texture it was cut to 256 and ETC-speckled.
PAPER_TEX = ("misc/release form bloody god",)
# the health counter's display icons (charges, round marks): hard-edged alpha in a sharp format, so they read
# as solid shapes on the small screen instead of ETC-speckled ghosts
SHARP_TEX = ("misc/defib charge", "misc/display round")
# full-screen images drawn at about the top screen's size (prefiltered to it)
SCREEN_TEX = ("misc/logo1 main buckshot",)
MENU_TEX_SATURATION = 0.36   # menu.tscn Environment adjustment_saturation


def desat(c, sat):
    """A material colour graded like the textures (the shells' red and blue are material colours)."""
    c = list(c)
    m = sum(c[:3]) / 3.0
    for i in range(3):
        c[i] = m + (c[i] - m) * sat
    return c

# Label3D text the original fills in at runtime (the player's signed name); baked with a stand-in.
LABEL_DEFAULTS = {"text_player": "PLAYER"}
# Labels the game redraws at runtime into their own texture (the signed name): their bake layout goes to layout.txt.
RUNTIME_LABELS = ("text_player", "indicator_player win")


class Pool:
    """u32-word pool; floats and ints share it."""
    def __init__(self):
        self.w = bytearray()
    def off(self):
        return len(self.w) // 4
    def f(self, *vals):
        o = self.off()
        for v in vals:
            self.w += struct.pack("<f", float(v))
        return o
    def i(self, *vals):
        o = self.off()
        for v in vals:
            self.w += struct.pack("<i", int(v))
        return o
    def u(self, *vals):
        o = self.off()
        for v in vals:
            self.w += struct.pack("<I", int(v) & 0xFFFFFFFF)
        return o


class Strings:
    def __init__(self):
        self.idx = {}
        self.lst = []
    def __call__(self, s):
        if s is None:
            return 0xFFFFFFFF
        s = str(s)
        if s not in self.idx:
            self.idx[s] = len(self.lst)
            self.lst.append(s)
        return self.idx[s]
    def blob(self):
        offs, data = [], bytearray()
        for s in self.lst:
            offs.append(len(data))
            data += s.encode("utf-8") + b"\0"
        while len(data) % 4:
            data += b"\0"
        return struct.pack("<%dI" % len(offs), *offs) + bytes(data)


# ---------------------------------------------------------------------------------------- math
def basis_cols(xf):
    # dump order: basis.x (col0), basis.y (col1), basis.z (col2), origin
    return np.array([xf[0:3], xf[3:6], xf[6:9]]).T, np.array(xf[9:12])


def decompose(xf):
    B, o = basis_cols(xf)
    sx, sy, sz = (np.linalg.norm(B[:, i]) for i in range(3))
    if np.linalg.det(B) < 0:
        sx = -sx
    S = np.array([sx, sy, sz])
    S = np.where(np.abs(S) < 1e-8, 1e-8, S)
    Rm = B / S
    # shear check
    lossy = abs(np.dot(Rm[:, 0], Rm[:, 1])) > 1e-3 or abs(np.dot(Rm[:, 0], Rm[:, 2])) > 1e-3 or abs(np.dot(Rm[:, 1], Rm[:, 2])) > 1e-3
    return o, euler_yxz(Rm), S, lossy


def euler_yxz(m):
    # Godot Basis::get_euler(EULER_ORDER_YXZ)
    m12 = m[1, 2]
    if m12 < 0.9999999:
        if m12 > -0.9999999:
            if m[1, 0] == 0 and m[0, 1] == 0 and m[0, 2] == 0 and m[2, 0] == 0 and m[0, 0] == 1:
                return [math.atan2(-m12, m[1, 1]), 0.0, 0.0]
            return [math.asin(-m12), math.atan2(m[0, 2], m[2, 2]), math.atan2(m[1, 0], m[1, 1])]
        return [math.pi / 2, math.atan2(m[0, 1], m[0, 0]), 0.0]
    return [-math.pi / 2, -math.atan2(m[0, 1], m[0, 0]), 0.0]


# ---------------------------------------------------------------------------------------- packer
STATUE = "vellon statue1"   # its node in the update's main.tscn


class Packer:
    def __init__(self, game_dir, romfs, dump_dir, budget):
        self.game = game_dir
        self.romfs = romfs
        self.dump = dump_dir
        self.budget = budget
        self.tex_jobs = {}     # key -> (src png, out path, max edge, has_alpha)
        self.hero_tex = set()  # texture ids used by hero meshes (larger size cap)
        self.layout_extra = []  # extra layout.txt lines found while packing (blinkers)
        self.nomip_tex = set()  # label textures drawn without mips
        self.sharp_src = set()  # embedded counter icons (SHARP_TEX by their import path)
        self.mask_tex = set()  # glowing display shapes and label text: white + alpha, sharp format
        self.snd_jobs = {}
        self.stats = {}
        # the v2.2.0 update's scenes (tools/dump_update.sh), when they were dumped
        up = os.path.join(dump_dir, "..", "..", "dump220", "scenes")
        self.update = up if os.path.isfile(os.path.join(up, "main.json")) else None

    def scene_dump(self, name):
        """The dump a scene is read from: the update's for the ones the port takes from it."""
        return self.update if self.update and name in ("heaven", "statue") else self.dump

    # ---- textures (shared across scenes, keyed by source) ----
    def texture(self, t, emb_dir):
        if t is None:
            return -1, False
        src = None
        p = t.get("path", "")
        own = os.path.join(self.game, p[6:]) if p.startswith("res://") and "::" not in p else None
        if t.get("embedded_png") and self.update and emb_dir.startswith(self.update) and own and os.path.isfile(own):
            src = own   # a texture both versions have: once in the romfs
        elif t.get("embedded_png"):
            src = os.path.join(emb_dir, t["embedded_png"])
            if any(k in t.get("load_path", "") for k in ("defib charge",)):
                self.sharp_src.add(os.path.normcase(os.path.abspath(src)))
        elif p.startswith("res://") and "::" not in p:
            src = os.path.join(self.game, p[6:])
        if not src or not os.path.isfile(src):
            return -1, False
        key = os.path.normcase(os.path.abspath(src))
        sat = getattr(self, "tex_sat", TEX_SATURATION)
        if sat != TEX_SATURATION:
            key += "|sat%.3f" % sat   # a scene graded differently gets its own copy
        if key not in self.tex_jobs:
            tid = len(self.tex_jobs)
            self.tex_jobs[key] = {"id": tid, "src": src, "w": t.get("w", 0), "h": t.get("h", 0), "sat": sat}
            if t.get("shape"):
                self.tex_jobs[key]["shape"] = True
            if t.get("icon"):
                self.tex_jobs[key]["icon"] = True
            if t.get("picture"):   # shown as it is: a finished frame of the original's
                self.tex_jobs[key].update(sat=1.0, edge=1024, gain=1.0)
            name = p + "|" + t.get("load_path", "")
            for part, edge, *gain in getattr(self, "true_colour", ()):
                if part in name:
                    self.tex_jobs[key]["edge"] = edge
                    if gain:
                        self.tex_jobs[key]["gain"] = gain[0]
        return self.tex_jobs[key]["id"], True

    def sound(self, a):
        if a is None:
            return -1
        p = a.get("path", "")
        if a.get("class") == "AudioStreamRandomizer" and a.get("streams"):
            return -1  # resolved by caller
        if not p.startswith("res://") or "::" in p:
            return -1
        src = os.path.join(self.game, p[6:])
        if not os.path.isfile(src):
            return -1
        key = os.path.normcase(os.path.abspath(src))
        if key not in self.snd_jobs:
            self.snd_jobs[key] = {"id": len(self.snd_jobs), "src": src, "res": p,
                "length": a.get("length", 0), "loop": bool(a.get("loop", False)),
                "loop_offset": a.get("loop_offset", 0)}
        return self.snd_jobs[key]["id"]

    # ---- one scene ----
    def read_dump(self, name):
        """The scene's dump, its binary arrays and its folder (tools/pack_table.py cuts the multiplayer scenes down here)."""
        src_dump = self.scene_dump(name)
        whole = "main" if name == "statue" else name
        with open(os.path.join(src_dump, whole + ".json"), encoding="utf-8") as f:
            D = json.load(f)
        with open(os.path.join(src_dump, whole + ".bin"), "rb") as f:
            BIN = f.read()
        if name == "statue":
            # StatueManager's statue, out of the update's main scene: placed as a prop, in table coordinates
            keep = [n for n in D["nodes"] if n["path"] == STATUE or n["path"].startswith(STATUE + "/")]
            new = {n["path"]: i for i, n in enumerate(keep)}
            for n in keep:
                n["parent"] = new.get(n["path"].rpartition("/")[0], -1)
                n["children"] = [i for i, c in enumerate(keep) if c["path"].rpartition("/")[0] == n["path"]]
            keep[0]["visible"] = True
            D["nodes"], D["script_vars"] = keep, {}
        return D, BIN, src_dump

    def pack_scene(self, name):
        D, BIN, src_dump = self.read_dump(name)
        emb_dir = os.path.join(src_dump, "embedded")
        R = D["resources"]
        N = D["nodes"]
        S = Strings()
        P = Pool()
        S("")  # index 0 = empty
        path_to_idx = {n["path"]: i for i, n in enumerate(N)}

        def res(h):
            return R[h[0]][h[1]] if h else None

        # ---------------- sounds (needed by nodes and anim tracks)
        snd_map = {}
        def snd(h):
            if not h:
                return -1
            k = tuple(h)
            if k in snd_map:
                return snd_map[k]
            a = res(h)
            if a.get("class") == "AudioStreamRandomizer" and a.get("streams"):
                sid = snd(a["streams"][0])
            else:
                sid = self.sound(a)
            snd_map[k] = sid
            return sid

        # ---------------- textures / materials
        tex_local = {}
        def tex(h):
            if not h:
                return -1
            k = tuple(h)
            if k not in tex_local:
                tid, ok = self.texture(res(h), emb_dir)
                tex_local[k] = tid
            return tex_local[k]

        mats = []
        mat_map = {}
        def mat(h):
            if not h:
                return -1
            k = tuple(h)
            if k in mat_map:
                return mat_map[k]
            m = res(h)
            mi = len(mats)
            mat_map[k] = mi
            mats.append(None)
            rec = {"flags": 0, "albedo": [1, 1, 1, 1], "tex": -1, "emis": [0, 0, 0], "emis_e": 0.0,
                   "emis_tex": -1, "uvs": [1, 1, 1], "uvo": [0, 0, 0], "scissor": 0.5, "prio": 0, "next": -1,
                   "name": m.get("name") or m.get("path") or ""}
            if m["class"] == "StandardMaterial3D" or m["class"] == "ORMMaterial3D":
                fl = 0
                if m.get("shading_mode") == 0:
                    fl |= MF_UNSHADED
                tr = m.get("transparency", 0)
                if tr == 1:
                    fl |= MF_ALPHA
                elif tr == 2:
                    fl |= MF_SCISSOR
                elif tr == 3:
                    fl |= MF_ALPHA_HASH
                elif tr == 4:
                    fl |= MF_ALPHA | MF_DEPTH_PREPASS
                cm = m.get("cull_mode", 0)
                if cm == 2:
                    fl |= MF_CULL_NONE
                elif cm == 1:
                    fl |= MF_CULL_FRONT
                if m.get("emission_enabled"):
                    fl |= MF_EMISSION
                if m.get("blend_mode") == 1:
                    fl |= MF_ADD
                if m.get("billboard_mode", 0) != 0:
                    fl |= MF_BILLBOARD
                if m.get("texture_filter") in (0, 2):
                    fl |= MF_NEAREST
                if not m.get("texture_repeat", True):
                    fl |= MF_CLAMP
                if m.get("no_depth_test"):
                    fl |= MF_NO_DEPTH
                if (m.get("roughness", 1.0) or 0) < 0.1 and not m.get("albedo_texture"):
                    fl |= MF_GLOSSY
                if "baked" in m:
                    fl |= MF_BAKED   # its corners carry their light (table_outside.py), over this scale; 0: a finished picture
                    rec["emis_e"] = m["baked"]
                rec["flags"] = fl
                rec["albedo"] = desat(m.get("albedo_color") or [1, 1, 1, 1], getattr(self, "tex_sat", TEX_SATURATION))
                rec["tex"] = tex(m.get("albedo_texture"))
                em = m.get("emission") or [0, 0, 0, 1]
                if (fl & MF_EMISSION) and not m.get("emission_texture") and rec["tex"] >= 0 and \
                        max(em[:3]) * (m.get("emission_energy_multiplier", 1.0) or 0) >= 0.5:
                    # a glowing display shape (renderer draws it in its glow colour): keep only its alpha
                    self.mask_tex.add(rec["tex"])
                if fl & MF_EMISSION:
                    rec["emis"] = (m.get("emission") or [0, 0, 0, 1])[:3]
                    rec["emis_e"] = m.get("emission_energy_multiplier", 1.0) or 0.0
                    rec["emis_tex"] = tex(m.get("emission_texture"))
                rec["uvs"] = m.get("uv1_scale") or [1, 1, 1]
                rec["uvo"] = m.get("uv1_offset") or [0, 0, 0]
                rec["scissor"] = m.get("alpha_scissor_threshold", 0.5)
            else:
                rec["flags"] = MF_SHADER | MF_UNSHADED
            rec["prio"] = m.get("render_priority", 0)
            if m.get("next_pass"):
                rec["next"] = mat(m["next_pass"])
            mats.append(None)
            mats.pop()
            mats[mi] = rec
            return mi

        # ---------------- meshes
        vblob = bytearray()
        iblob = bytearray()
        sblob = bytearray()   # skin attributes (bone idx u8x4, weights f32x4) for CPU skinning
        meshes, surfaces = [], []
        mesh_map = {}
        tri_in = tri_out = 0

        def arr(s, key, dt, comp):
            if key not in s:
                return None
            off, size = s[key]
            return np.frombuffer(BIN, dtype=dt, count=size // np.dtype(dt).itemsize, offset=off).reshape(-1, comp)

        def mesh(h, node_path):
            nonlocal tri_in, tri_out
            if not h:
                return -1
            k = tuple(h)
            if k in mesh_map:
                return mesh_map[k]
            m = res(h)
            first = len(surfaces)
            for s in m["surfaces"]:
                if s.get("primitive", 3) != 3 or s["count"] == 0:
                    continue
                pos = arr(s, "vertex", np.float32, 3).astype(np.float32)
                nrm = arr(s, "normal", np.float32, 3)
                uv = arr(s, "uv", np.float32, 2)
                idx = arr(s, "index", np.int32, 1)
                nv = len(pos)
                if nrm is None:
                    nrm = np.zeros((nv, 3), np.float32); nrm[:, 1] = 1
                if uv is None:
                    uv = np.zeros((nv, 2), np.float32)
                idx = (idx.reshape(-1) if idx is not None else np.arange(nv)).astype(np.uint32)
                # Godot stores clockwise front faces; the 3DS renderer uses the same winding (see renderer).
                bones = weights = None
                if "bones" in s and "weights" in s:
                    bpv = s.get("bones_per_vertex", 4)
                    bones = arr(s, "bones", np.int32, bpv)[:, :4]
                    weights = arr(s, "weights", np.float32, bpv)[:, :4]
                tri_in += len(idx) // 3
                idx, pos, nrm, uv = self.reduce(idx, pos, nrm, uv, node_path)
                nv = len(pos)
                tri_out += len(idx) // 3
                # compact unused vertices
                used = np.unique(idx)
                remap = np.full(nv, -1, np.int64); remap[used] = np.arange(len(used))
                idx = remap[idx].astype(np.uint16) if len(used) < 65536 else None
                if idx is None:
                    raise SystemExit("surface too big after simplify: %s" % node_path)
                pos, nrm, uv = pos[used], nrm[used], uv[used]
                if bones is not None:
                    bones, weights = bones[used], weights[used]
                n8 = np.clip(np.round(nrm * 127), -127, 127).astype(np.int8)
                vtx = np.zeros(len(used), dtype=[("p", "<f4", 3), ("n", "i1", 4), ("t", "<f4", 2)])
                vtx["p"] = pos
                vtx["n"][:, :3] = n8
                if "share" in s:   # MF_BAKED: how much of the corner's light comes from the lamp that flickers
                    vtx["n"][:, 3] = np.round(np.asarray(s["share"])[used] * 127).astype(np.int8)
                vtx["t"] = uv
                while len(vblob) % 16:
                    vblob.append(0)
                voff = len(vblob)
                vblob.extend(vtx.tobytes())
                while len(iblob) % 16:
                    iblob.append(0)
                ioff = len(iblob)
                iblob.extend(idx.tobytes())
                skoff = 0xFFFFFFFF
                if bones is not None:
                    while len(sblob) % 16:
                        sblob.append(0)
                    skoff = len(sblob)
                    sblob.extend(np.clip(bones, 0, 255).astype(np.uint8).tobytes())
                    sblob.extend(weights.astype(np.float32).tobytes())
                lo, hi = pos.min(0), pos.max(0)
                if any(hk in node_path for hk in self.budget.keep):
                    _mi = mat(s.get("material"))
                    if _mi is not None and _mi >= 0 and mats[_mi] and mats[_mi].get("tex", -1) >= 0:
                        self.hero_tex.add(mats[_mi]["tex"])
                surfaces.append({"mat": mat(s.get("material")), "voff": voff, "vcount": len(used),
                                 "ioff": ioff, "icount": len(idx), "skin": skoff,
                                 "aabb": list(lo) + list(hi)})
            mi = len(meshes)
            al = [s["aabb"] for s in surfaces[first:]]
            if al:
                a = np.array(al)
                aabb = list(a[:, :3].min(0)) + list(a[:, 3:].max(0))
            else:
                aabb = [0] * 6
            meshes.append({"first": first, "count": len(surfaces) - first, "aabb": aabb})
            mesh_map[k] = mi
            return mi

        # ---------------- skins
        skins, skin_map = [], {}
        def skin(h):
            if not h:
                return -1
            k = tuple(h)
            if k in skin_map:
                return skin_map[k]
            sk = res(h)
            off = P.off()
            P.u(len(sk["binds"]))
            for b in sk["binds"]:
                P.i(b["bone"]); P.u(S(b["name"])); P.f(*b["pose"])
            skin_map[k] = len(skins)
            skins.append(off)
            return skin_map[k]

        # ---------------- blinkers (main): LEDs whose surface swaps between two materials at random
        # intervals (BlinkerBranch). The two materials are added to this scene; layout.txt lists them.
        if name == "main":
            self.layout_extra += self.blinkers(R, mat)

        # ---------------- nodes
        node_recs = []
        for i, n in enumerate(N):
            t = NT.get(n["type"], 0)
            flags = 0
            if n.get("visible", True):
                flags |= NF_VISIBLE
            if n.get("top_level"):
                flags |= NF_TOP_LEVEL
            pos, rot, scl, mtx = [0, 0, 0], [0, 0, 0], [1, 1, 1], None
            if "xf" in n:
                o, e, s3, lossy = decompose(n["xf"])
                pos, rot, scl = list(o), list(e), list(s3)
                if lossy:
                    flags |= NF_HAS_MATRIX
                    mtx = n["xf"]
            rec = {"name": S(n["name"]), "parent": n["parent"], "type": t, "flags": flags,
                   "pos": pos, "rot": rot, "scl": scl, "mesh": -1, "mato": -1, "surfo": 0xFFFFFFFF,
                   "skin": -1, "skel": -1, "extra": 0xFFFFFFFF, "layers": n.get("layers", 1), "transp": n.get("transparency", 0.0),
                   "path": S(n["path"])}
            if mtx:
                rec["extra_mtx"] = P.f(*mtx)
            if "mesh" in n and n["mesh"]:
                rec["mesh"] = mesh(n["mesh"], n["path"])
                so = n.get("surface_override") or []
                if any(x for x in so):
                    rec["surfo"] = P.off()
                    P.u(len(so))
                    for x in so:
                        P.i(mat(x) if x else -1)
            if n.get("material_override"):
                rec["mato"] = mat(n["material_override"])
            if n.get("skin"):
                rec["skin"] = skin(n["skin"])
            if n["type"] == "MeshInstance3D" and n.get("skeleton"):
                # resolve skeleton NodePath relative to this node
                sp = resolve(n["path"], n["skeleton"], path_to_idx)
                rec["skel"] = sp
            if "light" in n:
                L = n["light"]
                rec["extra"] = P.f(*L["color"][:3], L["energy"], L.get("range", 0), L.get("atten", 1),
                                   1.0 if L.get("negative") else 0.0, L.get("angle", 0), L.get("angle_atten", 1))
                P.u(L.get("cull_mask", 0xFFFFFFFF))
                P.u(1 if L.get("shadow") else 0)
            if "camera" in n:
                C = n["camera"]
                rec["extra"] = P.f(C["fov"], C["near"], C["far"], 1.0 if C.get("current") else 0.0, C.get("keep_aspect", 1))
                P.u(C.get("cull_mask", 0xFFFFF))
            if "bones" in n:
                rec["extra"] = P.u(len(n["bones"]))
                for b in n["bones"]:
                    P.u(S(b["name"])); P.i(b["parent"])
                    o, e, s3, _ = decompose(b["rest"])
                    P.f(*b["pos"], *b["rot"], *b["scl"])  # current pose (TRS, quat)
                    P.f(*b["rest"])                       # rest matrix (12)
            if "bone_name" in n:
                rec["extra"] = P.u(S(n["bone_name"])); P.i(n.get("bone_idx", -1))
            if "label3d" in n and not n["label3d"].get("text") and n["name"] in LABEL_DEFAULTS:
                n["label3d"]["text"] = LABEL_DEFAULTS[n["name"]]
            if "label3d" in n and n["label3d"].get("text"):
                # Label3D: the text is drawn once, at pack time, with the game's own font into a texture
                # on a quad (the 3DS has no runtime font for 3D text).
                lm = self.label_mesh(n["label3d"], R, emb_dir, n["path"], tex, mats, meshes, surfaces, vblob, iblob)
                if lm:
                    rec["mesh"], rec["mato"] = lm
            if "label3d" in n:
                L = n["label3d"]
                rec["extra"] = P.u(S(L["text"]), S(font_path(R, L.get("font"))))
                P.f(L["font_size"], L["pixel_size"], *L["modulate"], *L["outline_modulate"], L["outline_size"],
                    L["width"], L["line_spacing"], *(L["offset"] or [0, 0]))
                P.i(L["h_align"], L["v_align"], L["billboard"], 1 if L["no_depth_test"] else 0,
                    L["autowrap"], 1 if L["uppercase"] else 0, L["render_priority"], 1 if L.get("double_sided") else 0,
                    1 if L.get("shaded") else 0)
            if "audio" in n:
                A = n["audio"]
                rec["extra"] = P.i(snd(A.get("stream")))
                P.f(A["volume_db"], A["pitch"], 1.0 if A["autoplay"] else 0.0, A.get("max_db", 3), A.get("unit_size", 10))
                P.u(S(A.get("bus", "Master")))
            if "particles" in n:
                Pt = n["particles"]
                pm = Pt.get("process") or {}
                rec["extra"] = P.f(Pt["amount"], Pt["lifetime"], 1 if Pt["emitting"] else 0, 1 if Pt["one_shot"] else 0,
                                   Pt["explosiveness"], Pt["randomness"], Pt["speed_scale"], 1 if Pt["local_coords"] else 0)
                P.f(*(pm.get("direction") or [1, 0, 0]), pm.get("spread", 45), pm.get("initial_velocity_min", 0),
                    pm.get("initial_velocity_max", 0), *(pm.get("gravity") or [0, -9.8, 0]),
                    pm.get("scale_min", 1), pm.get("scale_max", 1), pm.get("damping_min", 0), pm.get("damping_max", 0))
                P.i(mesh(Pt["draw_pass"], n["path"] + "#draw") if Pt.get("draw_pass") else -1)
                P.f(*color_of(pm.get("color")))
                # the scale curve's two ends (a CurveTexture of a Curve; linear between), [1, 1] when there is none
                c0, c1 = 1.0, 1.0
                sc_ref = pm.get("scale_curve")
                if isinstance(sc_ref, dict) and "_ref" in sc_ref:
                    def res_by(kind, i):
                        r = R.get(kind) or {}
                        return r.get(str(i)) if isinstance(r, dict) else (r[i] if i < len(r) else None)
                    t = res_by(*sc_ref["_ref"])
                    cref = ((t or {}).get("props") or {}).get("curve")
                    cv = res_by(*cref["_ref"]) if isinstance(cref, dict) and "_ref" in cref else None
                    pts = [v for v in ((cv or {}).get("_data") or []) if isinstance(v, list)]
                    if pts: c0, c1 = pts[0][1], pts[-1][1]
                P.f(c0, c1)
            if "shape" in n:
                sh = n["shape"]
                c = sh["_class"]
                kind = {"BoxShape3D": 1, "SphereShape3D": 2, "CapsuleShape3D": 3, "CylinderShape3D": 4}.get(c, 0)
                size = sh.get("size") or [sh.get("radius", 0.5) * 2, sh.get("height", 1.0), sh.get("radius", 0.5) * 2]
                rec["extra"] = P.i(kind, 1 if n.get("disabled") else 0); P.f(*size)
            if "rect" in n:
                rect = n["rect"]
                th = n.get("theme", {})
                text = (n.get("label") or {}).get("text") or (n.get("button") or {}).get("text") or ""
                tid = tex((n.get("texrect") or {}).get("texture"))
                rec["extra"] = P.f(*rect, *n.get("modulate", [1, 1, 1, 1]), *n.get("self_modulate", [1, 1, 1, 1]),
                                   *(n.get("color") or th.get("font_color") or [1, 1, 1, 1]), th.get("font_size", 16))
                P.u(S(text), S(font_path(R, th.get("font"))))
                P.i(tid, (n.get("label") or {}).get("h_align", 0), (n.get("label") or {}).get("v_align", 0))
            if "environment" in n:
                E = n["environment"]
                rec["extra"] = P.f(*E.get("ambient_light_color", [0, 0, 0, 1])[:3], E.get("ambient_light_energy", 0),
                                   E.get("tonemap_mode", 0), E.get("tonemap_exposure", 1), E.get("tonemap_white", 1),
                                   1 if E.get("adjustment_enabled") else 0, E.get("adjustment_brightness", 1),
                                   E.get("adjustment_contrast", 1), E.get("adjustment_saturation", 1),
                                   1 if E.get("fog_enabled") else 0,
                                   *[c * E.get("fog_light_energy", 1) for c in E.get("fog_light_color", [0.518, 0.553, 0.608, 1])[:3]],
                                   E.get("fog_density", 0), *E.get("background_color", [0, 0, 0, 1])[:3])
            node_recs.append(rec)

        # ---------------- animation players
        players, anims, tracks = [], [], []
        for i, n in enumerate(N):
            if "anim" not in n:
                continue
            A = n["anim"]
            first = len(anims)
            for an, a in A["animations"].items():
                tfirst = len(tracks)
                for t in a["tracks"]:
                    tr = self.track(t, path_to_idx, S, P, snd, N)
                    if tr and tr["prop"] == 0 and t.get("target_type") == "Node" and ":" in t["sub"]:
                        var, prop_name = t["sub"].split(":", 1)
                        ref = D["script_vars"].get(t["target"], {}).get(var)
                        if isinstance(ref, dict) and ref.get("_ref") and ref["_ref"][0] == "material":
                            tr["bone"] = mat(ref["_ref"])
                            tr["prop"] = PROP["nodemat:" + prop_name] if ("nodemat:" + prop_name) in PROP else 0
                    if tr:
                        tracks.append(tr)
                anims.append({"name": S(an), "length": a["length"], "loop": a["loop"], "first": tfirst,
                              "count": len(tracks) - tfirst})
            players.append({"node": i, "first": first, "count": len(anims) - first,
                            "autoplay": S(A.get("autoplay") or ""), "speed": A.get("speed", 1.0),
                            "current": S(A.get("current") or "")})

        # ---------------- script variables (paths of nodes the logic uses), as "key=value" strings
        sv_off = P.off()
        sv = D.get("script_vars", {})
        P.u(len(sv))
        for path, vars_ in sv.items():
            P.i(path_to_idx.get(path, -1)); P.u(S(vars_.get("_script", "")))

        self.stats[name] = {"tris_in": tri_in, "tris_out": tri_out, "nodes": len(N), "meshes": len(meshes),
                            "surfaces": len(surfaces), "materials": len(mats), "anims": len(anims),
                            "vbytes": len(vblob), "ibytes": len(iblob)}
        # ---------------- write
        out = os.path.join(self.romfs, "scenes", name + ".bsc")
        os.makedirs(os.path.dirname(out), exist_ok=True)
        self.write(out, S, P, node_recs, meshes, surfaces, mats, players, anims, tracks, skins, vblob, iblob, sblob, sv_off)
        # debug listing
        with open(os.path.join(self.dump, name + "_nodes.txt"), "w", encoding="utf-8") as f:
            for i, n in enumerate(N):
                f.write("%d\t%s\t%s\n" % (i, n["type"], n["path"]))

    def blinkers(self, R, mat):
        import re
        txt = open(os.path.join(self.game, "scenes", "main.tscn"), encoding="utf-8").read()
        ext = dict(re.findall(r'\[ext_resource [^\]]*path="([^"]+)" id="([^"]+)"\]', txt))
        ext = {v: k for k, v in ext.items()}            # id -> path
        by_path = {r.get("path"): ["material", i] for i, r in enumerate(R.get("material", [])) if isinstance(r, dict)}
        sid = None
        for path, i in ((p, i) for i, p in ext.items()):
            if path.endswith("scripts/BlinkerBranch.gd"):
                sid = i
        out = []
        for b in re.split(r"\n(?=\[)", txt):
            if sid is None or 'script = ExtResource("%s")' % sid not in b:
                continue
            par = re.search(r'parent="([^"]+)"', b).group(1)
            f = lambda k: (re.search(k + r' = (\S+)', b) or [None, None])[1]
            m = []
            for k in ("mat_1", "mat_2"):
                v = f(k)
                rid = re.search(r'ExtResource\("([^"]+)"\)', v or "")
                h = by_path.get(ext.get(rid.group(1))) if rid else None
                m.append(mat(h) if h else -1)
            out.append("blinker|%s|%d|%d|%s|%s" % (par, m[0], m[1], f("delay_range1") or "0.5", f("delay_range2") or "1"))
        print("blinkers: %d" % len(out))
        return out

    def label_mesh(self, L, R, emb_dir, node_path, tex, mats, meshes, surfaces, vblob, iblob):
        from PIL import Image, ImageDraw, ImageFont
        fp = font_path(R, L.get("font"))
        if not fp.startswith("res://"):
            return None
        src = os.path.join(self.game, fp[6:])
        if not os.path.isfile(src):
            return None
        text = L["text"].upper() if L.get("uppercase") else L["text"]
        base = node_path.split("/")[-1]
        signed = base.startswith("letter_signed_")
        if signed:
            text = "W"   # SignatureManager stamps one letter here at runtime: a quad the widest letter fits
        # the bathroom CRT: its stats numbers (LeaderboardManager.UpdateStats) and partition counters
        # (PartitionBranch), written at runtime in its monospaced font
        crt = "crt screen main/" in node_path and (base.startswith("stats_") or
                                                   (base.startswith("part") and base[4:].isdigit()))
        if crt and base.startswith("stats_"):
            text = "0000000000"   # room for ten digits, right-aligned like the label
        runtime = base in RUNTIME_LABELS or signed or crt
        size = int(L.get("font_size", 32))
        # draw at a modest size (the texture would be shrunk to the budget anyway, which garbles thin glyphs)
        raster = min(size, 40)
        k = size / raster
        font = ImageFont.truetype(src, raster)
        x0, y0, x1, y1 = font.getbbox(text)
        asc, desc = font.getmetrics()
        w, h = max(1, x1), asc + desc
        pad = 2
        im = Image.new("RGBA", (w + 2 * pad, h + 2 * pad), (255, 255, 255, 0))
        ImageDraw.Draw(im).text((pad, pad), text, font=font, fill=(255, 255, 255, 255))
        name = "label_%08x.png" % (zlib.crc32((node_path + text).encode()) & 0xFFFFFFFF)
        os.makedirs(emb_dir, exist_ok=True)
        im.save(os.path.join(emb_dir, name))
        tid, ok = self.texture({"embedded_png": name, "w": im.width, "h": im.height}, emb_dir)
        if not ok:
            return None
        gfile = "serifglyphs.bin" if signed else "crtglyphs.bin" if crt else "counterglyphs.bin"
        if runtime and gfile not in getattr(self, "glyphs_done", set()):
            # the font's glyphs at the bake's raster size, for composing the signed name at runtime:
            # "BRG1", line height, count, then per glyph: char, advance, width, alpha bytes (width x height)
            self.glyphs_done = getattr(self, "glyphs_done", set()) | {gfile}
            H = asc + desc
            out = bytearray(b"BRG1") + struct.pack("<HH", H, 0)
            chars = " !'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
            out[6:8] = struct.pack("<H", len(chars))
            for ch in chars:
                adv = int(round(font.getlength(ch)))
                gw = max(1, adv, font.getbbox(ch)[2] if ch != " " else 1)
                g = Image.new("L", (gw, H), 0)
                ImageDraw.Draw(g).text((0, 0), ch, font=font, fill=255)
                out += struct.pack("<BBH", ord(ch), adv, gw) + g.tobytes()
            os.makedirs(os.path.join(self.romfs, "ui"), exist_ok=True)
            with open(os.path.join(self.romfs, "ui", gfile), "wb") as f:
                f.write(out)
        if runtime:
            # label|path|image w|h|raster px|pad|h_align|ascent|descent
            self.layout_extra.append("label|%s|%d|%d|%d|%d|%d|%d|%d" % (node_path, im.width, im.height, raster, pad,
                                     L.get("h_align", 1), asc, desc))
        self.mask_tex.add(tid)
        if "health counter" in node_path or "crt screen main/" in node_path:
            self.nomip_tex.add(tid)   # the counter's small display text: mips smear it (the logo keeps them)
        ps = L.get("pixel_size", 0.005) * k
        W, H = im.width * ps, im.height * ps
        ha, va = L.get("h_align", 1), L.get("v_align", 1)
        off = L.get("offset") or [0, 0]
        left = {0: 0.0, 1: -W / 2, 2: -W}.get(ha, -W / 2) + off[0] * ps / k
        top = {0: 0.0, 1: H / 2, 2: H}.get(va, H / 2) + off[1] * ps / k
        pos = np.array([[left, top, 0], [left + W, top, 0], [left + W, top - H, 0], [left, top - H, 0]], np.float32)
        vtx = np.zeros(4, dtype=[("p", "<f4", 3), ("n", "i1", 4), ("t", "<f4", 2)])
        vtx["p"] = pos
        vtx["n"][:, 2] = 127
        vtx["t"] = [[0, 0], [1, 0], [1, 1], [0, 1]]
        idx = np.array([0, 1, 2, 0, 2, 3], np.uint16)
        while len(vblob) % 16:
            vblob.append(0)
        voff = len(vblob); vblob.extend(vtx.tobytes())
        while len(iblob) % 16:
            iblob.append(0)
        ioff = len(iblob); iblob.extend(idx.tobytes())
        mi = len(mats)
        # Label3D text glows in the original (glow + tonemapping wash it toward white); match the
        # renderer's glowing displays (kPhosphorWhite in renderer3d.cpp)
        mod = list(L.get("modulate", [1, 1, 1, 1]))
        mod = [c * 0.49 + 0.51 for c in mod[:3]] + [mod[3]]
        mats.append({"flags": MF_UNSHADED | MF_ALPHA | MF_CULL_NONE, "albedo": mod,
                     "tex": tid, "emis": [0, 0, 0], "emis_e": 0.0, "emis_tex": -1, "uvs": [1, 1, 1], "uvo": [0, 0, 0],
                     "scissor": 0.5, "prio": L.get("render_priority", 0), "next": -1, "name": "label3d"})
        first = len(surfaces)
        surfaces.append({"mat": mi, "voff": voff, "vcount": 4, "ioff": ioff, "icount": 6, "skin": 0xFFFFFFFF,
                         "aabb": list(pos.min(0)) + list(pos.max(0))})
        meshes.append({"first": first, "count": 1, "aabb": list(pos.min(0)) + list(pos.max(0))})
        return len(meshes) - 1, mi

    def reduce(self, idx, pos, nrm, uv, node_path):
        """The surface cut to its budget; the table's packer may make new vertices for it."""
        return self.simplify(idx, pos, nrm, uv, node_path), pos, nrm, uv

    def simplify(self, idx, pos, nrm, uv, node_path):
        ntri = len(idx) // 3
        target = self.budget.target(node_path, ntri)
        if mo is None or target >= ntri or ntri < 64:
            return idx
        err = self.budget.error(node_path)
        attrs = np.ascontiguousarray(np.hstack([nrm, uv]).astype(np.float32))
        w = np.array([0.5, 0.5, 0.5, 1.0, 1.0], np.float32)
        dst = np.zeros(len(idx), np.uint32)
        src = np.ascontiguousarray(idx.astype(np.uint32))
        p = np.ascontiguousarray(pos.astype(np.float32))
        try:
            n = mo.simplify_with_attributes(dst, src, p, attrs, w, target_index_count=target * 3, target_error=err)
        except Exception:
            n = mo.simplify(dst, src, p, target_index_count=target * 3, target_error=err)
        if n > target * 3 * 1.5:
            # Flat-shaded exports split every vertex, so every edge is a seam and the topology-preserving
            # simplifier cannot collapse anything. The sloppy simplifier still only reuses original vertices.
            n2 = mo.simplify_sloppy(dst, src, p, target_index_count=target * 3, target_error=err)
            if n2 >= 3:
                n = n2
        if n < 3:
            return idx
        return dst[:n]

    def track(self, t, path_to_idx, S, P, snd, N):
        ttype = t["type"]
        target = path_to_idx.get(t["target"], -1) if t["target"] is not None else -1
        sub = t["sub"]
        prop = PROP.get(sub, 0)
        bone = -1
        if ttype in (1, 2, 3) and t.get("target_type") == "Skeleton3D":
            bones = N[target].get("bones", [])
            names = [b["name"] for b in bones]
            bone = names.index(sub) if sub in names else -1
        keys = t["keys"]
        off = P.off()
        vk = VK_FLOAT
        for k in keys:
            P.f(k["t"], k.get("tr", 1.0))
            if ttype == 5:   # method
                P.u(S(k["method"]), len(k["args"]))
                for a in k["args"]:
                    P.u(S(json.dumps(a)))
            elif ttype == 7:  # audio
                P.i(snd(k["stream"])); P.f(k.get("start", 0), k.get("end", 0))
            elif ttype == 6:  # bezier
                P.f(k["v"], *k["in"], *k["out"])
            elif ttype == 8:
                P.u(S(k["anim"]))
            else:
                v = k["v"]
                if isinstance(v, bool):
                    vk = VK_BOOL; P.f(1.0 if v else 0.0)
                elif isinstance(v, (int, float)):
                    vk = VK_FLOAT; P.f(v)
                elif isinstance(v, str):
                    vk = VK_STRING; P.u(S(v))
                elif isinstance(v, list):
                    if ttype == 2 or len(v) == 4 and sub in ("quaternion",):
                        vk = VK_QUAT
                    elif len(v) == 4:
                        vk = VK_COLOR
                    elif len(v) == 3:
                        vk = VK_VEC3
                    elif len(v) == 2:
                        vk = VK_VEC2
                    else:
                        vk = VK_FLOAT
                        v = (v + [0])[:1]
                    P.f(*v)
                elif isinstance(v, dict):
                    vk = VK_STRING; P.u(S(json.dumps(v)))
                else:
                    vk = VK_FLOAT; P.f(0)
        if ttype == 2:
            vk = VK_QUAT
        elif ttype in (1, 3):
            vk = VK_VEC3
        return {"type": ttype, "prop": prop, "node": target, "nkeys": len(keys), "off": off,
                "interp": t["interp"], "update": t.get("update", 0), "sub": S(sub), "bone": bone,
                "vk": vk, "enabled": 1 if t["enabled"] else 0, "loopwrap": 1 if t.get("loop_wrap", True) else 0}

    def write(self, out, S, P, nodes, meshes, surfaces, mats, players, anims, tracks, skins, vblob, iblob, sblob, sv_off):
        def pad16(b):
            while len(b) % 16:
                b += b"\0"
            return b
        # material names must be interned before the string table is serialized
        for m in mats:
            m["name_idx"] = S(m["name"])
        sec = []
        sec.append(S.blob())
        nb = bytearray()
        for r in nodes:
            nb += struct.pack("<IiHH3f3f3fiiIiiIIfI", r["name"], r["parent"], r["type"], r["flags"],
                              *r["pos"], *r["rot"], *r["scl"], r["mesh"], r["mato"], r["surfo"], r["skin"],
                              r["skel"], r["extra"], r["layers"], r["transp"], r["path"])
            nb += struct.pack("<I", r.get("extra_mtx", 0xFFFFFFFF))
        sec.append(bytes(nb))
        mb = b"".join(struct.pack("<II6f", m["first"], m["count"], *m["aabb"]) for m in meshes)
        sec.append(mb)
        sb = b"".join(struct.pack("<iIIIII6f", s["mat"], s["voff"], s["vcount"], s["ioff"], s["icount"], s["skin"], *s["aabb"]) for s in surfaces)
        sec.append(sb)
        matb = b"".join(struct.pack("<I4fi3ffi3f3ffiiI", m["flags"], *m["albedo"], m["tex"], *m["emis"], m["emis_e"],
                                    m["emis_tex"], *m["uvs"][:3], *m["uvo"][:3], m["scissor"], m["prio"], m["next"],
                                    m["name_idx"]) for m in mats)
        sec.append(matb)
        pb = b"".join(struct.pack("<iIIIfI", p["node"], p["first"], p["count"], p["autoplay"], p["speed"], p["current"]) for p in players)
        sec.append(pb)
        ab = b"".join(struct.pack("<IfiII", a["name"], a["length"], a["loop"], a["first"], a["count"]) for a in anims)
        sec.append(ab)
        tb = b"".join(struct.pack("<HHiIIHHIiHBB", t["type"], t["prop"], t["node"], t["nkeys"], t["off"], t["interp"],
                                  t["update"], t["sub"], t["bone"], t["vk"], t["enabled"], t["loopwrap"]) for t in tracks)
        sec.append(tb)
        skb = struct.pack("<%dI" % len(skins), *skins) if skins else b""
        sec.append(skb)
        sec.append(bytes(P.w))
        sec.append(bytes(vblob))
        sec.append(bytes(iblob))
        sec.append(bytes(sblob))
        counts = [len(S.lst), len(nodes), len(meshes), len(surfaces), len(mats), len(players), len(anims), len(tracks),
                  len(skins), P.off(), len(vblob), len(iblob), len(sblob)]
        header_size = 16 + 13 * 8
        offs = []
        body = bytearray()
        for s in sec:
            body = pad16(body)
            offs.append(header_size + len(body))
            body += s
        hdr = struct.pack("<4sIII", b"BRSC", VERSION, sv_off, len(NODE_TYPES))
        for c, o in zip(counts, offs):
            hdr += struct.pack("<II", c, o)
        assert len(hdr) == header_size
        with open(out, "wb") as f:
            f.write(hdr + bytes(body))

    # ---------------------------------------------------------------- textures
    # Converted files are kept in <dump>/convcache, named by everything that decides their bytes: the source's
    # contents, the job's settings, the converter and this script. A re-pack after a change to a scene or a mesh
    # budget then converts only what is new.
    def cache_name(self, src, tool, *settings):
        h = hashlib.sha256(SELF)
        st = os.stat(tool)
        h.update(repr((os.path.abspath(tool), st.st_size, st.st_mtime_ns, np.__version__, settings)).encode())
        with open(src, "rb") as f:
            h.update(f.read())
        return os.path.join(self.dump, "convcache", h.hexdigest())

    @staticmethod
    def cache_put(path, data):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = "%s.%d.tmp" % (path, os.getpid())
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, path)   # whole or not at all: an interrupted run leaves no half file behind

    def build_textures(self, tex3ds, workers=8):
        from PIL import Image
        from concurrent.futures import ThreadPoolExecutor
        out_dir = os.path.join(self.romfs, "tex")
        tmp = os.path.join(self.dump, "texwork")
        os.makedirs(out_dir, exist_ok=True)
        os.makedirs(tmp, exist_ok=True)
        meta = []
        def one(job):
            src = job["src"]
            dst = os.path.join(out_dir, "%d.t3x" % job["id"])
            kept = self.cache_name(src, tex3ds, "tex", os.path.relpath(src, self.game), job.get("sat"),
                                   job["id"] in self.hero_tex, job["id"] in self.mask_tex, job["id"] in self.nomip_tex,
                                   os.path.normcase(os.path.abspath(src)) in self.sharp_src,
                                   *(["true colour", job["edge"], job.get("gain", getattr(self, "true_gain", 1.0))] if "edge" in job else []),
                                   *(["shape"] if "shape" in job else []), *(["icon2"] if "icon" in job else []))
            if os.path.exists(kept + ".json"):
                shutil.copyfile(kept + ".t3x", dst)
                with open(kept + ".json", encoding="utf-8") as f:
                    return dict(json.load(f), id=job["id"])
            im = Image.open(src)
            if "shape" in job:   # a lamp's texture: only where it is lit, its colour is the material's
                im = Image.merge("RGB", [im.convert("RGB").getchannel(1)] * 3)
            has_alpha = im.mode in ("RGBA", "LA", "P") and (im.convert("RGBA").getextrema()[3][0] < 250)
            im = im.convert("RGBA" if has_alpha else "RGB")
            w, h = im.size
            doc = any(k in src.replace("\\", "/") for k in DOC_TEX)
            paper = any(k in src.replace("\\", "/") for k in PAPER_TEX)
            limit = 1024 if doc or paper else job["edge"] if "edge" in job else TEX_HERO if job["id"] in self.hero_tex else TEX_MAX
            def p2(x):
                v = 8
                while v < x and v < limit:
                    v *= 2
                return v
            tw, th = p2(w), p2(h)
            if "icon" in job:   # a lit symbol, drawn by its alpha alone: 4 bits a pixel at the original's size or above it
                limit = 512
                tw, th = max(128, p2(w)), max(128, p2(h))
            if doc or paper:   # printed paper: keep its aspect, no wider than 512
                tw = min(tw, 512)
            if paper:   # seen for 3 s, never taller on screen than the top screen's 240 lines: 256 x 512 is plenty
                tw, th = min(tw, 256), min(th, 512)
            if any(k in src.replace("\\", "/") for k in SCREEN_TEX):
                # a full-screen image (the title logo): averaged down to the top screen's own 400 x 240 first,
                # so its thin strokes become grey coverage instead of breaking up between pixel rows
                tw, th = 256, 128
                im = im.resize((tw, th), Image.BOX)
            elif (tw, th) != (w, h):
                im = im.resize((tw, th), Image.BOX if doc or paper else Image.LANCZOS if (tw < w or th < h) else Image.NEAREST)
            if doc:
                # print on paper: every pixel rebuilt between the ink and the paper colour from its brightness,
                # so edges stay neutral and the posterize step can't split them into green and blue
                a = np.asarray(im.convert("RGB")).astype(np.float32)
                lum = a @ np.array([0.299, 0.587, 0.114], np.float32)
                paper = np.percentile(a.reshape(-1, 3), 90, axis=0)
                ink = np.percentile(a.reshape(-1, 3), 2, axis=0)
                lo, hi = float(ink @ [0.299, 0.587, 0.114]), float(paper @ [0.299, 0.587, 0.114])
                t = np.clip((lum - lo) / max(1.0, hi - lo), 0, 1)[..., None]
                im = Image.fromarray(np.clip(ink + (paper - ink) * t + 0.5, 0, 255).astype(np.uint8), "RGB")
                has_alpha = False
            sharp = has_alpha and (any(k in src.replace("\\", "/") for k in SHARP_TEX) or
                                   os.path.normcase(os.path.abspath(src)) in self.sharp_src)
            if sharp:
                a = np.asarray(im.convert("RGBA")).copy()
                solid = a[..., 3] >= 96
                a[..., 3] = np.where(solid, 255, 0).astype(np.uint8)
                # one colour under the whole image (the icon's own): filtering at its edge can't pull in white
                if solid.any():
                    a[..., :3] = np.median(a[solid][:, :3], axis=0).astype(np.uint8)
                im = Image.fromarray(a, "RGBA")
                # VRAM: they are ~20 px on screen; full-size RGBA8 copies crowded out later textures (white items)
                cap = 256 if "display round" in src.replace("\\", "/") else 128
                while max(im.size) > cap:
                    im = im.resize((im.width // 2, im.height // 2), Image.BOX)
                    a2 = np.asarray(im).copy()
                    a2[..., 3] = np.where(a2[..., 3] >= 128, 255, 0).astype(np.uint8)
                    im = Image.fromarray(a2, "RGBA")
            mask = job["id"] in self.mask_tex and has_alpha
            if mask:
                a = np.asarray(im.convert("RGBA")).copy()
                a[..., :3] = 255
                im = Image.fromarray(a, "RGBA")
            elif job.get("sat", TEX_SATURATION) < 1.0:
                a = np.asarray(im).astype(np.float32)
                rgb = a[..., :3]
                mean = rgb.mean(axis=2, keepdims=True)
                a[..., :3] = mean + (rgb - mean) * job.get("sat", TEX_SATURATION)
                im = Image.fromarray(np.clip(a + 0.5, 0, 255).astype(np.uint8), im.mode)
            if "edge" in job and job.get("gain", getattr(self, "true_gain", 1.0)) != 1.0:
                a = np.asarray(im).astype(np.float32)
                a[..., :3] *= self.true_gain
                im = Image.fromarray(np.clip(a + 0.5, 0, 255).astype(np.uint8), im.mode)
            png = os.path.join(tmp, "%d.png" % job["id"])
            im.save(png)
            fmt = "etc1a4" if has_alpha else "etc1"
            if tw * th <= 64 * 64:
                fmt = "rgba4" if has_alpha else "rgb565"
            if doc or paper:
                fmt = "rgba4" if has_alpha else "rgb565"   # small print: ETC blocks smear it
            if any(k in src.replace("\\", "/") for k in ("shell waterfall/", "brass main menu/")):
                # the title's falling shells: dark, grainy metal that ETC1 turned into scattered bright and dark specks
                fmt = "rgba4" if has_alpha else "rgb565"
            if sharp:
                fmt = "rgba4"   # one colour, hard alpha: 4 bits a channel lose nothing
            if mask:
                fmt = "la4"   # white with alpha: no ETC block artefacts on thin glyphs
            if "edge" in job and not has_alpha:
                fmt = "rgb8"
            nomip = sharp or job["id"] in self.nomip_tex   # counter icons and text: no blurred mips
            # plain averages, as Godot makes its own: tex3ds's "lanczos" runs past black and white and wraps around there, which
            # put white rims and holes into every smaller size of a texture with hard edges
            mip = [] if nomip else ["-m", "box"]
            r = subprocess.run([tex3ds, "-f", fmt] + mip + ["-z", "none", "-o", dst, png],
                               capture_output=True, text=True)
            if r.returncode != 0:
                raise SystemExit("tex3ds failed on %s: %s" % (src, r.stderr))
            m = {"id": job["id"], "w": tw, "h": th, "alpha": bool(has_alpha), "fmt": fmt, "src": os.path.relpath(src, self.game)}
            with open(dst, "rb") as f:
                self.cache_put(kept + ".t3x", f.read())
            self.cache_put(kept + ".json", json.dumps(m).encode("utf-8"))   # last: it marks the pair complete
            return m
        jobs = sorted(self.tex_jobs.values(), key=lambda j: j["id"])
        with ThreadPoolExecutor(workers) as ex:
            meta = list(ex.map(one, jobs))
        with open(os.path.join(out_dir, "index.txt"), "w", encoding="utf-8") as f:
            for m in meta:
                f.write("%d %d %d %d %s %s\n" % (m["id"], m["w"], m["h"], 1 if m["alpha"] else 0, m["fmt"], m["src"]))
        return meta

    # ---------------------------------------------------------------- audio
    def build_audio(self, ffmpeg, stream_min_seconds=5.0, workers=8):   # 5 s+: streamed, so the short sounds stay resident
        from concurrent.futures import ThreadPoolExecutor
        sfx = os.path.join(self.romfs, "sfx")
        os.makedirs(sfx, exist_ok=True)
        def one(job):
            L = job["length"]
            stream = L >= stream_min_seconds
            if stream:
                dst = os.path.join(sfx, "%d.ogg" % job["id"])
                # re-encode at 32 kHz mono-or-stereo kept: Tremor cost scales with rate
                cmd = [ffmpeg, "-y", "-loglevel", "error", "-i", job["src"], "-ar", "32000", "-c:a", "libvorbis",
                       "-q:a", "3", dst]
            else:
                dst = os.path.join(sfx, "%d.pcm" % job["id"])
                cmd = [ffmpeg, "-y", "-loglevel", "error", "-i", job["src"], "-ac", "1", "-ar", "32000", "-f", "s16le", dst]
            kept = self.cache_name(job["src"], ffmpeg, "snd", cmd[3:5] + cmd[6:-1])
            if os.path.exists(kept):
                shutil.copyfile(kept, dst)
            else:
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise SystemExit("ffmpeg failed on %s: %s" % (job["src"], r.stderr))
                with open(dst, "rb") as f:
                    self.cache_put(kept, f.read())
            return (job["id"], 1 if stream else 0, 1 if job["loop"] else 0, job["loop_offset"], L, job["res"])
        jobs = sorted(self.snd_jobs.values(), key=lambda j: j["id"])
        with ThreadPoolExecutor(workers) as ex:
            res = list(ex.map(one, jobs))
        with open(os.path.join(sfx, "index.txt"), "w", encoding="utf-8") as f:
            for r in res:
                f.write("%d %d %d %.4f %.4f %s\n" % r)
        return res


def color_of(c):
    if isinstance(c, list) and len(c) >= 4:
        return c[:4]
    return [1, 1, 1, 1]


def font_path(R, h):
    if not h:
        return ""
    f = R[h[0]][h[1]]
    if f.get("path"):
        return f["path"]
    if f.get("base"):
        return font_path(R, f["base"])
    return f.get("_path", "") or ""


def resolve(node_path, rel, path_to_idx):
    rel = rel.get("_np", rel) if isinstance(rel, dict) else rel
    if not rel:
        return -1
    parts = [] if node_path == "." else node_path.split("/")
    for p in rel.split("/"):
        if p == "..":
            parts = parts[:-1]
        elif p and p != ".":
            parts.append(p)
    key = "/".join(parts) if parts else "."
    return path_to_idx.get(key, -1)


class Budget:
    """Triangle targets per mesh. Default: keep small meshes, simplify big ones toward a cap.
    Paths in `keep` are hero meshes allowed more triangles."""
    def __init__(self, cap=1200, ratio=0.35, hero_cap=4000, keep=()):
        self.cap, self.ratio, self.hero_cap, self.keep = cap, ratio, hero_cap, keep
    def error(self, path):
        return 0.04 if any(k in path for k in self.keep) else 0.25

    def target(self, path, ntri):
        cap = self.hero_cap if any(k in path for k in self.keep) else self.cap
        if ntri <= cap:
            return ntri
        return max(cap, int(ntri * self.ratio) if ntri * self.ratio < cap else cap)


HERO = ("dealer head", "dealer hands", "shotgun main parent", "health counter", "main tabletop", "item interaction",
        "defib", "signature machine", "briefcase")


# ---------------------------------------------------------------------------------------- layout
# Game-flow data that lives in script exports of main.tscn rather than in nodes: camera sockets, shell
# slots, item grid nodes and per-item placement offsets. Written as plain text lines for the C++ side
# (src/game/layout.cpp); generated from the user's own game files, never committed.
def export_ui(game_dir, romfs, tex3ds, dump_dir):
    """Bottom-screen assets from the user's game: the item and counter fonts as 3DS fonts, and the
    health counter's charge symbol as a white/alpha texture (romfs/fonts, romfs/ui)."""
    from PIL import Image
    mk = shutil.which("mkbcfnt") or r"C:\devkitPro\tools\bin\mkbcfnt.exe"
    os.makedirs(os.path.join(romfs, "fonts"), exist_ok=True)
    os.makedirs(os.path.join(romfs, "ui"), exist_ok=True)
    for src, size, out in (("fonts/fake receipt.otf", 16, "receipt.bcfnt"), ("fonts/DOTMATRI.TTF", 22, "dot.bcfnt"),
                           ("fonts/steelfish rg.otf", 44, "steelfish.bcfnt"),    # DEALER / YOU on the table
                           ("fonts/AveriaSerif-Regular.ttf", 32, "serif.bcfnt")):   # the name stamped on the release form
        r = subprocess.run([mk, "-s", str(size), "-o", os.path.join(romfs, "fonts", out), os.path.join(game_dir, src)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise SystemExit("mkbcfnt failed on %s: %s" % (src, r.stderr))
    # charge symbol: the same image the 3D counter shows, as an alpha mask (tinted at runtime)
    work = os.path.join(dump_dir, "uiwork")
    os.makedirs(work, exist_ok=True)
    srcs = glob.glob(os.path.join(dump_dir, "embedded", "*.png"))
    charge = None
    for p in srcs:
        im = Image.open(p)
        if im.size == (136, 200) or im.size == (135, 200):
            charge = im
            break
    if charge is None:
        print("ui: charge symbol not found")
        return
    a = np.asarray(charge.convert("RGBA")).copy()
    a[..., :3] = 255
    im = Image.fromarray(a, "RGBA").resize((32, 64), Image.LANCZOS)
    png = os.path.join(work, "charge.png")
    im.save(png)
    r = subprocess.run([tex3ds, "-f", "la8", "-z", "none", "-o", os.path.join(romfs, "ui", "charge.t3x"), png],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("tex3ds failed on charge: %s" % r.stderr)
    # smoke puff: the particle texture, luminance+alpha (tinted grey at runtime)
    sp = os.path.join(game_dir, "textures", "smoke.png")
    if os.path.exists(sp):
        im = Image.open(sp).convert("RGBA").resize((64, 64), Image.LANCZOS)
        png = os.path.join(work, "smoke.png")
        im.save(png)
        # the blood splatter layers (ShotgunShooting.splatters), drawn additively over the view
        for i in range(4):
            sp = os.path.join(game_dir, "textures", "blood", "layer%d.png" % i)
            if os.path.isfile(sp):
                spng = os.path.join(dump_dir, "splatter%d.png" % i)
                Image.open(sp).convert("RGB").resize((256, 128), Image.BOX).save(spng)
                subprocess.run([tex3ds, "-f", "rgb565", "-z", "none", "-o", os.path.join(romfs, "ui", "splatter%d.t3x" % i), spng],
                               capture_output=True, text=True)
        r = subprocess.run([tex3ds, "-f", "la8", "-z", "none", "-o", os.path.join(romfs, "ui", "smoke.t3x"), png],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise SystemExit("tex3ds failed on smoke: %s" % r.stderr)
    # the options screen's images (menu.tscn options_audio video): the volume deck, the two monitors, the
    # bracket cursors; cropped to their pixels and shrunk to their size on the 320 x 240 bottom screen
    for src, out, w in (("misc/master vol.png", "opt_deck", 256), ("misc/monitor_windowed.png", "opt_mon0", 128),
                        ("misc/monitor_fullscreen.png", "opt_mon1", 128),
                        ("misc/bracket selection menu_volume5.png", "opt_bracket", 64),
                        ("misc/bracket selection menu_windowed mode2.png", "opt_bracket2", 64)):
        sp = os.path.join(game_dir, src)
        if not os.path.isfile(sp):
            continue
        im = Image.open(sp).convert("RGBA")
        im = im.crop(im.getbbox())
        if im.width > w:
            im = im.resize((w, max(1, round(im.height * w / im.width))), Image.LANCZOS)
        png = os.path.join(work, out + ".png")
        im.save(png)
        r = subprocess.run([tex3ds, "-f", "rgba8", "-z", "none", "-o", os.path.join(romfs, "ui", out + ".t3x"), png],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise SystemExit("tex3ds failed on %s: %s" % (out, r.stderr))
    # heaven.tscn's death ui words in its OLDSSCH_ (mkbcfnt cannot read that font): white on clear, one image each,
    # tinted black at runtime
    from PIL import ImageDraw, ImageFont
    fp = os.path.join(game_dir, "fonts", "OLDSSCH_.TTF")
    if os.path.isfile(fp):
        font_old = ImageFont.truetype(fp, 64)
        # the cursor ("<          >", ui_retry / ui_exit) is in the fake receipt font
        font_rc = ImageFont.truetype(os.path.join(game_dir, "fonts", "fake receipt.otf"), 64)
        # RETRY / EXIT (text_retry, text_exit) and their cursor are fake receipt 30 px
        for word, out in (("RETRY", "hv_retry"), ("EXIT", "hv_exit"), ("<", "hv_lt"), (">", "hv_gt")):
            font = font_rc
            l, t, r, b2 = font.getbbox(word)
            im = Image.new("RGBA", (r - l + 8, b2 - t + 8), (255, 255, 255, 0))
            ImageDraw.Draw(im).text((4 - l, 4 - t), word, font=font, fill=(255, 255, 255, 255))
            png = os.path.join(work, out + ".png")
            im.save(png)
            r = subprocess.run([tex3ds, "-f", "rgba8", "-z", "none", "-o", os.path.join(romfs, "ui", out + ".t3x"), png],
                               capture_output=True, text=True)
            if r.returncode != 0:
                raise SystemExit("tex3ds failed on %s: %s" % (out, r.stderr))
    # "you are dead" (TextureRect, misc/you are dead.png): YOU ARE / DEAD, black on clear, cropped to its letters
    src = os.path.join(game_dir, "misc", "you are dead.png")
    if os.path.isfile(src):
        im = Image.open(src).convert("RGBA")
        im = im.crop(im.getchannel("A").getbbox())
        im = im.resize((512, max(1, round(im.height * 512 / im.width))), Image.LANCZOS)
        png = os.path.join(work, "hv_dead.png")
        im.save(png)
        r = subprocess.run([tex3ds, "-f", "rgba8", "-z", "none", "-o", os.path.join(romfs, "ui", "hv_dead.t3x"), png],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise SystemExit("tex3ds failed on hv_dead: %s" % r.stderr)
    print("ui: fonts + charge symbol + smoke + options")


def export_credits(pk, romfs):
    """romfs/data/credits.txt: the credits screen's text, top to bottom. Its first line is "scroll <s> <fade s>
    <loops>" from the "show credits" animation (length, when the backdrop starts to clear)."""
    os.makedirs(os.path.join(romfs, "data"), exist_ok=True)
    d = pk.update or pk.dump
    with open(os.path.join(d, "menu.json"), encoding="utf-8") as f:
        N = json.load(f)["nodes"]
    words = {}
    tp = os.path.join(pk.dump, "..", "data", "text_EN.txt")
    if os.path.isfile(tp):
        for line in open(tp, encoding="utf-8"):
            k, bar, v = line.rstrip("\r\n").partition("|")
            if bar:
                words[k] = v.replace("\\n", "\n")
    rows, length, fade, loop = [], 70.0, 65.6, 1
    for i, n in enumerate(N):
        if n["path"].endswith("/animator_credits"):
            a = n["anim"]["animations"]["show credits"]
            length, loop = a["length"], 1 if a["loop"] else 0
            for t in a["tracks"]:
                if t["path"].endswith("credits backdrop:color"):
                    fade = t["keys"][-2]["t"]
        if "/credits/credits move parent/" not in n["path"]:
            continue
        y = n["rect"][1]
        if n["type"] == "Label":
            L = n["label"]
            text = L.get("tr") or L["text"]
            rows.append((round(y, -1), i, words.get(L["text"], text) if text == L["text"] else text))
        elif n["type"] == "TextureRect":   # the logos, by name: "logo_arcus key", "critical reflex_logo"
            rows.append((round(y, -1), i, n["name"].replace("logo", "").replace("_", "").strip()))
    out = []
    for _, _, text in sorted(rows):
        block = text.strip("\n").split("\n")
        if out:
            out.append("")
        for line in block:
            if line.strip() or (out and out[-1]):   # one blank line at most: the labels are padded with them
                out.append(line.strip().upper())
    with open(os.path.join(romfs, "data", "credits.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("scroll %.1f %.1f %d\n" % (length, fade, loop) + "\n".join(out) + "\n")
    print("credits:", len(out), "lines,", "v2.2.0" if pk.update else "v1.2.0")


def export_layout(game_dir, romfs, extra=None):
    import re
    path = os.path.join(game_dir, "scenes", "main.tscn")
    text = open(path, encoding="utf-8").read()
    ext = {m.group(2): m.group(1) for m in re.finditer(r'\[ext_resource [^\]]*path="([^"]+)" id="([^"]+)"\]', text)}
    subs = {}
    for m in re.finditer(r'\[sub_resource type="Resource" id="([^"]+)"\]\n(.*?)(?=\n\[|\Z)', text, re.S):
        props = {}
        for line in m.group(2).split("\n"):
            if " = " in line:
                k, v = line.split(" = ", 1)
                props[k.strip()] = v.strip()
        subs[m.group(1)] = props

    def vec(v):
        m = re.search(r"\(([^)]*)\)", v)
        n = [x.strip() for x in m.group(1).split(",")] if m else []
        return " ".join(n[:3]) if n else "0 0 0"

    def node_block(name):
        m = re.search(r'\[node name="%s"[^\]]*\]\n(.*?)(?=\n\[|\Z)' % re.escape(name), text, re.S)
        return m.group(1) if m else ""

    def prop(block, key):
        m = re.search(r"^%s = (.*)$" % re.escape(key), block, re.M)
        return m.group(1) if m else ""

    def paths(v):
        return [p[6:] if p.startswith("../../") else p for p in re.findall(r'NodePath\("([^"]*)"\)', v)]

    out = []
    for props in subs.values():
        if "socketName" in props:
            out.append("socket|%s|%s|%s|%s" % (props["socketName"].strip('"'), vec(props.get("pos", "")),
                                                vec(props.get("rot", "")), props.get("fov", "65.5")))
    shells = node_block("shell spawner")
    for v in re.findall(r"Vector3\(([^)]*)\)", prop(shells, "shellLocationArray")):
        out.append("shellpos|" + " ".join(x.strip() for x in v.split(",")))
    out += ["shellparent|" + p for p in paths(prop(shells, "spawnParent"))]
    items = node_block("item manager")
    out += ["itemparent|" + p for p in paths(prop(items, "itemSpawnParent"))]
    for side, key in (("p", "gridParentArray"), ("d", "gridParentArray_enemy")):
        for i, p in enumerate(paths(prop(items, key))):
            out.append("grid|%s|%d|%s" % (side, i, p))
    for side, key in (("p", "instanceArray"), ("d", "instanceArray_dealer")):
        for rid in re.findall(r'SubResource\("([^"]+)"\)', prop(items, key)):
            r = subs.get(rid, {})
            inst = re.search(r'ExtResource\("([^"]+)"\)', r.get("instance", ""))
            scene = os.path.splitext(os.path.basename(ext.get(inst.group(1), "")))[0] if inst else ""
            out.append("item|%s|%s|%s|%s|%s|%s|%s|%s|%s" % (side, r.get("itemName", "").strip('"'), scene,
                       vec(r.get("pos_inHand", "")), vec(r.get("rot_inHand", "")),
                       vec(r.get("pos_inBriefcase", "")), vec(r.get("rot_inBriefcase", "")),
                       vec(r.get("pos_offset", "")), vec(r.get("rot_offset", ""))))
    hc = node_block("health counter")
    for side, key in (("p", "symbolArray_player"), ("d", "symbolArray_enemy")):
        for i, p in enumerate(paths(prop(hc, key))):
            out.append("health|%s|%d|%s" % (side, i, p))
    # ejected-shell colours (shell eject manager materials: live / blank)
    for m in re.finditer(r'\[node name="shell eject manager" type="Node" parent="([^"]+)"[^\]]*\]\n(.*?)(?=\n\[|\Z)', text, re.S):
        parent, block = m.group(1), m.group(2)
        side = "d" if "isDealerSide = true" in block else "p"
        anim = re.search(r'animator = NodePath\("\.\./([^"]+)"\)', block)
        fader = re.search(r'animator_fader = NodePath\("\.\./([^"]+)"\)', block)
        out.append("eject|%s|%s|%s|%s" % (side, parent, parent + "/" + anim.group(1) if anim else "",
                                          parent + "/" + fader.group(1) if fader else ""))
        for kind in ("live", "blank"):
            sid = re.search(r'mat_%s = SubResource\("([^"]+)"\)' % kind, block)
            if not sid:
                continue
            cm = re.search(r'\[sub_resource type="StandardMaterial3D" id="%s"\]\n(.*?)(?=\n\[|\Z)' % sid.group(1), text, re.S)
            col = re.search(r"albedo_color = Color\(([^)]*)\)", cm.group(1)) if cm else None
            if col and side == "p":
                # graded down further than the textures: the original's glossy shells read as a muted red and a
                # dark slate (the reflections the port does not draw take their colour)
                c = [x * 0.7 for x in desat([float(x) for x in col.group(1).split(",")[:3]], 0.35)]
                out.append("shellcolor|%s|%s" % (kind, " ".join("%.4f" % x for x in c[:3])))
    # item hover (PickupIndicator): the item rises along one local axis while pointed at
    for f in sorted(glob.glob(os.path.join(game_dir, "instances", "item_*.tscn"))):
        t = open(f, encoding="utf-8").read()
        g = lambda k: (re.search(r"\n%s = ([^\n]+)" % k, t) or [None, None])[1]
        if g("axisOffset") is None:
            continue
        out.append("hover|%s|%s|%s|%s|%s" % (os.path.splitext(os.path.basename(f))[0], (g("activeAxis") or '"y"').strip('"'),
                                             g("originalAxis") or "0", g("axisOffset") or "0", g("dur") or "0.1"))
    # round indicator: the marker's positions on the counter (index = batch number shown)
    m = re.search(r"roundIndicatorPositions = \[(.*?)\]\n", text)
    if m:
        for i, v in enumerate(re.findall(r"Vector3\(([^)]*)\)", m.group(1))):
            out.append("roundpos|%d|%s" % (i, " ".join(x.strip() for x in v.split(","))))
    out += extra or []
    os.makedirs(os.path.join(romfs, "data"), exist_ok=True)
    with open(os.path.join(romfs, "data", "layout.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")
    print("layout:", len(out), "lines")


def main():
    dump_dir, game_dir, romfs = sys.argv[1:4]
    scenes = sys.argv[4:] or ["main"]
    tex3ds = shutil.which("tex3ds") or r"C:\devkitPro\tools\bin\tex3ds.exe"
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        import glob
        hits = glob.glob(os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\Gyan.FFmpeg*\*\bin\ffmpeg.exe"))
        ffmpeg = hits[0] if hits else None
    if not ffmpeg:
        raise SystemExit("ffmpeg not found: install it (winget install Gyan.FFmpeg) or put it on PATH")
    pk = Packer(game_dir, romfs, dump_dir, Budget(keep=HERO))
    if pk.update:
        scenes = scenes + ["statue"]
    export_credits(pk, romfs)
    for s in scenes:
        # the title's environment desaturates harder than the table's (0.36, white light: nothing to
        # take it from at runtime), so its textures are graded to it directly
        pk.tex_sat = MENU_TEX_SATURATION if s == "menu" else TEX_SATURATION
        pk.pack_scene(s)
        print(s, pk.stats[s])
    pk.tex_sat = TEX_SATURATION
    # MusicManager: one track per batch (and a second loop after a death), low-passed by default
    import re as _re
    mt = open(os.path.join(game_dir, "scenes", "main.tscn"), encoding="utf-8").read()
    ext = {m.group(2): m.group(1) for m in _re.finditer(r'\[ext_resource [^\]]*path="([^"]+)" id="([^"]+)"\]', mt)}
    for m in _re.finditer(r'\[sub_resource type="Resource" id="[^"]+"\]\n((?:[^\[\n][^\n]*\n)*?trackName = .*?)(?=\n\[|\Z)', mt, _re.S):
        b = m.group(1)
        g = lambda k: (_re.search(r"\n%s = ([^\n]+)" % k, "\n" + b) or [None, None])[1]
        ids = []
        for k in ("audiofile", "audiofile_secondloop"):
            v = g(k)
            em = _re.search(r'ExtResource\("([^"]+)"\)', v or "")
            ids.append(pk.sound({"path": ext[em.group(1)], "length": 999.0, "loop": True}) if em else -1)
        # bpmIncrement: BpmLight's beat (the club light under the balcony flashes on it)
        pk.layout_extra.append("music|%s|%d|%d|%s|%s" % (g("correspondingBatchIndex"), ids[0], ids[1], g("defaultLowPassHz"),
                                                         g("bpmIncrement") or "0.41"))
    # AudioStreamPlayer.max_polyphony > 1: a new play overlaps the ones still sounding (animation audio keys too)
    for pm in _re.finditer(r'\[node name="([^"]+)" type="AudioStreamPlayer[23]?D?" parent="([^"]*)"[^\]]*\]\n((?:[^\[\n][^\n]*\n)*)', mt):
        poly = _re.search(r"\nmax_polyphony = (\d+)", "\n" + pm.group(3))
        if poly and int(poly.group(1)) > 1:
            par = pm.group(2)
            pk.layout_extra.append("poly|%s" % (pm.group(1) if par == "." else par + "/" + pm.group(1)))
    # ItemInteraction.PlaySound: the sound played on "speaker interaction" as the player starts using an item
    for um in _re.finditer(r'\nsound_use_(\w+) = ExtResource\("([^"]+)"\)', mt):
        if um.group(2) in ext:
            pk.layout_extra.append("usesnd|%s|%d" % (um.group(1), pk.sound({"path": ext[um.group(2)]})))
    # PickupIndicator.sound_pickup of each item instance: ItemInteraction plays it (pitch 0.93..1) as the player
    # lifts the item off the table. usesnd|pickup:<scene name>|id
    import glob as _glob
    for ip in sorted(_glob.glob(os.path.join(game_dir, "instances", "item_*.tscn"))):
        it = open(ip, encoding="utf-8").read()
        iext = {m.group(2): m.group(1) for m in _re.finditer(r'\[ext_resource [^\]]*path="([^"]+)" id="([^"]+)"\]', it)}
        sm = _re.search(r'\nsound_pickup = ExtResource\("([^"]+)"\)', it)
        if sm and sm.group(1) in iext:
            name = os.path.splitext(os.path.basename(ip))[0]
            pk.layout_extra.append("usesnd|pickup:%s|%d" % (name, pk.sound({"path": iext[sm.group(1)]})))
    # MedicineManager: the death sound on "speaker medicine deaths" when the pills go wrong (player / dealer)
    mm = _re.search(r'\[node name="medicine manager"[^\]]*\]\n((?:[^\[\n][^\n]*\n)*)', mt)
    if mm:
        for who in ("player", "dealer"):
            em = _re.search(r'\ndeath_%s = ExtResource\("([^"]+)"\)' % who, "\n" + mm.group(1))
            if em and em.group(1) in ext:
                pk.layout_extra.append("usesnd|meddeath%s|%d" % (who, pk.sound({"path": ext[em.group(1)]})))
    # DefibCutter: its error beeps (PlayError: one at random) and DefibBlade's open / close sounds
    dc = _re.search(r'\[node name="defib cutter"[^\]]*\]\n((?:[^\[\n][^\n]*\n)*)', mt)
    if dc:
        am = _re.search(r'\nsoundArray_error = \[([^\]]*)\]', "\n" + dc.group(1))
        if am:
            for k, rid in enumerate(_re.findall(r'ExtResource\("([^"]+)"\)', am.group(1))):
                if rid in ext:
                    pk.layout_extra.append("usesnd|defiberror%d|%d" % (k, pk.sound({"path": ext[rid]})))
    bm = _re.search(r'\[node name="defib blade_player"[^\]]*\]\n((?:[^\[\n][^\n]*\n)*)', mt)
    if bm:
        for which in ("open", "close"):
            sm = _re.search(r'\nsound_%s = ExtResource\("([^"]+)"\)' % which, "\n" + bm.group(1))
            if sm and sm.group(1) in ext:
                pk.layout_extra.append("usesnd|blade%s|%d" % (which, pk.sound({"path": ext[sm.group(1)]})))
    # Every script's own sounds: its sound_* / soundArray_* exports (set on a speaker as the script plays them) and
    # its speaker_* node paths, resolved to scene paths. snd|<node>.<prop>|ids in order; spk|<node>.<prop>|<path>
    node_path = {}
    for nm in _re.finditer(r'\[node name="([^"]+)"([^\]]*)\]', mt):
        pm_ = _re.search(r' parent="([^"]*)"', nm.group(2))
        par = pm_.group(1) if pm_ else None
        node_path[nm.start()] = "" if par is None else nm.group(1) if par == "." else par + "/" + nm.group(1)
    if True:
        starts = sorted(node_path)
        for k, st in enumerate(starts):
            end = starts[k + 1] if k + 1 < len(starts) else len(mt)
            body = mt[st:end]
            name = _re.match(r'\[node name="([^"]+)"', body).group(1)
            me = node_path[st]
            for pm in _re.finditer(r'\n(sound_\w+|soundArray_\w+) = (\[[^\]]*\]|ExtResource\("[^"]+"\))', body):
                ids = [pk.sound({"path": ext[e]}) for e in _re.findall(r'ExtResource\("([^"]+)"\)', pm.group(2)) if e in ext]
                if ids:
                    pk.layout_extra.append("snd|%s.%s|%s" % (name, pm.group(1), "|".join(str(i) for i in ids)))
            for sm in _re.finditer(r'\n(speaker_\w+) = NodePath\("([^"]+)"\)', body):
                parts = me.split("/") if me else []
                ok = True
                for seg in sm.group(2).split("/"):
                    if seg == "..":
                        if not parts: ok = False; break
                        parts.pop()
                    elif seg != ".": parts.append(seg)
                if ok: pk.layout_extra.append("spk|%s.%s|%s" % (name, sm.group(1), "/".join(parts)))
    # ShellDropManager.PlayShellDropSound: one of these at random as an ejected shell lands
    dm = _re.search(r'\[node name="shell drop manager"[^\]]*\]\n(?:[^\[\n][^\n]*\n)*?soundArray = \[([^\]]*)\]', mt)
    if dm:
        ids = [pk.sound({"path": ext[e]}) for e in _re.findall(r'ExtResource\("([^"]+)"\)', dm.group(1)) if e in ext]
        pk.layout_extra.append("shelldrop|" + "|".join(str(i) for i in ids if i >= 0))
    # CrtIcon: each CRT window icon's active / inactive texture, swapped as the window cycles
    for im in _re.finditer(r'\[node name="crt icon branch" type="Node" parent="([^"]+)"\]\n((?:[^\[\n][^\n]*\n)*)', mt):
        body = im.group(2)
        ta = _re.search(r'\ntexture_active = ExtResource\("([^"]+)"\)', "\n" + body)
        ti = _re.search(r'\ntexture_inactive = ExtResource\("([^"]+)"\)', "\n" + body)
        ix = _re.search(r'\nactiveIndex = (\d+)', "\n" + body)
        if ta and ti and ta.group(1) in ext and ti.group(1) in ext:
            a_id, _ = pk.texture({"path": ext[ta.group(1)]}, "")
            i_id, _ = pk.texture({"path": ext[ti.group(1)]}, "")
            pk.layout_extra.append("crticon|%s|%d|%d|%d" % (im.group(1), a_id, i_id, int(ix.group(1)) if ix else 0))
    # DealerIntelligence.soundArray_cracks: Speaker_HandCrack plays one of these at random
    cm = _re.search(r"\nsoundArray_cracks = \[([^\]]*)\]", mt)
    if cm:
        ids = [pk.sound({"path": ext[e]}) for e in _re.findall(r'ExtResource\("([^"]+)"\)', cm.group(1)) if e in ext]
        pk.layout_extra.append("cracks|" + "|".join(str(i) for i in ids if i >= 0))
    tm = pk.build_textures(tex3ds)
    print("textures:", len(tm))
    am = pk.build_audio(ffmpeg)
    print("sounds:", len(am), "streams:", sum(1 for a in am if a[1]))
    export_layout(game_dir, romfs, pk.layout_extra)
    export_ui(game_dir, romfs, tex3ds, dump_dir)
    txt = os.path.join(dump_dir, "..", "data", "text_EN.txt")
    if os.path.isfile(txt):
        shutil.copy(txt, os.path.join(romfs, "data", "text_EN.txt"))
    with open(os.path.join(dump_dir, "pack_stats.json"), "w") as f:
        json.dump(pk.stats, f, indent=1)


if __name__ == "__main__":
    main()
