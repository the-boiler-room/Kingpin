"""kp_rust: heavily corroded gate bars (pure numpy; kp_maptools.rusted_bars uses it).

A 1999 gate bar is a smooth prism (pv_h: a 4 x 4 u triangular section, 5 bars per gate). The rusted bar is a LOFT of the same section along z, ring by ring, where
every vertex is scaled about the section centre and pushed out along the radial direction by a corrosion field:

    scale(z, u) = 1 - neck(z) - pits(z, u)            thinner, never below `min_scale`: necking along the bar, wet at the bottom, plus discrete pits
    offset(z, u) = scale bulges (<= max_bulge u beyond the nominal bar)           a few patches of rust scale that swell the bar
    flakes: thin plates standing off the surface, one edge lifted by <= max_bulge

`end_extend` (u, default 0) runs every bar on past its surveyed ends into the rims: the 1999 bars end in a slanted foot (the surveyed z0 / z1 are the nominal prism, the foot's tips
reach 1.3 u further and a gusset face hangs from them to the rim front face). A flat cap at the nominal end leaves a crack between the cap and that gusset (v6: 1 leak ray of 21600
at the end bars of G2); 2.5 u buries the tips in the bar. The section stays nominal at the new ends (pinned there).

Everything is deterministic (seed). `max_bulge` is the ONE number that sticks out of the old bar faces (the bars are collision): 0 builds a bar that is nowhere in
front of the 1999 bar. Pitfall 20 (kingpin-mapping): the bars sit between the frame rims; the ends of a bar are pinned to the nominal section where it meets them.
"""
import math

import numpy as np

import kp_relief as RL

DEFAULTS = {"neck_mean": 0.24, "neck_var": 0.16, "neck_bottom": 0.12, "pit_count": 9, "pit_depth": 0.22, "bulge_count": 5, "max_bulge": 1.0, "bulge_len": 7.0,
            "flake_count": 7, "flake_size": 4.0, "min_scale": 0.45, "step": 2.5, "edge_len": 1.5, "pin_len": 5.0, "seed": 1, "end_extend": 0.0}
KEYS = set(DEFAULTS) | {"note"}


class RustError(ValueError):
    pass


def params(d):
    p = dict(DEFAULTS)
    if d:
        bad = set(d) - KEYS
        if bad:
            raise RustError("corrosion: unknown keys %s (known: %s)" % (sorted(bad), sorted(KEYS)))
        p.update({k: v for k, v in d.items() if k != "note"})
    for k, v in p.items():
        if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v):
            raise RustError("corrosion.%s must be a number (got %r)" % (k, v))
    if not 0.05 <= p["min_scale"] <= 1.0:
        raise RustError("corrosion.min_scale must be in 0.05 .. 1 (got %s)" % p["min_scale"])
    if p["max_bulge"] < 0 or p["max_bulge"] > 3.0:
        raise RustError("corrosion.max_bulge must be 0 .. 3 u (got %s); the bars are collision, anything beyond 1 u needs the author's word" % p["max_bulge"])
    if not 0.0 <= p["end_extend"] <= 6.0:
        raise RustError("corrosion.end_extend must be 0 .. 6 u (got %s): how far each bar runs on into the rim past the surveyed ends" % p["end_extend"])
    if p["step"] < 0.5 or p["edge_len"] < 0.4:
        raise RustError("corrosion: step >= 0.5 u and edge_len >= 0.4 u (finer only multiplies the face count)")
    p["seed"] = int(p["seed"])
    return p


def vnoise(seed, a, b):
    """smooth 2D value noise in [0, 1] (cosine-interpolated lattice of deterministic hashes); a, b arrays of lattice coordinates"""
    a, b = np.asarray(a, float), np.asarray(b, float)
    ia, ib = np.floor(a).astype(np.int64), np.floor(b).astype(np.int64)
    fa, fb = a - ia, b - ib
    fa, fb = (1 - np.cos(np.pi * fa)) / 2, (1 - np.cos(np.pi * fb)) / 2

    def h(x, y):
        return np.vectorize(lambda p, q: RL.hash01(seed, int(p), int(q)))(x, y)
    return (h(ia, ib) * (1 - fa) * (1 - fb) + h(ia + 1, ib) * fa * (1 - fb) + h(ia, ib + 1) * (1 - fa) * fb + h(ia + 1, ib + 1) * fa * fb)


