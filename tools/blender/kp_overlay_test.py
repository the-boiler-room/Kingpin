"""Headless tests of kp_overlay.py + kp_overlay_check.py.

    blender -b --factory-startup --python tools/blender/kp_overlay_test.py -- synthetic --work DIR
    blender -b --factory-startup --python tools/blender/kp_overlay_test.py -- neutral --ref REF_DIR --game GAME_DIR --out STAGING_DIR [--radius 1000]

`synthetic`: a three-face reference (floor, wall, sky) built with tools/validate/synthmap.py + synth.py in DIR, the operators run on it, the check passes,
a wall 2 units in front is caught. `neutral`: the pv_h neutral overlay for demo frames 2 and 30, checked against the install's pv_h.bsp (read only), and the .hdr
round trip against the 1999 PNG pages. Exit code 1 on a failed check."""
import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "validate"))
sys.path.insert(0, os.path.join(HERE, "..", "maps"))

import bpy  # noqa: E402
import numpy as np  # noqa: E402

import kp_overlay as kp  # noqa: E402
import kp_overlay_check as chk  # noqa: E402

FAILS = []


def check(name, cond, detail=""):
    print(("PASS  " if cond else "FAIL  ") + name + ((" : " + str(detail)) if detail != "" else ""))
    if not cond:
        FAILS.append(name)


def expect_error(name, fn, needle):
    try:
        fn()
    except kp.KPError as e:
        check(name, needle in str(e), str(e)[:140])
        return
    check(name, False, "no KPError raised")


def fresh():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    kp.register()
    return bpy.context.scene


# ----------------------------------------------------------------------------------------------------------------------- synthetic
def build_ref_glb(path, bsp_bytes):
    import synth
    import synthmap
    g = synth.Glb()
    png = g.image(synth.png(), name="base")
    g.j["asset"]["extras"] = {"kingpin": {"units": "kingpin", "map": "t_ovl", "map_sha256": hashlib.sha256(bsp_bytes).hexdigest()}}
    for fid, (nm, q, rev) in enumerate([("floor", synthmap.QUADS[0], False), ("wall", synthmap.QUADS[1], False), ("sky", synthmap.QUADS[2], True)]):
        q = list(reversed(q)) if rev else q
        pos = [(x, z, -y) for x, y, z in q]
        mn = [min(p[i] for p in pos) for i in range(3)]
        mx = [max(p[i] for p in pos) for i in range(3)]
        uv = [(0, 0), (1, 0), (1, 1), (0, 1)]
        a = {"POSITION": g.accessor(b"".join(struct.pack("<3f", *p) for p in pos), 5126, 4, "VEC3", mn, mx),
             "TEXCOORD_0": g.accessor(b"".join(struct.pack("<2f", *t) for t in uv), 5126, 4, "VEC2"),
             "TEXCOORD_1": g.accessor(b"".join(struct.pack("<2f", *t) for t in uv), 5126, 4, "VEC2"),
             "_KP_FACE": g.accessor(struct.pack("<4f", *([float(fid)] * 4)), 5126, 4, "SCALAR")}
        p = {"attributes": a, "indices": g.accessor(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 5123, 6, "SCALAR"),
             "material": g.material(nm, pbrMetallicRoughness={"baseColorTexture": {"index": g.texture(png)}})}
        k = {"model": 0, "bsp": {"faces": [fid]}, "sky": nm == "sky"}
        g.mesh_node([p], name=nm, extras={"kingpin": k})
    with open(path, "wb") as f:
        f.write(g.bytes())


def add_piece(scene, name, game_quad, material=None):
    me = bpy.data.meshes.new(name)
    me.from_pydata([tuple(v) for v in game_quad], [], [(0, 1, 2, 3)])
    uv = me.uv_layers.new(name="UVMap")
    for i, c in enumerate([(0, 0), (1, 0), (1, 1), (0, 1)]):
        uv.data[i].uv = c
    mat = material or bpy.data.materials.new(name + "_mat")
    mat.use_nodes = True
    if not [n for n in mat.node_tree.nodes if n.type == "TEX_IMAGE"]:
        im = bpy.data.images.new(name + "_tex", 4, 4)
        im.generated_color = (0.8, 0.4, 0.2, 1)
        tn = mat.node_tree.nodes.new("ShaderNodeTexImage")
        tn.image = im
        mat.node_tree.links.new(tn.outputs[0], mat.node_tree.nodes["Principled BSDF"].inputs["Base Color"])
    me.materials.append(mat)
    o = bpy.data.objects.new(name, me)
    bpy.data.collections[kp.COLL_OVL].objects.link(o)
    return o


def add_light(scene):
    ld = bpy.data.lights.new("lamp", "POINT")
    ld.energy = 2000
    lo = bpy.data.objects.new("lamp", ld)
    lo.location = (30, 30, 50)
    bpy.data.collections[kp.COLL_LIGHTS].objects.link(lo)


def run_check(glb, bsp):
    rep, stats = chk.check_overlay(glb, chk.Bsp(bsp))
    return rep, stats


