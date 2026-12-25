"""The multiplayer table's assets: the original's multiplayer room and player (game v2.2.0) -> romfs/table.

  python -I tools/pack_table.py <dump_dir> <project_dir> <romfs>

dump_dir: tools/dump_table.sh's dumps. project_dir: the update converted to a project (its text scenes hold the script
settings, its folders the textures and sounds). Same formats as tools/pack.py, whose Packer does the work; here the
scenes are cut down first, without touching what can be seen or how it moves:

- parts no gameplay camera sees, from any seat, are left out (tools/godot/shot_mp.gd --ids finds them);
- the hands hold one fixed pose each, set when the game loads: they are posed here instead of skinned at runtime;
- parts that never move against each other are joined by material, a draw each on the 3DS.

romfs/table: scenes/{room,player,remover,item_*,shell}.bsc, tex/, sfx/, and data/table.txt, every number and sound the
original's scripts are set up with (src/game/table_data.h reads it).
"""
from concurrent.futures import ThreadPoolExecutor
import ctypes, hashlib, json, os, re, shutil, struct, sys
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pack
import table_outside
from pack import Packer, Budget

PLAYER, ROOM = "user_instance_main_1", "mp_main"
SCENES = {"player": PLAYER, "room": ROOM, "remover": "machine_item remover", "outside": ROOM, "outro": ROOM}
ITEMS = ["adrenaline", "beer", "burner phone", "cigarettes", "handsaw", "indicator remote", "inverter", "jammer",
         "magnifying glass"]
for _i in ITEMS:
    SCENES["item_" + _i] = "mp_item_" + _i

UNUSED_TYPES = ("StaticBody3D", "CollisionShape3D", "Control", "Label", "Button", "TextureRect", "ColorRect", "Panel",
                "BackBufferCopy", "CanvasLayer")
# the pose of each hand (default_track of its "main hand instance"), by the node holding it
POSES = {"hand parent_R_default": "track_R_resting position", "hand parent_R_grabbing table": "track_R_holding table",
         "hand parent_R_grabbing generic": "track_R_item grab generic main",
         "hand parent_R_grabbing generic_cylinder": "track_R_item grab generic main_beer",
         "hand parent_R_grabbing generic_pinch": "track_R_item grab pinch_1", "hand parent R_point": "track_R_point",
         "hand parent_L_default": "track_L_resting position", "hand parent_L_grabbing table": "track_L_holding table",
         "hand parent_L_grabbing generic": "track_L_item grab generic main",
         "hand parent_L_grabbing generic_cylinder": "track_L_item grab generic main_beer",
         "parent hand L_shotgun holding": "track_L_holding shotgun", "parent hand R_shotgun holding": "track_R_shotgun trigger",
         "parent hand R_shotgun_grabbing": "track_R_grabbing shotgun", "parent hand L_holding briefcase": "track_L_holding briefcase",
         "parent hand R_holding briefcase": "track_R_holding item briefcase"}
SKINS = {"default skin": 1, "wire hole": 2}   # MP_MainHandInstance's customization ids
# materials only scripts put on: the game takes them from hidden quads named "swatch <name>"
# (texture or None, unlit, colour, blended)
SHELL = "res://multiplayer/textures/mp_shell "
SWATCHES = {
    "live": (SHELL + "live default.png", False, [1, 1, 1, 1], False),        # MP_ShellBranch.SetState
    "blank": (SHELL + "blank default1.png", False, [1, 1, 1, 1], False),
    "live inspecting": (SHELL + "live default.png", True, [1, 1, 1, 1], False),   # SetState_Inspecting
    "blank inspecting": (SHELL + "blank default1.png", True, [1, 1, 1, 1], False),
    "unknown inspecting": (SHELL + "unknown default1.png", True, [1, 1, 1, 1], False),
    "green": (None, True, [0, 1, 0, 1], False),                              # MP_Jammer's blinkers
    "red": (None, True, [1, 0, 0, 1], False),
    "void": (None, True, [0, 0, 0, 1], False),
    "smoke": ("res://textures/smoke.png", True, [1, 1, 1, 0.0156863], True),     # the particles' draw passes
    "blood1": ("res://multiplayer/textures/mp_blood splatter1.png", True, [1, 1, 1, 0.219608], True),
    "blood2": ("res://multiplayer/textures/mp_blood splatter2.png", True, [1, 1, 1, 1], True),
}
SWATCHES_IN = {"room": ("live", "blank", "smoke", "blood1", "blood2"),
               "player": ("live", "blank", "live inspecting", "blank inspecting", "unknown inspecting", "green", "red", "void")}


MINT = (.497, .533, .516)   # the table's green lights (renderer3d.cpp: kMint)


class TableBudget(Budget):
    """Triangles a surface may keep, by how large it gets on the 400-pixel screen: (part of the path, most, how far
    the outline may move, as a share of its size). The first match counts."""
    CAPS = (("health indicator base", 420, 0.1), ("health counter vertical coil", 160, 0.2), ("health counter vertical", 260, 0.15),
            ("health counter side metal", 200, 0.1),
            ("placeholder visual model", 520, 0.06), ("main hand instance", 480, 0.06),
            ("shotgun mesh_base", 700, 0.03), ("shotgun forestock", 420, 0.05), ("shotgun", 420, 0.04),
            ("defib device", 420, 0.05), ("first person view/items/", 620, 0.05),
            ("item visuals parent", 300, 0.12), ("user detatched meshes", 300, 0.12),
            ("item briefcase", 380, 0.08), ("briefcase machine", 300, 0.1),
            ("tabletop rotator frame", 1000, 0.05), ("tabletop main padding", 1000, 0.05),
            ("centerpiece", 700, 0.04), ("shell sequence machine", 300, 0.08), ("tabletop", 700, 0.05),
            ("interior wall main", 1000, 0.03), ("pipes", 2200, 0.02), ("cloth prop", 500, 0.1), ("wires/hung", 300, 0.02), ("wires/near", 360, 0.02),
            ("exterior", 250, 0.2), ("interior environment", 320, 0.12))

    def rule(self, path):
        return next(((c, e) for k, c, e in self.CAPS if k in path), (420, 0.06))

    def target(self, path, ntri):
        return min(ntri, self.rule(path)[0])

    def error(self, path):
        return self.rule(path)[1]


def strands(idx, pos):
    """The triangle lists of a mesh's separate pieces (corners in the same place count as joined)."""
    _, at = np.unique(np.round(pos, 4), axis=0, return_inverse=True)
    t = at.reshape(-1)[idx].reshape(-1, 3)
    f = np.arange(t.max() + 1)
    while True:
        g = f.copy()
        np.minimum.at(g, t.reshape(-1), np.repeat(f[t].min(1), 3))
        if (g == f).all():
            break
        f = g
    of = f[t[:, 0]]
    return [idx.reshape(-1, 3)[of == k].reshape(-1) for k in np.unique(of)]


