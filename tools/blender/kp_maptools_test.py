"""Headless tests of kp_maptools.py.

    blender -b --factory-startup --python tools/blender/kp_maptools_test.py -- [synthetic|pvh|all] --work DIR [--ref PV_H_REF.GLB]

synthetic: a small octagon tunnel (same 128 x 128 section as pv_h, 36 u chamfers) built in the test, with a roof shaft, long faces that straddle the run, a
water plane and a floor. pvh: a fresh import of pv_h_ref.glb, replace_run with the Brooklyn profile on x 904..1176, revert, the basket handle variant, a
refused profile, views. bend: a synthetic L bend (groin vault, joints, leak / vault tests, refusals). net: the cove profile, the hose, lamps, the network spec on the
synthetic world, and (when the author's spec is present) the real pv_h network with an exact revert. Exit code 1 on a failed check. Counts are printed."""
import argparse
import json
import math
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import bpy  # noqa: E402
import numpy as np  # noqa: E402

import kp_overlay as kp  # noqa: E402
import kp_maptools as mt  # noqa: E402
import kp_mapnet as mn  # noqa: E402

FAILS = []
DEFAULT_REF = os.environ.get("KP_PVH_REF", "pv_h_ref.glb")	# the pv_h reference export (outside the repo)
DEFAULT_SPEC = os.environ.get("KP_PVH_SPEC", "pv_h_network_spec.json")	# its network spec (outside the repo)


def check(name, cond, detail=""):
    print(("PASS  " if cond else "FAIL  ") + name + ((" : " + str(detail)) if detail != "" else ""))
    if not cond:
        FAILS.append(name)


def expect_error(name, fn, needle):
    try:
        fn()
    except kp.KPError as e:
        check(name, needle in str(e), str(e)[:200])
        return
    check(name, False, "no KPError raised")


# ----------------------------------------------------------------------------------------------------------------------- helpers
def snapshot(scene):
    """per world object: material name of every polygon + the hidden mask (what revert must restore exactly)"""
    out = {}
    for o in kp.ref_world_objects(scene):
        me = o.data
        names = [me.materials[p.material_index].name if p.material_index < len(me.materials) and me.materials[p.material_index] else None for p in me.polygons]
        out[o.name] = (names, kp.marked_hidden(o).tobytes(), len(me.polygons))
    return out


def tris_of(obj):
    me = obj.data
    me.calc_loop_triangles()
    nt = len(me.loop_triangles)
    vi = np.empty(nt * 3, np.int32)
    me.loop_triangles.foreach_get("vertices", vi)
    co = np.empty(len(me.vertices) * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3).astype(np.float64)
    mw = np.array(obj.matrix_world, np.float64)
    co = co @ mw[:3, :3].T + mw[:3, 3]
    return co[vi.reshape(-1, 3)]


def rays_escape(tri, origins, n_dirs=500, seed=1):
    """number of rays (from each origin, random directions) that hit no triangle at all (two-sided Moller-Trumbore)"""
    rng = np.random.default_rng(seed)
    v0, e1, e2 = tri[:, 0], tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0]
    missed = 0
    total = 0
    for o in origins:
        d = rng.normal(size=(n_dirs, 3))
        d /= np.linalg.norm(d, axis=1)[:, None]
        hit = np.zeros(n_dirs, bool)
        for s in range(0, len(tri), 3000):
            a, b, c = v0[s:s + 3000], e1[s:s + 3000], e2[s:s + 3000]
            with np.errstate(all="ignore"):
                pv = np.cross(d[:, None, :], c[None])
                det = (b[None] * pv).sum(-1)
                inv = 1.0 / det
                tv = np.array(o, float)[None, None, :] - a[None]
                u = (tv * pv).sum(-1) * inv
                qv = np.cross(tv, b[None])
                v = (d[:, None, :] * qv).sum(-1) * inv
                t = (c[None] * qv).sum(-1) * inv
            ok = (np.abs(det) > 1e-9) & (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6) & (t > 1e-4)
            hit |= ok.any(axis=1)
        missed += int((~hit).sum())
        total += n_dirs
    return missed, total


def inside_vault(pts, run, prof_pts, depth=0.5):
    """points (n, 3) strictly inside the vault: axial inside (a0 + depth, a1 - depth), (lateral, z) inside the profile closed over the floor"""
    ia, il = mt._frame(run["axis"])
    sec = run["section"]
    a = pts[:, ia]
    rel = np.stack([pts[:, il] - sec["center_l"], pts[:, 2] - sec["floor_z"]], axis=1)
    d = mt.poly_signed_dist(np.asarray(prof_pts, float), rel)
    return (a > run["a0"] + depth) & (a < run["a1"] - depth) & (d < -depth)


def visible_inside(scene, run, prof):
    tri = mt.WorldGeo(scene).tri
    samples = np.concatenate([tri.reshape(-1, 3), tri.mean(axis=1), (tri[:, 0] + tri[:, 1]) / 2, (tri[:, 1] + tri[:, 2]) / 2, (tri[:, 2] + tri[:, 0]) / 2])
    return int(inside_vault(samples, run, prof["points"]).sum())


def all_tris(scene, include_hidden=False):
    g = mt.WorldGeo(scene, include_hidden=include_hidden)
    return np.concatenate([g.tri, g.water_tri, g.alpha_tri] + [tris_of(o) for o in kp.pieces(scene)])


# ----------------------------------------------------------------------------------------------------------------------- synthetic world
def fresh():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    kp.register()
    mt.register()
    return bpy.context.scene


def build_synthetic(scene):
    """octagon tunnel along x (0..512), centre y = 0, floor z = 0, 128 wide x 128 high, 36 u chamfers; roof shaft x 224..288, |y| < 24 up to z = 300;
    a water plane at z = 8 (warp); the wall faces are single long faces (they straddle every run); a floor face; end walls"""
    cref = kp.get_coll(scene, kp.COLL_REF)
    kp.get_coll(scene, kp.COLL_OVL)
    kp.get_coll(scene, kp.COLL_LIGHTS)
    sect = [(28, 0), (64, 36), (64, 92), (28, 128), (-28, 128), (-64, 92), (-64, 36), (-28, 0)]
    faces = []        # (texture, [verts], kind)
    X0, X1 = 0.0, 512.0
    SX0, SX1, SW, SZ = 224.0, 288.0, 24.0, 300.0

    def quad(a0, a1, p, q):
        return [(a0, p[0], p[1]), (a1, p[0], p[1]), (a1, q[0], q[1]), (a0, q[0], q[1])]
    faces.append(("floor/f", quad(X0, X1, (-28, 0), (28, 0)), "floor"))
    names = ["lchamf_r", "wall_r", "uchamf_r", "roof", "uchamf_l", "wall_l", "lchamf_l"]
    for i in range(7):
        p, q = sect[i], sect[i + 1]
        if names[i] == "roof":
            faces.append(("walls/w_roof", quad(X0, SX0, p, q), "room"))
            faces.append(("walls/w_roof", quad(SX1, X1, p, q), "room"))
            faces.append(("walls/w_roofstrip", quad(SX0, SX1, (28, 128), (SW, 128)), "room"))
            faces.append(("walls/w_roofstrip", quad(SX0, SX1, (-SW, 128), (-28, 128)), "room"))
        else:
            faces.append(("walls/w_" + names[i], quad(X0, X1, p, q), "room"))
    shaft_c = np.array([256.0, 0.0, 200.0])
    faces.append(("shaft/s", [(SX0, -SW, 128), (SX1, -SW, 128), (SX1, -SW, SZ), (SX0, -SW, SZ)], "shaft"))
    faces.append(("shaft/s", [(SX0, SW, 128), (SX1, SW, 128), (SX1, SW, SZ), (SX0, SW, SZ)], "shaft"))
    faces.append(("shaft/s", [(SX0, -SW, 128), (SX0, SW, 128), (SX0, SW, SZ), (SX0, -SW, SZ)], "shaft"))
    faces.append(("shaft/s", [(SX1, -SW, 128), (SX1, SW, 128), (SX1, SW, SZ), (SX1, -SW, SZ)], "shaft"))
    faces.append(("shaft/cap", [(SX0, -SW, SZ), (SX1, -SW, SZ), (SX1, SW, SZ), (SX0, SW, SZ)], "shaft"))
    faces.append(("walls/w_end", [(X0, y, z) for y, z in sect], "end0"))
    faces.append(("walls/w_end", [(X1, y, z) for y, z in sect], "end1"))
    faces.append(("water/w", [(X0, -50, 8), (X1, -50, 8), (X1, 50, 8), (X0, 50, 8)], "water"))
    room_c = np.array([256.0, 0.0, 70.0])
    by_tex = {}
    for fid, (tex, vs, kind) in enumerate(faces):
        by_tex.setdefault(tex, []).append((fid, vs, kind))
    for tex, items in by_tex.items():
        verts, polys, ids = [], [], []
        for f, vs, kind in items:
            v = [np.array(x, float) for x in vs]
            n = sum(np.cross(v[i] - v[0], v[i + 1] - v[0]) for i in range(1, len(v) - 1))
            c = sum(v) / len(v)
            want = {"floor": np.array([0, 0, 1.0]), "water": np.array([0, 0, 1.0]), "end0": np.array([1.0, 0, 0]), "end1": np.array([-1.0, 0, 0]),
                    "shaft": shaft_c - c, "room": room_c - c}[kind]
            if np.dot(n, want) < 0:
                v = v[::-1]
            base = len(verts)
            verts += [tuple(x) for x in v]
            polys.append(tuple(range(base, base + len(v))))
            ids += [f] * len(v)
        me = bpy.data.meshes.new("m_" + tex.replace("/", "_"))
        me.from_pydata(verts, [], polys)
        me.update()
        at = me.attributes.new("_KP_FACE", "FLOAT", "POINT")
        at.data.foreach_set("value", np.array(ids, np.float32))
        me.uv_layers.new(name="UVMap")
        me.uv_layers.new(name="UVMap.001")
        me.materials.append(bpy.data.materials.new(tex))
        o = bpy.data.objects.new("w_" + tex.replace("/", "_"), me)
        warp = tex.startswith("water")
        o["kingpin"] = {"model": 0, "texture": tex, "area": 0, "surface": {"flags": 0, "flag_names": ["warp", "trans33"] if warp else [], "warp": warp, "sky": False},
                        "bsp": {"faces": [i[0] for i in items]}}
        cref.objects.link(o)
    scene["kp_map"] = "synth"
    scene["kp_map_sha256"] = "0" * 64
    kp.build_face_table(scene)


