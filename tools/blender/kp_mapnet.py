"""kp_mapnet: network-level builders on top of kp_maptools (runs, bends) and kp_overlay: hose, lamp placeholders, a whole-network SPEC and renders.

    blender -b --factory-startup --python tools/blender/kp_mapnet.py -- --spec pv_h_network_spec.json --ref pv_h_ref.glb --save out.blend [--renders DIR]

    import kp_overlay as kp, kp_maptools as mt, kp_mapnet as mn
    kp.register(); mt.register()
    kp.open_reference(".../pv_h_ref.glb")
    rep = mn.build_network(scene, mn.load_spec("pv_h_network_spec.json"))     # runs, bends, hose, lamps, tests: one call

NETWORK SPEC (json; a data change builds the next pass, e.g. R1 / R4):
    {"name", "map", "profile": "brooklyn_cove",
     "runs":  [{"name": "R2", "axis": "x", "point": [x, y, z in the air of the run], "a0": 896, "a1": 1176, "ends": ["open", "headwall"], "profile": optional}],
     "bends": [{"name": "N1", "runs": ["R2", "R3"], "ends": ["open", "open"]}],       # the x run and the y run that meet; ends = (x arm, y arm)
     "hose":  {"name", "diameter": 4, "clip_pitch": 46.1, "sag": 3, "route": [[x, y, z] | {"p": [...], "fillet": r, "saddle": true} | {"arc3": {...}}],
               "clips": [[x, y, z], ...] (optional explicit clip anchors), "reach": [[x0, y0, x1, y1]...], "clear": [{"name", "min", "max"}...]},
     "lamps": [{"name", "xy": [x, y], "bulb_z", "crown_z", "kelvin": 2700, "hook_z" (optional: a hook / step iron above the bulb)}],
     "rebake": {"floors": true, "radius": 0, "floor_margin": 0},     # optional: exact copies of the 1999 FLOOR faces under the elements (and, with radius > 0 units, of every other
                                                                    # visible solid face within that distance) become pieces with NEW lightmaps from the same lights (no colour seam)
     "leak": {"origins": [...] optional (default: points along every run and either side of every joint), "sky_boxes": [[x0, y0, x1, y1]]}}
Everything is validated before anything is built (fail early). Every element is built against the boxes of all the others (kept copies of 1999 faces are trimmed
against them), so the order in the spec does not matter. Limits: see kp_maptools (straight axis-aligned runs, right-angle square bends, no shaft over a bend).
"""
import json
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import bpy  # noqa: E402
import bmesh  # noqa: E402
import mathutils  # noqa: E402

import kp_overlay as kp  # noqa: E402
import kp_maptools as mt  # noqa: E402

KPError = kp.KPError
COLL_NET = "KP Network"                   # source curves of the hose (not exported)
COLL_MOOD = "KP Mood lights"              # lights of the mood render (not exported)
KELVIN_SCRIPT = os.environ.get("KP_KELVIN_SCRIPT", "kelvin_to_linear_rgb.py")	# a colour-temperature helper outside the repo
HOSE_REACH_LIMIT = 8.0                    # dressing within reach stands out at most this far from a wall
CORNER_LIMIT = 12.0                       # saddled corner arcs (open question Q5 of the design: the R 16 corner stands off up to 11.7 u)
GAP_MIN = 0.3                             # a hose closer than this to a surface (edge to surface) is penetrating it
CLEAR_MIN = 8.0                           # hose edge to the ladder lane / clip volumes


# ======================================================================================================================= geometry (pure numpy)
def closest_on_triangles(tri, p):
    """closest point of each triangle (n, 3, 3) to the point p (3,): (n, 3). Ericson, Real-Time Collision Detection 5.1.5, vectorised"""
    a, b, c = tri[:, 0], tri[:, 1], tri[:, 2]
    ab, ac = b - a, c - a
    ap, bp, cp = p - a, p - b, p - c
    d1, d2 = (ab * ap).sum(1), (ac * ap).sum(1)
    d3, d4 = (ab * bp).sum(1), (ac * bp).sum(1)
    d5, d6 = (ab * cp).sum(1), (ac * cp).sum(1)
    vc, vb, va = d1 * d4 - d3 * d2, d5 * d2 - d1 * d6, d3 * d6 - d5 * d4
    res = np.zeros((len(tri), 3))
    done = np.zeros(len(tri), bool)

    def put(mask, val):
        m = mask & ~done
        res[m] = val[m]
        done[:] |= mask

    with np.errstate(all="ignore"):
        put((d1 <= 0) & (d2 <= 0), a)
        put((d3 >= 0) & (d4 <= d3), b)
        put((vc <= 0) & (d1 >= 0) & (d3 <= 0), a + (d1 / (d1 - d3))[:, None] * ab)
        put((d6 >= 0) & (d5 <= d6), c)
        put((vb <= 0) & (d2 >= 0) & (d6 <= 0), a + (d2 / (d2 - d6))[:, None] * ac)
        put((va <= 0) & ((d4 - d3) >= 0) & ((d5 - d6) >= 0), b + (((d4 - d3) / ((d4 - d3) + (d5 - d6)))[:, None]) * (c - b))
        den = 1.0 / (va + vb + vc)
        put(np.ones(len(tri), bool), a + (vb * den)[:, None] * ab + (vc * den)[:, None] * ac)
    return res


class SurfaceProbe:
    """nearest-surface queries against a triangle soup (the wall surfaces a piece of dressing is measured against)"""

    def __init__(self, tri):
        self.tri = tri
        self.mn, self.mx = tri.min(axis=1), tri.max(axis=1)

    def nearest(self, p, radius=40.0):
        """-> (distance, nearest point) or (inf, None) when nothing lies within `radius`"""
        p = np.asarray(p, float)
        near = np.all((self.mx >= p - radius) & (self.mn <= p + radius), axis=1)
        if not near.any():
            return math.inf, None
        t3 = self.tri[near]
        q = closest_on_triangles(t3, p)
        d = np.linalg.norm(q - p, axis=1)
        k = int(d.argmin())
        return float(d[k]), q[k]


def _unit(v):
    v = np.asarray(v, float)
    n = np.linalg.norm(v)
    if n < 1e-12:
        raise KPError("zero-length direction in the hose route (two route points coincide?)")
    return v / n


