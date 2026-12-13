"""kp_maptools: one-call Blender helpers for designing and blocking out map overlays at the level of a sewer NETWORK (runs, junctions, chambers,
transitions). Built on kp_overlay.py (imported, never edited). Rules: the skill kingpin-mapping (section 1 overlay rules, section 4 pitfalls).

    import kp_overlay as kp, kp_maptools as mt
    kp.register(); mt.register()
    kp.open_reference(".../pv_h_ref.glb")
    run = mt.make_run(scene, (1000, 1472, -190), "x", a0=904, a1=1176)       # measure the old section, find shafts / side openings
    rep = mt.replace_run(scene, run, "brooklyn", "run_a", ends=("headwall", "headwall"))   # fit, build, keep-and-trim, hide, assign, check
    mt.check(scene, "run_a"); mt.views(scene, out_dir); mt.revert(scene, "run_a")

Design rules the helpers enforce (each one is a pitfall that cost a retry; see the skill, section 4):
  * Faces to replace are chosen by OVERLAP with the run box (never by centre) and always whole BSP faces (the engine hides whole faces).
  * Straddlers (faces that run past the box) are COPIED BEFORE they are hidden (the copy keeps its real materials) and trimmed with the box
    planes (bmesh bisect, the part outside the box is kept). No copy is made from a hidden face.
  * Floor faces are never hidden and no floor is modelled (no coplanar z-fighting). Profiles are open at the floor.
  * Hidden-face state is read and written with kp_overlay.marked_hidden (a boolean MASK) and hide_faces; the helpers never touch edit mode.
  * Every hidden face is given to a piece through `kp_hide_faces`; replace_run checks that 0 faces are unassigned (else it rolls back and raises).
  * Placement: floors on the plane, walls on it or up to 8 u behind it, never in front within reach, free out of reach. A profile that breaks
    them is REFUSED (fit_profile / replace_run raise KPError). "Reach" is geometric: what a player box (32 x 32 x 72, jump 46) can touch.
  * Renders (`views`) save and restore every setting they touch; tool brushes, lights and empties are hidden from the render.

  * bend_groin() builds a right-angle bend as a GROIN VAULT (two barrels of one profile mitred along the diagonal from the outer to the inner corner: walls and coves
    continuous round the outer corner, the groin an elliptical arris); make_bend() takes the node from the two runs; replace_run / bend_groin take `avoid` (the boxes
    of the other elements of a network) so the kept copies of 1999 faces never poke into a neighbour and the order of building does not matter.
  * leak_test / vault_test are the two tests of pitfall 16 as functions; views() takes any demo frame (demo12), free cameras, and 'check_<view>' placement colours.
  * BRICK RELIEF (kp_relief.py): a profile with a "relief" block (brooklyn_cove_relief) is cut into one row per brick course (2.5 u; the texgen unroll rule: course
    coordinate = absolute z on walls, arc length from the wall round the vault and down the cove) and into brick cells along the run (brick_pitch 128 / 14 u at absolute
    multiples), every vertex pushed BEHIND the profile by a deterministic 0 .. max_depth (0.8 u): walls and coves jitter per brick, the arch rings more (arch_depth_jitter)
    so the voussoir courses rotate against each other. Pinned (depth 0): the floor, every run end, the groin diagonal of a bend, shaft footprint edges. fit_profile adds
    max_depth to the profile's own depth behind the old plane (the 7.99 u cove + 0.8 u is refused: brooklyn_cove_relief has a 7.1 u cove). UVs: u = axial / 128, v = course / 80.
  * RUSTED BARS (kp_rust.py): survey_gate(scene, box, axis) measures the bars of a 1999 gate (rays through the frame: section, z extent, the whole BSP faces of each bar),
    rusted_bars(scene, gate, name, corrosion) hides those faces and builds corroded bars (necking, pits, scale bulges, flakes; corrosion.max_bulge = how far anything
    may stand in front of the 1999 bar, 0 = nowhere), rust_bleed(scene, run, a_gate) tags the stain area under a gate on the vault as its own material slot.
    kp_mapnet specs take "gates": [{name, axis, box, corrosion, bleed: [{run, a, reach, zmax, seed}]}].
  * brooklyn_cove: Brooklyn with circular coves (cove_bow 7.99 u behind the chamfer line, cove_arc) instead of the straight lower chamfers.
  Whole networks (runs + bends + hose + lamps from one json spec): kp_mapnet.py.

Profiles are FILES (the drawn section is the source of truth): <name>.json {name, kind, params, units, points [[y_offset, z_above_floor]...],
open_at_floor, source} + <name>.svg, in tools/blender/profiles/ (or any folder in PROFILE_DIRS / $KP_PROFILE_DIR). Geometry is built FROM them.

Limits (documented, enforced where possible): runs are straight and axis aligned (x or y); the old section must be constant along the run;
profiles must be vertically convex (a horizontal line crosses them in one interval); a shaft must lie inside the roof part of the profile;
junction() builds a basic T / L (see its docstring); bends are square right-angle L bends of one profile on both arms with no shaft over them. Everything marked INFERRED is unverified.
"""
import json
import math
import os
import re
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

try:
    import bpy
    import bmesh
    import mathutils
    import kp_overlay as kp
    HAVE_BPY = True
except ImportError:                       # drawing and profile helpers also work in plain python
    bpy = bmesh = mathutils = kp = None
    HAVE_BPY = False


class KPError(Exception):
    """a problem the author can fix; the message says how"""


if kp is not None:
    KPError = kp.KPError                  # noqa: F811  one error type for both modules

# ======================================================================================================================= constants
PAD = 0.5                        # box padding (lateral, top) so faces ON the old wall / roof planes count as overlapping
EPS = 0.01
import kp_rust as RU             # noqa: E402  rusted gate bars (pure numpy)
import kp_relief as RL           # noqa: E402  brick relief of the profile / run / bend builder (pure numpy)
import kp_overlay_rules as R      # noqa: E402  the placement numbers are shared with the checker (kp_overlay_check): one source, so the two cannot disagree

PLAYER_W, PLAYER_H, PLAYER_EYE = R.PLAYER_W, R.PLAYER_H, R.PLAYER_EYE
JUMP = R.JUMP
REACH_MARGIN = R.REACH_MARGIN    # a surface within this distance of a reachable player box counts as "within reach"
ON_PLANE = R.ON_PLANE            # |behind| <= this: on the old plane
MAX_BEHIND = R.MAX_BEHIND        # walls within reach may sit up to this far behind the old plane (rule of 2026-12-04)
FRONT_TOL = R.FRONT_TOL          # more than this in front of the old plane within reach: refused
M_PER_UNIT = 0.0238              # 0.42 units/cm (proportions report): 1 unit = 2.38 cm
PROFILE_DIRS = [os.path.join(HERE, "profiles")]
COLL_TOOLS = "KP Reference tool brushes"
COLL_HELP = "KP Maptools"
CLS_NAMES = ["free", "plane", "behind", "front", "far", "end", "warn"]
CLS_COLORS = {"free": (0.35, 0.55, 0.85, 1.0), "plane": (0.15, 0.7, 0.25, 1.0), "behind": (0.95, 0.65, 0.1, 1.0),
              "front": (0.85, 0.1, 0.1, 1.0), "far": (0.85, 0.1, 0.1, 1.0), "end": (0.6, 0.6, 0.6, 1.0), "warn": (0.6, 0.3, 0.8, 1.0)}
SEVERITY = {"free": 0, "plane": 1, "behind": 2, "warn": 2, "front": 3, "far": 3}


def _need_bpy():
    if not HAVE_BPY:
        raise KPError("this helper needs Blender (bpy)")


# ======================================================================================================================= 2D geometry (pure)
def _cross2(a, b):
    return a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]


def poly_signed_dist(poly, pts):
    """distance of pts (m, 2) to the closed polygon poly (n, 2): POSITIVE outside the polygon, NEGATIVE inside"""
    poly = np.asarray(poly, float)
    pts = np.asarray(pts, float).reshape(-1, 2)
    a = poly
    b = np.roll(poly, -1, axis=0)
    e = b - a
    ee = (e ** 2).sum(axis=1)
    ap = pts[:, None, :] - a[None, :, :]
    t = np.clip((ap * e[None]).sum(axis=2) / np.maximum(ee, 1e-12)[None], 0, 1)
    d = np.linalg.norm(ap - t[..., None] * e[None], axis=2).min(axis=1)
    inside = np.zeros(len(pts), bool)                     # even-odd crossing number (ray to +x)
    for i in range(len(poly)):
        y1, y2 = a[i, 1], b[i, 1]
        if y1 == y2:
            continue
        cond = (pts[:, 1] > min(y1, y2)) & (pts[:, 1] <= max(y1, y2))
        x = a[i, 0] + (pts[:, 1] - y1) * (b[i, 0] - a[i, 0]) / (y2 - y1)
        inside ^= cond & (pts[:, 0] < x)
    return np.where(inside, -d, d)


def poly_closest(poly, pts):
    """the point of the closed polygon's outline nearest to each of pts (m, 2)"""
    poly = np.asarray(poly, float)
    pts = np.asarray(pts, float).reshape(-1, 2)
    a, b = poly, np.roll(poly, -1, axis=0)
    e = b - a
    ee = (e ** 2).sum(axis=1)
    ap = pts[:, None, :] - a[None, :, :]
    t = np.clip((ap * e[None]).sum(axis=2) / np.maximum(ee, 1e-12)[None], 0, 1)
    cp = a[None] + t[..., None] * e[None]
    d = np.linalg.norm(pts[:, None, :] - cp, axis=2)
    return cp[np.arange(len(pts)), d.argmin(axis=1)]


def interval_at(poly, z, closed=True):
    """(lmin, lmax) of the polygon / polyline on the horizontal line at height z, None when it does not reach z. Horizontal edges at z count both ends"""
    p = np.asarray(poly, float)
    n = len(p)
    ls = []
    for i in range(n if closed else n - 1):
        a, b = p[i], p[(i + 1) % n]
        if a[1] == b[1]:
            if abs(a[1] - z) < 1e-9:
                ls += [a[0], b[0]]
        elif (a[1] - z) * (b[1] - z) <= 0:
            ls.append(a[0] + (z - a[1]) * (b[0] - a[0]) / (b[1] - a[1]))
    return (min(ls), max(ls)) if ls else None


def top_at(poly, l):
    """highest z of the closed polygon on the vertical line at lateral l (None when outside)"""
    p = np.asarray(poly, float)
    zs = []
    for i in range(len(p)):
        a, b = p[i], p[(i + 1) % len(p)]
        if a[0] == b[0]:
            if abs(a[0] - l) < 1e-9:
                zs += [a[1], b[1]]
        elif (a[0] - l) * (b[0] - l) <= 0:
            zs.append(a[1] + (l - a[0]) * (b[1] - a[1]) / (b[0] - a[0]))
    return max(zs) if zs else None


def resample(points, step=2.0):
    """points (n, 2) polyline -> (m, 2) with every vertex kept and no spacing above `step`; also returns the source segment index per sample"""
    p = np.asarray(points, float)
    out, seg = [p[0]], [0]
    for i in range(len(p) - 1):
        L = float(np.linalg.norm(p[i + 1] - p[i]))
        k = max(1, int(math.ceil(L / step)))
        for j in range(1, k + 1):
            out.append(p[i] + (p[i + 1] - p[i]) * (j / k))
            seg.append(i)
    return np.array(out), np.array(seg)


def reach_boxes(old_poly, jump=JUMP, step_l=2.0, step_z=4.0):
    """player boxes (lmin, zmin, lmax, zmax) that fit inside the old section polygon (relative coords: lateral from the centre, z above the floor),
    standing (jump 0) or with the bottom raised up to `jump`. The union is what the player can touch"""
    poly = np.asarray(old_poly, float)
    lmin, lmax = poly[:, 0].min(), poly[:, 0].max()
    hw = PLAYER_W / 2
    boxes = []
    zbs = np.arange(0.0, jump + 1e-6, step_z)
    for yc in np.arange(lmin + hw, lmax - hw + 1e-6, step_l):
        for zb in zbs:
            x0, x1, z0, z1 = yc - hw, yc + hw, zb, zb + PLAYER_H
            pts = np.array([(x0, z0), (x1, z0), (x1, z1), (x0, z1), (yc, z0), (yc, z1), (x0, (z0 + z1) / 2), (x1, (z0 + z1) / 2)])
            if (poly_signed_dist(poly, pts) > 0.01).any():
                continue
            if ((poly[:, 0] > x0 + 0.01) & (poly[:, 0] < x1 - 0.01) & (poly[:, 1] > z0 + 0.01) & (poly[:, 1] < z1 - 0.01)).any():
                continue
            boxes.append((x0, z0, x1, z1))
    return np.array(boxes, float).reshape(-1, 4)


def in_reach(boxes, pts, margin=REACH_MARGIN):
    pts = np.asarray(pts, float).reshape(-1, 2)
    if not len(boxes):
        return np.zeros(len(pts), bool)
    dx = np.maximum(np.maximum(boxes[None, :, 0] - pts[:, None, 0], pts[:, None, 0] - boxes[None, :, 2]), 0)
    dz = np.maximum(np.maximum(boxes[None, :, 1] - pts[:, None, 1], pts[:, None, 1] - boxes[None, :, 3]), 0)
    return (np.sqrt(dx ** 2 + dz ** 2).min(axis=1) <= margin)


def classify(old_poly, pts, boxes=None, strict=False):
    """class of each point (relative coords) against the old section: 'plane' | 'behind' | 'front' | 'far' | 'free'; also returns the signed distance
    (positive = behind the old plane) and the in-reach mask.
    REACH (INFERRED, rule proposed 2026-12-04). The player box is 32 x 32 x 72 and may jump (boxes: reach_boxes(poly, JUMP)). A new surface point is
    within reach when (a) it is within REACH_MARGIN of a box the player can occupy, or (b) the old surface nearest to it is touched by the player's BODY
    (the nearest old point is not above 72 and within REACH_MARGIN of a box): a wall 32 u behind a reachable old wall is within reach and is refused.
    Nothing above 72 + jump is in reach. `strict` also counts old surface above 72 that only a jumping head / box corner can touch (the upper chamfer):
    fit_profile reports what breaks only in strict mode as a WARNING (purple in the drawing)."""
    pts = np.asarray(pts, float).reshape(-1, 2)
    d = poly_signed_dist(old_poly, pts)
    boxes = reach_boxes(old_poly, JUMP) if boxes is None else boxes
    near = poly_closest(old_poly, pts)
    body = near[:, 1] <= (PLAYER_H + JUMP if strict else PLAYER_H)
    reach = (in_reach(boxes, pts) | (in_reach(boxes, near) & body)) & (pts[:, 1] <= PLAYER_H + JUMP)
    cls = []
    for di, r in zip(d, reach):
        if not r:
            cls.append("free")
        elif di < -FRONT_TOL:
            cls.append("front")
        elif di <= ON_PLANE:
            cls.append("plane")
        elif di <= MAX_BEHIND:
            cls.append("behind")
        else:
            cls.append("far")
    return cls, d, reach


# ======================================================================================================================= profiles (files)
def profile_dirs():
    d = list(PROFILE_DIRS)
    if os.environ.get("KP_PROFILE_DIR"):
        d.insert(0, os.environ["KP_PROFILE_DIR"])
    return d


def list_profiles():
    names = set()
    for d in profile_dirs():
        if os.path.isdir(d):
            names |= {f[:-5] for f in os.listdir(d) if f.endswith(".json")}
    return sorted(names)


def _arc(cx, cz, r, a0, a1, step=7.5):
    n = max(1, int(round(abs(a1 - a0) / step)))
    return [(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)), cz + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]


def _r(pts):
    return [[round(float(x), 3), round(float(z), 3)] for x, z in pts]


COVE_BOW = R.COVE_BOW  # 8 u bow trimmed by 0.01 so the float test of the 8 u rule passes (the fit reports max behind in reach 7.99 u)