def deviation(p0, i0, p1, i1):
    """How far two surfaces lie apart at worst (95th percentile of points spread over each), as a share of the size."""
    rng = np.random.default_rng(1)
    def points(p, i, n):
        t = p[i.reshape(-1, 3)].astype(np.float64)
        a = np.linalg.norm(np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]), axis=1) + 1e-12
        t = t[rng.choice(len(t), n, p=a / a.sum())]
        u, v = rng.random((2, n, 1))
        f = u + v > 1
        u, v = np.where(f, 1 - u, u), np.where(f, 1 - v, v)
        return t[:, 0] + u * (t[:, 1] - t[:, 0]) + v * (t[:, 2] - t[:, 0])
    def away(q, p, i):   # points q to the triangles of p
        t = p[i.reshape(-1, 3)].astype(np.float64)
        a, e1, e2 = t[:, 0], t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]
        d = q[:, None] - a[None]
        d11, d12, d22 = (e1 * e1).sum(1), (e1 * e2).sum(1), (e2 * e2).sum(1)
        b1, b2 = (d * e1).sum(2), (d * e2).sum(2)
        det = np.maximum(d11 * d22 - d12 * d12, 1e-18)
        u, v = (d22 * b1 - d12 * b2) / det, (d11 * b2 - d12 * b1) / det
        s = np.maximum(u + v, 1)
        u, v = np.clip(u, 0, None), np.clip(v, 0, None)
        s = np.maximum(u + v, 1)
        u, v = u / s, v / s   # the nearest point, near enough
        return np.sqrt((((d - u[..., None] * e1 - v[..., None] * e2) ** 2).sum(2)).min(1))
    size = np.linalg.norm(p0.max(0) - p0.min(0)) + 1e-9
    fwd = away(points(p0, i0, 300), p1, i1)
    back = np.sqrt(((points(p1, i1, 300)[:, None] - np.vstack([p0[np.unique(i0)], points(p0, i0, 3000)])[None]) ** 2).sum(2)).min(1)
    return max(np.percentile(fwd, 95), np.percentile(back, 95)) / size


def corners(idx, pos, uv, crease=45.0):
    """Vertices with normals of their own for a cut surface: smooth over gentle edges, split at sharp ones."""
    t = idx.reshape(-1, 3)
    p = pos.astype(np.float64)
    fn = np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]])
    keep = np.linalg.norm(fn, axis=1) > 1e-14
    t, fn = t[keep], fn[keep]
    unit = fn / np.linalg.norm(fn, axis=1, keepdims=True)
    _, at = np.unique(pos, axis=0, return_inverse=True)
    at = at.reshape(-1)
    of = {}
    for f, tri in enumerate(t):
        for v in tri:
            of.setdefault(at[v], []).append(f)
    lim = np.cos(np.radians(crease))
    n = np.zeros((len(t), 3, 3))
    for f, tri in enumerate(t):
        for c, v in enumerate(tri):
            g = of[at[v]]
            g = [k for k in g if unit[k] @ unit[f] >= lim]
            q = fn[g].sum(0)
            n[f, c] = q / max(np.linalg.norm(q), 1e-12)
    n = -n.reshape(-1, 3)   # Godot's front faces wind clockwise
    v = np.hstack([pos[t.reshape(-1)], np.round(n, 2), uv[t.reshape(-1)]]).astype(np.float32)
    v, i = np.unique(v, axis=0, return_inverse=True)
    n = v[:, 3:6] / np.maximum(np.linalg.norm(v[:, 3:6], axis=1, keepdims=True), 1e-6)
    return i.reshape(-1).astype(np.uint32), v[:, :3].copy(), n.astype(np.float32), v[:, 6:].copy()


FIT = 1   # raise when fit() changes: what it made before is kept


def fit(idx, pos, nrm, uv, most, error, good=0.012, held=None):
    """The surface at about `most` triangles, or up to twice that if it needs them to keep its shape."""
    mo = pack.mo
    best = None
    for cap in (most, int(most * 1.4), most * 2):
        if len(idx) // 3 <= cap:
            return (idx, pos, nrm, uv), 0.0
        tries = []
        # as it is: only where the triangles share their corners does this get far
        dst = np.zeros(len(idx), np.uint32)
        attrs = np.ascontiguousarray(np.hstack([nrm, uv]).astype(np.float32))
        n = mo.simplify_with_attributes(dst, idx, np.ascontiguousarray(pos), attrs, np.array([.5, .5, .5, 1, 1], np.float32),
                                        target_index_count=cap * 3, target_error=ctypes.c_float(error), vertex_lock=held)
        if 3 <= n <= cap * 3 * 1.25:
            tries.append((dst[:n].copy(), pos, nrm, uv))
        # corners that only differ in their normals made one (flat-shaded models have every edge split), normals made anew
        for key in (np.hstack([pos, np.round(uv, 4)]), pos):
            _, first, to = np.unique(key, axis=0, return_index=True, return_inverse=True)
            wi, wp, wu = to.reshape(-1)[idx].astype(np.uint32), np.ascontiguousarray(pos[first]), np.ascontiguousarray(uv[first].astype(np.float32))
            t = wi.reshape(-1, 3)
            wi = np.ascontiguousarray(t[(t[:, 0] != t[:, 1]) & (t[:, 1] != t[:, 2]) & (t[:, 0] != t[:, 2])].reshape(-1))
            if len(wi) < 3:
                continue
            dst = np.zeros(len(wi), np.uint32)
            n = mo.simplify_with_attributes(dst, wi, wp, wu, np.array([1, 1], np.float32), target_index_count=cap * 3, target_error=ctypes.c_float(error), vertex_lock=None if held is None else np.ascontiguousarray(held[first]))
            if 3 <= n <= cap * 3 * 1.25:
                tries.append(corners(dst[:n], wp, wu))
                break
        for t in tries:
            if len(t[0]) < 3:
                continue
            d = deviation(pos, idx, t[1], t[0])
            if best is None or d < best[1]:
                best = (t, d)
        if best and best[1] <= good:
            break
    if best is None:   # every corner is a seam: any triangles near the shape
        dst = np.zeros(len(idx), np.uint32)
        n = mo.simplify_sloppy(dst, idx, np.ascontiguousarray(pos), target_index_count=most * 6, target_error=error)
        t = corners(dst[:n], pos, uv) if n >= 3 else (idx, pos, nrm, uv)
        best = (t, deviation(pos, idx, t[1], t[0]))
    return best


def mat4(xf):
    """The dump's 12 numbers (basis columns, then origin) as a 4x4."""
    m = np.eye(4)
    m[:3, 0], m[:3, 1], m[:3, 2], m[:3, 3] = xf[0:3], xf[3:6], xf[6:9], xf[9:12]
    return m


def xf12(m):
    return [float(x) for x in (*m[:3, 0], *m[:3, 1], *m[:3, 2], *m[:3, 3])]


def trs(pos, quat, scl):
    x, y, z, w = np.array(quat) / np.linalg.norm(quat)
    m = np.eye(4)
    m[:3, :3] = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                          [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                          [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]) * np.array(scl)
    m[:3, 3] = pos
    return m


