"""corpus.py EXE [--show] [CASE...]: the kpvalidate test corpus. Every file is generated here from scratch (tiny synthetic originals and
replacements; nothing comes from game data). One case per rejection or warning rule: a mod folder with a few files, the arguments, the
exit code, and the findings it must print (exactly these lines, no others, each as `file:line: severity: text-fragment`; file relative to
the case's mod folder). --show prints what a case produced instead of checking (to write a new expectation).
Standard library only; the JPEG cases need Pillow and are skipped (and counted as skipped) without it.

A case marked `pending="why"` states a rule that kpvalidate does not implement yet (the format is documented first, design 18.6). It runs like any case:
while it does not match its expectation it is counted as pending and the run stays green; the moment it matches, the run FAILS with "now passes: remove
pending", so a mark never outlives the feature."""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import synth  # noqa: E402
import synthaudio  # noqa: E402
import synthmap  # noqa: E402

Glb = synth.Glb
try:
    from PIL import Image
    import io

    def jpeg(w=4, h=4):
        b = io.BytesIO()
        Image.new("RGB", (w, h), (200, 100, 50)).save(b, "JPEG")
        return b.getvalue()
except ImportError:
    jpeg = None

TXT = lambda s: s.encode()
T = "models/t/"

# the "retail install": a synthetic original per kind
GAME = {
    "models/t/one.md2": synth.md2(),
    "models/t/two.mdx": synth.mdx(),
    "models/t/three.md2": synth.md2(),
    "models/t/five.md2": synth.md2(num_frames=5),
    "models/t/twof.md2": synth.md2(num_frames=2),
    "models/t/gun.mdx": synth.mdx(num_frames=6, num_objects=1, emitters=[(2, 102, [4])]),     # design 24.3: one sfx entry (the flash) on frame 4
    "textures/t/a.tga": synth.tga(8, 8, False),
    "textures/t/al.tga": synth.tga(8, 8, True),
    "textures/t/s.tga": synth.tga(16, 8, False),
    "sprites/fire.tga": synth.tga(4, 4, True),
    "sound/t/a.wav": synthaudio.wav(synthaudio.tone(0.05, 22050, 440, 0.5, 1)),
    "maps/t_ovl.bsp": synthmap.bsp(),                                                       # a tiny map: floor, wall, sky (synthmap.py)
}


def glb_ok():
    g = Glb()
    g.mesh_node([g.prim()])
    return g.bytes()


def case_glb(build, model="one.md2"):
    g = Glb()
    build(g)
    return g.bytes()


CASES = []


def case(name, files, expect, exit_code=None, args=(), skip=None, pending=None):
    CASES.append((name, files, list(args), expect, exit_code, skip, pending))


def glbcase(name, build, expect, model="one", args=(), exit_code=None, extra=None):
    files = {T + model + ".glb": case_glb(build)}
    if extra:
        files.update(extra)
    case(name, files, expect, exit_code, args)


G = T + "one.glb"
G2 = T + "two.glb"

# ---------------------------------------------------------------------------------------------------------------- glTF
glbcase("glb-ok", lambda g: g.mesh_node([g.prim()]), [], exit_code=0)


def mats65(g):
    for i in range(65):
        g.material("m%d" % i)
    g.mesh_node([g.prim(0)])


glbcase("glb-65-materials", mats65, [(G, 0, "error", "65 materials")])


def clips(n):
    def f(g):
        g.skeleton(n)
        g.mesh_node([g.prim(skinned=True)], skin=0)
    return f


glbcase("glb-65-clips", clips(65), [(G, 0, "error", "65")])
glbcase("glb-64-clips", clips(64), [], exit_code=0)
glbcase("glb-subobject-missing", lambda g: g.mesh_node([g.prim(), g.prim()]), [(G2, 0, "error", "sub-object")], model="two")


def sub_named(g):
    a = g.material("arm")
    b = g.material("gun")
    g.mesh_node([g.prim(a), g.prim(b)])


glbcase("glb-subobject-missing-named", sub_named, [(G2, 0, "error", "arm")], model="two")
glbcase("glb-subobject-prim-extras", lambda g: g.mesh_node([g.prim(extras={"kingpin": {"subobject": 0}}), g.prim(extras={"kingpin": {"subobject": 1}})]), [], model="two", exit_code=0)


def sub_mat(g):
    a = g.material("arm", extras={"kingpin": {"subobject": 0}})
    b = g.material("gun", extras={"kingpin": {"subobject": 1}})
    g.mesh_node([g.prim(a), g.prim(b)])


glbcase("glb-subobject-material-extras", sub_mat, [], model="two", exit_code=0)


def sub_name(g):
    a = g.material("arm.sub0")
    b = g.material("gun.sub1.001")
    g.mesh_node([g.prim(a), g.prim(b)])


glbcase("glb-subobject-material-name", sub_name, [], model="two", exit_code=0)
glbcase("glb-subobject-flat-key", lambda g: g.mesh_node([g.prim(extras={"kingpin_subobject": 0}), g.prim(extras={"kingpin_subobject": 1})]),
        [(G2, 0, "warning", "deprecated")], model="two", exit_code=0)
glbcase("glb-subobject-out-of-range", lambda g: g.mesh_node([g.prim(extras={"kingpin": {"subobject": 99}}), g.prim(extras={"kingpin": {"subobject": 1}})]),
        [(G2, 0, "error", "99")], model="two")


def ignored(g):
    # what is still not drawn (design 20.1): an extension the loader does not implement (a second mesh node is drawn since design 20.3; normal
    # and occlusion maps are drawn with shading = pbr since design 22: the pbr-* cases)
    im = g.image(synth.png())
    t = g.texture(im, sampler=None)
    m = g.material("fancy", pbrMetallicRoughness={"baseColorTexture": {"index": t}})
    g.j["extensionsUsed"] = ["KHR_materials_clearcoat"]
    g.mesh_node([g.prim(m)])


IGN = [(G, 0, "warning", "KHR_materials_clearcoat")]
glbcase("glb-ignored-features", ignored, IGN, exit_code=0)
glbcase("glb-ignored-features-strict", ignored, [(f, l, "error", m) for f, l, s, m in IGN], args=["--strict"], exit_code=2)


# ---- normal maps and pbr materials (design 22): one case per rule of the format section
NRM_OK = synth.png_px(4, 4, [(128, 128, 255, 255)] * 16)                     # flat, +Z
NRM_GREY = synth.png_px(4, 4, [(200, 200, 200, 255)] * 16)                   # a height map
NRM_LOWB = synth.png_px(4, 4, [(128, 128, 100, 255)] * 16)                   # blue below one half
NRM_SHORT = synth.png_px(4, 4, [(128, 128, 160, 255)] * 16)                  # vectors of length 0.25
MR_OK = synth.png_px(4, 4, [(255, 160, 40, 255)] * 16)                       # R AO, G roughness, B metallic
MR_ONE = synth.png_px(4, 4, [(255, 128, 128, 255)] * 16)                     # G = B everywhere
PBR = {"kingpin": {"shading": "pbr"}}


def pbr(extras=PBR, normal=None, occlusion=None, mr=None, base=True, nkw=None, okw=None, emissive=False, prim=None, node_extras=None):
    def f(g):
        kw = {}
        pm = {}
        if base:
            pm["baseColorTexture"] = {"index": g.texture(g.image(synth.png(), name="base"))}
        if mr is not None:
            pm["metallicRoughnessTexture"] = {"index": g.texture(g.image(mr, name="mr"))}
        kw["pbrMetallicRoughness"] = pm
        if normal is not None:
            kw["normalTexture"] = dict({"index": g.texture(g.image(normal, name="nrm"))}, **(nkw or {}))
        if occlusion is not None:
            kw["occlusionTexture"] = dict({"index": g.texture(g.image(occlusion, name="occ"))}, **(okw or {}))
        if emissive:
            kw["emissiveTexture"] = {"index": g.texture(g.image(synth.png(), name="em"))}
            kw["emissiveFactor"] = [1, 1, 1]
        if extras is not None:
            kw["extras"] = extras
        m = g.material("steel", **kw)
        p = g.prim(m)
        if prim:
            prim(g, p)
        g.mesh_node([p], extras=node_extras)
    return f


NOTE_BASE = (G, 0, "note", "material 'steel' (shading = pbr): base colour = the glTF baseColorTexture; sRGB, vid_gamma applies, intensity does not")
NOTE_NRM = (G, 0, "note", "the normal map is read as OpenGL / +Y up")
NOTE_MIKK = (G, 0, "note", "tangents generated with MikkTSpace (export TANGENT for exact agreement with the bake)")
P1 = T + "one.md2.props"
glbcase("pbr-ok", pbr(normal=NRM_OK, mr=MR_OK, emissive=True), [NOTE_BASE, NOTE_NRM, NOTE_MIKK], exit_code=0)
glbcase("pbr-ok-strict", pbr(normal=NRM_OK, mr=MR_OK), [NOTE_BASE, NOTE_NRM, NOTE_MIKK], args=["--strict"], exit_code=0)
glbcase("pbr-ok-factor-only", pbr(base=False), [(G, 0, "note", "base colour = the baseColorFactor alone")], exit_code=0)
glbcase("pbr-via-props", pbr(extras=None, normal=NRM_OK), [NOTE_BASE, NOTE_NRM, NOTE_MIKK], exit_code=0, extra={P1: TXT("shading = pbr\n")})
glbcase("pbr-via-props-block", pbr(extras=None, normal=NRM_OK), [NOTE_BASE, NOTE_NRM, NOTE_MIKK], exit_code=0, extra={P1: TXT("material steel:\n  shading = pbr\n")})
glbcase("pbr-props-retail-wins", pbr(normal=NRM_OK), [(G, 0, "error", "its normalTexture needs shading = pbr")], extra={P1: TXT("shading = retail\n")})
glbcase("pbr-shading-unknown", pbr(extras={"kingpin": {"shading": "fancy"}}), [(G, 0, "error", "extras.kingpin.shading is \"fancy\": the values are \"retail\" and \"pbr\"")])
glbcase("pbr-shading-not-string", pbr(extras={"kingpin": {"shading": 1}}), [(G, 0, "error", "extras.kingpin.shading must be a string")])
glbcase("pbr-shading-not-material", pbr(extras=None, node_extras=PBR), [(G, 0, "error", "node 'm': extras.kingpin.shading belongs on a material")])
case("pbr-props-shading-unknown", {P1: TXT("shading = shiny\n")}, [(P1, 1, "error", "expected 'retail' or 'pbr'")])
case("pbr-props-original", {P1: TXT("shading = pbr\n")}, [(P1, 1, "error", "shading = pbr needs a glTF model")])
glbcase("pbr-normal-without-key", pbr(extras=None, normal=NRM_OK),
        [(G, 0, "error", "material 'steel': its normalTexture needs shading = pbr: set extras.kingpin.shading to \"pbr\" on the material (or `shading = pbr` in models/t/one.md2.props), or remove the map")])
glbcase("pbr-occlusion-without-key", pbr(extras=None, occlusion=MR_OK), [(G, 0, "error", "its occlusionTexture needs shading = pbr")])
glbcase("pbr-skin-engine", pbr(), [(G, 0, "error", "skin = engine cannot be drawn with shading = pbr")], extra={P1: TXT("skin = engine\n")})
glbcase("pbr-reflection", pbr(), [(G, 0, "error", "reflection is not drawn with shading = pbr")], extra={P1: TXT("reflection = textures/t/a.tga\n")})
glbcase("pbr-reflection-none", pbr(), [NOTE_BASE], exit_code=0, extra={P1: TXT("reflection = none\n")})
glbcase("pbr-specular", pbr(), [(G, 0, "error", "`specular` belongs to the retail highlight")], extra={P1: TXT("specular = 1\n")})
glbcase("pbr-specular-floor", pbr(), [(G, 0, "error", "`specular floor` belongs to the retail highlight")], extra={P1: TXT("specular floor = 0.3\n")})
glbcase("pbr-env-gain", pbr(), [(G, 0, "error", "`env gain` belongs to the retail highlight")], extra={P1: TXT("env gain = 1\n")})
glbcase("pbr-texture-scale", pbr(), [(G, 0, "error", "the .props of textures/t/a.tga sets texture scale")],
        extra={P1: TXT("skin = textures/t/a.tga\n"), "textures/t/a.tga.props": TXT("texture scale = gamma\n")})
glbcase("pbr-skin-path-missing", pbr(), [(G, 0, "error", "skin textures/t/nothere.tga: no such file"), (G, 0, "note", "base colour textures/t/nothere.tga")],
        extra={P1: TXT("skin = textures/t/nothere.tga\n")})
glbcase("pbr-vertex3", pbr(), [(G, 0, "error", "`lighting directional = vertex3` with a pbr material"), NOTE_BASE], extra={P1: TXT("lighting directional = vertex3\n")})
glbcase("pbr-directional-retail", pbr(), [NOTE_BASE], exit_code=0, extra={P1: TXT("lighting directional = retail\n")})


def bad_normal(g, p):
    p["attributes"]["NORMAL"] = g.accessor(struct.pack("<3f", 0, 0, 1) * 3 + struct.pack("<3f", 0, 0, 0.5), 5126, 4, "VEC3")


glbcase("pbr-normal-not-unit", pbr(prim=bad_normal), [(G, 0, "error", "1 NORMAL value(s) are zero, not finite or not of unit length (1 +- 0.01), first: vertex 3 (0, 0, 0.5)"), NOTE_BASE])
glbcase("pbr-normal-not-unit-retail", pbr(extras=None, prim=bad_normal), [], exit_code=0)
glbcase("pbr-nrm-rotation", pbr(normal=NRM_OK, nkw={"extensions": {"KHR_texture_transform": {"rotation": 0.5}}}),
        [(G, 0, "error", "KHR_texture_transform on the normalTexture may only offset and scale")])
glbcase("pbr-nrm-mirror", pbr(normal=NRM_OK, nkw={"extensions": {"KHR_texture_transform": {"scale": [-1, 1]}}}),
        [(G, 0, "error", "KHR_texture_transform on the normalTexture may only offset and scale")])
glbcase("pbr-nrm-offset-scale", pbr(normal=NRM_OK, nkw={"extensions": {"KHR_texture_transform": {"offset": [0.5, 0], "scale": [2, 3]}}}), [NOTE_BASE, NOTE_NRM, NOTE_MIKK], exit_code=0)
glbcase("pbr-occlusion-strength", pbr(occlusion=MR_OK, okw={"strength": 1.5}), [(G, 0, "error", "occlusionTexture.strength must be 0 to 1")])
glbcase("pbr-nrm-scale-absurd", pbr(normal=NRM_OK, nkw={"scale": 1e30}), [(G, 0, "error", "normalTexture.scale is not finite (or absurdly large)")])
glbcase("pbr-nrm-texcoord", pbr(normal=NRM_OK, nkw={"texCoord": 1}, prim=lambda g, p: p["attributes"].__setitem__("TEXCOORD_1", p["attributes"]["TEXCOORD_0"])),
        [(G, 0, "error", "one set")])
