"""kp_relief: brick relief for the profile / run / bend builder (pure numpy; kp_maptools uses it, no bpy needed).

A profile file may carry a "relief" block. The builder then replaces the profile polyline by ROWS: one row per brick course, so the vault is a polygon of
course-height facets (an arch of voussoir courses), the walls and coves have a row per course too, and every vertex of the ring is pushed BEHIND the profile
(away from the tunnel, along the outward normal) by a small deterministic amount. Nothing ever moves in front of the profile, so the 8 u rule of the overlay
(skill kingpin-mapping, section 1) holds with `max_depth` added to the profile's own distance behind the old plane (fit_profile checks the sum).

    "relief": {
        "course_pitch": 2.5,        brick course height (u): 59.5 mm at 0.042 u / mm (texgen brick_sewer)
        "brick_pitch": 9.1429,      brick module along the run (u): 128 u / 14 bricks, the texgen tile
        "phase": 0.0,               course lines at c = phase + k * course_pitch, c = absolute z on walls, arc length from the wall round the vault / down the cove
        "depth_jitter": 0.35,       per-vertex depth, uniform 0 .. value (walls)
        "cove_depth_jitter": 0.35,  (default depth_jitter)
        "arch_depth_jitter": 0.5,   the arch rings: bigger, so the voussoir courses rotate against each other
        "course_jitter": 0.15,      one depth per course, the same all along a run (a course sits a little proud or a little back)
        "max_depth": 0.8,           hard clamp of every displacement (u) and the amount fit_profile adds to the profile's own depth behind the old plane
        "seed": 1,
        "corner_deg": 20.0,         a profile vertex that turns more than this (or joins segments of very different length) is a sharp corner, else the polyline is
                                    smoothed through its vertices (centripetal Catmull-Rom) before the rows are cut, so the facets follow the true arcs
        "note": "..."
    }

Pinned (displacement 0, so neighbouring elements meet exactly): the floor vertices, every end of a run / bend arm, the groin diagonal of a bend, the edges of a
shaft footprint. Everything marked INFERRED is a proposal for the author."""
import math

import numpy as np

KEYS = {"course_pitch", "brick_pitch", "phase", "depth_jitter", "cove_depth_jitter", "arch_depth_jitter", "course_jitter", "max_depth", "seed", "corner_deg", "note"}
DEFAULTS = {"course_pitch": 2.5, "brick_pitch": 128.0 / 14.0, "phase": 0.0, "depth_jitter": 0.35, "cove_depth_jitter": None, "arch_depth_jitter": 0.5, "course_jitter": 0.15,
            "max_depth": 0.8, "seed": 1, "corner_deg": 20.0}
KEYS = KEYS | {"course_jitter"}
STEP = 0.25                      # dense sampling step of the smoothed curve (u)
MIN_ROW_GAP = 0.45               # rows closer than this to a corner or to the crown are dropped (u)


class ReliefError(ValueError):
    pass


def params(d):
    """validate a profile's relief block (fail early: unknown keys, non-numbers, impossible values) -> the block with the defaults filled in; None -> None"""
    if d is None:
        return None
    if not isinstance(d, dict):
        raise ReliefError("relief must be an object")
    bad = set(d) - KEYS
    if bad:
        raise ReliefError("relief: unknown keys %s (known: %s)" % (sorted(bad), sorted(KEYS)))
    p = dict(DEFAULTS)
    p.update({k: v for k, v in d.items() if k != "note"})
    for k in ("course_pitch", "brick_pitch", "phase", "depth_jitter", "arch_depth_jitter", "course_jitter", "max_depth", "corner_deg", "seed"):
        if isinstance(p[k], bool) or not isinstance(p[k], (int, float)) or not math.isfinite(p[k]):
            raise ReliefError("relief.%s must be a number (got %r)" % (k, p[k]))
    if p["cove_depth_jitter"] is None:
        p["cove_depth_jitter"] = p["depth_jitter"]
    if isinstance(p["cove_depth_jitter"], bool) or not isinstance(p["cove_depth_jitter"], (int, float)):
        raise ReliefError("relief.cove_depth_jitter must be a number")
    if p["course_pitch"] < 0.5 or p["brick_pitch"] < 1.0:
        raise ReliefError("relief: course_pitch must be >= 0.5 u and brick_pitch >= 1 u (got %s, %s): finer relief only multiplies the face count" % (p["course_pitch"], p["brick_pitch"]))
    for k in ("depth_jitter", "cove_depth_jitter", "arch_depth_jitter", "course_jitter", "max_depth"):
        if p[k] < 0:
            raise ReliefError("relief.%s must be >= 0" % k)
    if p["max_depth"] > 4.0:
        raise ReliefError("relief.max_depth %.2f u is more than 4 u: relief is a surface texture (the 8 u rule leaves the profile only a few units of room)" % p["max_depth"])
    p["seed"] = int(p["seed"])
    return p


