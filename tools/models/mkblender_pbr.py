"""mkblender_pbr.py: the Blender round trip of the pbr materials (design doc section 22.8). Made from scratch by script: no game data.

    blender --background --factory-startup --python tools/models/mkblender_pbr.py -- OUTDIR

A displaced high-poly plane (160 x 160 quads, 32 x 32 units: a round dent, a round bump and a shallow groove) is baked by Cycles to a
tangent-space normal map (OpenGL, +Y up: the Blender default and glTF's convention) on a low-poly plane (one quad) above it. Written, all with
the material's custom property `kingpin = {"shading": "pbr"}` (the exporter writes it as the glTF material extras), env = none:

    OUTDIR/kppbr/models/pbrb/bl_high.glb        the high-poly geometry, no normal map (its shading comes from its vertex normals)
    OUTDIR/kppbr/models/pbrb/bl_low_tan.glb     the low-poly plane with the baked map, exported with TANGENT (Blender's MikkTSpace)
    OUTDIR/kppbr/models/pbrb/bl_low_notan.glb   the same without TANGENT (the engine generates them with MikkTSpace at load)

with one-frame MD2 originals (tools/models/mkgltf_pbr.py's stand-in) and OUTDIR/cases.txt, the r_pbrtest case file: per model the same tiles
(the eye above the plane and two oblique views, directional lighting, three light directions). tools/models/pbr_ref.py blender OUTDIR PREFIX
compares: each low-poly tile against the high-poly tile, mean absolute difference over the tile's interior at most 3 / 255 (the bake's own error:
a 256 x 256 map of geometry sampled per vertex); the two exports against each other at most 1 / 255. Both limits were set before the first run.
"""
import bpy, sys, os, math

argv = sys.argv[sys.argv.index("--") + 1:]
OUT = argv[0]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkgltf_pbr as K                      # the MD2 stand-in writer (standard library only)

D = os.path.join(OUT, "kppbr", "models", "pbrb")
os.makedirs(D, exist_ok=True)
SIZE = 32.0
GRID = 160
MAP = 256


def height(x, y):
    """the relief in units: a dent (radius 6, depth 1.5), a bump (radius 5, height 1.2), a groove along y = -9 (depth 0.6, half-width 2)"""
    h = 0.0
    r = math.hypot(x + 6, y - 5) / 6.0
    if r < 1:
        h -= 1.5 * math.cos(r * math.pi / 2) ** 2
    r = math.hypot(x - 7, y + 4) / 5.0
    if r < 1:
        h += 1.2 * math.cos(r * math.pi / 2) ** 2
    d = abs(y + 10) / 2.0
    if d < 1 and -12 < x < 12:
        h -= 0.6 * math.cos(d * math.pi / 2) ** 2
    return h


def material(name, image=None):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    bsdf = nt.nodes["Principled BSDF"]
    bsdf.inputs["Base Color"].default_value = (0.7, 0.7, 0.7, 1.0)
    bsdf.inputs["Metallic"].default_value = 0.0
    bsdf.inputs["Roughness"].default_value = 0.6
    m["kingpin"] = {"shading": "pbr"}
    if image is not None:
        tex = nt.nodes.new("ShaderNodeTexImage")
        tex.image = image
        tex.image.colorspace_settings.name = "Non-Color"
        nm = nt.nodes.new("ShaderNodeNormalMap")
        nt.links.new(tex.outputs["Color"], nm.inputs["Color"])
        nt.links.new(nm.outputs["Normal"], bsdf.inputs["Normal"])
        nt.nodes.active = tex
    return m


def select_only(objs, active):
    bpy.ops.object.select_all(action="DESELECT")
    for o in objs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = active


def export(obj, path, tangents):
    select_only([obj], obj)
    bpy.ops.export_scene.gltf(filepath=path, export_format="GLB", use_selection=True, export_tangents=tangents, export_extras=True,
                              export_yup=True, export_apply=True, export_materials="EXPORT", export_animations=False)


bpy.ops.wm.read_factory_settings(use_empty=True)
sc = bpy.context.scene

# the high-poly plane
bpy.ops.mesh.primitive_grid_add(x_subdivisions=GRID, y_subdivisions=GRID, size=SIZE, calc_uvs=True)
hi = bpy.context.active_object
hi.name = "bl_high"
for v in hi.data.vertices:
    v.co.z = height(v.co.x, v.co.y)
hi.data.shade_smooth() if hasattr(hi.data, "shade_smooth") else bpy.ops.object.shade_smooth()
hi.data.materials.append(material("high"))

# the low-poly plane with the image to bake into
img = bpy.data.images.new("bake_nrm", MAP, MAP, alpha=False, float_buffer=False)
img.colorspace_settings.name = "Non-Color"
bpy.ops.mesh.primitive_plane_add(size=SIZE, location=(0, 0, 0))
lo = bpy.context.active_object
lo.name = "bl_low"
lo.data.materials.append(material("low", img))

# the bake: Cycles, selected (high) to active (low), tangent space, OpenGL (+X, +Y, +Z)
sc.render.engine = "CYCLES"
sc.cycles.device = "CPU"
sc.cycles.samples = 16
select_only([hi, lo], lo)
bpy.ops.object.bake(type="NORMAL", use_selected_to_active=True, cage_extrusion=2.0, max_ray_distance=4.0, normal_space="TANGENT",
                    normal_r="POS_X", normal_g="POS_Y", normal_b="POS_Z", margin=8)
png = os.path.join(D, "bl_nrm_baked.png")
img.filepath_raw = png
img.file_format = "PNG"
img.save()
img.pack()

export(hi, os.path.join(D, "bl_high.glb"), False)
export(lo, os.path.join(D, "bl_low_tan.glb"), True)
export(lo, os.path.join(D, "bl_low_notan.glb"), False)
os.remove(png)                               # embedded in the two low-poly files

cases = ["size 128"]
for name in ("bl_high", "bl_low_tan", "bl_low_notan"):
    open(os.path.join(D, name + ".md2"), "wb").write(K.md2_noskin(1))
    open(os.path.join(D, name + ".md2.props"), "w").write("env = none\n")
    cases.append("model models/pbrb/%s.md2" % name)
    for tname, eye in (("top", (0, 0, 1)), ("obl_x", (0.5, 0, 0.866)), ("obl_y", (0, -0.5, 0.866))):
        for k, l in enumerate(((0.6, 0.3, 0.74), (-0.5, 0.6, 0.62), (0.2, -0.8, 0.57))):
            n = math.sqrt(sum(c * c for c in l))
            cases.append("tile %s_l%d %g %g %g dir 1 %.6f %.6f %.6f 0.8 0.8 0.8" % (tname, k, eye[0], eye[1], eye[2], l[0] / n, l[1] / n, l[2] / n))
open(os.path.join(OUT, "cases.txt"), "w").write("\n".join(cases) + "\n")
print("mkblender_pbr: wrote", D)