glbcase("pbr-nrm-texcoord-missing", pbr(base=False, normal=NRM_OK, nkw={"texCoord": 1}), [(G, 0, "error", "does not have")])
glbcase("pbr-nrm-grey", pbr(normal=NRM_GREY), [(G, 0, "error", "normalTexture: every texel is grey (R = G = B): a height map"), NOTE_BASE, NOTE_NRM, NOTE_MIKK])
glbcase("pbr-nrm-blue", pbr(normal=NRM_LOWB), [(G, 0, "error", "normalTexture: 100.0 % of the texels have blue below 128"), NOTE_BASE, NOTE_NRM, NOTE_MIKK])
glbcase("pbr-nrm-length", pbr(normal=NRM_SHORT), [(G, 0, "error", "normalTexture: 100.0 % of the texels are vectors whose length is outside 1 +- 0.25"), NOTE_BASE, NOTE_NRM, NOTE_MIKK])
glbcase("pbr-nrm-not-png", pbr(normal=b"GIF89a....."), [(G, 0, "error", "material 'steel': an image does not decode"), NOTE_BASE, NOTE_NRM, NOTE_MIKK])
glbcase("pbr-mr-single", pbr(mr=MR_ONE), [(G, 0, "warning", "G = B in every texel: a single-channel map?"), NOTE_BASE], exit_code=0)
glbcase("pbr-mr-single-strict", pbr(mr=MR_ONE), [(G, 0, "warning", "G = B in every texel: a single-channel map?"), NOTE_BASE], args=["--strict"], exit_code=1)


def zero_uv(g, p):
    p["attributes"]["TEXCOORD_0"] = g.accessor(struct.pack("<2f", 0, 0) * 4, 5126, 4, "VEC2")


glbcase("pbr-zero-uv", pbr(normal=NRM_OK, prim=zero_uv), [(G, 0, "warning", "2 triangle(s) under a normal map have zero texture coordinate area"), NOTE_BASE, NOTE_NRM, NOTE_MIKK], exit_code=0)


def color0(g, p):
    p["attributes"]["COLOR_0"] = g.accessor(struct.pack("<4f", 1, 0, 0, 1) * 4, 5126, 4, "VEC4")


glbcase("glb-color0", lambda g: g.mesh_node([color0(g, g.j.setdefault("_p", g.prim())) or g.j.pop("_p")]),
        [(G, 0, "warning", "COLOR_0 (vertex colours) on 1 primitive(s): not drawn")], exit_code=0)


# ---- tangents (design 22.3): the file's TANGENT, the generated ones, the split, morph-target TANGENT deltas
def tangent(vals=None, comp=5126, typ="VEC4", count=4):
    def f(g, p):
        if vals is None:
            data = struct.pack("<4f", 1, 0, 0, 1) * count
        else:
            data = b"".join(struct.pack("<4f", *t) for t in vals)
        if typ == "VEC3":
            data = struct.pack("<3f", 1, 0, 0) * count
        p["attributes"]["TANGENT"] = g.accessor(data, comp, count, typ)
    return f


glbcase("pbr-tangent-ok", pbr(normal=NRM_OK, prim=tangent()), [NOTE_BASE, NOTE_NRM], exit_code=0)
glbcase("pbr-tangent-vec3", pbr(normal=NRM_OK, prim=tangent(typ="VEC3")), [(G, 0, "error", "node 'm': TANGENT is not VEC4 float")])
glbcase("pbr-tangent-count", pbr(normal=NRM_OK, prim=tangent(count=3)), [(G, 0, "error", "glTF validation: invalid glTF")])  # (cgltf_validate: attribute counts differ)
glbcase("pbr-tangent-nan", pbr(normal=NRM_OK, prim=tangent([(1, 0, 0, 1)] * 3 + [(float("nan"), 0, 0, 1)])), [(G, 0, "error", "TANGENT of vertex 3 is not finite")])
glbcase("pbr-tangent-length", pbr(normal=NRM_OK, prim=tangent([(1, 0, 0, 1)] * 3 + [(0.5, 0, 0, 1)])), [(G, 0, "error", "TANGENT of vertex 3 has an xyz length of 0.5")])
glbcase("pbr-tangent-w", pbr(normal=NRM_OK, prim=tangent([(1, 0, 0, 1)] * 3 + [(1, 0, 0, 0.5)])), [(G, 0, "error", "TANGENT of vertex 3 has w = 0.5")])
glbcase("pbr-tangent-signs", pbr(normal=NRM_OK, prim=tangent([(1, 0, 0, 1)] * 3 + [(1, 0, 0, -1)])), [(G, 0, "error", "of one triangle have different handedness (w)")])
# retail materials never read TANGENT: a bad one loads as before
glbcase("pbr-tangent-retail-unread", lambda g: g.mesh_node([(lambda p: (tangent(typ="VEC3")(g, p), p)[1])(g.prim())]), [], exit_code=0)


def mirrored_uv(g, p):
    # two triangles sharing the edge 0-2, the second with its u mirrored: the shared vertices get two tangents (+X, -X) and are split
    p["attributes"]["TEXCOORD_0"] = g.accessor(b"".join(struct.pack("<2f", s, t) for s, t in [(0, 0), (1, 0), (0, 1), (1, 1)]), 5126, 4, "VEC2")


glbcase("pbr-tangent-split", pbr(normal=NRM_OK, prim=mirrored_uv),
        [NOTE_BASE, NOTE_NRM, (G, 0, "note", "tangents generated with MikkTSpace, 2 vertices split where the tangents of one vertex differ")], exit_code=0)


def big_split(g, p):
    # a strip of 10000 columns whose quads alternate their u direction: every inner vertex splits, 39996 render vertices (the limit is 32768)
    C = 10000
    pos = [(x * 0.01, y, 0) for x in range(C) for y in (0, 1)]
    uv = [(x % 2, y) for x in range(C) for y in (0, 1)]
    idx = []
    for x in range(C - 1):
        a, b, c, d = 2 * x, 2 * x + 2, 2 * x + 3, 2 * x + 1
        idx += [a, b, c, a, c, d]
    p["attributes"]["POSITION"] = g.accessor(b"".join(struct.pack("<3f", *v) for v in pos), 5126, len(pos), "VEC3", [0, 0, 0], [(C - 1) * 0.01, 1, 0])
    p["attributes"]["NORMAL"] = g.accessor(struct.pack("<3f", 0, 0, 1) * len(pos), 5126, len(pos), "VEC3")
    p["attributes"]["TEXCOORD_0"] = g.accessor(b"".join(struct.pack("<2f", *t) for t in uv), 5126, len(uv), "VEC2")
    p["indices"] = g.accessor(struct.pack("<%dH" % len(idx), *idx), 5123, len(idx), "SCALAR")


glbcase("pbr-tangent-split-limit", pbr(normal=NRM_OK, prim=big_split), [(G, 0, "error", "39996 render vertices after the tangent split (19996 added")])


def morph_tangent(normal_delta=True, tangent_delta=None):
    def f(g, p):
        t = {"POSITION": g.accessor(struct.pack("<3f", 0, 0, 0) * 4, 5126, 4, "VEC3", [0, 0, 0], [0, 0, 0])}
        if normal_delta:
            t["NORMAL"] = g.accessor(struct.pack("<3f", 0, 0, 0) * 4, 5126, 4, "VEC3")
        if tangent_delta == "ok":
            t["TANGENT"] = g.accessor(struct.pack("<3f", 0, 0, 0) * 4, 5126, 4, "VEC3")
        elif tangent_delta == "vec4":
            t["TANGENT"] = g.accessor(struct.pack("<4f", 0, 0, 0, 0) * 4, 5126, 4, "VEC4")
        elif tangent_delta == "count":
            t["TANGENT"] = g.accessor(struct.pack("<3f", 0, 0, 0) * 3, 5126, 3, "VEC3")
        p["targets"] = [t]
    return f


glbcase("pbr-morph-no-tangent-deltas", pbr(normal=NRM_OK, prim=morph_tangent()),
        [NOTE_BASE, NOTE_NRM, NOTE_MIKK, (G, 0, "warning", "morph targets move the normals but carry no TANGENT deltas")], exit_code=0)
glbcase("pbr-morph-tangent-deltas", pbr(normal=NRM_OK, prim=lambda g, p: (tangent()(g, p), morph_tangent(tangent_delta="ok")(g, p))), [NOTE_BASE, NOTE_NRM], exit_code=0)
# design 22.8: deltas without the primitive's own TANGENT (the Khronos glTF-Validator: MESH_PRIMITIVE_MORPH_TARGET_NO_BASE_ACCESSOR)
glbcase("pbr-morph-tangent-deltas-no-base", pbr(normal=NRM_OK, prim=morph_tangent(tangent_delta="ok")),
        [(G, 0, "error", "morph target 0 has TANGENT deltas but the primitive has no TANGENT")])
glbcase("pbr-morph-tangent-vec4", pbr(normal=NRM_OK, prim=lambda g, p: (tangent()(g, p), morph_tangent(tangent_delta="vec4")(g, p))), [(G, 0, "error", "morph target 0: TANGENT is not VEC3 float")])
glbcase("pbr-morph-tangent-count", pbr(normal=NRM_OK, prim=morph_tangent(tangent_delta="count")), [(G, 0, "error", "glTF validation: invalid glTF")])  # (cgltf_validate)


# ---- material conformance (design 20.1): what is now drawn loads without an announcement
def supported(g):
    im = g.image(synth.png())
    g.j["samplers"] = [{"magFilter": 9728, "minFilter": 9728, "wrapS": 33071, "wrapT": 33648}]
    t = g.texture(im, sampler=0)
    m = g.material("fancy", pbrMetallicRoughness={"baseColorTexture": {"index": t, "extensions": {"KHR_texture_transform": {"offset": [0.5, 0], "rotation": 0.3, "scale": [2, 2]}}}},
                   emissiveTexture={"index": t}, emissiveFactor=[1, 0.5, 0], doubleSided=True, extensions={"KHR_materials_emissive_strength": {"emissiveStrength": 3.0}})
    g.j["extensionsUsed"] = ["KHR_texture_transform", "KHR_materials_emissive_strength"]
    g.j["extensionsRequired"] = ["KHR_texture_transform"]
    g.mesh_node([g.prim(m)])


glbcase("glb-material-supported", supported, [], exit_code=0)
glbcase("glb-material-supported-strict", supported, [], args=["--strict"], exit_code=0)


def factor(g):
    m = g.material("tint", pbrMetallicRoughness={"baseColorFactor": [0.5, 0.4, 0.3, 1]})
    g.mesh_node([g.prim(m)])


# the original (one.md2) has a skin: the glTF base colour is not what is drawn unless the model's .props says skin = embedded
glbcase("glb-basecolorfactor-not-drawn", factor, [(G, 0, "warning", "baseColorFactor (0.5, 0.4, 0.3, 1) is not drawn")], exit_code=0)
glbcase("glb-basecolorfactor-path", factor, [(G, 0, "warning", "skin = PATH image replaces")], exit_code=0,
        extra={T + "one.md2.props": TXT("skin = textures/t/a.tga\n")})
glbcase("glb-basecolorfactor-embedded", factor, [(G, 0, "note", "1999 colour path")], exit_code=0,
        extra={T + "one.md2.props": TXT("skin = embedded\n")})


def tc(set_base, set_emis=None, prim_sets=1):
    def f(g):
        im = g.image(synth.png())
        t = g.texture(im)
        kw = {}
        if set_emis is not None:
            kw["emissiveTexture"] = {"index": t, "texCoord": set_emis}
            kw["emissiveFactor"] = [1, 1, 1]
        m = g.material("uv", pbrMetallicRoughness={"baseColorTexture": {"index": t, "texCoord": set_base}}, **kw)
        p = g.prim(m)
        for k in range(1, prim_sets):
            p["attributes"]["TEXCOORD_%d" % k] = p["attributes"]["TEXCOORD_0"]
        g.mesh_node([p])
    return f


glbcase("glb-texcoord-1", tc(1, None, 2), [], exit_code=0)
glbcase("glb-texcoord-1-missing", tc(1), [(G, 0, "error", "does not have")])
glbcase("glb-texcoord-2", tc(2, None, 3), [(G, 0, "error", "only TEXCOORD_0 and TEXCOORD_1")])
glbcase("glb-texcoord-mixed", tc(0, 1, 2), [(G, 0, "error", "one set")])


def ext_required(name):
    def f(g):
        g.j["extensionsUsed"] = [name]
        g.j["extensionsRequired"] = [name]
        g.mesh_node([g.prim()])
    return f


glbcase("glb-extension-required-unknown", ext_required("KHR_materials_clearcoat"), [(G, 0, "error", "required extension KHR_materials_clearcoat")])
glbcase("glb-extension-required-supported", ext_required("KHR_materials_emissive_strength"), [], exit_code=0)


def bad_values(kind):
    def f(g):
        if kind == "strength":
            m = g.material("e", emissiveFactor=[1, 1, 1], extensions={"KHR_materials_emissive_strength": {"emissiveStrength": -1.0}})
        elif kind == "emissive":
            m = g.material("e", emissiveFactor=[2, 0, 0])
        else:
            m = g.material("b", pbrMetallicRoughness={"baseColorFactor": [1.5, 1, 1, 1]})
        g.mesh_node([g.prim(m)])
    return f


glbcase("glb-emissive-strength-negative", bad_values("strength"), [(G, 0, "error", "emissive_strength")])
glbcase("glb-emissivefactor-range", bad_values("emissive"), [(G, 0, "error", "emissiveFactor must be 0 to 1")])
glbcase("glb-basecolorfactor-range", bad_values("base"), [(G, 0, "error", "baseColorFactor must be 0 to 1")])