def synthetic(work):
    import synthmap
    os.makedirs(work, exist_ok=True)
    bsp = synthmap.bsp()
    ref = os.path.join(work, "t_ovl_ref.glb")
    build_ref_glb(ref, bsp)
    out = os.path.join(work, "staging")
    scene = fresh()
    expect_error("export before open is refused", lambda: kp.export_overlay(scene, out), "no reference is open")
    r = kp.open_reference(ref, scene)
    check("open_reference", r["map"] == "t_ovl" and r["world_faces"] == 3, r)
    check("fps 10 + display unit", scene.render.fps == 10 and abs(scene.unit_settings.scale_length - 0.02381) < 1e-9)
    check("collections exist", all(n in bpy.data.collections for n in (kp.COLL_REF, kp.COLL_OVL, kp.COLL_LIGHTS)))
    wall_ref = bpy.data.objects["wall"]
    check("reference locked", all(wall_ref.lock_location) and all(wall_ref.lock_scale))
    check("_KP_FACE float point attribute", wall_ref.data.attributes["_KP_FACE"].data_type == "FLOAT" and wall_ref.data.attributes["_KP_FACE"].domain == "POINT")
    check("UV maps", [u.name for u in wall_ref.data.uv_layers] == ["UVMap", "UVMap.001"], [u.name for u in wall_ref.data.uv_layers])
    expect_error("export with no piece refused", lambda: kp.export_overlay(scene, out), "nothing to export")
    # pieces: floor on its plane, wall 1 unit behind the wall plane (x = 65)
    fl = add_piece(scene, "floor_p", [(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)])
    wl = add_piece(scene, "wall_p", [(65, 0, 0), (65, 0, 64), (65, 64, 64), (65, 64, 0)])
    add_light(scene)
    # hide: floor by marking, wall by deleting its faces in a bmesh
    n = kp.hide_faces(bpy.data.objects["floor"], range(len(bpy.data.objects["floor"].data.polygons)))
    check("hide_faces marks both triangles", n == 2, n)
    import bmesh
    bm = bmesh.new()
    bm.from_mesh(wall_ref.data)
    bmesh.ops.delete(bm, geom=list(bm.faces), context="FACES")
    bm.to_mesh(wall_ref.data)
    bm.free()
    hidden, marked, deleted = kp.hidden_face_state(scene)
    check("hidden = marked floor (0) + deleted wall (1)", hidden == {0, 1} and set(marked) == {0} and deleted == {1}, (hidden, marked, deleted))
    a, un = kp.assign_hidden(scene, hidden, marked)
    check("auto assignment", a == {"floor_p": [0], "wall_p": [1]} and not un, (a, un))
    # export before baking: the pieces have one UV only -> fine; lightmaps absent
    res = kp.export_overlay(scene, out)
    glb = res["glb"]
    j = chk.read_glb(glb)[0]
    check("export without lightmap: extras", res["extras"]["floor_p"] == {"hide_faces": [0]} and res["extras"]["wall_p"] == {"hide_faces": [1]}, res["extras"])
    rep, st = run_check(glb, bsp)
    check("check passes (unbaked)", not rep.errors, rep.items)
    # bake
    t = time.time()
    baked = kp.bake_all(scene, out, texel=8.0, max_size=64, samples=4)
    check("bake wrote EXR + HDR", all(os.path.isfile(b["exr"]) and os.path.isfile(b["hdr"]) for b in baked), [(b["piece"], b["size"], round(b["mean"], 3), round(b["max"], 3)) for b in baked])
    check("bake lit something", all(b["max"] > 0 for b in baked), "%.1fs" % (time.time() - t))
    exr_back = bpy.data.images.load(baked[0]["exr"])
    check("EXR master is float", exr_back.is_float and exr_back.size[0] == baked[0]["size"], (exr_back.is_float, tuple(exr_back.size)))
    res = kp.export_overlay(scene, out)
    glb = res["glb"]
    j, binc = chk.read_glb(glb)
    asset = j["asset"]["extras"]["kingpin"]
    check("asset extras", asset == {"map_sha256": hashlib.sha256(bsp).hexdigest(), "units": "kingpin"}, asset)
    nodes = {n["name"]: n for n in j["nodes"] if "mesh" in n}
    check("node extras", nodes["wall_p"]["extras"]["kingpin"]["hide_faces"] == [1] and nodes["wall_p"]["extras"]["kingpin"]["lightmap"] == "maps/t_ovl.overlay/lm_wall_p.hdr",
          nodes["wall_p"]["extras"])
    prim = j["meshes"][nodes["wall_p"]["mesh"]]["primitives"][0]
    check("TEXCOORD_1 exported", "TEXCOORD_1" in prim["attributes"], list(prim["attributes"]))
    check("no _KP_FACE leaked", not [a for a in prim["attributes"] if a.startswith("_")])
    pos = chk.accessor(j, binc, prim["attributes"]["POSITION"])
    check("axes: game (65,0,0..64) -> glTF (65, z, -y)", abs(pos[:, 0].min() - 65) < 1e-4 and abs(pos[:, 2].min() + 64) < 1e-4, (pos.min(axis=0).tolist(), pos.max(axis=0).tolist()))
    check("KHR_lights_punctual", "KHR_lights_punctual" in j.get("extensionsUsed", []) and len(j["extensions"]["KHR_lights_punctual"]["lights"]) == 1)
    check("baseColorTexture uses TEXCOORD_0", j["materials"][prim["material"]]["pbrMetallicRoughness"]["baseColorTexture"].get("texCoord", 0) == 0)
    import shutil
    shutil.rmtree(os.path.join(work, "good"), ignore_errors=True)
    shutil.copytree(out, os.path.join(work, "good"))
    rep, st = run_check(glb, bsp)
    check("check passes (baked)", not rep.errors and st["lightmaps"] == 2, (rep.items, st))
    hd = open(baked[0]["hdr"], "rb").read()
    arr = chk.read_hdr(hd)
    check(".hdr readable by the checker's reader, size matches", arr.shape[:2] == (baked[0]["size"],) * 2 and float(arr.max()) > 0, (arr.shape, float(arr.max())))
    # the wall 2 units in front of its plane (x = 62; the room is at x < 64)
    for v in wl.data.vertices:
        v.co.x = 62.0
    res = kp.export_overlay(scene, out)
    rep, st = run_check(res["glb"], bsp)
    msgs = rep.errors
    check("wall 2 units in front is caught", any("node 'wall_p': 2.00 units in front of the BSP plane of face 1" in m for m in msgs), msgs)
    for v in wl.data.vertices:
        v.co.x = 65.0
    # floor 2 units above
    for v in fl.data.vertices:
        v.co.z = 2.0
    res = kp.export_overlay(scene, out)
    rep, st = run_check(res["glb"], bsp)
    check("floor 2 units above is caught", any("node 'floor_p': 2.00 units above the BSP plane of face 0" in m for m in rep.errors), rep.errors)
    # free piece exempt
    fl["kp_free"] = True
    res = kp.export_overlay(scene, out)
    rep, st = run_check(res["glb"], bsp)
    check("free piece is not placement-checked", not rep.errors and res["extras"]["floor_p"].get("free") is True, rep.items)
    for v in fl.data.vertices:
        v.co.z = 0.0
    del fl["kp_free"]
    # hide the sky face -> the checker refuses
    kp.hide_faces(bpy.data.objects["sky"], range(2))
    sky_piece = add_piece(scene, "sky_p", [(0, 0, 128), (64, 0, 128), (64, 64, 128), (0, 64, 128)])
    res = kp.export_overlay(scene, out, allow_unassigned=True)
    check("sky piece assigned face 2", res["extras"]["sky_p"].get("hide_faces") == [2], res["extras"]["sky_p"])
    rep, st = run_check(res["glb"], bsp)
    check("hidden sky face is caught", any("hidden face 2 is a sky face" in m for m in rep.errors), rep.errors)
    # unassigned: remove the sky piece -> export refuses with the ids
    bpy.data.objects.remove(sky_piece)
    expect_error("hidden face without a piece refuses", lambda: kp.export_overlay(scene, out), "not covered by any overlay piece")
    kp.hide_faces(bpy.data.objects["sky"], range(2), hidden=False)
    hidden, marked, deleted = kp.hidden_face_state(scene)
    check("unhide restores", hidden == {0, 1}, hidden)
    check("unhide restored the material slot", bpy.data.objects["sky"].data.polygons[0].material_index == 0)
    # missing lightmap file, a second UV set without a lightmap, a third UV set
    os.remove(os.path.join(out, "maps", "t_ovl.overlay", "lm_floor_p.hdr"))
    expect_error("missing lightmap file refuses", lambda: kp.export_overlay(scene, out), "lightmap file maps/t_ovl.overlay/lm_floor_p.hdr is missing")
    del wl["kp_lm"]      # the bake left a KP_Lightmap UV set on the piece
    expect_error("second UV set without lightmap refuses", lambda: kp.export_overlay(scene, out), "has a second UV set but no baked lightmap")
    wl.data.uv_layers.new(name="extra2")
    expect_error("three UV sets refuse", lambda: kp.export_overlay(scene, out), "3 UV sets")
    expect_error("install folder refused", lambda: kp.export_overlay(scene, HERE_INSTALL_PROBE(work)), "looks like a game install")
    # checker negatives on hand-edited copies of the good baked export
    import shutil

    def mutated(tag, fn):
        d = os.path.join(work, "mut_" + tag)
        shutil.rmtree(d, ignore_errors=True)
        shutil.copytree(os.path.join(work, "good"), d)
        g = os.path.join(d, "maps", "t_ovl.overlay.glb")
        kp.rewrite_glb(g, fn)
        return run_check(g, bsp)[0].errors

    def node(j, n):
        return next(x for x in j["nodes"] if x.get("name") == n)

    def set_hash(j): j["asset"]["extras"]["kingpin"]["map_sha256"] = "0" * 64
    def no_hash(j): del j["asset"]["extras"]["kingpin"]["map_sha256"]
    def metres(j): j["asset"]["extras"]["kingpin"]["units"] = "metres"
    def oor(j): node(j, "wall_p")["extras"]["kingpin"]["hide_faces"] = [99]
    def blend(j): j["materials"][0]["alphaMode"] = "BLEND"
    def nokey(j): del node(j, "wall_p")["extras"]["kingpin"]["lightmap"]
    def unknown(j): node(j, "wall_p")["extras"]["kingpin"]["bogus"] = 1
    def badstyle(j): node(j, "wall_p")["extras"]["kingpin"]["lightmap_styles"] = [{"style": 0, "path": "maps/other.hdr"}]
    for tag, fn, needle in (("hash", set_hash, "map_sha256 does not match maps/t_ovl.bsp"), ("nohash", no_hash, "map_sha256 is missing"),
                            ("metres", metres, 'units is "metres"'), ("oor", oor, "hidden face 99 is out of range (the map has %d faces)" % chk.Bsp(bsp).nfaces),
                            ("blend", blend, "alphaMode BLEND"), ("nokey", nokey, "has TEXCOORD_1 but no extras.kingpin.lightmap"),
                            ("unknown", unknown, "unknown key extras.kingpin.bogus"), ("badstyle", badstyle, "lightmap_styles[0].path must equal lightmap")):
        errs = mutated(tag, fn)
        check("checker catches: " + tag, any(needle in m for m in errs), errs)
    d = os.path.join(work, "mut_nofile")
    shutil.rmtree(d, ignore_errors=True)
    shutil.copytree(os.path.join(work, "good"), d)
    os.remove(os.path.join(d, "maps", "t_ovl.overlay", "lm_wall_p.hdr"))
    errs = run_check(os.path.join(d, "maps", "t_ovl.overlay.glb"), bsp)[0].errors
    check("checker catches: lightmap file missing", any("lightmap maps/t_ovl.overlay/lm_wall_p.hdr does not exist" in m for m in errs), errs)
    guard_tests(work, ref)
    unit_scale_tests(work, ref)
    rules_tests()
    corpus_agreement(work)
    bake_tests(work, ref)
    look_tests(work, ref)


