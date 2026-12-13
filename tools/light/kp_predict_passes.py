"""Blender side of the brightness predictor: render, for demo frames of a baked overlay .blend, the passes the transfer function needs.

    blender -b FILE.blend --python kp_predict_passes.py -- --staging DIR --out DIR [--frames 2 20 24 31] [--lm hdr|exr] [--size 1920 1080]
                                                             [--vid-gamma 0.6] [--intensity 2] [--samples 8]

Reads only (never saves the .blend). Per frame it writes OUT/passes_fNNNN.npz with float32 arrays (h, w, ...), row 0 = top:
    T      (3) what the engine's GPU texture holds for the pixel's material (display space; wall textures: intensity then vid_gamma; unlit emissive: gamma only)
    Tm     (3) the material's MEAN T (equal to T for a flat colour)
    alb    (3) the material's mean LINEAR albedo (what the Cycles bake bounced with)
    L      (3) --lm hdr: the page value in 1999 byte units as the game file holds it (0..255);  --lm exr: the master's linear bake value (unclipped, before scale)
    z      eye-space depth in game units (for the fog)
    alpha  coverage of the overlay in the pixel (0 where the 1999 map, the sky or nothing is seen: the reference is drawn as a holdout, hidden faces see-through)
    unlit  1 where the pixel is an unlit piece (bulbs)
    water_z  eye depth of a translucent 1999 surface (water, glass) in front of everything else in the pixel, 0 where there is none (it is see-through in the
             other passes: what lies under it is in T / L / z / alpha)
The passes are un-premultiplied. kp_predict.py turns them into the picture."""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, r"D:\src\kingpin-source\tools\blender")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kp_overlay as kp  # noqa: E402
import kp_transfer as tf  # noqa: E402

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []


def opt(name, default, cast=str, n=1):
    if name not in argv:
        return default
    i = argv.index(name)
    if n == 1:
        return cast(argv[i + 1])
    out = []
    for v in argv[i + 1:]:
        if v.startswith("--"):
            break
        out.append(cast(v))
    return out


STAGING = os.path.abspath(opt("--staging", "."))
OUT = os.path.abspath(opt("--out", os.path.join(STAGING, "_predict")))
FRAMES = opt("--frames", [2, 20, 24, 31], int, n=0)
LM = opt("--lm", "hdr")
SIZE = opt("--size", [1920, 1080], int, n=0)
GAMMA = opt("--vid-gamma", 0.6, float)
INTENSITY = opt("--intensity", 2.0, float)
SAMPLES = opt("--samples", 8, int)


def image_mean(img):
    w, h = img.size
    a = np.empty(w * h * img.channels, np.float32)
    img.pixels.foreach_get(a)                       # a byte image gives the stored (encoded) values, a float image scene-linear ones
    a = a.reshape(-1, img.channels)[:, :3].astype(np.float64)
    data = img.colorspace_settings.name == "Non-Color"
    if img.is_float:
        return (a if data else tf.srgb_enc(a)), a
    return a, (a if data else tf.srgb_dec(a))


def material_info(m, unlit, game_texture=False):
    """-> dict(kind flat|image, T (3) mean display value, alb (3) mean linear albedo, image)"""
    pr = kp._principled(m) if m is not None else None
    if pr is None:
        return {"kind": "flat", "T": np.ones(3) * tf.texture_display(0.5, GAMMA, INTENSITY), "alb": np.ones(3) * tf.srgb_dec(0.5), "image": None}
    if unlit:
        # gl_rovl.c: emissive unlit -> colour = sRGB(e / max(em, 1)), uploaded gamma only; unlit without emission: the base colour as a wall texture, no lightmap
        e = np.array(pr.inputs["Emission Color"].default_value[:3]) * pr.inputs["Emission Strength"].default_value
        em = float(e.max())
        if em > 0:
            return {"kind": "flat", "T": tf.texture_display(tf.srgb_enc(e / max(em, 1.0)), GAMMA, INTENSITY, "gamma"), "alb": np.zeros(3), "image": None}
    lk = pr.inputs["Base Color"].links
    if lk and lk[0].from_node.type == "TEX_IMAGE" and lk[0].from_node.image is not None:
        img = lk[0].from_node.image
        enc, lin = image_mean(img)
        T = tf.texture_display(enc, GAMMA, INTENSITY).mean(0)
        # a 1999 game texture (extras.kingpin.texture) was authored for intensity 2 + vid_gamma: its albedo is what the engine shows at full light, not its bytes
        alb = tf.srgb_dec(T) if game_texture else lin.mean(0)
        if "kp_albedo_lin" in m:                       # a texgen game skin (uploadfix): the image is the UPLOAD file, the real albedo mean is upload.json's albedo_mean_lin
            alb = np.array([float(v) for v in m["kp_albedo_lin"]], np.float64)
        return {"kind": "image", "T": T, "alb": alb, "image": img}
    lin = np.array(pr.inputs["Base Color"].default_value[:3], np.float64)
    return {"kind": "flat", "T": tf.texture_display(tf.srgb_enc(lin), GAMMA, INTENSITY), "alb": lin, "image": None}