class Tree:
    """A dump's nodes with their binary arrays, for cutting and joining."""
    def __init__(self, D, BIN):
        self.D, self.N, self.BIN = D, D["nodes"], bytearray(BIN)
        self.by = {n["path"]: n for n in self.N}

    def drop(self, *paths):
        cut = [p for p in paths if p in self.by]
        for p in set(paths) - set(cut):
            raise SystemExit("pack_table: no node " + p)
        for n in self.N:
            if any(n["path"] == p or n["path"].startswith(p + "/") for p in cut):
                n["cut"] = True

    def finish(self):
        """Renumbers what is left; tracks of nodes that went, go."""
        keep = [n for n in self.N if not n.get("cut")]
        at = {n["path"]: i for i, n in enumerate(keep)}
        for i, n in enumerate(keep):
            n["parent"] = -1 if i == 0 else at[n["path"].rpartition("/")[0] or keep[0]["path"]]
            n["children"] = []
        for i, n in enumerate(keep):
            if n["parent"] >= 0:
                keep[n["parent"]]["children"].append(i)
            if "anim" in n:
                for a in n["anim"]["animations"].values():
                    a["tracks"] = [t for t in a["tracks"] if t["target"] in at]
        self.D["nodes"] = keep
        self.D["script_vars"] = {}
        return self.D, bytes(self.BIN)

    def arr(self, s, key, dt, comp):
        if key not in s:
            return None
        off, size = s[key]
        return np.frombuffer(bytes(self.BIN[off:off + size]), dtype=dt).reshape(-1, comp)

    def put(self, a):
        while len(self.BIN) % 16:
            self.BIN.append(0)
        off = len(self.BIN)
        self.BIN += a.tobytes()
        return [off, a.nbytes]

    def add_mesh(self, parts):
        """parts: (material, positions, normals, uvs, indices). Returns the new mesh's handle."""
        M = self.D["resources"]["mesh"]
        M.append({"class": "ArrayMesh", "surfaces": [
            {"primitive": 3, "count": len(p), "index_count": len(i), "material": m, "vertex": self.put(p.astype(np.float32)),
             "normal": self.put(n.astype(np.float32)), "uv": self.put(u.astype(np.float32)), "index": self.put(i.astype(np.int32))}
            for m, p, n, u, i in parts]})
        return ["mesh", len(M) - 1]

    def swatches(self, names):
        """Hidden 1 x 1 quads carrying materials that only scripts use."""
        R = self.D["resources"]
        plain = {"class": "StandardMaterial3D", "albedo_color": [1, 1, 1, 1], "transparency": 0, "shading_mode": 1, "cull_mode": 0,
                 "texture_filter": 3, "texture_repeat": True, "roughness": 1.0, "blend_mode": 0, "uv1_scale": [1, 1, 1], "uv1_offset": [0, 0, 0]}
        p = np.array([[-.5, .5, 0], [.5, .5, 0], [-.5, -.5, 0], [.5, -.5, 0]])
        n, u = np.tile([0.0, 0.0, 1.0], (4, 1)), np.array([[0, 0], [1, 0], [0, 1], [1, 1]])
        i = np.array([0, 1, 2, 1, 3, 2])
        for name in names:
            tex, unlit, colour, blended = SWATCHES[name]
            m = dict(plain, name="swatch " + name, path="swatch " + name, albedo_color=colour,
                     shading_mode=0 if unlit else 1, transparency=1 if blended else 0)
            if tex:
                R["texture"].append({"class": "CompressedTexture2D", "path": tex})
                m["albedo_texture"] = ["texture", len(R["texture"]) - 1]
            R["material"].append(m)
            h = self.add_mesh([(["material", len(R["material"]) - 1], p, n, u, i)])
            q = {"name": "swatch " + name, "type": "MeshInstance3D", "path": "swatch " + name, "visible": False, "layers": 1,
                 "xf": [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0], "mesh": h, "joined": True}
            self.N.append(q); self.by[q["path"]] = q

    def surface(self, s):
        pos = self.arr(s, "vertex", np.float32, 3).astype(np.float64)
        nrm = self.arr(s, "normal", np.float32, 3)
        uv = self.arr(s, "uv", np.float32, 2)
        idx = self.arr(s, "index", np.int32, 1)
        nrm = np.tile([0.0, 1.0, 0.0], (len(pos), 1)) if nrm is None else nrm.astype(np.float64)
        uv = np.zeros((len(pos), 2)) if uv is None else uv
        return pos, nrm, uv, np.arange(len(pos)) if idx is None else idx.reshape(-1)

    def under(self, path):
        return [n for n in self.N if not n.get("cut") and (path == "." or n["path"] == path or n["path"].startswith(path + "/"))]

    def rel(self, n, root):
        """n's transform in root's space."""
        m, p = np.eye(4), n["path"]
        while p != root:
            q = self.by[p]
            if "xf" in q:
                m = mat4(q["xf"]) @ m
            up = p.rpartition("/")[0]
            if not up:
                break
            p = up
        return m

    def join(self, pk, root, nodes, name, sectors=0):
        """Joins these nodes' meshes, each cut to its own triangle budget first, into children of root: one per material
        (and per sector around the middle, so that what is behind the camera is still skipped)."""
        groups = {}
        for n in nodes:
            m = self.D["resources"]["mesh"][n["mesh"][1]]
            x = self.rel(n, root)
            nm = np.linalg.inv(x[:3, :3]).T
            over = n.get("surface_override") or []
            for k, s in enumerate(m["surfaces"]):
                if s.get("primitive", 3) != 3 or s["count"] == 0:
                    continue
                pos0, nrm0, uv0, idx0 = self.surface(s)
                pieces = [(n["path"], idx0)]
                if n["path"].endswith("/wires"):   # sixteen cables in one mesh: cut together they lost their roundness
                    pieces = [(n["path"] + ("/hung" if (pos0[i] @ x[:3, :3].T + x[:3, 3])[:, 1].min() > 8 else "/near"), i)
                              for i in strands(idx0, pos0)]
                pk.beside = None
                if n["path"].endswith("tabletop main padding2"):
                    c = [self.surface(q)[0] @ (np.linalg.inv(x) @ self.rel(m2, root))[:3, :3].T + (np.linalg.inv(x) @ self.rel(m2, root))[:3, 3]
                         for m2 in self.N if "port cover_socket" in m2["path"] and m2.get("mesh")
                         for q in self.D["resources"]["mesh"][m2["mesh"][1]]["surfaces"]]
                    if not c:
                        raise SystemExit("pack_table: the item remover's covers are gone")
                    pk.beside = np.vstack(c)
                for path, idx in pieces:
                    at, idx = np.unique(idx, return_inverse=True)
                    pos, nrm, uv = pos0[at], nrm0[at], uv0[at]
                    idx, pos, nrm, uv = pk.reduce(idx.astype(np.uint32), pos.astype(np.float32), nrm.astype(np.float32), uv.astype(np.float32), path)
                    used, idx = np.unique(idx, return_inverse=True)
                    pos, nrm, uv = pos[used] @ x[:3, :3].T + x[:3, 3], nrm[used] @ nm.T, uv[used]
                    nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)
                    if np.linalg.det(x[:3, :3]) < 0:
                        idx = idx.reshape(-1, 3)[:, ::-1].reshape(-1)
                    mt = n.get("material_override") or (over[k] if k < len(over) and over[k] else None) or s.get("material")
                    c = pos.mean(0)
                    sec = int((np.arctan2(c[2], c[0]) / (2 * np.pi) + 1) * sectors) % sectors if sectors else 0
                    key = (tuple(mt) if mt else None, sec, n.get("layers", 1))
                    groups.setdefault(key, []).append((pos, nrm, uv, idx))
                pk.beside = None
        out = 0
        for (mt, sec, layers), parts in groups.items():
            base, ps, ns, us, js = 0, [], [], [], []
            for p, q, u, i in parts:
                ps.append(p); ns.append(q); us.append(u); js.append(i + base); base += len(p)
            if base > 65000:
                raise SystemExit("pack_table: too many vertices in " + name)
            h = self.add_mesh([(list(mt) if mt else None, np.vstack(ps), np.vstack(ns), np.vstack(us), np.concatenate(js))])
            path = (root + "/" if root != "." else "") + "%s %d" % (name, out)
            n = {"name": "%s %d" % (name, out), "type": "MeshInstance3D", "path": path, "visible": True, "layers": layers,
                 "xf": [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0], "mesh": h, "joined": True}
            self.N.append(n); self.by[path] = n
            out += 1
        for n in nodes:
            n.pop("mesh", None)
            n["type"] = "Node3D"
        return out


