"""HOME Menu art from the user's own copy of the game, built locally (never committed, never shipped).

  <out>/icon.png      48 x 48 SMDH icon: the game's desktop icon (project.godot config/icon)
  <out>/banner.gltf   the 3D banner (for pycgfx -> CGFX): the title logo flat at the back, and the table's
                      shotgun (its meshes and textures, from the scene dump) below it, hovering and racking its
                      pump on a 4 s loop; one atlas texture
  <out>/banner.png    a flat 256 x 128 fallback (the logo), for bannertool without pycgfx

Framed for the HOME Menu banner camera (pycgfx banner-camera.gltf: eye at y 1, z 44.8, 30 degree vertical FOV).

usage: python tools/make_banner.py <dump dir> <game dir> <out dir>
"""
import base64
import io
import json
import math
import os
import re
import struct
import sys

import numpy as np
from PIL import Image

SHOTGUN = "tabletop parent/shotgun main parent/shotgun parent new"
PARTS = ("", "/shotgun cut segment", "/shotgun-forearm_003", "/shotgun-forearm_003/shotgun_bolt carrier_003")
LOGO = "misc/logo1 main buckshot2.png"   # the title screen's logo (menu.tscn)
TEX = 128                                 # texture size: the CGFX must stay under 512 KB


TILT = float(__import__('os').environ.get('BANNER_TILT', -90))   # turn about the barrel: the side faces the viewer
KEEP = 0.45   # the share of the shotgun's triangles kept (meshoptimizer), for the 512 KB limit