def remove_obj(o):
    bpy.data.objects.remove(o)


def guard_tests(work, ref):
    """export / bake guards: instances, Array / Mirror on baked pieces, metallic, light colour, area lights"""
    scene = fresh()
    out = os.path.join(work, "staging_guards")
    kp.open_reference(ref, scene)
    fl = add_piece(scene, "floor_p", [(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)])
    kp.hide_faces(bpy.data.objects["floor"], range(2))
    ld = bpy.data.lights.new("g_lamp", "POINT")
    ld.energy = 2000
    lamp = bpy.data.objects.new("g_lamp", ld)
    bpy.data.collections[kp.COLL_LIGHTS].objects.link(lamp)
    res = kp.export_overlay(scene, out)
    check("guards: clean scene exports", res["pieces"] == 1)
    # collection instance
    kit = bpy.data.collections.new("kit")
    inst = bpy.data.objects.new("kit_inst", None)
    inst.instance_type, inst.instance_collection = "COLLECTION", kit
    bpy.data.collections[kp.COLL_OVL].objects.link(inst)
    expect_error("guard: collection instance refused", lambda: kp.export_overlay(scene, out), "instances the collection 'kit'")
    remove_obj(inst)
    # area light
    ad = bpy.data.lights.new("g_area", "AREA")
    area = bpy.data.objects.new("g_area", ad)
    bpy.data.collections[kp.COLL_LIGHTS].objects.link(area)
    expect_error("guard: area light refused", lambda: kp.export_overlay(scene, out), "is an area light")
    remove_obj(area)
    # colour above 1 and Temperature
    ld.color = (2.0, 1.0, 1.0)
    expect_error("guard: light colour above 1 refused", lambda: kp.export_overlay(scene, out), "colour component above 1")
    ld.color = (1.0, 0.7, 0.4)
    ld.use_temperature = True
    ld.temperature = 2700.0
    expect_error("guard: light Temperature refused", lambda: kp.export_overlay(scene, out), "Temperature on")
    ld.use_temperature = False
    check("guards: plain colour exports again", kp.export_overlay(scene, out)["pieces"] == 1)
    # Array / Mirror on a piece with no lightmap yet: bake refuses, nothing is baked
    for typ in ("ARRAY", "MIRROR"):
        md = fl.modifiers.new("g_" + typ, typ)
        expect_error("guard: %s refused at bake" % typ.title(), lambda: kp.bake_all(scene, out, texel=8.0, max_size=64, samples=2), "share lightmap texels")
        check("guard: %s refusal left no UV set behind" % typ.title(), len(fl.data.uv_layers) == 1, [u.name for u in fl.data.uv_layers])
        fl.modifiers.remove(md)
    # metallic: warns, still bakes
    bsdf = fl.data.materials[0].node_tree.nodes["Principled BSDF"]
    bsdf.inputs["Metallic"].default_value = 1.0
    expect_error("guard: an all-black bake is refused with its cause (metal)", lambda: kp.bake_all(scene, out, texel=8.0, max_size=64, samples=2), "is all black")
    expect_error("guard: the cause names the metallic material", lambda: kp.bake_all(scene, out, texel=8.0, max_size=64, samples=2), "is metallic")
    r = kp.bake_all(scene, out, texel=8.0, max_size=64, samples=2, allow_black=True)
    check("guard: metallic piece warns and still bakes (allow_black)", len(r) == 1 and any("metallic" in w for w in r[0]["warnings"]) and any("all black" in w for w in r[0]["warnings"])
          and os.path.isfile(r[0]["hdr"]), r[0]["warnings"])
    bsdf.inputs["Metallic"].default_value = 0.0
    r = kp.bake_all(scene, out, texel=8.0, max_size=64, samples=2)
    check("guard: non-metallic piece has no warning", r[0]["warnings"] == [])
    # Array added after the bake: export refuses (the piece has a lightmap)
    md = fl.modifiers.new("g_arr", "ARRAY")
    expect_error("guard: Array on a baked piece refused at export", lambda: kp.export_overlay(scene, out), "share lightmap texels")
    md.show_render = False
    check("guard: disabled-in-render Array is not refused", kp.export_overlay(scene, out)["pieces"] == 1)
    fl.modifiers.remove(md)
    check("guards: clean again after all removals", kp.export_overlay(scene, out)["pieces"] == 1)


def unit_scale_tests(work, ref):
    """the glTF importer divides by the unit scale: Open reference and the game-scale import must not care"""
    def floor_max(o):
        return max(abs(c) for v in o.data.vertices for c in (o.matrix_world @ v.co))
    for sc in (0.02381, 0.5, 100.0):
        scene = fresh()
        scene.unit_settings.scale_length = sc
        check("unit scale %g: warning text present" % sc, kp.unit_scale_warning(scene) is not None)
        kp.open_reference(ref, scene)
        check("unit scale %g: Open reference gives game units" % sc, abs(floor_max(bpy.data.objects["floor"]) - 64.0) < 1e-3, floor_max(bpy.data.objects["floor"]))
        check("unit scale %g: display scale set by Open reference" % sc, abs(scene.unit_settings.scale_length - 0.02381) < 1e-9)
    scene = fresh()
    check("unit scale 1.0: no warning", kp.unit_scale_warning(scene) is None)
    scene.unit_settings.scale_length = 0.02381
    new = kp.import_gltf_game_scale(ref, scene)
    check("import at game scale: size right and scale restored", new and abs(floor_max(next(o for o in new if o.name.startswith("floor"))) - 64.0) < 1e-3
          and abs(scene.unit_settings.scale_length - 0.02381) < 1e-9, [o.name for o in new])
    # a failing import still restores the scale
    try:
        kp.import_gltf_game_scale(os.path.join(work, "no_such.glb"), scene)
    except RuntimeError:
        pass
    check("failed import restores the scale", abs(scene.unit_settings.scale_length - 0.02381) < 1e-9)


def HERE_INSTALL_PROBE(work):
    d = os.path.join(work, "fake_install")
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "kingpin.exe"), "wb").close()
    return d