def cove_arc(a, b, bow, n=12):
    """circular arc through the chamfer ends a (on the bed edge) and b (at the wall foot), bowed `bow` u BEHIND the chamfer line (towards the solid: lower
    and outwards, so the closed profile stays convex): radius R = (c^2 / 4 + bow^2) / (2 bow) for the chord c. Points from a to b, (lateral, z). The
    arc meets the bed and the wall at a shallow angle (about 10 degrees for the pv_h 28,0 -> 64,36 chamfer with a 7.99 bow: R 44.5 u). Right side (a, b with
    positive lateral); mirror for the left."""
    a, b = np.asarray(a, float), np.asarray(b, float)
    c = float(np.linalg.norm(b - a))
    if bow <= 0 or c < 1e-9:
        return [(float(a[0]), float(a[1])), (float(b[0]), float(b[1]))]
    R = (c * c / 4 + bow * bow) / (2 * bow)
    d = (b - a) / c
    nrm = np.array([d[1], -d[0]])                              # right-hand normal: towards the solid for a chamfer rising outwards (+l, +z)
    if nrm[0] < 0 or nrm[1] > 0:
        nrm = -nrm
    mid = (a + b) / 2
    ctr = mid - (R - bow) * nrm
    a0 = math.atan2(a[1] - ctr[1], a[0] - ctr[0])
    a1 = math.atan2(b[1] - ctr[1], b[0] - ctr[0])
    return [(float(ctr[0] + R * math.cos(a0 + (a1 - a0) * i / n)), float(ctr[1] + R * math.sin(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]


def _lower_edge(hw, cove, bow):
    """right-hand lower edge of a section: bed edge (hw - cove, 0) -> wall foot (hw, cove): the 45 degree chamfer, or the bowed cove when bow > 0"""
    if bow > 0:
        return cove_arc((hw - cove, 0.0), (hw, cove), bow)
    return [(hw - cove, 0.0), (hw, cove)]


def build_brooklyn(half_width=64.0, spring=92.0, cove=36.0, cove_bow=0.0):
    """Folwell 1910 Plate VI Fig 5 (Brooklyn standard): vertical walls + a semicircular brick arch (radius = half width, centred on the spring line).
    Defaults are fitted to the pv_h sewer (survey 2026-12-04: 128 wide, walls z 36..92 above the bed, 36 u 45-degree chamfers): the invert follows the old
    lower chamfers (cove 36) onto the 56 u bed, the walls stand on the old planes, the arch springs at 92 and rises to 156 (the old ceiling is 128).
    cove_bow > 0 replaces the straight lower chamfers by circular coves bowed that far behind them (see cove_arc; 'brooklyn_cove' uses COVE_BOW)"""
    hw = half_width
    right = _lower_edge(hw, cove, cove_bow)
    left = [(-x, z) for x, z in reversed(right)]
    pts = right + _arc(0, spring, hw, 0, 180) + left
    src = ("Folwell 1910 'Sewerage' Plate VI Fig 5 (Brooklyn standard section): vertical walls and a semicircular brick arch; dimensions "
           "fitted to the pv_h section (128 x 128, 36 u chamfers). ")
    if cove_bow > 0:
        src += ("The lower chamfers are replaced by circular coves through the chamfer ends, %.2f u behind the chamfer line (author's decision 2026-12-04; "
                "INFERRED shape, the 1999 chamfer stays dashed under it)." % cove_bow)
    else:
        src += "The floor coves follow the 1999 lower chamfers (INFERRED)."
    return dict(name="brooklyn_cove" if cove_bow > 0 else "brooklyn", kind="brooklyn_cove" if cove_bow > 0 else "brooklyn",
                params={"half_width": hw, "spring": spring, "cove": cove, **({"cove_bow": cove_bow} if cove_bow > 0 else {})}, source=src, points=_r(pts))


def build_brooklyn_cove(half_width=64.0, spring=92.0, cove=36.0, cove_bow=COVE_BOW):
    """Brooklyn with curved coves (cove_bow u behind the chamfer line, default 7.99): the profile of the pv_h pass"""
    return build_brooklyn(half_width, spring, cove, cove_bow)


def build_basket_handle(half_width=64.0, spring=92.0, rise=56.0, haunch_r=24.0, cove=36.0, cove_bow=0.0):
    """three-centred (basket-handle) arch on vertical walls. Haunch radius r centred (+-(hw - r), spring); crown radius R from tangency
    R = ((hw - r)^2 + f^2 - r^2) / (2 (f - r)) centred (0, spring + f - R). Default: 128 wide, 148 high on the pv_h walls (INFERRED proportions; Folwell Fig 126c style)"""
    hw, s, f, r = half_width, spring, rise, haunch_r
    R = ((hw - r) ** 2 + f ** 2 - r ** 2) / (2.0 * (f - r))
    cz = s + f - R
    hc = (hw - r, s)
    ang = math.degrees(math.atan2(hc[1] - cz, hc[0]))            # direction crown centre -> haunch centre = tangent direction
    right = _arc(hc[0], hc[1], r, 0, ang, 5.0)
    crown = _arc(0, cz, R, ang, 180 - ang, 7.5)
    left = _arc(-hc[0], hc[1], r, 180 - ang, 180, 5.0)
    low = _lower_edge(hw, cove, cove_bow)
    pts = low + right + crown[1:] + left[1:] + [(-x, z) for x, z in reversed(low)]
    return dict(name="basket_handle", kind="basket_handle", params={"half_width": hw, "spring": s, "rise": f, "haunch_r": r, "cove": cove, **({"cove_bow": cove_bow} if cove_bow > 0 else {})},
                source="three-centred (basket-handle) arch on vertical walls (Folwell Fig 126c family); proportions INFERRED.", points=_r(pts))


def build_rochester():
    """West Side Trunk Sewer, Rochester (Folwell Plate VI Figs 9/10): horseshoe about 8 ft 3 in wide x 9 ft high (as read from the scan, small print:
    VERIFY at full size) = 106 x 138 units at 12.8 u/ft. Crown semicircle r 53, near-vertical sides, rounded invert corners. Shape INFERRED."""
    hw = 53.0
    crown = _arc(0, 85, hw, 0, 180)
    pts = [(38, 0), (46, 8), (51, 20), (hw, 36)] + crown + [(-hw, 36), (-51, 20), (-46, 8), (-38, 0)]
    return dict(name="rochester", kind="rochester", params={"width": 106, "height": 138},
                source="Folwell 1910 Plate VI Figs 9/10 (Rochester West Side Trunk Sewer), 8'3\" x 9'0\" read from the scan; outline INFERRED.", points=_r(pts))


def build_egg(D=48.0):
    """Folwell p. 67 egg: H = 1.5 D, crown r = 0.5 D, side r = 1.5 D, invert r = 0.25 D. Cut at the invert/side tangent height 0.1 D (everything below is
    under the floor), so the floor is the chord of width 0.4 D. Default D 48 (KIT-SHEET E1: 48 x 72)"""
    cut = 0.1 * D
    right = [(0.2 * D, 0.1 * D)]
    # side arc: centre (-D, D) r 1.5 D from the invert tangent (0.2 D, 0.1 D) to the crown tangent (0.5 D, D)
    a0 = math.degrees(math.atan2(0.1 * D - D, 0.2 * D + D))
    right = _arc(-D, D, 1.5 * D, a0, 0.0, 6.0)
    crown = _arc(0, D, 0.5 * D, 0.0, 180.0, 7.5)[1:]
    left = [(-x, z) for x, z in reversed(right[:-1])]
    pts = [(x, z - cut) for x, z in right + crown + left]
    return dict(name="egg", kind="egg", params={"D": D, "cut": cut},
                source="Folwell 1910 'Sewerage' p. 67 Fig 2 (egg: H = 1.5D, crown r 0.5D, sides 1.5D, invert 0.25D); cut at 0.1 D above the invert.", points=_r(pts))


def build_box(width=128.0, height=96.0):
    """rectangular box (KIT-SHEET R1: 128 x 96); the floor edge is dropped on load"""
    hw = width / 2
    pts = [(hw, 0), (hw, height), (-hw, height), (-hw, 0)]
    return dict(name="box", kind="box", params={"width": width, "height": height},
                source="Brooklyn 10 ft x 6 ft 8 in box sewer (Folwell Fig 134e), KIT-SHEET R1 128 x 96.", points=_r(pts), open_at_floor=False)


def build_circle(R=64.0):
    """circular brick sewer (KIT-SHEET C1: 128 dia). Cut by the floor 0.2 R above the invert: the circle centre is 0.8 R above the floor"""
    c = 0.8 * R
    a = math.degrees(math.asin(-c / R))
    pts = _arc(0, c, R, a, 180 - a, 7.5)
    return dict(name="circle", kind="circle", params={"R": R, "centre_height": c},
                source="Cleveland Walworth 10 ft 3 in circular sewer (Folwell Fig 122b), KIT-SHEET C1 128 dia; cut by the floor.", points=_r(pts))


BUILDERS = {"brooklyn": build_brooklyn, "brooklyn_cove": build_brooklyn_cove, "basket_handle": build_basket_handle, "rochester": build_rochester, "egg": build_egg, "box": build_box,
            "circle": build_circle}


def _normalise_profile(d, src="profile"):
    for k in ("name", "points"):
        if k not in d:
            raise KPError("profile %s has no '%s'" % (src, k))
    p = np.asarray(d["points"], float)
    if p.ndim != 2 or p.shape[1] != 2 or len(p) < 3 or not np.isfinite(p).all():
        raise KPError("profile %s: points must be at least 3 [y_offset, z_above_floor] pairs" % src)
    if not bool(d.get("open_at_floor", True)):            # closed profile: drop the floor edge(s) (no floor is modelled: pitfall 4)
        n = len(p)
        dropped = [p[i, 1] <= 0.01 and p[(i + 1) % n, 1] <= 0.01 for i in range(n)]
        if all(dropped) or not any(dropped):
            raise KPError("profile %s is closed (open_at_floor false) but has no flat edge on the floor (z = 0) to drop; a path that starts and ends on "
                          "the floor is needed" % src)
        start = next(i for i in range(n) if dropped[(i - 1) % n] and not dropped[i])
        path = [start]
        while not dropped[path[-1]] and len(path) < n:
            path.append((path[-1] + 1) % n)
        p = p[path]
    out = dict(d)
    out["points"] = [(float(a), float(b)) for a, b in p]
    out["open_at_floor"] = True
    out["_path"] = src
    try:
        out["relief"] = RL.params(d.get("relief"))                 # None = smooth profile; else the block with its defaults filled in (fail early)
    except RL.ReliefError as e:
        raise KPError("profile %s: %s" % (src, e))
    _check_convex(out)
    return out


def _check_convex(prof):
    p = np.asarray(prof["points"], float)
    if p[:, 1].min() < -0.01:
        raise KPError("profile '%s' goes below the floor (z < 0): cut it at the floor (the floor stays the 1999 floor)" % prof["name"])
    top = int(np.argmax(p[:, 1]))
    a, b = p[:top + 1, 1], p[top:, 1]
    if (np.diff(a) < -1e-6).any() or (np.diff(b) > 1e-6).any():
        raise KPError("profile '%s' is not vertically convex (a horizontal line must cross it in one interval): split it into two profiles" % prof["name"])


def load_profile(profile):
    """a profile name (file in PROFILE_DIRS), a path to a .json, or a dict -> normalised dict (points tuples, open_at_floor True, floor edge dropped)"""
    if isinstance(profile, dict):
        return _normalise_profile(profile, profile.get("name", "dict"))
    cand = []
    if os.path.isfile(str(profile)):
        cand.append(str(profile))
    for d in profile_dirs():
        cand.append(os.path.join(d, str(profile) + ".json"))
    for c in cand:
        if os.path.isfile(c):
            with open(c) as f:
                return _normalise_profile(json.load(f), c)
    raise KPError("no profile '%s' (looked in %s; known: %s)" % (profile, profile_dirs(), list_profiles()))


def save_profile(raw, out_dir, old_section=None, svg=True):
    """write <name>.json (the polyline, as drawn) and <name>.svg (the drawing) into out_dir"""
    os.makedirs(out_dir, exist_ok=True)
    norm = _normalise_profile(dict(raw), raw.get("name", "profile"))
    d = {k: v for k, v in raw.items() if not k.startswith("_")}
    d.setdefault("units", "game units (1 unit = 2.38 cm); points are [y_offset from the centre line, z above the floor]")
    d.setdefault("open_at_floor", True)
    d["points"] = _r(d["points"])
    path = os.path.join(out_dir, d["name"] + ".json")
    with open(path, "w") as f:
        json.dump(d, f, indent=1)
    if svg:
        draw_section(norm, old_section, os.path.join(out_dir, d["name"] + ".svg"))
    return path


def write_builtin_profiles(out_dir=None):
    """(re)write the shipped profile drawings (JSON + SVG); the files are the source of truth afterwards"""
    out_dir = out_dir or PROFILE_DIRS[0]
    return [save_profile(fn(), out_dir) for fn in BUILDERS.values()]


def resized_profile(prof, **params):
    """rebuild a parametric profile with other parameters (kind from the file), e.g. resized_profile(p, D=40)"""
    k = prof.get("kind")
    if k not in BUILDERS:
        raise KPError("profile '%s' has no parametric builder (kind %r)" % (prof["name"], k))
    kw = {kk: vv for kk, vv in {**prof.get("params", {}), **params}.items() if kk in BUILDERS[k].__code__.co_varnames[:BUILDERS[k].__code__.co_argcount]}
    return _normalise_profile(BUILDERS[k](**kw), k)


# ======================================================================================================================= fit (placement rules)
def old_poly_rel(section):
    """the measured old section as a closed polygon relative to (centre lateral, floor z)"""
    c, f = section["center_l"], section["floor_z"]
    return np.array([(l - c, z - f) for l, z in section["polygon"]], float)


def fit_profile(profile, old_section, boxes=None):
    """place a profile on a measured old section (centred, floor on the plane) and test the placement rules. Never raises for a bad fit: the report
    says ok False and why. Report: {ok, violations [str], samples [(l, z)] relative, cls [...], dist [...], reach [...], stats}"""
    prof = load_profile(profile)
    poly = old_poly_rel(old_section)
    pts = np.asarray(prof["points"], float)
    samples, seg = resample(pts, 2.0)
    boxes = reach_boxes(poly) if boxes is None else boxes
    cls, d, reach = classify(poly, samples, boxes)
    cls_j, d_j, _ = classify(poly, samples, boxes, strict=True)             # strict reading: a jumping player too
    warn = [i for i in range(len(cls)) if cls_j[i] in ("front", "far") and cls[i] not in ("front", "far")]
    viol = []
    zmin = pts[:, 1].min()
    if abs(zmin) > ON_PLANE:
        viol.append("floor off plane: the profile's lowest point is %.1f u above the old floor (it must touch z = 0)" % zmin)
    if abs(pts[0, 1]) > ON_PLANE or abs(pts[-1, 1]) > ON_PLANE:
        viol.append("an end of the profile is %.1f / %.1f u above the floor: a profile open at the floor must end on it" % (pts[0, 1], pts[-1, 1]))
    front = [i for i, c in enumerate(cls) if c == "front"]
    far = [i for i, c in enumerate(cls) if c == "far"]
    if front:
        i = min(front, key=lambda k: d[k])
        viol.append("%d samples are IN FRONT of the old plane within reach (worst %.1f u at y %.0f, z %.0f): never allowed" % (len(front), -d[i], samples[i, 0], samples[i, 1]))
    if far:
        i = max(far, key=lambda k: d[k])
        viol.append("%d samples are more than %.0f u behind the old plane within reach (worst %.1f u at y %.0f, z %.0f)" % (len(far), MAX_BEHIND, d[i], samples[i, 0], samples[i, 1]))
    rp = prof.get("relief")
    max_behind_relief = None
    if rp:                                         # the relief pushes every vertex up to max_depth further BEHIND the profile: the sum must still obey the rules
        pts_r = RL.displaced_polyline(pts, rp["max_depth"])
        samples_r, _ = resample(pts_r, 2.0)
        cls_r, d_r, _ = classify(poly, samples_r, boxes)
        far_r = [i for i, c in enumerate(cls_r) if c == "far"]
        front_r = [i for i, c in enumerate(cls_r) if c == "front"]
        max_behind_relief = float(max([d_r[i] for i, c in enumerate(cls_r) if c in ("behind", "far")] or [0.0]))
        if far_r and not far:
            i = max(far_r, key=lambda k: d_r[k])
            viol.append("%d samples are more than %.0f u behind the old plane within reach once the relief (max_depth %.2f u) is added (worst %.1f u at y %.0f, z %.0f): "
                        "lower the profile's own depth or relief.max_depth" % (len(far_r), MAX_BEHIND, rp["max_depth"], d_r[i], samples_r[i, 0], samples_r[i, 1]))
        if front_r and not front:
            viol.append("%d samples are IN FRONT of the old plane within reach once the relief is added" % len(front_r))
    lo, hi = pts[:, 0].min(), pts[:, 0].max()
    stats = {"width": float(hi - lo), "height": float(pts[:, 1].max()), "old_width": float(poly[:, 0].max() - poly[:, 0].min()),
             "old_height": float(poly[:, 1].max()), "n_plane": cls.count("plane"), "n_behind": cls.count("behind"), "n_front": len(front),
             "n_far": len(far), "n_free": cls.count("free"), "n_jump_warnings": len(warn),
             "worst_jump_warning": float(max([abs(d_j[i]) for i in warn] or [0.0])), "max_behind_in_reach": float(max([d[i] for i, c in enumerate(cls) if c in ("behind", "far")] or [0.0])),
             "max_behind_with_relief": max_behind_relief}
    return {"ok": not viol, "violations": viol, "profile": prof["name"], "samples": samples, "seg": seg, "cls": cls, "dist": d, "reach": reach, "stats": stats, "warn": warn,
            "warnings": (["%d samples (worst %.1f u) break the rule only in the strict reading (reach 72 + jump %d, the upper chamfer touched by a jumping head): they are "
                          "more than 8 u behind the old plane where it can be touched; marks there cannot be snapped" % (len(warn), max(abs(d_j[i]) for i in warn), JUMP)] if warn else []),
            "old_poly": poly}


# ======================================================================================================================= SVG drawings (pure python)
def _offset_polygon(poly, dist):
    """closed polygon offset OUTWARD by dist (miter joins)"""
    p = np.asarray(poly, float)
    n = len(p)
    area = 0.5 * sum(p[i, 0] * p[(i + 1) % n, 1] - p[(i + 1) % n, 0] * p[i, 1] for i in range(n))
    sgn = -1.0 if area < 0 else 1.0                    # outward normal side by orientation
    out = []
    for i in range(n):
        a, b, c = p[i - 1], p[i], p[(i + 1) % n]
        d1 = (b - a) / max(np.linalg.norm(b - a), 1e-9)
        d2 = (c - b) / max(np.linalg.norm(c - b), 1e-9)
        n1 = sgn * np.array([d1[1], -d1[0]])
        n2 = sgn * np.array([d2[1], -d2[0]])
        m = n1 + n2
        out.append(b + dist * m / max(1 + float(n1 @ n2), 0.2))
    return np.array(out)


def _svg_path(pts, closed=False):
    s = "M" + " L".join("%.2f,%.2f" % (x, y) for x, y in pts)
    return s + (" Z" if closed else "")


def draw_section(profile, measured_old_section, out_svg, fit=None, title=None, px_per_unit=3.5):
    """architect's section, to scale: the existing 1999 section DASHED, the proposed profile SOLID (green on the old plane, amber up to 8 u behind, RED
    where a rule breaks, blue where it is out of reach and free), the player box 32 x 72 with the eye at 64, the 8-unit band behind the old walls, the
    reach line (72 + jump), a scale bar in units and metres. Works without an old section (profile alone). -> {svg, fit}"""
    prof = load_profile(profile)
    S = px_per_unit
    pts = np.asarray(prof["points"], float)
    old = None
    if measured_old_section is not None:
        old = old_poly_rel(measured_old_section) if "polygon" in measured_old_section else np.asarray(measured_old_section, float)
        if fit is None:
            sec = measured_old_section if "polygon" in measured_old_section else {"polygon": [(a, b) for a, b in old], "center_l": 0.0, "floor_z": 0.0}
            fit = fit_profile(prof, sec)
    allp = [pts] + ([old] if old is not None else [])
    lmin = min(a[:, 0].min() for a in allp) - 16
    lmax = max(a[:, 0].max() for a in allp) + 16
    zmin_, zmax_ = -22.0, max(a[:, 1].max() for a in allp) + 22
    dw = (lmax - lmin) * S
    W, H = max(dw, 760.0), (zmax_ - zmin_) * S + 70
    mx = lambda l: (l - lmin) * S + (W - dw) / 2        # noqa: E731
    mz = lambda z: 60 + (zmax_ - z) * S                 # noqa: E731
    tf = lambda a: [(mx(x), mz(z)) for x, z in a]       # noqa: E731
    o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%.0f" height="%.0f" viewBox="0 0 %.0f %.0f" font-family="Segoe UI, Arial, sans-serif">' % (W, H, W, H),
         '<rect width="100%" height="100%" fill="#fbfaf6"/>']
    # grid every 16 units
    for g in np.arange(math.ceil(lmin / 16) * 16, lmax, 16):
        o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#e6e2d8" stroke-width="%s"/>' % (mx(g), mz(zmax_), mx(g), mz(zmin_), 1.5 if g == 0 else 0.6))
    for g in np.arange(math.ceil(zmin_ / 16) * 16, zmax_, 16):
        o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#e6e2d8" stroke-width="0.6"/>' % (mx(lmin), mz(g), mx(lmax), mz(g)))
    o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#777" stroke-width="2"/>' % (mx(lmin), mz(0), mx(lmax), mz(0)))   # floor
    if old is not None:
        outer = _offset_polygon(old, MAX_BEHIND)
        o.append('<path d="%s %s" fill="#f2c14e" fill-opacity="0.35" fill-rule="evenodd" stroke="none"/>' % (_svg_path(tf(outer), True), _svg_path(tf(old), True)))
        o.append('<path d="%s" fill="none" stroke="#222" stroke-width="2" stroke-dasharray="9,5"/>' % _svg_path(tf(old), True))
    # player box
    hw = PLAYER_W / 2
    o.append('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" fill="#888" fill-opacity="0.28" stroke="#555" stroke-width="1"/>' % (mx(-hw), mz(PLAYER_H), PLAYER_W * S, PLAYER_H * S))
    o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#333" stroke-width="1.5"/><text x="%.1f" y="%.1f" font-size="11" fill="#333">eye 64</text>'
             % (mx(-hw), mz(PLAYER_EYE), mx(hw), mz(PLAYER_EYE), mx(hw) + 3, mz(PLAYER_EYE) + 4))
    # reach line
    rz = PLAYER_H + JUMP
    o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#a23" stroke-width="1" stroke-dasharray="2,4"/><text x="%.1f" y="%.1f" font-size="11" fill="#a23">reach 72 + jump %d = %d</text>'
             % (mx(lmin), mz(rz), mx(lmax), mz(rz), mx(lmin) + 3, mz(rz) - 3, JUMP, rz))
    # proposed profile
    if fit is not None:
        samples, cls = fit["samples"], fit["cls"]
        for i in range(len(samples) - 1):
            c = cls[i] if SEVERITY[cls[i]] >= SEVERITY[cls[i + 1]] else cls[i + 1]
            if c in ("free", "plane", "behind") and (i in fit.get("warn", ()) or i + 1 in fit.get("warn", ())):
                c = "warn"
            col = {"plane": "#2a9d3f", "behind": "#e09b0a", "front": "#d62828", "far": "#d62828", "free": "#1d4e89", "warn": "#8e44ad"}[c]
            wdt = 4 if c in ("front", "far") else 3
            o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="%s" stroke-width="%d" stroke-linecap="round"/>' % (mx(samples[i, 0]), mz(samples[i, 1]), mx(samples[i + 1, 0]), mz(samples[i + 1, 1]), col, wdt))
    else:
        o.append('<path d="%s" fill="none" stroke="#1d4e89" stroke-width="3"/>' % _svg_path(tf(pts)))
    o.append('<text x="10" y="20" font-size="15" font-weight="600" fill="#111">%s</text>' % (title or ("Section: %s" % prof["name"])))
    w, h = pts[:, 0].max() - pts[:, 0].min(), pts[:, 1].max()
    sub = "profile %.0f x %.0f u (%.2f x %.2f m)" % (w, h, w * M_PER_UNIT, h * M_PER_UNIT)
    if old is not None:
        sub += "   old section %.0f x %.0f u" % (old[:, 0].max() - old[:, 0].min(), old[:, 1].max())
    o.append('<text x="10" y="38" font-size="12" fill="#444">%s</text>' % sub)
    if fit is not None:
        if fit["ok"]:
            o.append('<text x="10" y="54" font-size="12" fill="#2a9d3f" font-weight="600">FITS: walls on the plane or up to %d u behind, floor on the plane%s</text>'
                     % (MAX_BEHIND, "; purple = strict reading only" if fit.get("warn") else ""))
        else:
            o.append('<text x="10" y="54" font-size="12" fill="#d62828" font-weight="600">REFUSED: %s</text>' % (fit["violations"][0].replace("&", "and").replace("<", "less than")[:100] + ("..." if len(fit["violations"][0]) > 100 else "")))
    o.append('<text x="10" y="%.0f" font-size="10" fill="#666">%s</text>' % (H - 6, (prof.get("source") or "")[:180].replace("&", "and")))
    # legend + scale bar
    lx, ly = W - 225, 20
    for k, (c, t) in enumerate([("#222", "old 1999 section (dashed)"), ("#2a9d3f", "new: on the old plane"), ("#e09b0a", "new: behind, up to 8 u"), ("#d62828", "RULE BROKEN"), ("#1d4e89", "new: out of reach (free)"), ("#8e44ad", "breaks the rule only for a jump"), ("#f2c14e", "8-unit band behind old walls")]):
        o.append('<rect x="%.0f" y="%.0f" width="14" height="6" fill="%s"/><text x="%.0f" y="%.0f" font-size="10" fill="#333">%s</text>' % (lx, ly + k * 13 - 6, c, lx + 20, ly + k * 13, t))
    bx, by = 10 + 0.0, H - 24
    o.append('<line x1="%.0f" y1="%.0f" x2="%.0f" y2="%.0f" stroke="#111" stroke-width="2"/>' % (bx, by, bx + 64 * S, by))
    for t in (0, 32, 64):
        o.append('<line x1="%.0f" y1="%.0f" x2="%.0f" y2="%.0f" stroke="#111" stroke-width="2"/>' % (bx + t * S, by - 4, bx + t * S, by + 4))
    o.append('<text x="%.0f" y="%.0f" font-size="10" fill="#111">0 - 32 - 64 u  (64 u = %.2f m)</text>' % (bx + 64 * S + 6, by + 4, 64 * M_PER_UNIT))
    o.append("</svg>")
    os.makedirs(os.path.dirname(os.path.abspath(out_svg)), exist_ok=True)
    with open(out_svg, "w", encoding="utf-8") as f:
        f.write("\n".join(o))
    return {"svg": out_svg, "fit": fit}


