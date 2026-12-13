"""Headless Blender import test of a bsp2gltf output.

    "C:\Program Files\Blender Foundation\Blender 5.3\blender.exe" -b --factory-startup --python D:\src\kingpin-source\tools\maps\bsp2gltf_blender_test.py -- GLB_PATH [REPORT_JSON]

Imports the .glb with Blender's own glTF importer and reports: object counts, whether the `_KP_FACE` per-vertex attribute survived (name,
domain, data type, and whether its values equal the node's extras.kingpin.bsp.faces), whether node extras arrive as custom properties,
the UV maps (TEXCOORD_0 and TEXCOORD_1), materials and whether their image textures loaded, lights, camera and animation.
Run inside Blender (bpy); use absolute paths.
"""
import json
import os
import sys

import bpy

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
if not argv:
    raise SystemExit("usage: blender -b --factory-startup --python bsp2gltf_blender_test.py -- GLB [REPORT_JSON]")
glb = os.path.abspath(argv[0])
report_path = os.path.abspath(argv[1]) if len(argv) > 1 else os.path.splitext(glb)[0] + "_blender_report.json"

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=glb)

R = {"blender": bpy.app.version_string, "glb": glb}
objs = list(bpy.data.objects)
R["objects"] = len(objs)
R["by_type"] = {}
for o in objs:
    R["by_type"][o.type] = R["by_type"].get(o.type, 0) + 1
meshes = [o for o in objs if o.type == "MESH"]
R["meshes"] = len(meshes)
R["vertices"] = sum(len(o.data.vertices) for o in meshes)
R["polygons"] = sum(len(o.data.polygons) for o in meshes)


def prop(o, key):
    if key in o.keys():
        v = o[key]
        try:
            return v.to_dict()
        except AttributeError:
            return v
    return None


# the per-vertex face id
with_attr = 0
attr_info = {}
match = mismatch = 0
no_extras = 0
first_extras = None
for o in meshes:
    me = o.data
    a = me.attributes.get("_KP_FACE")
    if a is None:
        alt = [x.name for x in me.attributes if "KP" in x.name.upper() or "FACE" in x.name.upper()]
        if alt and "alt" not in attr_info:
            attr_info["alt"] = alt
        continue
    with_attr += 1
    attr_info.setdefault("domain", a.domain)
    attr_info.setdefault("data_type", a.data_type)
    ex = prop(o, "kingpin")
    if ex is None:
        no_extras += 1
        continue
    if first_extras is None:
        first_extras = {k: ex[k] for k in list(ex)[:8]}
    faces = ex.get("bsp", {}).get("faces")
    if faces is None:
        continue
    vals = [0] * len(me.vertices)
    if a.domain == "POINT":
        vals = [int(round(d.value)) for d in a.data]
    elif a.domain == "CORNER":
        vals = [int(round(d.value)) for d in a.data]
    elif a.domain == "FACE":
        vals = [int(round(d.value)) for d in a.data]
    if set(vals) == set(int(f) for f in faces):
        match += 1
    else:
        mismatch += 1
R["_KP_FACE"] = {"meshes_with_attribute": with_attr, "of_meshes": len(meshes), **attr_info,
                 "value_sets_equal_to_extras_faces": match, "value_sets_different": mismatch}
R["extras"] = {"objects_with_kingpin_property": sum(1 for o in objs if "kingpin" in o.keys()),
               "meshes_without": no_extras, "sample": first_extras}

# bmodel and entity extras
bm = [o for o in objs if o.name.startswith("bmodel_")]
R["bmodels"] = {"objects": len(bm),
                "with_bmodel_key": sum(1 for o in bm if isinstance(prop(o, "kingpin"), dict) and "bmodel" in prop(o, "kingpin")),
                "with_entity_keys": sum(1 for o in bm if isinstance(prop(o, "kingpin"), dict) and "entity" in prop(o, "kingpin"))}
# UV maps
uvn = {}
for o in meshes:
    n = tuple(u.name for u in o.data.uv_layers)
    uvn[n] = uvn.get(n, 0) + 1
R["uv_layers"] = {" + ".join(k): v for k, v in uvn.items()}
# materials / textures
mats = list(bpy.data.materials)
shown = loaded = 0
for m in mats:
    if not m.use_nodes:
        continue
    imgs = [n for n in m.node_tree.nodes if n.type == "TEX_IMAGE" and n.image]
    if imgs:
        shown += 1
        if imgs[0].image.size[0] > 0 and imgs[0].image.has_data:
            loaded += 1
    # linked to base colour?
R["materials"] = {"count": len(mats), "with_image_texture_node": shown, "image_has_data": loaded,
                  "images": len(bpy.data.images)}
linked = 0
for m in mats:
    if not m.use_nodes:
        continue
    for n in m.node_tree.nodes:
        if n.type == "BSDF_PRINCIPLED" and n.inputs["Base Color"].is_linked:
            linked += 1
            break
R["materials"]["base_color_linked"] = linked
# lights / camera / animation
lights = [o for o in objs if o.type == "LIGHT"]
R["lights"] = {"count": len(lights), "types": {}, "sample_energy_W": [round(o.data.energy, 1) for o in lights[:5]],
               "sample_extras_light": [prop(o, "kingpin") and prop(o, "kingpin").get("entity", {}).get("light") for o in lights[:5]]}
for o in lights:
    R["lights"]["types"][o.data.type] = R["lights"]["types"].get(o.data.type, 0) + 1
cams = [o for o in objs if o.type == "CAMERA"]
R["cameras"] = len(cams)
if cams:
    c = cams[0]
    ad = c.animation_data
    R["camera"] = {"name": c.name, "fcurves": len(ad.action.fcurves) if ad and ad.action and hasattr(ad.action, "fcurves") else None,
                   "action": ad.action.name if ad and ad.action else None,
                   "frame_range": list(ad.action.frame_range) if ad and ad.action else None,
                   "location": list(c.location), "scene_fps": bpy.context.scene.render.fps}
R["actions"] = len(bpy.data.actions)
# empties
R["empties"] = R["by_type"].get("EMPTY", 0)
# bounding sanity: size in Blender units (Kingpin units)
if meshes:
    import mathutils
    mn = [1e30] * 3
    mx = [-1e30] * 3
    for o in meshes[:300]:
        for c in o.bound_box:
            w = o.matrix_world @ mathutils.Vector(c)
            for k in range(3):
                mn[k] = min(mn[k], w[k])
                mx[k] = max(mx[k], w[k])
    R["bounds_first_300_meshes"] = {"min": [round(x, 1) for x in mn], "max": [round(x, 1) for x in mx]}
R["file_mb"] = round(os.path.getsize(glb) / 1048576.0, 2)

with open(report_path, "w") as f:
    json.dump(R, f, indent=1)
print("BSP2GLTF_BLENDER_REPORT " + json.dumps(R))