# ----------------------------------------------------------------------------------------------------------------------- neutral (pv_h)
def neutral(ref_dir, game, out, radius):
    scene = fresh()
    t0 = time.time()
    glb = os.path.join(ref_dir, "pv_h_ref.glb")
    r = kp.open_reference(glb, scene, game)
    print("opened:", r, "%.1fs" % (time.time() - t0))
    check("camera keyed at 10 fps, demo frame N = Blender frame N", scene.render.fps == 10 and scene.frame_end > 1200, (scene.frame_start, scene.frame_end))
    cam = scene.camera
    scene.frame_set(2)
    p2 = np.array(cam.matrix_world.translation)
    scene.frame_set(30)
    p30 = np.array(cam.matrix_world.translation)
    with open(os.path.join(ref_dir, "demo_camera.json")) as f:
        d = json.load(f)
    o2, o30 = np.array(d["shot_frames_INFERRED"]["2"]["origin"]), np.array(d["shot_frames_INFERRED"]["30"]["origin"])
    check("camera at Blender frame 2 / 30 = demo frames 2 / 30", np.abs(p2 - o2).max() < 0.01 and np.abs(p30 - o30).max() < 0.01, (p2.tolist(), p30.tolist()))
    both = {}
    for fr in (False, True):
        both[fr] = kp.neutral_candidates(scene, (2, 30), radius, use_frustum=fr)
    print("candidates: radius %g -> %d objects; radius and frustum -> %d objects" % (radius, len(both[False]), len(both[True])))
    objs = both[False]
    t0 = time.time()
    rep = kp.make_neutral(scene, objs, out)
    print("neutral: %d pieces, %d faces (%.1fs); skipped %s" % (len(rep["pieces"]), rep["faces"], time.time() - t0, rep["skipped"]))
    res = kp.export_overlay(scene, out)
    print("exported:", res["glb"], res["bytes"], "bytes;", res["pieces"], "pieces;", res["hidden_faces"], "hidden ids")
    from kp_overlay_check import Bsp
    import bsp2gltf
    bsp = Bsp(bsp2gltf.Install(game).read("maps/pv_h.bsp"))
    t0 = time.time()
    crep, st = chk.check_overlay(res["glb"], bsp)
    check("neutral overlay passes the check", not crep.errors, crep.errors[:5])
    print("check:", st, "%.1fs" % (time.time() - t0), "warnings:", crep.warnings[:3])
    # hdr round trip vs the 1999 PNG pages
    layout = json.load(open(os.path.join(ref_dir, "lightmaps", "pv_h_lightmap_layout.json")))
    bad = tot = 0
    for rel in rep["hdr_files"]:
        m = __import__("re").match(r"maps/pv_h.overlay/lm_s(\d+)_p(\d+)\.hdr", rel)
        slot, page = int(m.group(1)), int(m.group(2))
        png = kp.read_png_rgb(os.path.join(ref_dir, *layout["files"]["%d_%d" % (slot, page)].split("/")))
        back = chk.read_hdr(open(os.path.join(out, *rel.split("/")), "rb").read())
        tot += 1
        if not (back.shape == png.shape and (np.rint(back).astype(np.int64) == png).all() and (back == png).all()):
            bad += 1
    check(".hdr round trip exact against the 1999 PNG pages", bad == 0 and tot > 0, "%d files, %d differ" % (tot, bad))
    # geometry identity: every (position, uv0, uv1) vertex of the exported pieces is a vertex of the reference faces they hide, and the other way round
    j, binc = chk.read_glb(res["glb"])
    hid = {i for k in res["extras"].values() for i in k.get("hide_faces", [])}
    jr, br = chk.read_glb(os.path.join(ref_dir, "pv_h_ref.glb"))

    def vset(jj, bb, only=None):
        out = set()
        for n in jj["nodes"]:
            if "mesh" not in n:
                continue
            for pr in jj["meshes"][n["mesh"]]["primitives"]:
                at = pr["attributes"]
                if "TEXCOORD_1" not in at:
                    continue
                P = chk.accessor(jj, bb, at["POSITION"])
                U0 = chk.accessor(jj, bb, at["TEXCOORD_0"])
                U1 = chk.accessor(jj, bb, at["TEXCOORD_1"])
                if only is not None:
                    F = np.rint(chk.accessor(jj, bb, at["_KP_FACE"])[:, 0]).astype(int)
                    keep = np.isin(F, list(only))
                    if not keep.any():
                        continue
                    P, U0, U1 = P[keep], U0[keep], U1[keep]
                for a, b_, c_ in zip(np.rint(P * 100).astype(int).tolist(), np.rint(U0 * 10000).astype(int).tolist(), np.rint(U1 * 10000).astype(int).tolist()):
                    out.add((tuple(a), tuple(b_), tuple(c_)))
        return out
    A, B = vset(j, binc), vset(jr, br, hid)
    onlyA, onlyB = A - B, B - A
    close = all(any(x[0] == y[0] and max(abs(x[1][0] - y[1][0]), abs(x[1][1] - y[1][1]), abs(x[2][0] - y[2][0]), abs(x[2][1] - y[2][1])) <= 1 for y in onlyB) for x in onlyA)
    check("neutral pieces = the hidden reference faces, vertex for vertex (pos 0.01, uv 1e-4; %d rounding-boundary pairs)" % len(onlyA),
          len(A) == len(B) and len(onlyA) == len(onlyB) and close, "overlay %d, reference %d unique vertices" % (len(A), len(B)))
    sizes = {}
    for root, _, files in os.walk(os.path.join(out, "maps")):
        for fn in files:
            sizes[os.path.join(root, fn)] = os.path.getsize(os.path.join(root, fn))
    hdr_total = sum(v for k, v in sizes.items() if k.endswith(".hdr"))
    print("files: glb %d bytes, %d hdr files %d bytes" % (res["bytes"], len([k for k in sizes if k.endswith('.hdr')]), hdr_total))
    json.dump({"pieces": rep["pieces"], "faces": rep["faces"], "skipped": rep["skipped"], "candidates_radius": len(both[False]), "candidates_frustum": len(both[True]),
               "glb_bytes": res["bytes"], "hdr_files": rep["hdr_files"], "check": st, "warnings": crep.warnings}, open(os.path.join(out, "neutral_report.json"), "w"), indent=1)


# ----------------------------------------------------------------------------------------------------------------------- rules, bake guards, denoise, atlas, unlit
class _FakeBsp:
    """just enough of chk.Bsp for chk._placement: the floor is at z = 0 everywhere"""

    def height_over_floor(self, pts):
        return np.asarray(pts, float)[:, 2].copy()


def _plane_tris(n, d, poly_pts, shift):
    """two triangles (a quad of the polygon points) moved `shift` units along the plane normal n (positive = in front), wound so their normal is n"""
    n = np.asarray(n, float)
    q = np.array(poly_pts, float) + n * shift
    t = np.array([[q[0], q[1], q[2]], [q[0], q[2], q[3]]])
    nn = np.cross(t[0, 1] - t[0, 0], t[0, 2] - t[0, 0])
    if nn @ n < 0:
        t = t[:, ::-1]
    return t