class _Soup:
    """a growing triangle / quad soup in world coordinates (many small closed solids in one mesh)"""

    def __init__(self):
        self.v, self.f = [], []

    def add(self, verts, faces):
        base = len(self.v)
        self.v += [tuple(map(float, x)) for x in verts]
        self.f += [tuple(base + i for i in f) for f in faces]

    def box(self, c, t, n, b, size):
        h = [s / 2 for s in size]
        vs = [np.asarray(c, float) + t * sx * h[0] + n * sy * h[1] + b * sz * h[2] for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 1)]
        self.add(vs, [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)])

    def cyl(self, c, axis, radius, length, n=8):
        axis = _unit(axis)
        u = _unit(np.cross(axis, [0.0, 0.0, 1.0]) if abs(axis[2]) < 0.9 else np.cross(axis, [1.0, 0.0, 0.0]))
        w = np.cross(axis, u)
        vs = []
        for end in (-0.5, 0.5):
            for k in range(n):
                a = 2 * math.pi * k / n
                vs.append(np.asarray(c, float) + axis * length * end + radius * (math.cos(a) * u + math.sin(a) * w))
        fs = [(k, (k + 1) % n, n + (k + 1) % n, n + k) for k in range(n)] + [tuple(reversed(range(n))), tuple(range(n, 2 * n))]
        self.add(vs, fs)

    def sweep_rect(self, path, radial, axial, r_range, a_range):
        """a rectangular section swept along `path` (m, 3): `radial` / `axial` (m, 3) unit vectors per point, section [r0, r1] along radial x [a0, a1] along axial"""
        m = len(path)
        vs = []
        for k in range(m):
            for r, a in ((r_range[0], a_range[0]), (r_range[1], a_range[0]), (r_range[1], a_range[1]), (r_range[0], a_range[1])):
                vs.append(path[k] + radial[k] * r + axial[k] * a)
        fs = []
        for k in range(m - 1):
            for j in range(4):
                fs.append((4 * k + j, 4 * k + (j + 1) % 4, 4 * (k + 1) + (j + 1) % 4, 4 * (k + 1) + j))
        fs += [(0, 1, 2, 3), (4 * (m - 1) + 3, 4 * (m - 1) + 2, 4 * (m - 1) + 1, 4 * (m - 1))]
        self.add(vs, fs)

    def mesh(self, name):
        me = bpy.data.meshes.new(name)
        me.from_pydata(self.v, [], self.f)
        me.update()
        bm = bmesh.new()
        bm.from_mesh(me)
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        bm.to_mesh(me)
        bm.free()
        return me


# ======================================================================================================================= hose route
def _expand_route(route):
    """route items -> list of dicts {p, fillet, saddle, ...}; {"arc3": {c, u, v, r, a0, a1, n}} becomes n + 1 plain points on that circular arc"""
    items = []
    for it in route:
        if isinstance(it, (list, tuple)):
            it = {"p": list(it)}
        elif "arc3" in it:
            a = it["arc3"]
            c, u, v = (np.asarray(a[k], float) for k in ("c", "u", "v"))
            n = int(a.get("n", 8))
            for k in range(n + 1):
                ang = math.radians(a["a0"] + (a["a1"] - a["a0"]) * k / n)
                items.append({"p": list(c + a["r"] * (math.cos(ang) * u + math.sin(ang) * v)), "arc_pt": True})
            continue
        if "p" not in it or len(it["p"]) != 3:
            raise KPError("a hose route item needs 'p': [x, y, z]; got %r" % (it,))
        items.append(dict(it))
    out = []
    for it in items:                                       # drop a point that coincides with the previous one
        if out and np.linalg.norm(np.asarray(it["p"], float) - np.asarray(out[-1]["p"], float)) < 1e-6:
            out[-1].update({k: v for k, v in it.items() if k != "p"})
            continue
        out.append(it)
    if len(out) < 2:
        raise KPError("a hose route needs at least two points")
    return out


def hose_centerline(route, radius=2.0, step=2.0, sag=3.0, clip_pitch=46.1, clips=None):
    """the centre line of a hose: route vertices rounded with circular fillets (item 'fillet': r, planar arcs tangent to both legs), sampled every `step` u, with
    the SAG of the hose between its supports (clips, saddled arcs, the ends: a parabola, `sag` u deep for a span of one clip pitch, scaled by the squared span
    ratio below that, scaled by the horizontal share of the span: a vertical climb does not sag), clip positions (explicit anchors snapped to the path, else
    one every clip_pitch of arc length on the straight parts) and the arcs. -> dict(points (n, 3), s (n,), arc (n,) bool, arcs [{i0, i1, centre, radius,
    saddle}], clips [index], supports [index])"""
    items = _expand_route(route)
    P = np.array([it["p"] for it in items], float)
    n = len(P)
    pieces = []                                                     # ("line", A, B) | ("arc", centre, T0, T1, theta, axis, radius, saddle)
    cur = P[0]
    for i in range(1, n):
        if i < n - 1 and items[i].get("fillet", 0) > 0:
            r = float(items[i]["fillet"])
            d0, d1 = _unit(P[i] - P[i - 1]), _unit(P[i + 1] - P[i])
            cosv = float(np.clip(d0 @ d1, -1, 1))
            theta = math.acos(cosv)
            if theta < 1e-4:
                pieces.append(("line", cur, P[i]))
                cur = P[i]
                continue
            t = r * math.tan(theta / 2)
            la, lb = float(np.linalg.norm(P[i] - cur)), float(np.linalg.norm(P[i + 1] - P[i]))
            if t > la + 1e-6 or t > lb + 1e-6:
                raise KPError("hose route point %d: the fillet radius %.1f needs %.1f u of straight on both sides (a tangent length), the legs are %.1f and %.1f u"
                              % (i, r, t, la, lb))
            T0, T1 = P[i] - d0 * t, P[i] + d1 * t
            nrm = _unit(d1 - (d1 @ d0) * d0)
            centre = T0 + r * nrm
            axis = _unit(np.cross(d0, nrm))
            pieces.append(("line", cur, T0))
            pieces.append(("arc", centre, T0, T1, theta, nrm, d0, r, bool(items[i].get("saddle", False)), axis))
            cur = T1
        else:
            pieces.append(("line", cur, P[i]))
            cur = P[i]
    pts, arc_flag, arcs = [P[0]], [False], []
    for pc in pieces:
        if pc[0] == "line":
            A, B = pc[1], pc[2]
            L = float(np.linalg.norm(B - A))
            if L < 1e-9:
                continue
            m = max(1, int(math.ceil(L / step)))
            for k in range(1, m + 1):
                pts.append(A + (B - A) * (k / m))
                arc_flag.append(False)
        else:
            _, centre, T0, T1, theta, nrm, d0, r, saddle, axis = pc
            m = max(2, int(math.ceil(theta * r / step)))
            i0 = len(pts) - 1
            for k in range(1, m + 1):
                ph = theta * k / m
                pts.append(centre + r * (-math.cos(ph) * nrm + math.sin(ph) * d0))
                arc_flag.append(True)
            arcs.append({"i0": i0, "i1": len(pts) - 1, "centre": centre, "radius": r, "saddle": saddle, "axis": axis})
    pts = np.array(pts)
    arc_flag = np.array(arc_flag)
    # the arc's first sample (i0) is the tangent point: a line sample; mark it as part of the arc for the arc-interior test only through the arcs list
    s = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(pts, axis=0), axis=1))])
    # clips
    clip_idx = []
    if clips:
        for c in clips:
            d = np.linalg.norm(pts - np.asarray(c, float), axis=1)
            k = int(d.argmin())
            if d[k] > 3.0:
                raise KPError("hose clip anchor %s is %.1f u from the hose path (it must lie on the route)" % (list(c), d[k]))
            clip_idx.append(k)
    else:
        pos = clip_pitch
        while pos < s[-1] - clip_pitch * 0.25:
            k = int(np.abs(s - pos).argmin())
            while arc_flag[k] and k < len(s) - 1:
                k += 1
            clip_idx.append(k)
            pos += clip_pitch
    clip_idx = sorted(set(clip_idx))
    supports = sorted(set([0, len(pts) - 1] + clip_idx + [a["i0"] for a in arcs] + [a["i1"] for a in arcs]))
    z = pts[:, 2].copy()
    for a, b in zip(supports[:-1], supports[1:]):
        if arc_flag[a + 1:b].any():
            continue                                                # inside a saddled arc: no sag
        span = s[b] - s[a]
        chord = pts[b] - pts[a]
        h = math.hypot(chord[0], chord[1]) / max(float(np.linalg.norm(chord)), 1e-9)
        amp = sag * min(1.0, (span / clip_pitch) ** 2) * h
        for k in range(a + 1, b):
            t = (s[k] - s[a]) / span
            z[k] -= amp * 4 * t * (1 - t)
    pts = pts.copy()
    pts[:, 2] = z
    return {"points": pts, "s": s, "arc": arc_flag, "arcs": arcs, "clips": clip_idx, "supports": supports, "items": items}