def draw_plan(runs, out_svg, route=None, title="Plan", px_per_unit=0.6, labels=True):
    """plan view of runs (dicts from make_run / find_run): each run a rectangle (old section width) along its axis, shafts as squares, side openings as
    ticks, floor z and name labelled; `route` = [(x, y), ...] drawn as a dashed line (e.g. the demo camera path). Scale bar in units and metres. -> path"""
    S = px_per_unit
    rects, items = [], []
    for r in runs:
        sec = r["section"]
        hw = (sec["right"] - sec["left"]) / 2
        c = sec["center_l"]
        a0, a1 = r["a0"], r["a1"]
        if r["axis"] == "x":
            rect = (a0, c - hw, a1, c + hw)
        else:
            rect = (c - hw, a0, c + hw, a1)
        rects.append(rect)
        items.append((r, rect))
    xs = [v for r in rects for v in (r[0], r[2])] + [p[0] for p in (route or [])]
    ys = [v for r in rects for v in (r[1], r[3])] + [p[1] for p in (route or [])]
    x0, x1, y0, y1 = min(xs) - 40, max(xs) + 40, min(ys) - 40, max(ys) + 60
    W, H = (x1 - x0) * S, (y1 - y0) * S + 40
    X = lambda x: (x - x0) * S                              # noqa: E731
    Y = lambda y: 30 + (y1 - y) * S                         # noqa: E731
    o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%.0f" height="%.0f" viewBox="0 0 %.0f %.0f" font-family="Segoe UI, Arial, sans-serif">' % (W, H, W, H),
         '<rect width="100%" height="100%" fill="#fbfaf6"/>', '<text x="10" y="18" font-size="15" font-weight="600">%s</text>' % title]
    for r, (ax0, ay0, ax1, ay1) in items:
        o.append('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" fill="#d9d4c5" stroke="#222" stroke-width="1.5"/>' % (X(ax0), Y(ay1), (ax1 - ax0) * S, (ay1 - ay0) * S))
        for sh in r.get("shafts", []):
            sx = (sh["a0"], sh["l0"], sh["a1"], sh["l1"]) if r["axis"] == "x" else (sh["l0"], sh["a0"], sh["l1"], sh["a1"])
            o.append('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" fill="#e9a" stroke="#a23" stroke-width="1.2"/>' % (X(sx[0]), Y(sx[3]), (sx[2] - sx[0]) * S, (sx[3] - sx[1]) * S))
        for op in r.get("side_openings", []):
            c = r["section"]["center_l"] + op["side"] * (r["section"]["right"] - r["section"]["left"]) / 2
            if r["axis"] == "x":
                o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#fbfaf6" stroke-width="3"/>' % (X(op["a0"]), Y(c), X(op["a1"]), Y(c)))
            else:
                o.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#fbfaf6" stroke-width="3"/>' % (X(c), Y(op["a0"]), X(c), Y(op["a1"])))
        if labels:
            o.append('<text x="%.1f" y="%.1f" font-size="11" fill="#111">%s (floor z %.0f, %.0f x %.0f u)</text>' % (X(ax0) + 3, Y(ay1) - 4, r.get("name", "run"), r["floor_z"], r["section"]["width"], r["section"]["height"]))
    if route:
        o.append('<path d="%s" fill="none" stroke="#1d4e89" stroke-width="1.5" stroke-dasharray="6,4"/>' % _svg_path([(X(x), Y(y)) for x, y in route]))
    bx, by = 10, H - 12
    o.append('<line x1="%.0f" y1="%.0f" x2="%.0f" y2="%.0f" stroke="#111" stroke-width="2"/><text x="%.0f" y="%.0f" font-size="10">100 u = %.2f m</text>' % (bx, by, bx + 100 * S, by, bx + 100 * S + 6, by + 4, 100 * M_PER_UNIT))
    o.append("</svg>")
    os.makedirs(os.path.dirname(os.path.abspath(out_svg)), exist_ok=True)
    with open(out_svg, "w", encoding="utf-8") as f:
        f.write("\n".join(o))
    return out_svg


# ======================================================================================================================= world geometry (numpy)
FRAME = {"x": (0, 1), "y": (1, 0), "z": (2, 0)}      # axis -> (index of the axial coordinate, index of the lateral coordinate) in (x, y, z)


def _frame(axis, runs_only=True):
    if axis not in FRAME or (runs_only and axis == "z"):
        raise KPError("axis must be 'x' or 'y' (straight, axis-aligned runs); got %r" % (axis,))
    return FRAME[axis]


def is_nodraw(obj):
    return surface_kind(obj) == "nodraw"


def surface_kind(obj):
    """'nodraw' | 'water' (warp surface: the water plane stays on its 1999 pass, it is never hidden or measured as a wall) | 'alpha' (alpha-clipped sprites:
    transparent end caps sprites/alfa_v1, bars, rails, grates: openings or dressing, not walls) | 'solid'"""
    k = obj.get("kingpin")
    if k is None:
        return "solid"
    k = kp.plain(k)
    sf = k.get("surface", {}) or {}
    flags = sf.get("flag_names", []) or []
    if "nodraw" in flags:
        return "nodraw"
    if sf.get("warp") or "warp" in flags:
        return "water"
    if "alpha" in flags or str(k.get("texture", "")) == "sprites/alfa_v1":
        return "alpha"
    return "solid"


def is_tool_brush(obj):
    """trigger / AI-boundary / clip brush exported as a visible box (pitfall 1): a bmodel whose entity is a trigger_* / ai_* / info_* / target_* or whose
    every primitive is nodraw, or a world object that is nodraw"""
    if obj.type != "MESH" or "kingpin" not in obj:
        return False
    k = kp.plain(obj["kingpin"])
    if int(k.get("model", 0)) == 0:
        return is_nodraw(obj)
    cn = str((k.get("entity") or {}).get("classname", ""))
    if cn.startswith(("trigger_", "ai_", "info_", "target_", "misc_ai", "func_areaportal", "func_clip", "path_")) or cn in ("func_group",):
        return True
    prims = k.get("primitives") or []
    return bool(prims) and all("nodraw" in (p.get("surface", {}).get("flag_names", [])) for p in prims)


class WorldGeo:
    """triangles of the VISIBLE 1999 world faces (model 0, not hidden) of the kinds in `kinds` (default only 'solid': water, alpha sprites such as the
    transparent end caps and nodraw faces are left out). Tool brushes, bmodels and overlay pieces are never in it.
    tri (n, 3, 3) world coordinates; fid / poly / obj_i per triangle; objs = object names. water_tri / alpha_tri hold the other two kinds (visible ones)"""

    def __init__(self, scene, include_hidden=False, kinds=("solid",)):
        _need_bpy()
        kp.need_reference(scene)
        tris, fids, polys, oi, objs = [], [], [], [], []
        water, alpha = [], []
        for obj in kp.ref_world_objects(scene):
            if not len(obj.data.polygons):
                continue
            kind = surface_kind(obj)
            if kind == "nodraw":
                continue
            me = obj.data
            me.calc_loop_triangles()
            nt = len(me.loop_triangles)
            if not nt:
                continue
            vi = np.empty(nt * 3, np.int32)
            me.loop_triangles.foreach_get("vertices", vi)
            pi = np.empty(nt, np.int32)
            me.loop_triangles.foreach_get("polygon_index", pi)
            co = np.empty(len(me.vertices) * 3, np.float32)
            me.vertices.foreach_get("co", co)
            mw = np.array(obj.matrix_world, np.float64)
            co = co.reshape(-1, 3).astype(np.float64) @ mw[:3, :3].T + mw[:3, 3]
            keep = np.ones(nt, bool) if include_hidden else ~kp.marked_hidden(obj)[pi]
            t3 = co[vi.reshape(-1, 3)][keep]
            if kind == "water":
                water.append(t3)
                continue
            if kind == "alpha" and "alpha" not in kinds:
                alpha.append(t3)
                continue
            if kind not in kinds and kind != "alpha":
                continue
            ids = kp.poly_face_ids(me)[pi]
            tris.append(t3)
            fids.append(ids[keep])
            polys.append(pi[keep])
            oi.append(np.full(int(keep.sum()), len(objs), np.int32))
            objs.append(obj.name)
        if not tris:
            raise KPError("the reference has no visible world faces")
        self.tri = np.concatenate(tris)
        self.fid = np.concatenate(fids)
        self.poly = np.concatenate(polys)
        self.obj_i = np.concatenate(oi)
        self.objs = objs
        self.mn = self.tri.min(axis=1)
        self.mx = self.tri.max(axis=1)
        self.water_tri = np.concatenate(water) if water else np.zeros((0, 3, 3))
        self.alpha_tri = np.concatenate(alpha) if alpha else np.zeros((0, 3, 3))


def _slice(tri, axis_i, lat_i, a, sec_i=2):
    """cross-section segments of triangles (n, 3, 3) with the plane coordinate[axis_i] = a -> (S, 2, 2) in (lateral, second coordinate = z for x / y
    sections); coplanar triangles skipped"""
    A = tri[:, :, axis_i] - a
    sel = (A.min(axis=1) <= 0) & (A.max(axis=1) >= 0) & (np.abs(A).max(axis=1) > EPS)
    tr, Ak = tri[sel], A[sel]
    if not len(tr):
        return np.zeros((0, 2, 2))
    up = Ak >= 0
    pts = np.zeros((len(tr), 3, 2))
    cross = np.zeros((len(tr), 3), bool)
    for e, (i, j) in enumerate(((0, 1), (1, 2), (2, 0))):
        c = up[:, i] != up[:, j]
        t = np.where(c, Ak[:, i] / np.where(c, Ak[:, i] - Ak[:, j], 1.0), 0.0)
        P = tr[:, i, :] + t[:, None] * (tr[:, j, :] - tr[:, i, :])
        pts[:, e, 0] = P[:, lat_i]
        pts[:, e, 1] = P[:, sec_i]
        cross[:, e] = c
    first = np.argmax(cross, axis=1)
    last = 2 - np.argmax(cross[:, ::-1], axis=1)
    ok = cross.sum(axis=1) >= 2
    idx = np.arange(len(tr))
    seg = np.stack([pts[idx, first], pts[idx, last]], axis=1)
    return seg[ok]


def _ray_segments(o, dirs, segs):
    """first hit of rays (origin o (2,), dirs (R, 2)) with segments (S, 2, 2): -> (t (R,), seg index (R,)); t = inf when none"""
    if not len(segs):
        return np.full(len(dirs), np.inf), np.full(len(dirs), -1)
    p = segs[:, 0, :]
    e = segs[:, 1, :] - segs[:, 0, :]
    po = p - o
    den = dirs[:, None, 0] * e[None, :, 1] - dirs[:, None, 1] * e[None, :, 0]
    with np.errstate(divide="ignore", invalid="ignore"):
        t = (po[None, :, 0] * e[None, :, 1] - po[None, :, 1] * e[None, :, 0]) / den
        u = (po[None, :, 0] * dirs[:, None, 1] - po[None, :, 1] * dirs[:, None, 0]) / den
    ok = (np.abs(den) > 1e-12) & (t > 1e-6) & (u >= -1e-7) & (u <= 1 + 1e-7)
    t = np.where(ok, t, np.inf)
    k = np.argmin(t, axis=1)
    return t[np.arange(len(dirs)), k], np.where(np.isfinite(t[np.arange(len(dirs)), k]), k, -1)


def _line_of(seg):
    """(angle in [0, 180) degrees, offset) of the infinite line through a segment, normal form"""
    e = seg[1] - seg[0]
    L = np.linalg.norm(e)
    n = np.array([-e[1], e[0]]) / max(L, 1e-12)
    if n[0] < -1e-9 or (abs(n[0]) <= 1e-9 and n[1] < 0):
        n = -n
    return math.degrees(math.atan2(n[1], n[0])), float(n @ seg[0]), n


def measure_section(scene, point, axis, geo=None, rays=360, max_dist=2048.0):
    """cross-section of the 1999 space at `point` (x, y, z) perpendicular to `axis` ('x' | 'y'): rays in the section plane against the visible world faces
    (tool brushes, hidden faces and overlay pieces are not in the geometry). Polygon corners are exact (intersections of the hit planes).
    -> {polygon [(lateral, z)], floor_z, ceil_z, center_l, left, right, width, height, edges, chamfers, openings, a, point, axis, n_hits}"""
    geo = geo or WorldGeo(scene)
    ia, il = _frame(axis, runs_only=False)
    iz = 1 if axis == "z" else 2                      # axis 'z' = a horizontal section (x, y): used for shaft footprints
    a, l0, z0 = float(point[ia]), float(point[il]), float(point[iz])
    segs = _slice(geo.tri, ia, il, a, iz)
    if len(segs):
        near = (np.abs(segs[:, :, 0] - l0).min(axis=1) < max_dist)
        segs = segs[near]
    ang = np.radians(np.arange(rays) * (360.0 / rays))
    dirs = np.stack([np.cos(ang), np.sin(ang)], axis=1)
    t, si = _ray_segments(np.array([l0, z0]), dirs, segs)
    hit = np.isfinite(t)
    if hit.sum() < rays * 0.5:
        raise KPError("point (%.0f, %.0f, %.0f) is not inside a closed section: only %d of %d rays hit a face (is it in the air of the run, with %s the run axis?)"
                      % (point[0], point[1], point[2], hit.sum(), rays, axis))
    # group consecutive hits into planes
    runs = []        # each: dict(n, d, first_pt, last_pt, line)
    prev_key = None
    for k in range(rays):
        if not hit[k]:
            runs.append(None)
            prev_key = None
            continue
        seg = segs[si[k]]
        ang_l, off, n = _line_of(seg)
        P = np.array([l0, z0]) + dirs[k] * t[k]
        if runs and runs[-1] is not None and prev_key is not None and abs(ang_l - prev_key[0]) < 0.6 and abs(off - prev_key[1]) < 0.4:
            runs[-1]["last"] = P
            runs[-1]["n"] += 1
        else:
            runs.append({"ang": ang_l, "off": off, "nrm": n, "first": P, "last": P, "n": 1})
        prev_key = (ang_l, off)
    # wrap: the last run continues into the first when it is the same plane
    if len(runs) > 1 and runs[0] is not None and runs[-1] is not None and abs(runs[0]["ang"] - runs[-1]["ang"]) < 0.6 and abs(runs[0]["off"] - runs[-1]["off"]) < 0.4:
        runs[0]["first"] = runs[-1]["first"]
        runs[0]["n"] += runs[-1]["n"]
        runs.pop()
    # rotate so the list starts after a break (None) when there is one
    if None in runs:
        i = runs.index(None)
        runs = runs[i + 1:] + runs[:i + 1]
    verts, openings = [], []
    seq = [r for r in runs]
    # build the vertex loop: for consecutive planes, the corner when it is near the hits, else a gap (opening)
    prev = None
    first_run = None
    gap_pending = False
    loop = []
    for r in seq:
        if r is None:
            gap_pending = True
            continue
        if prev is None:
            first_run = r
        else:
            loop.append((prev, r, gap_pending))
        gap_pending = False
        prev = r
    closing = (prev, first_run, gap_pending or (seq[0] is None))
    if prev is not None:
        loop.append(closing)
    for ra, rb, gap in loop:
        X = None
        na, nb = ra["nrm"], rb["nrm"]
        det = na[0] * nb[1] - na[1] * nb[0]
        if abs(det) > 0.02:
            X = np.array([(ra["off"] * nb[1] - rb["off"] * na[1]) / det, (na[0] * rb["off"] - nb[0] * ra["off"]) / det])
        near = X is not None and np.linalg.norm(X - ra["last"]) <= 8.0 and np.linalg.norm(X - rb["first"]) <= 8.0
        if near and not gap:
            verts.append(X)
        else:
            verts.append(ra["last"])
            if np.linalg.norm(rb["first"] - ra["last"]) > 0.5:
                verts.append(rb["first"])
            if np.linalg.norm(rb["first"] - ra["last"]) > 6.0:
                mid = (ra["last"] + rb["first"]) / 2
                v = mid - np.array([l0, z0])
                kind = ("right" if v[0] > 0 else "left") if abs(v[0]) >= abs(v[1]) else ("up" if v[1] > 0 else "down")
                openings.append({"kind": kind, "from": [round(float(ra["last"][0]), 2), round(float(ra["last"][1]), 2)],
                                 "to": [round(float(rb["first"][0]), 2), round(float(rb["first"][1]), 2)]})
    poly = np.array(verts)
    # drop duplicate consecutive vertices
    keep = [0]
    for i in range(1, len(poly)):
        if np.linalg.norm(poly[i] - poly[keep[-1]]) > 0.25:
            keep.append(i)
    poly = poly[keep]
    if len(poly) >= 2 and np.linalg.norm(poly[0] - poly[-1]) <= 0.25:
        poly = poly[:-1]
    if len(poly) < 3:
        raise KPError("measured section has fewer than 3 corners at %s" % (tuple(point),))
    lmin, lmax = float(poly[:, 0].min()), float(poly[:, 0].max())
    floor_z, ceil_z = float(poly[:, 1].min()), float(poly[:, 1].max())
    edges, chamfers = [], []
    for i in range(len(poly)):
        p, q = poly[i], poly[(i + 1) % len(poly)]
        dl, dz = q[0] - p[0], q[1] - p[1]
        kind = "wall" if abs(dl) < 0.5 else ("flat" if abs(dz) < 0.5 else "chamfer")
        edges.append({"from": [round(float(p[0]), 2), round(float(p[1]), 2)], "to": [round(float(q[0]), 2), round(float(q[1]), 2)], "kind": kind})
        if kind == "chamfer":
            chamfers.append({"from": edges[-1]["from"], "to": edges[-1]["to"], "dl": round(float(abs(dl)), 2), "dz": round(float(abs(dz)), 2)})
    water_z = None
    if len(geo.water_tri) and axis != "z":
        wt = geo.water_tri
        sel = (wt[:, :, 2].max(axis=1) - wt[:, :, 2].min(axis=1) < 0.01)
        wt = wt[sel]
        px = np.array([point[0]], float)
        py = np.array([point[1]], float)
        zz = _vertical_hits(wt, px, py, np.array([floor_z - 1.0]))[0]
        if np.isfinite(zz) and zz < ceil_z:
            water_z = float(zz)
    return {"polygon": [(float(a_), float(b_)) for a_, b_ in poly], "water_z": water_z, "floor_z": floor_z, "ceil_z": ceil_z, "center_l": (lmin + lmax) / 2, "left": lmin, "right": lmax,
            "width": lmax - lmin, "height": ceil_z - floor_z, "edges": edges, "chamfers": chamfers, "openings": openings, "a": a, "axis": axis,
            "point": [float(point[0]), float(point[1]), float(point[2])], "n_hits": int(hit.sum())}


SIG_FRACS = (0.25, 0.5, 0.75)


def _heights(sec):
    return [sec["height"] * f for f in SIG_FRACS]


def _signature(sec, heights):
    """floor z, ceiling z and the wall positions (left, right) at fixed heights above the floor"""
    poly = old_poly_rel({**sec, "center_l": 0.0})
    ch = [sec["floor_z"], sec["ceil_z"]]
    for h in heights:
        iv = interval_at(poly, h)
        ch += list(iv) if iv else [np.nan, np.nan]
    return np.array(ch)


def _consistent(ref, sig, tol=2.0, allow=3):
    """the section `sig` is the reference section: floor equal, ceiling not LOWER (a higher one is a shaft), at most `allow` of the 6 wall positions off
    (a door in one wall changes up to 3)"""
    if not abs(ref[0] - sig[0]) <= tol:
        return False
    if not sig[1] >= ref[1] - tol:
        return False
    return int((~(np.abs(ref[2:] - sig[2:]) <= tol)).sum()) <= allow


def _wall_openings(ref_sec, sec, step_h=8.0, dev=6.0):
    """per side, the heights where this section's wall is more than `dev` further out than the reference section's (a door / recess / arch in the wall)"""
    ref = old_poly_rel({**ref_sec, "center_l": 0.0})
    cur = old_poly_rel({**sec, "center_l": 0.0})
    out = {-1: [], 1: []}
    for h in np.arange(step_h / 2, ref_sec["height"] - 2, step_h):
        r, c = interval_at(ref, h), interval_at(cur, h)
        if r is None or c is None:
            continue
        if c[0] < r[0] - dev:
            out[-1].append(h)
        if c[1] > r[1] + dev:
            out[1].append(h)
    return {s: (min(v) + ref_sec["floor_z"], max(v) + ref_sec["floor_z"]) for s, v in out.items() if v}


def find_run(scene, start, axis, step=8.0, limit=1500.0, geo=None):
    """extent of the constant-section run through `start` (a point in the air, x, y, z) along `axis`: samples the section every `step` units both ways,
    a sample is part of the run when its floor, ceiling (not lower) and wall positions at 25 / 50 / 75 % height match the start section (a door in one wall
    or a shaft in the roof does not end a run; a change of the whole section does). The boundary is refined to 1 unit. Side openings (doors, recesses:
    wall further out than 6 u) and shafts (roof openings, found by rays up) are reported.
    -> run dict {name, axis, a0, a1, lat, floor_z, ceil_z, section, shafts, side_openings, start}. Use make_run() to also set the extent by hand."""
    geo = geo or WorldGeo(scene)
    ia, il = _frame(axis)
    sec0 = measure_section(scene, start, axis, geo)
    hts = _heights(sec0)
    sig0 = _signature(sec0, hts)
    p0 = np.array(start, float)

    def probe(a):
        p = p0.copy()
        p[ia] = a
        try:
            s = measure_section(scene, p, axis, geo)
        except KPError:
            return False, None
        return _consistent(sig0, _signature(s, hts)), s

    ends, samples = [], [(float(start[ia]), sec0)]
    for sgn in (-1, 1):
        last_ok = a = float(start[ia])
        bad = None
        while abs(a - float(start[ia])) < limit:
            a += sgn * step
            good, s = probe(a)
            if not good:
                bad = a
                break
            last_ok = a
            samples.append((a, s))
        if bad is not None:
            lo, hi = last_ok, bad
            while abs(hi - lo) > 1.0:
                m = (lo + hi) / 2
                if probe(m)[0]:
                    lo = m
                else:
                    hi = m
            last_ok = lo
        ends.append(last_ok)
    samples.sort(key=lambda x: x[0])
    run = {"name": "run", "axis": axis, "a0": float(min(ends)), "a1": float(max(ends)), "lat": sec0["center_l"], "floor_z": sec0["floor_z"], "ceil_z": sec0["ceil_z"],
           "section": sec0, "start": [float(v) for v in start]}
    ops = []
    for a, s in samples:
        w = _wall_openings(sec0, s)
        ops.append((a, [{"kind": "left" if side < 0 else "right", "from": [0, z0], "to": [0, z1]} for side, (z0, z1) in w.items()]))
    run["side_openings"] = _group_openings(ops, step)
    run["shafts"] = find_shafts(scene, run, geo)
    return run