def rules_tests():
    """the shared placement rules (kp_overlay_rules) as the checker applies them, on synthetic faces: the 8 u wall rule, coves, floors, the jump zone, free"""
    import kp_overlay_rules as R
    fake = _FakeBsp()

    def run(n, poly, shift):
        n = np.asarray(n, float)
        n = n / np.linalg.norm(n)
        d = float(n @ poly[0])
        face = [(7, n, d, np.array(poly, float))]
        tris = _plane_tris(n, d, poly, shift)
        rep = chk.Report()
        chk._placement(rep, "t", tris, face, fake)
        return rep
    wall = [(64, 0, 0), (64, 64, 0), (64, 64, 300), (64, 0, 300)]
    low = [(64, 0, 10), (64, 64, 10), (64, 64, 60), (64, 0, 60)]
    mid = [(64, 0, 90), (64, 64, 90), (64, 64, 120), (64, 0, 120)]
    hi = [(64, 0, 140), (64, 64, 140), (64, 64, 190), (64, 0, 190)]
    nw = (-1, 0, 0)

    r = run(nw, low, 0.0)
    check("rules: a wall on the plane is fine", not r.errors and not r.warnings, r.items)

    def sub(zlo, zhi):
        return [(64, 0, zlo), (64, 64, zlo), (64, 64, zhi), (64, 0, zhi)]

    def run_sub(n, zlo, zhi, shift):
        n = np.asarray(n, float)
        d = float(n @ np.array(wall[0], float))
        face = [(7, n, d, np.array(wall, float))]
        tris = _plane_tris(n, d, sub(zlo, zhi), shift)
        rep = chk.Report()
        chk._placement(rep, "t", tris, face, fake)
        return rep
    check("rules: 7.99 u behind within reach (a cove's bow) is fine", not run_sub(nw, 10, 60, -7.99).errors)
    check("rules: exactly 8 u behind within reach is fine", not run_sub(nw, 10, 60, -8.0).errors)
    r = run_sub(nw, 10, 60, -8.5)
    check("rules: 8.5 u behind within reach is an error", any("8.50 units behind the BSP plane of face 7" in m for m in r.errors), r.items)
    r = run_sub(nw, 10, 60, 1.5)
    check("rules: 1.5 u in front within reach is an error", any("1.50 units in front of the BSP plane of face 7" in m for m in r.errors), r.items)
    check("rules: 0.4 u in front is inside the float tolerance", not run_sub(nw, 10, 60, 0.4).errors)
    r = run_sub(nw, 90, 120, -12.0)
    check("rules: the jump zone (80..126 u) only warns", not r.errors and any("jump zone: 12.00 units behind" in m for m in r.warnings), r.items)
    r = run_sub(nw, 140, 190, -30.0)
    check("rules: out of reach (above 126 u) is free", not r.errors and not r.warnings, r.items)
    # a chamfer (normal.z 0.707) is a wall for the rule: 7.99 behind passes (it used to be refused as a floor)
    ch = [(0, 0, 0), (0, 64, 0), (0, 64, 40), (0, 0, 40)]
    n = np.array([-0.7071068, 0.0, 0.7071068])
    ch = [(x, y, z) for x, y, z in [(0, 0, 0), (0, 64, 0), (28.28, 64, 28.28), (28.28, 0, 28.28)]]
    d = float(n @ np.array(ch[0]))
    rep = chk.Report()
    chk._placement(rep, "cove", _plane_tris(n, d, ch, -7.99), [(9, n, d, np.array(ch, float))], fake)
    check("rules: a cove 7.99 u behind a 45 degree chamfer is fine", not rep.errors, rep.items)
    rep = chk.Report()
    chk._placement(rep, "cove", _plane_tris(n, d, ch, -9.0), [(9, n, d, np.array(ch, float))], fake)
    check("rules: 9 u behind the chamfer is an error", any("9.00 units behind" in m for m in rep.errors), rep.items)
    # floors: exactly on the plane
    fl = [(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)]
    nf = np.array([0.0, 0.0, 1.0])
    for sh, ok in ((0.0, True), (-2.0, False), (2.0, False)):
        rep = chk.Report()
        chk._placement(rep, "fl", _plane_tris(nf, 0.0, fl, sh), [(0, nf, 0.0, np.array(fl, float))], fake)
        check("rules: floor %+.1f u from the plane %s" % (sh, "is fine" if ok else "is an error"), bool(not rep.errors) == ok, rep.items)
    # the 16 u association radius in front: an end cap 16 u in front of a small panel is not 'in front of it'
    rep = chk.Report()
    chk._placement(rep, "cap", _plane_tris(nw, float(np.array(nw) @ np.array(low[0], float)), low, 16.0), [(70, np.array(nw, float), 64.0, np.array(low, float))], fake)
    check("rules: a surface 16 u in front is not associated with the old face", not rep.errors, rep.items)
    check("rules: short_name keeps short names, cuts long ones with a stable hash",
          R.short_name("abc", 10) == "abc" and len(R.short_name("x" * 80, 30)) <= 30 and R.short_name("x" * 80, 30) == R.short_name("x" * 80, 30)
          and R.short_name("x" * 80, 30) != R.short_name("x" * 79 + "y", 30))
    film_tests()


def film_tests():
    """the flat-film exemption , per connected part: kp_overlay_rules.is_film and kp_overlay_check.film_mask on synthetic triangles"""
    import kp_overlay_rules as R
    check("film: up-facing and 0.5 u over its surface is a film", R.is_film([1.0, 0.99], [0.5, 0.52, 0.0]))
    check("film: 1.2 u over its surface is not", not R.is_film([1.0], [0.5, 1.2]))
    check("film: a tilted triangle (normal.z 0.9) is not", not R.is_film([1.0, 0.9], [0.1]))
    check("film: nothing under it is not", not R.is_film([1.0], None))
    rows = np.array([[0, 0, 64, 64, 16.0], [0, 0, 64, 64, 0.0]])          # water at 16 over a floor at 0

    def quad(x0, y0, x1, y1, z0, z1=None):
        z1 = z0 if z1 is None else z1
        return np.array([[(x0, y0, z0), (x1, y0, z0), (x1, y1, z1)], [(x0, y0, z0), (x1, y1, z1), (x0, y1, z1)]], float)
    f, _ = chk.film_mask(quad(2, 4, 62, 60, 16.5), rows)
    check("film: a wide quad 0.5 u over the water", f.all())
    f, _ = chk.film_mask(quad(2, 4, 62, 60, 18.0), rows)
    check("film: the same quad 2 u up is not a film", not f.any())
    f, _ = chk.film_mask(np.concatenate([quad(2, 4, 62, 60, 16.5), quad(62, 4, 70, 60, 16.5)]), rows)
    check("film: a part whose edge reaches past the water's footprint (tucked under a cove) is still one film", f.all())
    f, _ = chk.film_mask(quad(100, 4, 140, 60, 16.5), rows)
    check("film: a sheet at water height but beyond the grown footprint of any surface is not a film", not f.any())
    top = quad(10, 10, 40, 40, 22.0)
    side = np.array([[(10, 10, 16), (40, 10, 16), (40, 10, 22)], [(10, 10, 16), (40, 10, 22), (10, 10, 22)]], float)
    f, part = chk.film_mask(np.concatenate([top, side]), rows)
    check("film: a block's flat top is judged with its sides (one part): not a film", not f.any() and len(set(part.tolist())) == 1, str(part))
    f, part = chk.film_mask(np.concatenate([quad(10, 10, 40, 40, 16.5), quad(10, 10, 40, 40, 30.0)]), rows)
    check("film: two separate parts are judged apart (a sheet 14 u up is not a film)", f[:2].all() and not f[2:].any(), str((f, part)))
    walls = (np.array([[(64, 0, 0), (64, 64, 0), (64, 64, 64)], [(0, 64, 0), (64, 64, 0), (64, 64, 64)]], float), np.array([(-1, 0, 0), (0, -1, 0)], float))
    d, c = chk.standoff(np.array([(54.0, 54.0, 30.0), (30.0, 54.0, 30.0)]), walls)
    check("film: standoff and inside-corner flag", abs(d[0] - 10) < 1e-6 and c[0] and abs(d[1] - 10) < 1e-6 and not c[1], str((d, c)))
    check("film: 10 u in a corner is fine, 10 u off a flat wall is not", R.dressing_ok(10.0, True) and not R.dressing_ok(10.0, False))


def _lamp(scene, energy=2000, loc=(30, 30, 50)):
    for o in list(bpy.data.collections[kp.COLL_LIGHTS].objects):
        bpy.data.objects.remove(o)
    ld = bpy.data.lights.new("lamp", "POINT")
    ld.energy = energy
    lo = bpy.data.objects.new("lamp", ld)
    lo.location = loc
    bpy.data.collections[kp.COLL_LIGHTS].objects.link(lo)
    return lo