def emission_mat(name):
    t = bpy.data.materials.new(name)
    t.use_nodes = True
    nt = t.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    em = nt.nodes.new("ShaderNodeEmission")
    nt.links.new(em.outputs[0], out.inputs[0])
    return t, nt, em


def math(nt, op, a, b=None, clamp=False):
    n = nt.nodes.new("ShaderNodeMath")
    n.operation = op
    n.use_clamp = clamp
    for i, v in enumerate((a, b)):
        if v is None:
            continue
        if isinstance(v, (int, float)):
            n.inputs[i].default_value = v
        else:
            nt.links.new(v, n.inputs[i])
    return n.outputs[0]


def build_pass(sc, which, exr_dir, hdr_dir):
    """swap every piece material for an emission material of pass `which` (T, Tm, alb, L, z, unlit). -> restore list"""
    saved, temps = [], []
    for p in kp.pieces(sc):
        unlit = bool(p.get("kp_unlit"))
        lm = kp.plain(p["kp_lm"]) if "kp_lm" in p else None
        for i, m in enumerate(list(p.data.materials)):
            if m is not None and m.name.startswith(kp.HIDDEN_MAT):
                continue
            info = material_info(m, unlit, "kp_texture" in p)
            t, nt, em = emission_mat("kp_pred_tmp")
            col = None
            if which == "T" and info["kind"] == "image":
                img = info["image"]
                uv = nt.nodes.new("ShaderNodeUVMap")
                uv.uv_map = p.data.uv_layers[0].name
                tx = nt.nodes.new("ShaderNodeTexImage")
                tx.image = img.copy()
                tx.image.colorspace_settings.name = "Non-Color"          # the encoded bytes / 255, as the engine reads them
                nt.links.new(uv.outputs[0], tx.inputs[0])
                sep = nt.nodes.new("ShaderNodeSeparateColor")
                nt.links.new(tx.outputs["Color"], sep.inputs[0])
                comb = nt.nodes.new("ShaderNodeCombineColor")
                for k in range(3):
                    v = math(nt, "MULTIPLY", sep.outputs[k], max(INTENSITY, 1.0), clamp=True)
                    if GAMMA != 1:
                        v = math(nt, "MULTIPLY", v, 255.0)
                        v = math(nt, "ADD", v, 0.5)
                        v = math(nt, "DIVIDE", v, 255.5)
                        v = math(nt, "POWER", v, GAMMA)
                    nt.links.new(v, comb.inputs[k])
                nt.links.new(comb.outputs[0], em.inputs["Color"])
            elif which in ("T", "Tm"):
                col = info["T"]
            elif which == "alb":
                col = info["alb"]
            elif which == "unlit":
                col = np.ones(3) * (1.0 if unlit else 0.0)
            elif which == "water":
                col = np.zeros(3)
            elif which == "z":
                cd = nt.nodes.new("ShaderNodeCameraData")
                nt.links.new(cd.outputs["View Z Depth"], em.inputs["Strength"])
                col = np.ones(3)
            elif which == "L":
                if unlit or not (lm and lm.get("path")):
                    col = np.ones(3) * (255.0 if LM == "hdr" else 1.0)      # the white page
                else:
                    base = os.path.basename(lm["path"])
                    path = os.path.join(hdr_dir, base) if LM == "hdr" else os.path.join(exr_dir, base.replace(".hdr", ".exr"))
                    img = bpy.data.images.load(path, check_existing=True)
                    img.colorspace_settings.name = "Non-Color"
                    uv = nt.nodes.new("ShaderNodeUVMap")
                    uv.uv_map = kp.LM_UV
                    tx = nt.nodes.new("ShaderNodeTexImage")
                    tx.image = img
                    tx.interpolation = "Linear"
                    tx.extension = "EXTEND"
                    nt.links.new(uv.outputs[0], tx.inputs[0])
                    nt.links.new(tx.outputs["Color"], em.inputs["Color"])
            if col is not None:
                em.inputs["Color"].default_value = tuple(float(x) for x in col) + (1.0,)
            saved.append((p, i, m))
            temps.append(t)
            p.data.materials[i] = t
    return saved, temps


def is_trans(m):
    return m is not None and "[trans" in m.name