# ----------------------------------------------------------------------------------------------------------------------- hashing
_M = (1 << 64) - 1


def hash01(*ints):
    """deterministic value in [0, 1) from integers (splitmix64): the same course / brick gets the same depth in every run and every build"""
    x = 0x9E3779B97F4A7C15
    for v in ints:
        x = (x + (int(v) & _M) * 0xBF58476D1CE4E5B9 + 0x94D049BB133111EB) & _M
        x ^= x >> 30
        x = (x * 0xBF58476D1CE4E5B9) & _M
        x ^= x >> 27
        x = (x * 0x94D049BB133111EB) & _M
        x ^= x >> 31
    return (x >> 11) / float(1 << 53)


# ----------------------------------------------------------------------------------------------------------------------- smooth curve
def _dedupe(P, tol=1e-9):
    out = [P[0]]
    for p in P[1:]:
        if np.linalg.norm(p - out[-1]) > tol:
            out.append(p)
    return np.array(out)


def _rot(v, a):
    c, s = math.cos(a), math.sin(a)
    return np.array([c * v[0] - s * v[1], s * v[0] + c * v[1]])


def _turn(d0, d1):
    return math.atan2(d0[0] * d1[1] - d0[1] * d1[0], d0[0] * d1[0] + d0[1] * d1[1])


def _cr_run(pts, step):
    """centripetal Catmull-Rom through pts (>= 2 points), sampled every `step` u; phantom end points continue the turning of the first / last two segments"""
    pts = np.asarray(pts, float)
    n = len(pts)
    if n == 2:
        L = float(np.linalg.norm(pts[1] - pts[0]))
        m = max(1, int(math.ceil(L / step)))
        return pts[0] + (pts[1] - pts[0]) * (np.arange(m + 1) / m)[:, None]
    d_first, d_last = pts[1] - pts[0], pts[-1] - pts[-2]
    th0 = _turn(d_first, pts[2] - pts[1])
    th1 = _turn(pts[-2] - pts[-3], d_last)
    ext0 = pts[0] - _rot(d_first, -th0)
    ext1 = pts[-1] + _rot(d_last, th1)
    P = np.vstack([ext0, pts, ext1])
    out = []
    for k in range(n - 1):
        p0, p1, p2, p3 = P[k], P[k + 1], P[k + 2], P[k + 3]
        t0 = 0.0
        t1 = t0 + max(np.linalg.norm(p1 - p0), 1e-9) ** 0.5
        t2 = t1 + max(np.linalg.norm(p2 - p1), 1e-9) ** 0.5
        t3 = t2 + max(np.linalg.norm(p3 - p2), 1e-9) ** 0.5
        m = max(1, int(math.ceil(np.linalg.norm(p2 - p1) / step)))
        t = (t1 + (t2 - t1) * np.arange(m) / m)[:, None]
        a1 = (t1 - t) / (t1 - t0) * p0 + (t - t0) / (t1 - t0) * p1
        a2 = (t2 - t) / (t2 - t1) * p1 + (t - t1) / (t2 - t1) * p2
        a3 = (t3 - t) / (t3 - t2) * p2 + (t - t2) / (t3 - t2) * p3
        b1 = (t2 - t) / (t2 - t0) * a1 + (t - t0) / (t2 - t0) * a2
        b2 = (t3 - t) / (t3 - t1) * a2 + (t - t1) / (t3 - t1) * a3
        out.append((t2 - t) / (t2 - t1) * b1 + (t - t1) / (t2 - t1) * b2)
    out.append(pts[-1][None, :])
    return np.vstack(out)


