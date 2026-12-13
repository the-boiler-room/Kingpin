"""mkblender_gltfonly.py: Blender-authored glTF-only test models (design doc section 20.5). Made from scratch by script: no game data.

    blender --background --factory-startup --python tools/models/mkblender_gltfonly.py -- OUTDIR

Writes OUTDIR/models/g5/bkeys.glb  a shape-key model: a subdivided, textured slab with two shape keys animated over 1 s at 30 fps (Blender's
                                   exporter writes them as morph targets and a `weights` animation: design 20.2 "animation")
       OUTDIR/models/g5/bskel.glb  a skinned model: a textured column bound to a two-bone armature, one action bending it over 1 s, plus a static
                                   "cap" mesh parented to the upper bone (design 20.3: it follows the bone)
Both are modelled in the game's axes (+X forward, +Y left, +Z up; exported "+Y up", so they import unrotated), have a generated texture and a
baseColorFactor, and are made to stand alone: no .mdx exists for them. Their frame count is the clip at 10 Hz: 11 frames (0 .. 1 s).
Then bake the .mdx for servers and 1999 clients with tools/models/gltf2mdx.py.
"""
import bpy, sys, os, math

argv = sys.argv[sys.argv.index("--") + 1:]
out = os.path.join(argv[0], "models", "g5")
os.makedirs(out, exist_ok=True)


def clear():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.context.scene.render.fps = 30
    bpy.context.scene.frame_start = 0
    bpy.context.scene.frame_end = 30


def material(name, size=32, tint=(1.0, 1.0, 1.0, 1.0)):
    img = bpy.data.images.new(name + "_img", size, size, alpha=False)
    px = []
    for y in range(size):
        for x in range(size):
            c = ((x // 4) + (y // 4)) % 2
            px += [0.25 + 0.6 * c, 0.3 + 0.5 * (x / size), 0.8 - 0.5 * c, 1.0]
    img.pixels = px
    img.pack()
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    bsdf = nt.nodes["Principled BSDF"]
    tex = nt.nodes.new("ShaderNodeTexImage")
    tex.image = img
    mix = nt.nodes.new("ShaderNodeMix")
    mix.data_type = 'RGBA'
    mix.blend_type = 'MULTIPLY'
    mix.inputs[0].default_value = 1.0
    nt.links.new(tex.outputs["Color"], mix.inputs[6])
    mix.inputs[7].default_value = tint
    nt.links.new(mix.outputs[2], bsdf.inputs["Base Color"])
    bsdf.inputs["Metallic"].default_value = 0.0
    bsdf.inputs["Roughness"].default_value = 1.0
    m.use_backface_culling = True
    return m


def export(path, **kw):
    bpy.ops.export_scene.gltf(filepath=path, export_format='GLB', export_yup=True, export_apply=False, export_normals=True, export_texcoords=True,
                              export_animations=True, export_force_sampling=True, export_frame_step=1, export_optimize_animation_size=False,
                              export_extras=True, **kw)


# ---------------------------------------------------------------- shape keys
clear()
bpy.ops.mesh.primitive_grid_add(x_subdivisions=6, y_subdivisions=6, size=24)
slab = bpy.context.active_object
slab.name = "slab"
bpy.ops.object.shade_smooth()
bpy.ops.mesh.uv_texture_add() if not slab.data.uv_layers else None
slab.data.materials.append(material("slab", tint=(0.9, 0.8, 0.7, 1.0)))
slab.shape_key_add(name="Basis")
k1 = slab.shape_key_add(name="lift")
for i, v in enumerate(slab.data.vertices):
    co = v.co
    k1.data[i].co = (co.x, co.y, co.z + 6.0 * max(0.0, co.x / 12.0))
k2 = slab.shape_key_add(name="twist")
for i, v in enumerate(slab.data.vertices):
    co = v.co
    a = 0.4 * (co.y / 12.0)
    k2.data[i].co = (co.x * math.cos(a) - co.z * math.sin(a), co.y, co.x * math.sin(a) + co.z * math.cos(a) + 2.0)
for f, (w1, w2) in ((0, (0.0, 0.0)), (10, (1.0, 0.0)), (20, (0.3, 1.0)), (30, (0.0, 0.5))):
    k1.value, k2.value = w1, w2
    k1.keyframe_insert("value", frame=f)
    k2.keyframe_insert("value", frame=f)
slab.data.shape_keys.animation_data.action.name = "wave"
bpy.ops.object.select_all(action='SELECT')
export(os.path.join(out, "bkeys.glb"), export_morph=True, export_skins=False, export_animation_mode='ACTIONS')

# ---------------------------------------------------------------- skinned column with a static cap
clear()
bpy.ops.mesh.primitive_cylinder_add(vertices=12, radius=3, depth=24, location=(0, 0, 12))
col = bpy.context.active_object
col.name = "column"
bpy.ops.object.mode_set(mode='EDIT')
bpy.ops.mesh.subdivide(number_cuts=5)
bpy.ops.object.mode_set(mode='OBJECT')
bpy.ops.object.shade_smooth()
col.data.materials.append(material("column", tint=(0.7, 0.85, 1.0, 1.0)))
bpy.ops.object.armature_add(location=(0, 0, 0))
arm = bpy.context.active_object
arm.name = "rig"
bpy.ops.object.mode_set(mode='EDIT')
eb = arm.data.edit_bones
b0 = eb[0]
b0.name = "lower"
b0.head, b0.tail = (0, 0, 0), (0, 0, 12)
b1 = eb.new("upper")
b1.head, b1.tail = (0, 0, 12), (0, 0, 24)
b1.parent = b0
bpy.ops.object.mode_set(mode='OBJECT')
g0 = col.vertex_groups.new(name="lower")
g1 = col.vertex_groups.new(name="upper")
for v in col.data.vertices:
    w = min(1.0, max(0.0, (v.co.z + 12.0 - 8.0) / 8.0))        # the object is centred at z = 12: v.co.z + 12 is the height
    if w < 1:
        g0.add([v.index], 1.0 - w, 'REPLACE')
    if w > 0:
        g1.add([v.index], w, 'REPLACE')
mod = col.modifiers.new("rig", 'ARMATURE')
mod.object = arm
col.parent = arm
bpy.ops.mesh.primitive_cube_add(size=5, location=(0, 0, 26))
cap = bpy.context.active_object
cap.name = "cap"
cap.data.materials.append(material("cap", tint=(1.0, 0.6, 0.5, 1.0)))
cap.parent = arm
cap.parent_type = 'BONE'
cap.parent_bone = "upper"
cap.matrix_world.translation = (0, 0, 26)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='POSE')
pb = arm.pose.bones["upper"]
pb.rotation_mode = 'XYZ'
for f, a in ((0, 0.0), (15, 0.7), (30, -0.3)):
    pb.rotation_euler = (a, 0.0, 0.0)
    pb.keyframe_insert("rotation_euler", frame=f)
pl = arm.pose.bones["lower"]
pl.rotation_mode = 'XYZ'
for f, a in ((0, 0.0), (30, 0.25)):
    pl.rotation_euler = (0.0, a, 0.0)
    pl.keyframe_insert("rotation_euler", frame=f)
bpy.ops.object.mode_set(mode='OBJECT')
arm.animation_data.action.name = "bend"
bpy.ops.object.select_all(action='SELECT')
export(os.path.join(out, "bskel.glb"), export_morph=False, export_skins=True, export_animation_mode='ACTIONS')
print("DONE", out)
