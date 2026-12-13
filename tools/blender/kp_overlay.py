"""kp_overlay: Blender 5.3 add-on for the Kingpin map-overlay workflow (phase 0.3 of the environment roadmap; contract: moddocs/docs/environment.md,
a DRAFT; design: docs/model-renderer-design.md section 25).

Install: Edit > Preferences > Add-ons > Install from Disk > this file, or run it from Blender's Text editor. Panel: 3D View sidebar (N) > "Kingpin".
Headless / scripted use (every operator is a plain function too):

    import kp_overlay as kp
    kp.register()
    kp.open_reference(r"...\\pv_h_ref.glb")          # scene fps 10, collections, locked reference, demo camera
    kp.hide_faces(obj, [polygon indices])             # or select faces and use the panel; deleting faces works too
    kp.bake_all(scene)                                # Cycles, one lightmap image per overlay piece -> EXR master + Radiance .hdr
    kp.export_overlay(scene, out_dir)                 # <out_dir>/maps/NAME.overlay.glb (+ NAME.overlay/*.hdr written by the bake)
    kp.make_neutral(...)                              # the phase 1 gate input: reference faces copied UNCHANGED with the 1999 lightmaps

Workflow (what the author does)
  1. "Open reference": imports NAME_ref.glb (written by tools/maps/bsp2gltf.py). Reference objects go in collection "KP Reference" (transform-locked); put the
     new geometry in "KP Overlay" (every mesh in it is one piece = one glTF node) and your own lamps in "KP Lights".
  2. Select faces of reference objects (edit mode) and "Hide selected faces" (they turn red/transparent and no longer block or bounce light in the
     bake), or just delete them. Nothing is typed: export reads each hidden face's id from the `_KP_FACE` attribute.
  3. Each hidden face is given to the overlay piece nearest to its centre that overlaps its plane (a piece vertex within 2.5 units of the plane and the
     boxes overlapping). Override: custom property `kp_piece` = "piece name" on the reference object (all its hidden faces go there), or
     `kp_hide_faces` = [ids] on the piece. Hidden faces no piece covers stop the export (they would be holes).
  4. "Bake lightmaps": per piece a second UV set `KP_Lightmap` (smart unwrap + margin), a Cycles DIFFUSE bake (direct + indirect, colour OFF) into a float image.
     Why this pass: the engine multiplies the lightmap into the base texture, and Cycles' diffuse light pass with colour off is exactly the incoming
     light a white diffuse surface would return, so base colour x lightmap = what Cycles would render. Masters: EXR (32 bit float, linear) in
     <out>/_masters/NAME/; the game file is the Radiance .hdr in <out>/maps/NAME.overlay/ (written here, not by Blender: see below).
  5. "Export overlay": glTF of "KP Overlay" + "KP Lights" only, post-processed to carry the contract's extras.

Conventions (all INFERRED unless stated)
  * Axes: Blender is Z up in game axes (the importer turns glTF +Y back to +Z); the exporter's +Y up gives glTF (x, y, z) = game (x, z, -y). Verified by
    kp_overlay_test.py (a piece at game (32, 32, 0) arrives at glTF (32, 0, -32)); one glTF unit = one game unit.
  * Display unit: 1 Kingpin unit = KP_UNIT_CM cm. UNVERIFIED. The exporter ignores the scene unit scale (tested), so the file never changes, BUT the glTF
    IMPORTER divides by it (tested: at scale 0.02381 an import arrives 42x too big). "Open reference" therefore imports at scale 1.0 and restores the
    display scale after; any other glTF import into this scene must use "Import glTF at game scale" (kp.import_gltf) or File > Import with the unit
    scale set to 1.0 first. The panel warns while the scale is not 1.0.
  * Export guards (refused with a message): collection instances in KP Overlay (the exporter drops them), Array / Mirror modifiers on a piece with a
    baked lightmap (the copies share lightmap texels), light colour above 1 or Temperature on in KP Lights (Temperature exports colours above 1),
    area lights in KP Lights (dropped by the exporter). Warned, not refused: a metallic material on a baked piece (a diffuse bake of a metal is black).
  * Bake denoise: Cycles' own denoise switch has no effect on baked pixels (tested, Blender 5.3) and the compositor Denoise node does not run in a background session,
    so bake_piece / bake_atlas / bake_all take denoise=True: Intel Open Image Denoise (the 'RT' filter, HDR) through Blender's own OpenImageDenoise library with the face
    normals as a guide, island-masked and seam-safe (denoise_page). The EXR master holds the denoised page; info['raw_pixels'] the noisy one.
  * Atlas pages: bake_all(atlas=True) packs the pieces of one material group (or custom property kp_page) into shared pages (bake_atlas); texel density per piece
    from the custom property kp_texel. The page file name is cut to keep the game path within 63 characters (MAX_QPATH).
  * Unlit pieces (custom property kp_unlit = True, e.g. a bulb): no page; they are drawn emissive while the others bake (they ARE the light); the export writes
    extras.kingpin.unlit = true on its materials (a material key; the node has none), and the material's emission (emissiveFactor, KHR_materials_emissive_strength). The export always
    removes extensionsRequired. export_overlay(flat_factors=True) writes flat colour images as baseColorFactor.
  * .hdr values are in 1999 lightmap BYTE units: 255.0 = what the byte 255 gave (neutral overlay: the raw 1999 samples, exact). WITHOUT a `look`, a baked light value L
    (linear, 1.0 = white lit at full strength) is written as L x LM_BYTE_UNITS (the neutral / legacy path; the engine shows it through a 2.2 power, see the lighting skill).
    WITH `look` (bake_all(look=...), bake_piece / bake_atlas, encode_masters) the page is written through the DISPLAY ENCODE the engine needs (the engine multiplies
    texture and page in display space, with no curve of its own): page = 255 x sRGB(tone(C(2^ev x albedo x L x light_tint) + 2^ev x albedo x floor x floor_tint)) / T,
    clipped to 255 with the hue kept; albedo and T are per page (mean linear albedo / engine texture value of the materials on it). See look_params() for the keys; the
    formula and its verification are in tools/light (kp_transfer.encode_page, README). The masters (linear) are written either way.
  * Blender 5.3 CAN save Radiance .hdr (Image.file_format = 'HDR', new-style RLE), but it converts through the image's colour space (a sRGB image comes out
    changed) and the file is RLE-compressed; the files here are written by `write_hdr` (flat scanlines, exact for the 1999 integers).
  * Neutral overlay lightmaps: one .hdr per (style slot, 1999 page), `lightmap` = slot 0, extension `lightmap_styles` = [{style, path}] for all slots.
Fail early: every operator raises KPError with a clear message instead of guessing.
"""
import base64
import json
import math
import os
import re
import struct
import sys
import zlib

import bpy
import mathutils
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    import kp_overlay_rules as R
except ImportError:          # the add-on installed from this single file: the few numbers it needs
    import hashlib as _hl

    class R:             # noqa: N801
        MAX_QPATH, LM_MAX_VALUE = 63, 255.0

        @staticmethod
        def short_name(base, limit, salt=None):
            if len(base) <= limit:
                return base
            return base[:max(1, limit - 7)].rstrip("_") + "_" + _hl.sha1((base + (salt or "")).encode()).hexdigest()[:6]

bl_info = {"name": "Kingpin map overlay", "author": "kingpin-source", "version": (0, 1, 0), "blender": (5, 3, 0),
           "location": "3D View > Sidebar > Kingpin", "description": "Open a map reference, build and bake an overlay, export it",
           "category": "Import-Export"}

TOOL_VERSION = "kp_overlay 0.1"
KP_UNIT_CM = 2.381            # UNVERIFIED: centimetres per Kingpin unit. Display only (scene unit scale); never touches exported numbers.
LM_BYTE_UNITS = 255.0         # INFERRED: .hdr value = linear light x this (255 = the 1999 byte 255 = full bright)
FPS = 10                      # the demo camera is keyed at 10 Hz: one demo frame = one Blender frame
COLL_REF, COLL_OVL, COLL_LIGHTS = "KP Reference", "KP Overlay", "KP Lights"
HIDDEN_MAT = "KP_Hidden"
LM_UV = "KP_Lightmap"
PLANE_TOL = 2.5               # a piece "overlaps the plane" of a hidden face when a vertex is this close (units) and the boxes touch
FACE_TABLE_TEXT = "KP_FACE_TABLE"
EXCLUDED_FLAGS = {"sky", "warp", "trans33", "trans66", "nodraw", "flowing", "alpha"}   # neutral overlay: passes the overlay cannot take over


class KPError(Exception):
    """a problem the author can fix; the message says how"""


# ======================================================================================================================= small pure helpers
def plain(v):
    """an ID property (group / array) as plain python"""
    if hasattr(v, "to_dict"):
        return {k: plain(x) for k, x in v.to_dict().items()}
    if hasattr(v, "to_list"):
        return [plain(x) for x in v.to_list()]
    if isinstance(v, dict):
        return {k: plain(x) for k, x in v.items()}
    if isinstance(v, (list, tuple)):
        return [plain(x) for x in v]
    return v


def sanitize(name):
    return re.sub(r"[^a-z0-9_]+", "_", name.lower()).strip("_") or "piece"