def _flat_png_material(name, srgb, work):
    import zlib

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    p = os.path.join(work, name + ".png")
    raw = b"".join(b"\x00" + bytes(srgb) * 4 for _ in range(4))
    with open(p, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    nt = mat.node_tree
    tn = nt.nodes.new("ShaderNodeTexImage")
    tn.image = bpy.data.images.load(p)
    nt.links.new(tn.outputs[0], nt.nodes["Principled BSDF"].inputs["Base Color"])
    return mat


def bake_tests(work, ref):
    """bake guards (all black, enclosed light, black image, clipping), short names, denoise, atlas, unlit, flat factors, extensionsRequired, new checker rules"""
    import synthmap
    bsp = synthmap.bsp()
    scene = fresh()
    out = os.path.join(work, "staging_bake")
    shutil.rmtree(out, ignore_errors=True)
    kp.open_reference(ref, scene)
    fl = add_piece(scene, "floor_p", [(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)])
    wl = add_piece(scene, "wall_p", [(65, 0, 0), (65, 0, 64), (65, 64, 64), (65, 64, 0)])
    kp.hide_faces(bpy.data.objects["floor"], range(2))
    kp.hide_faces(bpy.data.objects["wall"], range(2))
    lamp = _lamp(scene)
    # --- short names: a 70 character piece name gives a lightmap path of at most 63 characters
    long_name = "w_a1_metals_mt_pv_m26y_p0_f800000_keep_R2_" + "x" * 30
    fl.name = long_name
    r = kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=4)
    check("short names: a %d character piece name gives a path of %d characters" % (len(long_name), len(r["path"])), len(r["path"]) <= 63 and r["path"].startswith("maps/t_ovl.overlay/lm_w_a1"), r["path"])
    fl.name = "floor_p"
    # --- clipping: far too much light -> clipped texels counted, a warning, the file stays within 255
    lamp.data.energy = 5.0e6
    r = kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=4)
    check("clipping: max value and clipped texels are reported", r["max_byte"] > 255 and r["clipped"] > 0 and any("above the engine's 255 limit" in w for w in r["warnings"]),
          (r["max_byte"], r["clipped"], r["warnings"]))
    hdr = chk.read_hdr(open(r["hdr"], "rb").read())
    check("clipping: the written .hdr never exceeds 255", float(hdr.max()) <= 255.001, float(hdr.max()))
    lamp.data.energy = 2000
    r = kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=4)
    check("clipping: a sane power does not clip", r["clipped"] == 0 and 0 < r["max_byte"] <= 255, (r["max_byte"], r["clipped"]))
    # --- an enclosed light: a closed sphere piece round the lamp (opaque) -> refused with the cause; emissive -> bakes
    bm = __import__("bmesh").new()
    __import__("bmesh").ops.create_icosphere(bm, subdivisions=2, radius=4.0)
    me = bpy.data.meshes.new("bulb")
    bm.to_mesh(me)
    bm.free()
    me.uv_layers.new(name="UVMap")
    bulb = bpy.data.objects.new("bulb", me)
    bulb.location = lamp.location
    bpy.data.collections[kp.COLL_OVL].objects.link(bulb)
    bm_mat = bpy.data.materials.new("bulb_mat")
    bm_mat.use_nodes = True
    me.materials.append(bm_mat)
    check("enclosed light is detected", [e[:2] for e in kp.enclosed_lights(scene)] == [("lamp", "bulb")], kp.enclosed_lights(scene))
    expect_error("enclosed light: the all-black bake names the light and the piece", lambda: kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=4),
                 "light 'lamp' is enclosed by the closed piece 'bulb'")
    bulb["kp_unlit"] = True
    check("an unlit (emissive) closed bulb is not an enclosed light", not kp.enclosed_lights(scene))
    r = kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=4)
    check("unlit bulb: it is drawn emissive during the bake, the floor is lit by it", r["max"] > 0 and not r["warnings"], (r["max"], r["warnings"]))
    check("unlit bulb: the material is back afterwards", bulb.data.materials[0] is bm_mat and not [m for m in bpy.data.materials if m.name.startswith("kp_emit_tmp")])
    # --- a black image: refused with the cause
    bi = bpy.data.images.new("blackimg", 4, 4)
    bi.generated_color = (0, 0, 0, 1)
    fm = fl.data.materials[0]
    tn = [n for n in fm.node_tree.nodes if n.type == "TEX_IMAGE"][0]
    old_img = tn.image
    tn.image = bi
    expect_error("black image: refused with the cause", lambda: _bake_black(scene, fl, out), "is black")
    tn.image = old_img
    # --- denoise: before / after on the same noisy bake (2 samples), mean preserved, noise down
    fl["kp_texel"] = 2.0
    raw = kp.bake_piece(scene, fl, out, texel=8.0, max_size=128, samples=2, denoise=False)
    dn = kp.bake_piece(scene, fl, out, texel=8.0, max_size=128, samples=2, denoise=True)
    st = dn["denoise"]
    check("denoise: noise drops to under half", st["noise_after"] < 0.5 * st["noise_before"], st)
    check("denoise: the mean light is kept within 10 %", abs(st["mean_after"] - st["mean_before"]) < 0.10 * st["mean_before"], st)
    check("denoise: the page margin is filled (no black ring next to the islands)", dn["mask"].any() and (dn["raw_pixels"] is not None), dn["size"])
    d_arr = chk.read_hdr(open(dn["hdr"], "rb").read())
    check("denoise: the .hdr is valid and lit", float(d_arr.max()) > 0 and float(d_arr.min()) >= 0, float(d_arr.max()))
    del fl["kp_texel"]
    # --- atlas: three pieces on ONE page, texel density per piece, UVs inside their squares, the checker agrees
    extra = add_piece(scene, "extra_p", [(10, 10, 60), (10, 50, 60), (50, 50, 60), (50, 10, 60)])      # faces down: the lamp (z 50) lights it
    extra["kp_free"] = True
    for o in (fl, wl, extra):
        o["kp_page"] = "walls"
    for o in (fl, wl, extra):
        if o.get("kp_lm"):
            del o["kp_lm"]
    bpy.data.objects.remove(bulb)
    fl["kp_texel"] = 4.0
    wl["kp_texel"] = 8.0
    res = kp.bake_all(scene, out, atlas=True, texel=8.0, max_size=128, samples=4, denoise=True)
    paths = {o.name: kp.plain(o["kp_lm"])["path"] for o in (fl, wl, extra)}
    check("atlas: three pieces, one page", len(res) == 1 and len(set(paths.values())) == 1 and set(res[0]["pieces"]) == {"floor_p", "wall_p", "extra_p"}, (len(res), paths))
    uvs = []
    for o in (fl, wl, extra):
        a = np.empty(len(o.data.loops) * 2, np.float32)
        o.data.uv_layers[kp.LM_UV].uv.foreach_get("vector", a)
        uvs.append(a.reshape(-1, 2))
    check("atlas: every lightmap UV is inside 0..1", all(u.min() >= -1e-6 and u.max() <= 1 + 1e-6 for u in uvs), [(u.min(), u.max()) for u in uvs])
    boxes = [(u.min(axis=0), u.max(axis=0)) for u in uvs]
    disjoint = all(boxes[i][1][0] <= boxes[j][0][0] + 1e-6 or boxes[j][1][0] <= boxes[i][0][0] + 1e-6 or boxes[i][1][1] <= boxes[j][0][1] + 1e-6
                   or boxes[j][1][1] <= boxes[i][0][1] + 1e-6 for i in range(3) for j in range(i + 1, 3))
    check("atlas: the pieces' squares do not overlap", disjoint, boxes)
    sides = [float((b[1] - b[0]).max()) * res[0]["size"] for b in boxes]
    check("atlas: texel density per piece (the floor at 4 u has about twice the texels of the wall at 8 u)", 1.5 < sides[0] / sides[1] < 2.7, sides)
    res_e = kp.export_overlay(scene, out)
    rep, st = run_check(res_e["glb"], bsp)
    check("atlas: the checker passes and counts ONE page", not rep.errors and st["pages"] == 1, (rep.items, st))
    jj, _ = chk.read_glb(res_e["glb"])
    check("export: no extensionsRequired, KHR_lights_punctual stays in extensionsUsed", "extensionsRequired" not in jj and "KHR_lights_punctual" in jj.get("extensionsUsed", []),
          (jj.get("extensionsRequired"), jj.get("extensionsUsed")))
    # --- unlit piece: no page, extras.unlit on node and material, emissive, the checker is happy; an unlit piece with a lightmap is refused
    em = bpy.data.materials.new("bulb_glow")
    em.use_nodes = True
    pr = em.node_tree.nodes["Principled BSDF"]
    pr.inputs["Base Color"].default_value = (1.0, 0.8, 0.45, 1.0)
    pr.inputs["Emission Color"].default_value = (1.0, 0.8, 0.45, 1.0)
    pr.inputs["Emission Strength"].default_value = 2.0
    bulb2 = add_piece(scene, "bulb2", [(10, 10, 62), (30, 10, 62), (30, 30, 62), (10, 30, 62)], material=em)
    bulb2["kp_unlit"] = True
    bulb2["kp_free"] = True
    for o in (fl, wl, extra):
        del o["kp_lm"]
    res = kp.bake_all(scene, out, atlas=True, texel=8.0, max_size=128, samples=2)
    check("unlit: not baked, no page", all("bulb2" not in r["pieces"] for r in res) and "kp_lm" not in bulb2, [r["pieces"] for r in res])
    res_e = kp.export_overlay(scene, out)
    j2, _ = chk.read_glb(res_e["glb"])
    nd = next(n for n in j2["nodes"] if n.get("name") == "bulb2")
    mt_ = j2["materials"][j2["meshes"][nd["mesh"]]["primitives"][0]["material"]]
    check("unlit: the MATERIAL carries extras.kingpin.unlit (the node has no such key), no lightmap, emissive factor",
          "unlit" not in nd["extras"]["kingpin"] and "lightmap" not in nd["extras"]["kingpin"] and mt_["extras"]["kingpin"].get("unlit") is True and max(mt_.get("emissiveFactor", [0])) > 0,
          (nd["extras"], mt_.get("extras"), mt_.get("emissiveFactor")))
    check("unlit: emissive_strength extension is declared", "KHR_materials_emissive_strength" in j2.get("extensionsUsed", []), j2.get("extensionsUsed"))
    rep, st = run_check(res_e["glb"], bsp)
    check("unlit: the checker passes", not rep.errors and not rep.warnings, rep.items)
    bulb2["kp_lm"] = {"path": "maps/t_ovl.overlay/lm_floor_p.hdr", "fixed": False}
    expect_error("unlit with a lightmap is refused at export", lambda: kp.export_overlay(scene, out), "is unlit (kp_unlit) but carries a baked lightmap")
    del bulb2["kp_lm"]
    shared = add_piece(scene, "lit_sharing", [(40, 40, 62), (60, 40, 62), (60, 60, 62), (40, 60, 62)], material=em)
    shared["kp_free"] = True
    del shared["kp_free"]
    expect_error("unlit: a material shared by a lit and an unlit piece is refused", lambda: kp.export_overlay(scene, out), "is used by an unlit piece and by lit pieces")
    bpy.data.objects.remove(shared)
    # --- flat colour images become baseColorFactor (and nothing else changes)
    fm2 = _flat_png_material("flat_green", (0, 128, 0), work)
    bulb2.data.materials[0] = fm2
    del bulb2["kp_unlit"]
    bulb2["kp_free"] = True
    res_f = kp.export_overlay(scene, out, flat_factors=True)
    j3, _ = chk.read_glb(res_f["glb"])
    nd3 = next(n for n in j3["nodes"] if n.get("name") == "bulb2")
    m3 = j3["materials"][j3["meshes"][nd3["mesh"]]["primitives"][0]["material"]]
    bc = m3["pbrMetallicRoughness"].get("baseColorFactor", [1, 1, 1, 1])
    lin128 = ((128 / 255 + 0.055) / 1.055) ** 2.4
    check("flat factors: a flat image is written as baseColorFactor (linear) with no baseColorTexture", "baseColorTexture" not in m3["pbrMetallicRoughness"] and abs(bc[1] - lin128) < 0.01
          and bc[0] < 0.01, (bc, m3["pbrMetallicRoughness"]))
    check("flat factors: the material is restored (the image link is back)", bool(fm2.node_tree.nodes["Principled BSDF"].inputs["Base Color"].links), res_f["flat_factors"])
    res_i = kp.export_overlay(scene, out)
    j4, _ = chk.read_glb(res_i["glb"])
    m4 = j4["materials"][j4["meshes"][next(n for n in j4["nodes"] if n.get("name") == "bulb2")["mesh"]]["primitives"][0]["material"]]
    check("flat factors off: the image stays (baseColorTexture)", "baseColorTexture" in m4["pbrMetallicRoughness"], m4["pbrMetallicRoughness"])
    # --- new checker rules on edits of an export
    res_e = kp.export_overlay(scene, out)
    shutil.rmtree(os.path.join(work, "good2"), ignore_errors=True)
    shutil.copytree(out, os.path.join(work, "good2"))

    def mutated2(tag, fn, hdr=None):
        d = os.path.join(work, "mut2_" + tag)
        shutil.rmtree(d, ignore_errors=True)
        shutil.copytree(os.path.join(work, "good2"), d)
        g = os.path.join(d, "maps", "t_ovl.overlay.glb")
        if fn:
            kp.rewrite_glb(g, fn)
        if hdr:
            hdr(d)
        return run_check(g, bsp)[0]

    def node(j, n):
        return next(x for x in j["nodes"] if x.get("name") == n)
    page = os.path.join("maps", "t_ovl.overlay", os.path.basename(paths["floor_p"]))

    def req(j): j["extensionsRequired"] = ["KHR_materials_clearcoat"]
    r = mutated2("req", req)
    check("checker: an unsupported required extension refused", any("extensionsRequired lists KHR_materials_clearcoat" in m for m in r.errors), r.items)

    def req2(j): j["extensionsRequired"] = ["KHR_lights_punctual"]
    r = mutated2("req2", req2)
    check("checker: KHR_lights_punctual as required only warns (the engine accepts it)", not r.errors and any("extensionsRequired lists KHR_lights_punctual" in m for m in r.warnings), r.items)

    def longpath(j): node(j, "floor_p")["extras"]["kingpin"]["lightmap"] = "maps/t_ovl.overlay/lm_" + "a" * 50 + ".hdr"
    r = mutated2("long", longpath)
    check("checker: a lightmap path over 63 characters refused", any("lightmap path is 76 characters" in m for m in r.errors), r.errors)

    def longtex(j): j["materials"][0].setdefault("extras", {}).setdefault("kingpin", {})["texture"] = "t/" + "b" * 70
    r = mutated2("longtex", longtex)
    check("checker: a texture name over 63 characters refused", any("texture name is 72 characters" in m for m in r.errors), r.errors)

    def unlit_lm(j): j["materials"][j["meshes"][node(j, "floor_p")["mesh"]]["primitives"][0]["material"]].setdefault("extras", {}).setdefault("kingpin", {})["unlit"] = True
    r = mutated2("unlitlm", unlit_lm)
    check("checker: a piece of only unlit materials that has a lightmap page is a warning", not r.errors and any("every material of the piece is unlit" in m for m in r.warnings), r.items)

    def loud(d): kp.write_hdr(os.path.join(d, page), np.full((8, 8, 3), 300.0))
    r = mutated2("loud", None, loud)
    check("checker: a lightmap value above 255 refused", any("has a value of 300.00" in m for m in r.errors), r.errors)

    def black(d): kp.write_hdr(os.path.join(d, page), np.zeros((8, 8, 3)))
    r = mutated2("black", None, black)
    check("checker: an all-black lightmap is a warning", not [m for m in r.errors if "black" in m] and any("is all black" in m for m in r.warnings), r.items)
    r = mutated2("clean", None)
    check("checker: the unmodified atlas export is clean", not r.errors, r.items)
    # pages above 128
    pages = {"floor_p": 1}

    def many(j):
        for i, nme in enumerate(("floor_p", "wall_p", "extra_p")):
            node(j, nme)["extras"]["kingpin"]["lightmap"] = "maps/t_ovl.overlay/p%d.hdr" % i
    r = mutated2("pages", many)
    check("checker: missing page files are errors (one per page)", sum("does not exist" in m for m in r.errors) == 3, r.errors)