def test_synthetic(work):
    print("=== synthetic")
    sc = fresh()
    build_synthetic(sc)
    geo = mt.WorldGeo(sc)
    # --- profiles are files
    check("profile files shipped", {"brooklyn", "basket_handle", "rochester", "egg", "box", "circle"} <= set(mt.list_profiles()), mt.list_profiles())
    for n in mt.list_profiles():
        check("profile %s has json + svg" % n, all(os.path.isfile(os.path.join(mt.PROFILE_DIRS[0], n + e)) for e in (".json", ".svg")))
    p = json.load(open(os.path.join(mt.PROFILE_DIRS[0], "brooklyn.json")))
    check("brooklyn.json: polyline in game units with a source citation", len(p["points"]) == 29 and "Folwell" in p["source"] and p["open_at_floor"] is True, len(p["points"]))
    # --- measure: water ignored, floor on the bed, exact corners
    sec = mt.measure_section(sc, (100, 0, 40), "x", geo)
    check("measure: floor z = 0 (the water plane at 8 is not the floor)", abs(sec["floor_z"]) < 1e-6, sec["floor_z"])
    check("measure: water level reported separately", sec["water_z"] is not None and abs(sec["water_z"] - 8) < 1e-6, sec["water_z"])
    check("measure: 128 x 128", abs(sec["width"] - 128) < 1e-6 and abs(sec["height"] - 128) < 1e-6, (sec["width"], sec["height"]))
    check("measure: 8 corners, 4 chamfers", len(sec["polygon"]) == 8 and len(sec["chamfers"]) == 4, (len(sec["polygon"]), len(sec["chamfers"])))
    expected = {(28, 0), (64, 36), (64, 92), (28, 128), (-28, 128), (-64, 92), (-64, 36), (-28, 0)}
    got = {(round(l - sec["center_l"]), round(z)) for l, z in sec["polygon"]}
    check("measure: corners are the exact section corners", got == expected, got ^ expected)
    expect_error("measure: a point in the solid is refused", lambda: mt.measure_section(sc, (100, 500, 40), "x", geo), "not inside")
    sec_y = mt.measure_section(sc, (100, 0, 40), "x", geo)
    check("measure: repeatable", sec_y["polygon"] == sec["polygon"])
    # --- find_run
    run = mt.find_run(sc, (100, 0, 40), "x", geo=geo)
    check("find_run: extent 0 .. 512", abs(run["a0"]) <= 1.0 and abs(run["a1"] - 512) <= 1.0, (run["a0"], run["a1"]))
    sh = run["shafts"]
    check("find_run: one shaft with the right footprint and top", len(sh) == 1 and abs(sh[0]["a0"] - 224) < 0.2 and abs(sh[0]["a1"] - 288) < 0.2 and abs(sh[0]["l0"] + 24) < 0.2
          and abs(sh[0]["l1"] - 24) < 0.2 and abs(sh[0]["z_top"] - 300) < 0.1, sh)
    check("find_run: no side openings", run["side_openings"] == [], run["side_openings"])
    # --- select_shell: overlap, not centre; floor, water excluded
    run2 = mt.make_run(sc, (100, 0, 40), "x", a0=128, a1=384, name="r1", geo=geo)
    sel = mt.select_shell(sc, run2, geo=geo, profile="brooklyn")
    names = {}
    for o in kp.ref_world_objects(sc):
        for f in kp.poly_face_ids(o.data):
            names[int(f)] = o.name
    check("select_shell: no floor face", not any(names[i] == "w_floor_f" for i in sel["ids"]))
    check("select_shell: the roof face whose centre (x 112) is outside the run is selected (overlap, not centre)", any(names[i] == "w_walls_w_roof" for i in sel["ids"]))
    check("select_shell: water plane and end walls not selected", not any(names[i] in ("w_water_w", "w_walls_w_end") for i in sel["ids"]))
    check("select_shell: straddlers reported", len(sel["straddlers"]) >= 7, len(sel["straddlers"]))
    # --- replace_run
    snap0 = snapshot(sc)
    rep = mt.replace_run(sc, run2, "brooklyn", "r1")
    print("      report:", json.dumps({k: rep[k] for k in ("hidden_faces", "hidden_polys", "unassigned", "straddlers", "keep_pieces", "main_faces", "built")}, default=str))
    check("replace: 0 unassigned", rep["unassigned"] == 0)
    hidden, marked, deleted = kp.hidden_face_state(sc)
    a, un = kp.assign_hidden(sc, hidden, marked)
    check("replace: kp_overlay agrees, every hidden face is assigned", not un and sum(len(v) for v in a.values()) == len(hidden), (len(hidden), len(un)))
    check("replace: floor and water not hidden", not kp.marked_hidden(bpy.data.objects["w_floor_f"]).any() and not kp.marked_hidden(bpy.data.objects["w_water_w"]).any())
    keeps = [bpy.data.objects[n] for n in rep["keep_pieces"]]
    mats_ok = all(len(k.data.polygons) > 0 and all(k.data.materials[p.material_index] is not None and k.data.materials[p.material_index].name != kp.HIDDEN_MAT for p in k.data.polygons)
                  for k in keeps)
    check("replace: kept straddlers have real materials (copied before hiding)", mats_ok and len(keeps) >= 3, [(k.name, len(k.data.polygons)) for k in keeps])
    box = mt.run_box(run2, "brooklyn")
    bmin, bmax = np.array(box["min"]), np.array(box["max"])
    outside = True
    for k in keeps:
        c = tris_of(k).mean(axis=1)
        outside &= bool((~np.all((c > bmin + 1e-6) & (c < bmax - 1e-6), axis=1)).all())
    check("replace: every kept copy lies outside the run box (trimmed)", outside)
    prof = mt.load_profile("brooklyn")
    check("replace: no unhidden face inside the new vault", visible_inside(sc, run2, prof) == 0, visible_inside(sc, run2, prof))
    main = bpy.data.objects["r1"]
    check("replace: arch faces omitted under the shaft", not any(224 + 1 < p.center[0] < 288 - 1 and abs(p.center[1]) < 23 and p.normal[2] < -0.3 for p in main.data.polygons))
    check("replace: faces point inward (ring faces face the axis)",
          all(np.dot(np.array(p.normal), np.array([0, -p.center[1], 70.0 - p.center[2]])) > -1e-6 for p in main.data.polygons
              if abs(p.normal[0]) < 0.5 and not (222 < p.center[0] < 290 and abs(p.center[1]) < 40 and p.center[2] > 120)))
    check("replace: shaft sleeve faces were built", rep["built"]["sleeve"] > 0, rep["built"])
    origins = [(150, 0, 60), (200, 10, 90), (256, 0, 60), (256, 0, 200), (330, -10, 60), (370, 0, 100)]
    miss, tot = rays_escape(all_tris(sc), origins)
    check("replace: no ray from the run axis escapes to the void (%d rays)" % tot, miss == 0, miss)
    check("replace: placement check ok (no front / far faces, floor on the plane)", rep["check"]["ok"], rep["check"]["counts"])
    me = main.data
    check("check: colour attribute written", me.color_attributes.get("kp_check") is not None and me.attributes.get("kp_check_cls") is not None)
    # --- revert
    rv = mt.revert(sc, "r1")
    check("revert: face materials and hidden flags identical to before", snap0 == snapshot(sc), [k for k in snap0 if snap0[k] != snapshot(sc).get(k)][:3])
    check("revert: pieces gone", len(kp.pieces(sc)) == 0, [o.name for o in kp.pieces(sc)])
    check("revert: report", rv["reverted"] == ["r1"] and rv["unhidden_polys"] > 0, rv)
    # --- other profile + refusals
    r3 = mt.replace_run(sc, run2, "basket_handle", "r2")
    check("basket_handle variant builds", r3["unassigned"] == 0 and r3["check"]["ok"], (r3["hidden_faces"], r3["check"]["counts"]))
    mt.revert(sc, "all")
    check("revert all", snapshot(sc) == snap0)
    narrow = {"name": "narrow", "points": [[16, 0], [48, 36], [48, 92], [16, 128], [-16, 128], [-48, 92], [-48, 36], [-16, 0]], "open_at_floor": True}
    for bad in ("circle", "rochester", "egg", narrow):
        nm = bad if isinstance(bad, str) else bad["name"]
        expect_error("refused: %s (smaller than the old section)" % nm, lambda b=bad: mt.replace_run(sc, run2, b, "bad"), "IN FRONT")
        check("refused: %s changed nothing" % nm, snapshot(sc) == snap0 and not kp.pieces(sc))
    fb = mt.fit_profile("box", sec)
    check("box 128 x 96 is refused (its flat ceiling at 96 is in front of the old chamfers where a jumping player reaches)", not fb["ok"] and "IN FRONT" in fb["violations"][0], fb["violations"])
    fk = mt.fit_profile("brooklyn", sec)
    check("brooklyn fits and carries a strict-reading warning (the arch above the chamfer is > 8 u behind where a jumping head reaches)", fk["ok"] and fk["stats"]["n_jump_warnings"] > 0, fk["stats"])
    big = {"name": "big", "points": [[60, 0], [96, 36], [96, 130], [-96, 130], [-96, 36], [-60, 0]], "open_at_floor": True}
    expect_error("refused: too far behind within reach (192 wide)", lambda: mt.replace_run(sc, run2, big, "bad"), "behind the old plane")
    off = {"name": "off", "points": [[28, 6], [64, 36], [64, 92], [0, 156], [-64, 92], [-64, 36], [-28, 6]], "open_at_floor": True}
    expect_error("refused: floor off the plane", lambda: mt.replace_run(sc, run2, off, "bad"), "floor off plane")
    nonconv = {"name": "nc", "points": [[28, 0], [64, 60], [64, 40], [64, 92], [0, 150], [-64, 92], [-64, 36], [-28, 0]], "open_at_floor": True}
    expect_error("refused: not vertically convex", lambda: mt.replace_run(sc, run2, nonconv, "bad"), "not vertically convex")
    expect_error("refused: unknown profile", lambda: mt.replace_run(sc, run2, "nope", "bad"), "no profile")
    expect_error("refused: bad ends", lambda: mt.replace_run(sc, run2, "brooklyn", "bad", ends=("wall", "open")), "ends must be")
    expect_error("refused: section not constant over the extent", lambda: mt.make_run(sc, (100, 0, 40), "x", a0=-50, a1=100), "not constant")
    check("refusals changed nothing", snapshot(sc) == snap0 and not kp.pieces(sc))
    # --- whole run with open ends, and a run that cuts the shaft
    r4 = mt.replace_run(sc, mt.make_run(sc, (100, 0, 40), "x", name="whole", geo=geo), "brooklyn", "whole", ends=("keep", "open"))
    check("whole run (0..512) builds, 0 unassigned, no headwalls with keep / open ends", r4["unassigned"] == 0 and r4["check"]["ok"] and r4["built"]["headwall"] == 0, (r4["hidden_faces"], r4["built"]))
    mt.revert(sc, "whole")
    r5 = mt.replace_run(sc, mt.make_run(sc, (100, 0, 40), "x", a0=0, a1=256, name="clip", geo=geo), "brooklyn", "clip", ends=("keep", "open"))
    check("run that cuts the shaft: builds, 0 unassigned", r5["unassigned"] == 0, r5["built"])
    mt.revert(sc, "all")
    check("revert after both restores everything", snapshot(sc) == snap0)
    # --- a duplicate name is refused
    mt.replace_run(sc, run2, "brooklyn", "dup")
    expect_error("refused: duplicate run name", lambda: mt.replace_run(sc, run2, "brooklyn", "dup"), "already exists")
    mt.revert(sc, "all")
    # --- drawings: fit and refusal are visible (red where a rule breaks)
    d1 = mt.draw_section("brooklyn", sec, os.path.join(work, "draw_brooklyn.svg"))
    d2 = mt.draw_section(narrow, sec, os.path.join(work, "draw_narrow_refused.svg"))
    d3 = d1
    t1, t2 = open(d1["svg"]).read(), open(d2["svg"]).read()
    check("draw_section: a jump-only violation is purple", 'stroke="#8e44ad"' in open(d3["svg"]).read())
    check("draw_section: fit says FITS and has no red stroke", "FITS" in t1 and 'stroke="#d62828" stroke-width="4"' not in t1)
    mt.draw_section("box", sec, os.path.join(work, "draw_box_refused.svg"))
    check("draw_section: refusal says REFUSED and draws red", "REFUSED" in t2 and 'stroke="#d62828" stroke-width="4"' in t2)
    check("draw_section: dashed old section, player box, eye, reach line, scale bar", all(x in t1 for x in ('stroke-dasharray="9,5"', "eye 64", "reach 72", "0 - 32 - 64 u")))
    check("draw_plan writes svg", os.path.getsize(mt.draw_plan([run], os.path.join(work, "plan.svg"), route=[(10, 0), (500, 0)])) > 500)
    # --- views restore every setting
    mt.replace_run(sc, run2, "brooklyn", "r1")
    cam = bpy.data.objects.new("democam", bpy.data.cameras.new("demo"))
    sc.collection.objects.link(cam)
    cam.location = (40, 0, 60)
    cam.rotation_euler = (math.radians(90), 0, math.radians(-90))
    sc.camera = cam
    lamp = bpy.data.objects.new("lamp", bpy.data.lights.new("lamp", "POINT"))
    sc.collection.objects.link(lamp)

    def state():
        s = sc
        return (s.render.engine, s.render.resolution_x, s.render.resolution_y, s.render.filepath, s.camera.name, s.frame_current, s.display.shading.light,
                s.display.shading.color_type, s.display.shading.show_cavity, s.display.shading.show_object_outline, lamp.hide_render, s.render.image_settings.file_format,
                s.render.film_transparent, s.render.resolution_percentage)
    before = state()
    out = mt.views(sc, os.path.join(work, "views_syn"), names=("demo2", "back", "check_back", "end0", "end1"), size=(320, 240))
    check("views: 5 images written", len(out) == 5 and all(os.path.getsize(p) > 100 for p in out.values()), list(out))
    check("views: every setting restored", before == state(), (before, state()))
    check("views: lights hidden from render restored, no helper camera left", lamp.hide_render is False and "kp_views_cam" not in bpy.data.objects)
    # an error inside views must restore too
    expect_error("views: an unknown view fails early", lambda: mt.views(sc, os.path.join(work, "views_syn"), names=("sideways",), size=(160, 120)), "unknown view")
    check("views: settings restored after the error", before == state())
    # --- tidy
    tb = bpy.data.objects.new("bmodel_1_trigger_once", bpy.data.meshes.new("tb"))
    tb["kingpin"] = {"model": 1, "entity": {"classname": "trigger_once"}, "primitives": []}
    kp.get_coll(sc, kp.COLL_REF).objects.link(tb)
    t = mt.tidy(sc)
    check("tidy: tool brush moved to the hidden collection", t["moved"] >= 1 and tb.users_collection[0].name == mt.COLL_TOOLS and tb.users_collection[0].hide_render, t)
    mt.revert(sc, "all")
    # --- transition + junction
    tr = mt.transition(sc, 128, "brooklyn", "basket_handle", "x", floor_z=0.0, lat=0.0)
    check("transition: headwall faces between two profiles", tr["faces"] > 0, tr)
    bpy.data.objects.remove(bpy.data.objects["transition"], do_unlink=True)
    jn = mt.junction(sc, "T", (300, 0, 0), "x", "brooklyn", "brooklyn")
    check("junction: T footprint and 3 arms (basic)", len(jn["arms"]) == 3 and abs((jn["footprint"][2] - jn["footprint"][0]) - 128) < 1e-6, jn)
    # --- operators
    sc.cursor.location = (100, 0, 40)
    check("operator kpmt.measure runs", bpy.ops.kpmt.measure() == {"FINISHED"})
    check("operator kpmt.find_run runs and fills the extent", bpy.ops.kpmt.find_run() == {"FINISHED"} and sc.kp_mt_a1 > 500)
    sc.kp_mt_a0, sc.kp_mt_a1, sc.kp_mt_name = 128, 384, "op_run"
    check("operator kpmt.replace_run runs", bpy.ops.kpmt.replace_run() == {"FINISHED"} and "op_run" in bpy.data.objects)
    check("operator kpmt.revert (all) runs and restores", bpy.ops.kpmt.revert(all=True) == {"FINISHED"} and "op_run" not in bpy.data.objects and snapshot(sc) == snap0)