# ---- morph targets driven by the weights animation (design 20.2)
def morph(ntargets, keys=None, interp="LINEAR", extras=None, bad_count=False, clip="bend"):
    def f(g):
        p = g.prim()
        p["targets"] = [{"POSITION": g.accessor(struct.pack("<12f", *([0.0] * 12)), 5126, 4, "VEC3", [0, 0, 0], [0, 0, 0])} for _ in range(ntargets)]
        n = g.mesh_node([p], extras=extras)
        if keys is not None:
            times = [0.1 * k for k in range(len(keys))]
            flat = [x for row in keys for x in row]
            if bad_count:
                flat = flat[:-1]
            ti = g.accessor(struct.pack("<%df" % len(times), *times), 5126, len(times), "SCALAR", [times[0]], [times[-1]])
            wo = g.accessor(struct.pack("<%df" % len(flat), *flat), 5126, len(flat), "SCALAR")
            g.j["animations"] = [{"name": clip, "samplers": [{"input": ti, "output": wo, "interpolation": interp}],
                                  "channels": [{"sampler": 0, "target": {"node": n, "path": "weights"}}]}]
    return f


F5 = T + "five.glb"
F2 = T + "twof.glb"
glbcase("glb-morph-weights-animation", morph(2, [[0, 0], [1, 0], [0, 1], [0.5, 0.5], [1, 1]]), [], model="five", exit_code=0)
glbcase("glb-morph-weights-cubic", morph(2, [[0, 0, 0, 0, 0, 0], [0, 1, 0, 0, 0, 0]], "CUBICSPLINE"), [], model="five", exit_code=0)
glbcase("glb-morph-one-hot", morph(2, [[1, 0], [0, 1]]), [], model="twof", exit_code=0)
glbcase("glb-morph-ambiguous", morph(2, [[0, 0], [0.5, 0.5]]), [(F2, 0, "error", "extras.kingpin.morph")], model="twof")
glbcase("glb-morph-explicit-animation", morph(2, [[0, 0], [0.5, 0.5]], extras={"kingpin": {"morph": "animation"}}), [], model="twof", exit_code=0)
glbcase("glb-morph-explicit-frames", morph(2, [[0, 0], [0.5, 0.5]], extras={"kingpin": {"morph": "frames"}}), [], model="twof", exit_code=0)
glbcase("glb-morph-bad-key", morph(2, extras={"kingpin": {"morph": "sideways"}}), [(F2, 0, "error", "morph must be")], model="twof")
glbcase("glb-morph-weights-count", morph(2, [[0, 0], [1, 0], [0, 1]], bad_count=True), [(F5, 0, "error", "invalid glTF")], model="five")		# cgltf_validate checks the sampler counts first
glbcase("glb-morph-frames-count", morph(3), [(F5, 0, "error", "3 morph targets (one per frame), the original 5 frames")], model="five")
glbcase("glb-morph-mapping-clip", morph(2, [[0, 0], [1, 0], [0, 1]]), [(F5, 0, "error", "'walk'")], model="five",
        extra={T + "five.frames": TXT("range 0 5 walk 0 0.2\n")})
glbcase("glb-morph-mapping", morph(2, [[0, 0], [1, 0], [0, 1]]), [], model="five", exit_code=0,
        extra={T + "five.frames": TXT("range 0 5 bend 0.2 0\n")})


# ---- design 24.3: extras.kingpin.emitter_frames (the replacement's frames of an sfx entry)
GUN = T + "gun.glb"


def emitter(node_extras, name="emitter_0", on_mesh=False, two=None):
    """a 6-frame morph replacement of gun.mdx (weights animation) and an emitter node with the given extras"""
    def f(g):
        p = g.prim()
        p["targets"] = [{"POSITION": g.accessor(struct.pack("<12f", *([0.0] * 12)), 5126, 4, "VEC3", [0, 0, 0], [0, 0, 0])} for _ in range(2)]
        n = g.mesh_node([p], extras={"kingpin": node_extras} if on_mesh else None)
        times = [0.1 * k for k in range(6)]
        flat = [0.0] * 12
        ti = g.accessor(struct.pack("<6f", *times), 5126, 6, "SCALAR", [times[0]], [times[-1]])
        wo = g.accessor(struct.pack("<12f", *flat), 5126, 12, "SCALAR")
        g.j["animations"] = [{"name": "fire", "samplers": [{"input": ti, "output": wo}], "channels": [{"sampler": 0, "target": {"node": n, "path": "weights"}}]}]
        for nm, ex in ([two] if two else []) + ([] if on_mesh else [(name, node_extras)]):
            node = {"name": nm, "translation": [1, 1, 0]}
            if ex is not None:
                node["extras"] = {"kingpin": ex}
            g.j["nodes"].append(node)
            g.j["scenes"][0]["nodes"].append(len(g.j["nodes"]) - 1)
    return f


EF = "extras.kingpin.emitter_frames"
glbcase("emitter-frames-ok", emitter({"emitter_frames": "4 5"}), [(GUN, 0, "note", "sfx entry 0 (type 102) plays on frames 4 5 (%s of node 'emitter_0'); the original: 4" % EF)],
        model="gun", exit_code=0)
glbcase("emitter-frames-range-all", emitter({"emitter_frames": "all"}), [(GUN, 0, "note", "plays on frames 0-5 (")], model="gun", exit_code=0)
glbcase("emitter-frames-ranges", emitter({"emitter_frames": " 0-1  3 4-5 "}), [(GUN, 0, "note", "plays on frames 0 1 3-5 (")], model="gun", exit_code=0)
glbcase("emitter-frames-by-key", emitter({"emitter": 0, "emitter_frames": "5"}, name="flash"), [(GUN, 0, "note", "plays on frames 5 (%s of node 'flash')" % EF)],
        model="gun", exit_code=0)
glbcase("emitter-no-frames-key", emitter(None), [], model="gun", exit_code=0)		# a plain emitter node: the original's frames, no note
glbcase("emitter-frames-not-string", emitter({"emitter_frames": 4}), [(GUN, 0, "error", "node 'emitter_0': %s must be a string" % EF)], model="gun")
glbcase("emitter-frames-word", emitter({"emitter_frames": "4,5"}), [(GUN, 0, "error", "%s \"4,5\": '4,5' is not a frame number, a range FIRST-LAST or 'all'" % EF)], model="gun")
glbcase("emitter-frames-empty", emitter({"emitter_frames": "  "}), [(GUN, 0, "error", "%s \"  \": names no frame" % EF)], model="gun")
glbcase("emitter-frames-backwards", emitter({"emitter_frames": "5-4"}), [(GUN, 0, "error", "the range '5-4' runs backwards")], model="gun")
glbcase("emitter-frames-all-mixed", emitter({"emitter_frames": "all 4"}), [(GUN, 0, "error", "'all' stands alone")], model="gun")
glbcase("emitter-frames-beyond", emitter({"emitter_frames": "4 6"}), [(GUN, 0, "error", "frame 6 is beyond the original's 6 frames (0 to 5)")], model="gun")
glbcase("emitter-frames-too-long", emitter({"emitter_frames": "4 " * 200}), [(GUN, 0, "error", "%s must be a string of at most 256 characters" % EF)], model="gun")
glbcase("emitter-frames-on-mesh", emitter({"emitter_frames": "4"}, on_mesh=True), [(GUN, 0, "error", "node 'm': %s belongs on an emitter node" % EF)], model="gun")
glbcase("emitter-frames-not-emitter", emitter({"emitter_frames": "4"}, name="flash"), [(GUN, 0, "error", "node 'flash': %s belongs on an emitter node" % EF)], model="gun")
glbcase("emitter-frames-no-entry", emitter({"emitter_frames": "4"}, name="emitter_3"), [(GUN, 0, "error", "the original has no sfx entry 3 (1 usable entries)")], model="gun")
glbcase("emitter-frames-second-node", emitter({"emitter_frames": "4 5"}, two=("emitter_0_first", None)),
        [(GUN, 0, "error", "node 'emitter_0': %s: node 'emitter_0_first' comes first and marks sfx entry 0" % EF)], model="gun")


# ---- every mesh node is drawn (design 20.3)
def nodes(spec, skeletal=False, two_skins=False):
    """spec: [(extras or None)] one mesh node each"""
    def f(g):
        if skeletal:
            g.skeleton(1)
            if two_skins:
                g.j["skins"].append(dict(g.j["skins"][0]))
        for k, ex in enumerate(spec):
            sk = None
            if skeletal and k == 0:
                sk = 0
            if skeletal and two_skins and k == 1:
                sk = 1
            n = g.mesh_node([g.prim(skinned=sk is not None, shift=2.0 * k)], name="n%d" % k, extras=ex, skin=sk)
            g.j["nodes"][n]["translation"] = [0, 0, 3.0 * k]
    return f


glbcase("glb-nodes-two", nodes([None, None]), [], exit_code=0)
glbcase("glb-nodes-draw-false", nodes([None, {"kingpin": {"draw": False}}]), [], exit_code=0)
glbcase("glb-nodes-draw-bad", nodes([None, {"kingpin": {"draw": "no"}}]), [(G, 0, "error", "draw must be")])
glbcase("glb-nodes-model-mine", nodes([{"kingpin": {"model": "models/t/one.md2"}}, {"kingpin": {"model": "models/t/one.md2"}}, {"kingpin": {"model": "models/t/other.mdx"}}]), [], exit_code=0)
glbcase("glb-nodes-model-other", nodes([{"kingpin": {"model": "models/t/other.mdx"}}]), [(G, 0, "error", "no mesh node for this model")])
glbcase("glb-nodes-skeletal-static", nodes([None, None], skeletal=True), [], exit_code=0)
glbcase("glb-nodes-two-skins", nodes([None, None], skeletal=True, two_skins=True), [(G, 0, "error", "different skins")])


# ---- .gltf with external files (design 20.4)
def gltf_split(img_uri=None, bin_uri="one.bin", data_bin=False, data_img=False):
    """the glb_ok model as a .gltf: its buffer in a separate file (or a data: URI), optionally a textured material whose image is a file"""
    import base64
    g = Glb()
    if img_uri or data_img:
        if data_img:
            g.j["images"] = [{"uri": "data:image/png;base64," + base64.b64encode(synth.png()).decode(), "name": "d"}]
        else:
            g.j["images"] = [{"uri": img_uri, "name": "f"}]
        t = g.texture(0)
        m = g.material("a", pbrMetallicRoughness={"baseColorTexture": {"index": t}})
        g.mesh_node([g.prim(m)])
    else:
        g.mesh_node([g.prim()])
    while len(g.bin) % 4:
        g.bin.append(0)
    if data_bin:
        g.j["buffers"] = [{"byteLength": len(g.bin), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(g.bin)).decode()}]
    else:
        g.j["buffers"] = [{"byteLength": len(g.bin), "uri": bin_uri}]
    return json.dumps(g.j).encode(), bytes(g.bin)


GT = T + "one.gltf"
js, binb = gltf_split()
case("gltf-ok", {GT: js, T + "one.bin": binb}, [], exit_code=0)
js, binb = gltf_split(bin_uri="sub/one.bin")
case("gltf-subfolder", {GT: js, T + "sub/one.bin": binb}, [], exit_code=0)
js, binb = gltf_split(data_bin=True)
case("gltf-data-uri", {GT: js}, [], exit_code=0)
js, binb = gltf_split()
case("gltf-bin-missing", {GT: js}, [(GT, 0, "error", "models/t/one.bin not found")])
js, binb = gltf_split(bin_uri="../../../x.bin")
case("gltf-escape", {GT: js, T + "one.bin": binb}, [(GT, 0, "error", "leaves the game directory")])
js, binb = gltf_split(bin_uri="C:/x.bin")
case("gltf-absolute", {GT: js}, [(GT, 0, "error", "only relative paths")])
js, binb = gltf_split(img_uri="skin%20a.png")
case("gltf-image-file", {GT: js, T + "one.bin": binb, T + "skin a.png": synth.png()}, [], exit_code=0)
js, binb = gltf_split(img_uri="nothere.png")
case("gltf-image-missing", {GT: js, T + "one.bin": binb}, [(GT, 0, "error", "nothere.png not found")])
js, binb = gltf_split(img_uri="tex.webp")
case("gltf-image-webp", {GT: js, T + "one.bin": binb, T + "tex.webp": b"RIFF....WEBP"}, [(GT, 0, "error", "only PNG and JPEG")])
js, binb = gltf_split(data_img=True)
case("gltf-image-data-uri", {GT: js, T + "one.bin": binb}, [], exit_code=0)
js, binb = gltf_split()
case("gltf-and-glb", {GT: js, T + "one.bin": binb, G: glb_ok()}, [(GT, 0, "error", "both models/t/one.glb and models/t/one.gltf")])


def glb_uri_image(g):
    g.j["images"] = [{"uri": "x.png", "name": "ext"}]
    t = g.texture(0)
    m = g.material("a", pbrMetallicRoughness={"baseColorTexture": {"index": t}})
    g.mesh_node([g.prim(m)])


glbcase("glb-image-uri-file", glb_uri_image, [], exit_code=0, extra={T + "x.png": synth.png()})


def img_uri(g):
    g.j["images"] = [{"uri": "x.png", "name": "ext"}]
    t = g.texture(0)
    m = g.material("a", pbrMetallicRoughness={"baseColorTexture": {"index": t}})
    g.mesh_node([g.prim(m)])


glbcase("glb-image-uri", img_uri, [(G, 0, "error", "x.png not found")])


def img_webp(g):
    im = g.image(b"RIFF....WEBPVP8 ", "image/webp", "w")
    t = g.texture(im)
    m = g.material("a", pbrMetallicRoughness={"baseColorTexture": {"index": t}})
    g.mesh_node([g.prim(m)])


glbcase("glb-image-webp", img_webp, [(G, 0, "error", "image/webp")])


def img_nosource(g):
    t = g.texture(None, extra={"extensions": {"EXT_texture_webp": {"source": 0}}})
    m = g.material("a", pbrMetallicRoughness={"baseColorTexture": {"index": t}})
    g.mesh_node([g.prim(m)])


glbcase("glb-texture-no-source", img_nosource, [(G, 0, "error", "invalid glTF")])
glbcase("glb-extras-unknown-key", lambda g: g.mesh_node([g.prim()], extras={"kingpin": {"bogus": 1}}), [(G, 0, "error", "bogus")])
glbcase("glb-extras-wrong-type", lambda g: g.mesh_node([g.prim(extras={"kingpin": {"subobject": "1"}})]), [(G, 0, "error", "subobject")])
glbcase("glb-extras-flat-keys", lambda g: g.mesh_node([g.prim()], extras={"kingpin_model": "models/t/one.md2", "winding_reversed": False}),
        [(G, 0, "warning", "kingpin_model"), (G, 0, "warning", "winding_reversed")], exit_code=0)