def _group_openings(samples, step):
    """samples [(a, [opening dict])] -> merged side openings [{side (-1 left, +1 right), a0, a1, z0, z1}]"""
    out = []
    open_now = {}
    for a, ops in samples:
        for op in ops:
            side = -1 if op["kind"] == "left" else 1
            z0, z1 = sorted([op["from"][1], op["to"][1]])
            cur = open_now.get(side)
            if cur and a - cur["a1"] <= step * 1.5:
                cur["a1"] = a
                cur["z0"], cur["z1"] = min(cur["z0"], z0), max(cur["z1"], z1)
            else:
                if cur:
                    out.append(cur)
                open_now[side] = {"side": side, "a0": a, "a1": a, "z0": z0, "z1": z1}
    out += list(open_now.values())
    return sorted(out, key=lambda o: (o["a0"], o["side"]))


def _vertical_hits(tri, px, py, z0):
    with np.errstate(all="ignore"):
        return _vertical_hits_(tri, px, py, z0)


def _vertical_hits_(tri, px, py, z0):
    """first z above z0 of vertical rays at (px, py) (m,) against triangles (n, 3, 3): -> (m,) z or inf"""
    out = np.full(len(px), np.inf)
    if not len(tri):
        return out
    ax, ay = tri[:, 0, 0], tri[:, 0, 1]
    bx, by = tri[:, 1, 0], tri[:, 1, 1]
    cx, cy = tri[:, 2, 0], tri[:, 2, 1]
    det = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay)
    good = np.abs(det) > 1e-9
    for s in range(0, len(px), 256):
        X = px[s:s + 256, None]
        Y = py[s:s + 256, None]
        with np.errstate(divide="ignore", invalid="ignore"):
            w0 = ((bx - X) * (cy - Y) - (cx - X) * (by - Y)) / det
            w1 = ((cx - X) * (ay - Y) - (ax - X) * (cy - Y)) / det
            w2 = 1.0 - w0 - w1
        inside = good & (w0 >= -1e-7) & (w1 >= -1e-7) & (w2 >= -1e-7)
        z = w0 * tri[:, 0, 2] + w1 * tri[:, 1, 2] + w2 * tri[:, 2, 2]
        z = np.where(inside & (z > z0[s:s + 256, None] + 1e-4), z, np.inf)
        out[s:s + 256] = z.min(axis=1)
    return out


def find_shafts(scene, run, geo=None, cell=4.0, min_rise=6.0):
    """vertical openings in the roof of a run (manhole shafts): rays UP from inside the air (40 % of the section height) on a grid; a cell is a shaft cell
    when the ray passes the old ceiling by more than `min_rise` before it hits a face (a lowered collar or a recess in a wall is not a shaft). Edges are
    refined to 1/32 u by bisection. -> [{a0, a1, l0, l1, z_top}] (axial / lateral world coordinates, z_top = highest face hit)"""
    geo = geo or WorldGeo(scene)
    ia, il = _frame(run["axis"])
    sec = run["section"]
    poly = np.array(sec["polygon"], float)
    a0, a1 = run["a0"], run["a1"]
    z0 = sec["floor_z"] + 0.4 * sec["height"]
    zc = sec["ceil_z"]
    sel = (geo.mx[:, ia] >= a0 - 1) & (geo.mn[:, ia] <= a1 + 1) & (geo.mx[:, il] >= sec["left"] - 1) & (geo.mn[:, il] <= sec["right"] + 1) & (geo.mx[:, 2] > z0)
    tri = geo.tri[sel]
    iv = interval_at(poly, z0)
    avals = np.arange(a0 + cell / 2, a1, cell)
    lvals = np.arange(iv[0] + cell / 2, iv[1], cell)

    def cast(avs, lvs):
        px = np.array([a if ia == 0 else l for a, l in zip(avs, lvs)], float)
        py = np.array([l if ia == 0 else a for a, l in zip(avs, lvs)], float)
        return _vertical_hits(tri, px, py, np.full(len(px), z0))

    cells = [(a, l) for a in avals for l in lvals]
    hit = cast([c[0] for c in cells], [c[1] for c in cells])
    open_ = {(round(c[0], 3), round(c[1], 3)): bool(h > zc + min_rise) for c, h in zip(cells, hit)}
    zhit = {(round(c[0], 3), round(c[1], 3)): float(h) for c, h in zip(cells, hit)}
    seen, shafts = set(), []
    for k in list(open_):
        if not open_[k] or k in seen:
            continue
        stack, comp = [k], []
        seen.add(k)
        while stack:
            c = stack.pop()
            comp.append(c)
            for da, dl in ((cell, 0), (-cell, 0), (0, cell), (0, -cell)):
                n = (round(c[0] + da, 3), round(c[1] + dl, 3))
                if open_.get(n) and n not in seen:
                    seen.add(n)
                    stack.append(n)
        ca, cl = [c[0] for c in comp], [c[1] for c in comp]
        top = max([zhit[c] for c in comp if np.isfinite(zhit[c])] or [zc])
        if len(geo.alpha_tri):             # a transparent cap seals the shaft top (sprites/alfa_v1): its height is the shaft top
            cx = np.array([(c[0] if ia == 0 else c[1]) for c in comp[:1]])
            cy = np.array([(c[1] if ia == 0 else c[0]) for c in comp[:1]])
            zc_ = _vertical_hits(geo.alpha_tri, cx, cy, np.array([z0]))[0]
            if np.isfinite(zc_):
                top = max(top, float(zc_)) if not np.isfinite(top) or top < zc_ else top
        shafts.append({"a0": min(ca), "a1": max(ca), "l0": min(cl), "l1": max(cl), "z_top": float(top)})

    def is_open(a, l):
        return bool(cast([a], [l])[0] > zc + min_rise)

    for s in shafts:
        am, lm = (s["a0"] + s["a1"]) / 2, (s["l0"] + s["l1"]) / 2
        for key, fn, step_dir in (("a0", lambda v: is_open(v, lm), -1), ("a1", lambda v: is_open(v, lm), 1), ("l0", lambda v: is_open(am, v), -1), ("l1", lambda v: is_open(am, v), 1)):
            inner = s[key]
            lo, hi = inner, inner + step_dir * cell          # the neighbouring cell centre is closed (or outside the section)
            if fn(hi):
                continue
            for _ in range(9):
                m = (lo + hi) / 2
                if fn(m):
                    lo = m
                else:
                    hi = m
            s[key] = float(lo)
        for k in ("a0", "a1", "l0", "l1"):
            s[k] = float(round(s[k], 2))
        s["poly"] = _shaft_footprint(scene, run, s, geo)
    return sorted(shafts, key=lambda s: s["a0"])


def _shaft_footprint(scene, run, s, geo):
    """exact footprint of a shaft (octagons, round shafts): a horizontal section 20 u above the old ceiling at the shaft centre -> [(axial, lateral)]; None
    when it cannot be measured or does not match the found rectangle"""
    ia, il = _frame(run["axis"])
    pt = [0.0, 0.0, run["section"]["ceil_z"] + 20.0]
    pt[ia], pt[il] = (s["a0"] + s["a1"]) / 2, (s["l0"] + s["l1"]) / 2
    try:
        fs = measure_section(scene, pt, "z", geo)
    except KPError:
        return None
    poly = [((p[0], p[1]) if ia == 0 else (p[1], p[0])) for p in fs["polygon"]]
    pa, pl_ = [p[0] for p in poly], [p[1] for p in poly]
    if abs(min(pa) - s["a0"]) > 2 or abs(max(pa) - s["a1"]) > 2 or abs(min(pl_) - s["l0"]) > 2 or abs(max(pl_) - s["l1"]) > 2:
        return None
    return [(float(a), float(l)) for a, l in poly]


def make_run(scene, point, axis, a0=None, a1=None, name="run", geo=None):
    """run through `point`: find_run, then override the extent with a0 / a1 (axial world coordinates) when given. The section is the one measured at
    `point` and must stay constant over the extent (checked)"""
    geo = geo or WorldGeo(scene)
    run = find_run(scene, point, axis, geo=geo)
    run["name"] = name
    if a0 is not None or a1 is not None:
        n0, n1 = (run["a0"] if a0 is None else float(a0)), (run["a1"] if a1 is None else float(a1))
        if n1 <= n0:
            raise KPError("run extent is empty (a0 %.1f >= a1 %.1f)" % (n0, n1))
        if n0 < run["a0"] - 1.0 or n1 > run["a1"] + 1.0:
            raise KPError("the section is not constant over %.0f .. %.0f: the constant run is %.0f .. %.0f" % (n0, n1, run["a0"], run["a1"]))
        run["a0"], run["a1"] = n0, n1
        run["shafts"] = [dict(s, a0=max(s["a0"], n0), a1=min(s["a1"], n1), clipped_a0=s["a0"] < n0, clipped_a1=s["a1"] > n1) for s in run["shafts"] if s["a1"] > n0 and s["a0"] < n1]
        run["side_openings"] = [o for o in run["side_openings"] if o["a1"] >= n0 and o["a0"] <= n1]
    return run


# ======================================================================================================================= box / shell selection
def run_box(run, profile=None, extra=0.0):
    """world box (min, max) of a run: [a0, a1] x lateral extent of the old section and the profile (+- PAD) x floor .. top (+ PAD). Axial ends are exact"""
    sec = run["section"]
    ia, il = _frame(run["axis"])
    lo, hi = sec["left"], sec["right"]
    top = sec["ceil_z"]
    if profile is not None:
        p = np.asarray(load_profile(profile)["points"], float)
        lo = min(lo, sec["center_l"] + p[:, 0].min())
        hi = max(hi, sec["center_l"] + p[:, 0].max())
        top = max(top, sec["floor_z"] + p[:, 1].max())
    mn, mx = [0.0] * 3, [0.0] * 3
    mn[ia], mx[ia] = run["a0"], run["a1"]
    mn[il], mx[il] = lo - PAD - extra, hi + PAD + extra
    mn[2], mx[2] = sec["floor_z"] - PAD, top + PAD
    return {"min": tuple(mn), "max": tuple(mx)}


def _as_box(box_or_run, profile=None):
    if "a0" in box_or_run:
        return run_box(box_or_run, profile)
    return box_or_run


def select_shell(scene, box_or_run, exclude_floor=True, geo=None, floor_z=None, profile=None):
    """the 1999 faces that OVERLAP a box (or a run's box), as whole BSP faces (pitfall 2: never by centre). A face is a floor face when its highest point is
    below floor + 0.5 (never selected with exclude_floor). Tool brushes, hidden faces and nodraw faces are not considered.
    -> {box, ids [BSP face ids], polys {object name: [polygon indices of those faces]}, straddlers [ids of faces that reach outside the box], n_faces, n_polys}"""
    geo = geo or WorldGeo(scene)
    box = _as_box(box_or_run, profile)
    bmin, bmax = np.array(box["min"], float), np.array(box["max"], float)
    if floor_z is None:
        floor_z = box_or_run["section"]["floor_z"] if "a0" in box_or_run else float(bmin[2] + PAD)
    ov = np.all((geo.mx > bmin + EPS) & (geo.mn < bmax - EPS), axis=1)
    # the triangle's plane must cut the box (a diagonal bbox overlap alone is not enough)
    if ov.any():
        t = geo.tri[ov]
        n = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0])
        nl = np.linalg.norm(n, axis=1)
        nl = np.where(nl < 1e-12, 1.0, nl)
        n = n / nl[:, None]
        d = (n * t[:, 0]).sum(axis=1)
        cen, half = (bmin + bmax) / 2, (bmax - bmin) / 2
        r = (np.abs(n) * half).sum(axis=1)
        planar = np.abs((n @ cen) - d) <= r + EPS
        idx = np.nonzero(ov)[0]
        ov[idx[~planar]] = False
    fids = np.unique(geo.fid[ov])
    if exclude_floor and len(fids):
        zmax_by = {}
        sel_all = np.isin(geo.fid, fids)
        for f, z in zip(geo.fid[sel_all], geo.mx[sel_all, 2]):
            zmax_by[f] = max(zmax_by.get(f, -1e30), z)
        fids = np.array([f for f in fids if zmax_by[f] >= floor_z + 0.5], dtype=fids.dtype)
    allsel = np.isin(geo.fid, fids)
    out_box = np.any((geo.mn < bmin - EPS) | (geo.mx > bmax + EPS), axis=1)
    strad = np.unique(geo.fid[allsel & out_box])
    polys = {}
    for oi, pi in zip(geo.obj_i[allsel], geo.poly[allsel]):
        polys.setdefault(geo.objs[oi], set()).add(int(pi))
    polys = {k: sorted(v) for k, v in polys.items()}
    return {"box": box, "ids": [int(f) for f in fids], "polys": polys, "straddlers": [int(f) for f in strad], "n_faces": int(len(fids)),
            "n_polys": sum(len(v) for v in polys.values())}


# ======================================================================================================================= building pieces
def _coll(scene, name):
    return kp.get_coll(scene, name)


def _world(axis, a, l, z):
    return (a, l, z) if axis == "x" else (l, a, z)


def blockout_material(name, color):
    m = bpy.data.materials.get(name)
    if m is None:
        m = bpy.data.materials.new(name)
        m.use_nodes = True
        b = m.node_tree.nodes.get("Principled BSDF")
        if b is not None:
            b.inputs["Base Color"].default_value = color
            b.inputs["Roughness"].default_value = 0.9
        m.diffuse_color = color
    return m


def _orient(vs, ref):
    """reverse the vertex order of a planar polygon when its normal points away from `ref`"""
    v = [np.array(x, float) for x in vs]
    n = np.zeros(3)
    for i in range(1, len(v) - 1):
        n += np.cross(v[i] - v[0], v[i + 1] - v[0])
    c = sum(v) / len(v)
    if float(n @ (np.array(ref, float) - c)) < 0:
        return vs[::-1], True
    return vs, False


class _MeshBuilder:
    def __init__(self):
        self.verts, self.faces, self.uvs, self.roles = [], [], [], []

    def add(self, vs, ref, uv_fn, role=0, uvs=None):
        """vs list of 3D points; ref a point the normal must face; uv_fn(point) -> (u, v); role: free integer tag per face (the bend writes 0 = strip of run A,
        1 = strip of run B, 2 = headwall into the attribute `kp_role`)"""
        vs, flipped = _orient(vs, ref)
        base = len(self.verts)
        self.verts += [tuple(map(float, v)) for v in vs]
        self.faces.append(tuple(range(base, base + len(vs))))
        if uvs is not None:                        # per-vertex UVs given by the caller (relief: from the undisplaced base points), in the caller's vertex order
            self.uvs.append(list(uvs[::-1]) if flipped else list(uvs))
        else:
            self.uvs.append([uv_fn(v) for v in vs])
        self.roles.append(int(role))

    def mesh(self, name):
        me = bpy.data.meshes.new(name)
        me.from_pydata(self.verts, [], self.faces)
        me.update()
        uv = me.uv_layers.new(name="UVMap")
        k = 0
        for f, uvs in zip(self.faces, self.uvs):
            for u in uvs:
                uv.data[k].uv = u
                k += 1
        if any(self.roles):
            at = me.attributes.new("kp_role", "INT", "FACE")
            at.data.foreach_set("value", np.array(self.roles, np.int32))
        return me


def _subdivide_for_shafts(prof_pts, sec_floor_dummy, shaft_lats):
    """insert profile vertices where the profile crosses the lateral bounds of the shafts (relative lateral)"""
    pts = [tuple(p) for p in prof_pts]
    for lat in shaft_lats:
        out = [pts[0]]
        for i in range(len(pts) - 1):
            a, b = pts[i], pts[i + 1]
            if (a[0] - lat) * (b[0] - lat) < 0:
                t = (lat - a[0]) / (b[0] - a[0])
                out.append((lat, a[1] + t * (b[1] - a[1])))
            out.append(b)
        pts = out
    return pts


def _headwall_quads(new_pts, old_poly):
    """quads (lists of (l, z)) filling the region between the new profile (closed over the floor) and the old section polygon in an end plane.
    Both must be vertically convex. Slabs between the sorted vertex heights; each side strip is a trapezoid"""
    new = np.asarray(new_pts, float)
    old = np.asarray(old_poly, float)
    zs = sorted({round(float(z), 4) for z in list(new[:, 1]) + list(old[:, 1])})
    quads = []
    for z_a, z_b in zip(zs[:-1], zs[1:]):
        if z_b - z_a < 1e-4:
            continue
        d = min(1e-3, (z_b - z_a) / 4)
        za, zb = z_a + d, z_b - d
        n_a, n_b = interval_at(new, za, closed=False), interval_at(new, zb, closed=False)
        if n_a is None or n_b is None:
            continue
        o_a, o_b = interval_at(old, za), interval_at(old, zb)

        def ext(ia_, ib_, side):
            """lateral at the slab ends z_a, z_b extrapolated linearly from the interior samples"""
            va, vb = ia_[side], ib_[side]
            k = (vb - va) / (zb - za)
            return va + k * (z_a - za), va + k * (z_b - za)
        nl = ext(n_a, n_b, 0)
        nr = ext(n_a, n_b, 1)
        if o_a is None or o_b is None:
            quads.append([(nl[0], z_a), (nr[0], z_a), (nr[1], z_b), (nl[1], z_b)])
            continue
        ol = ext(o_a, o_b, 0)
        orr = ext(o_a, o_b, 1)
        for (n0, n1), (o0, o1), sgn in ((nl, ol, -1), (nr, orr, 1)):
            w0, w1 = sgn * (n0 - o0), sgn * (n1 - o1)          # how far the new profile is outside the old one at the slab ends
            if w0 < 0.01 and w1 < 0.01:
                continue
            quads.append([(o0, z_a), (n0, z_a), (n1, z_b), (o1, z_b)])
    return quads


def _shaft_poly(s):
    """the footprint of a shaft as a closed polygon of (axial, lateral) world coordinates (the measured one, else its rectangle)"""
    if s.get("poly"):
        return [tuple(p) for p in s["poly"]]
    return [(s["a0"], s["l0"]), (s["a1"], s["l0"]), (s["a1"], s["l1"]), (s["a0"], s["l1"])]


def _dedupe(vs):
    out = []
    for v in vs:
        if not out or np.linalg.norm(np.array(v) - np.array(out[-1])) > 1e-6:
            out.append(v)
    if len(out) > 1 and np.linalg.norm(np.array(out[0]) - np.array(out[-1])) <= 1e-6:
        out.pop()
    return out


def _dedupe_uv(vs, uvs):
    out_v, out_u = [], []
    for v, u in zip(vs, uvs):
        if not out_v or np.linalg.norm(np.array(v) - np.array(out_v[-1])) > 1e-6:
            out_v.append(v)
            out_u.append(u)
    if len(out_v) > 1 and np.linalg.norm(np.array(out_v[0]) - np.array(out_v[-1])) <= 1e-6:
        out_v.pop()
        out_u.pop()
    return out_v, out_u


def _relief_ring_run(mb, axis, a0, a1, c, f, rws, rp, polys, ref_in):
    """the ring of a run with brick relief: one strip per pair of neighbouring rows (rows = course boundaries), cut into brick cells at the absolute brick joints
    (multiples of brick_pitch along the axis). Cell corners are pushed BEHIND the profile by RL.depth(); the corners on a run end, on a shaft footprint edge, on a
    pinned row (floor, footprint lateral edges) stay exactly on the profile. UVs come from the undisplaced base points: u = axial / 128, v = course coordinate / 80
    (the texgen brick tile, so the bed joints are at v = k / 32 and fall on the facet edges). -> number of faces"""
    n = 0

    def vert(r, a, m):
        base = np.array(_world(axis, a, c + r.l, f + r.z))
        d = 0.0 if m is None else RL.depth(rp, r, (m,))
        dirv = np.array((0.0, r.nl, r.nz) if axis == "x" else (r.nl, 0.0, r.nz))
        return tuple(base + dirv * d), (a / 128.0, r.c / 80.0)

    def strip(ri, rj, ei, ej, fi, fj, lo, hi):
        nonlocal n
        nodes = RL.nodes_between(lo, hi, rp) if hi > lo else []
        ai = [(ei, None)] + list(nodes) + [(fi, None)]
        aj = [(ej, None)] + list(nodes) + [(fj, None)]
        for k in range(len(ai) - 1):
            q = [vert(ri, *ai[k]), vert(rj, *aj[k]), vert(rj, *aj[k + 1]), vert(ri, *ai[k + 1])]
            vs, us = _dedupe_uv([x[0] for x in q], [x[1] for x in q])
            if len(vs) >= 3:
                mb.add(vs, ref_in, None, uvs=us)
                n += 1
    cl = lambda v: min(max(v, a0), a1)                             # noqa: E731
    for i in range(len(rws) - 1):
        ri, rj = rws[i], rws[i + 1]
        roof = (ri.nz + rj.nz) / 2 > 0.2
        mid_l = (ri.l + rj.l) / 2
        hole = None
        if roof:
            for pl in polys:
                lr = [l - c for _, l in pl]
                if min(lr) - 1e-6 <= mid_l <= max(lr) + 1e-6:
                    hole = pl
                    break
        iv = None
        if hole is not None:
            p2 = np.array([(l, a) for a, l in hole])[:, ::-1]
            iv_i, iv_j = interval_at(p2, c + ri.l), interval_at(p2, c + rj.l)
            if iv_i is not None and iv_j is not None:
                iv = (iv_i, iv_j)
        if iv is None:
            strip(ri, rj, a0, a0, a1, a1, a0, a1)
            continue
        h_lo, h_hi = min(a for a, _ in hole), max(a for a, _ in hole)
        strip(ri, rj, a0, a0, cl(iv[0][0]), cl(iv[1][0]), a0, min(cl(h_lo), a1))
        strip(ri, rj, cl(iv[0][1]), cl(iv[1][1]), a1, a1, max(cl(h_hi), a0), a1)
    return n