# ======================================================================================================================= hose objects
def _material(name, color, rough=0.7):
    m = mt.blockout_material(name, color)
    return m


def _tangent(pts, k):
    a, b = pts[max(k - 1, 0)], pts[min(k + 1, len(pts) - 1)]
    return _unit(b - a)


def _clip_geometry(soup, p, t, n, dist, r):
    """a hose clip: a strap round the hose (open towards the wall), two ears, a base plate on the wall with two lag-bolt heads. p hose centre, t tangent, n unit vector
    towards the wall, dist = distance from the hose centre to the wall surface"""
    b = np.cross(t, n)
    b = _unit(b)
    # strap: a rectangular section (0.8 thick, 3 wide along the hose) swept 290 degrees round the hose, open towards the wall (n)
    m = 14
    ang = np.radians(np.linspace(-145, 145, m))
    radial = np.array([-math.cos(a) * n + math.sin(a) * b for a in ang])          # a = 0 points away from the wall
    path = np.array([p + radial[k] * (r + 0.45) for k in range(m)])
    soup.sweep_rect(path, radial, np.array([t] * m), (-0.4, 0.4), (-1.5, 1.5))
    # ears: flat tabs from the strap ends to the plate
    n0 = math.cos(math.radians(145)) * -1 * (r + 0.45)                            # n offset of the strap ends from the hose centre (positive: towards the wall)
    reach = max(dist - 0.8 - n0, 0.5)
    for sgn in (-1, 1):
        soup.box(p + b * sgn * math.sin(math.radians(145)) * (r + 0.45) + n * (n0 + reach / 2), t, n, b, (3.0, reach, 0.8))
    # base plate on the wall (0.8 thick, 3 x 12) and two lag-bolt heads
    plate_c = p + n * (dist - 0.4)
    soup.box(plate_c, t, n, b, (3.2, 0.8, 11.0))
    for sgn in (-1, 1):
        soup.cyl(plate_c - n * 0.9 + b * sgn * 4.2, n, 0.9, 1.0, 6)