def section_ring(poly, edge_len):
    """closed polygon (K, 2) -> ring points (n, 2) along the perimeter: every polygon corner kept, edges split into parts of at most edge_len; the centre (area centroid)"""
    P = np.asarray(poly, float)
    out = []
    for i in range(len(P)):
        a, b = P[i], P[(i + 1) % len(P)]
        m = max(1, int(math.ceil(np.linalg.norm(b - a) / edge_len)))
        for k in range(m):
            out.append(a + (b - a) * k / m)
    ring = np.array(out)
    x, y = P[:, 0], P[:, 1]
    x2, y2 = np.roll(x, -1), np.roll(y, -1)
    cr = x * y2 - x2 * y
    A = cr.sum() / 2
    if abs(A) < 1e-9:
        c = P.mean(axis=0)
    else:
        c = np.array([((x + x2) * cr).sum(), ((y + y2) * cr).sum()]) / (6 * A)
    return ring, c


def _hull(points):
    pts = sorted({(round(float(x), 4), round(float(y), 4)) for x, y in points})
    if len(pts) <= 2:
        return np.array(pts)

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lo, up = [], []
    for p in pts:
        while len(lo) >= 2 and cross(lo[-2], lo[-1], p) <= 0:
            lo.pop()
        lo.append(p)
    for p in reversed(pts):
        while len(up) >= 2 and cross(up[-2], up[-1], p) <= 0:
            up.pop()
        up.append(p)
    return np.array(lo[:-1] + up[:-1])


def hull(points):
    return _hull(points)


def smoothstep(x):
    x = np.clip(x, 0, 1)
    return x * x * (3 - 2 * x)