def holdout_reference(sc):
    """the 1999 map as an occluder that leaves the pixel to the background shot: every reference face a holdout, the hidden faces DELETED (a transparent face
    coplanar with the new wall gives a noisy alpha), translucent 1999 surfaces (water, glass: '[trans33]' / '[trans66]' in the material name) see-through here and
    drawn in their own pass. -> the translucent materials"""
    import bmesh
    hold = bpy.data.materials.new("kp_pred_holdout")
    hold.use_nodes = True
    nt = hold.node_tree
    nt.nodes.clear()
    nt.links.new(nt.nodes.new("ShaderNodeHoldout").outputs[0], nt.nodes.new("ShaderNodeOutputMaterial").inputs[0])
    trans = []
    refc = bpy.data.collections.get(kp.COLL_REF)
    if refc is None:
        return trans
    for o in refc.all_objects:
        if o.type != "MESH":
            continue
        hid = [i for i, m in enumerate(o.data.materials) if m is not None and m.name.startswith(kp.HIDDEN_MAT)]
        if hid:
            bm = bmesh.new()
            bm.from_mesh(o.data)
            bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.material_index in hid], context="FACES")
            bm.to_mesh(o.data)
            bm.free()
        for i, m in enumerate(list(o.data.materials)):
            if is_trans(m):
                if m not in trans:
                    trans.append(m)
            elif m is not None and not m.name.startswith(kp.HIDDEN_MAT):
                o.data.materials[i] = hold
    return trans


def set_trans(trans, water_pass):
    for m in trans:
        m.use_nodes = True
        nt = m.node_tree
        nt.nodes.clear()
        out = nt.nodes.new("ShaderNodeOutputMaterial")
        if water_pass:
            em = nt.nodes.new("ShaderNodeEmission")
            cd = nt.nodes.new("ShaderNodeCameraData")
            nt.links.new(cd.outputs["View Z Depth"], em.inputs["Strength"])
            nt.links.new(em.outputs[0], out.inputs[0])
        else:
            nt.links.new(nt.nodes.new("ShaderNodeBsdfTransparent").outputs[0], out.inputs[0])


def read_exr(path):
    im = bpy.data.images.load(path)
    a = np.empty(im.size[0] * im.size[1] * im.channels, np.float32)
    im.pixels.foreach_get(a)
    a = a.reshape(im.size[1], im.size[0], im.channels)[::-1].copy()
    bpy.data.images.remove(im)
    return a


def main():
    sc = bpy.context.scene
    os.makedirs(OUT, exist_ok=True)
    hdr_dir, exr_dir, _rel = kp._lm_dirs(sc, STAGING)
    trans = holdout_reference(sc)
    for o in bpy.data.objects:
        if o.type == "LIGHT":
            o.hide_render = True
    w = bpy.data.worlds.new("kp_pred_black")
    w.use_nodes = True
    w.node_tree.nodes["Background"].inputs["Color"].default_value = (0, 0, 0, 1)
    sc.world = w
    r = sc.render
    r.engine = "CYCLES"
    sc.cycles.samples = SAMPLES
    sc.cycles.use_denoising = False
    sc.cycles.max_bounces = 0
    sc.cycles.transparent_max_bounces = 16
    sc.cycles.device = "CPU"
    r.film_transparent = True
    r.resolution_x, r.resolution_y, r.resolution_percentage = SIZE[0], SIZE[1], 100
    r.image_settings.file_format = "OPEN_EXR"
    r.image_settings.color_mode = "RGBA"
    r.image_settings.color_depth = "32"
    r.use_compositing = False
    r.use_sequencer = False
    tmp = os.path.join(OUT, "_tmp_pass.exr")
    for which in ("T", "Tm", "alb", "L", "z", "unlit", "water"):
        set_trans(trans, which == "water")
        saved, temps = build_pass(sc, which, exr_dir, hdr_dir)
        for f in FRAMES:
            sc.frame_set(f)
            r.filepath = tmp
            bpy.ops.render.render(write_still=True)
            a = read_exr(tmp)
            np.save(os.path.join(OUT, "_p_%s_%04d.npy" % (which, f)), a)
        for p, i, m in saved:
            p.data.materials[i] = m
        for t in temps:
            bpy.data.materials.remove(t)
    for f in FRAMES:
        d = {}
        for which in ("T", "Tm", "alb", "L", "z", "unlit", "water"):
            p = os.path.join(OUT, "_p_%s_%04d.npy" % (which, f))
            a = np.load(p)
            os.remove(p)
            al = a[..., 3:4]
            if which == "water":                        # premultiplied on purpose: the eye depth of the 1999 translucent surface where it is the first thing seen, else 0
                d["water_z"] = a[..., 0].astype(np.float32)
                continue
            rgb = np.where(al > 1e-4, a[..., :3] / np.maximum(al, 1e-4), 0.0)
            d[which] = rgb.astype(np.float32) if which not in ("z", "unlit") else rgb[..., 0].astype(np.float32)
            if which == "T":
                d["alpha"] = al[..., 0].astype(np.float32)
        np.savez_compressed(os.path.join(OUT, "passes_f%04d.npz" % f), lm=LM, vid_gamma=GAMMA, intensity=INTENSITY, **d)
    if os.path.exists(tmp):
        os.remove(tmp)
    print("KP_PREDICT_PASSES_DONE", OUT, FRAMES)


if __name__ == "__main__":
    main()