glbcase("glb-extras-skin-removed", lambda g: g.mesh_node([g.prim()], extras={"kingpin_skin": "own"}), [(G, 0, "error", "skin")])
glbcase("glb-extras-kingpin-skin-nested", lambda g: g.mesh_node([g.prim()], extras={"kingpin": {"skin": "own"}}), [(G, 0, "error", "skin")])
case("glb-no-original", {T + "nothere.glb": glb_ok()}, [(T + "nothere.glb", 0, "warning", "a glTF-only model (1 frames")], exit_code=0)
case("glb-damaged", {G: b"glTF\x02\x00\x00\x00" + b"\x00" * 40}, [(G, 0, "error", "")])
case("glb-not-a-glb", {G: b"hello"}, [(G, 0, "error", "")])

# ---------------------------------------------------------------------------------------------------------------- .props
case("props-ok", {T + "one.md2.props": TXT("lighting = directional\nlighting rgb = 10, 20, 30\n")}, [], exit_code=0)
case("props-unknown-key", {T + "one.md2.props": TXT("# c\nbogus = 1\n")}, [(T + "one.md2.props", 2, "error", "unknown key")])
case("props-bad-value", {T + "one.md2.props": TXT("lighting = sideways\nlighting rgb = 1,2\n")},
     [(T + "one.md2.props", 1, "error", "unknown value"), (T + "one.md2.props", 2, "error", "three numbers")])
case("props-trim-removed", {"sprites/effects.props": TXT("effect 9:\n  trim = on\n  trim vertices = 6\n")},
     [("sprites/effects.props", 2, "error", "unknown key"), ("sprites/effects.props", 3, "error", "unknown key")])
case("props-effects-ok", {"sprites/effects.props": TXT("effect 9:\n  blend = add\n  size = 1.5\n")}, [], exit_code=0)
case("props-effects-bad", {"sprites/effects.props": TXT("effect 9:\n  size = 99\nwhat = 1\n")},
     [("sprites/effects.props", 2, "error", ""), ("sprites/effects.props", 3, "error", "")])
case("props-block-no-material", {T + "one.md2.props": TXT("material nothere:\n  alpha = mask 0.5\n")}, [(T + "one.md2.props", 2, "error", "nothere")])
case("props-image-ok", {"textures/t/a.tga.props": TXT("texture scale = gamma\n")}, [], exit_code=0)
case("props-image-model-key", {"textures/t/a.tga.props": TXT("lighting = flat\n")}, [("textures/t/a.tga.props", 1, "error", "")])
case("props-bare-deprecated", {T + "one.props": TXT("lighting = flat\n")}, [(T + "one.props", 0, "warning", "deprecated")], exit_code=0)
case("props-bare-ambiguous", {"models/t/one.props": TXT("lighting = flat\n"), "models/t/one.tga": synth.tga()},
     [("models/t/one.props", 0, "error", "ambiguous")])
case("props-bare-nothing", {"models/t/nothing.props": TXT("lighting = flat\n")}, [("models/t/nothing.props", 0, "warning", "no model or image")], exit_code=0)
case("props-two-files-one-image", {"textures/t/a.tga.props": TXT("texture scale = gamma\n"), "textures/t/a.png.props": TXT("texture scale = raw\n")},
     [("textures/t/a.tga.props", 0, "error", "more than one")])
case("props-bom", {T + "one.md2.props": b"\xef\xbb\xbflighting = flat\n"}, [], exit_code=0)
case("props-too-large", {T + "one.md2.props": TXT("# x\n" * 20000)}, [(T + "one.md2.props", 0, "error", "64 KB")])

# ---------------------------------------------------------------------------------------------------------------- .frames
case("frames-ok", {T + "one.frames": TXT("state idle 0 1\n")}, [], exit_code=0)
case("frames-unknown-keyword", {T + "one.frames": TXT("# c\nbogus idle\n")}, [(T + "one.frames", 2, "error", "unknown keyword")])
case("frames-skin-removed", {T + "one.frames": TXT("state idle 0 1\nskin own\n")}, [(T + "one.frames", 2, "error", "skin = embedded")])
case("frames-no-model", {T + "nothere.frames": TXT("state idle 0 1\n")}, [(T + "nothere.frames", 0, "error", "no model")])
# animation events (design log 21.5): models/t/five.md2 has 5 frames; sound/t/a.wav is in the game
F5F = T + "five.frames"
case("frames-event-ok", {F5F: TXT("event frame 2.5 sound t/a.wav volume -6\nevent frame 0 sound t/a.wav\nmute sound t/a.wav\n")}, [], exit_code=0)
case("frames-event-ogg", {F5F: TXT("event frame 1 sound t/b.wav\n"), "sound/t/b.ogg": synthaudio.vorbis(synthaudio.tone(0.1, 22050, 440, 0.5, 1), 1, 22050)}, [("sound/t/b.ogg", 0, "warning", "no original sound/t/b.wav")], exit_code=0)
case("frames-event-outside", {F5F: TXT("event frame 5 sound t/a.wav\n")}, [(F5F, 1, "error", "outside the model's 5 frames")])
case("frames-event-position", {F5F: TXT("event frame two sound t/a.wav\n")}, [(F5F, 1, "error", "is not a position")])
case("frames-event-syntax", {F5F: TXT("event 2 sound t/a.wav\n")}, [(F5F, 1, "error", "expected 'event frame POS sound NAME")])
case("frames-event-no-sound-word", {F5F: TXT("event frame 2 t/a.wav\n")}, [(F5F, 1, "error", "expected 'sound NAME'")])
case("frames-event-sound-name", {F5F: TXT("event frame 2 sound ../a.wav\n")}, [(F5F, 1, "error", "is not a sound name")])
case("frames-event-sound-missing", {F5F: TXT("event frame 2 sound t/nothere.wav\n")}, [(F5F, 1, "error", "sound/t/nothere.wav does not exist")])
case("frames-event-volume", {F5F: TXT("event frame 2 sound t/a.wav volume 9\n")}, [(F5F, 1, "error", "volume DB")])
case("frames-event-extra", {F5F: TXT("event frame 2 sound t/a.wav volume -1 now\n")}, [(F5F, 1, "error", "unexpected 'now'")])
case("frames-event-65", {F5F: TXT("event frame 1 sound t/a.wav\n" * 65)}, [(F5F, 65, "error", "more than 64 events")])
case("frames-event-clip-no-clips", {F5F: TXT("event clip run 0.1 sound t/a.wav\n")}, [(F5F, 1, "error", "has no clips")])
case("frames-mute-alone", {F5F: TXT("mute sound t/a.wav\n")}, [(F5F, 1, "error", "needs at least one 'event'")])
case("frames-mute-syntax", {F5F: TXT("event frame 1 sound t/a.wav\nmute t/a.wav\n")}, [(F5F, 2, "error", "expected 'mute sound NAME'")])
case("frames-mute-missing", {F5F: TXT("event frame 1 sound t/a.wav\nmute sound t/x.wav\n")}, [(F5F, 2, "error", "sound/t/x.wav does not exist")])
case("frames-mute-9", {F5F: TXT("event frame 1 sound t/a.wav\n" + "mute sound t/a.wav\n" * 9)}, [(F5F, 10, "error", "more than 8 mute lines")])
case("frames-bom", {T + "one.frames": b"\xef\xbb\xbfstate idle 0 1\n"}, [], exit_code=0)

# -------------------------------------------------------------------------------------------------------- casings (design log 23)
EJ = T + "five.eject"
EJB = "model = models/t/one.md2\nport = 10.4, -8.95, -6\n"
EVJ = "event frame 2 eject\n"
case("eject-ok", {F5F: TXT(EVJ), EJ: TXT(EJB + "sound = t/a.wav\nsound wood = t/a.wav\nspeed = 160, 25\nyaw = -130, 12\n")}, [], exit_code=0)
case("eject-ok-minimal", {F5F: TXT(EVJ), EJ: TXT(EJB)}, [], exit_code=0)
case("eject-ok-glb-for-mdx", {F5F: TXT(EVJ), EJ: TXT("model = models/t/new.mdx\nport = 0, 0, 0\n"), T + "new.glb": glb_ok()}, [(T + "new.glb", 0, "warning", "a glTF-only model")], exit_code=0)
case("eject-bom", {F5F: TXT(EVJ), EJ: b"\xef\xbb\xbf" + TXT(EJB)}, [], exit_code=0)
for _n, _t, _l, _f in [
    ("unknown-key", "bogus = 1\n", 3, "unknown key 'bogus'"),
    ("no-value", "speed =\n", 3, "no value"),
    ("no-equals", "speed\n", 3, "expected 'key = value'"),
    ("block", "layer a:\n", 3, "no blocks"),
    ("twice", "speed = 1\nspeed = 2\n", 4, "written twice"),
    ("port-count", None, 2, "three numbers"),
    ("port-range", None, 2, "out of range"),
    ("speed-count", "speed = 1, 2, 3\n", 3, "expected MEAN, SD"),
    ("speed-range", "speed = 2001\n", 3, "out of range"),
    ("speed-neg-3sd", "speed = 10, 4\n", 3, "MEAN - 3 SD is -2"),
    ("speed-high-3sd", "speed = 1990, 4\n", 3, "MEAN + 3 SD is 2002"),
    ("yaw-sd", "yaw = 0, 61\n", 3, "out of range"),
    ("pitch-range", "pitch = 91\n", 3, "out of range"),
    ("spin-range", "spin roll = 20001\n", 3, "out of range"),
    ("restitution", "restitution = 0.96\n", 3, "out of range"),
    ("friction", "friction = 1.1\n", 3, "out of range"),
    ("radius", "radius = 0.05\n", 3, "out of range"),
    ("life", "life = 61\n", 3, "out of range"),
    ("fade-above-life", "life = 5\nfade = 6\n", 4, "is above 'life'"),
    ("max", "max = 65\n", 3, "out of range"),
    ("max-fraction", "max = 2.5\n", 3, "out of range"),
    ("sound-speed-order", "sound speed = 200, 25\n", 3, "MIN must be below FULL"),
    ("sound-bounces", "sound bounces = 0\n", 3, "out of range"),
    ("sound-name", "sound = ../x.wav\n", 3, "is not a sound name"),
    ("model-name", "hide model = a/x.png\n", 3, "is not a model name"),
]:
    if _t is None:
        _t = {"port-count": "model = models/t/one.md2\nport = 1, 2\n", "port-range": "model = models/t/one.md2\nport = 65, 0, 0\n"}[_n]
    else:
        _t = EJB + _t
    case("eject-" + _n, {F5F: TXT(EVJ), EJ: TXT(_t)}, [(EJ, _l, "error", _f)])
case("eject-model-missing-key", {F5F: TXT(EVJ), EJ: TXT("port = 1, 2, 3\n")}, [(EJ, 0, "error", "'model' is missing")])
case("eject-port-missing-key", {F5F: TXT(EVJ), EJ: TXT("model = models/t/one.md2\n")}, [(EJ, 0, "error", "'port' is missing")])
case("eject-model-not-found", {F5F: TXT(EVJ), EJ: TXT("model = models/t/none.md2\nport = 1, 2, 3\n")}, [(EJ, 1, "error", "models/t/none.md2 does not exist")])
case("eject-sound-not-found", {F5F: TXT(EVJ), EJ: TXT(EJB + "sound = t/none.wav\n")}, [(EJ, 3, "error", "sound/t/none.wav does not exist")])
case("eject-sound-surface-not-found", {F5F: TXT(EVJ), EJ: TXT(EJB + "sound = t/a.wav\nsound metal = t/none.wav\n")}, [(EJ, 4, "error", "'sound metal': sound/t/none.wav does not exist")])
case("eject-too-many-lines", {F5F: TXT(EVJ), EJ: TXT(EJB + "# x\n" * 260)}, [(EJ, 257, "error", "more than 256 lines")])
case("eject-too-large", {F5F: TXT(EVJ), EJ: TXT("# x\n" * 20000)}, [(EJ, 0, "error", "64 KB")])
case("eject-no-frames", {EJ: TXT(EJB)}, [(EJ, 0, "error", "no models/t/five.frames beside it")])
case("eject-frames-without-event", {F5F: TXT("state idle 0 1\n"), EJ: TXT(EJB)}, [(EJ, 0, "error", "has no 'event frame POS eject'")])
case("eject-frames-sound-event-only", {F5F: TXT("event frame 2 sound t/a.wav\n"), EJ: TXT(EJB)}, [(EJ, 0, "error", "has no 'event frame POS eject'")])
case("frames-event-eject-ok", {F5F: TXT("event frame 2.17 eject\nevent frame 3 eject\nevent frame 1 sound t/a.wav\nmute sound t/a.wav\n"), EJ: TXT(EJB)}, [], exit_code=0)
case("frames-event-eject-no-file", {F5F: TXT(EVJ)}, [(F5F, 1, "error", "models/t/five.eject does not exist")])
case("frames-event-eject-sound", {F5F: TXT("event frame 2 eject sound t/a.wav\n"), EJ: TXT(EJB)}, [(F5F, 1, "error", "an eject event takes no sound and no volume")])
case("frames-event-eject-volume", {F5F: TXT("event frame 2 eject volume -3\n"), EJ: TXT(EJB)}, [(F5F, 1, "error", "an eject event takes no sound and no volume")])
case("frames-event-eject-outside", {F5F: TXT("event frame 5 eject\n"), EJ: TXT(EJB)}, [(F5F, 1, "error", "outside the model's 5 frames")])
case("frames-event-eject-clip-no-clips", {F5F: TXT("event clip run 0.1 eject\n"), EJ: TXT(EJB)}, [(F5F, 1, "error", "has no clips")])
case("frames-event-eject-mute-alone", {F5F: TXT("event frame 2 eject\nmute sound t/a.wav\n"), EJ: TXT(EJB)}, [(F5F, 2, "error", "needs at least one 'event'")])
case("frames-event-eject-65", {F5F: TXT(EVJ * 65), EJ: TXT(EJB)}, [(F5F, 65, "error", "more than 64 events")])