def build_hose(scene, route_points, diameter, clip_pitch, sag, name, clips=None, probe=None, collection=None, material=None):
    """build a hose from a route (see hose_centerline): a CURVE object (bevelled, the source) in KP Network, the bevelled MESH (the export object) in KP Overlay, a
    clip object per clip (strap, ears, plate, lag bolts) and a saddle per saddled corner arc. probe: SurfaceProbe of the wall surfaces (default: the visible 1999 solid
    faces and the overlay pieces, without dressing) that tells every clip where its wall is. -> report {name, mesh, curve, clips [objects], saddles [objects],
    length, floating_clips, ...}. The hose is dressing: nothing is hidden and it carries kp_dressing."""
    mt._need_bpy()
    kp.need_reference(scene)
    if any(o.get("kp_hose") == name for o in bpy.data.objects):
        raise KPError("a hose named '%s' already exists: revert_network first or pick another name" % name)
    r = diameter / 2.0
    cl = hose_centerline(route_points, r, 2.0, sag, clip_pitch, clips)
    pts = cl["points"]
    if probe is None:
        probe = SurfaceProbe(mt.all_triangles(scene, solid_only=True, dressing=False))
    covl = kp.get_coll(scene, kp.COLL_OVL)
    cnet = kp.get_coll(scene, COLL_NET)
    # the curve (source) and its bevelled mesh
    cu = bpy.data.curves.new(name + "_curve", "CURVE")
    cu.dimensions = "3D"
    cu.bevel_depth = r
    cu.bevel_resolution = 2
    cu.use_fill_caps = True
    sp = cu.splines.new("POLY")
    sp.points.add(len(pts) - 1)
    for k, q in enumerate(pts):
        sp.points[k].co = (q[0], q[1], q[2], 1.0)
    cobj = bpy.data.objects.new(name + "_curve", cu)
    cnet.objects.link(cobj)
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    me = bpy.data.meshes.new_from_object(cobj.evaluated_get(dg))
    me.name = name
    cobj.hide_render = True
    cobj.hide_viewport = True
    if not len(me.uv_layers):                                  # planar blockout UVs (the curve bevel gives none in every build)
        uv = me.uv_layers.new(name="UVMap")
        co = np.empty(len(me.vertices) * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        for lp in me.loops:
            v = co[lp.vertex_index]
            uv.data[lp.index].uv = ((v[0] + v[1]) / 16.0, v[2] / 16.0)
    mat = material or _material("KP_Blockout_hose", (0.42, 0.10, 0.07, 1.0))
    me.materials.clear()
    me.materials.append(mat)
    hose = bpy.data.objects.new(name, me)
    covl.objects.link(hose)
    hose["kp_hide_faces"] = []
    hose["kp_dressing"] = True
    hose["kp_hose"] = name
    hose["kp_hose_path"] = json.dumps({"points": [[round(float(v), 3) for v in q] for q in pts], "radius": r, "arc": [bool(x) for x in cl["arc"]],
                                        "saddle_arcs": [[a["i0"], a["i1"]] for a in cl["arcs"] if a["saddle"]], "clips": cl["clips"]})
    cobj["kp_hose"] = name
    iron = _material("KP_Blockout_iron", (0.16, 0.16, 0.18, 1.0))
    made_clips, floating = [], []
    for j, k in enumerate(cl["clips"]):
        t = _tangent(pts, k)
        d, q = probe.nearest(pts[k], 20.0)
        if q is None or d < r + 0.5:
            floating.append(k)
            continue
        nw = _unit(q - pts[k])
        soup = _Soup()
        _clip_geometry(soup, pts[k], t, nw, d, r)
        cm = soup.mesh("%s_clip_%02d" % (name, j))
        cm.materials.append(iron)
        co = bpy.data.objects.new(cm.name, cm)
        covl.objects.link(co)
        co["kp_hide_faces"] = []
        co["kp_dressing"] = True
        co["kp_hose"] = name
        made_clips.append(co)
    made_saddles = []
    for j, a in enumerate([a for a in cl["arcs"] if a["saddle"]]):
        i0, i1 = a["i0"], a["i1"]
        path = pts[i0:i1 + 1]
        out = np.array([_unit(q - a["centre"]) for q in path])
        ax = np.array([a["axis"]] * len(path))
        soup = _Soup()
        soup.sweep_rect(path, out, ax, (r + 0.05, r + 0.85), (-2.0, 2.0))          # the cradle on the outside of the bend
        for k in (i0, (i0 + i1) // 2, i1):                                          # three brackets from the cradle to the wall, where there is one
            t = _tangent(pts, k)
            nw = _unit(pts[k] - a["centre"])
            d, q = probe.nearest(pts[k], 24.0)
            if q is not None and d > r + 0.5:
                _clip_geometry(soup, pts[k], t, _unit(q - pts[k]), d, r)
        sm = soup.mesh("%s_saddle_%d" % (name, j))
        sm.materials.append(iron)
        so = bpy.data.objects.new(sm.name, sm)
        covl.objects.link(so)
        so["kp_hide_faces"] = []
        so["kp_dressing"] = True
        so["kp_hose"] = name
        made_saddles.append(so)
    return {"name": name, "mesh": hose, "curve": cobj, "clips": made_clips, "saddles": made_saddles, "n_clips": len(cl["clips"]), "floating_clips": floating,
            "length": float(cl["s"][-1]), "points": len(pts), "faces": len(me.polygons), "centerline": cl}


def check_hose(scene, hose, reach=None, clear=None, limit=HOSE_REACH_LIMIT, corner_limit=CORNER_LIMIT, cove_top=36.0, floor_z=None, probe=None, portals=None):
    """the placement rules for a hose (dressing within reach sticks out at most 8 u from a wall; never in a cove; never blocking a ladder).
    reach: [[x0, y0, x1, y1]] plan boxes where the player can touch it (None = everywhere); clear: [{name, min [x, y, z], max}] volumes the hose edge must stay
    CLEAR_MIN away from; portals: [[x, y, z]] points where the hose passes THROUGH a wall (a hacked hole, the lip of a shaft): samples within 6 u of one are exempt from the
    penetration test; probe: SurfaceProbe of the wall surfaces (default: visible 1999 solid faces + overlay pieces, without dressing).
    Per centre-line sample (every 2 u): d = distance to the nearest surface, gap = d - radius (must stay >= 0.3: it does not penetrate), standing off = d + radius
    (<= 8 u in reach; <= 12 u on saddled corner arcs, which is OPEN QUESTION Q5 of the design: they are reported apart), cove: the hose lowest edge must stay above
    the cove top (36 u above the floor). -> {ok, violations [str], in_reach, max_standoff, max_standoff_saddle, min_gap, min_clear, in_cove, floating_clips}"""
    obj = bpy.data.objects[hose] if isinstance(hose, str) else (hose["mesh"] if isinstance(hose, dict) else hose)
    d = json.loads(obj["kp_hose_path"])
    pts, r = np.array(d["points"], float), float(d["radius"])
    saddle = np.zeros(len(pts), bool)
    for a, b in d["saddle_arcs"]:
        saddle[a:b + 1] = True
    probe = probe or SurfaceProbe(mt.all_triangles(scene, solid_only=True, dressing=False))
    if floor_z is None:
        floor_z = float(min(o["floor_z"] for o in [json.loads(p["kp_run"]) for p in kp.pieces(scene) if "kp_run" in p] or [{"floor_z": pts[:, 2].min() - 46}]))
    inr = np.ones(len(pts), bool)
    if reach is not None:
        inr = np.zeros(len(pts), bool)
        for b in reach:
            inr |= (pts[:, 0] >= b[0]) & (pts[:, 0] <= b[2]) & (pts[:, 1] >= b[1]) & (pts[:, 1] <= b[3])
    viol = []
    max_off, max_off_s, min_gap = 0.0, 0.0, math.inf
    in_cove = 0
    worst = {}
    for k, q in enumerate(pts):
        dist, near = probe.nearest(q, 30.0)
        gap = dist - r
        min_gap = min(min_gap, gap)
        if gap < GAP_MIN - 1e-3 and not (portals and any(np.linalg.norm(q - np.asarray(pp, float)) < 6.0 for pp in portals)):
            viol.append("hose sample %d at (%.0f, %.0f, %.0f) is %.2f u from a surface: it penetrates (gap %.2f < %.1f)" % (k, q[0], q[1], q[2], dist, gap, GAP_MIN))
        if not inr[k]:
            continue
        off = dist + r
        if saddle[k]:
            max_off_s = max(max_off_s, off)
            if off > corner_limit + 0.05:
                worst["corner"] = max(worst.get("corner", 0), off)
        else:
            max_off = max(max_off, off)
            if off > limit + 0.05:
                worst["wall"] = max(worst.get("wall", 0), off)
        if q[2] - r < floor_z + cove_top:
            in_cove += 1
    if "wall" in worst:
        viol.append("in reach the hose stands off %.1f u from a wall (rule: at most %.0f u)" % (worst["wall"], limit))
    if "corner" in worst:
        viol.append("a saddled corner arc stands off %.1f u (limit %.0f u, open question Q5)" % (worst["corner"], corner_limit))
    if in_cove:
        viol.append("%d hose samples lie in a cove (lowest edge below %.0f u above the floor)" % (in_cove, cove_top))
    min_clear = math.inf
    for v in clear or []:
        lo, hi = np.array(v["min"], float), np.array(v["max"], float)
        dd = np.linalg.norm(np.maximum(np.maximum(lo - pts, pts - hi), 0), axis=1) - r
        min_clear = min(min_clear, float(dd.min()))
        if dd.min() < CLEAR_MIN:
            viol.append("the hose edge comes within %.1f u of '%s' (needs %.0f u)" % (dd.min(), v.get("name", "volume"), CLEAR_MIN))
    return {"ok": not viol, "violations": viol, "samples": len(pts), "in_reach": int(inr.sum()), "max_standoff": max_off, "max_standoff_saddle": max_off_s,
            "min_gap": float(min_gap), "min_clear": float(min_clear), "in_cove": in_cove}


# ======================================================================================================================= lamps
_KELVIN = {}


def kelvin_rgb(k):
    """linear sRGB hue of a Planckian emitter at k kelvin (reference-library period-lighting: Kim et al. 2002, brightest channel 1.0)"""
    if "mod" not in _KELVIN:
        import importlib.util
        if not os.path.isfile(KELVIN_SCRIPT):
            raise KPError("colour script not found: %s" % KELVIN_SCRIPT)
        spec = importlib.util.spec_from_file_location("kelvin_to_linear_rgb", KELVIN_SCRIPT)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        _KELVIN["mod"] = mod
    mod = _KELVIN["mod"]
    return tuple(float(x) for x in mod.norm(mod.lin_rgb(float(k))))


def place_lamp(scene, name, xy, bulb_z, crown_z, kelvin=2700.0, hook_z=None, power=60000.0, floor_z=None):
    """a caged work lamp placeholder (dressing): bulb (emissive), 8-rod cage with rings, cord up to `crown_z` (or to `hook_z`, a step iron above the bulb), plus a
    point light in KP Mood lights (warm, `kelvin`) that only the mood render uses. The cage bottom must stay above the jump reach (z 72 + 46 above the floor): it is
    refused otherwise. -> {name, mesh, light, color}"""
    mt._need_bpy()
    if any(o.get("kp_lamp") == name for o in bpy.data.objects):
        raise KPError("a lamp named '%s' already exists" % name)
    x, y = xy
    top = hook_z if hook_z is not None else crown_z
    if top <= bulb_z + 8:
        raise KPError("lamp '%s': the cord point z %.1f must be above the bulb z %.1f" % (name, top, bulb_z))
    if floor_z is not None and bulb_z - 7.4 < floor_z + mt.PLAYER_H + mt.JUMP:
        raise KPError("lamp '%s': the cage bottom (z %.1f) is within the jump reach (z %.1f): a hung cage in the player's reach would need a collision box"
                      % (name, bulb_z - 7.4, floor_z + mt.PLAYER_H + mt.JUMP))
    color = kelvin_rgb(kelvin)
    soup = _Soup()
    c = np.array([x, y, bulb_z], float)
    ex, ey, ez = np.array([1.0, 0, 0]), np.array([0, 1.0, 0]), np.array([0, 0, 1.0])
    rc, hh = 5.5, 7.0
    for k in range(8):                                                        # cage rods
        a = 2 * math.pi * k / 8
        soup.cyl(c + np.array([rc * math.cos(a), rc * math.sin(a), 0.0]), ez, 0.4, 2 * hh, 5)
    for dz in (-hh, 0.0, hh):                                                 # rings
        m = 16
        path = np.array([c + np.array([rc * math.cos(2 * math.pi * k / m), rc * math.sin(2 * math.pi * k / m), dz]) for k in range(m + 1)])
        rad = np.array([[math.cos(2 * math.pi * k / m), math.sin(2 * math.pi * k / m), 0.0] for k in range(m + 1)])
        soup.sweep_rect(path[:-1], rad[:-1], np.array([ez] * m), (-0.4, 0.4), (-0.4, 0.4))
    soup.cyl(c + ez * (hh + 0.8), ez, 2.2, 1.6, 8)                          # cap
    cord_len = top - (bulb_z + hh + 1.6)
    soup.cyl(c + ez * (hh + 1.6 + cord_len / 2), ez, 0.55, cord_len, 6)
    if hook_z is not None:
        soup.box(np.array([x - 4.0, y, hook_z]), ex, ey, ez, (8.0, 1.2, 1.2))
        soup.box(np.array([x - 7.5, y, hook_z]), ex, ey, ez, (1.2, 3.0, 4.0))
    else:
        soup.cyl(np.array([x, y, crown_z - 0.6]), ez, 3.0, 1.2, 8)           # ceiling rose
    me = soup.mesh(name)
    me.materials.append(_material("KP_Blockout_iron", (0.16, 0.16, 0.18, 1.0)))
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.create_icosphere(bm, subdivisions=2, radius=3.0, matrix=mathutils.Matrix.Translation((x, y, bulb_z)))
    bm.to_mesh(me)
    bm.free()
    me.update()
    emit = bpy.data.materials.get("KP_Lamp_bulb")
    if emit is None:
        emit = bpy.data.materials.new("KP_Lamp_bulb")
        emit.use_nodes = True
        nt = emit.node_tree
        nt.nodes.clear()
        out = nt.nodes.new("ShaderNodeOutputMaterial")
        em = nt.nodes.new("ShaderNodeEmission")
        em.inputs["Color"].default_value = (*color, 1.0)
        em.inputs["Strength"].default_value = 40.0
        nt.links.new(em.outputs[0], out.inputs[0])
        emit.diffuse_color = (1.0, 0.78, 0.45, 1.0)
    me.materials.append(emit)
    for p in me.polygons:                                                     # the bulb: the faces round the bulb centre take the emissive slot
        pc = np.array(p.center)
        if np.linalg.norm(pc - c) < 3.4:
            p.material_index = 1
    lo = kp.get_coll(scene, kp.COLL_OVL)
    obj = bpy.data.objects.new(name, me)
    lo.objects.link(obj)
    obj["kp_hide_faces"] = []
    obj["kp_dressing"] = True
    obj["kp_lamp"] = name
    obj["kp_lamp_json"] = json.dumps({"xy": [x, y], "bulb_z": bulb_z, "crown_z": crown_z, "hook_z": hook_z, "kelvin": kelvin})
    ld = bpy.data.lights.new(name + "_light", "POINT")
    ld.color = color
    ld.energy = power
    ld.shadow_soft_size = 3.0
    lobj = bpy.data.objects.new(name + "_light", ld)
    kp.get_coll(scene, COLL_MOOD).objects.link(lobj)
    lobj.location = (x, y, bulb_z)
    lobj["kp_lamp"] = name
    return {"name": name, "mesh": obj, "light": lobj, "color": color, "faces": len(me.polygons)}


# ======================================================================================================================= network spec
def load_spec(path_or_dict):
    spec = path_or_dict if isinstance(path_or_dict, dict) else json.load(open(path_or_dict, encoding="utf-8"))
    return validate_spec(spec)


RUN_KEYS = {"name", "axis", "point", "a0", "a1", "ends", "profile", "note"}
BEND_KEYS = {"name", "runs", "ends", "profile", "note"}
TOP_KEYS = {"name", "map", "profile", "runs", "bends", "hose", "lamps", "leak", "note", "reference", "renders", "version", "rebake", "gates", "dressing"}
GATE_KEYS = {"name", "axis", "box", "corrosion", "bleed", "note"}
BLEED_KEYS = {"run", "a", "reach", "zmax", "seed"}
REBAKE_KEYS = {"floors", "radius", "floor_margin", "note"}
HOSE_KEYS = {"name", "diameter", "clip_pitch", "sag", "route", "clips", "reach", "clear", "portals", "note"}
LAMP_KEYS = {"name", "xy", "bulb_z", "crown_z", "kelvin", "hook_z", "note", "power"}


def validate_spec(spec):
    """fail early: unknown keys, missing keys, unknown profiles, dangling run references, duplicate names. -> the spec"""
    if not isinstance(spec, dict):
        raise KPError("the network spec must be a json object")
    bad = set(spec) - TOP_KEYS
    if bad:
        raise KPError("network spec: unknown keys %s (known: %s)" % (sorted(bad), sorted(TOP_KEYS)))
    for k in ("name", "profile", "runs"):
        if k not in spec:
            raise KPError("network spec: missing '%s'" % k)
    names = set()
    profiles = set(mt.list_profiles())

    def need_profile(p, where):
        if p not in profiles and not os.path.isfile(str(p)):
            raise KPError("network spec: %s uses profile '%s' which does not exist (known: %s)" % (where, p, sorted(profiles)))
    need_profile(spec["profile"], "the network")
    for r in spec["runs"]:
        bad = set(r) - RUN_KEYS
        if bad:
            raise KPError("network spec: run %r has unknown keys %s" % (r.get("name"), sorted(bad)))
        for k in ("name", "axis", "point"):
            if k not in r:
                raise KPError("network spec: a run needs '%s' (%r)" % (k, r))
        if r["axis"] not in ("x", "y"):
            raise KPError("network spec: run %s: axis must be 'x' or 'y'" % r["name"])
        if r["name"] in names:
            raise KPError("network spec: duplicate element name '%s'" % r["name"])
        names.add(r["name"])
        if "profile" in r:
            need_profile(r["profile"], "run " + r["name"])
        if len(r.get("ends", ["headwall", "headwall"])) != 2:
            raise KPError("network spec: run %s: ends needs two entries" % r["name"])
    runs = {r["name"]: r for r in spec["runs"]}
    for b in spec.get("bends", []):
        bad = set(b) - BEND_KEYS
        if bad:
            raise KPError("network spec: bend %r has unknown keys %s" % (b.get("name"), sorted(bad)))
        if "name" not in b or "runs" not in b or len(b["runs"]) != 2:
            raise KPError("network spec: a bend needs 'name' and 'runs': [x run, y run]; got %r" % (b,))
        if b["name"] in names:
            raise KPError("network spec: duplicate element name '%s'" % b["name"])
        names.add(b["name"])
        for rn in b["runs"]:
            if rn not in runs:
                raise KPError("network spec: bend %s refers to run '%s' which is not in 'runs'" % (b["name"], rn))
        if sorted(runs[rn]["axis"] for rn in b["runs"]) != ["x", "y"]:
            raise KPError("network spec: bend %s needs one x run and one y run" % b["name"])
        if "profile" in b:
            need_profile(b["profile"], "bend " + b["name"])
    for g in spec.get("gates", []):
        bad = set(g) - GATE_KEYS
        if bad:
            raise KPError("network spec: gate %r has unknown keys %s" % (g.get("name"), sorted(bad)))
        for k in ("name", "axis", "box"):
            if k not in g:
                raise KPError("network spec: a gate needs '%s' (%r)" % (k, g))
        if g["name"] in names:
            raise KPError("network spec: duplicate element name '%s'" % g["name"])
        names.add(g["name"])
        if g["axis"] not in ("x", "y") or len(g["box"]) != 2:
            raise KPError("network spec: gate %s: axis must be 'x' or 'y' and box [[min xyz], [max xyz]]" % g["name"])
        for bl in g.get("bleed", []):
            if set(bl) - BLEED_KEYS or "run" not in bl or "a" not in bl:
                raise KPError("network spec: gate %s: a bleed needs 'run' and 'a' and only %s (got %r)" % (g["name"], sorted(BLEED_KEYS), bl))
            if bl["run"] not in runs:
                raise KPError("network spec: gate %s: bleed run '%s' is not in 'runs'" % (g["name"], bl["run"]))
    rb = spec.get("rebake")
    if rb is not None:
        if not isinstance(rb, dict) or set(rb) - REBAKE_KEYS:
            raise KPError("network spec: 'rebake' must be an object with keys %s (got %r)" % (sorted(REBAKE_KEYS), rb))
        for k in ("radius", "floor_margin"):
            if k in rb and (not isinstance(rb[k], (int, float)) or isinstance(rb[k], bool) or rb[k] < 0):
                raise KPError("network spec: rebake.%s must be a number >= 0" % k)
        if "floors" in rb and not isinstance(rb["floors"], bool):
            raise KPError("network spec: rebake.floors must be true or false")
    h = spec.get("hose")
    if h is not None:
        bad = set(h) - HOSE_KEYS
        if bad:
            raise KPError("network spec: hose has unknown keys %s" % sorted(bad))
        for k in ("name", "route"):
            if k not in h:
                raise KPError("network spec: hose needs '%s'" % k)
    for l in spec.get("lamps", []):
        bad = set(l) - LAMP_KEYS
        if bad:
            raise KPError("network spec: lamp %r has unknown keys %s" % (l.get("name"), sorted(bad)))
        for k in ("name", "xy", "bulb_z", "crown_z"):
            if k not in l:
                raise KPError("network spec: lamp needs '%s' (%r)" % (k, l))
    return spec


def _auto_leak_origins(runs, nodes):
    org = []
    for r in runs.values():
        ia, il = mt._frame(r["axis"])
        sec = r["section"]
        f = sec["floor_z"]
        for frac in (0.0, 0.25, 0.5, 0.75, 1.0):
            a = r["a0"] + 6 + (r["a1"] - r["a0"] - 12) * frac
            for dz, dl in ((60.0, 0.0), (112.0, 6.0)):
                p = [0.0] * 3
                p[ia], p[il], p[2] = a, sec["center_l"] + dl, f + dz
                org.append(tuple(p))
    for nd in nodes.values():
        cx, cy, f = nd["cx"], nd["cy"], nd["floor_z"]
        for dz in (60.0, 130.0):
            org.append((cx, cy, f + dz))
        org.append((cx - nd["ax"] * 40, cy + nd["by"] * -40 + 0.0, f + 60.0))
        for sgn in (-1, 1):                                                 # on both sides of each joint
            org.append((cx + nd["ax"] * (nd["hw"] + sgn * 4.0), cy + 6.0, f + 70.0))
            org.append((cx + 6.0, cy + nd["by"] * (nd["hw"] + sgn * 4.0), f + 70.0))
    return org


def build_network(scene, spec, geo=None, hose=True, lamps=True):
    """build a whole network from a spec: measure every run and bend on the untouched reference, then replace_run / bend_groin each against the boxes of the others,
    then the hose and the lamps, then the checks (vault test of every element, leak test of the whole network, hose check). -> report dict. On any error the
    pieces built so far are reverted (revert_network) and the error is raised again."""
    spec = load_spec(spec)
    mt._need_bpy()
    kp.need_reference(scene)
    geo = geo or mt.WorldGeo(scene)
    prof = spec["profile"]
    runs, nodes, boxes = {}, {}, {}
    for r in spec["runs"]:
        runs[r["name"]] = mt.make_run(scene, r["point"], r["axis"], r.get("a0"), r.get("a1"), name=r["name"], geo=geo)
        boxes[r["name"]] = mt.run_box(runs[r["name"]], r.get("profile", prof))
    for b in spec.get("bends", []):
        ra, rb = (runs[n] for n in b["runs"])
        nodes[b["name"]] = mt.make_bend(scene, b["name"], ra, rb)
        boxes[b["name"]] = mt.bend_box(nodes[b["name"]], b.get("profile", prof))
    rep = {"name": spec["name"], "runs": {}, "bends": {}}
    try:
        for r in spec["runs"]:
            avoid = [bx for n, bx in boxes.items() if n != r["name"]]
            rep["runs"][r["name"]] = mt.replace_run(scene, runs[r["name"]], r.get("profile", prof), r["name"], ends=tuple(r.get("ends", ["headwall", "headwall"])), avoid=avoid)
        for b in spec.get("bends", []):
            avoid = [bx for n, bx in boxes.items() if n != b["name"]]
            p = b.get("profile", prof)
            rep["bends"][b["name"]] = mt.bend_groin(scene, nodes[b["name"]], p, p, b["name"], ends=tuple(b.get("ends", ["open", "open"])), avoid=avoid)
        rep["gates"] = {}
        for g in spec.get("gates", []):                  # before the neighbours are re-baked: the bar faces are hidden and not copied
            box = {"min": tuple(g["box"][0]), "max": tuple(g["box"][1])}
            gate = mt.survey_gate(scene, box, g["axis"], geo=mt.WorldGeo(scene))
            gr = mt.rusted_bars(scene, gate, g["name"], g.get("corrosion"))
            gr["bleed"] = [mt.rust_bleed(scene, bl["run"], float(bl["a"]), float(bl.get("reach", 22.0)), float(bl.get("zmax", 60.0)), int(bl.get("seed", 1))) for bl in g.get("bleed", [])]
            gr["survey"] = [{"center_l": b["center_l"], "z0": b["z0"], "z1": b["z1"], "faces": len(b["fids"]), "section": b["section"]} for b in gate["bars"]]
            rep["gates"][g["name"]] = gr
        rep["rebake"] = None
        if spec.get("rebake"):
            rb = spec["rebake"]
            rep["rebake"] = mt.rebake_neighbours(scene, list(boxes.values()), name=spec["name"][:12], floors=rb.get("floors", True), radius=float(rb.get("radius", 0.0)),
                                                 floor_margin=float(rb.get("floor_margin", 0.0)), geo=None)
        rep["vault"] = {}
        for r in spec["runs"]:
            rep["vault"][r["name"]] = mt.vault_test(scene, runs[r["name"]], r.get("profile", prof))
        for b in spec.get("bends", []):
            rep["vault"][b["name"]] = mt.vault_test(scene, nodes[b["name"]], b.get("profile", prof))
        lk = spec.get("leak", {})
        origins = [tuple(o) for o in lk["origins"]] if lk.get("origins") else _auto_leak_origins(runs, nodes)
        rep["leak"] = mt.leak_test(scene, origins, 400, sky_boxes=[tuple(b) for b in lk.get("sky_boxes", [])])
        rep["hose"] = None
        if hose and spec.get("hose"):
            h = spec["hose"]
            hr = build_hose(scene, h["route"], h.get("diameter", 4.0), h.get("clip_pitch", 46.1), h.get("sag", 3.0), h["name"], clips=h.get("clips"))
            hc = check_hose(scene, hr, reach=h.get("reach"), clear=h.get("clear"), portals=h.get("portals"), floor_z=float(min(r["section"]["floor_z"] for r in runs.values())))
            rep["hose"] = {"name": h["name"], "length": hr["length"], "clips": hr["n_clips"], "floating_clips": hr["floating_clips"], "saddles": len(hr["saddles"]),
                           "faces": hr["faces"], "check": hc}
        rep["lamps"] = {}
        floor_z = float(min(r["section"]["floor_z"] for r in runs.values()))
        if lamps:
            for l in spec.get("lamps", []):
                lr = place_lamp(scene, l["name"], l["xy"], l["bulb_z"], l["crown_z"], l.get("kelvin", 2700.0), l.get("hook_z"), l.get("power", 60000.0), floor_z=floor_z)
                rep["lamps"][l["name"]] = {"faces": lr["faces"], "color": lr["color"]}
    except Exception:
        revert_network(scene)
        raise
    rep["totals"] = network_totals(scene, rep)
    return rep


def network_totals(scene, rep=None):
    """counts over everything built: hidden BSP faces, pieces (main + keep + dressing), keep pieces, unassigned (always re-measured from the scene)"""
    hidden, marked, deleted = kp.hidden_face_state(scene)
    assignment, unassigned = kp.assign_hidden(scene, hidden, marked)
    ps = kp.pieces(scene)
    keeps = [o for o in ps if "kp_keep_of" in o]
    mains = [o for o in ps if "kp_run_name" in o]
    dress = [o for o in ps if o.get("kp_dressing")]
    nbr = [o for o in ps if "kp_nbr_of" in o]
    return {"neighbour_pieces": len(nbr), "neighbour_faces": int(sum(len(o.data.polygons) for o in nbr)), "hidden_faces": len(hidden), "unassigned": len(unassigned), "pieces": len(ps), "main_pieces": len(mains), "kept_pieces": len(keeps), "dressing_objects": len(dress),
            "faces_in_pieces": int(sum(len(o.data.polygons) for o in ps))}


def revert_network(scene):
    """remove everything build_network made: runs, bends and their kept copies (unhiding the 1999 faces), hose (mesh, curve, clips, saddles), lamps (and lights)"""
    mt.revert(scene, "all")
    for o in list(bpy.data.objects):
        if o.get("kp_hose") or o.get("kp_lamp"):
            bpy.data.objects.remove(o, do_unlink=True)
    for coll in (bpy.data.meshes, bpy.data.curves, bpy.data.lights):
        for d in list(coll):
            if d.users == 0:
                coll.remove(d)
    return {"reverted": True}


# ======================================================================================================================= renders
DEMO_FRAMES = (2, 12, 16, 20, 22, 24, 31, 40, 46)


def _hide_render_set(scene):
    out = []
    for o in bpy.data.objects:
        if o.type in ("LIGHT", "EMPTY") or o.type == "CURVE" or (o.type == "MESH" and mt.is_tool_brush(o)):
            out.append(o)
    return out


def render_mood(scene, path, frame=2, size=(960, 540), samples=96, exposure=0.0, world=(0.0015, 0.0015, 0.002), light_power=None):
    """a Cycles 'mood' render of one demo frame: warm lamp lights only (KP Mood lights, tungsten colour), every other light hidden, a nearly black world. Saves and
    restores every setting it touches. -> path"""
    mt._need_bpy()
    r, vs = scene.render, scene.view_settings
    cyc = scene.cycles
    saved = dict(engine=r.engine, rx=r.resolution_x, ry=r.resolution_y, rp=r.resolution_percentage, path=r.filepath, fmt=r.image_settings.file_format, frame=scene.frame_current,
                 samples=cyc.samples, denoise=cyc.use_denoising, device=cyc.device, vt=vs.view_transform, exp=vs.exposure, look=vs.look, world=scene.world,
                 film=r.film_transparent, cam=scene.camera)
    hides = [(o, o.hide_render) for o in bpy.data.objects if o.type == "LIGHT" and COLL_MOOD not in [c.name for c in o.users_collection]]
    others = [(o, o.hide_render) for o in bpy.data.objects if o.type in ("EMPTY", "CURVE") or (o.type == "MESH" and mt.is_tool_brush(o))]
    mood = [(o, o.hide_render, o.data.energy) for o in bpy.data.objects if o.type == "LIGHT" and COLL_MOOD in [c.name for c in o.users_collection]]
    hmat = kp.hidden_material()
    saved_hm = tuple(hmat.diffuse_color)
    made_world = None
    try:
        for o, _ in hides + others:
            o.hide_render = True
        for o, _, e in mood:
            o.hide_render = False
            if light_power is not None:
                o.data.energy = light_power
        made_world = bpy.data.worlds.new("kp_mood_world")
        made_world.use_nodes = True
        bg = made_world.node_tree.nodes.get("Background")
        bg.inputs["Color"].default_value = (*world, 1.0)
        bg.inputs["Strength"].default_value = 1.0
        scene.world = made_world
        r.engine = "CYCLES"
        cyc.samples = samples
        cyc.use_denoising = True
        r.resolution_x, r.resolution_y, r.resolution_percentage = size[0], size[1], 100
        r.film_transparent = False
        vs.view_transform = "Standard"
        vs.exposure = exposure
        r.image_settings.file_format = "PNG"
        scene.frame_set(frame)
        r.filepath = os.path.abspath(path)
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        hmat.diffuse_color = (1.0, 0.1, 0.1, 0.0)
        bpy.ops.render.render(write_still=True)
    finally:
        for o, h in hides + others:
            o.hide_render = h
        for o, h, e in mood:
            o.hide_render = h
            o.data.energy = e
        scene.world = saved["world"]
        if made_world is not None:
            bpy.data.worlds.remove(made_world)
        r.engine, r.resolution_x, r.resolution_y, r.resolution_percentage = saved["engine"], saved["rx"], saved["ry"], saved["rp"]
        r.filepath, r.image_settings.file_format, r.film_transparent = saved["path"], saved["fmt"], saved["film"]
        cyc.samples, cyc.use_denoising = saved["samples"], saved["denoise"]
        vs.view_transform, vs.exposure = saved["vt"], saved["exp"]
        hmat.diffuse_color = saved_hm
        scene.frame_set(saved["frame"])
        scene.camera = saved["cam"]
    return path


# ======================================================================================================================= command line
def main():
    import argparse
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    ap = argparse.ArgumentParser()
    ap.add_argument("--spec", required=True)
    ap.add_argument("--ref", required=True)
    ap.add_argument("--save", help="save the built scene as this .blend (a normal save)")
    ap.add_argument("--report", help="write the report json here")
    a = ap.parse_args(argv)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    kp.register()
    mt.register()
    sc = bpy.context.scene
    kp.open_reference(a.ref, sc)
    mt.tidy(sc)
    rep = build_network(sc, load_spec(a.spec))
    if a.report:
        with open(a.report, "w", encoding="utf-8") as f:
            json.dump(rep, f, indent=1, default=lambda o: str(o))
    if a.save:
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(a.save))
    print("NETWORK", json.dumps(rep["totals"]))


if __name__ == "__main__":
    main()