def _relief_ring_bend(mb, node, rws, rp, ref, arm_len=0.0):
    """the ring of a mitred groin bend with brick relief: the strip of run A (role 0) and of run B (role 1) of every row pair, cut into cells from the groin diagonal
    to the arm end at equal parameter steps (the perpends fan out a little towards the corner, as they do in a real groin). The diagonal and the arm ends are pinned:
    the two halves meet exactly along the groin and an open arm meets its run exactly. -> number of faces"""
    f, cx, cy, hw, ax, by = node["floor_z"], node["cx"], node["cy"], node["hw"], node["ax"], node["by"]
    sg = ax * by
    ue, ve = ax * (hw + arm_len), by * (hw + arm_len)
    ncell = max(2, int(round((2 * hw + arm_len) / rp["brick_pitch"])))
    n = 0

    def vert(role, r, k):
        if role == 0:
            x0, x1, y = cx + sg * r.l, cx + ue, cy + r.l
            x = x0 + (x1 - x0) * k / ncell
            base, dirv, u = np.array((x, y, f + r.z)), np.array((0.0, r.nl, r.nz)), x / 128.0
        else:
            y0, y1, x = cy + sg * r.l, cy + ve, cx + r.l
            y = y0 + (y1 - y0) * k / ncell
            base, dirv, u = np.array((x, y, f + r.z)), np.array((r.nl, 0.0, r.nz)), y / 128.0
        d = 0.0 if k in (0, ncell) else RL.depth(rp, r, (role, k))
        return tuple(base + dirv * d), (u, r.c / 80.0)
    for i in range(len(rws) - 1):
        ri, rj = rws[i], rws[i + 1]
        for role in (0, 1):
            for k in range(ncell):
                q = [vert(role, ri, k), vert(role, rj, k), vert(role, rj, k + 1), vert(role, ri, k + 1)]
                vs, us = _dedupe_uv([x[0] for x in q], [x[1] for x in q])
                if len(vs) >= 3:
                    mb.add(vs, ref, None, role, uvs=us)
                    n += 1
    return n


def _build_piece_mesh(run, prof, name, ends, shafts):
    """the vault mesh of a run: ring quads (arch faces omitted under the shaft footprints), headwalls, shaft sleeves up to the trim plane; faces inward.
    -> (mesh, stats)"""
    sec = run["section"]
    axis = run["axis"]
    a0, a1 = run["a0"], run["a1"]
    c, f = sec["center_l"], sec["floor_z"]
    P = [tuple(p) for p in prof["points"]]
    pz_top = max(z for _, z in P)
    ztop = f + pz_top + PAD                       # the trim plane for straddlers: sleeves end here
    polys = [_shaft_poly(s) for s in shafts]
    shaft_rel = sorted({l - c for pl in polys for _, l in pl})
    rp = prof.get("relief")
    rws = RL.insert_laterals(RL.rows(P, f, rp), shaft_rel) if rp else None
    pts = [(r.l, r.z) for r in rws] if rp else _subdivide_for_shafts(P, None, shaft_rel)
    ref_in = np.array(_world(axis, (a0 + a1) / 2, c, f + pz_top * 0.4))
    mb = _MeshBuilder()
    nring = 0
    ring_uv_s = np.concatenate([[0], np.cumsum([math.hypot(pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]) for i in range(len(pts) - 1)])])
    ax_uv = (lambda v: v[0] / 64.0) if axis == "x" else (lambda v: v[1] / 64.0)
    lat_uv = (lambda v: v[1] / 64.0) if axis == "x" else (lambda v: v[0] / 64.0)

    def add3(vs_al_z, ref, uvf):
        """vs_al_z: [(axial, lateral(abs), z(abs))] -> add a face (degenerate repeats removed)"""
        keep = _dedupe([tuple(v) for v in vs_al_z])
        if len(keep) < 3:
            return False
        mb.add([_world(axis, a_, l_, z_) for a_, l_, z_ in keep], ref, uvf)
        return True

    if rp:
        nring = _relief_ring_run(mb, axis, a0, a1, c, f, rws, rp, polys, ref_in)
    for i in range(0 if rp else len(pts) - 1):
        (l_i, z_i), (l_j, z_j) = pts[i], pts[i + 1]
        mid = ((l_i + l_j) / 2, (z_i + z_j) / 2)
        tx, tz = l_j - l_i, z_j - z_i
        nrm = np.array([-tz, tx])
        if nrm @ np.array([0.0 - mid[0], pz_top * 0.4 - mid[1]]) < 0:
            nrm = -nrm
        roof = nrm[1] / max(np.linalg.norm(nrm), 1e-9) < -0.2          # the surface faces down: a roof / arch segment
        hole = None
        if roof:
            for s, pl in zip(shafts, polys):
                lr = [l - c for _, l in pl]
                if min(lr) - 1e-6 <= mid[0] <= max(lr) + 1e-6:
                    hole = pl
                    break
        zi_, zj_ = f + z_i, f + z_j
        uvf = lambda v, _s=ring_uv_s[i]: (ax_uv(v), _s / 64.0)             # noqa: E731
        if hole is None:
            nring += add3([(a0, c + l_i, zi_), (a0, c + l_j, zj_), (a1, c + l_j, zj_), (a1, c + l_i, zi_)], ref_in, uvf)
            continue
        p2 = np.array([(l, a) for a, l in hole])                 # interval_at works on (value, 'z') pairs: here (axial, lateral)
        p2 = p2[:, ::-1]                                          # -> columns (axial, lateral)
        iv_i, iv_j = interval_at(p2, c + l_i), interval_at(p2, c + l_j)
        if iv_i is None or iv_j is None:
            nring += add3([(a0, c + l_i, zi_), (a0, c + l_j, zj_), (a1, c + l_j, zj_), (a1, c + l_i, zi_)], ref_in, uvf)
            continue
        cl = lambda v: min(max(v, a0), a1)                         # noqa: E731
        # part before the footprint, part after it
        nring += add3([(a0, c + l_i, zi_), (a0, c + l_j, zj_), (cl(iv_j[0]), c + l_j, zj_), (cl(iv_i[0]), c + l_i, zi_)], ref_in, uvf)
        nring += add3([(cl(iv_i[1]), c + l_i, zi_), (cl(iv_j[1]), c + l_j, zj_), (a1, c + l_j, zj_), (a1, c + l_i, zi_)], ref_in, uvf)
    nhead = 0
    old_rel = old_poly_rel(sec)
    for end, (a, outward) in zip(ends, ((a0, -1), (a1, 1))):
        if end != "headwall":
            continue
        for quad in _headwall_quads(pts, old_rel):
            vs = [_world(axis, a, c + l, f + z) for l, z in quad]
            mb.add(vs, np.array(_world(axis, a + outward, c, f + 40)), lambda v: (lat_uv(v), v[2] / 64.0))
            nhead += 1
    # shaft sleeves: a vertical wall along every footprint edge from the arch surface up to the trim plane
    nsleeve = 0
    lat_breaks = sorted({l for l, _ in pts})
    for s, pl in zip(shafts, polys):
        cen_a, cen_l = np.mean([p[0] for p in pl]), np.mean([p[1] for p in pl])
        ref_c = np.array(_world(axis, cen_a, cen_l, (f + pz_top + ztop) / 2))
        for k in range(len(pl)):
            (pa, pl_), (qa, ql) = pl[k], pl[(k + 1) % len(pl)]
            # clip the edge to the run extent along the axis
            da = qa - pa
            if abs(da) < 1e-9:
                if not (a0 - 1e-6 <= pa <= a1 + 1e-6):
                    continue
                t0, t1 = 0.0, 1.0
            else:
                ta, tb = (a0 - pa) / da, (a1 - pa) / da
                t0, t1 = max(0.0, min(ta, tb)), min(1.0, max(ta, tb))
                if t1 - t0 < 1e-9:
                    continue
            # split at the profile's lateral breakpoints
            ts = {t0, t1}
            dl = ql - pl_
            if abs(dl) > 1e-9:
                for lb in lat_breaks:
                    t = ((c + lb) - pl_) / dl
                    if t0 + 1e-9 < t < t1 - 1e-9:
                        ts.add(t)
            ts = sorted(ts)
            for t_a, t_b in zip(ts[:-1], ts[1:]):
                A = (pa + da * t_a, pl_ + dl * t_a)
                B = (pa + da * t_b, pl_ + dl * t_b)
                zA, zB = f + _profile_top_at(pts, A[1] - c), f + _profile_top_at(pts, B[1] - c)
                if ztop - zA < 0.05 and ztop - zB < 0.05:
                    continue
                nsleeve += add3([(A[0], A[1], zA), (B[0], B[1], zB), (B[0], B[1], ztop), (A[0], A[1], ztop)], ref_c, lambda v: (ax_uv(v) + lat_uv(v), v[2] / 64.0))
    me = mb.mesh(name)
    return me, {"ring": nring, "headwall": nhead, "sleeve": nsleeve, "ztop": ztop}


def _profile_top_at(pts, l):
    """z of the profile at lateral l (the highest crossing)"""
    p = np.asarray(pts, float)
    zs = []
    for i in range(len(p) - 1):
        a, b = p[i], p[i + 1]
        if a[0] == b[0]:
            if abs(a[0] - l) < 1e-9:
                zs += [a[1], b[1]]
        elif (a[0] - l) * (b[0] - l) <= 1e-12:
            zs.append(a[1] + (l - a[0]) * (b[1] - a[1]) / (b[0] - a[0]))
    return max(zs) if zs else float(p[:, 1].max())


def _tex_tail(obj, limit=14):
    """a short readable tail from the reference object's game texture ('metals/mt_pv_m26y' -> 'mt_pv_m26y'); the object's own name when it has none"""
    k = kp.plain(obj["kingpin"]) if "kingpin" in obj else {}
    t = str(k.get("texture") or obj.name).split("/")[-1]
    return kp.sanitize(t)[:limit].rstrip("_") or "x"


def _piece_name(kind, run_name, obj, scene_names=()):
    """a SHORT unique piece name for a kept / re-baked copy of a 1999 object: '<kind>_<run>_<texture tail>[_n]'. The long names the exporter gives its reference
    objects ('w_a1_metals_mt_pv_m26y_p0_f800000') overflowed the engine's 63 character path limit through the lightmap file name"""
    base = "%s_%s_%s" % (kind, kp.sanitize(run_name)[:12], _tex_tail(obj))
    taken = {o.name for o in bpy.data.objects} | {m.name for m in bpy.data.meshes} | {getattr(o, "name", "") for o in scene_names}
    name, n = base, 1
    while name in taken:
        n += 1
        name = "%s_%d" % (base, n)
    return name


def _make_keep_pieces(scene, sel, box, run_name, covl, avoid=()):
    """trimmed copies of the faces that reach outside the box (made BEFORE anything is hidden: pitfall 3). Every box plane cuts the faces (bisect, nothing
    cleared) and the pieces whose centre is inside the box are dropped: what is left is the part outside the box. `avoid` = the boxes of the OTHER elements
    of a network (a bend next to a run): their planes cut too and what lies inside them is dropped as well, so a later element finds no copy poking into
    its vault. -> [objects]"""
    strad = set(sel["straddlers"])
    if not strad:
        return []
    boxes = [box] + [b for b in avoid if b is not None]
    bmin, bmax = np.array(box["min"], float), np.array(box["max"], float)
    planes = []
    seen = set()
    for b in boxes:
        for ax in range(3):
            for sgn, v in ((-1, b["min"][ax]), (1, b["max"][ax])):
                if (ax, sgn, round(float(v), 6)) in seen:
                    continue
                seen.add((ax, sgn, round(float(v), 6)))
                co, no = np.zeros(3), np.zeros(3)
                co[ax], no[ax] = v, sgn
                planes.append((co, no))
    made = []
    for oname in sel["polys"]:
        obj = bpy.data.objects[oname]
        me = obj.data
        ids = kp.poly_face_ids(me)
        mine = [int(i) for i in range(len(me.polygons)) if int(ids[i]) in strad]
        if not mine:
            continue
        if kp.marked_hidden(obj)[mine].any():
            raise KPError("internal: a straddler face of '%s' is already hidden (copies must be made before hiding)" % oname)
        new_me = me.copy()
        new_me.name = _piece_name("keep", run_name, obj, scene_names=made)
        bm = bmesh.new()
        bm.from_mesh(new_me)
        bm.faces.ensure_lookup_table()
        keep = set(mine)
        bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in keep], context="FACES")
        for co, no in planes:
            geom = list(bm.verts) + list(bm.edges) + list(bm.faces)
            bmesh.ops.bisect_plane(bm, geom=geom, dist=1e-5, plane_co=tuple(co), plane_no=tuple(no))
        inside = []
        for fc in bm.faces:
            cen = np.array(fc.calc_center_median())
            if any(np.all(cen > np.array(b["min"], float) + 1e-6) and np.all(cen < np.array(b["max"], float) - 1e-6) for b in boxes):
                inside.append(fc)
        bmesh.ops.delete(bm, geom=inside, context="FACES")
        bm.to_mesh(new_me)
        bm.free()
        for drop in ("kp_hidden", "kp_mat0"):
            a = new_me.attributes.get(drop)
            if a is not None:
                new_me.attributes.remove(a)
        # drop unused KP_Hidden slot content: faces keep their real material indices; the second UV set is the 1999 lightmap (rebuilt by the bake)
        while len(new_me.uv_layers) > 1:
            new_me.uv_layers.remove(new_me.uv_layers[len(new_me.uv_layers) - 1])
        new_me.update()
        if not len(new_me.polygons):
            bpy.data.meshes.remove(new_me)
            continue
        no_ = bpy.data.objects.new(new_me.name, new_me)
        no_.matrix_world = obj.matrix_world.copy()
        covl.objects.link(no_)
        no_["kp_hide_faces"] = []
        no_["kp_src"] = oname
        no_["kp_keep_of"] = run_name
        k = kp.plain(obj["kingpin"])
        if k.get("texture"):
            no_["kp_texture"] = k["texture"]
        made.append(no_)
    return made


# ======================================================================================================================= re-baked neighbours
def select_neighbours(scene, boxes, floors=True, radius=0.0, floor_margin=0.0, geo=None, exclude_ids=()):
    """the VISIBLE 1999 faces next to replaced elements, as whole BSP faces: with `floors`, the flat floor faces (normal.z > 0.95) under any box (grown by
    `floor_margin` in x, y); with `radius` > 0, every other solid face whose box comes within `radius` units of any box. Water, alpha-clipped sprites, nodraw
    and tool brushes are never selected (WorldGeo keeps only 'solid'), neither are faces that are already hidden or in `exclude_ids`.
    -> {ids, polys {object name: [polygon indices]}, n_floor, n_other}"""
    geo = geo or WorldGeo(scene)
    n = np.cross(geo.tri[:, 1] - geo.tri[:, 0], geo.tri[:, 2] - geo.tri[:, 0])
    nl = np.linalg.norm(n, axis=1)
    nz = np.where(nl > 1e-12, n[:, 2] / np.where(nl > 1e-12, nl, 1.0), 0.0)
    is_floor_tri = np.abs(nz) > R.FLOOR_NZ
    # a BSP face is a floor when all its triangles are flat (a face is planar: one test per triangle is enough, but any non-flat triangle makes it a non-floor)
    fl_ok = {}
    for f, ok in zip(geo.fid, is_floor_tri):
        fl_ok[int(f)] = fl_ok.get(int(f), True) and bool(ok)
    chosen = np.zeros(len(geo.tri), bool)
    floor_ids, other_ids = set(), set()
    for box in boxes:
        bmin, bmax = np.array(box["min"], float), np.array(box["max"], float)
        if floors:
            m = floor_margin
            xy = (geo.mx[:, 0] > bmin[0] - m) & (geo.mn[:, 0] < bmax[0] + m) & (geo.mx[:, 1] > bmin[1] - m) & (geo.mn[:, 1] < bmax[1] + m)
            zz = (geo.mx[:, 2] <= bmin[2] + PAD + 1.0) & (geo.mn[:, 2] >= bmin[2] - 8.0)
            flat = np.array([fl_ok[int(f)] for f in geo.fid]) & (nz > R.FLOOR_NZ)
            sel = xy & zz & flat
            floor_ids |= set(int(f) for f in geo.fid[sel])
        if radius > 0:
            lo, hi = bmin - radius, bmax + radius
            sel = np.all((geo.mx > lo) & (geo.mn < hi), axis=1)
            other_ids |= set(int(f) for f in geo.fid[sel])
    other_ids -= floor_ids
    other_ids = {f for f in other_ids if not fl_ok.get(f, False) or True}
    ids = (floor_ids | other_ids) - set(int(x) for x in exclude_ids)
    polys = {}
    for oi, pi, f in zip(geo.obj_i, geo.poly, geo.fid):
        if int(f) in ids:
            polys.setdefault(geo.objs[oi], set()).add(int(pi))
    return {"ids": sorted(ids), "polys": {k: sorted(v) for k, v in polys.items()}, "n_floor": len(floor_ids & ids), "n_other": len(other_ids & ids)}


def rebake_neighbours(scene, boxes, name="nbr", floors=True, radius=0.0, floor_margin=0.0, geo=None):
    """EXACT COPIES of the visible 1999 faces next to replaced elements (see select_neighbours) become overlay pieces (neutral geometry, the original game texture
    through extras.kingpin.texture) and the originals are hidden, so the bake gives them a NEW lightmap from the same lights as the new surfaces: no hard
    colour seam between a new wall and the 1999 floor, and the lamps light the floor. Only faces that are NOT hidden already; whole faces (the engine hides whole
    faces); water, alpha sprites and nodraw stay 1999 (never hidden). Undone by revert(). -> {pieces [names], ids, n_floor, n_other}"""
    _need_bpy()
    sel = select_neighbours(scene, boxes, floors, radius, floor_margin, geo)
    covl = kp.get_coll(scene, kp.COLL_OVL)
    made, hid = [], {}
    try:
        for oname, idx in sel["polys"].items():
            obj = bpy.data.objects[oname]
            me = obj.data
            ids = kp.poly_face_ids(me)
            keep = set(int(i) for i in idx)
            new_me = me.copy()
            new_me.name = _piece_name("nbr", name, obj, scene_names=made)
            bm = bmesh.new()
            bm.from_mesh(new_me)
            bm.faces.ensure_lookup_table()
            bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in keep], context="FACES")
            bm.to_mesh(new_me)
            bm.free()
            for drop in ("kp_hidden", "kp_mat0"):
                a = new_me.attributes.get(drop)
                if a is not None:
                    new_me.attributes.remove(a)
            while len(new_me.uv_layers) > 1:
                new_me.uv_layers.remove(new_me.uv_layers[len(new_me.uv_layers) - 1])
            new_me.update()
            if not len(new_me.polygons):
                bpy.data.meshes.remove(new_me)
                continue
            no_ = bpy.data.objects.new(new_me.name, new_me)
            no_.matrix_world = obj.matrix_world.copy()
            covl.objects.link(no_)
            fids = sorted({int(ids[i]) for i in idx})
            no_["kp_hide_faces"] = fids
            no_["kp_nbr_of"] = name
            no_["kp_nbr_hid"] = json.dumps({oname: [int(i) for i in idx]})
            no_["kp_src"] = oname
            k = kp.plain(obj["kingpin"])
            if k.get("texture"):
                no_["kp_texture"] = k["texture"]
            made.append(no_)
            todo = [i for i in idx if not kp.marked_hidden(obj)[i]]
            kp.hide_faces(obj, todo, True)
            hid[oname] = todo
        hidden, marked, deleted = kp.hidden_face_state(scene)
        assignment, unassigned = kp.assign_hidden(scene, hidden, marked)
        if unassigned:
            raise KPError("%d hidden faces are not covered by any piece after re-baking the neighbours: %s" % (len(unassigned), unassigned[:12]))
    except Exception:
        _rollback(scene, made, hid)
        raise
    return {"pieces": [o.name for o in made], "ids": sel["ids"], "n_floor": sel["n_floor"], "n_other": sel["n_other"], "faces": sum(len(o.data.polygons) for o in made)}


# ======================================================================================================================= replace_run / revert / check
def _undo_push(msg):
    try:
        bpy.ops.ed.undo_push(message=msg)
    except Exception:           # background mode without a window manager
        pass


def _group_objects(scene, name):
    covl = bpy.data.collections.get(kp.COLL_OVL)
    return [o for o in (covl.all_objects if covl else []) if o.get("kp_run_name") == name or o.get("kp_keep_of") == name]


def _replace_core(scene, name, sel, box, avoid, build_mesh, material, meta_key, meta_fn):
    """the shared part of replace_run / bend_groin: COPY + trim the straddlers, build the mesh, hide whole faces (recorded for revert), give them to the piece,
    check the assignment (0 unassigned or rollback + raise), placement check. -> (main object, keeps, mesh, stats, n_unassigned, check report)"""
    covl = kp.get_coll(scene, kp.COLL_OVL)
    created, hidden_rec = [], {}
    try:
        keeps = _make_keep_pieces(scene, sel, box, name, covl, avoid)           # BEFORE hiding
        created += keeps
        me, st = build_mesh()
        me.materials.append(material)
        main = bpy.data.objects.new(name, me)
        covl.objects.link(main)
        created.append(main)
        # hide whole faces; record exactly what changed
        for oname, idx in sel["polys"].items():
            obj = bpy.data.objects[oname]
            m = kp.marked_hidden(obj)
            todo = [i for i in idx if not m[i]]
            kp.hide_faces(obj, todo, True)
            hidden_rec[oname] = todo
        main["kp_hide_faces"] = list(sel["ids"])
        main["kp_run_name"] = name
        main["kp_hid"] = json.dumps(hidden_rec)
        main[meta_key] = json.dumps(meta_fn(st, keeps))
        for k in keeps:
            k["kp_run_name_of"] = name
        # assignment check: every hidden face of the scene must belong to a piece
        hidden, marked, deleted = kp.hidden_face_state(scene)
        assignment, unassigned = kp.assign_hidden(scene, hidden, marked)
        if unassigned:
            raise KPError("%d hidden faces are not covered by any piece (would be holes): %s" % (len(unassigned), unassigned[:12]))
        rep = check(scene, name)
    except Exception:
        _rollback(scene, created, hidden_rec)
        raise
    return main, keeps, me, st, len(unassigned), rep


