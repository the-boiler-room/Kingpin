"""make_shotgun_rig.py: rigs the Kingpin shotgun view model for the skeletal glTF path (headless Blender, original art, no hand-made mesh).

    blender --background --factory-startup --python make_shotgun_rig.py -- SHOTGUN_CONV.glb OUTDIR

SHOTGUN_CONV.glb: tools/models/mdx2gltf.py output for models/weapons/shotgun/shotgun.mdx (46 morph targets).
Writes OUTDIR/models/weapons/shotgun/shotgun.glb, shotgun.frames and OUTDIR/shotgun_rig.blend.

What it does:
 * the bind pose is the idle pose (frame 33); the other frames' shapes are only used to *fit* the bone motion: per game frame the rigid
   transform (Kabsch) of each rigid part from the bind pose to that frame's pose becomes the bone's key, so the clips reproduce the
   original's motion;
 * two bones: "gun" (the receiver, barrel and tube, the whole gun moves with it: draw, recoil, putaway) and "pump" (child of gun; the
   forearm slides: cocking and the reload cycle), weights 1.0 / 1.0 by connected part;
 * one Blender action per game frame range (the ranges the game DLL fixes: Weapon_Generic (ent, 5, 32, 40, 45)): draw 0-5, fire 6-16,
   reload 17-32, idle 33-40, putaway 41-45; keys on every game frame (every 3rd Blender frame at 30 fps), Bezier interpolation; the
   exporter samples them at 30 fps;
 * the sfx emitter empty is removed: the loader attaches the muzzle flash to the vertex nearest to the original's attachment point.
"""
import bpy, sys, math, os, json
import numpy as np
from mathutils import Vector, Matrix, Quaternion

argv = sys.argv[sys.argv.index("--") + 1:]
src, outdir = argv[0], argv[1]
BIND = 33
RANGES = [("draw", 0, 6), ("fire", 6, 11), ("reload", 17, 16), ("idle", 33, 8), ("putaway", 41, 5)]    # name, first game frame, count
FPS = 30
STEP = 3          # Blender frames per game frame (10 Hz game frames at 30 fps)

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=src)
sc = bpy.context.scene
sc.render.fps = FPS
obj = [o for o in sc.objects if o.type == 'MESH'][0]
me = obj.data
kb = me.shape_keys.key_blocks
nv = len(me.vertices)
nf = len(kb) - 1
assert nf == 46, nf

# ---- the shapes of every game frame (absolute positions, Quake axes = Blender axes)
shape = np.zeros((nf, nv, 3))
for f in range(nf):
    shape[f] = np.array([list(kb[f + 1].data[i].co) for i in range(nv)])

# ---- connected parts (by position)
key = {}
rep = []
for v in me.vertices:
    k = (round(v.co.x, 3), round(v.co.y, 3), round(v.co.z, 3))
    key.setdefault(k, len(key))
    rep.append(key[k])
parent = list(range(len(key)))
def find(a):
    while parent[a] != a:
        parent[a] = parent[parent[a]]
        a = parent[a]
    return a
for p in me.polygons:
    vs = [rep[i] for i in p.vertices]
    for a in vs[1:]:
        ra, rb = find(vs[0]), find(a)
        if ra != rb:
            parent[ra] = rb
comp = {}
for p in me.polygons:
    for i in p.vertices:
        comp.setdefault(find(rep[i]), set()).add(i)
islands = [sorted(s) for c, s in sorted(comp.items(), key=lambda kv: -len(kv[1]))]
# the pump: the part that slides back relative to the rest during cocking (frame 12)
def centroid(f, idx):
    return shape[f][idx].mean(0)
