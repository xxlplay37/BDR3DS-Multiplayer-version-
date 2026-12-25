"""The multiplayer match's intro: the street outside the club at night, with its light worked out here.

The street is still and so is its light (the moon, the lamp on the wall, the club's lights behind the windows), but a
console could never draw the moon's shadows over a building. So every corner gets the colour its light gives it
(Godot 4's light, tone curve and colour adjustment), large faces are split where the light changes across them, and
the renderer multiplies the texture with that colour (MF_BAKED). A corner's colour lies in its normal's place."""
import hashlib, os, pickle

import numpy as np

with open(__file__, "rb") as _f:
    SELF = _f.read()   # part of the kept result's name
from PIL import Image

STREET = "exterior environment main"
CLUB = "interior upper main parent new1"
# triangles a part may keep, and how far its outline may move (a share of its size)
CAPS = (("building base", 99999, 0), ("pickup truck", 3600, .008), ("/van", 1900, .01), ("exterior ground", 99999, 0),
        ("club interior", 5200, .006), ("window frame", 1700, .008), ("food can", 90, .06), ("exterior light", 500, .02), ("grating", 488, 0),
        ("backdrop", 382, 0), ("", 260, .02))
DANCERS = (1, 2, 3, 4, 7, 8, 9, 10, 12, 19)   # the ones a window shows (tools/godot/shot_mp.gd --ids along the camera's way)


def linear(c):
    c = np.asarray(c, float)
    return np.where(c <= .04045, c / 12.92, ((c + .055) / 1.055) ** 2.4)


def srgb(c):
    c = np.maximum(c, 0)
    return np.where(c < .0031308, 12.92 * c, 1.055 * c ** (1 / 2.4) - .055)


def aces(c):
    """Godot 4.5's tonemap_aces with white 1."""
    a = np.array([[.59719, .35458, .04823], [.07600, .90834, .01566], [.02840, .13383, .83777]])
    b = np.array([[1.60475, -.53108, -.07367], [-.10208, 1.10813, -.00605], [-.00327, -.07276, 1.07602]])
    f = lambda v: (v * (v + .0245786) - .000090537) / (v * (.983729 * v + .4329510) + .238081)
    return (f(c * 1.8 @ a.T) @ b.T) / f(1.8)


def screen(rad, sat):
    """Radiance -> what the frame shows before brightness and contrast, with the room's saturation."""
    s = np.clip(srgb(aces(rad)), 0, 1)
    g = s.mean(-1, keepdims=True)
    return np.clip(g + sat * (s - g), 0, 1)


def combiner(s):
    return 1 - (1 - np.minimum(s, .999)) ** .25   # what the renderer's curve, 1 - (1 - x)^4, turns back into s