def moving(T):
    """Every node an animation moves, shows or colours."""
    out = set()
    for n in T.N:
        if "anim" in n and not n.get("cut"):
            for a in n["anim"]["animations"].values():
                out |= {t["target"] for t in a["tracks"]}
    return out


def fixed(T, root, but):
    """The visible meshes under root that nothing in `but` (paths) is, holds or hides."""
    def free(p):
        while p and p != root:
            if p in but or not T.by[p].get("visible", True):
                return False
            p = p.rpartition("/")[0]
        return True
    return [n for n in T.under(root) if n.get("mesh") and not n.get("skin") and free(n["path"])]


OUTRO = (0.5434, -2.1732, 0.42)   # how tools/godot/table_outro.gd looks: turned up, turned round, half height over distance


def cubic(keys, t):
    """An animation track's value at t, as Godot's cubic interpolation gives it (keys at uneven times)."""
    ts = [k["t"] for k in keys]
    i = max(0, min(len(ts) - 2, int(np.searchsorted(ts, t, "right")) - 1))
    at = lambda k: np.atleast_1d(np.array(keys[max(0, min(len(ts) - 1, k))]["v"], float))
    when = lambda k: ts[max(0, min(len(ts) - 1, k))] - ts[i]
    pre, a, b, post, pt, bt, qt = at(i - 1), at(i), at(i + 1), at(i + 2), when(i - 1), when(i + 1), when(i + 2)
    t = min(max(t - ts[i], 0), bt)
    mix = lambda x, y, w: x + (y - x) * w
    a1, a2, a3 = mix(pre, a, 0 if pt == 0 else (t - pt) / -pt), mix(a, b, t / bt), mix(b, post, 1 if qt == bt else (t - bt) / (qt - bt))
    return mix(mix(a1, a2, (t - pt) / (bt - pt)), mix(a2, a3, t / qt), t / bt)