# ---------------------------------------------------------------------------------------------------------------- images
case("image-png-ok", {"textures/t/a.png": synth.png(16, 16)}, [], exit_code=0)
case("image-png-alpha-differs", {"textures/t/a.png": synth.png(8, 8, alpha=True)}, [("textures/t/a.png", 0, "warning", "alpha")], exit_code=0)
case("image-png-aspect", {"textures/t/s.png": synth.png(8, 16)}, [("textures/t/s.png", 0, "warning", "aspect")], exit_code=0)
case("image-png-no-original", {"textures/t/new.png": synth.png()}, [("textures/t/new.png", 0, "warning", "no original")], exit_code=0)
case("image-png-damaged", {"textures/t/a.png": synth.png()[:40]}, [("textures/t/a.png", 0, "error", "decode")])
case("image-png-too-large", {"textures/t/a.png": synth.png(8200, 1)}, [("textures/t/a.png", 0, "error", "too large")])
case("image-jpeg-ok", {"textures/t/a.jpg": jpeg() if jpeg else b""}, [("textures/t/a.jpg", 0, "warning", "")] if False else [], exit_code=0, skip=None if jpeg else "needs Pillow")
case("image-jpeg-over-alpha", {"textures/t/al.jpg": jpeg() if jpeg else b""}, [("textures/t/al.jpg", 0, "error", "alpha")], skip=None if jpeg else "needs Pillow")
case("image-png-and-jpeg", {"textures/t/a.png": synth.png(), "textures/t/a.jpg": jpeg() if jpeg else b""}, [("textures/t/a.jpg", 0, "warning", "unused")], exit_code=0,
     skip=None if jpeg else "needs Pillow")
case("image-tga-bad-type", {"textures/t/bad.tga": bytes([0, 0, 3] + [0] * 13 + [8, 0]) + b"\0" * 16}, [("textures/t/bad.tga", 0, "error", "true-colour")])
case("hires-ok", {"hires/textures/t/a.png": synth.png(32, 32)}, [], exit_code=0)
case("hires-tga-ok", {"hires/textures/t/a.tga": synth.tga(32, 32)}, [], exit_code=0)
case("hires-no-original", {"hires/textures/t/zzz.png": synth.png(32, 32)}, [("hires/textures/t/zzz.png", 0, "warning", "no original")], exit_code=0)
case("hires-damaged", {"hires/textures/t/a.png": b"\x89PNG\r\n\x1a\nxxxxxxxx"}, [("hires/textures/t/a.png", 0, "error", "decode")])

# ---------------------------------------------------------------------------------------------------------------- music (design log 19.2)
OGG1 = synthaudio.vorbis(synthaudio.tone(0.1, 22050, 440, 0.5, 1), 1, 22050)
OGG2 = synthaudio.vorbis(synthaudio.tone(0.1, 44100, 440, 0.5, 2), 2, 44100)
OGG3 = synthaudio.vorbis(synthaudio.tone(0.05, 22050, 440, 0.5, 3), 3, 22050)