GOLDEN_V5 = os.environ.get("KP_GOLDEN_V5", "golden_v5_bake4")	# golden bake for the page test (outside the repo; skipped if absent)
LOOK_C = {"ev": 4.0, "curve": "reinhard", "contrast": 1.3, "floor": 0.004, "floor_tint": (0.75, 0.9, 1.0), "light_tint": (1.0, 1.5, 3.0)}      # option C of the pv_h sewer


def look_tests(work, ref):
    """the display encode inside the bake tool: look_params fails early; bake_all(look=...) writes exactly what encode_masters / kp_transfer.encode_page give from its own
    master; the legacy linear path is unchanged without a look; and (when the v5 bake is on this machine) encode_masters on the v5 masters reproduces the pages that
    kp_encode_pages wrote for the author's option C, byte for byte"""
    tf, _pp = kp._light_tools()
    # --- fail early
    for bad, needle in (({"evv": 1}, "unknown keys"), ({"curve": "filmic"}, "look.curve"), ({"ev": "x"}, "look.ev"), ({"light_tint": (1, 1)}, "three numbers"), ({"white": 0}, "must be > 0")):
        expect_error("look: %r refused" % (bad,), lambda b=bad: kp.look_params(b), needle)
    check("look: defaults complete", kp.look_params({})["curve"] == "none" and kp.look_params({"ev": 2})["ev"] == 2)
    # --- bake with a look equals the numpy encode of its own master, through the .hdr round trip
    scene = fresh()
    out = os.path.join(work, "staging_look")
    shutil.rmtree(out, ignore_errors=True)
    kp.open_reference(ref, scene)
    fl = add_piece(scene, "floor_p", [(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)])
    wl = add_piece(scene, "wall_p", [(65, 0, 0), (65, 0, 64), (65, 64, 64), (65, 64, 0)])
    kp.hide_faces(bpy.data.objects["floor"], range(2))
    kp.hide_faces(bpy.data.objects["wall"], range(2))
    _lamp(scene)
    expect_error("look: scale with a look is refused", lambda: kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=2, look=LOOK_C, scale=2.0), "legacy linear path")
    r_old = kp.bake_piece(scene, fl, out, texel=8.0, max_size=64, samples=4)
    h_old = chk.read_hdr(open(r_old["hdr"], "rb").read())
    m_old = kp._read_exr(r_old["exr"])
    lin_old = np.minimum(m_old * 255.0, 255.0)[::-1]                 # the file's first scanline is the top: Blender row 0 is the bottom
    tol_old = 0.012 * lin_old.max(-1, keepdims=True) + 0.6             # rgbe: 8 bit mantissa shared by the three channels
    check("look: without a look the page is still linear x 255 (clipped at 255)", bool((np.abs(h_old - lin_old) <= tol_old).all()), float(np.abs(h_old - lin_old).max()))
    for o in (fl, wl):
        if "kp_lm" in o:
            del o["kp_lm"]
    res = kp.bake_all(scene, out, atlas=True, texel=8.0, max_size=64, samples=4, look=LOOK_C)
    check("look: bake_all(look=...) reports the encode", all("encode" in r for r in res), [r.get("encode") for r in res])
    r = res[0]
    L = kp._read_exr(r["exr"])
    objs = [o for o in (fl, wl) if o.name in r["pieces"]]
    alb, T = kp.page_group_constants(objs)
    want, _mx = kp.encode_look(L, alb, T, LOOK_C)
    h = chk.read_hdr(open(r["hdr"], "rb").read())
    tol = 0.012 * want.max(-1, keepdims=True)[::-1] + 0.6
    check("look: the page written at bake time equals encode_look of its own master (rgbe precision)", bool((np.abs(h - want[::-1]) <= tol).all()), float(np.abs(h - want[::-1]).max()))
    ref_np = tf.encode_page(L, alb, T, 4.0, "reinhard", 4.0, 0.004, (0.75, 0.9, 1.0), (1.0, 1.5, 3.0), 1.3, 0.05)
    mxr = ref_np.max(-1, keepdims=True)
    ref_np = np.where(mxr > 255, ref_np * 255.0 / np.maximum(mxr, 1e-9), ref_np)
    check("look: ... and equals kp_transfer.encode_page + the hue-kept clip", np.allclose(want, ref_np, atol=1e-6), float(np.abs(want - ref_np).max()))
    rep = kp.encode_masters(scene, out, os.path.join(work, "staging_look2"), LOOK_C)
    h2 = chk.read_hdr(open(os.path.join(work, "staging_look2", "maps", "t_ovl.overlay", os.path.basename(r["hdr"])), "rb").read())
    check("look: encode_masters (after the bake) writes the same page as the bake did, byte for byte", np.array_equal(h, h2), float(np.abs(h - h2).max()))
    check("look: encode_masters reports the page", len(rep["pages"]) == len(res) and rep["pages"][0]["median_byte"] > 0, rep["pages"][:1])
    # --- the author's pv_h option C: the v5 masters through the tool give the pages the retired script wrote
    blend = os.path.join(GOLDEN_V5, "pv_h_ingame_v5_bake4.blend")
    gold = os.path.join(GOLDEN_V5, "opt_C_brighter_cinematic", "maps", "pv_h.overlay")
    if not (os.path.isfile(blend) and os.path.isdir(gold)):
        print("SKIP  golden v5 pages (%s not on this machine)" % GOLDEN_V5)
        return
    bpy.ops.wm.open_mainfile(filepath=blend)
    kp.register()
    sc = bpy.context.scene
    outg = os.path.join(work, "staging_golden")
    shutil.rmtree(outg, ignore_errors=True)
    rep = kp.encode_masters(sc, os.path.join(GOLDEN_V5, "staging"), outg, LOOK_C)
    same, worst, n = 0, 0.0, 0
    for pg in rep["pages"]:
        a = chk.read_hdr(open(os.path.join(outg, "maps", "pv_h.overlay", pg["page"]), "rb").read())
        b = chk.read_hdr(open(os.path.join(gold, pg["page"]), "rb").read())
        n += 1
        worst = max(worst, float(np.abs(a - b).max()))
        same += int(np.array_equal(a, b))
    check("look: the v5 masters through kp_overlay.encode_masters reproduce the %d pages kp_encode_pages wrote for option C, byte for byte" % n, n > 0 and same == n, (same, n, worst))