class Shade:
    """Triangles as one light sees them: is a point behind any of them? Exact, by cells of the light's own plane."""
    CELLS = 400

    def __init__(self, tri, forward, at=None):
        f = forward / np.linalg.norm(forward)
        r = np.cross(f, [0, 1, 0] if abs(f[1]) < .9 else [1, 0, 0]); r /= np.linalg.norm(r)
        self.B, self.at = np.stack([r, np.cross(r, f), f]), at
        p, z = self.flat(tri.reshape(-1, 3))
        p, z = p.reshape(-1, 3, 2), z.reshape(-1, 3)
        if at is not None:
            ok = (z > .02).all(1); p, z = p[ok], z[ok]
        e1, e2 = p[:, 1] - p[:, 0], p[:, 2] - p[:, 0]
        det = e1[:, 0] * e2[:, 1] - e1[:, 1] * e2[:, 0]
        ok = np.abs(det) > 1e-12
        self.p, self.w, self.e1, self.e2, self.det = p[ok], (1 / z if at is not None else z)[ok], e1[ok], e2[ok], det[ok]
        self.lo, self.hi = self.p.reshape(-1, 2).min(0), self.p.reshape(-1, 2).max(0)
        # cells as fine as the triangles there are small
        q = np.linspace(0, 1, self.CELLS + 1)[1:-1]
        self.edge = [np.unique(np.concatenate([np.quantile(self.p[:, :, k], q), np.linspace(self.lo[k], self.hi[k], 60)])) for k in (0, 1)]
        self.wide = len(self.edge[1]) + 1
        c0, c1 = self.cell(self.p.min(1)), self.cell(self.p.max(1))
        wide = c1 - c0 + 1
        n = wide[:, 0] * wide[:, 1]
        t = np.repeat(np.arange(len(n)), n)
        k = np.arange(len(t)) - np.repeat(np.cumsum(n) - n, n)
        cell = (c0[t, 0] + k // wide[t, 1]) * self.wide + c0[t, 1] + k % wide[t, 1]
        order = np.argsort(cell, kind="stable")
        self.tris = t[order].astype(np.int32)   # by cell: those of cell c from first[c] on, count[c] of them
        self.count = np.bincount(cell, minlength=(len(self.edge[0]) + 1) * self.wide)
        self.first = np.cumsum(self.count) - self.count

    def flat(self, v):
        q = (v if self.at is None else v - self.at) @ self.B.T
        z = q[:, 2]
        return (q[:, :2] if self.at is None else q[:, :2] / np.where(z > .02, z, np.inf)[:, None]), z

    def cell(self, p):
        return np.stack([np.searchsorted(self.edge[k], p[:, k], "right") for k in (0, 1)], 1)

    def blocked(self, pts, bias=.12):
        p, z = self.flat(pts)
        out = np.zeros(len(pts), bool)
        inside = ((p >= self.lo) & (p <= self.hi)).all(1) & (z > .02 if self.at is not None else True)
        c = self.cell(p); key = c[:, 0] * self.wide + c[:, 1]
        todo = np.nonzero(inside & (self.count[key] > 0))[0]
        load = np.cumsum(self.count[key[todo]])
        for g in np.split(todo, np.searchsorted(load, np.arange(3e6, load[-1], 3e6))) if len(todo) else []:
            n = self.count[key[g]]
            i = np.repeat(g, n)
            t = self.tris[np.repeat(self.first[key[g]], n) + np.arange(len(i)) - np.repeat(np.cumsum(n) - n, n)]
            d = p[i] - self.p[t, 0]
            u = (d[:, 0] * self.e2[t, 1] - d[:, 1] * self.e2[t, 0]) / self.det[t]
            v = (self.e1[t, 0] * d[:, 1] - self.e1[t, 1] * d[:, 0]) / self.det[t]
            hit = (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6)
            i, t, u, v = i[hit], t[hit], u[hit], v[hit]
            w = self.w[t, 0] + u * (self.w[t, 1] - self.w[t, 0]) + v * (self.w[t, 2] - self.w[t, 0])
            out[i[(w > 1 / np.maximum(z[i] - bias, 1e-3)) if self.at is not None else (w < z[i] - bias)]] = True
        return out


class Light:
    def __init__(self, l, m, tri):
        self.pos, self.dir = m[:3, 3], -m[:3, 2] / np.linalg.norm(m[:3, 2])
        self.colour = linear(l["color"][:3]) * l["energy"]
        self.kind = "sun" if l.get("directional") else "spot" if l.get("angle") else "omni"
        self.range, self.fall, self.angle, self.edge = l.get("range"), l.get("atten"), l.get("angle"), l.get("angle_atten")
        self.opacity = .86 if self.kind == "sun" else 1.   # the moon's shadow_opacity
        if self.kind == "omni":
            self.shade = [Shade(tri, np.array(d, float), self.pos) for d in ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1))]
        else:
            self.shade = Shade(tri, self.dir, None if self.kind == "sun" else self.pos)
        if self.kind == "sun":   # soft edges (shadow_blur): the light's own size, as five rays
            r = self.shade.B[0] * .012; u = self.shade.B[1] * .012
            self.shade = [Shade(tri, self.dir + o) for o in (0 * r, r + u, r - u, -r + u, -r - u)]

    def at(self, p, n):
        if self.kind == "sun":
            f = np.maximum(-(n @ self.dir), 0)
            lit = np.nonzero(f > 0)[0]
            dark = np.mean([s.blocked(p[lit]) for s in self.shade], 0) if len(lit) else np.zeros(0)
            f[lit] *= 1 - self.opacity * dark
            return f[:, None] * self.colour
        v = self.pos - p
        d = np.linalg.norm(v, axis=1); v = v / d[:, None]
        f = np.maximum((v * n).sum(1), 0) * np.maximum(1 - (d / self.range) ** 4, 0) ** 2 * np.maximum(d, 1e-4) ** -self.fall
        if self.kind == "spot":
            c = np.cos(np.radians(self.angle))
            rim = np.maximum((1 - np.maximum(-(v @ self.dir), c)) / (1 - c), 1e-4)
            f *= 1 - rim ** self.edge
        lit = np.nonzero(f > 0)[0]
        if self.kind == "spot":
            f[lit] *= ~self.shade.blocked(p[lit])
        else:
            side = np.abs(v[lit]).argmax(1)
            which = side * 2 + (v[lit][np.arange(len(lit)), side] > 0)   # the face of the cube the point is seen through
            for k in range(6):
                q = lit[which == k]
                if len(q):
                    f[q] *= ~self.shade[k].blocked(p[q])
        return f[:, None] * self.colour