def corrupt(b, at=None):
    b = bytearray(b)
    b[len(b) // 2 if at is None else at] ^= 0x55
    return bytes(b)


def opus_page():
    return synthaudio.ogg_page([b"OpusHead" + bytes([1, 2, 0, 0, 0x80, 0xbb, 0, 0, 0, 0, 0])], 0, 7, 0, 2 | 4)


case("music-ok", {"music/Track02.ogg": OGG2, "music/03.ogg": OGG1, "music/track04.ogg": OGG1}, [], exit_code=0)
case("music-not-ogg", {"music/02.mp3": b"ID3x"}, [("music/02.mp3", 0, "warning", "only Ogg Vorbis")], exit_code=0)
case("music-wav", {"music/02.wav": synthaudio.wav()}, [("music/02.wav", 0, "warning", "only Ogg Vorbis")], exit_code=0)
case("music-name", {"music/theme.ogg": OGG1}, [("music/theme.ogg", 0, "warning", "not a CD track name")], exit_code=0)
case("music-subfolder", {"music/act1/02.ogg": OGG1}, [("music/act1/02.ogg", 0, "warning", "sub-folders")], exit_code=0)
case("music-track0", {"music/00.ogg": OGG1}, [("music/00.ogg", 0, "warning", "track 0")], exit_code=0)
case("music-both-names", {"music/Track05.ogg": OGG1, "music/05.ogg": OGG1}, [("music/05.ogg", 0, "warning", "Track05.ogg is found first")], exit_code=0)
case("music-not-ogg-data", {"music/02.ogg": b"RIFF....WAVEfmt "}, [("music/02.ogg", 0, "error", "not an Ogg file")])
case("music-opus", {"music/02.ogg": opus_page()}, [("music/02.ogg", 0, "error", "Ogg Opus")])
case("music-truncated", {"music/02.ogg": OGG2[:len(OGG2) * 2 // 3]}, [("music/02.ogg", 0, "error", "truncated")])
case("music-corrupt", {"music/02.ogg": corrupt(OGG2)}, [("music/02.ogg", 0, "error", "checksum")])
case("music-chained", {"music/02.ogg": OGG1 + OGG1}, [("music/02.ogg", 0, "error", "chained")])
case("music-3-channels", {"music/02.ogg": OGG3}, [("music/02.ogg", 0, "error", "3 channels")])

# ---------------------------------------------------------------------------------------------------------------- sound effects (design log 19.3)
W = synthaudio.wav
S = "sound/t/"
TONE1 = synthaudio.tone(0.05, 22050, 440, 0.5, 1)
TONE2 = synthaudio.tone(0.05, 48000, 440, 0.5, 2)
case("sound-ok", {S + "m8.wav": W(TONE1, bits=8), S + "m16.wav": W(TONE1), S + "s48.wav": W(TONE2, 2, 48000), S + "s24.wav": W(TONE2, 2, 48000, 24),
                  S + "s32.wav": W(TONE2, 2, 48000, 32), S + "f32.wav": W(TONE2, 2, 48000, 32, fmt=3), S + "ext.wav": W(TONE2, 2, 48000, 16, extensible=True),
                  S + "loop.wav": W(TONE1, cue=100), S + "mark.wav": W(TONE1, cue=100, mark=200), S + "a.ogg": OGG2}, [], exit_code=0)
case("sound-ogg-no-original", {S + "new.ogg": OGG1}, [(S + "new.ogg", 0, "warning", "no original sound/t/new.wav")], exit_code=0)
case("sound-ogg-bad", {S + "a.ogg": corrupt(OGG1)}, [(S + "a.ogg", 0, "error", "checksum")])
case("sound-ogg-truncated", {S + "a.ogg": OGG1[:len(OGG1) // 2]}, [(S + "a.ogg", 0, "error", "truncated")])
case("sound-ogg-3-channels", {S + "a.ogg": OGG3}, [(S + "a.ogg", 0, "error", "3 channels")])
case("sound-wav-44k-mono", {S + "hi.wav": W(synthaudio.tone(0.05, 44100, 440, 0.5, 1), rate=44100)}, [(S + "hi.wav", 0, "warning", "dropping samples")], exit_code=0)
case("sound-wav-not-riff", {S + "x.wav": b"OggS" + b"\0" * 40}, [(S + "x.wav", 0, "error", "not a WAV file")])
case("sound-wav-no-fmt", {S + "x.wav": b"RIFF\x0c\0\0\0WAVEdata\0\0\0\0"}, [(S + "x.wav", 0, "error", "no fmt chunk")])
case("sound-wav-short-fmt", {S + "x.wav": W(TONE1, fmt_override=b"\x01\x00\x01\x00")}, [(S + "x.wav", 0, "error", "at least 16")])
case("sound-wav-adpcm", {S + "x.wav": W(TONE1, fmt=2)}, [(S + "x.wav", 0, "error", "Microsoft ADPCM")])
case("sound-wav-extensible-bad", {S + "x.wav": W(TONE2, 2, 48000, 16, fmt=2, extensible=True)}, [(S + "x.wav", 0, "error", "WAVE_FORMAT_EXTENSIBLE with sub-format")])
case("sound-wav-3-channels", {S + "x.wav": W(synthaudio.tone(0.01, 22050, 440, 0.5, 3), 3)}, [(S + "x.wav", 0, "error", "3 channels")])
case("sound-wav-12-bit", {S + "x.wav": W(TONE1, bits=12, data=b"\0" * 64, align_override=2)}, [(S + "x.wav", 0, "error", "12-bit PCM")])
case("sound-wav-float-64", {S + "x.wav": W(TONE1, bits=64, fmt=3, data=b"\0" * 64)}, [(S + "x.wav", 0, "error", "64-bit float")])
case("sound-wav-bad-align", {S + "x.wav": W(TONE1, align_override=4)}, [(S + "x.wav", 0, "error", "block align")])
case("sound-wav-rate", {S + "x.wav": W(TONE1, rate=500)}, [(S + "x.wav", 0, "error", "500 Hz")])
case("sound-wav-no-data", {S + "x.wav": W(TONE1)[:36]}, [(S + "x.wav", 0, "error", "no data chunk")])
case("sound-wav-truncated", {S + "x.wav": W(TONE1, truncate=200)}, [(S + "x.wav", 0, "error", "truncated: the data chunk")])
case("sound-wav-partial-frame", {S + "x.wav": W(TONE1, data=b"\0" * 63)}, [(S + "x.wav", 0, "error", "whole number")])
case("sound-wav-no-samples", {S + "x.wav": W(TONE1, data=b"")}, [(S + "x.wav", 0, "error", "no samples")])
case("sound-wav-loop-out", {S + "x.wav": W(TONE1, cue=5000)}, [(S + "x.wav", 0, "error", "loop start 5000")])
case("sound-wav-mark-out", {S + "x.wav": W(TONE1, cue=100, mark=5000)}, [(S + "x.wav", 0, "error", "loop end 5100")])
case("sound-wav-valid-bits", {S + "x.wav": W(TONE2, 2, 48000, 24, extensible=True)[:0] + W(TONE2, 2, 48000, 24, extensible=True).replace(
    b"\x18\x00\x16\x00\x18\x00", b"\x18\x00\x16\x00\x14\x00", 1)}, [(S + "x.wav", 0, "error", "valid bits")])

# ---------------------------------------------------------------------------------------------------------------- sound sets (design log 21)
SP = S + "a.wav.props"
LW = W(TONE1)
LAYERS = {S + "l1.wav": LW, S + "l2.wav": LW, S + "l3.wav": LW}


def setcase(name, text, expect, extra=None, exit_code=None, args=(), props=SP):
    files = dict(LAYERS)
    files[props] = TXT(text)
    if extra:
        files.update(extra)
    case(name, files, expect, exit_code, args)


setcase("set-ok", "files = t/l1.wav, t/l2.wav\nvolume = -3\n", [], exit_code=0)
setcase("set-full", "variation = random\nvolume = -2, 0\nlayer near:\nfiles = t/l1.wav, t/l2.wav\nlistener = own\npitch = -50, 50\n"
        "layer far:\nfiles = t/l2.wav, t/l3.wav\nlistener = other\nchannel = free\nvoices = 3\ncut fade = 20\ndelay = 10\nfade in = 200, 600\n"
        "fade out = 1500, 2000\nenvironment = outdoor\npick = own\n", [], exit_code=0)
setcase("set-use", "files = t/l1.wav, t/l2.wav\n", [], extra={S + "b.wav": LW, S + "b.wav.props": TXT("use = t/a.wav\n")}, exit_code=0)
setcase("set-unknown-key", "files = t/l1.wav\nloudness = 3\n", [(SP, 2, "error", "unknown key 'loudness'")])
setcase("set-bad-line", "files = t/l1.wav\nvolume\n", [(SP, 2, "error", "expected 'key = value' or 'layer NAME:'")])
setcase("set-no-value", "files = t/l1.wav\nvolume =\n", [(SP, 2, "error", "'volume': no value")])
setcase("set-volume-range", "files = t/l1.wav\nvolume = 7\n", [(SP, 2, "error", "'volume': out of range")])
setcase("set-volume-order", "files = t/l1.wav\nvolume = -1, -6\n", [(SP, 2, "error", "must not be smaller")])
setcase("set-pitch-range", "files = t/l1.wav\npitch = -1300, 0\n", [(SP, 2, "error", "'pitch': out of range")])
setcase("set-voices-range", "files = t/l1.wav\nvoices = 0\n", [(SP, 2, "error", "'voices': expected a whole number from 1 to 8")])
setcase("set-cutfade-range", "files = t/l1.wav\ncut fade = 900\n", [(SP, 2, "error", "'cut fade': expected milliseconds from 0 to 500")])
setcase("set-delay-range", "files = t/l1.wav\ndelay = -5\n", [(SP, 2, "error", "'delay': expected milliseconds from 0 to 2000")])
setcase("set-fade-order", "files = t/l1.wav\nfade out = 900, 300\n", [(SP, 2, "error", "'fade out': the second number must be larger")])
setcase("set-word", "files = t/l1.wav\nlistener = everyone\n", [(SP, 2, "error", "'listener': expected any, own or other")])
setcase("set-pick-word", "files = t/l1.wav\npick = all\n", [(SP, 2, "error", "'pick': expected together or own")])
setcase("set-channel-word", "files = t/l1.wav\nchannel = 2\n", [(SP, 2, "error", "'channel': expected original or free")])
setcase("set-layers", "layer body:\nfiles = t/l1.wav, t/l2.wav\nlistener = own\ncut fade = 0\nlayer tail:\nfiles = t/l2.wav, t/l3.wav\nchannel = free\nvoices = 3\n"
        "cut fade = 40\nvolume = -6\nlayer far:\nfiles = t/l3.wav\nlistener = other\npick = own\ndelay = 25\n", [], exit_code=0)
setcase("set-environment-word", "files = t/l1.wav\nenvironment = cave\n", [(SP, 2, "error", "'environment': expected any, indoor or outdoor")])
setcase("set-variation-word", "variation = shuffled\nfiles = t/l1.wav\n", [(SP, 1, "error", "'variation': expected shuffle, random or sequence")])
setcase("set-duplicate-key", "files = t/l1.wav\nvolume = -1\nvolume = -2\n", [(SP, 3, "error", "'volume' is written twice")])
setcase("set-set-key-in-block", "layer a:\nfiles = t/l1.wav\nvariation = random\n", [(SP, 3, "error", "a key of the whole set")])
setcase("set-layer-name", "layer two words:\nfiles = t/l1.wav\n", [(SP, 1, "error", "expected 'layer NAME:'")])
setcase("set-layer-twice", "layer a:\nfiles = t/l1.wav\nlayer a:\nfiles = t/l2.wav\n", [(SP, 3, "error", "declared twice")])
setcase("set-9-layers", "".join("layer l%d:\nfiles = t/l1.wav\n" % i for i in range(9)), [(SP, 17, "error", "more than 8 layers")])
setcase("set-17-files", "files = " + ", ".join(["t/l1.wav"] * 17) + "\n", [(SP, 1, "error", "more than 16 files")])
setcase("set-file-path", "files = t/l1.wav, ../x.wav\n", [(SP, 1, "error", "'../x.wav' is not a sound name")])
setcase("set-file-type", "files = t/l1.mp3\n", [(SP, 1, "error", "'t/l1.mp3' is not a sound name")])
setcase("set-no-files", "volume = -3\n", [(SP, 0, "error", "the set has no 'files'")])
setcase("set-together-count", "layer a:\nfiles = t/l1.wav, t/l2.wav\nlayer b:\nfiles = t/l3.wav\n", [(SP, 3, "error", "the same number of files")])
setcase("set-fades-silent", "files = t/l1.wav\nfade in = 800, 900\nfade out = 100, 700\n", [(SP, 0, "error", "silent at every distance")])
setcase("set-file-missing", "files = t/l1.wav, t/nothere.wav\n", [(SP, 0, "error", "sound/t/nothere.wav does not exist")])
setcase("set-file-refused", "files = t/bad.wav\n", [(SP, 0, "error", "refused by the sound loader: unsupported codec"), (S + "bad.wav", 0, "error", "Microsoft ADPCM")], extra={S + "bad.wav": W(TONE1, fmt=2)})
setcase("set-file-loop", "files = t/lp.wav\n", [(SP, 0, "error", "has a loop point")], extra={S + "lp.wav": W(TONE1, cue=100)})
setcase("set-file-long", "files = t/long.wav\n", [(SP, 0, "error", "31.0 s long")],
        extra={S + "long.wav": W(synthaudio.tone(31.0, 1000, 100, 0.5, 1), rate=1000, bits=8)})
setcase("set-file-ogg", "files = t/l1.wav\n", [], extra={S + "l1.ogg": OGG1}, exit_code=0)
setcase("set-stereo-other", "layer a:\nfiles = t/l1.wav\nlayer b:\nfiles = t/st.wav\nlistener = other\nvolume = -6\n",
        [(SP, 3, "warning", "stereo in a 'listener = other' layer")], extra={S + "st.wav": W(TONE2, 2, 48000)}, exit_code=0)
setcase("set-stereo-other-strict", "layer a:\nfiles = t/l1.wav\nlayer b:\nfiles = t/st.wav\nlistener = other\n",
        [(SP, 3, "error", "stereo in a 'listener = other' layer")], extra={S + "st.wav": W(TONE2, 2, 48000)}, args=["--strict"], exit_code=2)
# the loudness report (design log 21.7): sound/t/k.wav is a click (peak 0.9); two click layers at -2 dB each sum to +3.1 dBFS (but only +4 dB louder)
CLICK = W([0.9 * (0.97 ** i) for i in range(400)])
setcase("set-peak", "layer a:\nfiles = t/k.wav\nvolume = -2\nlayer b:\nfiles = t/k.wav\nvolume = -2\n", [(S + "k.wav.props", 0, "warning", "sum to a peak of +3.1 dBFS (own,")],
        extra={S + "k.wav": CLICK}, props=S + "k.wav.props", exit_code=0)
setcase("set-loudness", "files = t/quiet.wav\n", [(SP, 0, "warning", "loudness -20.0 dB against the original")],
        extra={S + "quiet.wav": W(synthaudio.tone(0.05, 22050, 440, 0.05, 1))}, exit_code=0)
setcase("set-report", "files = t/l1.wav\nvolume = -5\n", [(SP, 0, "note", "loudness report: original -9.0 dBFS (peak -6.0 dBFS); own: peak -11.0 dBFS, loudness -14.0 dBFS; another's: peak -11.0 dBFS, loudness -14.0 dBFS")],
        args=["--report"], exit_code=0)
setcase("set-no-own", "files = t/l1.wav\nlistener = other\n", [(SP, 0, "warning", "no layer plays for the listener's own sound")], exit_code=0)
setcase("set-no-other", "files = t/l1.wav\nlistener = own\n", [(SP, 0, "warning", "no layer plays for another entity's sound")], exit_code=0)
setcase("set-use-only-key", "use = t/b.wav\nvolume = -3\n", [(SP, 1, "error", "'use' must be the only key")])
setcase("set-use-self", "use = t/a.wav\n", [(SP, 1, "error", "names this sound itself")])
setcase("set-use-no-set", "use = t/b.wav\n", [(SP, 1, "error", "'use': sound/t/b.wav has no set")], extra={S + "b.wav": LW})
setcase("set-use-missing", "use = t/nothere.wav\n", [(SP, 1, "error", "'use': sound/t/nothere.wav does not exist")])
setcase("set-use-chain", "use = t/b.wav\n", [(SP, 1, "error", "is itself a 'use' of another sound")],
        extra={S + "b.wav": LW, S + "b.wav.props": TXT("use = t/c.wav\n"), S + "c.wav": LW, S + "c.wav.props": TXT("files = t/l1.wav\n")})
setcase("set-no-original", "files = t/l1.wav\n", [(S + "new.wav.props", 0, "error", "no original sound/t/new.wav")], props=S + "new.wav.props")
setcase("set-not-a-sound-name", "files = t/l1.wav\n", [(S + "a.props", 0, "warning", "not named after a sound")], props=S + "a.props", exit_code=0)
setcase("set-257-lines", "files = t/l1.wav\n" + "# x\n" * 256, [(SP, 257, "error", "more than 256 lines")])
setcase("set-64kb", "files = t/l1.wav\n" + "#" * 65536 + "\n", [(SP, 0, "error", "larger than 64 KB")])

# ---------------------------------------------------------------------------------------------------------------- map overlays (design 25; moddocs environment.md)
# Draft contract, not implemented in kpvalidate: every case is pending until kpvalidate learns overlays. The Python checker tools/blender/kp_overlay_check.py DOES
# implement them: tools/blender/kp_overlay_test.py (stage `corpus`) runs every `overlay-*` case through it, so these expectations stay true. The map is GAME's maps/t_ovl.bsp: face 0 a floor (z = 0),
# face 1 a wall (plane x = 64, the room at x < 64, so "behind" is x > 64), face 2 sky, face 3 water (z = 16, warp + trans33).
MAP = synthmap.bsp()
OV = "maps/t_ovl.overlay.glb"
LM = "maps/t_ovl.overlay/lm0.hdr"
FLOOR = [(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)]
WALL = [(64, 0, 0), (64, 0, 64), (64, 64, 64), (64, 64, 0)]
WATERQ = [(0, 0, 16), (64, 0, 16), (64, 64, 16), (0, 64, 16)]
SKYQ = [(0, 0, 128), (64, 0, 128), (64, 64, 128), (0, 64, 128)]
OVL_PENDING = "map overlay support is not in kpvalidate yet (design 25.5, 25.8)"


def shift(q, dx=0, dy=0, dz=0):
    return [(x + dx, y + dy, z + dz) for x, y, z in q]


def overlay(name, expect, floor=FLOOR, wall=WALL, floor_hide=(0,), wall_hide=(1,), map_hash="auto", units=None, blend=False, wall_uv1=True, wall_lm=LM,
            lm_file=True, extra_pieces=None, exit_code=None, ext_required=None, fog=None, bloom=None):
    g = synthmap.Ovl(MAP, map_hash, units, fog, bloom)
    if ext_required:
        g.j["extensionsRequired"] = list(ext_required)
    g.quad(floor, "floor", hide=list(floor_hide), mat=g.material("floor", blend=blend))
    g.quad(wall, "wall", hide=list(wall_hide), uv1=wall_uv1, lightmap=wall_lm)
    if extra_pieces:
        extra_pieces(g)
    files = {OV: g.bytes()}
    if lm_file:
        files[LM] = synthmap.hdr()
    case(name, files, expect, exit_code, pending=OVL_PENDING)


overlay("overlay-ok", [], wall=shift(WALL, dx=1), exit_code=0)                                    # the wall 1 unit behind its plane
overlay("overlay-wall-8-behind-ok", [], wall=shift(WALL, dx=8), exit_code=0)                       # the wall exactly 8 units behind within reach: the limit (rule of 2026-12-04)
overlay("overlay-wall-9-behind", [(OV, 0, "error", "node 'wall': 9.00 units behind the BSP plane of face 1 (walls within reach sit on it or up to 8 units behind")],
        wall=shift(WALL, dx=9))
overlay("overlay-extensions-required", [(OV, 0, "error", "extensionsRequired lists KHR_materials_clearcoat")], ext_required=["KHR_materials_clearcoat"])
overlay("overlay-lights-required-warns", [(OV, 0, "warning", "extensionsRequired lists KHR_lights_punctual")], ext_required=["KHR_lights_punctual"], exit_code=0)
overlay("overlay-lightmap-path-too-long", [(OV, 0, "error", "node 'wall': lightmap path is 73 characters (the engine's limit is 63")], wall_lm="maps/t_ovl.overlay/" + "l" * 50 + ".hdr")
overlay("overlay-hash-wrong", [(OV, 0, "error", "map_sha256 does not match maps/t_ovl.bsp")], map_hash="0" * 64)
overlay("overlay-hash-missing", [(OV, 0, "error", "asset.extras.kingpin.map_sha256 is missing")], map_hash=None)
overlay("overlay-hash-not-hex", [(OV, 0, "error", "map_sha256 must be 64 hexadecimal digits")], map_hash="nope")
overlay("overlay-hide-out-of-range", [(OV, 0, "error", "node 'wall': hidden face 99 is out of range (the map has 4 faces)")], wall_hide=(99,))
overlay("overlay-hide-sky", [(OV, 0, "error", "node 'wall': hidden face 2 is a sky face")], wall_hide=(1, 2))
overlay("overlay-blend-material", [(OV, 0, "error", "material 'floor': alphaMode BLEND is not supported on an overlay")], blend=True)
overlay("overlay-lightmap-missing-key", [(OV, 0, "error", "node 'wall': has TEXCOORD_1 but no extras.kingpin.lightmap")], wall_lm=None)
overlay("overlay-lightmap-missing-file", [(OV, 0, "error", "node 'wall': lightmap maps/t_ovl.overlay/lm0.hdr does not exist")], lm_file=False)
overlay("overlay-lightmap-no-uv1", [(OV, 0, "error", "node 'wall': extras.kingpin.lightmap needs TEXCOORD_1")], wall_uv1=False)
overlay("overlay-floor-above", [(OV, 0, "error", "node 'floor': 2.00 units above the BSP plane of face 0 (floors sit exactly on it)")], floor=shift(FLOOR, dz=2))
overlay("overlay-floor-below", [(OV, 0, "error", "node 'floor': 2.00 units below the BSP plane of face 0 (floors sit exactly on it)")], floor=shift(FLOOR, dz=-2))
overlay("overlay-wall-in-front", [(OV, 0, "error", "node 'wall': 1.50 units in front of the BSP plane of face 1 (walls within reach sit on it or up to 8 units behind, never in front)")],
        wall=shift(WALL, dx=-1.5))
overlay("overlay-units-metres", [(OV, 0, "error", "asset.extras.kingpin.units is \"metres\": overlay files are in Kingpin units")], units="metres")


def free_piece(g):
    g.quad(shift(SKYQ, dz=-4), "vault", hide=[], free=True)                                        # out of reach: no placement rule


overlay("overlay-free-piece-ok", [], wall=shift(WALL, dx=0.5), extra_pieces=free_piece, exit_code=0)

# fog per overlay and water pieces (design 25.13, 2026-12-04): asset.extras.kingpin.fog; a water material (extras.kingpin.water, alphaMode BLEND) may hide the
# map's water / translucent faces and is drawn lit in the translucent pass
overlay("overlay-fog-off-ok", [], fog="off", exit_code=0)
overlay("overlay-fog-ok", [], fog={"color": [0.1, 0.1, 0.12], "density": 0.0005}, exit_code=0)
overlay("overlay-fog-bad-value", [(OV, 0, "error", "asset.extras.kingpin.fog must be \"off\" or")], fog="none")
overlay("overlay-fog-colour-range", [(OV, 0, "error", "asset.extras.kingpin.fog.color must be an array of 3 numbers 0..1")], fog={"color": [1.5, 0, 0], "density": 0.001})
overlay("overlay-fog-no-density", [(OV, 0, "error", "asset.extras.kingpin.fog needs both color and density")], fog={"color": [0.1, 0.1, 0.1]})
# bloom per map (design 26.4): an object, every member optional, the cvars' ranges
overlay("overlay-bloom-ok", [], bloom={"strength": 0.6, "threshold": 0.8, "radius": 3}, exit_code=0)
overlay("overlay-bloom-empty-ok", [], bloom={}, exit_code=0)
overlay("overlay-bloom-not-object", [(OV, 0, "error", "asset.extras.kingpin.bloom must be an object")], bloom="on")
overlay("overlay-bloom-unknown-key", [(OV, 0, "error", "unknown key asset.extras.kingpin.bloom.knee")], bloom={"knee": 0.1})
overlay("overlay-bloom-range", [(OV, 0, "error", "asset.extras.kingpin.bloom.radius must be a number 0.5..25")], bloom={"radius": 40})


def water_piece(water=True, blend=True, hide=(3,), opacity=0.5):
    def add(g):
        g.quad(WATERQ, "water", hide=list(hide), uv1=True, lightmap=LM, mat=g.material("water", blend=blend, water=water, opacity=opacity))
    return add


def plain_piece_on_water(g):
    g.quad(WATERQ, "lid", hide=[3])


overlay("overlay-water-ok", [], extra_pieces=water_piece({"flow": 16, "warp": True}), exit_code=0)
overlay("overlay-water-true-ok", [], extra_pieces=water_piece(True), exit_code=0)
overlay("overlay-hide-water", [(OV, 0, "error", "node 'lid': hidden face 3 is water or translucent (only a piece with a water material may hide it)")],
        extra_pieces=plain_piece_on_water)
overlay("overlay-water-needs-blend", [(OV, 0, "error", "material 'water': extras.kingpin.water needs alphaMode BLEND")], extra_pieces=water_piece(blend=False))
overlay("overlay-water-unknown-key", [(OV, 0, "error", "material 'water': unknown key extras.kingpin.water.speed")], extra_pieces=water_piece({"speed": 3}))
overlay("overlay-water-warp-type", [(OV, 0, "error", "material 'water': water.warp is not a boolean")], extra_pieces=water_piece({"warp": 1}))
# design 25.15 (2026-12-05): a flow beyond +-4096 texels/s refuses the overlay (water_v3: variant B with its speeds x20 for a slowed demo drew as 1999, and the
# one refusal line never reached the screen); the limit itself is allowed
overlay("overlay-water-flow-range", [(OV, 0, "error", "material 'water': water.flow is not a number -4096..4096 (texels per second)")],
        extra_pieces=water_piece({"flow": 5119.36}))
overlay("overlay-water-flow-range-negative", [(OV, 0, "error", "material 'water': water.flow is not a number -4096..4096 (texels per second)")],
        extra_pieces=water_piece({"flow": -4097}))
overlay("overlay-water-flow-type", [(OV, 0, "error", "material 'water': water.flow is not a number -4096..4096 (texels per second)")],
        extra_pieces=water_piece({"flow": "16"}))
overlay("overlay-water-flow-limit-ok", [], extra_pieces=water_piece({"flow": -4096}), exit_code=0)


# drip emitters (design 25.16, 2026-12-05): extras.kingpin.drip on a node without a mesh; the wording is the engine's (gl_rovl.c OVL_DripKey / OVL_NodeKeys)
def drip_node(drip, name="leak", mesh_piece=False, key="drip"):
    def add(g):
        if mesh_piece:
            g.quad(shift(FLOOR, dz=-8), name, hide=[], extras={"kingpin": {key: drip, "free": True}})     # free (out of reach): only the drip key is at stake
            return
        g.j["nodes"].append({"name": name, "translation": [32, 48, -32], "extras": {"kingpin": {key: drip}}})       # game (32, 32, 48): 32 above the water
        g.j["scenes"][0]["nodes"].append(len(g.j["nodes"]) - 1)
    return add


overlay("overlay-drip-ok", [], extra_pieces=drip_node({"rate": 1.5, "jitter": 0.6, "size": 0.5, "color": [0.55, 0.6, 0.6], "alpha": 0.6, "streak": 5,
                                                       "splash": 6, "splash_speed": 1, "ring": True, "lit": True, "brightness": 4, "fall": 32}), exit_code=0)
overlay("overlay-drip-defaults-ok", [], extra_pieces=drip_node({}), exit_code=0)
overlay("overlay-drip-rate-range", [(OV, 0, "error", "node 'leak': drip.rate must be a number 0.01..20 (drops per second)")], extra_pieces=drip_node({"rate": 50}))
overlay("overlay-drip-unknown-key", [(OV, 0, "error", "node 'leak': unknown key extras.kingpin.drip.colour")], extra_pieces=drip_node({"colour": [1, 1, 1]}))
overlay("overlay-drip-splash-type", [(OV, 0, "error", "node 'leak': drip.splash must be an integer 0..32 (droplets per impact)")], extra_pieces=drip_node({"splash": 2.5}))
overlay("overlay-drip-ring-type", [(OV, 0, "error", "node 'leak': drip.ring must be true or false")], extra_pieces=drip_node({"ring": 1}))
overlay("overlay-drip-not-object", [(OV, 0, "error", "node 'leak': extras.kingpin.drip must be an object")], extra_pieces=drip_node(2))
overlay("overlay-drip-on-piece", [(OV, 0, "error", "piece 'pipe': extras.kingpin.drip goes on an empty node (no mesh), not on a piece")],
        extra_pieces=drip_node({}, name="pipe", mesh_piece=True))
overlay("overlay-empty-node-unknown-key", [(OV, 0, "error", "node 'leak': unknown key extras.kingpin.lamp (a node without a mesh takes only drip)")],
        extra_pieces=drip_node(1, key="lamp"))


# rippled water (design 25.14): a normalTexture on the water material, the overlay's KHR_lights_punctual lights for the highlights
FLATN = synth.png_px(4, 4, [(128, 128, 255, 255)] * 16)
GREYN = synth.png_px(4, 4, [(128, 128, 128, 255)] * 16)


def ripple_piece(water=None, normal=FLATN, light=True, nt=None, rough=0.2):
    """a water piece whose material has a normalTexture (embedded PNG `normal`, None: no normalTexture) and, with `light`, a point light node"""
    def add(g):
        kw = {}
        if normal is not None:
            t = {"index": g.texture(g.image(normal, name="ripple"))}
            t.update(nt or {})
            kw["normalTexture"] = t
        m = g.material("water", blend=True, water=water if water is not None else {"specular": [16, 24, 48]}, opacity=0.5, **kw)
        g.j["materials"][m]["pbrMetallicRoughness"]["roughnessFactor"] = rough
        g.quad(WATERQ, "water", hide=[3], uv1=True, lightmap=LM, mat=m)
        if light:
            g.j.setdefault("extensions", {})["KHR_lights_punctual"] = {"lights": [{"type": "point", "color": [1, 0.63, 0.3], "intensity": 3.26e6}]}
            g.j.setdefault("extensionsUsed", []).append("KHR_lights_punctual")
            g.j["nodes"].append({"name": "lamp", "translation": [32, 112, -32], "extensions": {"KHR_lights_punctual": {"light": 0}}})
            g.j["scenes"][0]["nodes"].append(len(g.j["nodes"]) - 1)
    return add


overlay("overlay-water-ripple-ok", [], extra_pieces=ripple_piece({"flow": 16, "specular": [16, 24, 48], "ripple": {"scroll": [[0.06, 0], [0.03, 0.01]], "tiling": [2, 3.3]}}),
        exit_code=0)
overlay("overlay-water-ripple-defaults-ok", [], extra_pieces=ripple_piece(True), exit_code=0)
overlay("overlay-water-ripple-no-lights", [(OV, 0, "warning", "material 'water': rippled water but the overlay has no KHR_lights_punctual light")],
        extra_pieces=ripple_piece(light=False), exit_code=0)
overlay("overlay-water-specular-needs-normal", [(OV, 0, "error", "material 'water': water.specular needs a normalTexture on the material")],
        extra_pieces=ripple_piece(normal=None))
overlay("overlay-water-specular-type", [(OV, 0, "error", "material 'water': water.specular is not a number or [r, g, b] 0..10000")],
        extra_pieces=ripple_piece({"specular": "bright"}))
overlay("overlay-water-ripple-scroll", [(OV, 0, "error", "material 'water': water.ripple.scroll is not [[u, v], [u, v]]")],
        extra_pieces=ripple_piece({"ripple": {"scroll": [0.06, 0]}}))
overlay("overlay-water-ripple-unknown-key", [(OV, 0, "error", "material 'water': unknown key extras.kingpin.water.ripple.speed")],
        extra_pieces=ripple_piece({"ripple": {"speed": 2}}))
overlay("overlay-water-normal-texcoord", [(OV, 0, "error", "material 'water': the normal texture uses TEXCOORD_1 (it must use TEXCOORD_0)")],
        extra_pieces=ripple_piece(nt={"texCoord": 1}))
overlay("overlay-water-normal-transform", [(OV, 0, "error", "material 'water': KHR_texture_transform on a water normalTexture is not supported")],
        extra_pieces=ripple_piece(nt={"extensions": {"KHR_texture_transform": {"scale": [2, 2]}}}))
overlay("overlay-water-normal-height-map", [(OV, 0, "error", "material 'water': normal texture: every texel is grey")], extra_pieces=ripple_piece(normal=GREYN))
overlay("overlay-water-roughness-range", [(OV, 0, "error", "material 'water': roughnessFactor 1.5 is outside 0..1")], extra_pieces=ripple_piece(rough=1.5))


# relief (design 25.17, 2026-12-05): a normalTexture on an opaque lit material: the lightmap redistributed by the overlay's lamps
def bump_png(flip_green=False, n=32):
    """a seamless normal map made from a height field (OpenGL / +Y up; flip_green: the DirectX convention)"""
    import math
    px = []
    for y in range(n):
        for x in range(n):
            # h = 0.25 n / 2pi x sin (2 pi 2 x / n) sin (2 pi 3 y_up / n), y_up = -y: slopes p = -dh/dx, q = -dh/dy_up
            ax, ay = 2 * math.pi * 2 / n, 2 * math.pi * 3 / n
            hx = 0.25 * n / (2 * math.pi) * ax * math.cos(ax * x) * math.sin(ay * -y)
            hy = 0.25 * n / (2 * math.pi) * ay * math.sin(ax * x) * math.cos(ay * -y)
            v = (-hx, -hy, 1.0)
            ln = math.sqrt(sum(c * c for c in v))
            r, g, b = (int(round((c / ln * 0.5 + 0.5) * 255)) for c in v)
            px.append((r, 255 - g if flip_green else g, b, 255))
    return synth.png_px(n, n, px)


BUMPN = bump_png()
BUMPN_DX = bump_png(True)


def relief_piece(normal=BUMPN, light=True, nt=None, relief=None, rough=None, unlit=False, tangent=None, flat_uv=False):
    """a brick piece 4 units behind the wall (free: no placement rule), lit, whose material has a normalTexture (embedded PNG `normal`, None: none),
    extras.kingpin.relief = `relief`; tangent: the TANGENT values (4 x 4 floats) to add; flat_uv: every TEXCOORD_0 the same (no UV area)"""
    def add(g):
        kw = {}
        if normal is not None:
            t = {"index": g.texture(g.image(normal, name="bricks_normal"))}
            t.update(nt or {})
            kw["normalTexture"] = t
        ex = {}
        if relief is not None:
            ex["relief"] = relief
        if unlit:
            ex["unlit"] = True
        if ex:
            kw["extras"] = {"kingpin": ex}
        m = g.material("bricks", **kw)
        if rough is not None:
            g.j["materials"][m]["pbrMetallicRoughness"]["roughnessFactor"] = rough
        g.quad(shift(WALL, dx=4), "bricks", hide=[], uv1=True, lightmap=LM, mat=m, free=True)
        prim = g.j["meshes"][-1]["primitives"][0]
        if tangent is not None:
            prim["attributes"]["TANGENT"] = g.accessor(b"".join(struct.pack("<4f", *t) for t in tangent), 5126, 4, "VEC4")
        if flat_uv:
            prim["attributes"]["TEXCOORD_0"] = g.accessor(struct.pack("<2f", 0.5, 0.5) * 4, 5126, 4, "VEC2")
        if light:
            g.j.setdefault("extensions", {})["KHR_lights_punctual"] = {"lights": [{"type": "point", "color": [1, 0.63, 0.3], "intensity": 3.26e6}]}
            g.j.setdefault("extensionsUsed", []).append("KHR_lights_punctual")
            g.j["nodes"].append({"name": "lamp", "translation": [32, 32, -32], "extensions": {"KHR_lights_punctual": {"light": 0}}})
            g.j["scenes"][0]["nodes"].append(len(g.j["nodes"]) - 1)
    return add


overlay("overlay-relief-ok", [], extra_pieces=relief_piece(relief={"direct": 0.8, "specular": [16, 24, 48]}, rough=0.45), exit_code=0)
overlay("overlay-relief-defaults-ok", [], extra_pieces=relief_piece(), exit_code=0)
overlay("overlay-relief-flat-ok", [], extra_pieces=relief_piece(normal=FLATN), exit_code=0)
overlay("overlay-relief-tangent-ok", [], extra_pieces=relief_piece(tangent=[(1, 0, 0, 1)] * 4), exit_code=0)
overlay("overlay-relief-no-lights", [(OV, 0, "warning", "material 'bricks': a normal map but the overlay has no KHR_lights_punctual light")],
        extra_pieces=relief_piece(light=False), exit_code=0)
overlay("overlay-relief-directx-green", [(OV, 0, "error", "material 'bricks': normal texture: the map's slopes are not a height field read with +Y up")],
        extra_pieces=relief_piece(normal=BUMPN_DX))
overlay("overlay-relief-height-map", [(OV, 0, "error", "material 'bricks': normal texture: every texel is grey")], extra_pieces=relief_piece(normal=GREYN))
overlay("overlay-relief-scale-range", [(OV, 0, "error", "material 'bricks': normalTexture.scale 12 is not 0..10")], extra_pieces=relief_piece(nt={"scale": 12}))
overlay("overlay-relief-texcoord", [(OV, 0, "error", "material 'bricks': the normal texture uses TEXCOORD_1 (it must use TEXCOORD_0, the base colour's)")],
        extra_pieces=relief_piece(nt={"texCoord": 1}))
overlay("overlay-relief-transform", [(OV, 0, "error", "material 'bricks': KHR_texture_transform on a normalTexture is not supported")],
        extra_pieces=relief_piece(nt={"extensions": {"KHR_texture_transform": {"scale": [2, 2]}}}))
overlay("overlay-relief-needs-normal", [(OV, 0, "error", "material 'bricks': extras.kingpin.relief needs a normalTexture on the material")],
        extra_pieces=relief_piece(normal=None, relief={"direct": 1}))
overlay("overlay-relief-unknown-key", [(OV, 0, "error", "material 'bricks': unknown key extras.kingpin.relief.strength")],
        extra_pieces=relief_piece(relief={"strength": 2}))
overlay("overlay-relief-direct-range", [(OV, 0, "error", "material 'bricks': relief.direct is not a number 0..4")], extra_pieces=relief_piece(relief={"direct": 5}))
overlay("overlay-relief-specular-type", [(OV, 0, "error", "material 'bricks': relief.specular is not a number or [r, g, b] 0..10000")],
        extra_pieces=relief_piece(relief={"specular": [1, 2]}))
overlay("overlay-relief-roughness-range", [(OV, 0, "error", "material 'bricks': roughnessFactor 2 is outside 0..1")], extra_pieces=relief_piece(rough=2))
overlay("overlay-relief-tangent-w", [(OV, 0, "error", "material 'bricks': TANGENT of vertex 0 has an xyz length of 1 and w = 0.5")],
        extra_pieces=relief_piece(tangent=[(1, 0, 0, 0.5)] * 4))
overlay("overlay-relief-tangent-handedness", [(OV, 0, "error", "material 'bricks': TANGENT: the corners of triangle 0 have different handedness")],
        extra_pieces=relief_piece(tangent=[(1, 0, 0, 1), (1, 0, 0, -1), (1, 0, 0, 1), (1, 0, 0, 1)]))
overlay("overlay-relief-no-uv-area", [(OV, 0, "warning", "material 'bricks': 2 triangles have no TEXCOORD_0 area")], extra_pieces=relief_piece(flat_uv=True),
        exit_code=0)
overlay("overlay-relief-unlit", [(OV, 0, "warning", "material 'bricks': a normal map on an unlit material is not applied"),
                                 (OV, 0, "warning", "node 'bricks': every material of the piece is unlit")],
        extra_pieces=relief_piece(unlit=True), exit_code=0)

# world texture normal maps & water ripples in .tga.props (KPX plain-BSP path)
TP = "textures/t/a.tga.props"
case("props-world-normal-ok", {
    TP: TXT("normal texture = textures/t/a_n.png\nnormal scale = 1.2\nrelief direct = 0.7\nrelief specular = 1, 0.9, 0.8\n"),
    "textures/t/a_n.png": BUMPN,
}, [], exit_code=0)
case("props-world-water-ripple-ok", {
    TP: TXT("normal texture = textures/t/sea_n.png\nripple tiling = 2.0, 3.3\nripple scroll = 0.04, -0.02, -0.02, 0.03\n"),
    "textures/t/sea_n.png": FLATN,
}, [], exit_code=0)
case("props-world-normal-none", {TP: TXT("normal texture = none\n")}, [], exit_code=0)
case("props-world-normal-missing", {TP: TXT("normal texture = textures/t/missing_n.png\n")},
     [(TP, 1, "error", "no such file")])
case("props-world-normal-grey", {
    TP: TXT("normal texture = textures/t/grey_n.png\n"),
    "textures/t/grey_n.png": GREYN,
}, [(TP, 1, "error", "every texel is grey")])
case("props-world-normal-directx", {
    TP: TXT("normal texture = textures/t/dx_n.png\n"),
    "textures/t/dx_n.png": BUMPN_DX,
}, [(TP, 1, "error", "DirectX")])
case("props-world-normal-in-model", {
    T + "one.md2.props": TXT("normal texture = textures/t/a_n.png\nripple tiling = 2\n"),
}, [(T + "one.md2.props", 1, "error", "belong in the image's own .props"),
    (T + "one.md2.props", 2, "error", "belong in the image's own .props")])
case("props-world-normal-range", {
    TP: TXT("normal scale = 12\nrelief direct = 5\nripple tiling = 0\nripple scroll = 0.1\n"),
}, [(TP, 1, "error", "number out of range"),
    (TP, 2, "error", "number out of range"),
    (TP, 3, "error", "number out of range"),
    (TP, 4, "error", "wrong count of numbers")])


# detail (design 25.20): extras.kingpin.detail on a lit opaque material: a tiling colour modulation (mean mid-grey) and / or detail normal map, drawn in
# the relief pass with a fade-out by distance
def grain_png(mean=128, amp=40, n=16):
    """a seamless grey grain tile centred on `mean` (a detail colour tile)"""
    import math
    px = []
    for y in range(n):
        for x in range(n):
            v = int(round(mean + amp * math.sin(2 * math.pi * 3 * x / n) * math.cos(2 * math.pi * 2 * y / n)))
            px.append((v, v, v, 255))
    return synth.png_px(n, n, px)


GRAIN = grain_png()
DARK = grain_png(mean=40, amp=10)


def detail_piece(detail=None, colour=GRAIN, normal=BUMPN, light=True, relief_nt=None, relief=None, water=False, unlit=False, missing_uri=False):
    """a brick piece (free) whose material has extras.kingpin.detail; `detail` = the object, its "texture" / "normal" members filled with the embedded
    `colour` / `normal` images when they are True; relief_nt: also a normalTexture (embedded PNG); missing_uri: the texture's image is a missing file"""
    def add(g):
        d = dict(detail or {})
        if d.get("texture") is True:
            if missing_uri:
                g.j.setdefault("images", []).append({"uri": "t_ovl.overlay/missing_grain.png"})
                g.j.setdefault("textures", []).append({"source": len(g.j["images"]) - 1})
                d["texture"] = {"index": len(g.j["textures"]) - 1}
            else:
                d["texture"] = {"index": g.texture(g.image(colour, name="grain"))}
        if isinstance(d.get("normal"), dict) and d["normal"].get("index") is True:
            d["normal"] = dict(d["normal"], index=g.texture(g.image(normal, name="grain_normal")))
        ex = {"detail": d}
        if relief is not None:
            ex["relief"] = relief
        if unlit:
            ex["unlit"] = True
        kw = {"extras": {"kingpin": ex}}
        if relief_nt is not None:
            kw["normalTexture"] = {"index": g.texture(g.image(relief_nt, name="bricks_normal"))}
        if water:
            ex["water"] = True
            m = g.material("bricks", blend=True, **kw)
        else:
            m = g.material("bricks", **kw)
        g.quad(shift(WALL, dx=4), "bricks", hide=[], uv1=True, lightmap=LM, mat=m, free=True)
        if light:
            g.j.setdefault("extensions", {})["KHR_lights_punctual"] = {"lights": [{"type": "point", "color": [1, 0.63, 0.3], "intensity": 3.26e6}]}
            g.j.setdefault("extensionsUsed", []).append("KHR_lights_punctual")
            g.j["nodes"].append({"name": "lamp", "translation": [32, 32, -32], "extensions": {"KHR_lights_punctual": {"light": 0}}})
            g.j["scenes"][0]["nodes"].append(len(g.j["nodes"]) - 1)
    return add


DFULL = {"texture": True, "normal": {"index": True, "scale": 1.5}, "tiling": [26.7, 16.7], "strength": [1, 0.8], "fade": [96, 256]}
overlay("overlay-detail-ok", [], extra_pieces=detail_piece(DFULL), exit_code=0)
overlay("overlay-detail-colour-only-ok", [], extra_pieces=detail_piece({"texture": True, "tiling": 8}, light=False), exit_code=0)
overlay("overlay-detail-with-relief-ok", [], extra_pieces=detail_piece({"texture": True, "normal": {"index": True}}, relief_nt=BUMPN, relief={"direct": 0.9}),
        exit_code=0)
overlay("overlay-detail-relief-from-detail-normal-ok", [], extra_pieces=detail_piece({"normal": {"index": True}}, relief={"direct": 0.9}), exit_code=0)
overlay("overlay-detail-not-object", [(OV, 0, "error", "material 'bricks': detail is not an object {texture, normal, tiling, strength, fade}")],
        extra_pieces=lambda g: g.quad(shift(WALL, dx=4), "bricks", hide=[], uv1=True, lightmap=LM, free=True,
                                      mat=g.material("bricks", extras={"kingpin": {"detail": "grain.png"}})))
overlay("overlay-detail-empty", [(OV, 0, "error", "material 'bricks': detail needs a texture or a normal (or both)")], extra_pieces=detail_piece({"tiling": 4}))
overlay("overlay-detail-unknown-key", [(OV, 0, "error", "material 'bricks': unknown key extras.kingpin.detail.scale")],
        extra_pieces=detail_piece({"texture": True, "scale": 2}))
overlay("overlay-detail-texture-not-textureinfo", [(OV, 0, "error", "material 'bricks': detail.texture is not an object {\"index\": n} (a glTF textureInfo)")],
        extra_pieces=detail_piece({"texture": "grain.png"}))
overlay("overlay-detail-texture-index-range", [(OV, 0, "error", "material 'bricks': detail.texture.index is not a texture of the file")],
        extra_pieces=detail_piece({"texture": {"index": 99}}))
overlay("overlay-detail-missing-file", [(OV, 0, "error", "material 'bricks': detail texture maps/t_ovl.overlay/missing_grain.png does not exist")],
        extra_pieces=detail_piece({"texture": True}, missing_uri=True))
overlay("overlay-detail-tiling-range", [(OV, 0, "error", "material 'bricks': detail.tiling is not a number or [s, t] 0.01..4096")],
        extra_pieces=detail_piece({"texture": True, "tiling": 0}))
overlay("overlay-detail-tiling-type", [(OV, 0, "error", "material 'bricks': detail.tiling is not a number or [s, t] 0.01..4096")],
        extra_pieces=detail_piece({"texture": True, "tiling": [1, 2, 3]}))
overlay("overlay-detail-strength-range", [(OV, 0, "error", "material 'bricks': detail.strength is not a number or [colour, normal] 0..4")],
        extra_pieces=detail_piece({"texture": True, "strength": 5}))
overlay("overlay-detail-fade-order", [(OV, 0, "error", "material 'bricks': detail.fade is not [start, end] with 0 <= start < end")],
        extra_pieces=detail_piece({"texture": True, "fade": [256, 96]}))
overlay("overlay-detail-normal-scale-range", [(OV, 0, "error", "material 'bricks': detail.normal.scale is not a number 0..10")],
        extra_pieces=detail_piece({"normal": {"index": True, "scale": 11}}))
overlay("overlay-detail-not-centred", [(OV, 0, "error", "material 'bricks': detail texture: the mean of its red channel is 0.16; a detail texture modulates")],
        extra_pieces=detail_piece({"texture": True}, colour=DARK))
overlay("overlay-detail-normal-height-map", [(OV, 0, "error", "material 'bricks': detail normal texture: every texel is grey")],
        extra_pieces=detail_piece({"normal": {"index": True}}, normal=GREYN))
overlay("overlay-detail-normal-directx", [(OV, 0, "error", "material 'bricks': detail normal texture: the map's slopes are not a height field read with +Y up")],
        extra_pieces=detail_piece({"normal": {"index": True}}, normal=BUMPN_DX))
overlay("overlay-detail-normal-no-lights", [(OV, 0, "warning", "material 'bricks': a detail normal map but the overlay has no KHR_lights_punctual light")],
        extra_pieces=detail_piece({"normal": {"index": True}}, light=False), exit_code=0)
overlay("overlay-detail-on-water", [(OV, 0, "error", "material 'bricks': extras.kingpin.detail is for lit opaque or MASK materials (not water, not unlit")],
        extra_pieces=detail_piece({"texture": True}, water=True, light=False))
overlay("overlay-detail-relief-needs-a-normal", [(OV, 0, "error", "material 'bricks': extras.kingpin.relief needs a normalTexture or a detail.normal")],
        extra_pieces=detail_piece({"texture": True}, relief={"direct": 1}))

# dressing (kp_overlay_rules; the overlay rules): a piece without hide_faces (not free, not water) is dressing. Within reach every
# point of it lies at most 8 units from the nearest BSP surface that is not a floor (here the wall, plane x = 64). EXCEPTION (2026-12-05): a FLAT FILM (silt,
# sludge, scum, paper) lying on the floor or the water, at most 1 unit above it and facing up, may reach any width: it is walked over, not through. Judged per
# connected part, so a block with a flat top is not a film. The water here is face 3 (z = 16).
def dressing_piece(quads, name="silt"):
    """one piece (one mesh node, one primitive per quad) without hide_faces"""
    def add(g):
        g.quads(quads, name, hide=[])
    return add


def flat(x0, y0, x1, y1, z):
    return [(x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z)]


def block(x0, y0, x1, y1, z0, z1):
    """a closed box without a bottom (the faces share their corner positions: one connected part): a flat top and four sides"""
    return [flat(x0, y0, x1, y1, z1),
            [(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)], [(x1, y0, z0), (x1, y1, z0), (x1, y1, z1), (x1, y0, z1)],
            [(x1, y1, z0), (x0, y1, z0), (x0, y1, z1), (x1, y1, z1)], [(x0, y1, z0), (x0, y0, z0), (x0, y0, z1), (x0, y1, z1)]]


DRESS = "dressing stands more than 36 units from the nearest wall"
overlay("overlay-dressing-film-wide-ok", [], extra_pieces=dressing_piece([flat(2, 4, 62, 60, 16.5)]), exit_code=0)            # 62 u from the wall, 0.5 over the water
overlay("overlay-dressing-film-2-high", [(OV, 0, "error", "node 'silt': " + DRESS)], extra_pieces=dressing_piece([flat(2, 4, 62, 60, 18)]))   # the same 2 u up
overlay("overlay-dressing-vertical", [(OV, 0, "error", "node 'board': " + DRESS)],
        extra_pieces=dressing_piece([[(20, 8, 16), (20, 56, 16), (20, 56, 40), (20, 8, 40)]], name="board"))                      # standing in the room
overlay("overlay-dressing-near-wall-ok", [], extra_pieces=dressing_piece([[(58, 8, 16), (58, 56, 16), (58, 56, 40), (58, 8, 40)]], name="pipe"),
        exit_code=0)                                                                                                             # 6 u off the wall: the 8 u rule
overlay("overlay-dressing-block-flat-top", [(OV, 0, "error", "node 'crate': " + DRESS)],
        extra_pieces=dressing_piece(block(10, 10, 40, 40, 16, 22), name="crate"))                                               # its top alone would be no film either

# ---------------------------------------------------------------------------------------------------------------- the walk
case("nothing-to-validate", {"readme.txt": b"x"}, [("", 0, "warning", "nothing to validate")], exit_code=0)
case("unknown-folder", {"stuff/a.png": synth.png()}, [("stuff/a.png", 0, "warning", "skipped"), ("", 0, "warning", "nothing to validate")], exit_code=0)


def write(root, files):
    for rel, data in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, "wb").write(data)


def run_case(exe, tmp, c, show):
    name, files, args, expect, exit_code, skip, pending = c
    if skip:
        return "skip", skip
    root = os.path.join(tmp, name)
    mod = os.path.join(root, "mod")
    write(mod, files)
    r = subprocess.run([exe, "--game", os.path.join(tmp, "game")] + args + [mod], capture_output=True, text=True)
    got = []
    prefix = mod.replace("\\", "/") + "/"
    for line in r.stdout.splitlines():
        line = line.replace("\\", "/")
        if line.startswith(prefix):
            line = line[len(prefix):]
        got.append(line)
    if show:
        print("== %s (exit %d)" % (name, r.returncode))
        for line in got:
            print("   " + line)
        for line in r.stderr.splitlines():
            print("   [stderr] " + line)
        return "show", ""
    if exit_code is None:
        exit_code = 2 if any(e[2] == "error" for e in expect) else (1 if args == ["--strict"] and expect else 0)
    problems = []
    if r.returncode != exit_code:
        problems.append("exit code %d, expected %d" % (r.returncode, exit_code))
    left = list(got)
    for f, ln, sev, frag in expect:
        want = "%s:%d: %s:" % (f, ln, sev)
        hit = [x for x in left if x.startswith(want) and frag in x] if f else [x for x in left if (":%d: %s:" % (ln, sev)) in x and frag in x]
        if not hit:
            problems.append("missing: %s %s" % (want, frag))
        else:
            left.remove(hit[0])
    for x in left:
        problems.append("unexpected: " + x)
    if pending:
        return ("pending", pending) if problems else ("FAIL", "now passes: remove pending= (%s)" % pending)
    return ("ok", "") if not problems else ("FAIL", "; ".join(problems))


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    show = "--show" in sys.argv
    exe = os.path.abspath(a[0])
    only = set(a[1:])
    tmp = tempfile.mkdtemp(prefix="kpvcorpus_")
    try:
        write(os.path.join(tmp, "game"), GAME)
        counts = {"ok": 0, "FAIL": 0, "skip": 0, "show": 0, "pending": 0}
        for c in CASES:
            if only and c[0] not in only:
                continue
            st, msg = run_case(exe, tmp, c, show)
            counts[st] += 1
            if st in ("FAIL", "skip"):
                print("%-5s %s %s" % (st, c[0], msg))
        print("corpus: %d ok, %d failed, %d skipped, %d pending (%d cases)" % (counts["ok"], counts["FAIL"], counts["skip"], counts["pending"], len(CASES)))
        return 1 if counts["FAIL"] else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