# ----------------------------------------------------------------------------------------------------------------------- pv_h
def test_pvh(work, ref):
    print("=== pv_h")
    sc = fresh()
    rr = kp.open_reference(ref, sc)
    print("      open_reference:", {k: rr[k] for k in ("map", "objects", "world_faces")})
    geo = mt.WorldGeo(sc)
    sec = mt.measure_section(sc, (1000, 1472, -200), "x", geo)
    check("pv_h: measured floor is the bed z = -256 (water -240 ignored)", abs(sec["floor_z"] + 256) < 0.01 and sec["water_z"] is not None and abs(sec["water_z"] + 240) < 0.01,
          (sec["floor_z"], sec["water_z"]))
    check("pv_h: section 128 x 128, 8 corners, 4 chamfers of 36", abs(sec["width"] - 128) < 0.01 and abs(sec["height"] - 128) < 0.01 and len(sec["polygon"]) == 8
          and len(sec["chamfers"]) == 4 and all(abs(c["dl"] - 36) < 0.01 and abs(c["dz"] - 36) < 0.01 for c in sec["chamfers"]), (sec["width"], sec["height"], sec["chamfers"]))
    run = mt.make_run(sc, (1000, 1472, -200), "x", a0=904, a1=1176, name="run_a", geo=geo)
    s0 = run["shafts"][0] if run["shafts"] else {}
    check("pv_h: shaft S1 found: x 1088..1152, y 1440..1504, top 192 (survey)", len(run["shafts"]) == 1 and abs(s0["a0"] - 1088) < 0.2 and abs(s0["a1"] - 1152) < 0.2
          and abs(s0["l0"] - 1440) < 0.2 and abs(s0["l1"] - 1504) < 0.2 and abs(s0["z_top"] - 192) < 0.2, run["shafts"])
    fr = mt.find_run(sc, (1000, 1472, -200), "x", geo=geo)
    print("      find_run: %.0f .. %.0f, shafts %d, side openings %s" % (fr["a0"], fr["a1"], len(fr["shafts"]), [(o["side"], o["a0"], o["a1"]) for o in fr["side_openings"]]))
    check("pv_h: find_run covers the session run 904..1176", fr["a0"] <= 904 and abs(fr["a1"] - 1176) <= 1.0)
    snap0 = snapshot(sc)
    rep = mt.replace_run(sc, run, "brooklyn", "run_a")
    print("      COUNTS: hidden BSP faces %d (%d triangles), straddlers %d, keep pieces %s, main faces %d, built %s, check %s"
          % (rep["hidden_faces"], rep["hidden_polys"], rep["straddlers"], rep["keep_pieces"], rep["main_faces"], rep["built"], rep["check"]["counts"]))
    check("pv_h: replace_run brooklyn, 0 unassigned", rep["unassigned"] == 0)
    hidden, marked, deleted = kp.hidden_face_state(sc)
    a, un = kp.assign_hidden(sc, hidden, marked)
    check("pv_h: all %d hidden faces assigned to the pieces (0 unassigned)" % len(hidden), not un and len(hidden) == rep["hidden_faces"], (len(hidden), len(un)))
    prof = mt.load_profile("brooklyn")
    check("pv_h: no unhidden face intersects the new vault", visible_inside(sc, run, prof) == 0, visible_inside(sc, run, prof))
    keeps = [bpy.data.objects[n] for n in rep["keep_pieces"]]
    check("pv_h: kept straddlers have real materials", len(keeps) >= 1 and all(k.data.materials[p.material_index] is not None and k.data.materials[p.material_index].name != kp.HIDDEN_MAT
                                                                           for k in keeps for p in k.data.polygons), [(k.name, len(k.data.polygons)) for k in keeps])
    box = mt.run_box(run, prof)
    bmin, bmax = np.array(box["min"]), np.array(box["max"])
    outside = all(bool((~np.all((tris_of(k).mean(axis=1) > bmin + 1e-6) & (tris_of(k).mean(axis=1) < bmax - 1e-6), axis=1)).all()) for k in keeps)
    check("pv_h: kept copies lie outside the run box (trimmed at x = 904 / 1176)", outside)
    floor_faces = []
    for o in kp.ref_world_objects(sc):
        me = o.data
        co = np.empty(len(me.vertices) * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        for p in me.polygons:
            c = co[list(p.vertices)]
            if c[:, 2].max() < -255.5 and c[:, 0].max() > 904 and c[:, 0].min() < 1176 and abs(c[:, 1].mean() - 1472) < 40:
                floor_faces.append((o.name, p.index))
    check("pv_h: floor (bed z -256) faces in the run are untouched", len(floor_faces) > 0 and not any(kp.marked_hidden(bpy.data.objects[n])[i] for n, i in floor_faces), len(floor_faces))
    water = [o for o in kp.ref_world_objects(sc) if mt.surface_kind(o) == "water"]
    check("pv_h: the water surface is never hidden", len(water) > 0 and not any(kp.marked_hidden(o).any() for o in water), [o.name for o in water])
    origins = [(930, 1472, -200), (1000, 1480, -190), (1120, 1472, -200), (1120, 1472, -150), (1120, 1472, -100), (1170, 1465, -200)]
    miss, tot = rays_escape(all_tris(sc), origins, 600)
    miss0, _ = rays_escape(all_tris(sc, include_hidden=True), origins, 600)
    check("pv_h: no ray from the run axis escapes to the void (%d rays; hidden faces counted as present: %d escape)" % (tot, miss0), miss == 0, miss)
    check("pv_h: placement check ok", rep["check"]["ok"], rep["check"]["counts"])
    mt.tidy(sc)
    out = mt.views(sc, os.path.join(work, "views_pvh"), names=("demo2", "demo30", "back", "end0", "end1", "check_back"))
    check("pv_h: views written", len(out) == 6 and all(os.path.getsize(p) > 1000 for p in out.values()), list(out))
    mt.revert(sc, "run_a")
    check("pv_h: revert restores the exact prior state (materials, hidden flags)", snap0 == snapshot(sc), [k for k in snap0 if snap0[k] != snapshot(sc).get(k)][:3])
    r2 = mt.replace_run(sc, run, "basket_handle", "run_b")
    check("pv_h: basket_handle variant builds", r2["unassigned"] == 0 and r2["check"]["ok"], (r2["hidden_faces"], r2["check"]["counts"]))
    mt.revert(sc, "all")
    check("pv_h: revert after basket_handle exact", snapshot(sc) == snap0)
    narrow = {"name": "narrow", "points": [[16, 0], [48, 36], [48, 92], [16, 128], [-16, 128], [-48, 92], [-48, 36], [-16, 0]], "open_at_floor": True}
    expect_error("pv_h: a profile smaller than the old section is refused (96 wide)", lambda: mt.replace_run(sc, run, narrow, "bad"), "IN FRONT")
    check("pv_h: refusal changed nothing", snapshot(sc) == snap0 and not kp.pieces(sc))
    mt.draw_section("brooklyn", sec, os.path.join(work, "pvh_section_brooklyn.svg"))
    mt.draw_section("basket_handle", sec, os.path.join(work, "pvh_section_basket_handle.svg"))
    mt.draw_section(narrow, sec, os.path.join(work, "pvh_section_narrow_refused.svg"))
    mt.draw_section("box", sec, os.path.join(work, "pvh_section_box_refused.svg"))
    mt.draw_plan([fr], os.path.join(work, "pvh_plan_run.svg"))


# ----------------------------------------------------------------------------------------------------------------------- cove profile
def test_cove(work):
    print("=== cove profile")
    sec = {"polygon": [(28, 0), (64, 36), (64, 92), (28, 128), (-28, 128), (-64, 92), (-64, 36), (-28, 0)], "center_l": 0.0, "floor_z": 0.0}
    check("brooklyn_cove ships as json + svg", "brooklyn_cove" in mt.list_profiles() and all(os.path.isfile(os.path.join(mt.PROFILE_DIRS[0], "brooklyn_cove" + e)) for e in (".json", ".svg")))
    d = mt.build_brooklyn_cove()
    onfile = json.load(open(os.path.join(mt.PROFILE_DIRS[0], "brooklyn_cove.json")))
    check("brooklyn_cove.json is what the builder makes (the file is the drawing)", onfile["points"] == d["points"] and onfile["params"]["cove_bow"] == 7.99, len(d["points"]))
    pts = np.array(d["points"], float)
    a, b = np.array([28.0, 0.0]), np.array([64.0, 36.0])
    arc = pts[:13]
    check("cove: the arc runs through both chamfer ends", np.allclose(arc[0], a, atol=1e-3) and np.allclose(arc[-1], b, atol=1e-3))
    mid_chord = (a + b) / 2
    bow = float(np.abs((arc - mid_chord) @ (np.array([1.0, -1.0]) / math.sqrt(2))).max())
    check("cove: bowed 7.99 u behind the chamfer line (the file value, so the float test of the 8 u rule passes)", abs(bow - 7.99) < 0.02, bow)
    R = (36 * math.sqrt(2)) ** 2 / 4 / (2 * 7.99) + 7.99 / 2
    check("cove: radius about 44.5 u", abs(R - 44.5) < 0.1, R)
    check("cove: mirror symmetric", np.allclose(pts[:, 0][::-1], -pts[:, 0], atol=1e-3) and np.allclose(pts[:, 1][::-1], pts[:, 1], atol=1e-3))
    f = mt.fit_profile("brooklyn_cove", sec)
    check("cove: fits the pv_h section (no front, no far), max behind in reach 7.99", f["ok"] and f["stats"]["n_front"] == 0 and f["stats"]["n_far"] == 0 and 7.9 < f["stats"]["max_behind_in_reach"] < 8.0, f["stats"])
    check("cove: the jump-only zone is a warning, not a refusal", f["stats"]["n_jump_warnings"] > 0 and f["warnings"])
    over = mt.build_brooklyn(cove_bow=8.6)
    fo = mt.fit_profile(over, sec)
    check("cove: a bow of 8.6 u is refused (more than 8 u behind)", not fo["ok"] and "behind" in fo["violations"][0], fo["violations"])
    rz = mt.resized_profile(mt.load_profile("brooklyn_cove"), cove_bow=4.0)
    nrm = np.array([1.0, -1.0]) / math.sqrt(2)
    bow4 = float(np.abs((np.array(rz["points"][:13]) - mid_chord) @ nrm).max())
    check("cove: parametric (resized_profile cove_bow 4 gives a 4 u bow)", abs(bow4 - 4.0) < 0.02 and len(rz["points"]) == 51, bow4)
    bh = mt.build_basket_handle(cove_bow=7.99)
    check("cove: the basket handle takes cove_bow too and fits", mt.fit_profile(bh, sec)["ok"] and len(bh["points"]) > len(mt.build_basket_handle()["points"]))
    dr = mt.draw_section("brooklyn_cove", sec, os.path.join(work, "draw_brooklyn_cove.svg"))
    t = open(dr["svg"]).read()
    check("cove: draw_section says FITS, draws the cove (amber behind) and the purple jump zone", "FITS" in t and 'stroke="#e09b0a"' in t and 'stroke="#8e44ad"' in t)
    check("cove: the old profiles are unchanged (brooklyn = 29 points, straight chamfers)", len(mt.build_brooklyn()["points"]) == 29 and mt.build_brooklyn()["points"][:2] == [[28.0, 0.0], [64.0, 36.0]])


# ----------------------------------------------------------------------------------------------------------------------- synthetic L bend
OCT = {"name": "oct", "points": [(28, 0), (64, 36), (64, 92), (28, 128), (-28, 128), (-64, 92), (-64, 36), (-28, 0)], "open_at_floor": True}


def test_rebake(work):
    print("=== re-baked neighbours, short names, shared rules")
    import kp_overlay_rules as R
    check("rules: the toolkit's numbers ARE the shared ones", (mt.MAX_BEHIND, mt.FRONT_TOL, mt.COVE_BOW, mt.PLAYER_H, mt.JUMP) == (R.MAX_BEHIND, R.FRONT_TOL, R.COVE_BOW, R.PLAYER_H, R.JUMP))
    sc = fresh()
    build_synthetic(sc)
    snap0 = snapshot(sc)
    geo = mt.WorldGeo(sc)
    run = mt.make_run(sc, (100, 0, 40), "x", a0=128, a1=384, name="r1", geo=geo)
    rep = mt.replace_run(sc, run, "brooklyn_cove", "r1", ends=("headwall", "headwall"), geo=geo)
    names = [o.name for o in kp.pieces(sc)]
    check("keep pieces get short names (keep_<run>_<texture>)", all(len(n) <= 32 for n in names) and any(n.startswith("keep_r1_") for n in names), names)
    box = mt.run_box(run, "brooklyn_cove")
    r = mt.rebake_neighbours(sc, [box], name="syn", floors=True, radius=0.0)
    check("rebake: the floor face under the run is copied (1 face) and its original hidden", r["n_floor"] == 1 and r["n_other"] == 0 and len(r["pieces"]) == 1, r)
    pc = bpy.data.objects[r["pieces"][0]]
    check("rebake: the copy is an exact copy of the floor (same vertices) with the game texture", pc.get("kp_texture") == "floor/f" and len(pc.data.polygons) == 1
          and np.allclose(sorted(tuple(np.round(v.co, 6)) for v in pc.data.vertices), sorted(tuple(np.round(v.co, 6)) for v in bpy.data.objects["w_floor_f"].data.vertices)),
          (pc.get("kp_texture"), len(pc.data.polygons)))
    check("rebake: the original floor is hidden and the copy owns its id", bool(kp.marked_hidden(bpy.data.objects["w_floor_f"]).all()) and list(pc["kp_hide_faces"]) == [0], list(pc["kp_hide_faces"]))
    water = bpy.data.objects["w_water_w"]
    check("rebake: water stays 1999 (never copied, never hidden)", not kp.marked_hidden(water).any() and not any("water" in o.name for o in kp.pieces(sc)))
    hidden, marked, deleted = kp.hidden_face_state(sc)
    a, un = kp.assign_hidden(sc, hidden, marked)
    check("rebake: every hidden face belongs to a piece (0 unassigned)", not un, un)
    # the neighbours: radius 40 around the run pulls in the end face next to it? (the run ends at 384, the end wall is at 512)
    r2 = mt.rebake_neighbours(sc, [box], name="syn2", floors=False, radius=140.0)
    check("rebake: radius > 0 takes the other visible solid faces within it (the far end wall at 512 is 128 away)", r2["n_other"] >= 1 and any(o.startswith("nbr_syn2") for o in r2["pieces"]), r2)
    check("rebake: nothing is taken twice (hidden faces are not selected again)", not (set(r2["ids"]) & set(r["ids"])), (r["ids"], r2["ids"]))
    tt = mn.network_totals(sc)
    check("rebake: totals count the neighbour pieces", tt["neighbour_pieces"] == len(r["pieces"]) + len(r2["pieces"]) and tt["unassigned"] == 0, tt)
    rv = mt.revert(sc, "all")
    check("rebake: revert restores the 1999 faces exactly and removes every piece", snapshot(sc) == snap0 and not kp.pieces(sc), rv)
    # spec validation
    base = {"name": "t", "profile": "brooklyn_cove", "runs": [{"name": "A", "axis": "x", "point": [250, 64, 40]}]}
    mn.validate_spec({**base, "rebake": {"floors": True, "radius": 24}})
    expect_error("spec: rebake with an unknown key is refused", lambda: mn.validate_spec({**base, "rebake": {"walls": 1}}), "'rebake' must be an object")
    expect_error("spec: a negative rebake radius is refused", lambda: mn.validate_spec({**base, "rebake": {"radius": -1}}), "rebake.radius")


def build_synthetic_bend(scene, arm=192.0):
    """an L bend of the 128 x 128 octagon, mitred like the 1999 one: square x 0..128, y 0..128, floor z 0; run A leaves to the +x side (x 128 .. 128 + arm), run B to the
    -y side (y 0 .. -arm); outer corner (0, 128), inner corner (128, 0). Single long faces (they straddle every box); the floor is one L polygon; end walls; no water"""
    cref = kp.get_coll(scene, kp.COLL_REF)
    kp.get_coll(scene, kp.COLL_OVL)
    kp.get_coll(scene, kp.COLL_LIGHTS)
    node = {"name": "syn", "square": (0.0, 0.0, 128.0, 128.0), "cx": 64.0, "cy": 64.0, "hw": 64.0, "ax": 1, "by": -1, "floor_z": 0.0, "ceil_z": 128.0,
            "section": {"polygon": [(l + 64.0, z) for l, z in OCT["points"]], "center_l": 64.0, "floor_z": 0.0}}
    faces = []
    for vs, role in mt._bend_faces(node, mt.load_profile(OCT), ("keep", "keep"), arm_len=arm):
        faces.append(("walls/w%d" % (len(faces) % 5), vs, "room"))
    a_end, b_end = 128.0 + arm, -arm
    floor_poly = [(36.0, 92.0, 0.0), (a_end, 92.0, 0.0), (a_end, 36.0, 0.0), (92.0, 36.0, 0.0), (92.0, b_end, 0.0), (36.0, b_end, 0.0)]
    faces.append(("floor/f", floor_poly, "floor"))
    faces.append(("walls/end_a", [(a_end, 64 + l, z) for l, z in OCT["points"]], "endA"))
    faces.append(("walls/end_b", [(64 + l, b_end, z) for l, z in OCT["points"]], "endB"))
    inside = np.array([64.0, 64.0, 51.0])                 # on the axis of both barrels: inward for every strip face
    by_tex = {}
    for fid, (tex, vs, kind) in enumerate(faces):
        by_tex.setdefault(tex, []).append((fid, vs, kind))
    for tex, items in by_tex.items():
        verts, polys, ids = [], [], []
        for f, vs, kind in items:
            v = [np.array(x, float) for x in vs]
            n = sum(np.cross(v[i] - v[0], v[i + 1] - v[0]) for i in range(1, len(v) - 1))
            c = sum(v) / len(v)
            want = {"floor": np.array([0, 0, 1.0]), "endA": np.array([-1.0, 0, 0]), "endB": np.array([0, 1.0, 0]), "shaft": np.array([64.0, 64.0, 200.0]) - c, "room": inside - c}[kind]
            if np.dot(n, want) < 0:
                v = v[::-1]
            base = len(verts)
            verts += [tuple(x) for x in v]
            polys.append(tuple(range(base, base + len(v))))
            ids += [f] * len(v)
        me = bpy.data.meshes.new("m_" + tex.replace("/", "_"))
        me.from_pydata(verts, [], polys)
        me.update()
        at = me.attributes.new("_KP_FACE", "FLOAT", "POINT")
        at.data.foreach_set("value", np.array(ids, np.float32))
        me.uv_layers.new(name="UVMap")
        me.uv_layers.new(name="UVMap.001")
        me.materials.append(bpy.data.materials.new(tex))
        o = bpy.data.objects.new("w_" + tex.replace("/", "_"), me)
        o["kingpin"] = {"model": 0, "texture": tex, "area": 0, "surface": {"flags": 0, "flag_names": [], "warp": False, "sky": False}, "bsp": {"faces": [i[0] for i in items]}}
        cref.objects.link(o)
    scene["kp_map"] = "synth_bend"
    scene["kp_map_sha256"] = "1" * 64
    kp.build_face_table(scene)
    return node


def bend_runs(sc, geo, arm=192.0):
    ra = mt.make_run(sc, (250, 64, 40), "x", a0=128.0, a1=64.0 + 64.0 + arm, name="A", geo=geo)
    rb = mt.make_run(sc, (64, -100, 40), "y", a0=-arm, a1=0.0, name="B", geo=geo)
    return ra, rb


def test_bend(work):
    print("=== synthetic bend")
    sc = fresh()
    build_synthetic_bend(sc)
    geo = mt.WorldGeo(sc)
    # the synthetic world agrees with the real thing: a section across each arm is the 128 octagon
    ra, rb = bend_runs(sc, geo)
    check("bend: the arm runs measure as the 128 x 128 octagon", ra["section"]["width"] == 128 and len(ra["section"]["polygon"]) == 8 and rb["section"]["width"] == 128, (ra["section"]["width"], rb["section"]["width"]))
    node = mt.make_bend(sc, "N", ra, rb)
    check("make_bend: square 0..128, x arm on the +x side, y arm on the -y side, outer corner (0, 128), inner corner (128, 0)",
          node["square"] == (0.0, 0.0, 128.0, 128.0) and node["ax"] == 1 and node["by"] == -1 and node["outer_corner"] == (0.0, 128.0) and node["inner_corner"] == (128.0, 0.0), {k: node[k] for k in ("square", "ax", "by", "outer_corner", "inner_corner")})
    expect_error("make_bend: two runs along x are refused", lambda: mt.make_bend(sc, "bad", ra, ra), "one run along x and one run along y")
    far = mt.make_run(sc, (300, 64, 40), "x", a0=200.0, a1=300.0, name="far", geo=geo)
    expect_error("make_bend: a run that does not reach the square is refused", lambda: mt.make_bend(sc, "bad", far, rb), "does not end at the bend square")
    snap0 = snapshot(sc)
    P = "brooklyn_cove"
    bxs = {"A": mt.run_box(ra, P), "B": mt.run_box(rb, P), "N": mt.bend_box(node, P)}
    check("bend_box: exact on the two arm sides, padded on the outer sides", bxs["N"]["max"][0] == 128.0 and bxs["N"]["min"][1] == 0.0 and bxs["N"]["min"][0] == -mt.PAD and bxs["N"]["max"][1] == 128.0 + mt.PAD, bxs["N"])
    # --- build in the "wrong" order too (bend last): the avoid boxes make the order irrelevant
    rA = mt.replace_run(sc, ra, P, "A", ends=("open", "headwall"), avoid=[bxs["N"], bxs["B"]])
    rB = mt.replace_run(sc, rb, P, "B", ends=("headwall", "open"), avoid=[bxs["N"], bxs["A"]])
    rN = mt.bend_groin(sc, node, P, P, "N", ends=("open", "open"), avoid=[bxs["A"], bxs["B"]])
    print("      bend report:", json.dumps({k: rN[k] for k in ("hidden_faces", "hidden_polys", "unassigned", "straddlers", "keep_pieces", "main_faces", "built")}, default=str), rN["check"]["counts"])
    check("bend: 0 unassigned (runs and bend)", rA["unassigned"] == 0 and rB["unassigned"] == 0 and rN["unassigned"] == 0)
    hidden, marked, deleted = kp.hidden_face_state(sc)
    a, un = kp.assign_hidden(sc, hidden, marked)
    check("bend: kp_overlay agrees: every hidden face is assigned to exactly one piece", not un and sum(len(v) for v in a.values()) == len(hidden), (len(hidden), len(un)))
    check("bend: placement check ok (no front, no far faces; floor on the plane)", rN["check"]["ok"] and rN["check"]["front_faces"] == 0 and rN["check"]["far_faces"] == 0, rN["check"]["counts"])
    check("bend: strict-reading purple zone present and max behind in reach <= 8", rN["check"]["jump_warning_faces"] > 0 and rN["check"]["max_behind_in_reach"] < 8.0, rN["check"]["max_behind_in_reach"])
    check("bend: vault test 0 for the bend and both runs (no 1999 face pokes in)", mt.vault_test(sc, node, P) == 0 and mt.vault_test(sc, ra, P) == 0 and mt.vault_test(sc, rb, P) == 0,
          (mt.vault_test(sc, node, P), mt.vault_test(sc, ra, P), mt.vault_test(sc, rb, P)))
    # kept copies: none may lie inside any element's box (the avoid boxes), all outside
    keeps = [o for o in kp.pieces(sc) if "kp_keep_of" in o]
    bad = 0
    for k in keeps:
        c = tris_of(k).mean(axis=1)
        for bx in bxs.values():
            bad += int(np.all((c > np.array(bx["min"]) + 1e-6) & (c < np.array(bx["max"]) - 1e-6), axis=1).sum())
    check("bend: no kept 1999 copy pokes into any element box (%d copies)" % len(keeps), bad == 0, bad)
    # the joints: profile vertices of the run end and the bend arm coincide
    main_n, main_a = bpy.data.objects["N"], bpy.data.objects["A"]

    def edge_pts(obj, axis_i, val):
        co = np.array([tuple(v.co) for v in obj.data.vertices])
        return {tuple(np.round(p, 3)) for p in co[np.abs(co[:, axis_i] - val) < 1e-6]}
    ea, en = edge_pts(main_a, 0, 128.0), edge_pts(main_n, 0, 128.0)
    check("bend joint (x = 128): the run end and the bend arm share every profile vertex (no gap)", len(en) > 20 and en <= ea, (len(en), len(ea)))
    eb, enb = edge_pts(bpy.data.objects["B"], 1, 0.0), edge_pts(main_n, 1, 0.0)
    check("bend joint (y = 0): the run end and the bend arm share every profile vertex (no gap)", len(enb) > 20 and enb <= eb, (len(enb), len(eb)))
    # leak test across the joints, and the test of the test
    org = [(64, 64, 60), (64, 64, 130), (20, 100, 50), (110, 20, 50), (124, 60, 60), (132, 60, 60), (60, 4, 60), (60, -4, 60), (250, 64, 50), (64, -100, 60), (10, 118, 100), (118, 10, 100)]
    lt = mt.leak_test(sc, org, 500)
    check("bend: leak test: no ray from %d points (both sides of both joints, the corners) escapes (%d rays)" % (len(org), lt["total"]), lt["ok"], lt["per_origin"])
    gap_obj = bpy.data.objects["N"]
    keep_faces = [p.index for p in gap_obj.data.polygons if p.center[1] > 90 and p.center[2] > 100]
    me = gap_obj.data
    bm = bmesh_from(me)
    import bmesh as _bm
    _bm.ops.delete(bm, geom=[f for f in bm.faces if f.index in set(keep_faces)], context="FACES")
    bm.to_mesh(me)
    bm.free()
    lt2 = mt.leak_test(sc, [(64, 100, 60)], 500)
    check("bend: the leak test finds %d deleted arch faces (it tests something)" % len(keep_faces), len(keep_faces) > 0 and not lt2["ok"] and lt2["missed"] > 0, (len(keep_faces), lt2["missed"]))
    # --- revert is exact
    mt.revert(sc, "all")
    check("bend: revert all restores every material and hidden flag exactly", snapshot(sc) == snap0 and not kp.pieces(sc))
    # --- order independence: bend first
    mt.bend_groin(sc, node, P, P, "N", ends=("open", "open"), avoid=[bxs["A"], bxs["B"]])
    mt.replace_run(sc, ra, P, "A", ends=("open", "headwall"), avoid=[bxs["N"], bxs["B"]])
    mt.replace_run(sc, rb, P, "B", ends=("headwall", "open"), avoid=[bxs["N"], bxs["A"]])
    lt3 = mt.leak_test(sc, org[:9], 300)
    hid3, mk3, _ = kp.hidden_face_state(sc)
    check("bend: built bend first: 0 unassigned and no leak", not kp.assign_hidden(sc, hid3, mk3)[1] and lt3["ok"], lt3["missed"])
    mt.revert(sc, "N")
    check("bend: revert one bend by name", "N" not in {o.get("kp_run_name") for o in kp.pieces(sc)} and any(o.get("kp_run_name") == "A" for o in kp.pieces(sc)))
    mt.revert(sc, "all")
    check("bend: back to the original", snapshot(sc) == snap0)
    # --- refusals
    expect_error("bend: different profiles on the two arms are refused", lambda: mt.bend_groin(sc, node, "brooklyn_cove", "basket_handle", "bad"), "same profile")
    narrow = {"name": "narrow", "points": [[16, 0], [48, 36], [48, 92], [16, 128], [-16, 128], [-48, 92], [-48, 36], [-16, 0]], "open_at_floor": True}
    expect_error("bend: a profile smaller than the old section is refused", lambda: mt.bend_groin(sc, node, narrow, narrow, "bad"), "IN FRONT")
    expect_error("bend: bad ends", lambda: mt.bend_groin(sc, node, P, P, "bad", ends=("wall", "open")), "ends must be")
    check("bend: refusals changed nothing", snapshot(sc) == snap0 and not kp.pieces(sc))
    mt.bend_groin(sc, node, P, P, "dupe")
    expect_error("bend: duplicate name refused", lambda: mt.bend_groin(sc, node, P, P, "dupe"), "already exists")
    mt.revert(sc, "all")
    # --- headwall arms (not joined to a run)
    rh = mt.bend_groin(sc, node, P, P, "H", ends=("headwall", "headwall"))
    check("bend: arms closed with headwalls build, 0 unassigned, check ok", rh["unassigned"] == 0 and rh["check"]["ok"] and rh["built"]["headwall"] > 0, rh["built"])
    mt.revert(sc, "all")
    # --- free cameras in views
    mt.replace_run(sc, ra, P, "A", ends=("open", "headwall"), avoid=[bxs["N"], bxs["B"]])
    mt.bend_groin(sc, node, P, P, "N", avoid=[bxs["A"], bxs["B"]])
    vv = mt.views(sc, os.path.join(work, "views_bend"), names=("bend_a", "check_bend_a"), size=(160, 90), cams={"bend_a": ((150, 100, 60), (20, 120, 60))})
    check("views: free cameras (cams=) and check_<name>", len(vv) == 2 and all(os.path.getsize(q) > 200 for q in vv.values()), list(vv))
    mt.revert(sc, "all")
    # --- a shaft over a bend square is found (unit test on hand-made roof triangles: a roof with a 28 u hole, a shaft wall and a cap above it; and a solid roof)
    import types

    def quad(x0, y0, x1, y1, z):
        return [[(x0, y0, z), (x1, y0, z), (x1, y1, z)], [(x0, y0, z), (x1, y1, z), (x0, y1, z)]]
    roof_hole = quad(0, 0, 128, 50, 128) + quad(0, 78, 128, 128, 128) + quad(0, 50, 50, 78, 128) + quad(78, 50, 128, 78, 128) + quad(50, 50, 78, 78, 260)
    roof_solid = quad(0, 0, 128, 128, 128) + quad(50, 50, 78, 78, 260)
    mk = lambda t: types.SimpleNamespace(tri=np.array(t, float), mn=np.array(t, float).min(axis=1), mx=np.array(t, float).max(axis=1))   # noqa: E731
    check("bend: a shaft over the bend square is detected (and a solid roof is not)", mt._bend_has_shaft(mk(roof_hole), node) and not mt._bend_has_shaft(mk(roof_solid), node))


def bmesh_from(me):
    import bmesh as _bm
    bm = _bm.new()
    bm.from_mesh(me)
    bm.faces.ensure_lookup_table()
    return bm


# ----------------------------------------------------------------------------------------------------------------------- hose, lamps, network spec
def test_net(work, spec_path=None, ref=None):
    print("=== hose, lamps, network spec")
    # ---- pure geometry of the centre line
    route = [[0, 0, 0], {"p": [100, 0, 0], "fillet": 16.0, "saddle": True}, [100, 100, 0]]
    cl = mn.hose_centerline(route, 2.0, 2.0, sag=0.0, clip_pitch=46.0)
    pts = cl["points"]
    arc = cl["arcs"][0]
    rr = np.linalg.norm(pts[arc["i0"]:arc["i1"] + 1] - arc["centre"], axis=1)
    check("hose: a fillet is a circular arc of the given radius (R 16 round a right angle)", abs(rr.max() - 16) < 1e-6 and abs(rr.min() - 16) < 1e-6 and len(cl["arcs"]) == 1, (rr.min(), rr.max()))
    seg = np.diff(pts, axis=0)
    seg /= np.linalg.norm(seg, axis=1)[:, None]
    turn = np.degrees(np.arccos(np.clip((seg[:-1] * seg[1:]).sum(1), -1, 1)))
    check("hose: no kink (the largest turn between samples is below 15 degrees)", turn.max() < 15, turn.max())
    check("hose: the arc starts 16 u before the corner and ends 16 u after it (tangent length R)", np.allclose(pts[arc["i0"]], [84, 0, 0], atol=1e-6) and np.allclose(pts[arc["i1"]], [100, 16, 0], atol=1e-6))
    cl = mn.hose_centerline(route, 2.0, 2.0, sag=3.0, clip_pitch=46.0)
    pts = cl["points"]
    sup = cl["supports"]
    zs = pts[:, 2]
    legs = [(a, b) for a, b in zip(sup[:-1], sup[1:]) if not cl["arc"][a + 1:b].any() and b - a > 4]
    mid = [zs[(a + b) // 2] for a, b in legs]
    check("hose: sags between supports (the deepest mid-span dips about 3 u at a full clip pitch) and is level at every clip", min(mid) < -2.0 and all(abs(zs[k]) < 1e-9 for k in cl["clips"]), (min(mid), len(cl["clips"])))
    expect_error("hose: a fillet bigger than the legs is refused", lambda: mn.hose_centerline([[0, 0, 0], {"p": [10, 0, 0], "fillet": 16.0}, [10, 10, 0]], 2.0), "fillet radius")
    expect_error("hose: a clip anchor off the route is refused", lambda: mn.hose_centerline(route, 2.0, clips=[[50, 30, 0]]), "clip anchor")
    # ---- the spec is validated before anything is built
    base = {"name": "t", "profile": "brooklyn_cove", "runs": [{"name": "A", "axis": "x", "point": [250, 64, 40]}, {"name": "B", "axis": "y", "point": [64, -100, 40]}]}
    expect_error("spec: an unknown top-level key is refused", lambda: mn.validate_spec({**base, "colour": 1}), "unknown keys")
    # the 'dressing' section (kp_dressing: props, decals, marks of a map) rides in the network spec file: validate_spec / load_spec accept it and leave it alone
    dres = {**base, "dressing": {"name": "t_dressing", "keep_out": [], "reach": [], "decal_offset": 0.25}}
    check("spec: a 'dressing' section is accepted by validate_spec and load_spec and returned untouched", mn.validate_spec(dres)["dressing"]["name"] == "t_dressing" and mn.load_spec(dres)["dressing"]["decal_offset"] == 0.25)
    expect_error("spec: a misspelt 'dressings' key is still refused", lambda: mn.validate_spec({**base, "dressings": {}}), "unknown keys")
    expect_error("spec: an unknown profile is refused", lambda: mn.validate_spec({**base, "profile": "nope"}), "does not exist")
    expect_error("spec: a bend that names a run which is not there is refused", lambda: mn.validate_spec({**base, "bends": [{"name": "N", "runs": ["A", "Z"]}]}), "not in 'runs'")
    expect_error("spec: a bend of two x runs is refused", lambda: mn.validate_spec({**base, "runs": [base["runs"][0], {**base["runs"][0], "name": "A2"}], "bends": [{"name": "N", "runs": ["A", "A2"]}]}), "one x run and one y run")
    expect_error("spec: duplicate names are refused", lambda: mn.validate_spec({**base, "runs": [base["runs"][0], base["runs"][0]]}), "duplicate")
    expect_error("spec: a lamp without a bulb height is refused", lambda: mn.validate_spec({**base, "lamps": [{"name": "L", "xy": [1, 1], "crown_z": 1}]}), "lamp needs")
    # ---- the synthetic network
    sc = fresh()
    build_synthetic_bend(sc)
    snap0 = snapshot(sc)
    spec = {"name": "syn_net", "profile": "brooklyn_cove",
            "runs": [{"name": "A", "axis": "x", "point": [250, 64, 40], "a0": 128.0, "a1": 320.0, "ends": ["open", "headwall"]},
                     {"name": "B", "axis": "y", "point": [64, -100, 40], "a0": -192.0, "a1": 0.0, "ends": ["headwall", "open"]}],
            "bends": [{"name": "N", "runs": ["A", "B"], "ends": ["open", "open"]}],
            "hose": {"name": "hose", "diameter": 4.0, "clip_pitch": 46.0, "sag": 3.0,
                     "route": [[300, 123, 46], {"p": [5, 123, 46], "fillet": 16.0, "saddle": True}, [5, -150, 46]],
                     "reach": [[0, -200, 330, 130]], "clear": [{"name": "a ladder volume", "min": [200, 40, 0], "max": [230, 80, 100]}]},
            "lamps": [{"name": "LA", "xy": [64, 64], "bulb_z": 134.0, "crown_z": 156.0}, {"name": "LB", "xy": [200, 64], "bulb_z": 134.0, "crown_z": 156.0}]}
    rep = mn.build_network(sc, spec)
    tt = rep["totals"]
    print("      network totals:", tt, "hose:", {k: rep["hose"][k] for k in ("length", "clips", "saddles", "faces")}, "check:", {k: rep["hose"]["check"][k] for k in ("ok", "max_standoff", "max_standoff_saddle", "min_clear")})
    check("net: 0 unassigned, 3 main pieces, vault tests 0, leak test ok", tt["unassigned"] == 0 and tt["main_pieces"] == 3 and all(v == 0 for v in rep["vault"].values()) and rep["leak"]["ok"], (tt, rep["vault"], rep["leak"]["missed"]))
    check("net: hose built with clips, a saddle on the corner arc, no floating clips", rep["hose"]["clips"] >= 6 and rep["hose"]["saddles"] == 1 and not rep["hose"]["floating_clips"], rep["hose"])
    hc = rep["hose"]["check"]
    print("      hose check:", hc["violations"])
    check("net: the hose passes the placement check up to the corner arc (stands off <= 8 u on the straights, <= 12 u on the saddled arc)", hc["max_standoff"] <= 8.05 and hc["max_standoff_saddle"] <= 12.05 and hc["in_cove"] == 0, (hc["max_standoff"], hc["max_standoff_saddle"], hc["violations"]))
    check("net: dressing is tagged and has no hide list", all(o.get("kp_dressing") and list(o["kp_hide_faces"]) == [] for o in kp.pieces(sc) if o.get("kp_hose") or o.get("kp_lamp")))
    check("net: the hose is a curve (source) and a bevelled mesh with faces", bpy.data.objects["hose_curve"].type == "CURVE" and bpy.data.objects["hose"].type == "MESH" and len(bpy.data.objects["hose"].data.polygons) > 500)
    lamp = bpy.data.objects["LA_light"]
    r_, g_, b_ = lamp.data.color
    check("net: lamps are tungsten 2700 K (the Planckian hue, linear: red 1.0, green about 0.42, blue about 0.10) with a mood light", r_ == 1.0 and 0.38 < g_ < 0.46 and 0.07 < b_ < 0.14, tuple(lamp.data.color))
    check("net: the mood lights live outside the overlay (never exported)", lamp.users_collection[0].name == mn.COLL_MOOD)
    # the hose check finds what it must find
    probe = mn.SurfaceProbe(mt.all_triangles(sc, solid_only=True, dressing=False))
    hobj = bpy.data.objects["hose"]

    def with_route(rt, **kw):
        h = mn.build_hose(sc, rt, 4.0, 46.0, 3.0, "probe_hose", probe=probe)
        try:
            return mn.check_hose(sc, h, probe=probe, floor_z=0.0, **kw)
        finally:
            revert_hose("probe_hose")
    far = with_route([[300, 108, 46], [150, 108, 46]], reach=[[0, -200, 330, 130]])
    check("check_hose: 20 u off the wall in reach is refused (stands off more than 8 u)", not far["ok"] and any("stands off" in v for v in far["violations"]), far["violations"])
    pen = with_route([[300, 127.5, 46], [150, 127.5, 46]], reach=[[0, -200, 330, 130]])
    check("check_hose: a hose inside the wall is refused (penetrates)", not pen["ok"] and any("penetrates" in v for v in pen["violations"]), pen["violations"])
    cov = with_route([[300, 122, 30], [150, 122, 30]], reach=[[0, -200, 330, 130]])
    check("check_hose: a hose low on the wall is refused (in a cove)", not cov["ok"] and any("cove" in v for v in cov["violations"]), cov["violations"])
    lad = with_route([[300, 123, 46], [150, 123, 46]], reach=[[0, -200, 330, 130]], clear=[{"name": "ladder lane", "min": [160, 100, 0], "max": [240, 128, 100]}])
    check("check_hose: a hose within 8 u of a ladder volume is refused", not lad["ok"] and any("ladder lane" in v for v in lad["violations"]), lad["violations"])
    port = with_route([[300, 123, 46], [150, 123, 46]], reach=[[0, -200, 330, 130]])
    check("check_hose: the same hose on the wall passes", port["ok"], port["violations"])
    expect_error("lamp: a cage in the jump reach is refused", lambda: mn.place_lamp(sc, "low", (100, 64), 100.0, 156.0, floor_z=0.0), "jump reach")
    expect_error("net: building the same hose twice is refused", lambda: mn.build_hose(sc, [[300, 123, 46], [150, 123, 46]], 4.0, 46.0, 3.0, "hose", probe=probe), "already exists")
    mn.revert_network(sc)
    check("net: revert_network restores every material and hidden flag exactly and removes hose, clips, lamps, lights", snapshot(sc) == snap0 and not kp.pieces(sc)
          and not [o for o in bpy.data.objects if o.get("kp_hose") or o.get("kp_lamp")], [o.name for o in bpy.data.objects if o.get("kp_hose") or o.get("kp_lamp")][:5])
    # a failing network rolls back
    bad = {**spec, "runs": [spec["runs"][0], {**spec["runs"][1], "profile": "circle"}]}
    expect_error("net: a refused profile on one element rolls the whole network back", lambda: mn.build_network(sc, bad), "refused")
    check("net: after that error nothing is left (no piece, nothing hidden)", snapshot(sc) == snap0 and not kp.pieces(sc))
    # ---- the real pv_h network
    spec_path = spec_path or DEFAULT_SPEC
    if not os.path.isfile(spec_path) or not os.path.isfile(ref or DEFAULT_REF):
        print("      (pv_h spec or reference missing: skipped)")
        return
    sc = fresh()
    kp.open_reference(ref or DEFAULT_REF, sc)
    mt.tidy(sc)
    snap0 = snapshot(sc)
    rep = mn.build_network(sc, mn.load_spec(spec_path))
    tt = rep["totals"]
    print("      pv_h network:", tt)
    print("      per element:", {k: (v["hidden_faces"], len(v["keep_pieces"])) for k, v in {**rep["runs"], **rep["bends"]}.items()}, "vault", rep["vault"], "leak", rep["leak"]["missed"], "/", rep["leak"]["total"], "hose", rep["hose"]["check"]["ok"])
    check("pv_h net: 0 unassigned, 3 main pieces (R2, N1, R3)", tt["unassigned"] == 0 and tt["main_pieces"] == 3, tt)
    check("pv_h net: every element passes the placement check (no front, no far faces)", all(v["check"]["ok"] for v in {**rep["runs"], **rep["bends"]}.values()))
    check("pv_h net: the vault test finds nothing poking in (R2, N1, R3)", all(v == 0 for v in rep["vault"].values()), rep["vault"])
    check("pv_h net: the leak test finds no leak (%d rays, S2 mouth is sky)" % rep["leak"]["total"], rep["leak"]["ok"], rep["leak"]["per_origin"])
    check("pv_h net: the hose passes (stands off <= 8 u on the walls; the saddled corners are reported apart)", rep["hose"]["check"]["ok"], rep["hose"]["check"]["violations"])
    out = mt.views(sc, os.path.join(work, "views_net"), names=("demo12", "demo46", "check_demo22"), size=(320, 180), light="STUDIO", color="TEXTURE", hide_alpha=True)
    check("pv_h net: any demo frame is a view (demo12, demo46), check_demo22 draws the placement colours", len(out) == 3 and all(os.path.getsize(q) > 1000 for q in out.values()), list(out))
    mn.revert_network(sc)
    check("pv_h net: revert_network restores the 1999 faces exactly (materials, hidden flags) and removes everything", snapshot(sc) == snap0 and not kp.pieces(sc) and not [o for o in bpy.data.objects if o.get("kp_hose") or o.get("kp_lamp")])


# ----------------------------------------------------------------------------------------------------------------------- brick relief, rusted gate bars
def mesh_boundary(obj, floor_z, ztop=None, tol=1e-3, open_planes=(), old=None):
    """edges used by one face only (vertices merged by position), not on the floor plane (the profile is open there) and not on the trim plane / at z >= ztop
    -> (n boundary edges, n edges, example)"""
    me = obj.data
    co = np.empty(len(me.vertices) * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3).astype(np.float64)
    key = {}
    ids = np.empty(len(co), np.int64)
    for i, c in enumerate(co):
        k = tuple(np.round(c / tol).astype(np.int64))
        ids[i] = key.setdefault(k, len(key))
    uses = {}
    for p in me.polygons:
        vs = [int(ids[v]) for v in p.vertices]
        for a, b in zip(vs, vs[1:] + vs[:1]):
            if a == b:
                continue
            e = (min(a, b), max(a, b))
            uses[e] = uses.get(e, 0) + 1
    pos = np.zeros((len(key), 3))
    for k, i in key.items():
        pos[i] = np.array(k) * tol
    bad = []
    for (a, b), n in uses.items():
        if n == 1:
            bad.append((a, b, n))
    keep = []
    for a, b, n in bad:
        za, zb = pos[a][2], pos[b][2]
        if abs(za - floor_z) < 0.05 and abs(zb - floor_z) < 0.05:
            continue
        if ztop is not None and za >= ztop - 0.05 and zb >= ztop - 0.05:
            continue
        if any(abs(pos[a][ax] - v) < 0.05 and abs(pos[b][ax] - v) < 0.05 for ax, v in open_planes):          # an open end: the neighbour abuts there
            continue
        if old is not None:                                      # a headwall edge needs no face where the new profile lies ON the old section (nothing to fill)
            lat_ax, c0, poly = old
            pp = np.array([[pos[a][lat_ax] - c0, pos[a][2]], [pos[b][lat_ax] - c0, pos[b][2]]])
            if np.abs(mt.poly_signed_dist(np.asarray(poly, float), pp)).max() < 0.06:
                continue
        keep.append((pos[a].round(2).tolist(), pos[b].round(2).tolist(), n))
    return len(keep), len(uses), keep[:3]


def add_gate_faces(scene, x_apex=322.0, x_base=326.0, ys=(40.0, 64.0, 88.0), z0=8.0, z1=120.0, half=2.0):
    """three triangular bars (apex towards -x, 4 x 4 u) between z0 and z1 as 1999 faces (5 faces each) in the synthetic bend world"""
    cref = kp.get_coll(scene, kp.COLL_REF)
    t = kp.face_table(scene)
    nid = int(t[:, 0].max()) + 1
    verts, polys, ids = [], [], []
    for yc in ys:
        A, B, C = (x_apex, yc, 0.0), (x_base, yc - half, 0.0), (x_base, yc + half, 0.0)
        quads = [[(B[0], B[1], z0), (C[0], C[1], z0), (C[0], C[1], z1), (B[0], B[1], z1)],
                 [(A[0], A[1], z0), (B[0], B[1], z0), (B[0], B[1], z1), (A[0], A[1], z1)],
                 [(C[0], C[1], z0), (A[0], A[1], z0), (A[0], A[1], z1), (C[0], C[1], z1)],
                 [(A[0], A[1], z0), (C[0], C[1], z0), (B[0], B[1], z0)], [(A[0], A[1], z1), (B[0], B[1], z1), (C[0], C[1], z1)]]
        for q in quads:
            base = len(verts)
            verts += q
            polys.append(tuple(range(base, base + len(q))))
            ids += [nid] * len(q)
            nid += 1
    me = bpy.data.meshes.new("m_bars")
    me.from_pydata(verts, [], polys)
    me.update()
    at = me.attributes.new("_KP_FACE", "FLOAT", "POINT")
    at.data.foreach_set("value", np.array(ids, np.float32))
    me.uv_layers.new(name="UVMap")
    me.uv_layers.new(name="UVMap.001")
    me.materials.append(bpy.data.materials.new("metals/mt_sr_m1z"))
    o = bpy.data.objects.new("w_metals_mt_sr_m1z", me)
    o["kingpin"] = {"model": 0, "texture": "metals/mt_sr_m1z", "area": 0, "surface": {"flags": 0, "flag_names": [], "warp": False, "sky": False}, "bsp": {"faces": sorted(set(ids))}}
    cref.objects.link(o)
    kp.build_face_table(scene)
    return o


def test_relief(work):
    print("=== brick relief, rusted bars")
    import kp_relief as RL
    import kp_rust as RU
    # ---- the profile file carries the relief block, validated at load
    p = mt.load_profile("brooklyn_cove_relief")
    check("relief: brooklyn_cove_relief ships with a relief block (courses 2.5 u, brick module 128 / 14)", p["relief"] and p["relief"]["course_pitch"] == 2.5 and abs(p["relief"]["brick_pitch"] - 128 / 14) < 1e-3, p["relief"])
    check("relief: profiles without a block stay smooth", mt.load_profile("brooklyn_cove")["relief"] is None)
    for bad, needle in (({"depth_jiter": 1}, "unknown keys"), ({"course_pitch": 0.1}, "course_pitch"), ({"max_depth": 9.0}, "max_depth"), ({"seed": "a"}, "seed"), ({"depth_jitter": -1}, ">= 0")):
        expect_error("relief: %r refused at load" % (bad,), lambda b=bad: mt.load_profile({"name": "x", "points": p["points"], "relief": b}), needle)
    # ---- rows
    rp = RL.params({})
    P = p["points"]
    rs = RL.rows(P, -256.0, rp)
    walls = [r for r in rs if r.zone == "wall" and abs(abs(r.l) - 64.0) < 1e-6 and 36.5 < r.z < 91.5]
    check("relief rows: every wall row is at an absolute z that is a multiple of the 2.5 u course (texgen: v = z on walls)", walls and all(abs(((r.z - 256.0) / 2.5) - round((r.z - 256.0) / 2.5)) < 1e-6 for r in walls), len(walls))
    arch = [r for r in rs if r.zone == "arch" and r.z > 93]
    cs = np.unique(np.round([r.c for r in arch], 6))                          # the two halves of the vault share their course numbers
    check("relief rows: courses on the arch follow the arc length at 2.5 u (course coordinate steps)", abs(np.median(np.diff(cs)) - 2.5) < 0.01, np.round(np.diff(cs)[:6], 3).tolist())
    ls = np.array([[r.l, r.z] for r in rs])
    seg = np.hypot(*np.diff(ls, axis=0).T)
    check("relief rows: no facet is longer than a course (2.5 u) and none is a sliver below 0.4 u (except where a corner closes a course)", seg.max() < 2.5 + 1e-2 and (seg < 0.4).sum() <= 2, (seg.max(), (seg < 0.4).sum()))
    check("relief rows: mirror symmetric about the crown", np.allclose(ls[:, 0][::-1], -ls[:, 0], atol=1e-3) and np.allclose(ls[:, 1][::-1], ls[:, 1], atol=1e-3))
    D, _c = RL.smooth_curve(P)
    ar = D[D[:, 1] > 92.5]
    check("relief rows: the smoothed arch is the true circle (radius 64 +- 0.01), not 7.5 degree chords", abs(np.hypot(ar[:, 0], ar[:, 1] - 92).max() - 64) < 0.01 and abs(np.hypot(ar[:, 0], ar[:, 1] - 92).min() - 64) < 0.01)
    wall_dev = max(abs(abs(x) - 64) for x, z in D if 36.0 <= z <= 92.0)
    check("relief rows: the straight wall stays straight (a spline must not bow it in front of the old plane)", wall_dev < 1e-6, wall_dev)
    ds = [RL.depth(rp, r, (m,)) for r in rs for m in range(8)]
    check("relief depth: deterministic, never negative (never in front of the profile), never above max_depth", ds == [RL.depth(rp, r, (m,)) for r in rs for m in range(8)] and min(ds) >= 0 and max(ds) <= rp["max_depth"] + 1e-12, (min(ds), max(ds)))
    check("relief depth: floor rows are pinned", all(RL.depth(rp, r, (3,)) == 0.0 for r in rs if r.z <= 0.05))
    sec = {"polygon": [(28, 0), (64, 36), (64, 92), (28, 128), (-28, 128), (-64, 92), (-64, 36), (-28, 0)], "center_l": 0.0, "floor_z": 0.0}
    f = mt.fit_profile("brooklyn_cove_relief", sec)
    check("relief fit: the profile + max_depth fits the pv_h section (worst behind with relief <= 8 u)", f["ok"] and f["stats"]["max_behind_with_relief"] <= 8.0, f["stats"].get("max_behind_with_relief"))
    over = dict(mt.load_profile("brooklyn_cove"))
    over["name"] = "cove_over"
    over["relief"] = {"max_depth": 0.8}
    fo = mt.fit_profile(over, sec)
    check("relief fit: the 7.99 u cove plus 0.8 u of relief is refused (the 8 u rule counts the relief)", not fo["ok"] and any("relief" in v for v in fo["violations"]), fo["violations"])
    # ---- hash / noise helpers of the rust module
    check("rust: params refuse unknown keys and a bulge above 3 u", all(_raises(lambda b=b: RU.params(b)) for b in ({"nope": 1}, {"max_bulge": 5})))
    # ---- on a world: a run, a bend, a gate, built as a network with the relief profile
    sc = fresh()
    build_synthetic_bend(sc, arm=240.0)
    add_gate_faces(sc)
    snap0 = snapshot(sc)
    spec = {"name": "syn_relief", "profile": "brooklyn_cove_relief",
            "runs": [{"name": "A", "axis": "x", "point": [250, 64, 40], "a0": 128.0, "a1": 320.0, "ends": ["open", "headwall"]},
                     {"name": "B", "axis": "y", "point": [64, -100, 40], "a0": -192.0, "a1": 0.0, "ends": ["headwall", "open"]}],
            "bends": [{"name": "N", "runs": ["A", "B"], "ends": ["open", "open"]}],
            "gates": [{"name": "G", "axis": "x", "box": [[320, 24, 0], [328, 104, 128]], "corrosion": {"seed": 3, "max_bulge": 1.0}, "bleed": [{"run": "A", "a": 320.0, "reach": 20, "zmax": 50}]}]}
    t0 = time.time()
    rep = mn.build_network(sc, spec)
    tt = rep["totals"]
    print("      relief network: %.1f s, totals %s" % (time.time() - t0, tt))
    faces = {n: rep["runs"][n]["main_faces"] for n in rep["runs"]}
    faces.update({n: rep["bends"][n]["main_faces"] for n in rep["bends"]})
    print("      main faces per element:", faces)
    check("relief net: 0 unassigned, vault tests 0, leak test ok", tt["unassigned"] == 0 and all(v == 0 for v in rep["vault"].values()) and rep["leak"]["ok"], (tt["unassigned"], rep["vault"], rep["leak"]["missed"]))
    for n in ("A", "B"):
        c = rep["runs"][n]["check"]
        check("relief net: run %s has nothing in front of the old plane, nothing more than 8 u behind, floor on the plane" % n, c["ok"] and c["front_faces"] == 0 and c["far_faces"] == 0 and c["max_behind_in_reach"] <= 8.0 and not c["floor_off_plane"], c)
    c = rep["bends"]["N"]["check"]
    check("relief net: the bend likewise", c["ok"] and c["front_faces"] == 0 and c["far_faces"] == 0 and c["max_behind_in_reach"] <= 8.0, c)
    check("relief net: the vault is faceted at the course pitch (a run has 100 times the faces of the smooth profile's ring)", rep["runs"]["A"]["main_faces"] > 1500, rep["runs"]["A"]["main_faces"])
    # watertight except the floor line and the trim plane (cracks between displaced vertices would show as boundary edges)
    for n, planes, lat_ax in (("A", ((0, 128.0),), 1), ("B", ((1, 0.0),), 0), ("N", ((0, 128.0), (1, 0.0)), 1)):
        o = bpy.data.objects[n]
        nb, ne, ex = mesh_boundary(o, 0.0, None, tol=0.02, open_planes=planes, old=(lat_ax, 64.0, OCT["points"]))
        check("relief net: %s is watertight (free edges only along the floor, at an open end, on the old section, and at most 12 where the new arch rises above the old flat roof: that is the headwall design, not the relief): %d of %d edges" % (n, nb, ne),
              nb == 0 if n == "N" else nb <= 12, ex)
    # the displaced vertices are behind the profile, and the pinned ones are exactly on it
    A = bpy.data.objects["A"]
    co, _ = mt._mesh_world(A)
    rel = np.stack([co[:, 1] - 64.0, co[:, 2]], axis=1)
    smooth, _cc = RL.smooth_curve(np.array(p["points"], float))                  # the rows lie on the true arcs, not on the 7.5 degree chords of the file
    dd = mt.poly_signed_dist(smooth, rel)
    open_end = np.isclose(co[:, 0], 128.0) & (co[:, 2] > 0.05)             # the end that abuts the bend: ring vertices only (a headwall end also holds the old section's corners)
    inner = (co[:, 0] > 128.5) & (co[:, 0] < 319.5)
    check("relief: the vertices at an open end of a run are exactly on the profile (its neighbour meets it with no gap)", open_end.any() and np.abs(dd[open_end]).max() < 0.02, float(np.abs(dd[open_end]).max()))
    check("relief: vertices are pushed behind the profile by up to 0.8 u, none in front", dd[inner].min() >= -0.02 and dd[inner].max() <= 0.8 + 0.05 and (dd[inner] > 0.2).sum() > 100, (float(dd[inner].min()), float(dd[inner].max())))
    ps = {o.name for o in kp.pieces(sc)}
    gr = rep["gates"]["G"]
    def span(b, k):
        v = [p[k] for p in b["section"]]
        return min(v), max(v)
    check("gate: three bars surveyed with the section of the 1999 faces (a 4 x 4 prism from x 322 to 326), z 8..120", [round(b["center_l"]) for b in gr["survey"]] == [40, 64, 88]
          and all(abs(b["z0"] - 8.0) < 1.0 and abs(b["z1"] - 120.0) < 1.0 for b in gr["survey"])
          and all(abs(span(b, 0)[0] - 322.0) < 0.8 and abs(span(b, 0)[1] - 326.0) < 0.1 and 3.0 < span(b, 1)[1] - span(b, 1)[0] < 4.1 for b in gr["survey"]), gr["survey"][0])
    check("gate: all 15 faces of the three bars hidden, 0 unassigned", gr["hidden_faces"] == 15 and gr["unassigned"] == 0, (gr["hidden_faces"], gr["unassigned"]))
    check("gate: the bars are necked (min scale 0.45), the stats are reported per bar", all(b["min_scale"] <= 0.5 for b in gr["bars"]) and len(gr["bars"]) == 3, [round(b["min_scale"], 2) for b in gr["bars"]])
    check("gate: bulges and flakes stay within max_bulge (1 u) of the nominal bar, and the check reports it", gr["max_beyond_nominal"] <= 1.0 + 0.05 and gr["check"]["ok"], gr["max_beyond_nominal"])
    check("gate: rust bleed made a material slot on the run (faces > 0)", gr["bleed"][0]["faces"] > 20 and "KP_RustBleed" in [m.name for m in bpy.data.objects["A"].data.materials if m], gr["bleed"])
    nb, ne, ex = mesh_boundary(bpy.data.objects["G"], 0.0, None)
    check("gate: the bars are closed solids (rings + end caps): the only free edges belong to the flakes (at most 3 per flake)", nb <= 3 * 7 * 3, (nb, ne))
    # ---- 0 u variant: nowhere in front of the 1999 bar
    revert = mt.revert(sc, "G")
    check("gate: revert gives the bar faces back", revert["unhidden_polys"] >= 15 and bpy.data.objects.get("G") is None, revert)
    gate = mt.survey_gate(sc, {"min": (320, 24, 0), "max": (328, 104, 128)}, "x")
    r0 = mt.rusted_bars(sc, gate, "G0", {"seed": 3, "max_bulge": 0.0})
    check("gate: max_bulge 0 gives a bar that is nowhere in front of the 1999 bar (max beyond nominal <= 0.02 u)", r0["max_beyond_nominal"] <= 0.02 and r0["check"]["ok"], r0["max_beyond_nominal"])
    # pinned ends: the ring at z0 / z1 is the nominal section
    G0 = bpy.data.objects["G0"]
    gco, _ = mt._mesh_world(G0)
    zlo = gco[np.isclose(gco[:, 2], gate["bars"][1]["z0"], atol=1e-6)]
    sec0 = np.array(gate["bars"][1]["section"])
    inside_nom = [mt.poly_signed_dist(sec0, np.array([[v[0], v[1]]]))[0] for v in zlo if abs(v[1] - 64) < 3]
    check("gate: the bar ends are pinned to the nominal section where they meet the rims (every end vertex on or in the 1999 prism)", len(inside_nom) > 0 and max(inside_nom) < 0.02, (len(inside_nom), max(inside_nom) if inside_nom else None))
    expect_error("gate: a gate box with no bars is refused", lambda: mt.survey_gate(sc, {"min": (400, 24, 0), "max": (408, 104, 128)}, "x"), "no 1999 face")
    mt.revert(sc, "G0")
    mn.revert_network(sc)
    check("relief net: revert restores the 1999 faces exactly", snapshot(sc) == snap0 and not kp.pieces(sc))


def _raises(fn):
    try:
        fn()
    except Exception:
        return True
    return False


def revert_hose(name):
    for o in list(bpy.data.objects):
        if o.get("kp_hose") == name:
            bpy.data.objects.remove(o, do_unlink=True)
    for coll in (bpy.data.meshes, bpy.data.curves):
        for d in list(coll):
            if d.users == 0:
                coll.remove(d)


def main():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    ap = argparse.ArgumentParser()
    ap.add_argument("what", nargs="?", default="all", choices=["synthetic", "pvh", "cove", "bend", "net", "rebake", "relief", "all"])
    ap.add_argument("--work", default=os.path.join(os.getcwd(), "maptools_test"))
    ap.add_argument("--ref", default=DEFAULT_REF)
    a = ap.parse_args(argv)
    os.makedirs(a.work, exist_ok=True)
    if a.what in ("synthetic", "all"):
        test_synthetic(a.work)
    if a.what in ("pvh", "all"):
        test_pvh(a.work, a.ref)
    if a.what in ("cove", "all"):
        test_cove(a.work)
    if a.what in ("bend", "all"):
        test_bend(a.work)
    if a.what in ("rebake", "all"):
        test_rebake(a.work)
    if a.what in ("net", "all"):
        test_net(a.work, ref=a.ref)
    if a.what in ("relief", "all"):
        test_relief(a.work)
    print("\n%s: %d failed" % ("FAILED" if FAILS else "OK", len(FAILS)), FAILS)
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