def replace_run(scene, run, profile, name, ends=("headwall", "headwall"), force=False, geo=None, avoid=None):
    """replace a straight run of the 1999 space with a drawn profile. One call, one undo step.
    Steps: fit (refuses a profile that breaks the placement rules), select the overlapping faces, COPY + trim the straddlers, build the vault (arch faces
    omitted under shafts, sleeves up to the trim plane, headwalls at the ends), hide the faces, give them to the piece, check the assignment (0 unassigned or
    rollback + raise), placement check. ends: 'headwall' (a wall between the new profile and the old section), 'open' (nothing: another run abuts)
    or 'keep' (nothing: the old section stays as it is). avoid: boxes (run_box / bend_box) of the other elements of a network: the kept copies of 1999 faces
    are trimmed against them too. -> report dict"""
    _need_bpy()
    kp.need_reference(scene)
    if len(ends) != 2 or any(e not in ("headwall", "open", "keep") for e in ends):
        raise KPError("ends must be two of 'headwall' | 'open' | 'keep'; got %r" % (ends,))
    if any(o.get("kp_run_name") == name for o in kp.pieces(scene)):
        raise KPError("a run named '%s' already exists: revert it first or pick another name" % name)
    prof = load_profile(profile)
    fit = fit_profile(prof, run["section"])
    if not fit["ok"] and not force:
        raise KPError("profile '%s' is refused on this section: %s" % (prof["name"], "; ".join(fit["violations"])))
    geo = geo or WorldGeo(scene)
    box = run_box(run, prof)
    sel = select_shell(scene, run, True, geo, profile=prof)
    if not sel["ids"] and not avoid:
        raise KPError("no 1999 face overlaps the run box %s: nothing to replace (is the run extent right?)" % (box,))
    shafts = [s for s in run.get("shafts", []) if s["a1"] > run["a0"] and s["a0"] < run["a1"]]
    mat = blockout_material("KP_Blockout_" + prof["name"], (0.55, 0.38, 0.3, 1.0))
    main, keeps, me, st, n_un, rep = _replace_core(
        scene, name, sel, box, avoid or (), lambda: _build_piece_mesh(run, prof, name, ends, shafts), mat, "kp_run",
        lambda st_, keeps_: {"axis": run["axis"], "a0": run["a0"], "a1": run["a1"], "lat": run["section"]["center_l"], "floor_z": run["section"]["floor_z"],
                             "profile": prof["name"], "old_poly": [list(p) for p in run["section"]["polygon"]], "ends": list(ends), "ztop": st_["ztop"],
                             "shafts": shafts, "keeps": [k.name for k in keeps_]})
    _undo_push("kp replace_run %s" % name)
    return {"name": name, "profile": prof["name"], "hidden_faces": len(sel["ids"]), "hidden_polys": sel["n_polys"], "unassigned": n_un,
            "straddlers": len(sel["straddlers"]), "keep_pieces": [k.name for k in keeps], "main_faces": len(me.polygons), "built": st, "shafts": shafts,
            "fit": {k: fit[k] for k in ("ok", "violations", "warnings", "stats")}, "check": rep, "ends": list(ends)}


# ======================================================================================================================= bends (groin vault)
def _same_profile(pa, pb, tol=0.01):
    a, b = np.asarray(pa["points"], float), np.asarray(pb["points"], float)
    return a.shape == b.shape and float(np.abs(a - b).max()) <= tol


def make_bend(scene, name, run_a, run_b, tol=1.5):
    """the node of a right-angle (L) bend where an x run and a y run meet (runs from make_run / find_run; their a0 / a1 must reach the square). The square is
    the lateral extent of one run times the lateral extent of the other (128 x 128 on pv_h). The arm of the x run leaves the square on its +x or -x side, the
    arm of the y run on its +y or -y side; the OUTER corner is the opposite one, the INNER corner (a convex pillar corner in the old geometry) is where the arms'
    walls meet. Both runs must have the same old section (the same polygon, the same floor). -> node dict"""
    runs = {r["axis"]: r for r in (run_a, run_b)}
    if set(runs) != {"x", "y"} or run_a["axis"] == run_b["axis"]:
        raise KPError("a bend joins one run along x and one run along y; got axes %r and %r" % (run_a["axis"], run_b["axis"]))
    rx, ry = runs["x"], runs["y"]
    sx, sy = rx["section"], ry["section"]
    x0, x1, y0, y1 = sy["left"], sy["right"], sx["left"], sx["right"]
    if abs((x1 - x0) - (y1 - y0)) > 1.0:
        raise KPError("the bend square is %.0f x %.0f u: only square bends are built (both runs must have the same width)" % (x1 - x0, y1 - y0))
    if abs(sx["floor_z"] - sy["floor_z"]) > 1.0:
        raise KPError("the two runs have different floors (%.1f and %.1f): a bend needs one floor level" % (sx["floor_z"], sy["floor_z"]))
    pa, pb = old_poly_rel(sx), old_poly_rel(sy)
    if pa.shape != pb.shape or float(np.abs(pa - pb).max()) > 1.5:
        raise KPError("the two runs have different old sections: a bend joins runs of one section (use transition() between different sections)")
    if abs(rx["a0"] - x1) <= tol:
        ax = 1
    elif abs(rx["a1"] - x0) <= tol:
        ax = -1
    else:
        raise KPError("the x run (%.0f .. %.0f) does not end at the bend square (x %.0f .. %.0f)" % (rx["a0"], rx["a1"], x0, x1))
    if abs(ry["a1"] - y0) <= tol:
        by = -1
    elif abs(ry["a0"] - y1) <= tol:
        by = 1
    else:
        raise KPError("the y run (%.0f .. %.0f) does not end at the bend square (y %.0f .. %.0f)" % (ry["a0"], ry["a1"], y0, y1))
    return {"name": name, "square": (float(x0), float(y0), float(x1), float(y1)), "cx": (x0 + x1) / 2, "cy": (y0 + y1) / 2, "hw": (x1 - x0) / 2, "ax": ax, "by": by,
            "floor_z": sx["floor_z"], "ceil_z": sx["ceil_z"], "section": sx, "run_a": rx.get("name"), "run_b": ry.get("name"),
            "outer_corner": (x0 if ax > 0 else x1, y1 if by < 0 else y0), "inner_corner": (x1 if ax > 0 else x0, y0 if by < 0 else y1)}


def bend_box(node, profile=None):
    """world box of a bend: the square (exact on the two arm sides, +- PAD on the two outer sides) x floor .. top (+ PAD)"""
    x0, y0, x1, y1 = node["square"]
    top = node["ceil_z"]
    if profile is not None:
        top = max(top, node["floor_z"] + float(np.asarray(load_profile(profile)["points"], float)[:, 1].max()))
    return {"min": (x0 - (PAD if node["ax"] > 0 else 0.0), y0 - (PAD if node["by"] > 0 else 0.0), node["floor_z"] - PAD),
            "max": (x1 + (PAD if node["ax"] < 0 else 0.0), y1 + (PAD if node["by"] < 0 else 0.0), top + PAD)}


def _bend_faces(node, prof, ends=("open", "open"), arm_len=0.0):
    """the faces of a mitred groin bend as (vertices, role) lists: strips of run A (role 0) cover the half of the square on A's side of the diagonal from the
    outer to the inner corner, strips of run B (role 1) the other half, headwalls (role 2) close an arm that is not joined to a run. arm_len > 0 lengthens the
    two arms beyond the square (the synthetic test world). The diagonal is the groin: the two barrel surfaces meet there and the arris is the elliptical
    curve in the diagonal plane (a valley at the outer corner, a hip at the inner corner)."""
    P = [tuple(p) for p in prof["points"]]
    f, cx, cy, hw, ax, by = node["floor_z"], node["cx"], node["cy"], node["hw"], node["ax"], node["by"]
    sg = ax * by
    ue, ve = ax * (hw + arm_len), by * (hw + arm_len)
    out = []

    def add(vs, role):
        k = _dedupe([tuple(v) for v in vs])
        if len(k) >= 3:
            out.append((k, role))
    rp = prof.get("relief")
    if rp:                                         # relief: the rings come from _relief_ring_bend; the headwalls follow the refined profile
        pts = [(r.l, r.z) for r in RL.rows(P, f, rp)]
    else:
        for i in range(len(P) - 1):
            (li, zi), (lj, zj) = P[i], P[i + 1]
            add([(cx + sg * li, cy + li, f + zi), (cx + ue, cy + li, f + zi), (cx + ue, cy + lj, f + zj), (cx + sg * lj, cy + lj, f + zj)], 0)
            add([(cx + li, cy + sg * li, f + zi), (cx + li, cy + ve, f + zi), (cx + lj, cy + ve, f + zj), (cx + lj, cy + sg * lj, f + zj)], 1)
        pts = _subdivide_for_shafts(P, None, [])
    old_rel = old_poly_rel(node["section"])
    for end, role_axis in zip(ends, ("x", "y")):
        if end != "headwall":
            continue
        for quad in _headwall_quads(pts, old_rel):
            if role_axis == "x":
                add([(cx + ue, cy + l, f + z) for l, z in quad], 2)
            else:
                add([(cx + l, cy + ve, f + z) for l, z in quad], 3)
    return out


def _build_bend_mesh(node, prof, name, ends):
    P = [tuple(p) for p in prof["points"]]
    pz_top = max(z for _, z in P)
    f, cx, cy, ax, by = node["floor_z"], node["cx"], node["cy"], node["ax"], node["by"]
    s_cum = np.concatenate([[0], np.cumsum([math.hypot(P[i + 1][0] - P[i][0], P[i + 1][1] - P[i][1]) for i in range(len(P) - 1)])])
    mb = _MeshBuilder()
    ref = np.array([cx, cy, f + pz_top * 0.4])
    if prof.get("relief"):
        _relief_ring_bend(mb, node, RL.rows(P, f, prof["relief"]), prof["relief"], ref)
    for vs, role in _bend_faces(node, prof, ends):
        if role == 0:
            uvf = lambda v: ((v[0] - cx) / 64.0, (v[1] - cy) / 64.0 + v[2] / 64.0)                  # noqa: E731
        elif role == 1:
            uvf = lambda v: ((v[1] - cy) / 64.0, (v[0] - cx) / 64.0 + v[2] / 64.0)                  # noqa: E731
        elif role == 2:
            uvf = lambda v: ((v[1] - cy) / 64.0, v[2] / 64.0)                                       # noqa: E731
        else:
            uvf = lambda v: ((v[0] - cx) / 64.0, v[2] / 64.0)                                       # noqa: E731
        if role >= 2:                                   # a headwall faces the old section it closes towards
            c = np.mean(vs, axis=0)
            mb.add(vs, c + (np.array([ax, 0.0, 0.0]) if role == 2 else np.array([0.0, by, 0.0])) * 4.0, uvf, role)
        else:
            mb.add(vs, ref, uvf, role)
    me = mb.mesh(name)
    return me, {"ring": sum(1 for r in mb.roles if r < 2), "headwall": sum(1 for r in mb.roles if r >= 2), "sleeve": 0, "ztop": f + pz_top + PAD}


def _bend_has_shaft(geo, node, step=8.0, min_rise=6.0):
    x0, y0, x1, y1 = node["square"]
    xs, ys = np.arange(x0 + step / 2, x1, step), np.arange(y0 + step / 2, y1, step)
    px, py = np.meshgrid(xs, ys)
    px, py = px.ravel(), py.ravel()
    z0 = node["floor_z"] + 0.4 * (node["ceil_z"] - node["floor_z"])
    sel = (geo.mx[:, 0] >= x0 - 1) & (geo.mn[:, 0] <= x1 + 1) & (geo.mx[:, 1] >= y0 - 1) & (geo.mn[:, 1] <= y1 + 1) & (geo.mx[:, 2] > z0)
    h = _vertical_hits(geo.tri[sel], px, py, np.full(len(px), z0))
    return bool((h > node["ceil_z"] + min_rise).any())


def bend_groin(scene, node, profile_a, profile_b, name, ends=("open", "open"), force=False, geo=None, avoid=None):
    """replace the 1999 bend square with a GROIN VAULT of two barrel vaults of one profile meeting at right angles. Same contract as replace_run: fit (refuses a
    profile that breaks the placement rules), select the overlapping 1999 faces, COPY + trim the straddlers, build, hide, assign (0 unassigned or rollback + raise),
    placement check; one undo step. ends = (arm of the x run, arm of the y run): 'open' (a built run abuts: the profile points of both coincide, no gap), 'headwall'
    (a wall between the new profile and the old section) or 'keep' (nothing).
    GEOMETRY. The square is cut by the diagonal from the outer to the inner corner: the half on run A's side is run A's barrel, the other half run B's barrel
    (the old bend is mitred the same way). Walls, coves and the arch spring are therefore continuous round the OUTER corner (the two walls meet in a vertical
    corner, the two coves in a mitre hip), and the two barrels meet along the groin (the arris, an ellipse in the diagonal plane, rising from the spring line at
    both corners to the crown at the centre). Why a mitre and not the four-armed cross vault (the union of the two barrels, with flat end walls over the two
    blind arms): over the blind arms the barrels' floors would run out to the old walls, up to 14 u below the old coves and chamfers: behind the 8 u rule.
    The same profile on both arms is required (profile_a == profile_b within 0.01 u). A shaft over a bend is not supported (refused)."""
    _need_bpy()
    kp.need_reference(scene)
    if len(ends) != 2 or any(e not in ("headwall", "open", "keep") for e in ends):
        raise KPError("ends must be two of 'headwall' | 'open' | 'keep'; got %r" % (ends,))
    if any(o.get("kp_run_name") == name for o in kp.pieces(scene)):
        raise KPError("a run or bend named '%s' already exists: revert it first or pick another name" % name)
    pa, pb = load_profile(profile_a), load_profile(profile_b)
    if not _same_profile(pa, pb):
        raise KPError("bend '%s': the two arms need the same profile (%s and %s differ): a groin vault of two different barrels needs a transition piece" % (name, pa["name"], pb["name"]))
    fit = fit_profile(pa, node["section"])
    if not fit["ok"] and not force:
        raise KPError("profile '%s' is refused on this section: %s" % (pa["name"], "; ".join(fit["violations"])))
    geo = geo or WorldGeo(scene)
    if _bend_has_shaft(WorldGeo(scene, include_hidden=True), node):         # faces a neighbouring element already hid still count as roof
        raise KPError("bend '%s': there is a shaft over the bend square: shafts over bends are not supported (put the shaft on a run)" % name)
    box = bend_box(node, pa)
    sel = select_shell(scene, box, True, geo, floor_z=node["floor_z"])
    if not sel["ids"] and not avoid:                  # inside a network a neighbour may already have hidden every face of this box
        raise KPError("no 1999 face overlaps the bend box %s: nothing to replace (is the square right?)" % (box,))
    mat = blockout_material("KP_Blockout_" + pa["name"], (0.55, 0.38, 0.3, 1.0))
    main, keeps, me, st, n_un, rep = _replace_core(
        scene, name, sel, box, avoid or (), lambda: _build_bend_mesh(node, pa, name, ends), mat, "kp_bend",
        lambda st_, keeps_: {"square": list(node["square"]), "ax": node["ax"], "by": node["by"], "floor_z": node["floor_z"], "profile": pa["name"],
                             "old_poly": [[float(l), float(z)] for l, z in old_poly_rel(node["section"])], "ends": list(ends), "ztop": st_["ztop"],
                             "run_a": node.get("run_a"), "run_b": node.get("run_b"), "keeps": [k.name for k in keeps_]})
    _undo_push("kp bend_groin %s" % name)
    return {"name": name, "profile": pa["name"], "hidden_faces": len(sel["ids"]), "hidden_polys": sel["n_polys"], "unassigned": n_un,
            "straddlers": len(sel["straddlers"]), "keep_pieces": [k.name for k in keeps], "main_faces": len(me.polygons), "built": st, "shafts": [],
            "fit": {k: fit[k] for k in ("ok", "violations", "warnings", "stats")}, "check": rep, "ends": list(ends), "node": {k: node[k] for k in ("square", "ax", "by", "outer_corner", "inner_corner")}}


# ======================================================================================================================= gates (rusted bars) and rust bleed
def _axis_hits(tri, ia, il, pts):
    """rays along axis `ia` through the points pts (K, 2) = (lateral coordinate, z) against triangles tri (T, 3, 3): -> (enter, exit) (K,) = the lowest and the highest
    hit coordinate along the axis, NaN where the ray hits nothing"""
    pts = np.asarray(pts, float)
    A = tri[:, :, [il, 2]]
    ax = tri[:, :, ia]
    v0, v1, v2 = A[:, 0], A[:, 1], A[:, 2]
    den = (v1[:, 1] - v2[:, 1]) * (v0[:, 0] - v2[:, 0]) + (v2[:, 0] - v1[:, 0]) * (v0[:, 1] - v2[:, 1])
    ok = np.abs(den) > 1e-9
    enter = np.full(len(pts), np.nan)
    exit_ = np.full(len(pts), np.nan)
    for a in range(0, len(pts), 512):
        P = pts[a:a + 512]
        dx, dy = P[:, None, 0] - v2[None, :, 0], P[:, None, 1] - v2[None, :, 1]
        l0 = ((v1[:, 1] - v2[:, 1])[None] * dx + (v2[:, 0] - v1[:, 0])[None] * dy) / np.where(ok, den, 1.0)[None]
        l1 = ((v2[:, 1] - v0[:, 1])[None] * dx + (v0[:, 0] - v2[:, 0])[None] * dy) / np.where(ok, den, 1.0)[None]
        l2 = 1 - l0 - l1
        hit = ok[None] & (l0 >= -1e-9) & (l1 >= -1e-9) & (l2 >= -1e-9)
        h = l0 * ax[None, :, 0] + l1 * ax[None, :, 1] + l2 * ax[None, :, 2]
        hv = np.where(hit, h, np.nan)
        with np.errstate(all="ignore"):
            allnan = ~hit.any(axis=1)
            lo = np.where(allnan, np.nan, np.nanmin(np.where(hit, h, np.inf), axis=1))
            hi = np.where(allnan, np.nan, np.nanmax(np.where(hit, h, -np.inf), axis=1))
        enter[a:a + 512], exit_[a:a + 512] = lo, hi
    return enter, exit_


def _runs(mask):
    """contiguous True runs of a boolean array -> [(i0, i1)] inclusive"""
    out, i = [], 0
    while i < len(mask):
        if mask[i]:
            j = i
            while j + 1 < len(mask) and mask[j + 1]:
                j += 1
            out.append((i, j))
            i = j + 1
        else:
            i += 1
    return out


def survey_gate(scene, box, axis, geo=None, step=0.5, max_bar=8.0, wall_margin=6.0, z_mid=None):
    """measure a gate from the 1999 faces: the bars between the frame rims. `box` = {"min", "max"} around the gate (the slab of the bars along `axis`, the gate
    width across, floor to roof); `axis` the axis the bars are thin along ('x' for a gate in an x run). Rays along the axis at mid height find the lateral intervals
    that are hit; an interval narrower than max_bar and further than wall_margin from the box sides is a bar (the rims at the walls are wider or touch the sides).
    Each bar: its section polygon (hull of the entry / exit points in (axis coordinate, lateral)), its z extent (rays along the axis at every height: where the
    interval round the bar's centre stays narrow) and the whole 1999 BSP faces inside its column (what a replacement must hide).
    -> {"axis", "box", "bars": [{center_l, section, z0, z1, width, fids, polys}], "slab": (a_lo, a_hi)}"""
    _need_bpy()
    geo = geo or WorldGeo(scene)
    bmin, bmax = np.array(box["min"], float), np.array(box["max"], float)
    ia, il = _frame(axis)
    sel = np.all((geo.mx > bmin + EPS) & (geo.mn < bmax - EPS), axis=1)
    tri = geo.tri[sel]
    if not len(tri):
        raise KPError("survey_gate: no 1999 face in the box %s" % (box,))
    zm = float(z_mid) if z_mid is not None else float((bmin[2] + bmax[2]) / 2)
    lat = np.arange(bmin[il] + step / 2, bmax[il], step)
    en, ex = _axis_hits(tri, ia, il, np.stack([lat, np.full_like(lat, zm)], 1))
    occ = ~np.isnan(en)
    bars = []
    for i0, i1 in _runs(occ):
        lo, hi = lat[i0] - step / 2, lat[i1] + step / 2
        if hi - lo > max_bar or lo < bmin[il] + wall_margin or hi > bmax[il] - wall_margin:
            continue
        pts = [(en[k], lat[k]) for k in range(i0, i1 + 1)] + [(ex[k], lat[k]) for k in range(i0, i1 + 1)]
        sec = RU.hull(pts)
        cl = float((lo + hi) / 2)
        zs = np.arange(bmin[2] + 0.5, bmax[2], 1.0)
        lw = np.arange(cl - max_bar, cl + max_bar + 1e-6, step)
        pres = []
        for z in zs:
            e2, _ = _axis_hits(tri, ia, il, np.stack([lw, np.full_like(lw, z)], 1))
            o2 = ~np.isnan(e2)
            ci = int(np.argmin(np.abs(lw - cl)))
            if not o2[ci]:
                pres.append(False)
                continue
            a, b = ci, ci
            while a > 0 and o2[a - 1]:
                a -= 1
            while b < len(lw) - 1 and o2[b + 1]:
                b += 1
            pres.append((b - a + 1) * step <= max_bar + 1e-6)
        idx = np.nonzero(pres)[0]
        if not len(idx):
            continue
        z0, z1 = float(zs[idx[0]]) - 0.5, float(zs[idx[-1]]) + 0.5
        bars.append({"center_l": cl, "section": [[float(a), float(b)] for a, b in sec], "z0": z0, "z1": z1, "width": float(hi - lo)})
    if not bars:
        raise KPError("survey_gate: no bars found at z = %.0f in the box %s (bars are lateral intervals narrower than %.0f u that are not at the walls)" % (zm, box, max_bar))
    # whole 1999 BSP faces inside each bar's column
    a_lo = min(min(p[0] for p in b["section"]) for b in bars) - 0.5
    a_hi = max(max(p[0] for p in b["section"]) for b in bars) + 0.5
    for b in bars:
        lo = np.array([a_lo, b["center_l"] - b["width"] / 2 - 0.75, b["z0"] - 4.0])
        hi = np.array([a_hi, b["center_l"] + b["width"] / 2 + 0.75, b["z1"] + 4.0])
        lo3, hi3 = np.zeros(3), np.zeros(3)
        lo3[ia], lo3[il], lo3[2] = lo
        hi3[ia], hi3[il], hi3[2] = hi
        inside = np.all((geo.mn >= lo3 - EPS) & (geo.mx <= hi3 + EPS), axis=1)
        bad = set(np.unique(geo.fid[~inside & np.isin(geo.fid, geo.fid[inside])]).tolist())
        fids = sorted(set(np.unique(geo.fid[inside]).tolist()) - bad)
        m = np.isin(geo.fid, fids)
        polys = {}
        for oi, pi in zip(geo.obj_i[m], geo.poly[m]):
            polys.setdefault(geo.objs[oi], set()).add(int(pi))
        b["fids"] = [int(f) for f in fids]
        b["polys"] = {k: sorted(v) for k, v in polys.items()}
    return {"axis": axis, "box": {"min": tuple(map(float, bmin)), "max": tuple(map(float, bmax))}, "bars": bars, "slab": (float(a_lo), float(a_hi))}