def smooth_curve(P, corner_deg=20.0, step=STEP, ratio=2.5):
    """the profile polyline smoothed through its vertices -> (dense (N, 2) points, dense indices of the sharp corners incl. both ends). A vertex is a sharp corner when
    the polyline turns more than corner_deg there or when the two segments differ in length by more than `ratio` (a long wall next to a short arc chord: a
    spline would bow the wall)"""
    P = _dedupe(np.asarray(P, float))
    n = len(P)
    seg = P[1:] - P[:-1]
    ln = np.hypot(seg[:, 0], seg[:, 1])
    corners = [0]
    for i in range(1, n - 1):
        turn = abs(math.degrees(_turn(seg[i - 1], seg[i])))
        r = max(ln[i - 1], ln[i]) / max(min(ln[i - 1], ln[i]), 1e-9)
        if turn > corner_deg or r > ratio:
            corners.append(i)
    corners.append(n - 1)
    dense = []
    cidx = []
    for a, b in zip(corners[:-1], corners[1:]):
        run = _cr_run(P[a:b + 1], step)
        if dense:
            run = run[1:]
        dense.append(run)
        cidx.append(sum(len(d) for d in dense) - 1)
    D = np.vstack(dense)
    return D, [0] + cidx


# ----------------------------------------------------------------------------------------------------------------------- rows
class Row:
    """one row of the ring: a profile point at a brick-course boundary. l, z: lateral and z above the floor; c: course coordinate (absolute z on walls, arc length from the
    wall round the vault); kc: integer course number (hash key); zone 'wall' | 'cove' | 'arch'; nl, nz: unit OUTWARD normal (into the masonry); pin: never displaced"""
    __slots__ = ("l", "z", "c", "kc", "zone", "nl", "nz", "pin", "corner")

    def __init__(self, l, z, c, kc, zone, nl, nz, pin=False, corner=False):
        self.l, self.z, self.c, self.kc, self.zone, self.nl, self.nz, self.pin, self.corner = l, z, c, kc, zone, nl, nz, pin, corner

    def __repr__(self):
        return "Row(l=%.2f z=%.2f c=%.2f kc=%d %s%s)" % (self.l, self.z, self.c, self.kc, self.zone, " pin" if self.pin else "")


def _normals(D, centroid):
    t = np.gradient(D, axis=0)
    ln = np.hypot(t[:, 0], t[:, 1])
    t = t / np.maximum(ln, 1e-12)[:, None]
    n = np.stack([t[:, 1], -t[:, 0]], axis=1)
    flip = ((D - centroid) * n).sum(axis=1) < 0
    n[flip] *= -1
    return n


def _zone(nz):
    return "arch" if nz > 0.17 else ("cove" if nz < -0.17 else "wall")