def simplify(idx, pos, nrm, uv, keep):
    try:
        import meshoptimizer as mo
    except ImportError:
        return idx
    target = max(3, int(len(idx) // 3 * keep)) * 3
    if len(idx) // 3 < 64:
        return idx
    dst = np.zeros(len(idx), np.uint32)
    src = np.ascontiguousarray(idx.astype(np.uint32))
    p = np.ascontiguousarray(pos.astype(np.float32))
    attrs = np.ascontiguousarray(np.hstack([nrm, uv]).astype(np.float32))
    w = np.array([0.5, 0.5, 0.5, 1.0, 1.0], np.float32)
    try:
        n = mo.simplify_with_attributes(dst, src, p, attrs, w, target_index_count=target, target_error=0.02)
    except Exception:
        n = mo.simplify(dst, src, p, target_index_count=target, target_error=0.02)
    if n > target * 1.5:
        n2 = mo.simplify_sloppy(dst, src, p, target_index_count=target, target_error=0.02)
        if n2 >= 3:
            n = n2
    return dst[:n].astype(np.int64) if n >= 3 else idx


def xf_mat(xf):
    m = np.eye(4)
    m[:3, :3] = np.array([xf[0:3], xf[3:6], xf[6:9]]).T
    m[:3, 3] = xf[9:12]
    return m


def res_path(game_dir, res):
    return os.path.join(game_dir, res.replace("res://", ""))


class Gltf:
    def __init__(self):
        self.buf = bytearray()
        self.views, self.accs, self.meshes, self.nodes = [], [], [], []
        self.mats, self.texs, self.images, self.anims = [], [], [], []
        self.mat_index = {}

    def view(self, data, target=None):
        while len(self.buf) % 4:
            self.buf += b"\0"
        v = {"buffer": 0, "byteOffset": len(self.buf), "byteLength": len(data)}
        if target:
            v["target"] = target
        self.buf += data
        self.views.append(v)
        return len(self.views) - 1

    def acc(self, arr, kind, ctype=5126, target=None, minmax=False):
        a = {"bufferView": self.view(arr.tobytes(), target), "componentType": ctype, "count": len(arr), "type": kind}
        if minmax:
            a["min"] = np.atleast_1d(arr.min(axis=0)).tolist()
            a["max"] = np.atleast_1d(arr.max(axis=0)).tolist()
        self.accs.append(a)
        return len(self.accs) - 1

    def image(self, im):
        b = io.BytesIO()
        im.save(b, "PNG", optimize=True)
        self.images.append({"uri": "data:image/png;base64," + base64.b64encode(b.getvalue()).decode()})
        self.texs.append({"source": len(self.images) - 1})
        return len(self.texs) - 1

    def material(self, key, im, blend=False, unlit=False):
        if key in self.mat_index:
            return self.mat_index[key]
        m = {"pbrMetallicRoughness": {"baseColorTexture": {"index": self.image(im)}, "metallicFactor": 0,
                                      "roughnessFactor": 1}, "doubleSided": True}
        if blend:
            m["alphaMode"] = "BLEND"
        self.mats.append(m)
        self.mat_index[key] = len(self.mats) - 1
        return self.mat_index[key]

    def write(self, path):
        # pycgfx looks every node, mesh, material and texture up by name
        for kind, items in (("node", self.nodes), ("mesh", self.meshes), ("mat", self.mats), ("img", self.images)):
            for i, it in enumerate(items):
                it.setdefault("name", "%s%d" % (kind, i))
        for i, a in enumerate(self.anims):
            a.setdefault("name", "anim%d" % i)
        doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": getattr(self, "roots", [0])}], "nodes": self.nodes,
               "meshes": self.meshes, "materials": self.mats, "textures": self.texs, "images": self.images,
               "samplers": [], "accessors": self.accs, "bufferViews": self.views,
               "buffers": [{"byteLength": len(self.buf),
                            "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(self.buf)).decode()}]}
        if self.anims:
            doc["animations"] = self.anims
        with open(path, "w") as f:
            json.dump(doc, f)


def load_tex(game_dir, res, size, alpha=False):
    im = Image.open(res_path(game_dir, res)).convert("RGBA" if alpha else "RGB")
    return im.resize((size, size), Image.LANCZOS)


def main():
    dump_dir, game_dir, out = sys.argv[1:4]
    os.makedirs(out, exist_ok=True)

    # ---- the icon: project.godot's config/icon, 48 x 48
    proj = open(os.path.join(game_dir, "project.godot"), encoding="utf-8").read()
    m = re.search(r'config/icon="([^"]+)"', proj)
    icon = Image.open(res_path(game_dir, m.group(1))).convert("RGBA")
    icon.resize((48, 48), Image.LANCZOS).save(os.path.join(out, "icon.png"))

    # ---- the logo, cropped to its pixels
    logo = Image.open(os.path.join(game_dir, LOGO)).convert("RGBA")
    logo = logo.crop(logo.getbbox())
    flat = Image.new("RGBA", (256, 128), (0, 0, 0, 255))
    lw = 240
    lh = round(logo.height * lw / logo.width)
    if lh > 120:
        lh, lw = 120, round(logo.width * 120 / logo.height)
    small = logo.resize((lw, lh), Image.LANCZOS)
    flat.alpha_composite(small, ((256 - lw) // 2, (128 - lh) // 2))
    flat.convert("RGB").save(os.path.join(out, "banner.png"))

    # ---- the shotgun from the scene dump
    d = json.load(open(os.path.join(dump_dir, "main.json"), encoding="utf-8"))
    BIN = open(os.path.join(dump_dir, "main.bin"), "rb").read()
    N = {n["path"]: n for n in d["nodes"]}
    R = d["resources"]

    def arr(s, key, dt, comp):
        off, size = s[key]
        return np.frombuffer(BIN, dtype=dt, count=size // np.dtype(dt).itemsize, offset=off).reshape(-1, comp)

    g = Gltf()
    prims = []   # (pos, nrm, uv, idx, material key, image)
    for part in PARTS:
        # the part's transform relative to the shotgun's root
        mtx = np.eye(4)
        p = SHOTGUN + part
        while p != SHOTGUN:
            mtx = xf_mat(N[p]["xf"]) @ mtx
            p = p.rsplit("/", 1)[0]
        n = N[SHOTGUN + part]
        mesh = R["mesh"][n["mesh"][1]]
        over = n.get("material_override")
        for s in mesh["surfaces"]:
            if s.get("primitive", 3) != 3:
                continue
            mat = R["material"][(over or s["material"])[1]]
            t = mat.get("albedo_texture")
            if not t:
                continue
            pos = arr(s, "vertex", np.float32, 3).astype(np.float64)
            nrm = arr(s, "normal", np.float32, 3).astype(np.float64)
            uv = arr(s, "uv", np.float32, 2).astype(np.float32)
            idx = arr(s, "index", np.int32, 1).reshape(-1)
            idx = simplify(idx, pos, nrm, uv, KEEP)
            # keep only the vertices the triangles use
            used, idx = np.unique(idx, return_inverse=True)
            pos, nrm, uv = pos[used], nrm[used], uv[used]
            pos = (mtx[:3, :3] @ pos.T).T + mtx[:3, 3]
            nrm = (mtx[:3, :3] @ nrm.T).T
            nrm /= np.maximum(1e-9, np.linalg.norm(nrm, axis=1))[:, None]
            tpath = R["texture"][t[1]]["path"]
            prims.append((pos, nrm, uv, idx, tpath, "forearm" in part))

    # Kept to a plain CGFX: ONE opaque material with one 256 x 256 atlas, rigid meshes, no skinning, no nesting, no
    # mesh-less nodes, no billboards (a skinned banner crashed the HOME Menu, and so did one with a mesh-less
    # "autorotate" parent and a billboard logo). Three top-level mesh nodes, each with its own track: the gun's body,
    # its pump and the logo. The HOME Menu spins every banner one turn per 10 s about the vertical through the origin,
    # so each track carries the counter-turn: its positions are turned here, and tools/banner_cgfx.py adds +360 degrees
    # over the 10 s to each bone's y rotation (glTF rotations reach pycgfx as Euler angles through asin, which cannot
    # hold a whole turn). The gun's own turn is about the vertical only, so the two y angles simply add.
    tiles = {}
    atlas = Image.new("RGB", (256, 256), (0, 0, 0))
    for pr in prims:
        if pr[4] not in tiles and len(tiles) < 3:
            k = len(tiles)
            tiles[pr[4]] = ((k % 2) * 128, (k // 2) * 128)
            atlas.paste(load_tex(game_dir, pr[4], 128), tiles[pr[4]])
    atlas.paste((255, 255, 255), (128, 128, 256, 256))   # the logo's white
    WHITE = (192 / 256, 192 / 256)
    mi = g.material("atlas", atlas)
    g.mats[mi]["doubleSided"] = False

    def tile_uv(uv, tpath):
        tx, ty = tiles.get(tpath, (0, 0))
        uv = np.clip(uv, 0.0, 1.0)   # a few of the wood's UVs run past the edge (it repeats): clamped into its tile
        return np.stack([(tx + 1 + uv[:, 0] * 126) / 256, (ty + 1 + uv[:, 1] * 126) / 256], axis=1)

    def mesh(parts):
        # parts: (positions, normals, uvs, indices); one primitive
        P = np.concatenate([q[0] for q in parts]).astype(np.float32)
        Nn = np.concatenate([q[1] for q in parts]).astype(np.float32)
        Nn /= np.maximum(1e-9, np.linalg.norm(Nn, axis=1))[:, None]
        U = np.concatenate([q[2] for q in parts]).astype(np.float32)
        base, idx = 0, []
        for q in parts:
            idx.append(np.asarray(q[3], np.int64) + base)
            base += len(q[0])
        I = np.concatenate(idx)
        assert base < 65536
        g.meshes.append({"primitives": [{
            "attributes": {"POSITION": g.acc(P, "VEC3", target=34962, minmax=True),
                           "NORMAL": g.acc(Nn, "VEC3", target=34962), "TEXCOORD_0": g.acc(U, "VEC2", target=34962)},
            "indices": g.acc(I.astype(np.uint16), "SCALAR", 5123, target=34963), "material": mi}]})
        return len(I) // 3

    # The HOME Menu draws the banner only between its bars (about lines 40 to 212 of the 240-line screen). The layout
    # below is the one that loaded on the console (logo 23 wide, top cut off by the bar). Reframing it by moving and
    # resizing the parts crashed the HOME Menu, so the only change offered is BANNER_PUSH: the whole scene moved that
    # far back from the camera (smaller on screen, every part's geometry as it was). 14 fits between the bars.
    PUSH = float(os.environ.get("BANNER_PUSH", "0"))
    TAN = math.tan(math.radians(15))   # half the camera's 30 degree vertical FOV

    def px_of(y, z):   # the screen line the camera (eye y 1, z 44.8, looking down -z) puts world y at
        return 120 - (y - 1) / ((44.8 - z) * TAN) * 120

    # ---- the logo: its pixels as greedy rectangles on one plane, at the back
    LOGO_W, LOGO_Z = 23.0, -6.0 - PUSH
    COLS = 230
    rows_ = max(1, round(COLS * logo.height / logo.width))
    cells = np.array(logo.resize((COLS, rows_), Image.BOX))[..., 3] > 100
    cs = LOGO_W / COLS
    org = np.array([-LOGO_W / 2, 5.6 + rows_ * cs / 2, LOGO_Z])
    drawn = np.nonzero(cells.any(axis=1))[0]   # the rows with letters in them (the image has margins)
    logo_px = (px_of(org[1] - drawn[0] * cs, LOGO_Z), px_of(org[1] - (drawn[-1] + 1) * cs, LOGO_Z))
    quads = []
    used = np.zeros_like(cells)
    for y in range(rows_):
        x = 0
        while x < COLS:
            if not cells[y, x] or used[y, x]:
                x += 1
                continue
            x1 = x
            while x1 + 1 < COLS and cells[y, x1 + 1] and not used[y, x1 + 1]:
                x1 += 1
            y1 = y
            while y1 + 1 < rows_ and cells[y1 + 1, x:x1 + 1].all() and not used[y1 + 1, x:x1 + 1].any():
                y1 += 1
            used[y:y1 + 1, x:x1 + 1] = True
            c = lambda cx, cy: org + np.array([cx * cs, -cy * cs, 0.0])
            quads.append(([c(x, y1 + 1), c(x1 + 1, y1 + 1), c(x1 + 1, y), c(x, y)], [[0, 0, 1]] * 4, [WHITE] * 4,
                          [0, 1, 2, 0, 2, 3]))
            x = x1 + 1
    logo_parts = [(np.array(q[0]), np.array(q[1], float), np.array(q[2]), q[3]) for q in quads]

    # ---- the shotgun: laid along x (the barrel is the model's +y), 22 units long, its side to the viewer, below
    allp = np.concatenate([p[0] for p in prims])
    lo, hi = allp.min(axis=0), allp.max(axis=0)
    centre = (lo + hi) / 2
    scale = 22.0 / (hi - lo)[1]
    rz = np.array([[0, 1, 0], [-1, 0, 0], [0, 0, 1]], np.float64)   # +y -> +x
    t = math.radians(TILT)
    rx = np.array([[1, 0, 0], [0, math.cos(t), -math.sin(t)], [0, math.sin(t), math.cos(t)]])
    GUN_Z = 4.0 - PUSH
    GUN_AT = np.array([0.0, -6.8, GUN_Z])
    gun_half = ((rx @ rz @ (allp - centre).T).T * scale)[:, 1]
    gun_half = np.ptp(gun_half) / 2 + 0.45   # its half height, bob included
    print("banner: push %g: logo lines %d-%d, gun lines %d-%d (the bars cover above 40 and below 212)" % (
        PUSH, logo_px[0], logo_px[1], px_of(GUN_AT[1] + gun_half, GUN_Z), px_of(GUN_AT[1] - gun_half, GUN_Z)))
    body, pump = [], []
    for pos, nrm, uv, idx, tpath, fore in prims:
        P = (rx @ rz @ (pos - centre).T).T * scale   # about the gun's centre (its node carries its place)
        Nn = (rx @ rz @ nrm.T).T
        # Godot's index order is clockwise-front; glTF is counter-clockwise
        (pump if fore else body).append((P, Nn, tile_uv(uv, tpath), idx.reshape(-1, 3)[:, ::-1].reshape(-1)))
    gun_tris = mesh(body) + mesh(pump)   # meshes 0, 1
    logo_tris = mesh(logo_parts)         # mesh 2
    for m, name in zip(g.meshes, ("gunbody", "gunpump", "logo")):
        m["name"] = name                 # banner_cgfx.py binds each mesh to its node's bone by these names
    g.nodes = [{"mesh": 0, "name": "gunbody", "translation": GUN_AT.tolist()},
               {"mesh": 1, "name": "gunpump", "translation": GUN_AT.tolist()},
               {"mesh": 2, "name": "logo"}]
    g.roots = [0, 1, 2]

    # ---- the gun's 5 s loop, twice in the 10 s animation: it hovers (a bob, a sway about the vertical, a little roll); at 1.4 s it racks: the
    # pump slides back toward the stock and returns. The pump's keys are the gun's plus the slide along the barrel.
    def qrot(q, v):
        x, y, z, w = q
        u = np.array([x, y, z])
        return v + 2 * np.cross(u, np.cross(u, v) + w * v)

    def slide(tt):   # back 1.5 units in 0.18 s, held 0.12 s, forward in 0.2 s
        tt = tt % 5.0
        if tt < 1.4 or tt > 1.9:
            return 0.0
        if tt < 1.58:
            return -1.5 * math.sin((tt - 1.4) / 0.18 * math.pi / 2)
        if tt < 1.7:
            return -1.5
        return -1.5 * math.cos((tt - 1.7) / 0.2 * math.pi / 2)

    def quat(yaw, roll):
        qy = (0.0, math.sin(yaw / 2), 0.0, math.cos(yaw / 2))
        qz = (0.0, 0.0, math.sin(roll / 2), math.cos(roll / 2))
        x1, y1, z1, w1 = qy
        x2, y2, z2, w2 = qz
        return (w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2, w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2,
                w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2, w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2)

    T = np.round(np.arange(0, 10.0001, 0.05), 4).astype(np.float32)
    rot, tr_gun, tr_pump = [], [], []
    for tt in T:
        ph = 2 * math.pi * tt / 5
        q = quat(math.radians(16) * math.sin(ph + 1.0), 0.0)   # the sway: about the vertical only
        p = GUN_AT + np.array([0, 0.45 * math.sin(ph), 0])
        pp = p + qrot(q, np.array([slide(tt), 0, 0]))
        # the counter-turn of the HOME Menu's spin, about the vertical through the origin (the y angle is added in
        # banner_cgfx.py)
        th = 2 * math.pi * tt / 10
        c, s_ = math.cos(th), math.sin(th)
        spin = lambda v: np.array([c * v[0] + s_ * v[2], v[1], -s_ * v[0] + c * v[2]])
        rot.append(q)
        tr_gun.append(spin(p))
        tr_pump.append(spin(pp))
    ti = g.acc(T, "SCALAR", minmax=True)
    still_t = g.acc(np.zeros((len(T), 3), np.float32), "VEC3")
    still_r = g.acc(np.tile(np.array([0, 0, 0, 1], np.float32), (len(T), 1)), "VEC4")
    ri = g.acc(np.array(rot, np.float32), "VEC4")
    g.anims.append({"samplers": [{"input": ti, "output": g.acc(np.array(tr_gun, np.float32), "VEC3"), "interpolation": "LINEAR"},
                                 {"input": ti, "output": ri, "interpolation": "LINEAR"},
                                 {"input": ti, "output": g.acc(np.array(tr_pump, np.float32), "VEC3"), "interpolation": "LINEAR"},
                                 {"input": ti, "output": still_t, "interpolation": "LINEAR"},
                                 {"input": ti, "output": still_r, "interpolation": "LINEAR"}],
                    "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}},
                                 {"sampler": 1, "target": {"node": 0, "path": "rotation"}},
                                 {"sampler": 2, "target": {"node": 1, "path": "translation"}},
                                 {"sampler": 1, "target": {"node": 1, "path": "rotation"}},
                                 {"sampler": 3, "target": {"node": 2, "path": "translation"}},
                                 {"sampler": 4, "target": {"node": 2, "path": "rotation"}}]})
    g.write(os.path.join(out, "banner.gltf"))

    # the banner sound: 3 s of the title music (menu.tscn speaker_music), faded, cut with ffmpeg; silence without it
    import glob
    import shutil
    import subprocess
    import wave
    wav = os.path.join(out, "banner.wav")
    music = os.path.join(game_dir, "audio", "music", "music main_gate modded.ogg")
    ffmpeg = os.environ.get("FFMPEG") or shutil.which("ffmpeg")
    if not ffmpeg:   # devkitPro's shell may lack the Windows PATH: where WinGet installs it
        # (its login shell drops LOCALAPPDATA/USERPROFILE, so also build the profile path from the user name)
        user = os.environ.get("USERNAME") or os.path.basename(os.environ.get("HOME", "").rstrip("/"))
        bases = [os.environ.get("LOCALAPPDATA"), os.path.expanduser("~/AppData/Local"),
                 os.path.join("C:/Users", user, "AppData", "Local") if user else None]
        found = []
        for base in filter(None, bases):
            found = sorted(glob.glob(os.path.join(base, "Microsoft", "WinGet", "Packages", "*FFmpeg*", "*", "bin",
                                                  "ffmpeg.exe")))
            if found:
                break
        ffmpeg = found[-1] if found else None
    cut = False
    if ffmpeg and os.path.isfile(music):
        r = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-ss", "0", "-t", "3", "-i", music,
                            "-af", "afade=t=in:d=0.2,afade=t=out:st=2.3:d=0.7", "-ac", "2", "-ar", "32000",
                            "-sample_fmt", "s16", wav])
        cut = r.returncode == 0 and os.path.isfile(wav)
        if cut:   # the track opens quietly: scale the clip to just under full scale so the 3DS speaker carries it
            import array
            with wave.open(wav, "rb") as w:
                params, pcm = w.getparams(), array.array("h", w.readframes(w.getnframes()))
            peak = max(1, max(abs(v) for v in pcm))
            gain = min(12.0, 29000.0 / peak)
            pcm = array.array("h", (max(-32768, min(32767, int(v * gain))) for v in pcm))
            with wave.open(wav, "wb") as w:
                w.setparams(params)
                w.writeframes(pcm.tobytes())
    if not cut:
        print("banner: WARNING no banner music (%s), using silence" %
              ("ffmpeg not found; set FFMPEG" if not ffmpeg else "music missing or ffmpeg failed"))
        with wave.open(wav, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(22050)
            w.writeframes(b"\0\0" * 11025)
    print("banner: icon; flat logo %d tris, shotgun %d tris, one 256 atlas" % (logo_tris, gun_tris))


if __name__ == "__main__":
    main()