def rusted_bars(scene, gate, name, corrosion=None, geo=None):
    """replace the 1999 bars of a surveyed gate (survey_gate) by RUSTED bars (kp_rust: necking, pits, scale bulges, flakes). The 1999 bar faces are copied
    nowhere, hidden whole and given to the new piece; the frame rims are not touched. One call, one undo step. The bulges and flakes stand up to
    corrosion.max_bulge u (default 1.0) in front of the old bar faces: the bars are collision, so this needs the author's OK (max_bulge 0 = nowhere in front).
    -> report dict (faces, hidden faces, per-bar stats)"""
    _need_bpy()
    kp.need_reference(scene)
    if any(o.get("kp_run_name") == name for o in kp.pieces(scene)):
        raise KPError("a piece named '%s' already exists: revert it first or pick another name" % name)
    rc = RU.params(corrosion)
    axis = gate["axis"]
    mb = _MeshBuilder()
    stats = []
    for bi, b in enumerate(gate["bars"]):
        bar = RU.build_bar(b["section"], b["z0"] - rc["end_extend"], b["z1"] + rc["end_extend"], rc, bi)
        R_, zs, per = bar["rings"], bar["zs"], bar["per"]
        m, n = R_.shape[0] - 1, R_.shape[1]
        cen = bar["centre"]
        for k in range(m):
            for j in range(n):
                j2 = (j + 1) % n
                q = [R_[k, j], R_[k + 1, j], R_[k + 1, j2], R_[k, j2]]
                ctr = np.mean(q, axis=0)
                out_dir = np.array([ctr[0] - cen[0], ctr[1] - cen[1], 0.0])
                ref = np.array(_world(axis, ctr[0] + out_dir[0] * 10, ctr[1] + out_dir[1] * 10, ctr[2]))
                uvs = [(per[j] / 16.0, zs[k] / 16.0), (per[j] / 16.0, zs[k + 1] / 16.0), (per[j + 1] / 16.0, zs[k + 1] / 16.0), (per[j + 1] / 16.0, zs[k] / 16.0)]
                mb.add([_world(axis, *p) for p in q], ref, None, uvs=uvs)
        for fl in bar["flakes"]:
            ctr = fl.mean(axis=0)
            ref = np.array(_world(axis, ctr[0] + (ctr[0] - cen[0]) * 10, ctr[1] + (ctr[1] - cen[1]) * 10, ctr[2]))
            mb.add([_world(axis, *p) for p in fl], ref, None, uvs=[(0, 0), (1, 0), (1, 1), (0, 1)])
        for zi, kz in ((m, 1), (0, -1)):                                        # caps: fans closing the ends (inside the frame rims)
            ring = [tuple(R_[zi, j]) for j in range(n)]
            ctr = np.array([cen[0], cen[1], R_[zi, 0, 2]])
            ref = np.array(_world(axis, ctr[0], ctr[1], ctr[2] + 10.0 * kz))
            for j in range(n):
                tri_ = [tuple(ctr), ring[j], ring[(j + 1) % n]]
                mb.add([_world(axis, *p) for p in tri_], ref, None, uvs=[(0, 0), (0.1, 0), (0.1, 0.1)])
        st = dict(bar["stats"])
        st["center_l"] = b["center_l"]
        stats.append(st)
    ids = sorted({f for b in gate["bars"] for f in b["fids"]})
    polys = {}
    for b in gate["bars"]:
        for k, v in b["polys"].items():
            polys.setdefault(k, set()).update(v)
    sel = {"box": gate["box"], "ids": ids, "polys": {k: sorted(v) for k, v in polys.items()}, "straddlers": [], "n_faces": len(ids), "n_polys": sum(len(v) for v in polys.values())}
    mat = blockout_material("KP_RustBar", (0.30, 0.15, 0.07, 1.0))
    mx_beyond = max(s["max_beyond_nominal"] for s in stats)

    def build():
        me = mb.mesh(name)
        return me, {"ring": len(me.polygons), "headwall": 0, "sleeve": 0, "ztop": float(gate["box"]["max"][2])}
    main, keeps, me, st_, n_un, rep = _replace_core(
        scene, name, sel, gate["box"], (), build, mat, "kp_gate",
        lambda st_, keeps_: {"axis": axis, "bars": [{"center_l": b["center_l"], "section": b["section"], "z0": b["z0"], "z1": b["z1"]} for b in gate["bars"]], "corrosion": rc,
                             "stats": stats, "max_beyond_nominal": mx_beyond, "slab": list(gate["slab"])})
    _undo_push("kp rusted_bars %s" % name)
    return {"name": name, "hidden_faces": len(ids), "hidden_polys": sel["n_polys"], "unassigned": n_un, "main_faces": len(me.polygons), "bars": stats, "max_beyond_nominal": mx_beyond,
            "max_bulge_param": rc["max_bulge"], "check": rep}


def _check_gate(obj):
    r = json.loads(obj["kp_gate"])
    me = obj.data
    return {"piece": obj.name, "kind": "gate", "ok": r["max_beyond_nominal"] <= r["corrosion"]["max_bulge"] + 0.05, "faces": len(me.polygons), "bars": len(r["bars"]),
            "max_beyond_nominal": r["max_beyond_nominal"], "max_bulge_param": r["corrosion"]["max_bulge"],
            "note": "bars are collision: bulges and flakes up to max_bulge u stand in front of the 1999 bar faces (needs the author's OK); 0 = nowhere in front"}


def rust_bleed(scene, run_name, a_gate, reach=22.0, zmax=60.0, seed=1, material=None):
    """the rust-bleed area under a gate, as GEOMETRY: the faces of the run `run_name` (a run, bend or any ring piece built by this module) within `reach` u of the
    gate plane `a_gate` (axial coordinate) and lower than `zmax` above the floor get their own material slot (default 'KP_RustBleed') so a material can be
    painted on exactly them. The edge is jagged: the length of the stain varies per brick course and its height per brick column (deterministic from `seed`).
    -> {faces, material, zones}"""
    _need_bpy()
    obj = bpy.data.objects.get(run_name)
    if obj is None or "kp_run" not in obj:
        raise KPError("rust_bleed: '%s' is not a run built by replace_run" % run_name)
    r = json.loads(obj["kp_run"])
    ia, il = _frame(r["axis"])
    me = obj.data
    mat = material or blockout_material("KP_RustBleed", (0.42, 0.2, 0.08, 1.0))
    if mat.name not in [m.name for m in me.materials if m]:
        me.materials.append(mat)
    slot = [m.name if m else None for m in me.materials].index(mat.name)
    n = len(me.polygons)
    co = np.empty(len(me.vertices) * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3).astype(np.float64)
    starts = np.empty(n, np.int32)
    me.polygons.foreach_get("loop_start", starts)
    cnt = np.empty(n, np.int32)
    me.polygons.foreach_get("loop_total", cnt)
    lv = np.empty(len(me.loops), np.int32)
    me.loops.foreach_get("vertex_index", lv)
    cen = np.add.reduceat(co[lv], starts, axis=0) / cnt[:, None]
    nrm = np.empty(n * 3, np.float32)
    me.polygons.foreach_get("normal", nrm)
    nrm = nrm.reshape(-1, 3)
    bp = RL.DEFAULTS["brick_pitch"]
    zrel = cen[:, 2] - r["floor_z"]
    d_a = np.abs(cen[:, ia] - a_gate)
    mi = np.empty(n, np.int32)
    me.polygons.foreach_get("material_index", mi)
    chosen = 0
    for p in range(n):
        if abs(nrm[p][ia]) > 0.5:                                   # headwalls
            continue
        col = int(math.floor(cen[p, ia] / bp))
        band = int(math.floor(zrel[p] / 7.5))
        length = reach * (0.45 + 0.55 * RL.hash01(seed, 41, band))
        height = zmax * (0.55 + 0.45 * RL.hash01(seed, 42, col))
        if d_a[p] <= length and zrel[p] <= height:
            mi[p] = slot
            chosen += 1
    me.polygons.foreach_set("material_index", mi)
    me.update()
    return {"faces": chosen, "material": mat.name, "of": n, "run": run_name, "a_gate": a_gate}



def _rollback(scene, created, hidden_rec):
    for oname, idx in hidden_rec.items():
        o = bpy.data.objects.get(oname)
        if o is not None and idx:
            kp.hide_faces(o, idx, False)
    for o in created:
        me = o.data
        bpy.data.objects.remove(o, do_unlink=True)
        if me is not None and me.users == 0:
            bpy.data.meshes.remove(me)


def revert(scene, piece_or_all="all"):
    """remove a run's pieces (main + trimmed copies) and unhide exactly the faces it hid, restoring their materials ('all' = every run).
    -> {reverted [names], unhidden polygons}"""
    _need_bpy()
    nbr_unhidden = 0
    for o in list(kp.pieces(scene)):               # re-baked neighbours first (they hide faces too)
        if "kp_nbr_hid" in o and (piece_or_all == "all" or o.get("kp_nbr_of") == piece_or_all or o.name == piece_or_all):
            for oname, idx in json.loads(o["kp_nbr_hid"]).items():
                ro = bpy.data.objects.get(oname)
                if ro is None:
                    raise KPError("reference object '%s' is gone: cannot unhide its faces" % oname)
                nbr_unhidden += kp.hide_faces(ro, idx, False)
            me = o.data
            bpy.data.objects.remove(o, do_unlink=True)
            if me is not None and me.users == 0:
                bpy.data.meshes.remove(me)
    names = sorted({o["kp_run_name"] for o in kp.pieces(scene) if "kp_run_name" in o})
    if piece_or_all != "all" and not names:
        _undo_push("kp revert")
        return {"reverted": [], "unhidden_polys": nbr_unhidden}
    if piece_or_all != "all":
        n = piece_or_all if isinstance(piece_or_all, str) else piece_or_all.name
        if n not in names:
            k = [o for o in kp.pieces(scene) if o.name == n and "kp_keep_of" in o]
            n = k[0]["kp_keep_of"] if k else n
        if n not in names:
            raise KPError("'%s' is not a run built by replace_run (runs: %s)" % (n, names))
        names = [n]
    n_un = 0
    for n in names:
        main = next(o for o in kp.pieces(scene) if o.get("kp_run_name") == n)
        rec = json.loads(main["kp_hid"])
        for oname, idx in rec.items():
            o = bpy.data.objects.get(oname)
            if o is None:
                raise KPError("reference object '%s' is gone: cannot unhide its faces" % oname)
            n_un += kp.hide_faces(o, idx, False)
        group = _group_objects(scene, n)
        for o in group:
            me = o.data
            bpy.data.objects.remove(o, do_unlink=True)
            if me is not None and me.users == 0:
                bpy.data.meshes.remove(me)
    _undo_push("kp revert")
    return {"reverted": names, "unhidden_polys": n_un + nbr_unhidden}


def _classify_faces(me, co, rel_fn, poly, boxes, skip_mask):
    """placement class of every polygon of a mesh: vectorised over all vertices + centres (chunked), the same rules as the per-face loop it replaced (severity max, a
    face that only breaks the rule for a jumping head is 'warn'). rel_fn(sample points (S, 3), face index per sample) -> (S, 2) (lateral, z above the floor);
    skip_mask: faces that are not classified ('end'). -> (class index per face, worst behind, worst front)"""
    n = len(me.polygons)
    starts = np.empty(n, np.int32)
    me.polygons.foreach_get("loop_start", starts)
    cnt = np.empty(n, np.int32)
    me.polygons.foreach_get("loop_total", cnt)
    lv = np.empty(len(me.loops), np.int32)
    me.loops.foreach_get("vertex_index", lv)
    V = co[lv]
    cen = np.add.reduceat(V, starts, axis=0) / cnt[:, None]
    face_of_loop = np.repeat(np.arange(n), cnt)
    P = np.concatenate([V, cen])
    face = np.concatenate([face_of_loop, np.arange(n)])
    keep = ~skip_mask[face]
    P, face = P[keep], face[keep]
    o = np.argsort(face, kind="stable")                      # the samples of one face together (its vertices first, its centre last)
    P, face = P[o], face[o]
    rel = rel_fn(P, face)
    sev_of = np.array([SEVERITY.get(c, 0) for c in CLS_NAMES])
    cls_idx = np.full(n, CLS_NAMES.index("end"), np.int32)
    worst = {"behind": 0.0, "front": 0.0}
    if len(P):
        cls_names, dist, strict_front = [], [], []
        for a in range(0, len(rel), 4000):
            c1, d1, _ = classify(poly, rel[a:a + 4000], boxes)
            c2, _, _ = classify(poly, rel[a:a + 4000], boxes, strict=True)
            cls_names += c1
            dist.append(d1)
            strict_front += [x in ("front", "far") for x in c2]
        dist = np.concatenate(dist)
        ci = np.array([CLS_NAMES.index(c) for c in cls_names], np.int32)
        sev = sev_of[ci]
        uf, first = np.unique(face, return_index=True)
        fmax = np.maximum.reduceat(sev, first)
        is_max = sev == np.repeat(fmax, np.diff(np.append(first, len(face))))
        idx = np.where(is_max, np.arange(len(face)), len(face))
        pick = np.minimum.reduceat(idx, first)
        c_face = ci[pick]
        sf = np.logical_or.reduceat(np.array(strict_front, bool), first)
        is_bad = np.isin(c_face, [CLS_NAMES.index("front"), CLS_NAMES.index("far")])
        c_face = np.where(~is_bad & sf, CLS_NAMES.index("warn"), c_face)
        cls_idx[uf] = c_face
        behind = ci == CLS_NAMES.index("behind")
        front = ci == CLS_NAMES.index("front")
        if behind.any():
            worst["behind"] = float(dist[behind].max())
        if front.any():
            worst["front"] = float((-dist[front]).max())
    return cls_idx, worst["behind"], worst["front"]


def _paint_check(me, cls_idx):
    n = len(me.polygons)
    at = me.attributes.get("kp_check_cls") or me.attributes.new("kp_check_cls", "INT", "FACE")
    at.data.foreach_set("value", cls_idx)
    ca = me.color_attributes.get("kp_check") or me.color_attributes.new("kp_check", "FLOAT_COLOR", "CORNER")
    cnt = np.empty(n, np.int32)
    me.polygons.foreach_get("loop_total", cnt)
    pal = np.array([CLS_COLORS[c] for c in CLS_NAMES], np.float32)
    ca.data.foreach_set("color", pal[np.repeat(cls_idx, cnt)].ravel())
    me.update()


def _mesh_world(obj):
    me = obj.data
    co = np.empty(len(me.vertices) * 3, np.float32)
    me.vertices.foreach_get("co", co)
    mw = np.array(obj.matrix_world, np.float64)
    return co.reshape(-1, 3).astype(np.float64) @ mw[:3, :3].T + mw[:3, 3], mw


def check(scene, piece, color=True):
    """placement check of a run or bend piece against the OLD section it replaced: per-face colour attribute `kp_check` (green on the plane, amber behind <= 8,
    red in front / > 8 behind / floor off the plane, blue free out of reach, purple only breaks the rule for a jumping head, grey ends), `kp_check_cls` per face.
    A bend is checked face by face against the section of the run whose half of the square the face lies in. -> report dict"""
    _need_bpy()
    obj = bpy.data.objects[piece] if isinstance(piece, str) else piece
    if "kp_bend" in obj:
        return _check_bend(obj, color)
    if "kp_gate" in obj:
        return _check_gate(obj)
    if "kp_run" not in obj:
        if "kp_keep_of" in obj:
            return {"piece": obj.name, "kind": "keep1999", "ok": True, "note": "exact trimmed copy of 1999 faces: on the plane by construction"}
        raise KPError("'%s' has no kp_run data: check() covers pieces built by replace_run / bend_groin (axis-aligned runs)" % obj.name)
    r = json.loads(obj["kp_run"])
    ia, il = _frame(r["axis"])
    me = obj.data
    poly = np.array([(l - r["lat"], z - r["floor_z"]) for l, z in r["old_poly"]])
    boxes = reach_boxes(poly)
    n = len(me.polygons)
    co, mw = _mesh_world(obj)
    nrm = np.empty(n * 3, np.float32)
    me.polygons.foreach_get("normal", nrm)
    nrm = nrm.reshape(-1, 3) @ mw[:3, :3].T
    end = np.abs(nrm[:, ia]) > 0.5
    cls_idx, w_behind, w_front = _classify_faces(me, co, lambda P, face: np.stack([P[:, il] - r["lat"], P[:, 2] - r["floor_z"]], axis=1), poly, boxes, end)
    counts = {c: int((cls_idx == k).sum()) for k, c in enumerate(CLS_NAMES)}
    zmin = float(co[:, 2].min())
    floor_off = abs(zmin - r["floor_z"]) > ON_PLANE
    if color:
        _paint_check(me, cls_idx)
    bad = counts["front"] + counts["far"]
    return {"piece": obj.name, "kind": "run", "ok": bad == 0 and not floor_off, "faces": n, "counts": counts, "front_faces": counts["front"], "far_faces": counts["far"],
            "jump_warning_faces": counts["warn"], "max_behind_in_reach": w_behind, "max_front_in_reach": w_front, "floor_off_plane": floor_off, "min_z": zmin, "floor_z": r["floor_z"]}


def _check_bend(obj, color=True):
    r = json.loads(obj["kp_bend"])
    x0, y0, x1, y1 = r["square"]
    cx, cy, ax, by = (x0 + x1) / 2, (y0 + y1) / 2, r["ax"], r["by"]
    me = obj.data
    poly = np.array(r["old_poly"], float)
    boxes = reach_boxes(poly)
    n = len(me.polygons)
    co, _mw = _mesh_world(obj)
    role = np.zeros(n, np.int32)
    ra = me.attributes.get("kp_role")
    if ra is not None:
        ra.data.foreach_get("value", role)

    def rel_fn(P, face):
        lat = np.where(role[face] == 0, P[:, 1] - cy, P[:, 0] - cx)
        return np.stack([lat, P[:, 2] - r["floor_z"]], axis=1)
    cls_idx, w_behind, w_front = _classify_faces(me, co, rel_fn, poly, boxes, role >= 2)
    counts = {c: int((cls_idx == k).sum()) for k, c in enumerate(CLS_NAMES)}
    zmin = float(co[:, 2].min())
    floor_off = abs(zmin - r["floor_z"]) > ON_PLANE
    if color:
        _paint_check(me, cls_idx)
    bad = counts["front"] + counts["far"]
    return {"piece": obj.name, "kind": "bend", "ok": bad == 0 and not floor_off, "faces": n, "counts": counts, "front_faces": counts["front"], "far_faces": counts["far"],
            "jump_warning_faces": counts["warn"], "max_behind_in_reach": w_behind, "max_front_in_reach": w_front, "floor_off_plane": floor_off, "min_z": zmin,
            "floor_z": r["floor_z"]}


def tidy(scene):
    """tool brushes (triggers, AI boundaries, clips) into the hidden collection 'KP Reference tool brushes', KP_Hidden faint. -> {moved, collection}"""
    _need_bpy()
    kp.need_reference(scene)
    cref = kp.get_coll(scene, kp.COLL_REF)
    tools = bpy.data.collections.get(COLL_TOOLS)
    if tools is None:
        tools = bpy.data.collections.new(COLL_TOOLS)
    if tools.name not in cref.children:
        cref.children.link(tools)
    moved = 0
    for o in list(bpy.data.objects):
        if o.type == "MESH" and is_tool_brush(o) and tools.name not in [c.name for c in o.users_collection]:
            for c in list(o.users_collection):
                c.objects.unlink(o)
            tools.objects.link(o)
            moved += 1
    tools.hide_render = True
    tools.hide_viewport = True
    def _hide_lc(l):
        if l.name == COLL_TOOLS:
            l.hide_viewport = True
            return True
        return any(_hide_lc(c) for c in l.children)
    for vl in scene.view_layers:
        _hide_lc(vl.layer_collection)
    hm = kp.hidden_material()
    hm.diffuse_color = (1.0, 0.1, 0.1, 0.06)
    return {"moved": moved, "collection": COLL_TOOLS, "tool_brushes": len(tools.objects)}