base_shift = np.mean([centroid(12, isl) - centroid(BIND, isl) for isl in islands[:1]], axis=0)
slide = [float(np.linalg.norm((centroid(12, isl) - centroid(BIND, isl)) - base_shift)) for isl in islands]
pump_i = int(np.argmax(slide))
print("islands", [len(i) for i in islands], "relative slide at frame 12", [round(s, 2) for s in slide], "-> pump island", pump_i)
pump_verts = set(islands[pump_i])
gun_verts = set(range(nv)) - pump_verts

# ---- the bind pose = frame 33; smooth normals computed from it
for i in range(nv):
    me.vertices[i].co = Vector(shape[BIND][i])
obj.shape_key_clear()
me.update()
fn = np.zeros((len(me.polygons), 3))
facearea = np.zeros(len(me.polygons))
acc = {}
for pi, p in enumerate(me.polygons):
    pts = [np.array(me.vertices[i].co) for i in p.vertices]
    n = np.zeros(3)
    for a in range(1, len(pts) - 1):
        n += np.cross(pts[a] - pts[0], pts[a + 1] - pts[0])
    for i in p.vertices:
        acc[rep[i]] = acc.get(rep[i], np.zeros(3)) + n
vn = []
for i in range(nv):
    n = acc.get(rep[i], np.array([0, 0, 1.0]))
    l = np.linalg.norm(n)
    vn.append(tuple(n / l) if l > 1e-9 else (0, 0, 1))
for p in me.polygons:
    p.use_smooth = True
me.normals_split_custom_set_from_vertices([Vector(n) for n in vn])
# custom properties the glTF exporter would write as extras: keep what the loader understands
for k in list(obj.keys()):
    if k not in ("kingpin", "kingpin_model", "winding_reversed"):
        del obj[k]
for e in [o for o in sc.objects if o.type == 'EMPTY']:
    bpy.data.objects.remove(e)

# ---- armature: bone local axes = world axes (tail along +Y, roll 0)
bpy.ops.object.armature_add(enter_editmode=True, location=(0, 0, 0))
arm = bpy.context.object
arm.name = "ShotgunRig"
ad = arm.data
ad.name = "ShotgunRig"
eb = ad.edit_bones
b_gun = eb[0]
b_gun.name = "gun"
b_gun.head = Vector(shape[BIND][list(gun_verts)].mean(0))
b_gun.tail = b_gun.head + Vector((0, 2, 0))
b_gun.roll = 0
b_pump = eb.new("pump")
b_pump.head = Vector(shape[BIND][list(pump_verts)].mean(0))
b_pump.tail = b_pump.head + Vector((0, 2, 0))
b_pump.roll = 0
b_pump.parent = b_gun
bpy.ops.object.mode_set(mode='OBJECT')

# vertex groups, armature modifier, parent
vg_gun = obj.vertex_groups.new(name="gun")
vg_pump = obj.vertex_groups.new(name="pump")
vg_gun.add(sorted(gun_verts), 1.0, 'REPLACE')
vg_pump.add(sorted(pump_verts), 1.0, 'REPLACE')
obj.parent = arm
mod = obj.modifiers.new("Armature", 'ARMATURE')
mod.object = arm

# ---- rigid fits from the bind pose to every game frame
def kabsch(P, Q):
    Pc, Qc = P.mean(0), Q.mean(0)
    H = (P - Pc).T @ (Q - Qc)
    U, S, Vt = np.linalg.svd(H)
    d = np.sign(np.linalg.det(Vt.T @ U.T))
    R = Vt.T @ np.diag([1, 1, d]) @ U.T
    return R, Qc - R @ Pc
gun_idx, pump_idx = sorted(gun_verts), sorted(pump_verts)
fit = {}
worst = [0.0, 0.0]
for f in range(nf):
    Rg, tg = kabsch(shape[BIND][gun_idx], shape[f][gun_idx])
    Rp, tp = kabsch(shape[BIND][pump_idx], shape[f][pump_idx])
    worst[0] = max(worst[0], float(np.abs(shape[BIND][gun_idx] @ Rg.T + tg - shape[f][gun_idx]).max()))
    worst[1] = max(worst[1], float(np.abs(shape[BIND][pump_idx] @ Rp.T + tp - shape[f][pump_idx]).max()))
    fit[f] = (Rg, tg, Rp, tp)