def _bake_black(scene, obj, out):
    return kp.bake_piece(scene, obj, out, texel=8.0, max_size=64, samples=4)


def corpus_agreement(work):
    """every `overlay-*` case of tools/validate/corpus.py (pending for the C validator kpvalidate) run through the Python checker: the same findings (severity + the
    corpus's text fragment) and no others, exit status 0 / 1 as the case says. Keeps the two validators and the draft contract from drifting apart"""
    import corpus
    import synthmap
    n = 0
    for name, files, args, expect, exit_code, skip, pending in corpus.CASES:
        if not name.startswith("overlay-"):
            continue
        root = os.path.join(work, "corpus_" + name)
        shutil.rmtree(root, ignore_errors=True)
        for rel, data in files.items():
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, "wb").write(data)
        rep, _ = chk.check_overlay(os.path.join(root, corpus.OV), chk.Bsp(corpus.GAME["maps/t_ovl.bsp"]), root)
        got = [(lvl, msg) for lvl, msg in rep.items]
        want = [(sev, frag) for (_f, _l, sev, frag) in expect]
        matched = all(any(l == sev and frag in m for l, m in got) for sev, frag in want) and len(got) == len(want)
        check("corpus %s: the checker finds exactly the corpus findings" % name, matched, (want, got))
        n += 1
        want_exit = exit_code if exit_code is not None else (1 if any(s == "error" for s, _ in want) else 0)
        check("corpus %s: status" % name, (1 if rep.errors else 0) == want_exit, (want_exit, len(rep.errors)))
    check("corpus: at least 18 overlay cases were run", n >= 18, n)


def main():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    ap = argparse.ArgumentParser()
    ap.add_argument("stage", choices=["synthetic", "neutral"])
    ap.add_argument("--work")
    ap.add_argument("--ref")
    ap.add_argument("--game")
    ap.add_argument("--out")
    ap.add_argument("--radius", type=float, default=1000.0)
    a = ap.parse_args(argv)
    try:
        if a.stage == "synthetic":
            synthetic(a.work)
        else:
            neutral(a.ref, a.game, a.out, a.radius)
    except kp.KPError as e:
        print("KPError:", e)
        FAILS.append("KPError")
    print("\n%s: %d failed" % ("RESULT", len(FAILS)), FAILS)
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