def split(P, N, U, parts):
    """Each triangle cut at the middles of its marked sides (parts: triangles x 3, the side after each corner)."""
    k = parts @ [1, 2, 4]
    out = [[], [], []]
    def put(t, *corners):   # a corner is (i, j): the middle of corners i and j
        for a, o in zip((P, N, U), out):
            o.append(np.stack([(a[t, i] + a[t, j]) / 2 for i, j in corners], 1))
    t = np.nonzero(k == 0)[0]; put(t, (0, 0), (1, 1), (2, 2))
    for s in range(3):
        a, b, c = s, (s + 1) % 3, (s + 2) % 3
        t = np.nonzero(k == 1 << a)[0]
        put(t, (a, a), (a, b), (c, c)); put(t, (a, b), (b, b), (c, c))
        t = np.nonzero(k == 7 - (1 << c))[0]   # the sides a-b and b-c
        put(t, (a, b), (b, b), (b, c)); put(t, (a, a), (a, b), (b, c)); put(t, (a, a), (b, c), (c, c))
    t = np.nonzero(k == 7)[0]
    put(t, (0, 0), (0, 1), (2, 0)); put(t, (0, 1), (1, 1), (1, 2)); put(t, (2, 0), (1, 2), (2, 2)); put(t, (0, 1), (1, 2), (2, 0))
    return [np.concatenate(o) for o in out]