# ======================================================================================================================= leak and vault tests
def all_triangles(scene, include_hidden=False, solid_only=False, dressing=True):
    """every surface a ray can hit: the visible 1999 world (solid, water, alpha) and every mesh of KP Overlay (runs, bends, kept copies, dressing). solid_only
    leaves out water and alpha faces; dressing=False leaves out meshes tagged `kp_dressing` (hose, clips, lamps: what a clearance test measures AGAINST).
    -> (n, 3, 3)"""
    _need_bpy()
    g = WorldGeo(scene, include_hidden=include_hidden)
    parts = [g.tri] if solid_only else [g.tri, g.water_tri, g.alpha_tri]
    for o in kp.pieces(scene):
        if not dressing and o.get("kp_dressing"):
            continue
        me = o.data
        me.calc_loop_triangles()
        nt = len(me.loop_triangles)
        if not nt:
            continue
        vi = np.empty(nt * 3, np.int32)
        me.loop_triangles.foreach_get("vertices", vi)
        co = np.empty(len(me.vertices) * 3, np.float32)
        me.vertices.foreach_get("co", co)
        mw = np.array(o.matrix_world, np.float64)
        co = co.reshape(-1, 3).astype(np.float64) @ mw[:3, :3].T + mw[:3, 3]
        parts.append(co[vi.reshape(-1, 3)])
    return np.concatenate(parts)


def rays_escape(tri, origins, n_dirs=500, seed=1, window=1400.0, sky_boxes=()):
    """-> (rays that hit no triangle at all, rays cast, [missed per origin], [sky per origin]): random directions from each origin against two-sided triangles
    (Moller-Trumbore); only triangles within `window` u of the origin are used. A missed ray that climbs through an open shaft is not a leak: when it crosses
    z = 0 inside one of `sky_boxes` [(xmin, ymin, xmax, ymax)] (the S2 mouth) it is counted as sky, not as missed"""
    rng = np.random.default_rng(seed)
    mn, mx = tri.min(axis=1), tri.max(axis=1)
    missed, total, per, sky = 0, 0, [], []
    for o in origins:
        o = np.array(o, float)
        near = np.all((mx >= o - window) & (mn <= o + window), axis=1)
        t3 = tri[near]
        v0, e1, e2 = t3[:, 0], t3[:, 1] - t3[:, 0], t3[:, 2] - t3[:, 0]
        d = rng.normal(size=(n_dirs, 3))
        d /= np.linalg.norm(d, axis=1)[:, None]
        hit = np.zeros(n_dirs, bool)
        for k in range(0, len(t3), 3000):
            a, b, c = v0[k:k + 3000], e1[k:k + 3000], e2[k:k + 3000]
            with np.errstate(all="ignore"):
                pv = np.cross(d[:, None, :], c[None])
                det = (b[None] * pv).sum(-1)
                inv = 1.0 / det
                tv = o[None, None, :] - a[None]
                u = (tv * pv).sum(-1) * inv
                qv = np.cross(tv, b[None])
                v = (d[:, None, :] * qv).sum(-1) * inv
                t = (c[None] * qv).sum(-1) * inv
                ok = (np.abs(det) > 1e-9) & (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6) & (t > 1e-4)
            hit |= ok.any(axis=1)
        miss = ~hit
        ns = 0
        if sky_boxes and miss.any():
            dm = d[miss]
            up = dm[:, 2] > 1e-6
            tt = np.where(up, (0.0 - o[2]) / np.where(up, dm[:, 2], 1.0), -1.0)
            px, py = o[0] + dm[:, 0] * tt, o[1] + dm[:, 1] * tt
            in_box = np.zeros(len(dm), bool)
            for bx in sky_boxes:
                in_box |= (px >= bx[0]) & (px <= bx[2]) & (py >= bx[1]) & (py <= bx[3])
            sky_m = up & in_box
            ns = int(sky_m.sum())
            miss = miss.copy()
            idx = np.nonzero(miss)[0]
            miss[idx[sky_m]] = False
        m = int(miss.sum())
        missed += m
        total += n_dirs
        per.append(m)
        sky.append(ns)
    return missed, total, per, sky


def leak_test(scene, origins, n_dirs=500, seed=1, sky_boxes=()):
    """LEAK TEST (pitfall 16): random rays from points inside the vault must all hit a face (visible 1999 faces, the transparent end caps, water and every overlay
    piece count). Rays that leave through an open shaft mouth (sky_boxes) are counted apart. -> {ok, missed, total, sky, per_origin [(origin, missed)]}. Put origins
    on both sides of every joint to test the joints"""
    m, t, per, sky = rays_escape(all_triangles(scene), origins, n_dirs, seed, sky_boxes=sky_boxes)
    return {"ok": m == 0, "missed": m, "total": t, "sky": int(sum(sky)), "per_origin": [(tuple(o), k) for o, k in zip(origins, per)]}


def _inside_profile(rel_lat, rel_z, prof_pts, depth):
    return poly_signed_dist(np.asarray(prof_pts, float), np.stack([rel_lat, rel_z], axis=1)) < -depth


def inside_vault(pts, element, profile, depth=0.5):
    """mask of the points (n, 3) strictly inside the vault of a run (dict from make_run: axial inside (a0 + depth, a1 - depth), (lateral, z) inside the profile
    closed over the floor) or of a bend (node from make_bend: inside the square, region of run A or B by the groin diagonal)"""
    pts = np.asarray(pts, float)
    prof = np.asarray(load_profile(profile)["points"], float)
    if "square" in element:
        x0, y0, x1, y1 = element["square"]
        cx, cy, ax, by = element["cx"], element["cy"], element["ax"], element["by"]
        u, v = pts[:, 0] - cx, pts[:, 1] - cy
        a_side = ax * (u - ax * by * v) > 0
        lat = np.where(a_side, v, u)
        inq = (pts[:, 0] > x0 + depth) & (pts[:, 0] < x1 - depth) & (pts[:, 1] > y0 + depth) & (pts[:, 1] < y1 - depth)
        return inq & _inside_profile(lat, pts[:, 2] - element["floor_z"], prof, depth)
    ia, il = _frame(element["axis"])
    sec = element["section"]
    ok = (pts[:, ia] > element["a0"] + depth) & (pts[:, ia] < element["a1"] - depth)
    return ok & _inside_profile(pts[:, il] - sec["center_l"], pts[:, 2] - sec["floor_z"], prof, depth)


def vault_test(scene, element, profile, depth=0.5):
    """VAULT TEST (pitfall 16): the number of visible 1999 face samples (vertices, centres, edge midpoints) inside the new vault of a run or bend; 0 = nothing pokes in"""
    tri = WorldGeo(scene).tri
    samples = np.concatenate([tri.reshape(-1, 3), tri.mean(axis=1), (tri[:, 0] + tri[:, 1]) / 2, (tri[:, 1] + tri[:, 2]) / 2, (tri[:, 2] + tri[:, 0]) / 2])
    return int(inside_vault(samples, element, profile, depth).sum())


# ======================================================================================================================= views
def _ref_flags(scene):
    """objects to hide from renders: lights, empties, tool brushes"""
    out = []
    for o in bpy.data.objects:
        if o.type in ("LIGHT", "EMPTY") or (o.type == "MESH" and is_tool_brush(o)):
            out.append(o)
    return out


def _look_at(cam, eye, target):
    d = mathutils.Vector(target) - mathutils.Vector(eye)
    cam.location = eye
    cam.rotation_euler = d.to_track_quat("-Z", "Y").to_euler()


def views(scene, out_dir, names=("demo2", "demo30", "back", "end0", "end1"), run=None, size=(640, 480), light="STUDIO", color="MATERIAL", cavity=True, outline=True,
          cams=None, hide_alpha=False):
    """standard shots, Workbench, studio light with cavity and outlines: demo frames 2 and 30 (the demo camera), 'back' (from the run's far end looking back), 'end0' / 'end1'
    (standing at each end of the run looking in). Any demo frame: 'demo<N>' (demo12, demo46, ...). `cams` = {view name: (eye, target)} adds free cameras (a 90
    degree lens). 'check_<view>' draws the placement colours of check(). light: 'STUDIO' | 'FLAT' | 'MATCAP'; color: 'MATERIAL' | 'TEXTURE' (the texture colour
    of the reference faces) | 'OBJECT'. hide_alpha: also hide the alpha sprites (ladder rails, transparent end caps): Workbench draws their texture opaque.
    Lights, empties and tool brushes are hidden from the render and EVERY setting touched is restored (also on error).
    -> {name: png path}"""
    _need_bpy()
    kp.need_reference(scene)
    os.makedirs(out_dir, exist_ok=True)
    if run is None:
        mains = [o for o in kp.pieces(scene) if "kp_run" in o]
        run = json.loads(mains[0]["kp_run"]) if mains else None
    r, sh, im = scene.render, scene.display, scene.render.image_settings
    saved = dict(cav=sh.shading.show_cavity, outl=sh.shading.show_object_outline, engine=r.engine, rx=r.resolution_x, ry=r.resolution_y, rp=r.resolution_percentage, path=r.filepath, fmt=im.file_format, mode=im.color_mode,
                 cam=scene.camera, frame=scene.frame_current, light=sh.shading.light, color_type=sh.shading.color_type, film=r.film_transparent, use_border=r.use_border, vt=scene.view_settings.view_transform)
    hides = [(o, o.hide_render) for o in _ref_flags(scene)]
    if hide_alpha:
        hides += [(o, o.hide_render) for o in bpy.data.objects if o.type == "MESH" and "kingpin" in o and surface_kind(o) == "alpha" and (o, o.hide_render) not in hides]
    hmat = kp.hidden_material()
    saved_hm = tuple(hmat.diffuse_color)
    made_cam = None
    out = {}
    try:
        for o, _ in hides:
            o.hide_render = True
        r.engine = "BLENDER_WORKBENCH"
        r.resolution_x, r.resolution_y, r.resolution_percentage = size[0], size[1], 100
        r.film_transparent = False
        r.use_border = False
        im.file_format, im.color_mode = "PNG", "RGB"
        scene.view_settings.view_transform = "Standard"           # Filmic / AgX wash the flat colours out
        hmat.diffuse_color = (1.0, 0.1, 0.1, 0.0)                  # the faint red ghost of the replaced 1999 faces is not part of the picture
        sh.shading.light = light
        sh.shading.show_cavity = bool(cavity)
        sh.shading.show_object_outline = bool(outline)
        cam_data = bpy.data.cameras.new("kp_views_cam")
        cam_data.angle = math.radians(90)
        cam_data.clip_end = 30000.0
        made_cam = bpy.data.objects.new("kp_views_cam", cam_data)
        scene.collection.objects.link(made_cam)
        demo = saved["cam"]
        for full in names:
            nm = full[6:] if full.startswith("check_") else full
            sh.shading.color_type = "VERTEX" if full.startswith("check_") else color          # check_<view>: the placement colours of check()
            dm = re.fullmatch(r"demo(\d+)", nm)
            if dm:
                if demo is None:
                    raise KPError("the scene has no demo camera")
                scene.camera = demo
                scene.frame_set(int(dm.group(1)))
            elif cams and nm in cams:
                _look_at(made_cam, tuple(cams[nm][0]), tuple(cams[nm][1]))
                scene.camera = made_cam
            else:
                if run is None:
                    raise KPError("view '%s' needs a run (replace_run one first or pass run=)" % nm)
                ia, il = _frame(run["axis"])
                a0, a1, c, f = run["a0"], run["a1"], run["lat"], run["floor_z"]
                eye_z = f + PLAYER_EYE
                if nm == "back":
                    eye, tgt = _world(run["axis"], a1 - 8, c, eye_z), _world(run["axis"], a0, c, eye_z)
                elif nm == "end0":
                    eye, tgt = _world(run["axis"], a0 - 40, c, eye_z), _world(run["axis"], a1, c, eye_z)
                elif nm == "end1":
                    eye, tgt = _world(run["axis"], a1 + 40, c, eye_z), _world(run["axis"], a0, c, eye_z)
                else:
                    raise KPError("unknown view '%s'" % nm)
                _look_at(made_cam, eye, tgt)
                scene.camera = made_cam
            path = os.path.abspath(os.path.join(out_dir, "%s.png" % full))
            r.filepath = path
            bpy.ops.render.render(write_still=True)
            out[full] = path
    finally:
        for o, h in hides:
            o.hide_render = h
        if made_cam is not None:
            cd = made_cam.data
            bpy.data.objects.remove(made_cam, do_unlink=True)
            bpy.data.cameras.remove(cd)
        r.engine, r.resolution_x, r.resolution_y, r.resolution_percentage = saved["engine"], saved["rx"], saved["ry"], saved["rp"]
        r.filepath, im.file_format, im.color_mode = saved["path"], saved["fmt"], saved["mode"]
        r.film_transparent, r.use_border = saved["film"], saved["use_border"]
        sh.shading.light, sh.shading.color_type = saved["light"], saved["color_type"]
        scene.view_settings.view_transform = saved["vt"]
        hmat.diffuse_color = saved_hm
        sh.shading.show_cavity, sh.shading.show_object_outline = saved["cav"], saved["outl"]
        scene.camera = saved["cam"]
        scene.frame_set(saved["frame"])
    return out


# ======================================================================================================================= transitions and junctions
def transition(scene, at, profile_a, profile_b, axis, name="transition", floor_z=None, lat=None):
    """a headwall at axial position `at` between two profiles of the same run line (a section change belongs at a manhole / junction / chamber, not mid-run).
    Builds ONE mesh (name) of the faces that fill the region between the two outlines in the plane axis = at, facing the larger side's open end.
    Does not hide anything (replace_run of the two runs with ends=('headwall','open') / ('open','headwall') hides what they replace). -> report"""
    _need_bpy()
    pa, pb = load_profile(profile_a), load_profile(profile_b)
    if floor_z is None or lat is None:
        raise KPError("transition needs floor_z and lat (lateral centre) of the run line")
    A = np.array(pa["points"], float)
    B = np.array(pb["points"], float)
    big, small, side = (A, B, -1) if A[:, 1].max() >= B[:, 1].max() else (B, A, 1)
    small_poly = np.vstack([small, small[:1]])
    quads = _headwall_quads(big, small_poly)
    mb = _MeshBuilder()
    for q in quads:
        vs = [_world(axis, at, lat + l, floor_z + z) for l, z in q]
        mb.add(vs, np.array(_world(axis, at + side * 8, lat, floor_z + 40)), lambda v: ((v[1] if axis == "x" else v[0]) / 64.0, v[2] / 64.0))
    if not mb.faces:
        raise KPError("the two profiles have the same outline: no transition wall is needed")
    me = mb.mesh(name)
    me.materials.append(blockout_material("KP_Blockout_transition", (0.5, 0.45, 0.4, 1.0)))
    o = bpy.data.objects.new(name, me)
    kp.get_coll(scene, kp.COLL_OVL).objects.link(o)
    o["kp_hide_faces"] = []
    _undo_push("kp transition")
    return {"name": name, "faces": len(me.polygons), "at": at}


def junction(scene, kind, at_point, main_axis, main_profile, branch_profile, name="junction", floor_z=None, chamber_depth=0.0):
    """BASIC T or L junction block-out: where a branch run meets a main run, a flat plan view cut-out. kind 'T' (branch from one side) | 'L' (corner).
    Builds only the plan footprint check and returns the geometry needed to place the two runs (it does NOT hide or build faces: build each arm with
    replace_run(ends=('open', ...)) and close the joint with transition()). LIMITS: 90 degree joints only, equal floor level, no vault intersection
    surface (that needs a real boolean of the two vaults: later). -> {kind, footprint (x0, y0, x1, y1), arms [{axis, a0, a1, lat}]}"""
    if kind not in ("T", "L"):
        raise KPError("junction kind must be 'T' or 'L'")
    pm, pbr = load_profile(main_profile), load_profile(branch_profile)
    wm = np.ptp(np.asarray(pm["points"])[:, 0])
    wb = np.ptp(np.asarray(pbr["points"])[:, 0])
    x, y = float(at_point[0]), float(at_point[1])
    ba = "y" if main_axis == "x" else "x"
    half_m, half_b = wm / 2, wb / 2
    if main_axis == "x":
        fp = (x - half_b, y - half_m, x + half_b, y + half_m)
        arms = [{"axis": "x", "a0": None, "a1": x - half_b, "lat": y}, {"axis": "x", "a0": x + half_b, "a1": None, "lat": y}, {"axis": "y", "a0": y + half_m, "a1": None, "lat": x}]
    else:
        fp = (x - half_m, y - half_b, x + half_m, y + half_b)
        arms = [{"axis": "y", "a0": None, "a1": y - half_b, "lat": x}, {"axis": "y", "a0": y + half_b, "a1": None, "lat": x}, {"axis": "x", "a0": x + half_m, "a1": None, "lat": y}]
    if kind == "L":
        arms = [arms[0], arms[2]]
    return {"kind": kind, "name": name, "footprint": fp, "arms": arms, "note": "basic: arms are given as extents to feed replace_run; no vault intersection is built"}


# ======================================================================================================================= UI
if HAVE_BPY:
    def _run_from_scene(context):
        s = context.scene
        cur = context.scene.cursor.location
        return make_run(s, (cur.x, cur.y, cur.z), s.kp_mt_axis, a0=s.kp_mt_a0 if s.kp_mt_a0 != s.kp_mt_a1 else None,
                        a1=s.kp_mt_a1 if s.kp_mt_a0 != s.kp_mt_a1 else None, name=s.kp_mt_name)

    class _Op:
        bl_options = {"REGISTER", "UNDO"}

        def run_guarded(self, fn):
            try:
                msg = fn()
            except KPError as e:
                self.report({"ERROR"}, str(e))
                return {"CANCELLED"}
            self.report({"INFO"}, msg)
            return {"FINISHED"}

    class KPMT_OT_measure(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.measure", "Measure section at 3D cursor"

        def execute(self, context):
            def f():
                c = context.scene.cursor.location
                s = measure_section(context.scene, (c.x, c.y, c.z), context.scene.kp_mt_axis)
                return "section %.0f wide x %.0f high, floor z %.0f, %d corners, %d openings" % (s["width"], s["height"], s["floor_z"], len(s["polygon"]), len(s["openings"]))
            return self.run_guarded(f)

    class KPMT_OT_find_run(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.find_run", "Find run at 3D cursor"

        def execute(self, context):
            def f():
                c = context.scene.cursor.location
                r = find_run(context.scene, (c.x, c.y, c.z), context.scene.kp_mt_axis)
                context.scene.kp_mt_a0, context.scene.kp_mt_a1 = r["a0"], r["a1"]
                return "run %.0f .. %.0f, %d shafts, %d side openings" % (r["a0"], r["a1"], len(r["shafts"]), len(r["side_openings"]))
            return self.run_guarded(f)

    class KPMT_OT_replace(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.replace_run", "Replace run with profile"

        def execute(self, context):
            def f():
                s = context.scene
                r = replace_run(s, _run_from_scene(context), s.kp_mt_profile, s.kp_mt_name)
                return "%s: %d faces hidden, %d unassigned, %d kept copies" % (r["name"], r["hidden_faces"], r["unassigned"], len(r["keep_pieces"]))
            return self.run_guarded(f)

    class KPMT_OT_revert(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.revert", "Revert run (name above) / all"
        all: bpy.props.BoolProperty(default=False)

        def execute(self, context):
            return self.run_guarded(lambda: "reverted %s" % revert(context.scene, "all" if self.all else context.scene.kp_mt_name)["reverted"])

    class KPMT_OT_check(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.check", "Check placement (colours)"

        def execute(self, context):
            def f():
                o = context.active_object
                if o is None:
                    raise KPError("select a piece")
                r = check(context.scene, o)
                return "%s: %s" % (o.name, r.get("counts", r.get("note")))
            return self.run_guarded(f)

    class KPMT_OT_views(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.views", "Standard views"
        out: bpy.props.StringProperty(subtype="DIR_PATH", default="//views")

        def execute(self, context):
            return self.run_guarded(lambda: "wrote %s" % list(views(context.scene, bpy.path.abspath(self.out)).values()))

    class KPMT_OT_tidy(_Op, bpy.types.Operator):
        bl_idname, bl_label = "kpmt.tidy", "Tidy (tool brushes away)"

        def execute(self, context):
            return self.run_guarded(lambda: "moved %d tool brushes" % tidy(context.scene)["moved"])

    class VIEW3D_PT_kp_maptools(bpy.types.Panel):
        bl_label, bl_idname = "Kingpin map tools", "VIEW3D_PT_kp_maptools"
        bl_space_type, bl_region_type, bl_category = "VIEW_3D", "UI", "Kingpin"

        def draw(self, context):
            s, l = context.scene, self.layout
            l.prop(s, "kp_mt_axis")
            l.prop(s, "kp_mt_profile")
            l.prop(s, "kp_mt_name")
            l.prop(s, "kp_mt_a0")
            l.prop(s, "kp_mt_a1")
            for op in ("kpmt.measure", "kpmt.find_run", "kpmt.replace_run", "kpmt.check", "kpmt.views", "kpmt.tidy"):
                l.operator(op)
            l.operator("kpmt.revert", text="Revert this run").all = False
            l.operator("kpmt.revert", text="Revert ALL runs").all = True

    CLASSES = (KPMT_OT_measure, KPMT_OT_find_run, KPMT_OT_replace, KPMT_OT_revert, KPMT_OT_check, KPMT_OT_views, KPMT_OT_tidy, VIEW3D_PT_kp_maptools)
    SCENE_PROPS = {
        "kp_mt_axis": bpy.props.EnumProperty(name="Run axis", items=[("x", "x", ""), ("y", "y", "")], default="x"),
        "kp_mt_profile": bpy.props.StringProperty(name="Profile (file name)", default="brooklyn"),
        "kp_mt_name": bpy.props.StringProperty(name="Run name", default="run_a"),
        "kp_mt_a0": bpy.props.FloatProperty(name="Run start (axial)", default=0.0),
        "kp_mt_a1": bpy.props.FloatProperty(name="Run end (axial; = start: whole run)", default=0.0),
    }

    def register():
        for c in CLASSES:
            try:
                bpy.utils.register_class(c)
            except ValueError:
                pass
        for k, v in SCENE_PROPS.items():
            setattr(bpy.types.Scene, k, v)

    def unregister():
        for c in reversed(CLASSES):
            try:
                bpy.utils.unregister_class(c)
            except RuntimeError:
                pass
        for k in SCENE_PROPS:
            if hasattr(bpy.types.Scene, k):
                delattr(bpy.types.Scene, k)

    if __name__ == "__main__":
        kp.register()
        register()