def rows(P, floor_abs, rp):
    """the profile polyline P ((l, z above the floor) points, floor edge to floor edge) -> list of Row in polyline order, one per brick-course boundary.
    The vault is cut into two halves at the crown; each half is cut at c = phase + k * course_pitch with c = floor_abs + z on a vertical wall and + arc length
    elsewhere (texgen's unroll rule: the courses follow the vault round its profile and the cove down to the bed). A closing course meets at the crown."""
    Pn = np.asarray(P, float)
    D, cidx = smooth_curve(Pn, rp["corner_deg"])
    N = len(D)
    S = np.concatenate([[0.0], np.cumsum(np.hypot(*(D[1:] - D[:-1]).T))])
    zmax = D[:, 1].max()
    top = np.nonzero(D[:, 1] >= zmax - 1e-6)[0]
    it = int(top[len(top) // 2])
    centroid = np.array([0.5 * (Pn[:, 0].min() + Pn[:, 0].max()), 0.45 * Pn[:, 1].max()])
    NRM = _normals(D, centroid)
    pitch, phase = rp["course_pitch"], rp["phase"]
    halves = []
    for idxs, rev in ((np.arange(0, it + 1), False), (np.arange(N - 1, it - 1, -1), True)):
        s = np.abs(S[idxs] - S[idxs[0]])
        dz = np.diff(D[idxs, 1])
        ds = np.diff(s)
        slope = np.abs(dz) / np.maximum(ds, 1e-12)
        k = int(np.argmax(slope))
        smid = 0.5 * (s[k] + s[k + 1])
        zmid = 0.5 * (D[idxs[k], 1] + D[idxs[k + 1], 1])
        C = floor_abs + zmid - smid
        s_top = s[-1]
        corner_s = [s[list(idxs).index(ci)] for ci in cidx if ci in set(idxs.tolist()) and 0 < s[list(idxs).index(ci)] < s_top - 1e-9]
        k0 = math.ceil((C + MIN_ROW_GAP - phase) / pitch)
        k1 = math.floor((C + s_top - MIN_ROW_GAP - phase) / pitch)
        levels = [(phase + k * pitch - C, k) for k in range(k0, k1 + 1)]
        cand = [(0.0, None)] + sorted([(sc, None) for sc in corner_s] + [(sl, kk) for sl, kk in levels if all(abs(sl - sc) > MIN_ROW_GAP for sc in corner_s)]) + [(s_top, None)]
        cand = [c for i, c in enumerate(cand) if i == 0 or c[0] - cand[i - 1][0] > 1e-6]
        if len(cand) >= 2 and cand[-1][0] - cand[-2][0] < MIN_ROW_GAP and len(cand) > 2:
            cand.pop(-2)
        halves.append((idxs, s, C, cand, rev))
    out_halves = []
    for idxs, s, C, cand, rev in halves:
        xs = np.interp([c[0] for c in cand], s, D[idxs, 0])
        zs = np.interp([c[0] for c in cand], s, D[idxs, 1])
        nl = np.interp([c[0] for c in cand], s, NRM[idxs, 0])
        nz = np.interp([c[0] for c in cand], s, NRM[idxs, 1])
        nn = np.hypot(nl, nz)
        lst = []
        for j, (sc, kk) in enumerate(cand):
            cval = C + sc
            kc = kk if kk is not None else int(round((cval - phase) / pitch))
            lst.append(Row(float(xs[j]), float(zs[j]), float(cval), int(kc), _zone(nz[j] / nn[j]), float(nl[j] / nn[j]), float(nz[j] / nn[j]),
                           pin=bool(zs[j] <= 0.05), corner=kk is None and 0 < j < len(cand) - 1))
        out_halves.append((lst, rev))
    first = out_halves[0][0]
    second = list(reversed(out_halves[1][0]))
    return first + second[1:]                  # the apex row is shared


def insert_laterals(rs, laterals, tol=0.02):
    """add rows (pinned) where the profile crosses the given lateral values (shaft footprint edges); attributes interpolate linearly"""
    out = list(rs)
    for lat in laterals:
        nxt = [out[0]]
        for a, b in zip(out[:-1], out[1:]):
            if (a.l - lat) * (b.l - lat) < 0 and abs(a.l - lat) > tol and abs(b.l - lat) > tol:
                t = (lat - a.l) / (b.l - a.l)
                nl = a.nl + t * (b.nl - a.nl)
                nz = a.nz + t * (b.nz - a.nz)
                nn = max(math.hypot(nl, nz), 1e-9)
                nxt.append(Row(lat, a.z + t * (b.z - a.z), a.c + t * (b.c - a.c), a.kc, a.zone, nl / nn, nz / nn, pin=True))
            nxt.append(b)
        out = nxt
    for r in out:                                   # a row ON a footprint edge is pinned too
        if any(abs(r.l - lat) <= tol for lat in laterals):
            r.pin = True
    return out


def depth(rp, row, key):
    """displacement (u, >= 0, behind the profile) of the vertex of `row` at column key `key` (any integers: the brick number along the run)"""
    if row.pin:
        return 0.0
    amp = {"wall": rp["depth_jitter"], "cove": rp["cove_depth_jitter"], "arch": rp["arch_depth_jitter"]}[row.zone]
    d = amp * hash01(rp["seed"], 1, row.kc, *key) + rp["course_jitter"] * hash01(rp["seed"], 2, row.kc)
    return float(min(d, rp["max_depth"]))


def nodes_between(lo, hi, rp, margin=1.0):
    """absolute brick-joint positions (multiples of brick_pitch along the axis) strictly inside (lo, hi), at least `margin` u from both ends -> [(a, m)] with m the joint number"""
    bp = rp["brick_pitch"]
    m0, m1 = math.ceil((lo + margin) / bp), math.floor((hi - margin) / bp)
    return [(m * bp, m) for m in range(m0, m1 + 1)]


def displaced_polyline(P, d):
    """the base points of P pushed `d` u outward along their local normal (a conservative stand-in for the relief in fit_profile)"""
    Pn = np.asarray(P, float)
    centroid = np.array([0.5 * (Pn[:, 0].min() + Pn[:, 0].max()), 0.45 * Pn[:, 1].max()])
    n = _normals(Pn, centroid)
    out = Pn + n * d
    out[Pn[:, 1] <= 0.05] = Pn[Pn[:, 1] <= 0.05]            # floor vertices stay
    return out