class Street:
    def __init__(self, pk, T, tex_file):
        self.pk, self.T, self.tex_file = pk, T, tex_file
        self.sat, self.tex = pk.tex_sat, {}

    def triangles(self, n, reduce=True):
        """(material, corners' positions, normals, uvs, all triangles x 3) for each surface, in the world."""
        T, x = self.T, self.T.rel(n, ".")
        nm = np.linalg.inv(x[:3, :3]).T
        over = n.get("surface_override") or []
        for k, s in enumerate(T.D["resources"]["mesh"][n["mesh"][1]]["surfaces"]):
            if s.get("primitive", 3) != 3 or s["count"] == 0:
                continue
            pos, nrm, uv, idx = T.surface(s)
            most, error = next((c, e) for key, c, e in CAPS if key in n["path"])
            if reduce and len(idx) // 3 > most:
                idx, pos, nrm, uv = self.pk.cut(idx.astype(np.uint32), pos.astype(np.float32), nrm.astype(np.float32), uv.astype(np.float32),
                                                most, error, n["path"])
            i = np.asarray(idx).reshape(-1, 3).astype(int)
            if np.linalg.det(x[:3, :3]) < 0:
                i = i[:, ::-1]
            p, q = pos[i] @ x[:3, :3].T + x[:3, 3], nrm[i] @ nm.T
            q /= np.maximum(np.linalg.norm(q, axis=2, keepdims=True), 1e-9)
            yield n.get("material_override") or (over[k] if k < len(over) and over[k] else None) or s.get("material"), p, q, uv[i].astype(float)

    def mean(self, h):
        """The texture's mean colour (linear), and what the renderer's squared texture averages to."""
        if h is None:
            return np.ones(3), np.ones(3)
        if h[1] not in self.tex:
            a = np.asarray(Image.open(self.tex_file(self.T.D["resources"]["texture"][h[1]])).convert("RGBA").resize((128, 128), Image.BOX)).astype(float) / 255
            c = a[..., :3][a[..., 3] > .3] if (a[..., 3] > .3).any() else a[..., :3].reshape(-1, 3)
            g = c.mean(-1, keepdims=True); d = g + self.sat * (c - g)
            self.tex[h[1]] = linear(c).mean(0), (d ** 2).mean(0)
        return self.tex[h[1]]

    def bake(self, mt, L):
        """What the corners must carry, before its scale, for light L on this material."""
        m = self.T.D["resources"]["material"][mt[1]] if mt else {}
        tint = linear((m.get("albedo_color") or [1, 1, 1])[:3])
        lin, sq = self.mean(m.get("albedo_texture"))
        rad = L * tint * lin
        if m.get("shading_mode") == 0:
            rad = np.broadcast_to(tint * lin, L.shape)
        if m.get("emission_enabled"):
            rad = rad + linear(m["emission"][:3]) * (m.get("emission_energy_multiplier") or 0)
        return combiner(screen(rad, self.sat)) / np.maximum(sq, 1e-4)

    def build(self, views):
        """build_ below, kept beside the other conversions: it takes a minute."""
        h = hashlib.sha1()
        h.update(SELF)
        for f in (os.path.join(self.pk.dump, "mp_main.bin"), os.path.join(self.pk.dump, "mp_main.json")):
            with open(f, "rb") as g:
                h.update(g.read())
        h.update(repr((self.sat, [np.round(v, 3).tolist() for v in views])).encode())
        kept = os.path.join(self.pk.dump, "convcache", "street_" + h.hexdigest() + ".pickle")
        R = self.T.D["resources"]["material"]
        if os.path.exists(kept):
            with open(kept, "rb") as f:
                out, added, self.lights = pickle.load(f)
            for cell in out.values():   # the material numbers follow what is there now
                for s in cell:
                    s[0][1] += len(R)
            R += added
            return out
        n = len(R)
        out = self.build_(views)
        self.lights = {k: vars(l) for k, (_, l) in self.lights.items()}
        for l in self.lights.values():
            l.pop("shade")
        flat = {c: [([s[0][0], s[0][1] - n],) + s[1:] for s in v] for c, v in out.items()}
        with open(kept + ".tmp", "wb") as f:
            pickle.dump((flat, R[n:], self.lights), f)
        os.replace(kept + ".tmp", kept)
        return out

    def build_(self, views):
        eyes = [e for e, f in views]
        T, R = self.T, self.T.D["resources"]
        mesh = [n for n in T.N if n.get("mesh") and not n.get("cut") and not n.get("skin") and n["path"].startswith((STREET, CLUB))
                and "/airplane" not in n["path"] and self.shown(n)]
        surf = [(n, k) + s for n in mesh for k, s in enumerate(self.triangles(n))]
        solid = [s for s in surf if not (R["material"][s[2][1]].get("transparency") if s[2] else 0)]
        tri = np.concatenate([s[3] for s in solid])
        all_ = np.concatenate([s[3] for s in surf])
        lights = {}
        for key in ("exterior moon", "exterior wall", "club upper light hit1", "club upper light hit2"):
            n = next(n for n in T.N if n["path"].endswith("light_" + ("interior " if "club" in key else "") + key))
            m = T.rel(n, ".")
            n = dict(n)
            if "club" in key:
                n["light"] = dict(n["light"], energy=300.)   # at the top of a beat; the flow dims it from there
            lights[key] = (n["light"]["cull_mask"], Light(n["light"], m, tri))
        self.lights = lights
        groups, total = {}, [0, 0, 0]
        # what the camera ever has before it, and from which side (most of the street is drawn on both)
        front, back = np.zeros(len(all_), int), np.zeros(len(all_), int)
        mid = all_.mean(1); face = -np.cross(all_[:, 1] - all_[:, 0], all_[:, 2] - all_[:, 0])
        big = np.linalg.norm(all_ - np.roll(all_, -1, 1), axis=2).max(1)
        for e, f in views:
            v = all_ - e
            cone = (v @ f > np.linalg.norm(v, axis=2) * .62).any(1) | (big > .4 * np.linalg.norm(mid - e, axis=1))
            shade, ahead = Shade(tri, f, e), np.nonzero(cone & ((mid - e) @ f > -big) & (front + back == 0))[0]
            far = np.linalg.norm(mid[ahead] - e, axis=1)
            seen = (big[ahead] > .3 * far) | (far < 12)
            for w in ((1, 1, 1), (8, 1, 1), (1, 8, 1), (1, 1, 8), (5, 5, 1), (1, 5, 5), (5, 1, 5)):
                q = np.tensordot(all_[ahead], np.array(w) / sum(w), (1, 0))
                seen |= ~shade.blocked(q + (e - q) * .004, .05)
            side = ((e - mid) * face).sum(1)[ahead] > 0
            front[ahead[seen & side]] += 1; back[ahead[seen & ~side]] += 1
        start = 0
        for n, k, mt, P, N, U in surf:
            fr, bk = front[start:start + len(P)], back[start:start + len(P)]
            start += len(P)
            m = R["material"][mt[1]] if mt else {}
            total[0] += len(P)
            mine = [l for mask, l in lights.values() if mask & n.get("layers", 1)]
            club = n["path"].startswith(CLUB)
            light = lambda p, q: sum((l.at(p, q) for l in mine), np.zeros((len(p), 3)))
            keep = (fr + bk > 0) if m.get("cull_mode", 0) == 2 else fr > 0
            turned = np.where((bk > fr) & (m.get("cull_mode", 0) == 2), -1., 1.)   # Godot lights the side it shows
            N = N * turned[:, None, None]
            P, N, U = P[keep], N[keep], np.concatenate([U, np.broadcast_to(turned[:, None, None], (len(U), 3, 1))], 2)[keep]
            if not len(P):
                continue
            total[1] += len(P)
            def facing(P, U):
                f = -np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]) * U[:, 0, 2:]
                return f / np.maximum(np.linalg.norm(f, axis=1, keepdims=True), 1e-12)
            def corners(P, N, U):
                c, f = P.mean(1, keepdims=True), facing(P, U)
                q = P + (c - P) * .04 + f[:, None] * .04
                return light(q.reshape(-1, 3), N.reshape(-1, 3)).reshape(-1, 3, 3)
            for _ in range(5):
                if m.get("transparency") or m.get("shading_mode") == 0 or len(P) > 16000:
                    break
                V = self.show(mt, corners(P, N, U))
                A, B = P, np.roll(P, -1, 1)
                size = np.linalg.norm(A - B, axis=2)
                far = np.min([np.linalg.norm((A + B) / 2 - e, axis=2) for e in eyes], 0)
                wide = size / np.maximum(far, 1)
                mark = np.zeros(wide.shape, bool)
                f = facing(P, U)
                c = P.mean(1, keepdims=True)
                for w in (.5, .22, .78):
                    q = A + (B - A) * w; q = q + (c - q) * .04 + f[:, None] * .04
                    v = self.show(mt, light(q.reshape(-1, 3), (N + (np.roll(N, -1, 1) - N) * w).reshape(-1, 3)).reshape(-1, 3, 3))
                    mark |= np.abs(v - (V + (np.roll(V, -1, 1) - V) * w)).max(2) > .035
                mark &= (wide > .045) & (size > .5)
                # a side is cut in both of its triangles or in neither, or the two would come apart
                key = lambda a: np.round(a * 500).astype(np.int64) @ np.array([1, 1000003, 1000003 ** 2 % (1 << 62)], np.int64)
                a, b = key(A), key(B)
                side = np.minimum(a, b) * 31 + np.maximum(a, b)
                mark = np.isin(side, side[mark])
                if not mark.any():
                    break
                P, N, U = split(P, N, U, mark)
            total[2] += len(P)
            L = corners(P, N, U)
            V = self.bake(mt, L)
            lamp = lights["exterior wall"][1]
            c, f = P.mean(1, keepdims=True), facing(P, U)
            share = lamp.at((P + (c - P) * .04 + f[:, None] * .04).reshape(-1, 3), N.reshape(-1, 3)).sum(1) / np.maximum(L.reshape(-1, 3).sum(1), 1e-9) \
                if m.get("shading_mode") != 0 and not m.get("emission_enabled") and lights["exterior wall"][0] & n.get("layers", 1) else np.zeros(len(P) * 3)
            V = np.concatenate([V.reshape(-1, 3), np.clip(share, 0, 1)[:, None]], 1)
            # the corners a smooth surface shares get one colour
            ident = np.round(np.concatenate([P * 200, N * 20], 2)).reshape(-1, 6).astype(np.int64)
            _, inv = np.unique(ident, axis=0, return_inverse=True); inv = inv.reshape(-1)
            flat, cnt = V, np.bincount(inv)
            V = np.stack([np.bincount(inv, flat[:, c]) / cnt for c in range(4)], 1)[inv]
            c = P.reshape(-1, 3).mean(0)
            cell = "club" if club else "near" if "ground" in n["path"] or "grating" in n["path"] else "street"
            groups.setdefault((cell, tuple(mt) if mt else None), []).append((P.reshape(-1, 3), V, U[..., :2].reshape(-1, 2)))
        out = {}
        for (cell, mt), parts in groups.items():
            P, V, U = (np.concatenate([p[i] for p in parts]) for i in range(3))
            top = np.percentile(V[:, :3], 99.8)
            k = 1. if top <= 1 else 4. if top <= 4 else 16.
            V[:, 3] *= k   # it keeps its own scale
            q = np.concatenate([np.round(P * 2000), np.round(np.clip(V / k, 0, 1) * 254), np.round(U * 4096)], 1).astype(np.int64)
            _, first, inv = np.unique(q, axis=0, return_index=True, return_inverse=True); inv = inv.reshape(-1)
            i = inv.reshape(-1, 3); i = i[(i[:, 0] != i[:, 1]) & (i[:, 1] != i[:, 2]) & (i[:, 0] != i[:, 2])]
            m = dict(R["material"][mt[1]] if mt else {"class": "StandardMaterial3D", "cull_mode": 0})
            m.update(shading_mode=0, baked=k, emission_enabled=False, albedo_color=[1, 1, 1, 1], roughness=1.0, name=(m.get("name") or "") + " baked")
            R["material"].append(m)
            v = np.clip(V[first] / k, 0, 1)
            out.setdefault(cell, []).append((["material", len(R["material"]) - 1], P[first], v[:, :3] * 2 - 1, U[first], i.reshape(-1), v[:, 3]))
        print("street: %d triangles, %d ever before the camera, %d with the light's edges" % tuple(total))
        return out

    def show(self, mt, L):
        m = self.T.D["resources"]["material"][mt[1]] if mt else {}
        return screen(L.reshape(-1, 3) * linear((m.get("albedo_color") or [1, 1, 1])[:3]) * self.mean(m.get("albedo_texture"))[0], self.sat).reshape(L.shape)

    def shown(self, n):
        p = n["path"]
        while p:
            if not self.T.by[p].get("visible", True):
                return False
            p = p.rpartition("/")[0]
        return True

    def stars(self, picture, eye, look, energy=.26):
        """The sky's stars as small squares far off: only the part of the panorama this camera ever shows."""
        a = linear(np.asarray(Image.open(picture).convert("RGB")).astype(float) / 255)
        h, w = a.shape[:2]
        lum = a.max(2)
        P, V = [], []
        done = np.zeros((h, w), bool)
        for y, x in zip(*np.nonzero(lum > .01)):
            if done[y, x]:
                continue
            stack, px = [(y, x)], []
            done[y, x] = True
            while stack:
                cy, cx = stack.pop(); px.append((cy, cx))
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        ny, nx = cy + dy, (cx + dx) % w
                        if 0 <= ny < h and not done[ny, nx] and lum[ny, nx] > .01:
                            done[ny, nx] = True; stack.append((ny, nx))
            px = np.array(px); c = a[px[:, 0], px[:, 1]]
            u, v = (px[:, 1].mean() + .5) / w, (px[:, 0].mean() + .5) / h
            th, ph = u * 2 * np.pi, v * np.pi
            d = np.array([np.sin(th) * np.sin(ph), np.cos(ph), -np.cos(th) * np.sin(ph)])
            if not any(d @ f > c0 for f, c0 in look):
                continue
            # its light over a square no smaller than the 240-line picture can show
            size = max(.0034, np.sqrt(np.sin(ph) * len(px) * (2 * np.pi / w) * (np.pi / h)))
            col = c.sum(0) * np.sin(ph) * (2 * np.pi / w) * (np.pi / h) / size ** 2 * energy
            r = np.cross(d, [0, 1, 0]); r /= np.linalg.norm(r); up = np.cross(r, d)
            s = combiner(screen(col[None], self.sat))[0]
            for i, j in ((-.5, .5), (.5, .5), (-.5, -.5), (.5, -.5)):
                P.append(eye + (d + (r * i + up * j) * size) * 1500); V.append(s)
        n = len(P) // 4
        i = (np.arange(n)[:, None] * 4 + np.array([0, 1, 2, 1, 3, 2])).reshape(-1)
        R = self.T.D["resources"]
        R["material"].append({"class": "StandardMaterial3D", "name": "stars", "shading_mode": 0, "baked": 1., "cull_mode": 2, "albedo_color": [1, 1, 1, 1], "roughness": 1.0})
        print("sky: %d stars" % n)
        return ["material", len(R["material"]) - 1], np.array(P), np.clip(np.array(V), 0, 1) * 2 - 1, np.zeros((len(P), 2)), i, np.zeros(len(P))