print("rigid fit, worst vertex error over all frames: gun %.3f, pump %.3f units" % tuple(worst))

def mat4(R, t):
    m = Matrix.Identity(4)
    for i in range(3):
        for j in range(3):
            m[i][j] = R[i][j]
        m[i][3] = t[i]
    return m

# ---- actions
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='POSE')
pb_gun, pb_pump = arm.pose.bones["gun"], arm.pose.bones["pump"]
for pb in (pb_gun, pb_pump):
    pb.rotation_mode = 'QUATERNION'
arm.animation_data_create()
rest_gun = ad.bones["gun"].matrix_local.copy()
rest_pump = ad.bones["pump"].matrix_local.copy()
actions = {}
for name, first, count in RANGES:
    act = bpy.data.actions.new(name)
    arm.animation_data.action = act
    prev = {}
    for k in range(count):
        f = first + k
        Rg, tg, Rp, tp = fit[f]
        frame = STEP * k          # the glTF exporter writes time = frame / fps: every clip starts at frame 0
        # armature-space pose matrices: skin matrix * rest matrix
        pb_gun.matrix = mat4(Rg, tg) @ rest_gun
        bpy.context.view_layer.update()
        pb_pump.matrix = mat4(Rp, tp) @ rest_pump
        bpy.context.view_layer.update()
        for pb in (pb_gun, pb_pump):
            q = pb.rotation_quaternion.copy()
            if pb.name in prev and prev[pb.name].dot(q) < 0:
                q = -q                    # neighbouring keys on the same side: the shortest way round
            pb.rotation_quaternion = q
            prev[pb.name] = q.copy()
            pb.keyframe_insert("location", frame=frame)
            pb.keyframe_insert("rotation_quaternion", frame=frame)
    for fc in act.fcurves if hasattr(act, "fcurves") else []:
        for kp in fc.keyframe_points:
            kp.interpolation = 'BEZIER'
    act.use_fake_user = True
    actions[name] = act
    arm.animation_data.action = None
# the actions are put on NLA tracks only now: tracks evaluated while the keys were being made would overwrite the posed bones
for name, first, count in RANGES:
    tr = arm.animation_data.nla_tracks.new()
    tr.name = name
    tr.strips.new(name, 0, actions[name])
bpy.ops.object.mode_set(mode='OBJECT')
sc.frame_start = 0
sc.frame_end = STEP * 15

# ---- export, the frame mapping, the .blend
os.makedirs(os.path.join(outdir, "models", "weapons", "shotgun"), exist_ok=True)
glb = os.path.join(outdir, "models", "weapons", "shotgun", "shotgun.glb")
bpy.ops.export_scene.gltf(filepath=glb, export_format='GLB', export_animations=True, export_animation_mode='ACTIONS', export_skins=True,
                          export_extras=True, export_yup=True, export_apply=False, export_normals=True, export_texcoords=True,
                          export_force_sampling=True, export_frame_step=1, export_optimize_animation_size=False, export_morph=False)
with open(os.path.join(outdir, "models", "weapons", "shotgun", "shotgun.frames"), "w") as fh:
    fh.write("# the shotgun view model's frame ranges are fixed by the game DLL: Weapon_Generic (ent, 5, 32, 40, 45, ...)\n")
    fh.write("# range FIRST COUNT CLIP START END (seconds); a game frame is 0.1 s of the clip, the clips are keyed at 30 Hz\n")
    for name, first, count in RANGES:
        fh.write("range %d %d %s 0 %.4g\n" % (first, count, name, (count - 1) * 0.1))
bpy.ops.wm.save_as_mainfile(filepath=os.path.join(outdir, "shotgun_rig.blend"))
print("DONE", glb)