def build_bar(section_poly, z0, z1, rc, bar_index=0, edge_len=None):
    """the rusted bar. section_poly (K, 2): the nominal cross-section in (axis coordinate, lateral); z0..z1 the bar's extent (rim to rim).
    -> {"stations": zs, "ring0": nominal ring (n,2), "centre": c, "rings": (m, n, 3 as (a, l, z))), "uv": ..., "flakes": [4 x (a,l,z) quads], "stats": {...}}"""
    seed = rc["seed"] * 131 + bar_index * 17 + 3
    ring0, c = section_ring(section_poly, edge_len or rc["edge_len"])
    n = len(ring0)
    L = z1 - z0
    m = max(4, int(round(L / rc["step"])))
    zs = np.linspace(z0, z1, m + 1)
    per = np.concatenate([[0], np.cumsum(np.hypot(*(np.roll(ring0, -1, axis=0) - ring0).T))])
    u = per[:-1] / per[-1]                                          # 0..1 round the perimeter
    Z, U = np.meshgrid(zs, u, indexing="ij")
    rng_h = lambda *k: RL.hash01(seed, *k)                          # noqa: E731
    # necking: long waves along the bar (a few per bar), heavier near the bottom (the wet end), a little variation round the section
    t = (Z - z0) / max(L, 1e-9)
    neck = rc["neck_mean"] + rc["neck_var"] * (2 * vnoise(seed + 1, Z / 17.0, U * 2.0) - 1) + rc["neck_bottom"] * (1 - t) ** 2 + 0.05 * (2 * vnoise(seed + 2, Z / 5.0, U * 5.0) - 1)
    # pits: discrete dips
    pit = np.zeros_like(Z)
    for k in range(int(rc["pit_count"])):
        zp, up = z0 + L * (0.08 + 0.84 * rng_h(10, k)), rng_h(11, k)
        rz, ru, dep = 2.0 + 3.0 * rng_h(12, k), 0.06 + 0.10 * rng_h(13, k), rc["pit_depth"] * (0.5 + 0.5 * rng_h(14, k))
        du = np.minimum(np.abs(U - up), 1 - np.abs(U - up))
        pit += dep * np.exp(-(((Z - zp) / rz) ** 2 + (du / ru) ** 2))
    scale = 1.0 - neck - pit
    scale = np.maximum(scale, rc["min_scale"])
    # scale bulges: plateaus of rust scale, beyond the nominal surface by at most max_bulge
    bulge = np.zeros_like(Z)
    for k in range(int(rc["bulge_count"])):
        zp, up = z0 + L * (0.1 + 0.8 * rng_h(20, k)), rng_h(21, k)
        rz, ru = rc["bulge_len"] * (0.6 + 0.8 * rng_h(22, k)), 0.10 + 0.14 * rng_h(23, k)
        h = rc["max_bulge"] * (0.45 + 0.55 * rng_h(24, k))
        du = np.minimum(np.abs(U - up), 1 - np.abs(U - up))
        bulge += h * np.exp(-(np.abs((Z - zp) / rz) ** 4 + np.abs(du / ru) ** 4))              # a flat-topped plate of scale
    bulge = np.minimum(bulge, rc["max_bulge"])
    pin = smoothstep(np.minimum(Z - z0, z1 - Z) / max(rc["pin_len"], 1e-6))                   # 0 at the rims (nominal section), 1 away from them
    scale = 1.0 - (1.0 - scale) * pin
    bulge = bulge * pin
    rel = ring0 - c
    rl = np.hypot(rel[:, 0], rel[:, 1])
    dirn = rel / np.maximum(rl, 1e-9)[:, None]
    A = c[0] + rel[None, :, 0] * scale[:, :] + dirn[None, :, 0] * bulge
    Lat = c[1] + rel[None, :, 1] * scale[:, :] + dirn[None, :, 1] * bulge
    rings = np.stack([A, Lat, np.broadcast_to(Z, A.shape)], axis=-1)
    # flakes: plates lifted off the surface (one edge up to max_bulge out), over 2 stations x 1 ring segment
    flakes = []
    for k in range(int(rc["flake_count"])):
        kz = int(2 + (m - 6) * rng_h(30, k)) if m > 8 else 2
        kj = int(n * rng_h(31, k))
        lift = rc["max_bulge"] * (0.35 + 0.65 * rng_h(32, k))
        span = max(1, int(round(rc["flake_size"] / max(rc["edge_len"], 0.5))))
        wid = max(1, span // 2)
        q = []
        for dz, dj, top in ((0, 0, False), (0, wid, False), (2, wid, True), (2, 0, True)):
            kk, jj = min(kz + dz, m), (kj + dj) % n
            if top:                                              # the free edge stands `lift` out from the NOMINAL surface (never more than max_bulge beyond it)
                q.append(np.array([c[0] + rel[jj, 0] + dirn[jj, 0] * lift, c[1] + rel[jj, 1] + dirn[jj, 1] * lift, zs[kk]]))
            else:                                                # the fixed edge lies on the corroded surface
                q.append(rings[kk, jj].copy())
        flakes.append(np.array(q))
    # stats against the nominal polygon
    nom = np.asarray(section_poly, float)

    def beyond(pts2):
        from_c = np.hypot(*(pts2 - c).T)
        # nominal radius along the same ray: intersect the ray with the polygon edges
        out = np.zeros(len(pts2))
        for i, p in enumerate(pts2):
            d = (p - c) / max(from_c[i], 1e-9)
            best = 0.0
            for j in range(len(nom)):
                a, b = nom[j], nom[(j + 1) % len(nom)]
                e = b - a
                den = d[0] * e[1] - d[1] * e[0]
                if abs(den) < 1e-12:
                    continue
                tt = ((a[0] - c[0]) * e[1] - (a[1] - c[1]) * e[0]) / den
                ss = ((a[0] - c[0]) * d[1] - (a[1] - c[1]) * d[0]) / den
                if tt > 0 and -1e-9 <= ss <= 1 + 1e-9:
                    best = max(best, tt)
            out[i] = from_c[i] - best
        return out
    sample = np.vstack([rings[::3].reshape(-1, 3)[:, :2]] + [f[:, :2] for f in flakes]) if len(flakes) else rings[::3].reshape(-1, 3)[:, :2]
    bo = beyond(sample)
    stats = {"stations": m + 1, "ring_points": n, "min_scale": float(scale.min()), "mean_scale": float(scale.mean()), "max_beyond_nominal": float(bo.max()),
             "share_beyond_nominal": float((bo > 0.02).mean()), "flakes": len(flakes)}
    return {"zs": zs, "ring0": ring0, "centre": c, "rings": rings, "u": u, "per": per, "flakes": flakes, "stats": stats}