class TablePacker(Packer):
    def __init__(self, project, romfs, dump_dir, budget, seen):
        super().__init__(project, romfs, dump_dir, budget)
        self.update, self.seen = None, seen
        self.lamps, self.reduced, self.street = [], [], []
        self.beside = None   # corners of the parts beside the mesh being cut, in its own space
        self.tex_sat = 0.3   # the room's adjustment_saturation: here in the textures, there over the finished picture
        # (part of a texture's path, its longest edge): kept in 24-bit colour. Block compression turned these dark reds
        # into red and green blotches, and at 256 pixels one of the floor's covered 13 of the screen's up close (the original's floor has 1024).
        self.true_colour = (("_brick 2048", 1024), ("_concrete dark1", 1024), ("_concrete dark1_copy window", 256), ("_pipe base2", 512), ("_rust7", 1024),
                            ("tabletop felt highres", 512), ("new2_metal sheet albedo darker", 512, 1.0),
                            # the street: a wall's 2048 pixels cover 600 units, and the camera passes close by
                            ("main1_concrete 2048 exterior2", 1024, 1.0), ("main1_asphalt painted sector1", 1024, 1.0),
                            ("main1_asphalt seamless temp", 512, 1.0), ("main1_anodized aluminum white", 512, 1.0),
                            ("main1_tag1", 512, 1.0), ("main1_tag2", 512, 1.0), ("main1_tag3", 512, 1.0))
        self.true_gain = 1.11   # measured: the walls came out a fifth darker than the original's (the texture counts twice)

    def reduce(self, idx, pos, nrm, uv, node_path):
        # each joined part had its turn; a skinned one's corners keep their order, its bones go by it (and it is small)
        if node_path.rpartition("/")[2].startswith("joined") or "armature" in node_path:
            return idx, pos, nrm, uv
        most, error = self.budget.rule(node_path)
        if len(idx) // 3 <= max(64, most):
            return idx, pos, nrm, uv
        return self.cut(idx, pos, nrm, uv, most, error, node_path)

    def cut(self, idx, pos, nrm, uv, most, error, node_path):
        # slow to work out: kept beside the other conversions, by what went in and how it is done
        # corners shared with a separate part beside it (the ring and the item remover's covers in it) stay: with the
        # rounding of only one side cut down, the two edges came apart and the dark below showed as black lines
        held = None
        if self.beside is not None and len(self.beside):
            near = np.array([(np.abs(self.beside - q).max(1) < 0.003).any() for q in pos])
            held = near.astype(np.uint8) if near.any() else None
        h = hashlib.sha1(repr((most, error, FIT)).encode())
        for a in (idx, pos, nrm, uv) + (() if held is None else (held,)):
            h.update(np.ascontiguousarray(a).tobytes())
        kept = os.path.join(self.dump, "convcache", "mesh_" + h.hexdigest() + ".npz")
        if os.path.exists(kept):
            with np.load(kept) as z:
                out, dev = (z["i"], z["p"], z["n"], z["u"]), float(z["d"])
        else:
            out, dev = fit(idx, pos, nrm, uv, most, error, held=held)
            os.makedirs(os.path.dirname(kept), exist_ok=True)
            np.savez(kept, i=out[0], p=out[1], n=out[2], u=out[3], d=dev)
        self.reduced.append((dev, len(idx) // 3, len(out[0]) // 3, node_path))
        return out

    def read_dump(self, name):
        src = os.path.join(self.dump, SCENES[name])
        with open(src + ".json", encoding="utf-8") as f:
            D = json.load(f)
        with open(src + ".bin", "rb") as f:
            T = Tree(D, f.read())
        for n in T.N:
            if n["type"] in UNUSED_TYPES:
                T.drop(n["path"])
        if name == "room":
            self.room(T)
        elif name == "player":
            self.player(T)
        elif name == "outside":
            self.outside(T)
        elif name == "outro":
            self.outro(T)
        elif name == "remover":
            for side, n in (("left", 0), ("right", 1)):
                lamps = [q for q in T.under(".") if q.get("mesh") and "blinker single" in q["name"]
                         and ("blinker parent_001" in q["path"]) == bool(n)]
                T.join(self, ".", lamps, "joined lamps " + side)
        else:
            T.join(self, ".", fixed(T, ".", set()), "joined " + name)
        if name in SWATCHES_IN:
            T.swatches(SWATCHES_IN[name])
        self.glows(T.D["resources"])
        D, BIN = T.finish()
        return D, BIN, self.dump

    def glows(self, R):
        """The unlit green lamps and symbols: near white in the original, whose glow washes them out. They become the
        single-player counter's kind of material, which the renderer draws in its mint green, by the texture's alpha."""
        for m in R["material"]:
            if m.get("name") == "green black checker":   # the ring's arrows: black and green squares of one texture
                R["texture"][m["albedo_texture"][1]]["shape"] = True
                g = sum(MINT) / 3
                m.update(shading_mode=0, albedo_color=[g + (v - g) / self.tex_sat for v in MINT] + [1])   # (it is washed out again)
                continue
            c, t = m.get("albedo_color") or [1, 1, 1, 1], m.get("albedo_texture")
            shape = t and any(k in R["texture"][t[1]].get("path", "") for k in ("mp_health counter charge", "mp_round indicator"))
            if shape:
                R["texture"][t[1]]["icon"] = True   # never smaller than it was drawn
            if m.get("shading_mode") == 0 and (shape or (not t and c[:3] == [0, 1, 0])):
                m.update(shading_mode=1, emission_enabled=True, emission=[0, 1, 0, 1], emission_energy_multiplier=1.0, albedo_color=[1, 1, 1, c[3]])

    def keep(self, T, *paths):
        """Everything but these nodes, what is under them and what holds them goes."""
        for n in T.N:
            p = n["path"]
            if not any(p == k or p.startswith(k + "/") or k.startswith(p + "/") for k in paths) and T.N[0] is not n:
                n["cut"] = True

    def outside(self, T):
        """The street of the match's intro, its light worked out at the corners (table_outside.py)."""
        T.drop("main ui", "debugging")
        intro = "standalone managers/global animations/intro animator"
        ways = [T.by[intro]["anim"]["animations"]["global intro socket %d" % s]["tracks"] for s in range(4)]
        views = {}
        for w in ways:
            pos, rot = (next(t["keys"] for t in w if t["path"].endswith(":" + k)) for k in ("position", "rotation"))
            for t in np.arange(0, 12.5, .1):
                e, (x, y, z) = cubic(pos, t), cubic(rot, t)
                f = np.array([-np.sin(y) * np.cos(x), np.sin(x), -np.cos(y) * np.cos(x)])
                views.setdefault((*np.round(e / 2).astype(int), *np.round(f * 5).astype(int)), (e, f))
        views = list(views.values())
        look = [(f, np.cos(np.radians(43))) for e, f in views if np.linalg.norm(e - [-55.9131, 19.5369, -143.774]) < 5]
        street = table_outside.Street(self, T, lambda t: os.path.join(self.dump, "embedded", t["embedded_png"]) if t.get("embedded_png")
                                      else os.path.join(self.game, t["path"][6:]))
        parts = street.build(views)
        parts["sky"] = [street.stars(os.path.join(self.game, "multiplayer/misc/stars.png"), np.array([-55.9131, 19.5369, -143.774]), look)]
        arm = table_outside.STREET + "/exterior environment parent/hustler_armature"
        dancers = ["dancers parent/dancer export%d" % i for i in table_outside.DANCERS]
        self.keep(T, "WorldEnvironment", "global camera", intro, arm, table_outside.STREET + "/animator_hustler", *dancers)
        for cell, surfaces in parts.items():
            for i, s in enumerate(surfaces):
                name = "joined %s %d" % (cell, i)
                T.N.append({"name": name, "type": "MeshInstance3D", "path": name, "visible": True, "layers": 1,
                            "xf": [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0], "mesh": T.add_mesh([s[:5]]), "joined": True})
                T.D["resources"]["mesh"][-1]["surfaces"][0]["share"] = s[5]
                T.by[name] = T.N[-1]
        # the two kinds of people: lit as they move by the renderer, or black in front of the club's lights
        R = T.D["resources"]["material"]
        for n in T.N:
            if n.get("cut") or not n.get("skin") or not n.get("mesh"):
                continue
            for s in T.D["resources"]["mesh"][n["mesh"][1]]["surfaces"]:
                if s.get("outside"):
                    continue
                m = dict(R[s["material"][1]]) if s.get("material") else {"class": "StandardMaterial3D"}
                if "dancer" in n["path"]:
                    m = {"class": "StandardMaterial3D", "albedo_color": [0, 0, 0, 1], "cull_mode": m.get("cull_mode", 0), "roughness": 1.0}
                else:
                    m["baked"] = 1.
                    lin, sq = street.mean(m.get("albedo_texture"))
                    x = T.rel(n, ".")[:3, 3]
                    self.street = ["outside.moon|" + " ".join("%g" % v for v in street.lights["exterior moon"]["dir"]),
                                   "outside.moon_colour|" + " ".join("%g" % v for v in street.lights["exterior moon"]["colour"] * (lin / sq)),
                                   "outside.lamp|" + " ".join("%g" % v for v in street.lights["exterior wall"]["pos"]),
                                   "outside.lamp_colour|" + " ".join("%g" % v for v in street.lights["exterior wall"]["colour"] * (lin / sq))]
                m.update(shading_mode=0, name="outside " + (m.get("name") or "dancer"))
                R.append(m)
                s["material"], s["outside"] = ["material", len(R) - 1], True

    def outro(self, T):
        """The results screen's view: the original's own picture of it (tools/godot/table_outro.gd) far behind the airplane."""
        plane = table_outside.STREET + "/exterior environment parent/airplane"
        self.keep(T, "WorldEnvironment", "global camera", "standalone managers/global animations/outro animator", plane)
        ui = "main ui/match results ui/"
        for name, src in (("shell", ui + "speaker_shell load ui"), ("fire", ui + "most damage dealt/speaker_text fire"),
                          ("click", ui + "match results pivot parent/speaker_click match result")):
            n = dict(T.by[src], name="speaker results " + name, path="speaker results " + name)
            n.pop("cut", None); n.pop("xf", None)
            T.N.append(n); T.by[n["path"]] = n
        view = os.path.join(self.dump, "embedded", "outro_view.png")
        if not os.path.exists(view):
            raise SystemExit("pack_table: %s is missing (make dump-table)" % view)
        R = T.D["resources"]
        R["texture"].append({"class": "CompressedTexture2D", "path": "outro view", "embedded_png": "outro_view.png", "picture": True})
        R["material"].append({"class": "StandardMaterial3D", "name": "outro view", "shading_mode": 0, "baked": 0., "cull_mode": 2, "roughness": 1.0,
                              "albedo_color": [1, 1, 1, 1], "albedo_texture": ["texture", len(R["texture"]) - 1], "texture_repeat": False, "texture_filter": 3})
        (turn_x, turn_y, high), wide, far = OUTRO, OUTRO[2] * 1.5, 3000.
        cy, sy, cx, sx = np.cos(turn_y), np.sin(turn_y), np.cos(turn_x), np.sin(turn_x)
        right, up, back = np.array([cy, 0, -sy]), np.array([sy * sx, cx, cy * sx]), np.array([sy * cx, -sx, cy * cx])
        at = np.array(T.by["standalone managers/global animations/outro animator"]["anim"]["animations"]["show outro"]["tracks"][0]["keys"][0]["v"])
        p = np.array([at + far * (right * wide * i + up * high * j - back) for i, j in ((-1, 1), (1, 1), (-1, -1), (1, -1))])
        T.N.append({"name": "outro view", "type": "MeshInstance3D", "path": "outro view", "visible": True, "layers": 1, "joined": True,
                    "xf": [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0],
                    "mesh": T.add_mesh([(["material", len(R["material"]) - 1], p, np.ones((4, 3)), np.array([[0, 0], [1, 0], [0, 1], [1, 1.]]), np.array([0, 1, 2, 1, 3, 2]))])})
        T.by["outro view"] = T.N[-1]

    def room(self, T):
        T.drop("main ui", "debugging", "free look cam", "global camera", "dancers parent", "exterior window emission plane1",
               "exterior window emission plane segment2", "speaker parent/speakers_ui")
        env = "interior environment main1"
        for n in T.N:   # what no gameplay camera ever sees
            p = n["path"]
            if n.get("mesh") and not n.get("cut") and p.startswith((env, "exterior environment main", "interior upper main", "wall gasket", "tabletop blockout")) \
                    and p not in self.seen and "lerp" not in p and "blinker" not in p and "/device audio/dots" not in p:
                n.pop("mesh")
                n["type"] = "Node3D"
        for n in T.N:
            if n["path"].startswith("exterior environment main/") and "anim" in n:
                T.drop(n["path"])
        par = env + "/interior environment parent/"
        # small lamps that go on and off by themselves, each on its own (MP_RandBlinkerBranch)
        def lamps(nodes, label, r1, r2):
            for g in range(len(nodes)):
                path = par + "lamps %s %d" % (label, g)
                T.N.append({"name": path.rpartition("/")[2], "type": "Node3D", "path": path, "visible": True, "xf": [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]})
                T.by[path] = T.N[-1]
                mine = [nodes[g]]
                T.join(self, par[:-1], mine, "joined lamp %s %d" % (label, g))
                for n in T.N:
                    if n["name"].startswith("joined lamp %s %d " % (label, g)):
                        del T.by[n["path"]]
                        n["path"] = path + "/" + n["name"]
                        T.by[n["path"]] = n
                self.lamps.append("lamp|%s|%g|%g" % (path, r1, r2) if r1 else "meter|%s|%d|%d" % (path, *divmod(g, 10)))
        have = lambda k: [n for n in T.N if n.get("mesh") and not n.get("cut") and k in n["path"]]
        lamps(have("/device combinator/light combinator vertical"), "combinator", 1, 5)
        lamps(have("/blinker power supply"), "power", 2, 7)
        # the audio device's two level meters of ten lights (MP_PropAudioDevice)
        dots = sorted(have("/device audio/dots"), key=lambda n: n["path"])
        assert len(dots) == 20
        lamps(dots, "audio", 0, 0)
        still = moving(T) | {par + "device voltmeter/arrow subparent/voltmeter arrow parent"}
        T.join(self, ".", fixed(T, env, still | {p.split("|")[1] for p in self.lamps}) + fixed(T, "wall gasket", set()), "joined room", sectors=6)
        # what the room shows of the street: hidden while the intro draws the whole street
        T.join(self, ".", fixed(T, "exterior environment main", set()) + fixed(T, "interior upper main parent new1", set()), "joined street")
        pad = "tabletop blockout/tabletop main parent_001/tabletop main padding2/"
        T.join(self, ".", fixed(T, "tabletop blockout", {pad + "tabletop item remover port covers parent", pad + "item remover lower part blinker"}),
               "joined table")
        cen = "main centerpiece pivot parent/shotgun main parent/shotgun secondary parent"
        arms = [n["path"] for n in T.under(cen) if n["name"].startswith("rotator arm_") and n["name"].endswith("stock arm")]
        for i in range(4):
            c = "health counters main parent/health counter parent%d" % (i + 1)
            T.join(self, c, fixed(T, c, set()), "joined counter")
        mc = "shell sequence machine main parent"
        self.weld(T, mc, moving(T), lambda n: "single shell parent" in n["path"])
        self.weld(T, cen, moving(T) | set(arms), lambda n: "shotgun visible model" in n["path"] or "forestock" in n["path"])

    def weld(self, T, root, still, skip):
        """Joins, under every node that moves, the parts that move only with it."""
        for top in [root] + sorted(p for p in still if p.startswith(root + "/")):
            if top not in T.by or T.by[top].get("cut"):
                continue
            parts = [n for n in fixed(T, top, still) if not skip(n)]
            if len(parts) > 1:
                T.join(self, top, parts, "joined parts")

    def player(self, T):
        gun = "shotgun main parent/shotgun secondary parent"
        T.drop("user ui", "debugging", "user third person view2", "user third person view3", "user third person view4",
               "tabletop blockout", "hover pan object", "hover pan object_self", "user inspect object", "user inspect object1",
               "health indicator timeout slider ui main parent", gun + "/main parent hand_shotgun holding R2DELETE",
               "user managers/user_timeout", "user managers/user_debug", "user managers/user_customization", "grid colliders parent")
        head = "user third person view/user model upper parent/user model kickback parent/user model main parent/user model secondary parent/user model look parent/placeholder visual model"
        T.drop(head + "/base mesh", head + "/temp smiley mesh")
        # the plain hands from before the hand models: hidden for good
        for n in T.N:
            if n.get("mesh") and not n.get("visible", True) and not n.get("cut") and n["path"].count("/") \
                    and n["path"].split("/")[-2] in POSES and not n["name"].startswith("mesh_cig"):
                T.drop(n["path"])
        self.hands(T)
        still = moving(T)
        keep = {p for p in still}
        for n in T.N:
            if not n.get("cut") and ("jammer button" in n["name"] or n["name"].startswith(("screen", "jammer bootup", "user name", "indicator remote blinker", "zippo jet"))):
                keep.add(n["path"])
        tops = [n["path"] for n in T.N if not n.get("cut") and n.get("mesh") and not n.get("joined") and
                (n["path"].count("/") and n["path"].rpartition("/")[0].rpartition("/")[2] in ("items", "item visuals parent", "user detatched meshes")
                 or n["path"] in ("item briefcase main parent/item briefcase mesh parent", "briefcase machine main parent/briefcase machine arms parent/briefcase machine arms"))]
        for t in tops:
            for top in [t] + sorted(p for p in keep if p.startswith(t + "/")):
                if T.by[top].get("cut"):
                    continue
                parts = [n for n in fixed(T, top, keep) if "label3d" not in n]
                if len(parts) > 1:
                    T.join(self, top, parts, "joined parts")

    def hands(self, T):
        R = T.D["resources"]
        done = {}
        for inst in [n for n in T.N if n["name"] == "main hand instance" and not n.get("cut")]:
            holder = inst["path"].split("/")[-2]
            track = POSES[holder]
            side = track[6]
            root = inst["path"] + "/main hand instance_" + side
            bones_node = T.by[root + "/hand main instance_%s/hand main armature_%s/Skeleton3D" % (side, side)]
            anims = T.by[root + "/animator_" + side]["anim"]["animations"]
            bones = bones_node["bones"]
            pose = {b["name"]: [list(b["pos"]), list(b["rot"]), list(b["scl"])] for b in bones}
            first = "track_R_grabbing shotgun" if track == "track_R_shotgun trigger" else "track_%s_reset position" % side
            for a in (first, track):   # MP_MainHandInstance._ready: a base pose, then its own over it
                for t in anims[a]["tracks"]:
                    pose[t["sub"]][{1: 0, 2: 1, 3: 2}[t["type"]]] = t["keys"][-1]["v"]
            glob = []
            for b in bones:
                m = trs(*pose[b["name"]])
                glob.append(glob[b["parent"]] @ m if b["parent"] >= 0 else m)
            index = {b["name"]: i for i, b in enumerate(bones)}
            for n in [n for n in T.under(bones_node["path"]) if n.get("mesh") and n.get("skin")]:
                sid = next((v for k, v in SKINS.items() if n["name"].endswith(k)), 0)
                if not sid:
                    continue
                key = (track, sid)
                x = T.rel(n, inst["path"])
                if key not in done:
                    pal = np.array([glob[index[b["name"]] if b["bone"] < 0 else b["bone"]] @ mat4(b["pose"]) for b in R["skin"][n["skin"][1]]["binds"]])
                    parts = []
                    for s in R["mesh"][n["mesh"][1]]["surfaces"]:
                        pos, nrm, uv, idx = T.surface(s)
                        bpv = s.get("bones_per_vertex", 4)
                        bi, bw = T.arr(s, "bones", np.int32, bpv), T.arr(s, "weights", np.float32, bpv).astype(np.float64)
                        bw = bw / np.maximum(bw.sum(1, keepdims=True), 1e-9)
                        m = np.einsum("vb,vbij->vij", bw, pal[bi])
                        p = np.einsum("vij,vj->vi", m[:, :3, :3], pos) + m[:, :3, 3]
                        q = np.einsum("vij,vj->vi", m[:, :3, :3], nrm)
                        p, q = p @ x[:3, :3].T + x[:3, 3], q @ np.linalg.inv(x[:3, :3])
                        q /= np.maximum(np.linalg.norm(q, axis=1, keepdims=True), 1e-9)
                        parts.append((s.get("material"), p, q, uv, idx))
                    done[key] = T.add_mesh(parts)
                path = inst["path"] + "/skin%d" % sid
                T.N.append({"name": "skin%d" % sid, "type": "MeshInstance3D", "path": path, "visible": sid == 1, "layers": n.get("layers", 1),
                            "xf": [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0], "mesh": done[key]})
                T.by[path] = T.N[-1]
            T.drop(inst["path"] + "/main hand instance_R", inst["path"] + "/main hand instance_L", inst["path"] + "/hand instance branch")
        print("hands: %d poses" % len(done))


# ------------------------------------------------------------------------------------- the scripts' settings
def blocks(path):
    """A text scene as (header fields, body {name: value}) pairs, and its external files by id."""
    txt = open(path, encoding="utf-8").read()
    out, ext = [], {}
    for b in re.split(r"\n(?=\[)", txt):
        head, _, body = b.partition("\n")
        f = dict(re.findall(r'(\w+)="([^"]*)"', head))
        f["kind"] = head[1:].split(" ", 1)[0].rstrip("]")
        if f["kind"] == "ext_resource":
            ext[f["id"]] = f["path"]
            continue
        vals = {}
        if f["kind"] in ("node", "sub_resource") and f.get("type") not in ("ArrayMesh", "Animation", "Skin"):
            for m in re.finditer(r"^([\w]+) = (.*(?:\n(?![\w/]+ = |$).*)*)", body, re.M):
                vals[m.group(1)] = m.group(2)
        out.append((f, vals))
    return out, ext


class Settings:
    """table.txt: `n|key|numbers...` and `s|key|sound ids...`; a list of vectors is its numbers in a row."""
    def __init__(self, pk):
        self.pk, self.lines = pk, []
        self.lengths = {}

    def sound(self, res):
        if not res.lower().endswith((".ogg", ".wav", ".mp3")):
            return -1
        src = os.path.join(self.pk.game, res[6:])
        if not os.path.isfile(src):
            raise SystemExit("pack_table: no sound " + res)
        if res not in self.lengths:
            import subprocess
            r = subprocess.run([pack.shutil.which("ffprobe") or FFPROBE, "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", src],
                               capture_output=True, text=True)
            self.lengths[res] = float(r.stdout.strip() or 0)
        return self.pk.sound({"path": res, "length": self.lengths[res]})

    def value(self, key, v, ext):
        refs = re.findall(r'ExtResource\("([^"]+)"\)', v)
        if refs:
            paths = [ext[r] for r in refs]
            snd = [self.sound(p) for p in paths]
            if all(s >= 0 for s in snd):
                self.lines.append("s|%s|%s" % (key, " ".join(map(str, snd))))
            elif all(p.endswith(".png") for p in paths):
                tid = [self.pk.texture({"path": p}, "")[0] for p in paths]
                self.lines.append("t|%s|%s" % (key, " ".join(map(str, tid))))
            return
        if re.search(r"NodePath|SubResource|PackedStringArray", v):
            return
        if v in ("true", "false"):
            nums = ["1" if v == "true" else "0"]
        elif v.startswith('"'):
            self.lines.append("w|%s|%s" % (key, v.strip('"')))
            return
        else:
            nums = re.findall(r"-?\d+(?:\.\d+)?(?:e-?\d+)?", re.sub(r"Vector[23]|Color", "", v))
        if nums:
            self.lines.append("n|%s|%s" % (key, " ".join(nums)))

    def scene(self, path, keep):
        bl, ext = blocks(path)
        subs = {f["id"]: v for f, v in bl if f["kind"] == "sub_resource"}
        for f, v in bl:
            if f["kind"] != "node" or not keep(f, v):
                continue
            for k, x in v.items():
                if k not in ("script", "transform", "libraries"):
                    self.value(f["name"] + "." + k, x, ext)
        return bl, ext, subs


def settings(pk, mp):
    S = Settings(pk)
    unused = ("blinker", "timeout", "button", "cursor", "mp_text fire", "match result", "interaction branch", "shaker branch",
              "randblinkerbranch", "controller manager")
    mgr = lambda f, v: f.get("type") == "Node" and "script" in v and not any(k in f["name"].lower() for k in unused)
    bl, ext, subs = S.scene(os.path.join(mp, "scenes", "mp_main.tscn"), mgr)
    man = {f["name"]: v for f, v in bl if f["kind"] == "node" and f.get("type") == "Node"}
    ids = lambda s: re.findall(r'SubResource\("([^"]+)"\)', s)
    names = {}
    for r in ids(man["game state manager"]["MAIN_item_resource_array"]):
        v = subs[r]
        name = v["name"].strip('"')
        if name not in ITEMS:
            continue
        i = int(v["id"])
        names[name] = i
        for k, x in v.items():
            if k not in ("script", "instance", "id"):
                S.value("item%d.%s" % (i, k), x, ext)
        ib, iext = blocks(os.path.join(mp, "instances", "item instances", "mp_item_%s.tscn" % name))
        for f, w in ib:
            if f["kind"] == "node" and f["name"] in ("mp_pickup indicator", "mp_interaction branch"):
                for k, x in w.items():
                    if k != "script":
                        S.value("item%d.%s" % (i, "hover." + k if "pickup" in f["name"] else k), x, iext)
    for i, r in enumerate(ids(man["music manager"]["trackArray"])):
        for k, x in subs[r].items():
            if k != "script":
                S.value("track%d.%s" % (i, k), x, ext)
    ub, uext, usub = S.scene(os.path.join(mp, "instances", "user_instance_main_1.tscn"), mgr)
    for f, v in ub:
        if f.get("name") == "user_camera manager":
            for r in ids(v["socketArray"]):
                c = usub[r]
                g = lambda k: " ".join(re.findall(r"-?\d+(?:\.\d+)?", c[k].replace("Vector3", ""))) if k in c else "0 0 0"
                S.lines.append("c|%s|%s|%s|%s" % (c["socketName"].strip('"'), g("pos"), g("rot"), c.get("fov", "75")))
    # what the speakers' dump lacks: how they fade with distance (0 1/distance, 2 logarithmic), whether sounds overlap, and where they end
    for name, blk in (("room", bl), ("player", ub)):
        for f, v in blk:
            if f.get("type", "").startswith("AudioStreamPlayer") and "stream" in v or f.get("name", "").startswith("user speaker"):
                S.lines.append("a|%s|%s|%s %s %d" % (name, f["name"], v.get("attenuation_model", "0"), v.get("max_polyphony", "1"), float(v.get("max_distance", 0))))
    for scene in ("machine_item remover",):
        S.scene(os.path.join(mp, "instances", scene + ".tscn"), lambda f, v: f.get("type") == "Node" and "script" in v)
    return S.lines


def lobby_sounds(pk, mp):
    """mp_lobby.tscn's speakers: s|lobby.<name>|sound and n|lobby.<name>.db|volume."""
    want = {"speaker_press": "press", "speaker_hover": "hover", "speaker_info change": "info", "speaker_music lobby": "music",
            "speaker_lobby intro": "intro", "speaker_lobby exit": "exit", "speaker_enter to main": "enter"}
    S = Settings(pk)
    with open(os.path.join(mp, "scenes", "mp_lobby.tscn"), encoding="utf-8") as f:
        text = f.read()
    ext = {m[2]: m[1] for m in re.finditer(r'\[ext_resource type="AudioStream"[^\]]*path="([^"]+)" id="([^"]+)"', text)}
    for m in re.finditer(r'\[node name="([^"]+)" type="AudioStreamPlayer2D" parent="\."\]\n((?:.+\n)*)', text):
        if m[1] in want:
            S.lines.append("s|lobby.%s|%d" % (want[m[1]], S.sound(ext[re.search(r'stream = ExtResource\("([^"]+)"\)', m[2])[1]])))
            v = re.search(r"volume_db = (\S+)", m[2])
            S.lines.append("n|lobby.%s.db|%s" % (want[m[1]], v[1] if v else "0"))
    if len(S.lines) != 2 * len(want):
        raise SystemExit("pack_table: the lobby's speakers have changed")
    return S.lines


def results_sounds(pk, mp):
    """The results screen's: s|results.<name>|sounds, one of which plays each time."""
    S = Settings(pk)
    with open(os.path.join(mp, "scenes", "mp_main.tscn"), encoding="utf-8") as f:
        text = f.read()
    ext = {m[2]: m[1] for m in re.finditer(r'\[ext_resource type="AudioStream"[^\]]*path="([^"]+)" id="([^"]+)"', text)}
    node = lambda name: re.search(r'\[node name="%s"[^\n]*\]\n((?:.+\n)*)' % re.escape(name), text)[1]
    for name, src, key in (("shell", "speaker_shell load ui", "stream"), ("fire", "mp_text fire damage dealt", "rand_sound_array"),
                           ("click", "dialogue_match result", "soundArray_clicks")):
        found = re.findall(r'ExtResource\("([^"]+)"\)', re.search(r"%s = (.*)" % key, node(src))[1])
        # the letters all sound the same: MP_Dialogue plays the last of its four
        S.lines.append("s|results.%s|%s" % (name, " ".join(str(S.sound(ext[i])) for i in (found[3:4] if name == "click" else found))))
        S.lines.append("a|room|speaker results %s|0 60 0" % name)
    return S.lines


FFPROBE = "ffprobe"


def ui_images(project, out):
    """The lobby's icons and the picture of a player without one."""
    from PIL import Image
    import subprocess
    import tempfile
    tex3ds = shutil.which("tex3ds") or r"C:\devkitPro\tools\bin\tex3ds.exe"
    mp = os.path.join(project, "multiplayer")
    shutil.rmtree(os.path.join(out, "ui"), ignore_errors=True)
    os.makedirs(os.path.join(out, "ui"))
    for name, src, size, fmt in (("globe", "textures/mp_icon network globe2.png", 32, "la8"), ("door", "misc/icons/icon_door2.png", 32, "la8"),
                                 ("copy", "textures/mp_icon copy.png", 32, "la8"), ("player", "misc/default pfp.png", 64, "rgb565")):
        im = Image.open(os.path.join(mp, *src.split("/"))).convert("RGBA")
        if fmt == "la8":                 # drawn in one colour: only the shape counts
            im = Image.merge("RGBA", [Image.new("L", im.size, 255)] * 3 + [im.getchannel("A")])
        with tempfile.TemporaryDirectory() as t:
            png = os.path.join(t, name + ".png")
            im.resize((size, size), Image.LANCZOS).save(png)
            subprocess.run([tex3ds, "-f", fmt, "-z", "none", "-o", os.path.join(out, "ui", name + ".t3x"), png], check=True, capture_output=True)


def main():
    if sys.argv[1] == "--ui":            # only these: --ui <project> <romfs>
        ui_images(sys.argv[2], os.path.join(sys.argv[3], "table"))
        return
    dump_dir, project, romfs = sys.argv[1:4]
    out = os.path.join(romfs, "table")
    for d in ("scenes", "data", "tex", "sfx"):
        shutil.rmtree(os.path.join(out, d), ignore_errors=True)
        os.makedirs(os.path.join(out, d))
    import glob
    ffmpeg = shutil.which("ffmpeg") or (glob.glob(os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\Gyan.FFmpeg*\*\bin\ffmpeg.exe")) or [None])[0]
    if not ffmpeg:
        raise SystemExit("ffmpeg not found: install it (winget install Gyan.FFmpeg) or put it on PATH")
    global FFPROBE
    FFPROBE = os.path.join(os.path.dirname(ffmpeg), "ffprobe" + os.path.splitext(ffmpeg)[1])
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "table_seen.txt"), encoding="utf-8") as f:
        seen = {l.rstrip("\n") for l in f if l.strip() and not l.startswith("#")}
    keep = ("placeholder visual model", "main hand instance", "shotgun", "/items/", "tabletop", "health counter")
    pk = TablePacker(project, out, dump_dir, TableBudget(keep=keep), seen)
    for name in SCENES:
        pk.pack_scene(name)
        s = pk.stats[name]
        print("%-22s tris %6d -> %5d  nodes %4d  surfaces %3d  anims %3d  %4d KB" % (name, s["tris_in"], s["tris_out"], s["nodes"], s["surfaces"],
              s["anims"], (s["vbytes"] + s["ibytes"]) // 1024))
    ui_images(project, out)
    lines = settings(pk, os.path.join(project, "multiplayer"))
    shutil.copyfile(os.path.join(os.path.dirname(os.path.normpath(dump_dir)), "text_EN.txt"), os.path.join(out, "data", "text_EN.txt"))
    shutil.copyfile(os.path.join(os.path.dirname(os.path.normpath(dump_dir)), "lobby_noise.bin"), os.path.join(out, "data", "lobby_noise.bin"))
    lines += pk.lamps + pk.layout_extra + ["n|" + l for l in pk.street]
    lines += results_sounds(pk, os.path.join(project, "multiplayer"))
    lines += lobby_sounds(pk, os.path.join(project, "multiplayer"))
    with open(os.path.join(out, "data", "table.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("settings: %d lines" % len(lines))
    with ThreadPoolExecutor(2) as ex:   # side by side, 6 converters each
        t = ex.submit(pk.build_textures, shutil.which("tex3ds") or r"C:\devkitPro\tools\bin\tex3ds.exe", 6)
        s = ex.submit(pk.build_audio, ffmpeg, workers=6)
        tex, snd = t.result(), s.result()
    print("cut models furthest from their shape (share of their size, triangles):")
    for d, a, b, p in sorted(pk.reduced, reverse=True)[:40]:
        print("  %.3f %6d -> %4d  %s" % (d, a, b, p[-95:]))
    size = lambda d: sum(os.path.getsize(os.path.join(out, d, f)) for f in os.listdir(os.path.join(out, d))) / 1048576
    print("textures: %d (%.1f MB)  sounds: %d (%.1f MB)  scenes: %.1f MB" % (len(tex), size("tex"), len(snd), size("sfx"), size("scenes")))


if __name__ == "__main__":
    main()