def read_glb_json(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"glTF":
        raise KPError("not a .glb file: %s" % path)
    n, kind = struct.unpack_from("<II", d, 12)
    if kind != 0x4E4F534A:
        raise KPError("first chunk of %s is not JSON" % path)
    return json.loads(d[20:20 + n])


def rewrite_glb(path, fn):
    """read a .glb, let fn(json) change its JSON chunk in place, write it back (BIN chunk untouched)"""
    with open(path, "rb") as f:
        d = f.read()
    n, kind = struct.unpack_from("<II", d, 12)
    j = json.loads(d[20:20 + n])
    rest = d[20 + n:]
    fn(j)
    js = json.dumps(j, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    out = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + len(rest)) + struct.pack("<II", len(js), 0x4E4F534A) + js + rest
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(out)
    os.replace(tmp, path)


def rgbe_encode(rgb):
    """float array (h, w, 3) -> uint8 (h, w, 4). Radiance float2rgbe with exact power-of-two scaling: every integer 0..255 triple is exact"""
    rgb = np.maximum(np.asarray(rgb, np.float64), 0.0)
    m = rgb.max(axis=2)
    ok = m > 1e-32
    _, e = np.frexp(np.where(ok, m, 1.0))
    scale = np.ldexp(1.0, 8 - e)
    mant = np.floor(rgb * scale[..., None])
    mant = np.clip(mant, 0, 255)
    out = np.zeros(rgb.shape[:2] + (4,), np.uint8)
    out[..., :3] = np.where(ok[..., None], mant, 0).astype(np.uint8)
    out[..., 3] = np.where(ok, e + 128, 0).astype(np.uint8)
    return out


def write_hdr(path, rgb):
    """write a Radiance .hdr (flat RGBE scanlines, top row first, '-Y h +X w'); rgb is (h, w, 3), row 0 = TOP of the image"""
    rgb = np.asarray(rgb)
    h, w = rgb.shape[:2]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n" % (h, w))
        f.write(rgbe_encode(rgb).tobytes())


def read_png_rgb(path):
    """decode an 8-bit PNG (gray / RGB / palette-free RGBA) to uint8 (h, w, 3); no colour management, no flips"""
    with open(path, "rb") as f:
        d = f.read()
    if d[:8] != b"\x89PNG\r\n\x1a\n":
        raise KPError("not a PNG: %s" % path)
    pos, idat, hdr = 8, b"", None
    while pos < len(d):
        ln, typ = struct.unpack_from(">I4s", d, pos)
        body = d[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            hdr = struct.unpack(">IIBBBBB", body)
        elif typ == b"IDAT":
            idat += body
        pos += 12 + ln
    w, h, depth, ctype, _, _, interlace = hdr
    if depth != 8 or ctype not in (0, 2, 4, 6) or interlace:
        raise KPError("unsupported PNG (need 8 bit, non-interlaced gray/RGB/RGBA): %s" % path)
    ch = {0: 1, 2: 3, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(idat)
    stride = w * ch
    img = np.zeros((h, stride), np.uint8)
    prev = np.zeros(stride, np.int32)
    p = 0
    for y in range(h):
        ft = raw[p]
        row = np.frombuffer(raw, np.uint8, stride, p + 1).astype(np.int32)
        p += 1 + stride
        if ft == 1:
            for i in range(ch, stride):
                row[i] = (row[i] + row[i - ch]) & 255
        elif ft == 2:
            row = (row + prev) & 255
        elif ft == 3:
            for i in range(stride):
                a = row[i - ch] if i >= ch else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(stride):
                a = row[i - ch] if i >= ch else 0
                b = prev[i]
                c = prev[i - ch] if i >= ch else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 255
        elif ft != 0:
            raise KPError("bad PNG filter %d" % ft)
        img[y] = row
        prev = row
    img = img.reshape(h, w, ch)
    if ch in (1, 2):
        img = np.repeat(img[..., :1], 3, axis=2)
    return img[..., :3]


# ======================================================================================================================= scene helpers
def scene_of(scene=None):
    return scene or bpy.context.scene


def get_coll(scene, name):
    c = bpy.data.collections.get(name)
    if c is None:
        c = bpy.data.collections.new(name)
    if name not in scene.collection.children:
        scene.collection.children.link(c)
    return c


def move_to(obj, coll):
    for c in list(obj.users_collection):
        if c is not coll:
            c.objects.unlink(obj)
    if obj.name not in coll.objects:
        coll.objects.link(obj)


def is_world_ref(obj):
    if obj.type != "MESH" or "kingpin" not in obj:
        return False
    k = obj["kingpin"]
    return "model" in k and int(k["model"]) == 0 and "_KP_FACE" in obj.data.attributes


def ref_world_objects(scene):
    c = bpy.data.collections.get(COLL_REF)
    return [o for o in (c.all_objects if c else []) if is_world_ref(o)]


def pieces(scene):
    """mesh objects of KP Overlay, in name order"""
    c = bpy.data.collections.get(COLL_OVL)
    return sorted((o for o in (c.all_objects if c else []) if o.type == "MESH"), key=lambda o: o.name)


def light_objects(scene):
    c = bpy.data.collections.get(COLL_LIGHTS)
    return sorted((o for o in (c.all_objects if c else []) if o.type == "LIGHT"), key=lambda o: o.name)


def need_reference(scene):
    if not scene.get("kp_map") or not scene.get("kp_map_sha256"):
        raise KPError("no reference is open in this scene: run 'Open reference' first")


def poly_face_ids(me):
    """the BSP face id of every polygon of a reference-style mesh (from the _KP_FACE point attribute), int64"""
    a = me.attributes.get("_KP_FACE")
    if a is None:
        raise KPError("mesh '%s' has no _KP_FACE attribute" % me.name)
    nv = len(me.vertices)
    vals = np.empty(nv, np.float32)
    a.data.foreach_get("value", vals)
    npoly = len(me.polygons)
    starts = np.empty(npoly, np.int32)
    me.polygons.foreach_get("loop_start", starts)
    lv = np.empty(len(me.loops), np.int32)
    me.loops.foreach_get("vertex_index", lv)
    return np.rint(vals[lv[starts]]).astype(np.int64)


# ======================================================================================================================= 1. open reference
def _fcurves(action):
    if hasattr(action, "fcurves"):
        return list(action.fcurves)
    out = []
    for layer in action.layers:
        for strip in layer.strips:
            for cb in strip.channelbags:
                out.extend(cb.fcurves)
    return out


def _shift_action(action, dx):
    for fc in _fcurves(action):
        for k in fc.keyframe_points:
            k.co.x += dx
            k.handle_left.x += dx
            k.handle_right.x += dx
        fc.update()


def apply_display_units(scene):
    u = scene.unit_settings
    u.system = "METRIC"
    u.scale_length = KP_UNIT_CM / 100.0       # display only
    u.length_unit = "CENTIMETERS"
    for win in bpy.context.window_manager.windows if bpy.context.window_manager else []:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                area.spaces.active.clip_end = max(area.spaces.active.clip_end, 30000.0)


def unit_scale_warning(scene):
    """None when the scene unit scale is 1.0; else a sentence for the panel / reports (a glTF import divides by the unit scale)"""
    sc = scene.unit_settings.scale_length
    if abs(sc - 1.0) < 1e-6:
        return None
    return ("Unit scale is %.5f: a glTF imported with File > Import arrives %.0fx too big. Use 'Import glTF at game scale'." % (sc, 1.0 / sc))


def import_gltf_game_scale(glb_path, scene=None):
    """import a .glb with the unit scale at 1.0 (the importer divides by it), restore the scale after. -> the new objects (not moved to a collection)"""
    scene = scene_of(scene)
    if scene is not bpy.context.scene:
        raise KPError("the glTF importer works on the active scene: make '%s' active first" % scene.name)
    u = scene.unit_settings
    old = u.scale_length
    u.scale_length = 1.0
    before = set(bpy.data.objects.keys())
    try:
        bpy.ops.import_scene.gltf(filepath=glb_path)
    finally:
        u.scale_length = old
    return [bpy.data.objects[n] for n in bpy.data.objects.keys() if n not in before]


# ======================================================================================================================= guards
SHARED_TEXEL_MODIFIERS = ("ARRAY", "MIRROR")


def instance_empties(scene):
    """empties in KP Overlay that instance a collection (the glTF exporter would not write their content as pieces)"""
    c = bpy.data.collections.get(COLL_OVL)
    return [o for o in (c.all_objects if c else []) if o.type == "EMPTY" and o.instance_type == "COLLECTION" and o.instance_collection is not None]


def shared_texel_modifiers(obj):
    """Array / Mirror modifiers that are active in the export: their copies get the same lightmap UVs (= share texels)"""
    return [m.name for m in obj.modifiers if m.type in SHARED_TEXEL_MODIFIERS and m.show_render]


def is_baked_piece(p):
    lm = plain(p["kp_lm"]) if "kp_lm" in p else None
    return bool(lm and lm.get("path") and not lm.get("fixed"))


def metallic_materials(obj):
    """names of the piece's materials with metallic above 0 (or driven by a link): a diffuse bake of a metal is black"""
    out = []
    for m in obj.data.materials:
        if m is None:
            continue
        bad = False
        if m.use_nodes and m.node_tree:
            for n in m.node_tree.nodes:
                if n.type == "BSDF_PRINCIPLED":
                    i = n.inputs["Metallic"]
                    bad = bad or i.is_linked or i.default_value > 0.0
        elif m.metallic > 0.0:
            bad = True
        if bad:
            out.append(m.name)
    return out


def light_problems(scene):
    """problems with the lamps in KP Lights that the exporter would turn into a wrong or missing light"""
    out = []
    for o in light_objects(scene):
        d = o.data
        if d.type == "AREA":
            out.append("light '%s' is an area light: the exporter drops area lights (use a point or spot light, or move it out of %s)" % (o.name, COLL_LIGHTS))
        elif getattr(d, "use_temperature", False):
            out.append("light '%s' has Temperature on: the exporter writes a colour above 1 (turn Temperature off and pick a plain colour)" % o.name)
        elif max(d.color) > 1.0:
            out.append("light '%s' has a colour component above 1 (%.2f, %.2f, %.2f): glTF light colours are 0..1; lower it and raise the power instead"
                       % ((o.name,) + tuple(d.color)))
    return out


def export_guards(scene, ps):
    """refuse what the exporter would silently drop or what breaks the lightmaps (see the module docstring)"""
    bad = ["'%s' (in %s) instances the collection '%s': collection instances are not exported; use Alt+D linked duplicates or make the instance real "
           "(Object > Apply > Make Instances Real)" % (o.name, COLL_OVL, o.instance_collection.name) for o in instance_empties(scene)]
    for p in ps:
        if is_baked_piece(p):
            bad += bake_guard(p)
    bad += light_problems(scene)
    if bad:
        raise KPError("cannot export: " + "; ".join(bad))


def bake_guard(p):
    """problems that stop a piece from being baked: -> list of messages"""
    mods = shared_texel_modifiers(p)
    if mods:
        return ["piece '%s' has %s modifier(s) %s: the copies share lightmap texels. Apply them (Object > Apply > Visual Geometry to Mesh) before baking"
                % (p.name, "/".join(sorted({m.type for m in p.modifiers if m.name in mods})).title(), mods)]
    return []


def build_face_table(scene):
    """per world BSP face: id, centre, normal, plane d, area, box min / max (game units). Stored zlib+base64 in a Text so faces you delete can still be
    found at export. Columns: id cx cy cz nx ny nz d area minx miny minz maxx maxy maxz npolys (a face is several triangles)"""
    rows = []
    for obj in ref_world_objects(scene):
        me = obj.data
        npoly = len(me.polygons)
        if not npoly:
            continue
        fid = poly_face_ids(me)
        mw = np.array(obj.matrix_world, np.float64)
        nv = len(me.vertices)
        co = np.empty(nv * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3).astype(np.float64) @ mw[:3, :3].T + mw[:3, 3]
        starts = np.empty(npoly, np.int32)
        me.polygons.foreach_get("loop_start", starts)
        lv = np.empty(len(me.loops), np.int32)
        me.loops.foreach_get("vertex_index", lv)
        lc = co[lv]
        mn = np.minimum.reduceat(lc, starts, axis=0)
        mx = np.maximum.reduceat(lc, starts, axis=0)
        cnt = np.empty(npoly, np.int32)
        me.polygons.foreach_get("loop_total", cnt)
        cen = np.add.reduceat(lc, starts, axis=0) / cnt[:, None]
        nrm = np.empty(npoly * 3, np.float32)
        me.polygons.foreach_get("normal", nrm)
        nrm = nrm.reshape(-1, 3).astype(np.float64) @ mw[:3, :3].T
        nrm /= np.maximum(np.linalg.norm(nrm, axis=1), 1e-12)[:, None]
        area = np.empty(npoly, np.float32)
        me.polygons.foreach_get("area", area)
        d = (nrm * cen).sum(axis=1)
        rows.append(np.column_stack([fid, cen, nrm, d, area, mn, mx]))
    if not rows:
        raise KPError("the reference has no world faces (objects with extras.kingpin.model = 0 and a _KP_FACE attribute)")
    r = np.concatenate(rows)                       # one row per polygon (triangle): fid c n d area min max
    r = r[np.argsort(r[:, 0], kind="stable")]
    fid, first, cnt = np.unique(r[:, 0], return_index=True, return_counts=True)
    area = np.add.reduceat(r[:, 8], first)
    w = r[:, 8:9]
    cen = np.add.reduceat(r[:, 1:4] * w, first, axis=0) / np.maximum(area, 1e-12)[:, None]
    nrm = np.add.reduceat(r[:, 4:7] * w, first, axis=0)
    nrm /= np.maximum(np.linalg.norm(nrm, axis=1), 1e-12)[:, None]
    mn = np.minimum.reduceat(r[:, 9:12], first, axis=0)
    mx = np.maximum.reduceat(r[:, 12:15], first, axis=0)
    t = np.column_stack([fid, cen, nrm, (nrm * cen).sum(axis=1), area, mn, mx, cnt]).astype(np.float32)
    txt = bpy.data.texts.get(FACE_TABLE_TEXT) or bpy.data.texts.new(FACE_TABLE_TEXT)
    txt.clear()
    txt.write(base64.b64encode(zlib.compress(t.tobytes(), 6)).decode())
    return t


_table_cache = {}


def face_table(scene):
    txt = bpy.data.texts.get(FACE_TABLE_TEXT)
    if txt is None:
        raise KPError("no face table: run 'Open reference' (the reference was not opened by this add-on)")
    s = txt.as_string()
    key = (len(s), s[:64], s[-64:])
    t = _table_cache.get("t")
    if t is None or t[0] != key:
        arr = np.frombuffer(zlib.decompress(base64.b64decode(s)), np.float32).reshape(-1, 16)
        _table_cache["t"] = (key, arr)
    return _table_cache["t"][1]


def open_reference(glb_path, scene=None, game_dir=None):
    """import NAME_ref.glb into `scene`: fps 10, units for display, the three collections, locked reference, demo camera active"""
    scene = scene_of(scene)
    glb_path = os.path.abspath(glb_path)
    if not os.path.isfile(glb_path):
        raise KPError("reference file not found: %s" % glb_path)
    j = read_glb_json(glb_path)
    ak = ((j.get("asset") or {}).get("extras") or {}).get("kingpin") or {}
    h, mname = ak.get("map_sha256"), ak.get("map")
    if not (isinstance(h, str) and re.fullmatch(r"[0-9a-f]{64}", h)) or not mname:
        raise KPError("%s has no asset.extras.kingpin.map / map_sha256: it was not written by bsp2gltf" % glb_path)
    if scene.get("kp_map") and (scene["kp_map"] != mname or scene["kp_map_sha256"] != h):
        raise KPError("this scene already holds the reference of %s: use a new scene or file" % scene["kp_map"])
    if scene.get("kp_map"):
        raise KPError("the reference of %s is already open in this scene" % mname)
    if game_dir:
        _verify_bsp_hash(game_dir, mname, h)
    scene.render.fps = FPS            # BEFORE the import: the importer converts glTF seconds to frames with the scene fps
    scene.render.fps_base = 1.0
    cref, covl, clit = (get_coll(scene, n) for n in (COLL_REF, COLL_OVL, COLL_LIGHTS))
    new = import_gltf_game_scale(glb_path, scene)      # whatever the scene's unit scale is now; the display unit is set again below
    if not new:
        raise KPError("the importer created no objects from %s" % glb_path)
    for o in new:
        move_to(o, cref)
        o.lock_location = o.lock_rotation = o.lock_scale = (True, True, True)
        o.lock_rotation_w = True
    scene["kp_map"] = mname
    scene["kp_map_sha256"] = h
    scene["kp_ref_path"] = glb_path
    scene["kp_tool"] = TOOL_VERSION
    layout = ak.get("lightmap_layout")
    if layout:
        scene["kp_layout_path"] = os.path.join(os.path.dirname(glb_path), *layout.split("/"))
    cam = next((o for o in new if o.type == "CAMERA" and o.animation_data and o.animation_data.action), None)
    nkeys = 0
    if cam is not None:
        _shift_action(cam.animation_data.action, 1.0)     # demo frame N (1-based, time (N-1)/10) = Blender frame N
        last = max(k.co.x for fc in _fcurves(cam.animation_data.action) for k in fc.keyframe_points)
        scene.frame_start, scene.frame_end = 1, int(round(last))
        scene.camera = cam
        nkeys = int(round(last))
        scene["kp_frames"] = "Blender frame N = demo_frame N (the first svc_frame is 1, at time 0); 10 Hz"
    cam_extra = [o for o in new if o.type == "CAMERA" and o is not cam]
    for o in cam_extra:      # the importer's default 'Camera' (not the demo camera) only confuses
        o.hide_viewport = True
    apply_display_units(scene)
    table = build_face_table(scene)
    return {"map": mname, "map_sha256": h, "objects": len(new), "world_faces": len(table), "demo_frames": nkeys,
            "camera": cam.name if cam else None}


def _verify_bsp_hash(game_dir, mname, h):
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "maps"))
    import bsp2gltf
    import hashlib
    got = hashlib.sha256(bsp2gltf.Install(game_dir).read("maps/%s.bsp" % mname)).hexdigest()
    if got != h:
        raise KPError("the reference was exported from a different %s.bsp (hash %s, the install has %s)" % (mname, h[:12], got[:12]))


# ======================================================================================================================= 2. hide faces
def hidden_material():
    m = bpy.data.materials.get(HIDDEN_MAT)
    if m is None:
        m = bpy.data.materials.new(HIDDEN_MAT)
        m.use_nodes = True
        nt = m.node_tree
        nt.nodes.clear()
        out = nt.nodes.new("ShaderNodeOutputMaterial")
        tr = nt.nodes.new("ShaderNodeBsdfTransparent")     # replaced faces neither block nor bounce light in a bake
        nt.links.new(tr.outputs[0], out.inputs[0])
        m.diffuse_color = (1.0, 0.1, 0.1, 0.6)             # solid view (material colour)
    return m


def _check_hideable(obj):
    if not is_world_ref(obj):
        raise KPError("'%s' is not a world reference object (extras.kingpin.model = 0): only world faces can be hidden" % obj.name)


def hide_faces(obj, poly_indices, hidden=True):
    """mark (or unmark) polygons of a reference object as replaced. Object mode only (the operator handles edit mode). -> number changed"""
    _check_hideable(obj)
    me = obj.data
    if me.is_editmode:
        raise KPError("leave edit mode before calling hide_faces")
    attr = me.attributes.get("kp_hidden") or me.attributes.new("kp_hidden", "BOOLEAN", "FACE")
    prev = me.attributes.get("kp_mat0") or me.attributes.new("kp_mat0", "INT", "FACE")
    mat = hidden_material()
    slot = next((i for i, m in enumerate(me.materials) if m is mat), None)
    if slot is None:
        me.materials.append(mat)
        slot = len(me.materials) - 1
    n = 0
    for i in poly_indices:
        p = me.polygons[int(i)]
        if hidden and not attr.data[i].value:
            prev.data[i].value = p.material_index
            p.material_index = slot
            attr.data[i].value = True
            n += 1
        elif not hidden and attr.data[i].value:
            p.material_index = prev.data[i].value
            attr.data[i].value = False
            n += 1
    me.update()
    return n


def marked_hidden(obj):
    a = obj.data.attributes.get("kp_hidden")
    if a is None:
        return np.zeros(len(obj.data.polygons), bool)
    v = np.empty(len(obj.data.polygons), bool)
    a.data.foreach_get("value", v)
    return v


def hidden_face_state(scene):
    """-> (hidden ids set, {id: reference object name} for marked faces, deleted ids set). Hidden = faces with a marked triangle + faces that lost
    a triangle or all of them (a BSP face is several triangles; INFERRED: a partly marked or partly deleted face counts as hidden entirely)"""
    t = face_table(scene)
    expect = dict(zip(t[:, 0].astype(np.int64).tolist(), t[:, 15].astype(np.int64).tolist()))
    count, marked = {}, {}
    for obj in ref_world_objects(scene):
        ids = poly_face_ids(obj.data)
        m = marked_hidden(obj)
        for i in ids.tolist():
            count[i] = count.get(i, 0) + 1
        for i in ids[m].tolist():
            marked[i] = obj.name
    deleted = {i for i, n in expect.items() if count.get(i, 0) < n}
    return set(marked) | deleted, marked, deleted


# ======================================================================================================================= pieces: geometry and hide-list assignment
def eval_geometry(obj, depsgraph=None):
    """world-space vertices (n, 3) and triangle count of the evaluated mesh (modifiers applied, like the export)"""
    dg = depsgraph or bpy.context.evaluated_depsgraph_get()
    ev = obj.evaluated_get(dg)
    me = ev.to_mesh()
    try:
        co = np.empty(len(me.vertices) * 3, np.float32)
        me.vertices.foreach_get("co", co)
        mw = np.array(obj.matrix_world, np.float64)
        co = co.reshape(-1, 3).astype(np.float64) @ mw[:3, :3].T + mw[:3, 3]
        sc = abs(np.linalg.det(mw[:3, :3])) ** (1.0 / 3.0)
        area = sum(p.area for p in me.polygons) * sc * sc
        return co, area
    finally:
        ev.to_mesh_clear()


def assign_hidden(scene, hidden, marked):
    """give every hidden face to a piece. -> ({piece name: sorted ids}, [unassigned ids])"""
    t = face_table(scene)
    row = {int(i): k for k, i in enumerate(t[:, 0].astype(np.int64))}
    ps = pieces(scene)
    names = {p.name for p in ps}
    out = {p.name: set() for p in ps}
    claimed = set()
    for p in ps:                                               # explicit lists on the piece
        if "kp_hide_faces" in p:
            ids = {int(x) for x in p["kp_hide_faces"]}
            out[p.name] |= ids
            claimed |= ids
    for obj in ref_world_objects(scene):                       # override on the reference object
        tgt = obj.get("kp_piece")
        if tgt:
            if tgt not in names:
                raise KPError("reference object '%s' has kp_piece = '%s', which is not a piece in %s" % (obj.name, tgt, COLL_OVL))
            for i, n in marked.items():
                if n == obj.name and i not in claimed:
                    out[tgt].add(i)
                    claimed.add(i)
    rest = sorted(i for i in hidden if i not in claimed)
    auto = [p for p in ps if "kp_hide_faces" not in p]
    if rest and auto:
        dg = bpy.context.evaluated_depsgraph_get()
        R = np.array([row[i] for i in rest])
        N, D, C = t[R, 4:7].astype(np.float64), t[R, 7].astype(np.float64), t[R, 1:4].astype(np.float64)
        FMN, FMX = t[R, 9:12].astype(np.float64), t[R, 12:15].astype(np.float64)
        score = np.full((len(auto), len(rest)), np.inf)
        for k, p in enumerate(auto):
            V, _ = eval_geometry(p, dg)
            if not len(V):
                continue
            pmn, pmx = V.min(axis=0), V.max(axis=0)
            touch = np.all((pmn - PLANE_TOL <= FMX) & (pmx + PLANE_TOL >= FMN), axis=1)
            near = np.zeros(len(rest), bool)
            for a in range(0, len(rest), 256):
                dist = np.abs(V @ N[a:a + 256].T - D[a:a + 256])
                near[a:a + 256] = dist.min(axis=0) <= PLANE_TOL
            cand = touch & near
            gap = np.maximum(np.maximum(pmn - C, 0), C - pmx)
            score[k] = np.where(cand, np.linalg.norm(gap, axis=1) + 1e-6 * np.linalg.norm(C - (pmn + pmx) / 2, axis=1), np.inf)
        best = np.argmin(score, axis=0)
        ok = np.isfinite(score[best, np.arange(len(rest))])
        unassigned = []
        for c, fid in enumerate(rest):
            if ok[c]:
                out[auto[best[c]].name].add(fid)
            else:
                unassigned.append(fid)
    else:
        unassigned = list(rest)
    return {k: sorted(v) for k, v in out.items()}, unassigned


# ======================================================================================================================= 3. bake
def _check_look(look, scale):
    if look is not None:
        look_params(look)
        if scale != 1.0:
            raise KPError("bake: `scale` belongs to the legacy linear path; with a `look` the exposure is look['ev'] (got scale %s)" % scale)


def _lm_dirs(scene, out_dir):
    name = scene["kp_map"]
    return (os.path.join(out_dir, "maps", name + ".overlay"), os.path.join(out_dir, "_masters", name), "maps/%s.overlay" % name)


def _forbid_install(out_dir, allow=False):
    for marker in ("kingpin.exe", "gamex86.dll", os.path.join("main", "pak0.pak")):
        if os.path.exists(os.path.join(out_dir, marker)) and not allow:
            raise KPError("%s looks like a game install (%s exists): export to a staging folder and copy from there" % (out_dir, marker))


def default_out_dir(scene):
    ref = scene.get("kp_ref_path")
    if not ref:
        raise KPError("set an output folder (no reference path known)")
    return os.path.join(os.path.dirname(os.path.dirname(ref)), "staging")


def lightmap_size(area, texel, max_size):
    """image side (power of two) for a piece of `area` square units at `texel` units per lightmap texel; 0.55 = assumed UV packing fill"""
    side = math.sqrt(max(area, 1e-6) / 0.55) / max(texel, 1e-3)
    s = 8
    while s < side and s < max_size:
        s *= 2
    return s


def ensure_lightmap_uv(obj, margin, rebuild=False):
    """exactly two UV sets in the end: [texture UV, KP_Lightmap]. Smart unwrap of the second set when it is new (or rebuild)"""
    me = obj.data
    if me.users > 1:
        obj.data = me = me.copy()
    if len(me.uv_layers) == 0:
        raise KPError("piece '%s' has no texture UV set: unwrap it first (UV 0 is the texture UV)" % obj.name)
    layers = [u.name for u in me.uv_layers]
    new = False
    if LM_UV in layers:
        if layers.index(LM_UV) != 1:
            raise KPError("piece '%s': the UV set %s must be the second one (order: %s)" % (obj.name, LM_UV, layers))
    elif len(layers) == 1:
        me.uv_layers.new(name=LM_UV)
        new = True
    else:
        raise KPError("piece '%s' has UV sets %s: keep exactly two (texture UV, lightmap UV) or name the lightmap one %s" % (obj.name, layers, LM_UV))
    if len(me.uv_layers) != 2:
        raise KPError("piece '%s' has more than two UV sets: %s" % (obj.name, [u.name for u in me.uv_layers]))
    if new or rebuild:
        vl = bpy.context.view_layer
        vl.objects.active = obj
        for o in vl.objects:
            o.select_set(o is obj)
        bpy.ops.object.mode_set(mode="EDIT")
        try:
            me.uv_layers.active_index = 1
            bpy.ops.mesh.select_all(action="SELECT")
            bpy.ops.uv.smart_project(angle_limit=math.radians(66.0), island_margin=margin, correct_aspect=True, scale_to_bounds=False)
        finally:
            bpy.ops.object.mode_set(mode="OBJECT")
    me.uv_layers.active_index = 0
    me.uv_layers[0].active_render = True
    return new or rebuild


def save_exr(img, path, scene):
    """32-bit float OpenEXR, linear (the master)"""
    s = scene.render.image_settings
    old = (s.file_format, s.color_depth, s.color_mode)
    try:
        s.file_format, s.color_depth, s.color_mode = "OPEN_EXR", "32", "RGB"
        os.makedirs(os.path.dirname(path), exist_ok=True)
        img.save_render(path, scene=scene)
    finally:
        s.file_format, s.color_depth, s.color_mode = old


# ----------------------------------------------------------------------------------------------------------------------- bake helpers (guards, denoise, atlas)
def lm_file_base(scene, name):
    """the file name stem (without `lm_` and `.hdr`) of a page baked from `name`: sanitised and cut so that the whole game-relative path is at most MAX_QPATH
    (63) characters (the engine's buffer; a 64 character path is refused by the loader). A cut name keeps its start and gets a 6 hex digit hash"""
    mname = scene["kp_map"]
    room = R.MAX_QPATH - len("maps/%s.overlay/lm_.hdr" % mname)
    if room < 8:
        raise KPError("the map name '%s' leaves no room for lightmap file names within %d characters" % (mname, R.MAX_QPATH))
    return R.short_name(sanitize(name), room)


def is_emissive_material(m):
    """does the material emit light (an Emission shader, or a Principled BSDF with emission strength above 0 and a non-black emission colour)"""
    if m is None or not m.use_nodes or not m.node_tree:
        return False
    for n in m.node_tree.nodes:
        if n.type == "EMISSION" and n.inputs["Strength"].default_value > 0:
            return True
        if n.type == "BSDF_PRINCIPLED":
            es = n.inputs.get("Emission Strength")
            ec = n.inputs.get("Emission Color")
            if es is not None and ec is not None and es.default_value > 0 and max(ec.default_value[:3]) > 0:
                return True
    return False


def _principled(m):
    if m is None or not m.use_nodes or not m.node_tree:
        return None
    return next((n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)


def image_linear_rgb(img, max_px=1 << 20):
    """(h, w, 3) float array of an image in scene-linear values (8-bit sRGB images are decoded; Blender's `pixels` of a byte image are the encoded bytes / 255)"""
    w, h = img.size
    if w * h == 0 or w * h > max_px:
        return None
    a = np.empty(w * h * img.channels, np.float32)
    img.pixels.foreach_get(a)
    a = a.reshape(h, w, img.channels)[..., :3]
    if not img.is_float and img.colorspace_settings.name == "sRGB":
        a = np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
    return a


def ensure_images_on_disk(objs, out_dir):
    """The bake and the export read material images. A generated image (or one whose pixels were set from Python) is regenerated black when it is packed, and an
    image that is not on disk cannot reach the exporter either: write every such image to <out_dir>/_textures/ and point the material at the file. Returns
    (fixed [names], problems [str]); a black image used as a base colour is a problem (the piece would bake and draw black)"""
    fixed, problems = [], []
    seen = set()
    for obj in objs:
        for m in obj.data.materials:
            if m is None or not m.use_nodes or not m.node_tree:
                continue
            for node in m.node_tree.nodes:
                if node.type != "TEX_IMAGE" or node.image is None or node.image.name in seen:
                    continue
                img = node.image
                seen.add(img.name)
                on_disk = img.source == "FILE" and img.filepath and os.path.isfile(bpy.path.abspath(img.filepath)) and not img.is_dirty
                if not on_disk:
                    d = os.path.join(out_dir, "_textures")
                    os.makedirs(d, exist_ok=True)
                    p = os.path.join(d, sanitize(img.name) + (".exr" if img.is_float else ".png"))
                    img.filepath_raw = p
                    img.file_format = "OPEN_EXR" if img.is_float else "PNG"
                    img.save()
                    img.source = "FILE"
                    img.reload()
                    fixed.append(img.name)
                lin = image_linear_rgb(img)
                if lin is not None and float(lin.max()) <= 0.0:
                    problems.append("image '%s' (material '%s') is black: a piece with it bakes and draws black" % (img.name, m.name))
    return fixed, problems


def enclosed_lights(scene, rays=96, near=24.0, frac=0.9):
    """lights of KP Lights that sit inside a closed piece: [(light name, piece name, fraction of rays that hit it within `near` units)]. A bulb inside a closed lamp
    mesh lights nothing (the bake is black) unless that mesh is emissive (it IS the light) or flagged unlit with an emission"""
    out = []
    dg = bpy.context.evaluated_depsgraph_get()
    ps = {p.name for p in pieces(scene)}
    gold = math.pi * (3.0 - math.sqrt(5.0))
    dirs = []
    for i in range(rays):
        z = 1 - 2 * (i + 0.5) / rays
        r = math.sqrt(max(0.0, 1 - z * z))
        dirs.append(mathutils.Vector((r * math.cos(gold * i), r * math.sin(gold * i), z)))
    for lo in light_objects(scene):
        o = lo.matrix_world.translation
        hits = {}
        for d in dirs:
            ok, loc, nrm, idx, hob, mw = scene.ray_cast(dg, o, d, distance=near)
            if ok and hob is not None and hob.name in ps:
                hits[hob.name] = hits.get(hob.name, 0) + 1
        if hits:
            name, n = max(hits.items(), key=lambda kv: kv[1])
            ob = bpy.data.objects[name]
            if n / rays >= frac and not ob.get("kp_unlit") and not any(is_emissive_material(m) for m in ob.data.materials):
                out.append((lo.name, name, n / rays))
    return out


def uv_raster(objs, size, uv_name=LM_UV):
    """rasterise the lightmap UV triangles of `objs` into a size x size grid: (mask bool, normals float (size, size, 3) world-space face normals, 0 outside). Row 0 = the BOTTOM
    of the image (Blender's convention). Conservative: a texel whose centre is inside a triangle (with a small margin) counts"""
    mask = np.zeros((size, size), bool)
    nrm = np.zeros((size, size, 3), np.float32)
    for obj in objs:
        me = obj.data
        if uv_name not in me.uv_layers:
            continue
        me.calc_loop_triangles()
        nt = len(me.loop_triangles)
        if not nt:
            continue
        uv = np.empty(len(me.loops) * 2, np.float32)
        me.uv_layers[uv_name].uv.foreach_get("vector", uv)
        uv = uv.reshape(-1, 2)
        li = np.empty(nt * 3, np.int32)
        me.loop_triangles.foreach_get("loops", li)
        pi = np.empty(nt, np.int32)
        me.loop_triangles.foreach_get("polygon_index", pi)
        pn = np.empty(len(me.polygons) * 3, np.float32)
        me.polygons.foreach_get("normal", pn)
        pn = pn.reshape(-1, 3)
        mw = np.array(obj.matrix_world, np.float64)[:3, :3]
        tn = (pn[pi].astype(np.float64) @ mw.T)
        tn /= np.maximum(np.linalg.norm(tn, axis=1, keepdims=True), 1e-12)
        T = uv[li.reshape(-1, 3)].astype(np.float64) * size          # (nt, 3, 2) in texels
        lo = np.floor(T.min(axis=1) - 1.0).astype(int).clip(0, size - 1)
        hi = np.ceil(T.max(axis=1) + 1.0).astype(int).clip(0, size - 1)
        for k in range(nt):
            x0, y0, x1, y1 = lo[k, 0], lo[k, 1], hi[k, 0], hi[k, 1]
            xs, ys = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
            a, b, c = T[k]
            den = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
            if abs(den) < 1e-12:
                continue
            w0 = ((b[1] - c[1]) * (xs - c[0]) + (c[0] - b[0]) * (ys - c[1])) / den
            w1 = ((c[1] - a[1]) * (xs - c[0]) + (a[0] - c[0]) * (ys - c[1])) / den
            w2 = 1 - w0 - w1
            e = 0.5 / max(1.0, math.sqrt(abs(den)))
            ins = (w0 >= -e) & (w1 >= -e) & (w2 >= -e)
            if ins.any():
                yy, xx = ys[ins].astype(int), xs[ins].astype(int)
                mask[yy, xx] = True
                nrm[yy, xx] = tn[k]
    return mask, nrm


def _dilate_fill(img, valid, iters):
    """fill the texels outside `valid` with the mean of their already-filled 8 neighbours, `iters` rings out (seam-safe: nothing inside `valid` changes)"""
    img = img.copy()
    have = valid.copy()
    h, w = have.shape
    for _ in range(iters):
        if have.all():
            break
        acc = np.zeros_like(img)
        cnt = np.zeros(have.shape, np.float32)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                if dy == 0 and dx == 0:
                    continue
                sy0, sy1 = max(0, -dy), h - max(0, dy)
                sx0, sx1 = max(0, -dx), w - max(0, dx)
                src_h = np.zeros_like(have)
                src_h[sy0:sy1, sx0:sx1] = have[sy0 + dy:sy1 + dy, sx0 + dx:sx1 + dx]
                src = np.zeros_like(img)
                src[sy0:sy1, sx0:sx1] = img[sy0 + dy:sy1 + dy, sx0 + dx:sx1 + dx]
                acc += np.where(src_h[..., None], src, 0.0)
                cnt += src_h
        new = (~have) & (cnt > 0)
        img[new] = acc[new] / cnt[new][:, None]
        have |= new
    return img, have


_OIDN = {}


def _oidn():
    """ctypes binding of Blender's own OpenImageDenoise library (the C API: device, buffers, the generic 'RT' filter). Raises KPError when it is not there"""
    if _OIDN:
        return _OIDN["lib"]
    import ctypes
    bdir = os.path.dirname(bpy.app.binary_path)
    cands = [os.path.join(bdir, "blender.shared"), bdir, os.path.join(bdir, "lib")]
    names = ("OpenImageDenoise.dll", "libOpenImageDenoise.so", "libOpenImageDenoise.dylib")
    path = next((os.path.join(d, n) for d in cands for n in names if os.path.isfile(os.path.join(d, n))), None)
    if path is None:
        raise KPError("denoise: OpenImageDenoise was not found next to Blender (looked in %s)" % cands)
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(os.path.dirname(path))
    L = ctypes.CDLL(path)
    vp = ctypes.c_void_p
    L.oidnNewDevice.restype, L.oidnNewDevice.argtypes = vp, [ctypes.c_int]
    L.oidnNewBuffer.restype, L.oidnNewBuffer.argtypes = vp, [vp, ctypes.c_size_t]
    L.oidnGetBufferData.restype, L.oidnGetBufferData.argtypes = vp, [vp]
    L.oidnNewFilter.restype, L.oidnNewFilter.argtypes = vp, [vp, ctypes.c_char_p]
    L.oidnSetFilterImage.argtypes = [vp, ctypes.c_char_p, vp, ctypes.c_int] + [ctypes.c_size_t] * 5
    L.oidnSetFilterBool.argtypes = [vp, ctypes.c_char_p, ctypes.c_bool]
    for f in ("oidnCommitDevice", "oidnCommitFilter", "oidnExecuteFilter", "oidnReleaseFilter", "oidnReleaseBuffer", "oidnReleaseDevice"):
        getattr(L, f).argtypes = [vp]
    L.oidnGetDeviceError.argtypes = [vp, ctypes.POINTER(ctypes.c_char_p)]
    L.oidnGetDeviceError.restype = ctypes.c_int
    _OIDN["lib"] = L
    return L


def oidn_denoise(rgb, normal=None, albedo=None):
    """Intel Open Image Denoise (the 'RT' filter, HDR) on a float (h, w, 3) image through Blender's own OpenImageDenoise library; optional world normals and
    albedo as guides. -> float32 (h, w, 3), never negative. (Blender 5.3's compositor Denoise node does not produce output in a background session, and the
    'RTLightmap' filter is not built into Blender's copy of the library.)"""
    import ctypes
    L = _oidn()
    rgb = np.ascontiguousarray(rgb, np.float32)
    h, w = rgb.shape[:2]
    dev = L.oidnNewDevice(0)
    L.oidnCommitDevice(dev)

    def buf(a):
        a = np.ascontiguousarray(a, np.float32)
        b = L.oidnNewBuffer(dev, a.nbytes)
        ctypes.memmove(L.oidnGetBufferData(b), a.ctypes.data, a.nbytes)
        return b
    bins = [("color", buf(rgb))]
    if normal is not None:
        if albedo is None:
            albedo = np.ones_like(normal)             # OIDN takes a normal guide only together with an albedo guide
        bins.append(("albedo", buf(albedo)))
        bins.append(("normal", buf(normal)))
    elif albedo is not None:
        bins.append(("albedo", buf(albedo)))
    bout = L.oidnNewBuffer(dev, rgb.nbytes)
    f = L.oidnNewFilter(dev, b"RT")
    for nm, b in bins:
        L.oidnSetFilterImage(f, nm.encode(), b, 3, w, h, 0, 0, 0)
    L.oidnSetFilterImage(f, b"output", bout, 3, w, h, 0, 0, 0)
    L.oidnSetFilterBool(f, b"hdr", True)
    L.oidnCommitFilter(f)
    L.oidnExecuteFilter(f)
    msg = ctypes.c_char_p()
    err = L.oidnGetDeviceError(dev, ctypes.byref(msg))
    out = np.empty_like(rgb)
    ctypes.memmove(out.ctypes.data, L.oidnGetBufferData(bout), rgb.nbytes)
    L.oidnReleaseFilter(f)
    for _, b in bins:
        L.oidnReleaseBuffer(b)
    L.oidnReleaseBuffer(bout)
    L.oidnReleaseDevice(dev)
    if err:
        raise KPError("denoise: OpenImageDenoise error %d: %s" % (err, (msg.value or b"").decode("latin-1")))
    return np.maximum(out, 0.0)


def _noise_level(a, mask):
    """mean absolute difference to the 3x3 mean inside the islands: the high-frequency energy (a measure of Monte-Carlo noise)"""
    pad = np.pad(a, ((1, 1), (1, 1), (0, 0)), mode="edge")
    m = sum(pad[1 + dy:pad.shape[0] - 1 + dy, 1 + dx:pad.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)) / 9.0
    return float(np.abs(a - m)[mask].mean()) if mask.any() else 0.0


def denoise_page(px, mask, normals=None, margin_px=4):
    """denoise a baked page (float, any scale). Seam-safe: the texels outside the UV islands are first filled from the inside (so the black page background cannot
    bleed in), the filter runs with the face normals as a guide (a crease is an edge it keeps), only texels inside the islands are kept, and the margin ring
    (for the bilinear filter and the mip levels) is re-filled from the DENOISED inside. -> (float32 page, stats {noise_before, noise_after, mean_before, mean_after})"""
    filled, _ = _dilate_fill(px, mask, 16)
    g = None
    if normals is not None:
        g, _ = _dilate_fill(normals, mask, 16)
    out = oidn_denoise(filled, normal=g, albedo=None if g is None else np.ones_like(g))        # the page is lighting only: the albedo guide is white
    out = np.where(mask[..., None], out, 0.0)
    out, have = _dilate_fill(out, mask, margin_px)
    out = np.where(have[..., None], out, 0.0)
    st = {"noise_before": _noise_level(px, mask), "noise_after": _noise_level(out, mask),
          "mean_before": float(px[mask].mean()) if mask.any() else 0.0, "mean_after": float(out[mask].mean()) if mask.any() else 0.0}
    return out.astype(np.float32), st


def _shelf(order, sizes, S, gap):
    placed, left = [], []
    x = y = rowh = 0
    for i in order:
        s = sizes[i] + gap
        if s > S:
            left.append(i)
            continue
        if x + s > S:
            x, y, rowh = 0, y + rowh, 0
        if y + s > S:
            left.append(i)
            continue
        placed.append((i, x + gap // 2, y + gap // 2, sizes[i]))
        x += s
        rowh = max(rowh, s)
    return placed, left


def pack_rects(sizes, max_size, gap):
    """shelf-pack square rectangles (list of side lengths in texels) into as few pages as possible. Page sizes are powers of two up to max_size; each rectangle has a
    `gap` ring around it (the bake margin must not reach the neighbour). -> list of pages {size, rects [(index, x, y, side)]}; raises when a rectangle exceeds a page"""
    order = sorted(range(len(sizes)), key=lambda i: -sizes[i])
    for i in order:
        if sizes[i] + gap > max_size:
            raise KPError("a lightmap rectangle of %d texels does not fit a page of %d (raise the texel size or the page limit)" % (sizes[i], max_size))
    pages = []
    todo = list(order)
    while todo:
        choice = None
        for S in [8 << k for k in range(0, 14) if (8 << k) <= max_size]:
            placed, left = _shelf(todo, sizes, S, gap)
            choice = (S, placed, left)
            if not left:
                break
        pages.append({"size": choice[0], "rects": choice[1]})
        todo = choice[2]
    return pages


def _uv_fill(obj, uv_name=LM_UV):
    """sum of the lightmap UV triangle areas (in the unit square) of a piece"""
    me = obj.data
    me.calc_loop_triangles()
    nt = len(me.loop_triangles)
    uv = np.empty(len(me.loops) * 2, np.float32)
    me.uv_layers[uv_name].uv.foreach_get("vector", uv)
    uv = uv.reshape(-1, 2)
    li = np.empty(nt * 3, np.int32)
    me.loop_triangles.foreach_get("loops", li)
    t = uv[li.reshape(-1, 3)].astype(np.float64)
    a = 0.5 * np.abs((t[:, 1, 0] - t[:, 0, 0]) * (t[:, 2, 1] - t[:, 0, 1]) - (t[:, 2, 0] - t[:, 0, 0]) * (t[:, 1, 1] - t[:, 0, 1]))
    return float(a.sum())


def piece_texel(p, default):
    """texel size (units per lightmap texel) of a piece: its own custom property kp_texel, else the default"""
    t = p.get("kp_texel")
    return float(t) if t else float(default)


def page_group(p):
    """the atlas page group of a piece: custom property kp_page, else the name of its first material (one page per material group)"""
    g = p.get("kp_page")
    if g:
        return str(g)
    m = next((m for m in p.data.materials if m is not None), None)
    return m.name if m else "default"


class _EmitSwap:
    """while baking: pieces flagged kp_unlit are swapped to a plain emission material (their emission colour and strength: they ARE the light, e.g. a bulb
    round a point light), and restored afterwards"""

    def __init__(self, objs):
        self.objs = objs
        self.saved = []
        self.temps = []

    def __enter__(self):
        for o in self.objs:
            for i, m in enumerate(o.data.materials):
                pr = _principled(m)
                col, st = (1.0, 1.0, 1.0), 40.0
                if pr is not None:
                    ec, es = pr.inputs.get("Emission Color"), pr.inputs.get("Emission Strength")
                    if ec is not None and es is not None and es.default_value > 0 and max(ec.default_value[:3]) > 0:
                        col = tuple(ec.default_value[:3])
                    else:
                        col = tuple(pr.inputs["Base Color"].default_value[:3])
                st = float(o.get("kp_emit_strength", 40.0))
                t = bpy.data.materials.new("kp_emit_tmp")
                t.use_nodes = True
                nt = t.node_tree
                nt.nodes.clear()
                e = nt.nodes.new("ShaderNodeEmission")
                e.inputs["Color"].default_value = col + (1.0,)
                e.inputs["Strength"].default_value = st
                out = nt.nodes.new("ShaderNodeOutputMaterial")
                nt.links.new(e.outputs[0], out.inputs["Surface"])
                self.saved.append((o, i, m))
                self.temps.append(t)
                o.data.materials[i] = t
        return self

    def __exit__(self, *a):
        for o, i, m in self.saved:
            o.data.materials[i] = m
        for t in self.temps:
            bpy.data.materials.remove(t)


def _bake_objects(scene, objs, img, samples, margin_px, ref_lights):
    """Cycles DIFFUSE (direct + indirect, colour off) bake of `objs` (their second UV set) into the float image `img`; every material of every object gets an image
    target node for the duration. Pieces flagged kp_unlit (not in objs) are drawn as emission while it runs."""
    temp = []
    added = []
    for obj in objs:
        me = obj.data
        if not me.materials:
            t = bpy.data.materials.new("kp_bake_tmp")
            t.use_nodes = True
            me.materials.append(t)
            temp.append((me, t))
        for m in me.materials:
            if m is None:
                continue
            m.use_nodes = True
            node = m.node_tree.nodes.new("ShaderNodeTexImage")
            node.image = img
            node.select = True
            m.node_tree.nodes.active = node
            added.append((m, node))
    saved_hide = []
    if not ref_lights:
        for o in bpy.data.objects:
            if o.type == "LIGHT" and COLL_REF in [c.name for c in o.users_collection]:
                saved_hide.append((o, o.hide_render))
                o.hide_render = True
    unlit = [p for p in pieces(scene) if p.get("kp_unlit") and p not in objs]
    eng, smp, dev = scene.render.engine, scene.cycles.samples, scene.cycles.device
    b = scene.render.bake
    old_b = (b.use_pass_direct, b.use_pass_indirect, b.use_pass_color, b.margin, b.use_clear, b.target)
    swap = _EmitSwap(unlit)
    try:
        swap.__enter__()
        scene.render.engine = "CYCLES"
        scene.cycles.samples = samples
        scene.cycles.device = "CPU"
        b.use_pass_direct, b.use_pass_indirect, b.use_pass_color = True, True, False
        b.margin, b.use_clear, b.target = margin_px, True, "IMAGE_TEXTURES"
        for obj in objs:
            obj.data.uv_layers.active_index = 1
            obj.data.uv_layers[1].active_render = True
        vl = bpy.context.view_layer
        vl.objects.active = objs[0]
        for o in vl.objects:
            o.select_set(o in objs)
        bpy.ops.object.bake(type="DIFFUSE")
    finally:
        swap.__exit__()
        for obj in objs:
            obj.data.uv_layers.active_index = 0
            obj.data.uv_layers[0].active_render = True
        for m, node in added:
            m.node_tree.nodes.remove(node)
        for me, t in temp:
            me.materials.clear()
            bpy.data.materials.remove(t)
        for o, h in saved_hide:
            o.hide_render = h
        scene.render.engine, scene.cycles.samples, scene.cycles.device = eng, smp, dev
        b.use_pass_direct, b.use_pass_indirect, b.use_pass_color, b.margin, b.use_clear, b.target = old_b


def _black_causes(scene, objs, img_problems):
    c = list(img_problems)
    if not light_objects(scene):
        c.append("there is no light in the collection '%s' (and reference lights are off)" % COLL_LIGHTS)
    for ln, pn, fr in enclosed_lights(scene):
        c.append("light '%s' is enclosed by the closed piece '%s' (%.0f%% of its rays hit it within a few units): bake the bulb as emissive (flag it unlit, or give it "
                 "an emission material) or move the light out" % (ln, pn, fr * 100))
    for o in objs:
        for mn in metallic_materials(o):
            c.append("material '%s' (piece '%s') is metallic: a diffuse bake of a metal is black" % (mn, o.name))
        for m in o.data.materials:
            pr = _principled(m)
            if pr is not None and not pr.inputs["Base Color"].is_linked and max(pr.inputs["Base Color"].default_value[:3]) <= 0.0:
                c.append("material '%s' (piece '%s') has a black base colour: the diffuse bake scales with it" % (m.name, o.name))
    return c


# ======================================================================================================================= display encode (the `look`)
LOOK_DEFAULTS = {"ev": 0.0, "curve": "none", "white": 4.0, "floor": 0.0, "floor_tint": (1.0, 1.0, 1.0), "light_tint": (1.0, 1.0, 1.0), "contrast": 1.0, "pivot": 0.05}
LOOK_KEYS = set(LOOK_DEFAULTS)


def look_params(look):
    """validate and complete an encode spec (fail early) -> dict. Keys: ev (exposure in stops), curve 'none' | 'reinhard' | 'aces', white (extended Reinhard white point),
    floor (ambient floor, bake units) + floor_tint (r, g, b), light_tint (r, g, b: re-colours the baked light), contrast + pivot (a grade on the baked luminance).
    The look of the pv_h sewer decided by the author (option C): ev 4, curve 'reinhard', contrast 1.3, floor 0.004, floor_tint (0.75, 0.9, 1.0), light_tint (1, 1.5, 3)"""
    if not isinstance(look, dict):
        raise KPError("look must be a dict of %s (got %r)" % (sorted(LOOK_KEYS), look))
    bad = set(look) - LOOK_KEYS
    if bad:
        raise KPError("look: unknown keys %s (known: %s)" % (sorted(bad), sorted(LOOK_KEYS)))
    p = dict(LOOK_DEFAULTS)
    p.update(look)
    if p["curve"] not in ("none", "reinhard", "aces"):
        raise KPError("look.curve must be 'none', 'reinhard' or 'aces' (got %r)" % (p["curve"],))
    for k in ("ev", "white", "floor", "contrast", "pivot"):
        if isinstance(p[k], bool) or not isinstance(p[k], (int, float)) or not math.isfinite(p[k]):
            raise KPError("look.%s must be a number (got %r)" % (k, p[k]))
    for k in ("floor_tint", "light_tint"):
        v = p[k]
        if len(v) != 3 or any(isinstance(x, bool) or not isinstance(x, (int, float)) or not math.isfinite(x) or x < 0 for x in v):
            raise KPError("look.%s must be three numbers >= 0 (got %r)" % (k, v))
        p[k] = tuple(float(x) for x in v)
    if p["white"] <= 0 or p["pivot"] <= 0 or p["contrast"] <= 0 or p["floor"] < 0:
        raise KPError("look: white, pivot and contrast must be > 0 and floor >= 0 (got %r)" % (p,))
    return p


def _light_tools():
    """the transfer function (numpy) and the material table of the light tools, imported when first needed (they live in tools/light)"""
    d = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "light")
    if d not in sys.path:
        sys.path.insert(0, d)
    import kp_transfer as tf
    import kp_predict_passes as pp
    return tf, pp


def page_group_constants(objs, warn=None):
    """(linear albedo (3), engine texture value T (3)) of a page: the mean over the materials of the pieces on it (one page group per material makes this exact).
    `warn` is a list that gets a sentence when the materials on the page differ in T (the page is then encoded for their mean)"""
    tf, pp = _light_tools()
    alb, T = [], []
    for p in objs:
        if p.get("kp_unlit"):
            continue
        for m in p.data.materials:
            if m is None or m.name.startswith(HIDDEN_MAT):
                continue
            i = pp.material_info(m, False, "kp_texture" in p)
            alb.append(i["alb"])
            T.append(i["T"])
    if not alb:
        raise KPError("the pieces %s have no material to encode a page for" % [o.name for o in objs])
    alb, T = np.array(alb), np.array(T)
    if warn is not None and np.ptp(T, axis=0).max() > 0.02:
        warn.append("page of %s holds materials with different engine texture values (%s): the page is encoded for their mean; give them pages of their own (kp_page)"
                    % ([o.name for o in objs][:4], np.round(T, 3).tolist()))
    return alb.mean(0), T.mean(0)


def encode_look(L, alb, T, look):
    """linear master L (h, w, 3) -> page bytes (h, w, 3, float, clipped to 255 with the hue kept) and the pre-clip maximum per texel"""
    tf, _pp = _light_tools()
    p = look_params(look)
    val = tf.encode_page(np.asarray(L, np.float64), alb, T, p["ev"], p["curve"], p["white"], p["floor"], p["floor_tint"], p["light_tint"], p["contrast"], p["pivot"])
    mx = val.max(-1)
    m = np.maximum(mx, 1e-9)[..., None]
    return np.where(m > 255, val * (255.0 / m), val), mx


def encode_stats(L, mx):
    used = np.asarray(L).max(-1) > 0
    return {"max": round(float(mx.max()), 1), "clipped_texels": int((mx > 255).sum()), "clipped_fraction": round(float((mx > 255).sum() / max(used.sum(), 1)), 5),
            "median_byte": round(float(np.median(mx[used])), 1) if used.any() else 0.0, "p5_byte": round(float(np.percentile(mx[used], 5)), 1) if used.any() else 0.0,
            "p95_byte": round(float(np.percentile(mx[used], 95)), 1) if used.any() else 0.0}


def _read_exr(path):
    im = bpy.data.images.load(path)
    try:
        im.colorspace_settings.name = "Non-Color"
        w, h = im.size
        px = np.empty(w * h * im.channels, np.float32)
        im.pixels.foreach_get(px)
    finally:
        bpy.data.images.remove(im)
    return px.reshape(h, w, -1)[..., :3].astype(np.float64)


def encode_masters(scene, masters_dir, out_dir, look):
    """write the game .hdr pages of a baked overlay from its linear masters (masters_dir/_masters/<map>/lm_*.exr) through the display encode `look`, into
    out_dir/maps/<map>.overlay/ (the pieces' kp_lm paths name the pages). The same encode as bake_all(look=...) and the retired kp_encode_pages script. Writes
    out_dir/encode_report.json. -> report dict {look, pages [...]}"""
    p = look_params(look)
    hdr_out = _lm_dirs(scene, out_dir)[0]
    exr_dir = _lm_dirs(scene, masters_dir)[1]
    os.makedirs(hdr_out, exist_ok=True)
    groups = {}
    for pc in pieces(scene):
        lm = plain(pc["kp_lm"]) if "kp_lm" in pc else None
        if not (lm and lm.get("path")) or pc.get("kp_unlit") or lm.get("fixed"):
            continue
        groups.setdefault(os.path.basename(lm["path"]), []).append(pc)
    rep = {"look": {k: (list(v) if isinstance(v, tuple) else v) for k, v in p.items()}, "pages": []}
    for base, objs in sorted(groups.items()):
        warns = []
        alb, T = page_group_constants(objs, warns)
        L = _read_exr(os.path.join(exr_dir, base.replace(".hdr", ".exr")))
        val, mx = encode_look(L, alb, T, p)
        write_hdr(os.path.join(hdr_out, base), val[::-1].astype(np.float32))
        st = encode_stats(L, mx)
        rep["pages"].append({"page": base, "pieces": [o.name for o in objs], "albedo_lin": [round(float(v), 4) for v in alb], "T": [round(float(v), 4) for v in T],
                             "size": [L.shape[1], L.shape[0]], "warnings": warns, **st})
    with open(os.path.join(out_dir, "encode_report.json"), "w") as f:
        json.dump(rep, f, indent=1)
    return rep


def _finish_page(scene, objs, img, size, page_name, out_dir, scale, mask_normals, denoise, margin_px, allow_black, img_problems, warnings, look=None):
    """read the baked image, run the guards (all black, enclosed light, clipping), denoise, write the master EXR and the game .hdr. -> info dict"""
    hdr_dir, exr_dir, rel = _lm_dirs(scene, out_dir)
    px = np.empty(size * size * 4, np.float32)
    img.pixels.foreach_get(px)
    px = px.reshape(size, size, 4)[..., :3].copy()
    raw_max = float(px.max())
    info = {"page": page_name, "pieces": [o.name for o in objs]}
    if raw_max <= 0.0:
        causes = _black_causes(scene, objs, img_problems)
        msg = ("the bake of '%s' is all black (every texel 0). Probable cause(s): %s" % (page_name, "; ".join(causes) if causes else "none found: check that a light reaches the piece"))
        if not allow_black:
            raise KPError(msg)
        warnings.append(msg)
    else:
        for ln, pn, fr in enclosed_lights(scene):
            warnings.append("light '%s' is enclosed by the closed piece '%s' (%.0f%% of its rays hit it within a few units): the lamp lights nothing but itself unless that "
                            "piece is emissive" % (ln, pn, fr * 100))
    info["raw_pixels"] = None
    if denoise and raw_max > 0.0:
        mask, normals = mask_normals
        px_dn, st = denoise_page(px, mask, normals, margin_px)
        info["denoise"] = st
        info["raw_pixels"] = px
        info["dn_pixels"] = px_dn
        info["mask"] = mask
        px = px_dn
    nm = sanitize(page_name)
    exr = os.path.join(exr_dir, "lm_%s.exr" % nm)
    img.pixels.foreach_set(np.concatenate([px, np.ones((size, size, 1), np.float32)], axis=2).ravel())
    save_exr(img, exr, scene)
    if look is not None:                                        # the display encode: what the engine needs (see look_params)
        alb, T = page_group_constants(objs, warnings)
        val, lum = encode_look(px, alb, T, look)
        clipped = int((lum > R.LM_MAX_VALUE).sum())
        info.update({"size": size, "exr": exr, "max_byte": float(lum.max()), "clipped": clipped, "clipped_fraction": clipped / lum.size, "max": float(px.max()),
                     "mean": float(px.mean()), "bytes": size * size * 4, "encode": {"albedo_lin": [round(float(v), 4) for v in alb], "T": [round(float(v), 4) for v in T],
                                                                                    **encode_stats(px, lum)}})
        if clipped:
            warnings.append("page '%s': %d texels (%.3f%%) clip at 255 after the encode (max %.1f; the hue is kept); wall pages should stay under 1 %%"
                            % (page_name, clipped, 100.0 * clipped / lum.size, float(lum.max())))
        out_val = val
    else:
        val = px * LM_BYTE_UNITS * scale
        lum = val.max(axis=2)
        clipped = int((lum > R.LM_MAX_VALUE).sum())
        info.update({"size": size, "exr": exr, "max_byte": float(lum.max()), "clipped": clipped, "clipped_fraction": clipped / lum.size,
                     "max": float(px.max()), "mean": float(px.mean()), "bytes": size * size * 4})
        if clipped:
            warnings.append("page '%s': %d texels (%.3f%%) are above the engine's %d limit (max %.1f) and are clipped; lower the light power or the scale"
                            % (page_name, clipped, 100.0 * clipped / lum.size, R.LM_MAX_VALUE, float(lum.max())))
        out_val = np.minimum(val, R.LM_MAX_VALUE)
    hdr = os.path.join(hdr_dir, "lm_%s.hdr" % nm)
    write_hdr(hdr, out_val[::-1])      # Blender row 0 is the bottom; the file's first scanline is the TOP (v = 0)
    info["hdr"] = hdr
    info["path"] = "%s/lm_%s.hdr" % (rel, nm)
    return info


def bake_piece(scene, obj, out_dir, texel=16.0, max_size=1024, samples=32, margin_uv=0.01, margin_px=4, rebuild_uv=False, ref_lights=False, denoise=False,
               scale=1.0, allow_black=False, look=None):
    """Cycles diffuse-lighting bake of one piece -> EXR master + .hdr. Sets obj['kp_lm'] = {path}. -> info dict.
    Guards (fail early): an all-zero bake is REFUSED with the probable cause (image not on disk or black, a light enclosed by a closed mesh, no light, black base
    colour) unless allow_black; the info reports the page's max value in .hdr (byte) units, how many texels exceed the engine's 255 limit (they are clipped, and a
    warning says so); the file name is cut to keep the game path within 63 characters. denoise=True runs OpenImageDenoise with island masking (denoise_page).
    scale multiplies every value written (the clip is applied at write time). The piece's own kp_texel wins over `texel`.
    look = None writes the linear value x LM_BYTE_UNITS x scale (the neutral / legacy path); look = a dict (see look_params) writes the page through the display
    encode instead (scale must stay 1.0). The EXR master is the linear bake either way."""
    _check_look(look, scale)
    if "kp_lm" in obj and plain(obj["kp_lm"]).get("fixed"):
        raise KPError("piece '%s' carries a fixed (neutral) lightmap: nothing to bake" % obj.name)
    need_reference(scene)
    bad = bake_guard(obj)
    if bad:
        raise KPError("cannot bake: " + "; ".join(bad))
    warnings = ["piece '%s': material '%s' is metallic: a diffuse bake of a metal is black (the lightmap would be dark). Set Metallic to 0 on pieces "
                "that get a baked lightmap" % (obj.name, m) for m in metallic_materials(obj)]
    texel = piece_texel(obj, texel)
    _co, area = eval_geometry(obj)
    size = lightmap_size(area, texel, max_size)
    _fixed, img_problems = ensure_images_on_disk([obj] if "kp_texture" not in obj else [], out_dir)
    ensure_lightmap_uv(obj, margin_uv, rebuild_uv)
    nm = lm_file_base(scene, obj.name)
    img = bpy.data.images.new("kp_lm_" + nm, size, size, alpha=False, float_buffer=True)
    img.colorspace_settings.name = "Non-Color"
    img.generated_color = (0, 0, 0, 1)
    try:
        _bake_objects(scene, [obj], img, samples, margin_px, ref_lights)
        mn = uv_raster([obj], size) if denoise else None
        info = _finish_page(scene, [obj], img, size, nm, out_dir, scale, mn, denoise, margin_px, allow_black, img_problems, warnings, look)
    finally:
        bpy.data.images.remove(img)
    obj["kp_lm"] = {"path": info["path"], "fixed": False}
    info.update({"piece": obj.name, "area": area, "warnings": warnings})
    return info


def bake_atlas(scene, objs, page, out_dir, texel=16.0, max_size=1024, samples=32, margin_uv=0.01, margin_px=4, rebuild_uv=False, ref_lights=False, denoise=False,
               scale=1.0, allow_black=False, look=None):
    """bake several pieces into SHARED pages (an atlas): every piece is unwrapped on its own, given a square of the page sized for its texel density (kp_texel or
    `texel`; the UV fill is measured, not assumed), its second UV set is moved into that square (gap of 2 x margin + 2 texels so the bake margin cannot reach the
    neighbour), one bake fills the whole page, one .hdr is written per page and every piece points at it (pieces with the same file share a page). More pages
    when one does not fit max_size. -> list of page info dicts (pieces, size, max_byte, clipped, warnings, texel ...)"""
    _check_look(look, scale)
    need_reference(scene)
    for o in objs:
        if "kp_lm" in o and plain(o["kp_lm"]).get("fixed"):
            raise KPError("piece '%s' carries a fixed (neutral) lightmap: nothing to bake" % o.name)
        bad = bake_guard(o)
        if bad:
            raise KPError("cannot bake: " + "; ".join(bad))
    _fixed, img_problems = ensure_images_on_disk([o for o in objs if "kp_texture" not in o], out_dir)
    sides = []
    for o in objs:
        ensure_lightmap_uv(o, margin_uv, True)          # always fresh: the atlas step moves the UVs into the piece's square
        _co, area = eval_geometry(o)
        fill = max(_uv_fill(o), 1e-4)
        sides.append(max(8, int(math.ceil(math.sqrt(area / fill) / piece_texel(o, texel)))))
    gap = 2 * margin_px + 2
    pages = pack_rects(sides, max_size, gap)
    out = []
    for pi, pg in enumerate(pages):
        S = pg["size"]
        members = []
        for (i, x, y, side) in pg["rects"]:
            o = objs[i]
            uvl = o.data.uv_layers[LM_UV]
            a = np.empty(len(o.data.loops) * 2, np.float32)
            uvl.uv.foreach_get("vector", a)
            a = np.clip(a.reshape(-1, 2), 0.0, 1.0)
            a = (a * side + np.array([x, y], np.float32)) / float(S)
            uvl.uv.foreach_set("vector", a.ravel())
            o.data.update()
            members.append(o)
        name = lm_file_base(scene, "%s_%d" % (page, pi) if len(pages) > 1 else page)
        img = bpy.data.images.new("kp_lm_" + name, S, S, alpha=False, float_buffer=True)
        img.colorspace_settings.name = "Non-Color"
        img.generated_color = (0, 0, 0, 1)
        warnings = []
        for o in members:
            for m in metallic_materials(o):
                warnings.append("piece '%s': material '%s' is metallic: a diffuse bake of a metal is black" % (o.name, m))
        try:
            _bake_objects(scene, members, img, samples, margin_px, ref_lights)
            mn = uv_raster(members, S) if denoise else None
            info = _finish_page(scene, members, img, S, name, out_dir, scale, mn, denoise, margin_px, allow_black, img_problems, warnings, look)
        finally:
            bpy.data.images.remove(img)
        for o in members:
            o["kp_lm"] = {"path": info["path"], "fixed": False, "page": name}
        info["warnings"] = warnings
        info["texel"] = {o.name: piece_texel(o, texel) for o in members}
        out.append(info)
    return out


def bake_all(scene, out_dir=None, atlas=False, **kw):
    """bake every piece of KP Overlay (not the ones with a fixed neutral lightmap, not the ones flagged kp_unlit: those draw at full colour and need no page).
    atlas=False: one page per piece (bake_piece). atlas=True: pieces share pages, one group per material (custom property kp_page overrides; bake_atlas).
    look=dict writes every page through the display encode (look_params) instead of the linear x 255 path. -> list of info dicts"""
    need_reference(scene)
    out_dir = out_dir or scene.get("kp_out_dir") or default_out_dir(scene)
    _forbid_install(out_dir)
    res = []
    todo = [p for p in pieces(scene) if not ("kp_lm" in p and plain(p["kp_lm"]).get("fixed")) and not p.get("kp_unlit")]
    for p in pieces(scene):
        if p.get("kp_unlit") and "kp_lm" in p:
            del p["kp_lm"]
    bad = [m for p in todo for m in bake_guard(p)]
    if bad:
        raise KPError("cannot bake: " + "; ".join(bad))
    if atlas:
        groups = {}
        for p in todo:
            groups.setdefault(page_group(p), []).append(p)
        for g, ps in sorted(groups.items()):
            res += bake_atlas(scene, ps, g, out_dir, **kw)
    else:
        for p in todo:
            res.append(bake_piece(scene, p, out_dir, **kw))
    if not res:
        raise KPError("no piece to bake (put mesh objects in the collection '%s')" % COLL_OVL)
    return res


# ======================================================================================================================= 4. export
def _scene_checks(scene):
    ps = pieces(scene)
    if not ps:
        raise KPError("the collection '%s' has no mesh: nothing to export" % COLL_OVL)
    lc = bpy.context.view_layer.layer_collection
    for n in (COLL_OVL, COLL_LIGHTS):
        def find(l):
            if l.name == n:
                return l
            for c in l.children:
                r = find(c)
                if r:
                    return r
        l = find(lc)
        if l is not None and l.exclude:
            raise KPError("collection '%s' is excluded from the view layer: enable it before exporting" % n)
    return ps


def piece_extras(scene, p, hide_ids):
    """the extras.kingpin dict of one piece; fails early on lightmap / UV mismatches"""
    k = {}
    if hide_ids:
        k["hide_faces"] = [int(i) for i in hide_ids]
    if "kp_bmodel" in p:
        k["bmodel"] = int(p["kp_bmodel"])
    if p.get("kp_free"):
        k["free"] = True
    lm = plain(p["kp_lm"]) if "kp_lm" in p else None
    nuv = len(p.data.uv_layers)
    if nuv > 2:
        raise KPError("piece '%s' has %d UV sets: the contract carries two (texture, lightmap)" % (p.name, nuv))
    if lm and lm.get("path") and p.get("kp_unlit"):
        raise KPError("piece '%s' is unlit (kp_unlit) but carries a baked lightmap: an unlit piece draws at full colour and needs no page (bake_all skips it; "
                      "delete its kp_lm)" % p.name)
    if lm and lm.get("path"):
        if nuv != 2:
            raise KPError("piece '%s' has a lightmap but %d UV set(s): the second UV set is the lightmap UV" % (p.name, nuv))
        k["lightmap"] = lm["path"]
        if lm.get("styles"):
            k["lightmap_styles"] = [{"style": int(s["style"]), "path": s["path"]} for s in lm["styles"]]
    elif nuv == 2 and not p.get("kp_unlit"):
        raise KPError("piece '%s' has a second UV set but no baked lightmap: bake it or delete the UV set (TEXCOORD_1 needs a lightmap)" % p.name)
    return k


def uniform_image_colour(img, tol=1.5 / 255.0):
    """the scene-linear RGB of an image whose pixels are all (nearly) equal, else None"""
    lin = image_linear_rgb(img, max_px=1 << 18)
    if lin is None or not lin.size:
        return None
    if float((lin.max(axis=(0, 1)) - lin.min(axis=(0, 1))).max()) > tol:
        return None
    return tuple(float(x) for x in lin.mean(axis=(0, 1)))


class _FlatFactors:
    """while exporting: a base colour that is a flat colour image (all pixels equal) is replaced by the colour itself (the glTF baseColorFactor, no image in the
    file); restored afterwards. Materials of pieces that name a game texture (kp_texture) are left alone"""

    def __init__(self, ps):
        self.ps = ps
        self.saved = []
        self.count = 0

    def __enter__(self):
        done = set()
        for p in self.ps:
            if "kp_texture" in p:
                continue
            for m in p.data.materials:
                pr = _principled(m)
                if m is None or pr is None or m.name in done:
                    continue
                done.add(m.name)
                lk = pr.inputs["Base Color"].links
                if not lk or lk[0].from_node.type != "TEX_IMAGE" or lk[0].from_node.image is None:
                    continue
                col = uniform_image_colour(lk[0].from_node.image)
                if col is None:
                    continue
                self.saved.append((m, pr, lk[0].from_node, lk[0].from_socket.name, tuple(pr.inputs["Base Color"].default_value)))
                m.node_tree.links.remove(lk[0])
                pr.inputs["Base Color"].default_value = col + (1.0,)
                self.count += 1
        return self

    def __exit__(self, *a):
        for m, pr, node, sock, dv in self.saved:
            m.node_tree.links.new(node.outputs[sock], pr.inputs["Base Color"])
            pr.inputs["Base Color"].default_value = dv


def export_overlay(scene=None, out_dir=None, allow_unassigned=False, allow_install=False, flat_factors=False):
    """export <out_dir>/maps/NAME.overlay.glb. flat_factors=True writes a flat colour image as the material's baseColorFactor (no image in the file) for
    materials of pieces that do not name a game texture; needs an engine that honours baseColorFactor. Always: extensionsRequired is removed (the engine refuses
    any required extension; Blender writes KHR_lights_punctual as required), extensionsUsed stays"""
    scene = scene_of(scene)
    need_reference(scene)
    out_dir = os.path.abspath(out_dir or scene.get("kp_out_dir") or default_out_dir(scene))
    _forbid_install(out_dir, allow_install)
    ps = _scene_checks(scene)
    export_guards(scene, ps)
    hidden, marked, deleted = hidden_face_state(scene)
    assignment, unassigned = assign_hidden(scene, hidden, marked)
    if unassigned and not allow_unassigned:
        raise KPError("%d hidden faces are not covered by any overlay piece (they would be holes): ids %s. Add a piece over them, "
                      "unhide them, or set kp_piece on their reference object" % (len(unassigned), unassigned[:12]))
    name = scene["kp_map"]
    extras = {p.name: piece_extras(scene, p, assignment.get(p.name, [])) for p in ps}
    textures = {p.name: str(p["kp_texture"]) for p in ps if "kp_texture" in p}
    for p in ps:
        lm = extras[p.name].get("lightmap")
        paths = [lm] + [s["path"] for s in extras[p.name].get("lightmap_styles", [])[1:]] if lm else []
        for rel in paths:
            if not os.path.isfile(os.path.join(out_dir, *rel.split("/"))):
                raise KPError("piece '%s': lightmap file %s is missing under %s (bake first)" % (p.name, rel, out_dir))
    for p in ps:
        for m in p.data.materials:
            if m is not None and getattr(m, "surface_render_method", "") == "BLENDED":
                raise KPError("piece '%s': material '%s' is blended: BLEND is refused on an overlay (use alpha clip / opaque)" % (p.name, m.name))
    glb = os.path.join(out_dir, "maps", name + ".overlay.glb")
    os.makedirs(os.path.dirname(glb), exist_ok=True)
    vl = bpy.context.view_layer
    sel_before = [o for o in vl.objects if o.select_get()]
    active_before = vl.objects.active
    _fixed, _imgp = ensure_images_on_disk([p for p in ps if "kp_texture" not in p], out_dir)
    if _imgp:
        raise KPError("cannot export: " + "; ".join(_imgp))
    flat = _FlatFactors(ps) if flat_factors else None
    if flat is not None:
        flat.__enter__()
    try:
        for o in vl.objects:
            o.select_set(False)
        for o in ps + light_objects(scene):
            o.hide_set(False)
            o.select_set(True)
        vl.objects.active = ps[0]
        props = bpy.ops.export_scene.gltf.get_rna_type().properties.keys()
        want = dict(filepath=glb, export_format="GLB", use_selection=True, export_apply=True, export_extras=False, export_lights=True,
                    export_cameras=False, export_yup=True, export_texcoords=True, export_normals=True, export_materials="EXPORT",
                    export_image_format="AUTO", export_animations=False, export_skins=False, export_morph=False, export_attributes=False)
        r = bpy.ops.export_scene.gltf(**{k: v for k, v in want.items() if k in props})
        if "FINISHED" not in r:
            raise KPError("the glTF exporter returned %s" % r)
    finally:
        if flat is not None:
            flat.__exit__()
        for o in vl.objects:
            o.select_set(False)
        for o in sel_before:
            o.select_set(True)
        vl.objects.active = active_before
    problems = []
    unlit_names = {p.name for p in ps if p.get("kp_unlit")}
    mat_users = {}
    for p in ps:
        for m in p.data.materials:
            if m is not None:
                mat_users.setdefault(m.name, []).append(p)
    for mn, users in mat_users.items():
        if any(u.get("kp_unlit") for u in users) and not all(u.get("kp_unlit") for u in users):
            raise KPError("material '%s' is used by an unlit piece and by lit pieces (%s): `unlit` is a material property; give the unlit piece its own material"
                          % (mn, ", ".join(sorted(u.name for u in users))))

    def fix(j):
        j.pop("extensionsRequired", None)          # Blender writes KHR_lights_punctual as REQUIRED; the loader refuses any required extension
        for lt in (j.get("extensions") or {}).get("KHR_lights_punctual", {}).get("lights", []):
            if max(lt.get("color", [1, 1, 1])) > 1.0:
                problems.append("light '%s' was exported with a colour above 1 %s" % (lt.get("name"), lt["color"]))
        j.setdefault("asset", {})["extras"] = {"kingpin": {"map_sha256": scene["kp_map_sha256"], "units": "kingpin"}}
        by_name = {n.get("name"): n for n in j.get("nodes", []) if "mesh" in n}
        for pn, k in extras.items():
            n = by_name.get(pn)
            if n is None:
                problems.append("piece '%s' is not in the exported file (empty mesh?)" % pn)
                continue
            prims = j["meshes"][n["mesh"]]["primitives"]
            uv1 = ["TEXCOORD_1" in p["attributes"] for p in prims]
            if ("lightmap" in k) != any(uv1) or (any(uv1) and not all(uv1)):
                problems.append("piece '%s': the exporter wrote TEXCOORD_1 on %d of %d primitives (lightmap key: %s)" % (pn, sum(uv1), len(uv1), "lightmap" in k))
            for p in prims:
                for a in [a for a in p["attributes"] if a.startswith("_")]:
                    del p["attributes"][a]
            n["extras"] = {"kingpin": k}
            if pn in unlit_names:
                for p in prims:                  # `unlit` is a MATERIAL key (environment.md): the piece's materials carry it
                    if "material" in p:
                        j["materials"][p["material"]].setdefault("extras", {}).setdefault("kingpin", {})["unlit"] = True
            if pn in textures:
                # neutral copies: the material names the game texture (extras.kingpin.texture), so the engine uses the map's own image and world material
                for p in prims:
                    if "material" not in p:
                        continue
                    mk = j["materials"][p["material"]].setdefault("extras", {}).setdefault("kingpin", {})
                    if mk.get("texture", textures[pn]) != textures[pn]:
                        problems.append("material '%s' is used for textures %s and %s" % (j["materials"][p["material"]].get("name"), mk["texture"], textures[pn]))
                    mk["texture"] = textures[pn]
        for m in j.get("materials", []):
            if m.get("alphaMode") == "BLEND":
                problems.append("material '%s' exported as BLEND (refused on an overlay)" % m.get("name"))
    rewrite_glb(glb, fix)
    if problems:
        raise KPError("export problems: " + "; ".join(problems))
    nh = sum(len(k.get("hide_faces", [])) for k in extras.values())
    return {"glb": glb, "bytes": os.path.getsize(glb), "pieces": len(ps), "hidden_faces": nh, "unassigned": unassigned,
            "extras": extras, "out_dir": out_dir, "flat_factors": flat.count if flat is not None else 0}


# ======================================================================================================================= 5. neutral overlay
def _load_layout(scene):
    p = scene.get("kp_layout_path")
    if not p or not os.path.isfile(p):
        raise KPError("lightmap layout json not found (%s): the reference was exported without it" % p)
    with open(p) as f:
        return json.load(f), os.path.dirname(p)


def demo_origins(scene, frames):
    p = os.path.join(os.path.dirname(scene["kp_ref_path"]), "demo_camera.json")
    if not os.path.isfile(p):
        raise KPError("demo_camera.json not found next to the reference")
    with open(p) as f:
        d = json.load(f)
    fr = {int(x["demo_frame"]): x for x in d["frames"]} if isinstance(d.get("frames"), list) else {}
    out = []
    for n in frames:
        x = fr.get(n) or (d.get("shot_frames_INFERRED") or {}).get(str(n))
        if not x:
            raise KPError("demo frame %d is not in demo_camera.json" % n)
        out.append({"frame": n, "origin": np.array(x["origin"], float), "angles": x["angles"], "fov": x.get("fov", 90)})
    return out


def _frustum_hit(cam, centre, radius, far=4000.0):
    pitch, yaw = math.radians(cam["angles"][0]), math.radians(cam["angles"][1])
    f = np.array([math.cos(pitch) * math.cos(yaw), math.cos(pitch) * math.sin(yaw), -math.sin(pitch)])
    r = np.array([math.sin(yaw), -math.cos(yaw), 0.0])
    u = np.cross(r, f)
    hh = math.tan(math.radians(cam["fov"]) / 2)               # horizontal half-angle at 4:3
    hv = hh * 3.0 / 4.0
    v = centre - cam["origin"]
    x = v @ f
    if x < -radius or x > far + radius:
        return False
    return abs(v @ r) <= x * hh + radius * 1.5 and abs(v @ u) <= x * hv + radius * 1.5


def neutral_candidates(scene, frames=(2, 30), radius=1000.0, use_frustum=False):
    """reference world objects within `radius` units of the camera origins of the given demo frames (and, with use_frustum, also inside the view frustum)"""
    cams = demo_origins(scene, frames)
    out = []
    for o in ref_world_objects(scene):
        bb = np.array([o.matrix_world @ mathutils.Vector(c) for c in o.bound_box])
        mn, mx = bb.min(axis=0), bb.max(axis=0)
        ctr, rad = (mn + mx) / 2, np.linalg.norm(mx - mn) / 2
        hit = False
        for c in cams:
            gap = np.linalg.norm(np.maximum(np.maximum(mn - c["origin"], 0), c["origin"] - mx))
            if gap <= radius and (not use_frustum or _frustum_hit(c, ctr, rad)):
                hit = True
        if hit:
            out.append(o)
    return out


def make_neutral(scene, ref_objs, out_dir=None):
    """turn reference world objects into overlay pieces UNCHANGED (geometry, texture UV, lightmap UV = the 1999 UV) with the 1999 lightmap pages
    written as .hdr (all style slots), hide the faces they copy. Objects with passes the overlay cannot take over are skipped (EXCLUDED_FLAGS).
    -> report dict"""
    import bmesh
    need_reference(scene)
    layout, lmdir = _load_layout(scene)
    out_dir = os.path.abspath(out_dir or scene.get("kp_out_dir") or default_out_dir(scene))
    _forbid_install(out_dir)
    hdr_dir, _exr, rel = _lm_dirs(scene, out_dir)
    covl = get_coll(scene, COLL_OVL)
    faces_info = layout["faces"]
    skipped, made, nfaces = {}, [], 0
    page_cache = {}
    written = {}

    def page_hdr(slot, page):
        key = (slot, page)
        if key not in written:
            f = layout["files"].get("%d_%d" % (slot, page))
            if f is None:
                raise KPError("layout has no lightmap file for slot %d page %d" % (slot, page))
            rgb = read_png_rgb(os.path.join(os.path.dirname(lmdir), *f.split("/")))     # layout paths are relative to the reference folder
            if rgb.shape[0] != layout["page_size"] or rgb.shape[1] != layout["page_size"]:
                raise KPError("lightmap page %s is %dx%d, expected %d" % (f, rgb.shape[1], rgb.shape[0], layout["page_size"]))
            rp = "%s/lm_s%d_p%d.hdr" % (rel, slot, page)
            write_hdr(os.path.join(out_dir, *rp.split("/")), rgb.astype(np.float32))
            page_cache[key] = rgb
            written[key] = rp
        return written[key]

    for obj in sorted(ref_objs, key=lambda o: o.name):
        if not is_world_ref(obj):
            skipped.setdefault("not a world reference object", []).append(obj.name)
            continue
        k = plain(obj["kingpin"])
        flags = set((k.get("surface") or {}).get("flag_names", []))
        bad = flags & EXCLUDED_FLAGS
        if bad:
            skipped.setdefault("flags " + "+".join(sorted(bad)), []).append(obj.name)
            continue
        if k.get("lightmap_page") is None:
            skipped.setdefault("no lightmap page", []).append(obj.name)
            continue
        page = int(k["lightmap_page"])
        me = obj.data
        ids = poly_face_ids(me)
        groups = {}
        for pi, fid in enumerate(ids.tolist()):
            fi = faces_info.get(str(fid))
            if fi is None:
                raise KPError("face %d of '%s' is not in the lightmap layout" % (fid, obj.name))
            st = tuple(s for s in fi["styles"] if s != 255)
            if fi["page"] != page:
                raise KPError("face %d of '%s' is on lightmap page %d, the node says %d" % (fid, obj.name, fi["page"], page))
            groups.setdefault(st, []).append(pi)
        if any(m is not None and getattr(m, "surface_render_method", "") == "BLENDED" for m in me.materials):
            skipped.setdefault("blended material", []).append(obj.name)
            continue
        for gi, (st, plist) in enumerate(sorted(groups.items())):
            nm = obj.name + "_ov" + ("" if len(groups) == 1 else "_g%d" % gi)
            new_me = me.copy()
            new_me.name = nm
            if len(plist) < len(me.polygons):
                bm = bmesh.new()
                bm.from_mesh(new_me)
                keep = set(plist)
                bm.faces.ensure_lookup_table()
                bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in keep], context="FACES")
                bm.to_mesh(new_me)
                bm.free()
            new_me.update()
            for drop in ("kp_hidden", "kp_mat0"):
                a = new_me.attributes.get(drop)
                if a is not None:
                    new_me.attributes.remove(a)
            no = bpy.data.objects.new(nm, new_me)
            no.matrix_world = obj.matrix_world.copy()
            covl.objects.link(no)
            fids = sorted({int(ids[i]) for i in plist})
            styles = [{"style": int(s), "path": page_hdr(slot, page)} for slot, s in enumerate(st)]
            no["kp_hide_faces"] = fids
            no["kp_src"] = obj.name
            if k.get("texture"):
                no["kp_texture"] = k["texture"]     # the game texture the copy shows: exported as the material's extras.kingpin.texture
            no["kp_lm"] = {"path": styles[0]["path"], "fixed": True, "styles": styles}
            hide_faces(obj, plist, True)
            made.append(no)
            nfaces += len(fids)
    return {"pieces": [o.name for o in made], "faces": nfaces, "skipped": {k: len(v) for k, v in skipped.items()}, "skipped_names": skipped,
            "hdr_files": sorted(written.values()), "out_dir": out_dir}


# ======================================================================================================================= UI
class KP_OT_import_gltf(bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.import_gltf", "Import glTF at game scale", {"REGISTER", "UNDO"}
    bl_description = "Import a .glb with the unit scale at 1.0 (the importer divides by the unit scale: File > Import arrives 42x too big in this scene)"
    filepath: bpy.props.StringProperty(subtype="FILE_PATH")
    filter_glob: bpy.props.StringProperty(default="*.glb;*.gltf", options={"HIDDEN"})

    def invoke(self, context, event):
        context.window_manager.fileselect_add(self)
        return {"RUNNING_MODAL"}

    def execute(self, context):
        try:
            new = import_gltf_game_scale(self.filepath, context.scene)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, "imported %d objects at game scale" % len(new))
        return {"FINISHED"}


class KP_OT_open_reference(bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.open_reference", "Open reference", {"REGISTER", "UNDO"}
    filepath: bpy.props.StringProperty(subtype="FILE_PATH")
    filter_glob: bpy.props.StringProperty(default="*.glb", options={"HIDDEN"})

    def invoke(self, context, event):
        context.window_manager.fileselect_add(self)
        return {"RUNNING_MODAL"}

    def execute(self, context):
        try:
            r = open_reference(self.filepath, context.scene, context.scene.kp_game_dir or None)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, "%s: %d objects, %d world faces, %d demo frames" % (r["map"], r["objects"], r["world_faces"], r["demo_frames"]))
        return {"FINISHED"}


def _selected_ref_polys(context, objs):
    res = []
    for o in objs:
        if is_world_ref(o):
            res.append((o, [p.index for p in o.data.polygons if p.select]))
    return res


class _FaceOp:
    hidden = True

    def execute(self, context):
        was_edit = context.mode == "EDIT_MESH"
        objs = list(context.objects_in_mode_unique_data) if was_edit else list(context.selected_objects)
        try:
            if was_edit:
                bpy.ops.object.mode_set(mode="OBJECT")
            n = 0
            for o, idx in _selected_ref_polys(context, objs):
                n += hide_faces(o, idx, self.hidden)
                for i in idx:
                    o.data.polygons[i].select = False
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        finally:
            if was_edit:
                bpy.ops.object.mode_set(mode="EDIT")
        self.report({"INFO"}, "%d faces %s" % (n, "hidden" if self.hidden else "unhidden"))
        return {"FINISHED"}


class KP_OT_hide_faces(_FaceOp, bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.hide_faces", "Hide selected faces", {"REGISTER", "UNDO"}


class KP_OT_unhide_faces(_FaceOp, bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.unhide_faces", "Unhide selected faces", {"REGISTER", "UNDO"}
    hidden = False


class KP_OT_summary(bpy.types.Operator):
    bl_idname, bl_label = "kp.summary", "Count hidden faces"

    def execute(self, context):
        try:
            hidden, marked, deleted = hidden_face_state(context.scene)
            a, un = assign_hidden(context.scene, hidden, marked)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, "%d faces hidden (%d marked, %d deleted); %d unassigned; per piece: %s" % (
            len(hidden), len(marked), len(deleted), len(un), ", ".join("%s %d" % (k, len(v)) for k, v in a.items())))
        return {"FINISHED"}


class KP_OT_bake(bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.bake", "Bake lightmaps", {"REGISTER"}
    bl_description = ("Cycles diffuse bake (direct + indirect, colour off), one lightmap per piece in KP Overlay (script: kp.bake_all(atlas=True, denoise=True) for shared pages "
                      "and OpenImageDenoise). Refuses Array / Mirror pieces and an all-black result; warns about metallic materials and enclosed lights")

    def execute(self, context):
        s = context.scene
        try:
            r = bake_all(s, s.kp_out_dir or None, texel=s.kp_texel, max_size=s.kp_lm_max, samples=s.kp_samples, ref_lights=s.kp_ref_lights)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        for w in [w for b in r for w in b["warnings"]]:
            self.report({"WARNING"}, w)
        self.report({"INFO"}, "baked %d pieces" % len(r))
        return {"FINISHED"}


class KP_OT_export(bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.export_overlay", "Export overlay", {"REGISTER"}

    def execute(self, context):
        s = context.scene
        try:
            r = export_overlay(s, s.kp_out_dir or None)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, "%s: %d pieces, %d hidden faces, %d bytes" % (r["glb"], r["pieces"], r["hidden_faces"], r["bytes"]))
        return {"FINISHED"}


class KP_OT_neutral(bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.neutral", "Neutral overlay from selected", {"REGISTER", "UNDO"}

    def execute(self, context):
        try:
            r = make_neutral(context.scene, context.selected_objects, context.scene.kp_out_dir or None)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, "%d pieces, %d faces, skipped %s" % (len(r["pieces"]), r["faces"], r["skipped"]))
        return {"FINISHED"}


class KP_OT_select_neutral(bpy.types.Operator):
    bl_idname, bl_label, bl_options = "kp.select_neutral", "Select nodes near demo frames", {"REGISTER", "UNDO"}

    def execute(self, context):
        s = context.scene
        try:
            objs = neutral_candidates(s, (2, 30), s.kp_neutral_radius)
        except KPError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        for o in context.view_layer.objects:
            o.select_set(False)
        for o in objs:
            o.select_set(True)
        self.report({"INFO"}, "%d reference objects selected" % len(objs))
        return {"FINISHED"}


class VIEW3D_PT_kp_overlay(bpy.types.Panel):
    bl_label, bl_idname = "Kingpin map overlay", "VIEW3D_PT_kp_overlay"
    bl_space_type, bl_region_type, bl_category = "VIEW_3D", "UI", "Kingpin"

    def draw(self, context):
        s, l = context.scene, self.layout
        b = l.box()
        b.label(text="Reference: %s" % (s.get("kp_map") or "(none)"))
        b.prop(s, "kp_game_dir")
        b.operator("kp.open_reference")
        b.operator("kp.import_gltf")
        w = unit_scale_warning(s)
        if w:
            b.label(text="Unit scale %.5f: File > Import is %.0fx too big" % (s.unit_settings.scale_length, 1.0 / s.unit_settings.scale_length), icon="ERROR")
        b = l.box()
        b.label(text="Replace faces")
        b.operator("kp.hide_faces")
        b.operator("kp.unhide_faces")
        b.operator("kp.summary")
        b = l.box()
        b.label(text="Lightmaps (Cycles)")
        b.prop(s, "kp_texel")
        b.prop(s, "kp_lm_max")
        b.prop(s, "kp_samples")
        b.prop(s, "kp_ref_lights")
        b.operator("kp.bake")
        b = l.box()
        b.label(text="Export")
        b.prop(s, "kp_out_dir")
        b.operator("kp.export_overlay")
        b = l.box()
        b.label(text="Neutral overlay (phase 1 gate)")
        b.prop(s, "kp_neutral_radius")
        b.operator("kp.select_neutral")
        b.operator("kp.neutral")


CLASSES = (KP_OT_import_gltf, KP_OT_open_reference, KP_OT_hide_faces, KP_OT_unhide_faces, KP_OT_summary, KP_OT_bake, KP_OT_export, KP_OT_neutral,
           KP_OT_select_neutral, VIEW3D_PT_kp_overlay)

SCENE_PROPS = {
    "kp_game_dir": bpy.props.StringProperty(name="Game dir (optional, verifies the map hash)", subtype="DIR_PATH"),
    "kp_out_dir": bpy.props.StringProperty(name="Output (staging) folder", subtype="DIR_PATH",
                                           description="Holds maps/NAME.overlay.glb; empty = <environment>/staging. Never an install"),
    "kp_texel": bpy.props.FloatProperty(name="Units per lightmap texel", default=16.0, min=0.5, description="1999 lightmaps: 16"),
    "kp_lm_max": bpy.props.IntProperty(name="Max lightmap size", default=1024, min=16, max=8192),
    "kp_samples": bpy.props.IntProperty(name="Bake samples", default=32, min=1),
    "kp_ref_lights": bpy.props.BoolProperty(name="Bake with the reference lights", default=False,
                                            description="Off: only the lamps in KP Lights (the reference lights are provisional)"),
    "kp_neutral_radius": bpy.props.FloatProperty(name="Radius around demo frames 2 and 30", default=1000.0, min=1.0),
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
    register()
