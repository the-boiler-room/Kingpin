"""mkgltf_conf.py: generated glTF conformance test models (design doc section 20). Nothing here comes from game data.

    python tools/models/mkgltf_conf.py OUTDIR

Writes a mod folder OUTDIR/kpg3/ (models/g3/*.md2 originals, *.glb replacements, *.md2.props) and OUTDIR/list.txt (the r_modeltest
list) and OUTDIR/cases.json: pairs of models whose px tiles must be identical ("same"), must differ ("differ"), or a model whose
lit tile must show one exact colour ("colour"). Each case names the glTF 2.0 / extension section it covers. Checked by
tools/models/gltf_conf_check.py against the pictures of `r_modeltest list.txt PREFIX px gltf`.

The test shape is a 32 x 32 unit plane (two triangles, or two side-by-side quads for the references of the wrap tests), lit through
real (non-table) normals so the replacement takes the smooth lighting path. Every original is a one-frame MD2 without skins; every
replacement's .props says `skin = embedded`, so the tiles show the glTF material's own base colour.

Standard library only.
"""
import json, math, os, struct, sys, zlib

# ---------------------------------------------------------------- files


def png(w, h, px):
    """RGBA bytes (w * h * 4) -> PNG (RGB when opaque)"""
    opaque = all(px[i] == 255 for i in range(3, len(px), 4))
    if opaque:
        ctype = 2
        rows = [bytes(px[(y * w + x) * 4 + c] for x in range(w) for c in range(3)) for y in range(h)]
    else:
        ctype = 6
        rows = [bytes(px[y * w * 4:(y + 1) * w * 4]) for y in range(h)]

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + r for r in rows), 9)) + chunk(b"IEND", b""))


def md2_noskin(num_frames=1):
    """a one-triangle MD2 original without skins (the glTF material's own image is then the skin by default)"""
    num_xyz, num_st, num_tris = 3, 3, 1
    framesize = 40 + 4 * num_xyz
    ofs_skins = 68
    ofs_st = ofs_skins
    ofs_tris = ofs_st + num_st * 4
    ofs_frames = ofs_tris + num_tris * 12
    glcmds = struct.pack("<i", 3) + b"".join(struct.pack("<ffi", s, t, i) for i, (s, t) in enumerate([(0, 0), (1, 0), (1, 1)])) + struct.pack("<i", 0)
    ofs_glcmds = ofs_frames + framesize * num_frames
    ofs_end = ofs_glcmds + len(glcmds)
    hdr = struct.pack("<17i", 0x32504449, 8, 16, 16, framesize, 0, num_xyz, num_st, num_tris, len(glcmds) // 4, num_frames,
                      ofs_skins, ofs_st, ofs_tris, ofs_frames, ofs_glcmds, ofs_end)
    st = b"".join(struct.pack("<hh", s, t) for s, t in [(0, 0), (16, 0), (16, 16)])
    tris = struct.pack("<6h", 0, 1, 2, 0, 1, 2)
    frames = b""
    for f in range(num_frames):
        frames += struct.pack("<3f3f", 0.1, 0.1, 0.1, -12, -12, 0) + ("frame%d" % f).encode().ljust(16, b"\0")
        frames += bytes([0, 0, 0, 0, 255, 0, 0, 0, 255, 255, 0, 0])
    return hdr + st + tris + frames + glcmds


class Glb:
    """a small glTF builder (JSON + one binary buffer)"""

    def __init__(self):
        self.j = {"asset": {"version": "2.0", "generator": "kingpin-source tools/models/mkgltf_conf.py"}, "scene": 0, "scenes": [{"nodes": []}],
                  "nodes": [], "meshes": [], "buffers": [], "bufferViews": [], "accessors": []}
        self.bin = bytearray()

    def view(self, data):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["bufferViews"].append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)})
        self.bin += data
        return len(self.j["bufferViews"]) - 1

    def acc(self, vals, typ, comp=5126, minmax=False):
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[typ]
        flat = [x for v in vals for x in (v if n > 1 else (v,))]
        if comp == 5126:
            data = struct.pack("<%df" % len(flat), *flat)
        else:
            data = struct.pack("<%dH" % len(flat), *flat)
        a = {"bufferView": self.view(data), "componentType": comp, "count": len(vals), "type": typ}
        if minmax:
            a["min"] = [min(v[i] for v in vals) for i in range(n)] if n > 1 else [min(vals)]
            a["max"] = [max(v[i] for v in vals) for i in range(n)] if n > 1 else [max(vals)]
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def image(self, data, name="img"):
        self.j.setdefault("images", []).append({"bufferView": self.view(data), "mimeType": "image/png", "name": name})
        return len(self.j["images"]) - 1

    def texture(self, image, sampler=None):
        t = {"source": image}
        if sampler is not None:
            self.j.setdefault("samplers", []).append(sampler)
            t["sampler"] = len(self.j["samplers"]) - 1
        self.j.setdefault("textures", []).append(t)
        return len(self.j["textures"]) - 1

    def material(self, **kw):
        kw.setdefault("name", "mat%d" % len(self.j.get("materials", [])))
        self.j.setdefault("materials", []).append(kw)
        return len(self.j["materials"]) - 1

    def ext(self, name, required=False):
        self.j.setdefault("extensionsUsed", [])
        if name not in self.j["extensionsUsed"]:
            self.j["extensionsUsed"].append(name)
        if required:
            self.j.setdefault("extensionsRequired", [])
            if name not in self.j["extensionsRequired"]:
                self.j["extensionsRequired"].append(name)

    def prim(self, quads, material=None, uv1=False, targets=None):
        """quads: [(corners [4 x xyz glTF], normal xyz, uv [4 x st], uv1 [4 x st] or None)] -> one primitive (CCW about the normal)"""
        pos, nrm, uv, uvb, idx = [], [], [], [], []
        for q in quads:
            c, n, st = q[0], q[1], q[2]
            st1 = q[3] if len(q) > 3 and q[3] else st
            b = len(pos)
            pos += c
            nrm += [n] * 4
            uv += st
            uvb += st1
            a, bb, cc = c[0], c[1], c[2]
            u = [bb[i] - a[i] for i in range(3)]
            v = [cc[i] - a[i] for i in range(3)]
            fn = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            if sum(fn[i] * n[i] for i in range(3)) >= 0:
                idx += [b, b + 1, b + 2, b, b + 2, b + 3]
            else:
                idx += [b, b + 2, b + 1, b, b + 3, b + 2]
        p = {"attributes": {"POSITION": self.acc(pos, "VEC3", minmax=True), "NORMAL": self.acc(nrm, "VEC3"), "TEXCOORD_0": self.acc(uv, "VEC2")},
             "indices": self.acc(idx, "SCALAR", 5123)}
        if uv1:
            p["attributes"]["TEXCOORD_1"] = self.acc(uvb, "VEC2")
        if material is not None:
            p["material"] = material
        if targets:
            p["targets"] = targets
        return p

    def mesh_node(self, prims, name="m", extras=None, matrix=None, weights=None):
        mesh = {"primitives": prims}
        if weights is not None:
            mesh["weights"] = weights
        self.j["meshes"].append(mesh)
        n = {"name": name, "mesh": len(self.j["meshes"]) - 1}
        if extras is not None:
            n["extras"] = extras
        if matrix is not None:
            n["matrix"] = matrix
        self.j["nodes"].append(n)
        self.j["scenes"][0]["nodes"].append(len(self.j["nodes"]) - 1)
        return len(self.j["nodes"]) - 1

    def gltf(self, name, bin_uri=None, images_as_files=False):
        """the model as a .gltf: {file name: bytes}. bin_uri None: the buffer as a data: URI; images_as_files: every image as its own PNG file"""
        import base64
        files = {}
        j = json.loads(json.dumps(self.j))
        while len(self.bin) % 4:
            self.bin.append(0)
        binb = bytes(self.bin)
        if images_as_files:
            for k, im in enumerate(j.get("images", [])):
                v = j["bufferViews"][im.pop("bufferView")]
                fn = "%s_img%d.png" % (name, k)
                files[fn] = binb[v["byteOffset"]:v["byteOffset"] + v["byteLength"]]
                im.pop("mimeType", None)
                im["uri"] = fn
        if bin_uri:
            j["buffers"] = [{"byteLength": len(binb), "uri": bin_uri}]
            files[bin_uri] = binb
        else:
            j["buffers"] = [{"byteLength": len(binb), "uri": "data:application/octet-stream;base64," + base64.b64encode(binb).decode()}]
        files[name + ".gltf"] = json.dumps(j, indent=1).encode()
        return files

    def bytes(self):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        return (struct.pack("<III", 0x46546C67, 2, total) + struct.pack("<II", len(js), 0x4E4F534A) + js
                + struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin))


# ---------------------------------------------------------------- shapes and images (glTF axes: y up)

S = 16.0
UP = (0.06, 0.9982, 0.0)           # a real (non-table) normal: the smooth lighting path
DOWN = (-0.06, -0.9982, 0.0)


def plane(x0=-S, x1=S, z0=-S, z1=S, n=UP, st=None, st1=None):
    c = [(x0, 0.0, z0), (x1, 0.0, z0), (x1, 0.0, z1), (x0, 0.0, z1)]
    return (c, n, st or [(0, 0), (1, 0), (1, 1), (0, 1)], st1)


def checker(w=4, h=4):
    """w x h distinct opaque colours (row-major, top row first)"""
    px = bytearray()
    for y in range(h):
        for x in range(w):
            px += bytes([40 + 200 * x // max(1, w - 1), 40 + 200 * y // max(1, h - 1), 230 - 180 * ((x + y) % 2), 255])
    return w, h, px


def srgb(x):
    """IEC 61966-2-1 encoding as the engine computes it (Mod_LinearToSrgb, float arithmetic close enough for the test values)"""
    if x <= 0:
        return 0.0
    if x <= 0.0031308:
        return 12.92 * x
    return 1.055 * math.pow(x, 1 / 2.4) - 0.055


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def bake(px, mul):
    out = bytearray(px)
    m = [f32(v) for v in mul]
    for i in range(0, len(out), 4):
        for k in range(4):
            v = int(f32(out[i + k] * m[k]) + 0.5)
            out[i + k] = 0 if v < 0 else 255 if v > 255 else v
    return out


NEAREST = {"magFilter": 9728, "minFilter": 9728}


def model(name, build, frames=1, sidecar=None):
    """(name, glb bytes, the original's frame count, the X.frames text or None)"""
    g = Glb()
    build(g)
    return name, g.bytes(), frames, sidecar


# ---------------------------------------------------------------- cases

def cases_item1():
    """design 20.1, material conformance"""
    out, cases = [], []
    w, h, px = checker()
    tex = png(w, h, px)

    def tex_mat(g, image=tex, sampler=None, **kw):
        t = g.texture(g.image(image), sampler)
        pbr = {"baseColorTexture": {"index": t}, "metallicFactor": 0.0}
        pbr.update(kw.pop("pbr", {}))
        return g.material(pbrMetallicRoughness=pbr, **kw)

    # baseColorFactor x baseColorTexture (glTF 2.0 3.9.2) == the texture with the sRGB-encoded factor baked in by this script
    f = [0.5, 0.8, 0.3, 1.0]
    out.append(model("base_factor", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, pbr={"baseColorFactor": f}))])))
    baked = png(w, h, bake(px, [srgb(f[0]), srgb(f[1]), srgb(f[2]), f[3]]))
    out.append(model("base_factor_ref", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, image=baked))])))
    cases.append({"kind": "same", "a": "base_factor", "b": "base_factor_ref", "tol": 1, "spec": "glTF 2.0 3.9.2 (baseColorFactor multiplies baseColorTexture)"})
    out.append(model("base_tex", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g))])))
    cases.append({"kind": "differ", "a": "base_factor", "b": "base_tex", "spec": "glTF 2.0 3.9.2 (the factor is applied at all)"})
    # the factor alone (no texture) == a solid image of the sRGB-encoded factor
    f2 = [0.2, 0.6, 0.9, 1.0]
    out.append(model("base_factor_only", lambda g: g.mesh_node([g.prim([plane()], g.material(pbrMetallicRoughness={"baseColorFactor": f2, "metallicFactor": 0.0}))])))
    solid = bytearray()
    for i in range(16):
        solid += bytes([int(f32(255 * f32(srgb(v))) + 0.5) for v in f2[:3]] + [255])
    out.append(model("base_factor_only_ref", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, image=png(4, 4, solid)))])))
    cases.append({"kind": "same", "a": "base_factor_only", "b": "base_factor_only_ref", "tol": 1, "spec": "glTF 2.0 3.9.2 (a factor without a texture is the colour)"})
    # doubleSided (3.9.5): a plane facing down, seen from above, drawn with the normal reversed == the same plane facing up
    out.append(model("dsided_down", lambda g: g.mesh_node([g.prim([plane(n=DOWN)], tex_mat(g, doubleSided=True))])))
    out.append(model("single_up", lambda g: g.mesh_node([g.prim([plane(n=UP)], tex_mat(g))])))
    out.append(model("single_down", lambda g: g.mesh_node([g.prim([plane(n=DOWN)], tex_mat(g))])))
    cases.append({"kind": "same", "a": "dsided_down", "b": "single_up", "spec": "glTF 2.0 3.9.5 (no culling; back faces lit with the normal reversed)"})
    cases.append({"kind": "differ", "a": "dsided_down", "b": "single_down", "spec": "glTF 2.0 3.9.5 (a single-sided back face is culled)"})
    # the same with table normals (the BASE shade-table lighting; the back face takes the shade-table formula, 1 + dot or 1 + 0.3 dot, which
    # the table matches to its two-decimal rounding: a difference of a few units is expected, design 11.6)
    out.append(model("dsided_down_table", lambda g: g.mesh_node([g.prim([plane(n=(0.0, -1.0, 0.0))], tex_mat(g, doubleSided=True))])))
    out.append(model("single_up_table", lambda g: g.mesh_node([g.prim([plane(n=(0.0, 1.0, 0.0))], tex_mat(g))])))
    cases.append({"kind": "same", "a": "dsided_down_table", "b": "single_up_table", "tol": 3, "tiles": ["plain", "lerp", "scale", "weapon_nodir", "dimlight"],
                  "spec": "glTF 2.0 3.9.5 with the 1999 shade table (BASE lighting; within the table's rounding)"})
    # sampler wrap (3.8.4.3, MUST): u from 0 to 2 across the plane; the reference splits the plane and gives the right half the clamped /
    # mirrored coordinates. NEAREST filtering (3.8.4.2) on both, so every pixel samples one texel
    two = [(0, 0), (2, 0), (2, 1), (0, 1)]
    out.append(model("wrap_clamp", lambda g: g.mesh_node([g.prim([plane(st=two)], tex_mat(g, sampler=dict(NEAREST, wrapS=33071)))])))
    out.append(model("wrap_clamp_ref", lambda g: g.mesh_node([g.prim([plane(x1=0, st=[(0, 0), (1, 0), (1, 1), (0, 1)]),
                                                                    plane(x0=0, st=[(0.875, 0), (0.875, 0), (0.875, 1), (0.875, 1)])], tex_mat(g, sampler=NEAREST))])))
    cases.append({"kind": "same", "a": "wrap_clamp", "b": "wrap_clamp_ref", "tol": 1, "maxpx": 4, "spec": "glTF 2.0 3.8.4.3 (CLAMP_TO_EDGE, 33071; the reference has a seam: a few seam pixels may differ)"})
    out.append(model("wrap_mirror", lambda g: g.mesh_node([g.prim([plane(st=two)], tex_mat(g, sampler=dict(NEAREST, wrapS=33648)))])))
    out.append(model("wrap_mirror_ref", lambda g: g.mesh_node([g.prim([plane(x1=0, st=[(0, 0), (1, 0), (1, 1), (0, 1)]),
                                                                     plane(x0=0, st=[(1, 0), (0, 0), (0, 1), (1, 1)])], tex_mat(g, sampler=NEAREST))])))
    cases.append({"kind": "same", "a": "wrap_mirror", "b": "wrap_mirror_ref", "tol": 1, "maxpx": 4, "spec": "glTF 2.0 3.8.4.3 (MIRRORED_REPEAT, 33648; the reference has a seam: a few seam pixels may differ)"})
    out.append(model("wrap_repeat", lambda g: g.mesh_node([g.prim([plane(st=two)], tex_mat(g, sampler=NEAREST))])))
    cases.append({"kind": "differ", "a": "wrap_clamp", "b": "wrap_repeat", "spec": "glTF 2.0 3.8.4.3 (the wrap mode is applied at all)"})
    # filters (3.8.4.2, SHOULD): NEAREST is applied; the LINEAR family is the engine's texture mode
    out.append(model("filter_linear", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, sampler={"magFilter": 9729, "minFilter": 9987}))])))
    out.append(model("filter_nearest", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, sampler=NEAREST))])))
    cases.append({"kind": "same", "a": "filter_linear", "b": "base_tex", "spec": "glTF 2.0 3.8.4.2 (LINEAR family = the engine's mode, as without a sampler)"})
    cases.append({"kind": "differ", "a": "filter_nearest", "b": "base_tex", "spec": "glTF 2.0 3.8.4.2 (NEAREST is applied)"})
    # emission (3.9.3; KHR_materials_emissive_strength): a black base colour plus emissiveFactor (1, 0.5, 0): the lit tile shows exactly the
    # sRGB-encoded factor wherever the plane is
    black = png(4, 4, bytes([0, 0, 0, 255]) * 16)
    out.append(model("emis_factor", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, image=black, emissiveFactor=[1.0, 0.5, 0.0]))])))
    sol = bytearray()
    for i in range(16):
        sol += bytes([int(f32(255 * f32(srgb(v))) + 0.5) for v in (1.0, 0.5, 0.0)] + [255])
    out.append(model("emis_factor_ref", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, image=black, emissiveFactor=[1.0, 1.0, 1.0],
                                                                                          emissiveTexture={"index": g.texture(g.image(png(4, 4, sol)))}))])))
    cases.append({"kind": "same", "a": "emis_factor", "b": "emis_factor_ref", "tol": 1, "spec": "glTF 2.0 3.9.3 (emissiveFactor alone = a texture of that colour)"})
    cases.append({"kind": "differ", "a": "emis_factor", "b": "base_tex", "spec": "glTF 2.0 3.9.3 (the emission is drawn at all)"})
    # emissive texture x factor x strength 2 == the texture pre-multiplied by srgb(2) (clamped) with strength 1: KHR_materials_emissive_strength
    em = bytearray()
    for i in range(16):
        em += bytes([30 + 10 * i, 120 - 5 * i, 60 + 4 * i, 255])
    k = srgb(2.0)

    def emis_strength(g):
        g.ext("KHR_materials_emissive_strength")
        t = g.texture(g.image(png(4, 4, em)), NEAREST)
        m = tex_mat(g, image=black, emissiveFactor=[1.0, 1.0, 1.0], emissiveTexture={"index": t}, extensions={"KHR_materials_emissive_strength": {"emissiveStrength": 2.0}})
        g.mesh_node([g.prim([plane()], m)])
    out.append(model("emis_strength", emis_strength))
    out.append(model("emis_tex", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, image=black, emissiveFactor=[1.0, 1.0, 1.0],
                                                                                   emissiveTexture={"index": g.texture(g.image(png(4, 4, em)), NEAREST)}))])))
    emk = bytearray(em)
    for i in range(0, len(emk), 4):
        for c in range(3):
            emk[i + c] = min(255, int(f32(emk[i + c] * f32(k)) + 0.5))
    out.append(model("emis_strength_ref", lambda g: g.mesh_node([g.prim([plane()], tex_mat(g, image=black, emissiveFactor=[1.0, 1.0, 1.0],
                                                                                            emissiveTexture={"index": g.texture(g.image(png(4, 4, emk)), NEAREST)}))])))
    cases.append({"kind": "differ", "a": "emis_strength", "b": "emis_tex", "spec": "KHR_materials_emissive_strength (the strength multiplies the emission)"})
    cases.append({"kind": "same", "a": "emis_strength", "b": "emis_strength_ref", "tol": 2, "tiles": ["plain", "lerp", "dir", "scale"],
                  "spec": "KHR_materials_emissive_strength (texture x factor x strength in display space: x srgb(2) = %.4f, clamped)" % k})
    # KHR_texture_transform: offset, rotation, scale on the base colour texture == the same transform applied to the UVs by this script
    off, rot, scl = (0.25, 0.1), 0.4, (2.0, 1.5)

    def xf(st):
        u, v = st[0] * scl[0], st[1] * scl[1]
        c, s = math.cos(rot), math.sin(rot)
        return (c * u - s * v + off[0], s * u + c * v + off[1])

    def xf_model(g):
        g.ext("KHR_texture_transform")
        t = g.texture(g.image(tex))
        m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t, "extensions": {"KHR_texture_transform": {"offset": list(off), "rotation": rot, "scale": list(scl)}}}, "metallicFactor": 0.0})
        g.mesh_node([g.prim([plane()], m)])
    out.append(model("xf", xf_model))
    out.append(model("xf_ref", lambda g: g.mesh_node([g.prim([plane(st=[xf(s) for s in [(0, 0), (1, 0), (1, 1), (0, 1)]])], tex_mat(g))])))
    cases.append({"kind": "same", "a": "xf", "b": "xf_ref", "tol": 2, "spec": "KHR_texture_transform (offset, rotation, scale: T * R * S)"})
    # texCoord 1 (3.9 textureInfo.texCoord) and the transform's texCoord override: TEXCOORD_0 holds other coordinates
    junk = [(0.3, 0.3), (0.31, 0.3), (0.31, 0.31), (0.3, 0.31)]
    good = [(0, 0), (1, 0), (1, 1), (0, 1)]

    def uv1(g):
        t = g.texture(g.image(tex))
        m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t, "texCoord": 1}, "metallicFactor": 0.0})
        g.mesh_node([g.prim([plane(st=junk, st1=good)], m, uv1=True)])

    def uv_override(g):
        g.ext("KHR_texture_transform")
        t = g.texture(g.image(tex))
        m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t, "texCoord": 0, "extensions": {"KHR_texture_transform": {"texCoord": 1}}}, "metallicFactor": 0.0})
        g.mesh_node([g.prim([plane(st=junk, st1=good)], m, uv1=True)])
    out.append(model("uv1", uv1))
    out.append(model("uv_override", uv_override))
    cases.append({"kind": "same", "a": "uv1", "b": "base_tex", "spec": "glTF 2.0 3.9 textureInfo.texCoord (TEXCOORD_1)"})
    cases.append({"kind": "same", "a": "uv_override", "b": "base_tex", "spec": "KHR_texture_transform texCoord override"})
    # everything at once on a metallic material (the SPEC, ENV and MR shader variants with MATX): must draw (shader variants compile)
    def all_in(g):
        g.ext("KHR_texture_transform")
        g.ext("KHR_materials_emissive_strength")
        t = g.texture(g.image(tex), NEAREST)
        mr = g.texture(g.image(png(4, 4, bytes([0, 128, 255, 255]) * 16)))
        m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t, "extensions": {"KHR_texture_transform": {"scale": [2, 2]}}}, "metallicFactor": 1.0,
                                             "roughnessFactor": 0.4, "metallicRoughnessTexture": {"index": mr}},
                       emissiveFactor=[0.2, 0.1, 0.0], emissiveTexture={"index": t}, doubleSided=True,
                       extensions={"KHR_materials_emissive_strength": {"emissiveStrength": 2.0}})
        g.mesh_node([g.prim([plane(n=DOWN)], m)])
    out.append(model("all_metal", all_in))
    cases.append({"kind": "differ", "a": "all_metal", "b": "dsided_down", "spec": "all of 20.1 on a metallic material (SPEC / ENV / MR variants with MATX build and draw)"})
    return out, cases

def cases_item2():
    """design 20.2, morph targets driven by the weights animation (glTF 2.0 3.7.2.2, 3.11): the engine samples the weights at the game frames;
    the reference is the same shape baked by this script as one morph target per frame (the 'frames' convention of design 11.4)"""
    out, cases = [], []
    w, h, px = checker()
    tex = png(w, h, px)
    base = [(-S, 0.0, -S), (S, 0.0, -S), (S, 0.0, S), (-S, 0.0, S)]
    # two shape keys: corner 2 rises, corners 0 and 1 slide
    d0 = [(0, 0, 0), (0, 0, 0), (0, 10.0, 0), (0, 0, 0)]
    d1 = [(6.0, 0, 0), (0, 0, -5.0), (0, 0, 0), (0, 0, 0)]

    def plane_morph(g, deltas, mat, weights=None, names=None):
        p = g.prim([plane()], mat)
        p["targets"] = [{"POSITION": g.acc([tuple(d[i]) for i in range(4)], "VEC3", minmax=True)} for d in deltas]
        n = g.mesh_node([p], weights=weights)
        return n

    def mat(g):
        t = g.texture(g.image(tex))
        return g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t}, "metallicFactor": 0.0})

    def anim(g, node, times, weights, interp="LINEAR", name="bend"):
        ti = g.acc(times, "SCALAR", minmax=True)
        wo = g.acc([x for row in weights for x in row], "SCALAR")
        g.j.setdefault("animations", []).append({"name": name, "samplers": [{"input": ti, "output": wo, "interpolation": interp}],
                                                 "channels": [{"sampler": 0, "target": {"node": node, "path": "weights"}}]})

    def baked(g, wrows):
        """one target per frame: frame k = base + sum w * delta (float32 like the engine)"""
        deltas = []
        for wr in wrows:
            deltas.append([tuple(f32(f32(f32(f32(base[i][c] + f32(wr[0] * d0[i][c])) + f32(wr[1] * d1[i][c])) - base[i][c])) for c in range(3)) for i in range(4)])
        plane_morph(g, deltas, mat(g))

    def lin(times, keys, t):
        if t <= times[0]:
            return keys[0]
        if t >= times[-1]:
            return keys[-1]
        k = max(i for i in range(len(times)) if times[i] <= t)
        u = f32((t - times[k]) / (times[k + 1] - times[k]))
        return [f32(keys[k][j] + f32((keys[k + 1][j] - keys[k][j]) * u)) for j in range(len(keys[0]))]

    times = [0.0, 0.2, 0.4]
    keys = [[0.0, 0.0], [1.0, 0.2], [0.3, 1.0]]
    nf = 5
    ft = [f32(k * f32(0.1)) for k in range(nf)]

    def m_anim(g):
        n = plane_morph(g, [d0, d1], mat(g))
        anim(g, n, times, keys)
    out.append(model("morph_anim", m_anim, frames=nf))
    out.append(model("morph_anim_ref", lambda g: baked(g, [lin(times, keys, t) for t in ft]), frames=nf))
    cases.append({"kind": "same", "a": "morph_anim", "b": "morph_anim_ref", "tol": 2, "maxpx": 8, "tiles": ["plain", "lerp", "dir", "scale", "fullbright"],
                  "spec": "glTF 2.0 3.7.2.2 + 3.11 (weights animation, LINEAR, sampled at k / 10 s)"})
    # with a frame mapping (X.frames): frames 0..4 play the clip backwards
    rev = [f32(0.4 + (0.0 - 0.4) * k / 4) for k in range(nf)]
    out.append(model("morph_map", m_anim, frames=nf, sidecar="range 0 5 bend 0.4 0\n"))
    out.append(model("morph_map_ref", lambda g: baked(g, [lin(times, keys, t) for t in rev]), frames=nf))
    cases.append({"kind": "same", "a": "morph_map", "b": "morph_map_ref", "tol": 2, "maxpx": 8, "tiles": ["plain", "lerp", "dir", "scale", "fullbright"],
                  "spec": "design 11.10 range lines for a weights animation"})
    cases.append({"kind": "differ", "a": "morph_map", "b": "morph_anim", "spec": "the mapping changes the frames"})
    # STEP interpolation
    def m_step(g):
        n = plane_morph(g, [d0, d1], mat(g))
        anim(g, n, times, keys, "STEP")
    out.append(model("morph_step", m_step, frames=nf))
    step = [keys[max(i for i in range(3) if times[i] <= t + 1e-7)] for t in ft]
    out.append(model("morph_step_ref", lambda g: baked(g, step), frames=nf))
    cases.append({"kind": "same", "a": "morph_step", "b": "morph_step_ref", "tol": 2, "maxpx": 8, "tiles": ["plain", "lerp", "dir", "scale"],
                  "spec": "glTF 2.0 Appendix C (STEP)"})
    # the mdx2gltf form: as many targets as frames and a one-hot stepping animation: the fast path, identical to the file without animation
    def m_onehot(g, with_anim):
        deltas = [[tuple(f32(k * 2.0 * (1 if i == 2 else 0) if c == 1 else 0.0) for c in range(3)) for i in range(4)] for k in range(4)]
        n = plane_morph(g, deltas, mat(g), weights=[1.0, 0, 0, 0])
        if with_anim:
            anim(g, n, [k * 0.1 for k in range(4)], [[1.0 if j == k else 0.0 for j in range(4)] for k in range(4)], name="frames")
    out.append(model("morph_onehot", lambda g: m_onehot(g, True), frames=4))
    out.append(model("morph_onehot_ref", lambda g: m_onehot(g, False), frames=4))
    cases.append({"kind": "same", "a": "morph_onehot", "b": "morph_onehot_ref", "spec": "design 20.2 (one-hot animation = one target per frame: the fast path)"})
    # explicit extras.kingpin.morph = "animation" with as many targets as frames
    def m_explicit(g):
        p = g.prim([plane()], mat(g))
        p["targets"] = [{"POSITION": g.acc([tuple(d[i]) for i in range(4)], "VEC3", minmax=True)} for d in (d0, d1)]
        n = g.mesh_node([p], extras={"kingpin": {"morph": "animation"}})
        anim(g, n, [0.0, 0.1], [[0.0, 0.0], [0.5, 0.5]])
    out.append(model("morph_explicit", m_explicit, frames=2))
    out.append(model("morph_explicit_ref", lambda g: baked(g, [[0.0, 0.0], [0.5, 0.5]]), frames=2))
    cases.append({"kind": "same", "a": "morph_explicit", "b": "morph_explicit_ref", "tol": 2, "maxpx": 8, "tiles": ["plain", "lerp", "dir", "scale"],
                  "spec": "design 20.2 (extras.kingpin.morph = animation)"})
    return out, cases

def cases_item3():
    """design 20.3, every mesh node drawn with its node transform (glTF 2.0 3.7.4; skinned: 3.7.3); the references hold the same triangles in
    one node with the transforms applied by this script"""
    out, cases = [], []
    w, h, px = checker()
    tex = png(w, h, px)

    def mat(g):
        t = g.texture(g.image(tex))
        return g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t}, "metallicFactor": 0.0})

    def small(dx=0.0, dz=0.0, sx=1.0, n=UP):
        h2 = S / 2
        x0, x1 = sorted((sx * (-h2) + dx, sx * h2 + dx))
        st = [(0, 0), (1, 0), (1, 1), (0, 1)] if sx > 0 else [(1, 0), (0, 0), (0, 1), (1, 1)]
        return plane(x0=x0, x1=x1, z0=-h2 + dz, z1=h2 + dz, n=n, st=st)

    def two_nodes(g):
        m = mat(g)
        a = g.mesh_node([g.prim([small()], m)], name="a")
        b = g.mesh_node([g.prim([small()], m)], name="b")
        g.j["nodes"][a]["translation"] = [-9.0, 0.0, 0.0]
        g.j["nodes"][b]["translation"] = [9.0, 0.0, 4.0]
        g.j["nodes"][b]["rotation"] = [0.0, math.sin(0.25), 0.0, math.cos(0.25)]      # 0.5 rad about y

    def two_ref(g):
        m = mat(g)
        c, sn = math.cos(0.5), math.sin(0.5)

        def roty(v):
            return (c * v[0] + sn * v[2], v[1], -sn * v[0] + c * v[2])
        qa = small(dx=-9.0)
        cb, nb, stb, _ = small()
        qb = ([tuple(a + b for a, b in zip(roty(v), (9.0, 0.0, 4.0))) for v in cb], roty(nb), stb, None)
        g.mesh_node([g.prim([qa], m), g.prim([qb], m)], name="one")
    out.append(model("nodes_two", two_nodes))
    out.append(model("nodes_two_ref", two_ref))
    cases.append({"kind": "same", "a": "nodes_two", "b": "nodes_two_ref", "tol": 2, "maxpx": 12, "spec": "glTF 2.0 3.7.4 (every mesh node, each with its own transform)"})
    # a mirrored node (negative scale): the winding reverses (3.7.4: the determinant's sign), so it stays visible
    def mirror(g):
        a = g.mesh_node([g.prim([small()], mat(g))], name="m")
        g.j["nodes"][a]["scale"] = [-1.0, 1.0, 1.0]
    out.append(model("nodes_mirror", mirror))
    out.append(model("nodes_mirror_ref", lambda g: g.mesh_node([g.prim([small(sx=-1.0, n=(-UP[0], UP[1], UP[2]))], mat(g))])))
    cases.append({"kind": "same", "a": "nodes_mirror", "b": "nodes_mirror_ref", "tol": 2, "maxpx": 8, "spec": "glTF 2.0 3.7.4 (a negative determinant reverses the winding)"})
    # extras.kingpin.draw = false: the helper node is not drawn
    def helper(g):
        m = mat(g)
        g.mesh_node([g.prim([small()], m)], name="shown")
        g.mesh_node([g.prim([small(dx=12.0)], m)], name="helper", extras={"kingpin": {"draw": False}})
    out.append(model("nodes_helper", helper))
    out.append(model("nodes_helper_ref", lambda g: g.mesh_node([g.prim([small()], mat(g))])))
    cases.append({"kind": "same", "a": "nodes_helper", "b": "nodes_helper_ref", "spec": "design 20.3 (extras.kingpin.draw = false)"})
    # a skeletal model with a static node parented to the joint: it follows the joint like the same plane skinned to it
    def skel(g, static):
        g.j["nodes"].append({"name": "bone", "translation": [0.0, 2.0, 0.0]})
        jn = len(g.j["nodes"]) - 1
        g.j["scenes"][0]["nodes"].append(jn)
        ibm = g.acc([(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -2.0, 0, 1)], "MAT4")
        g.j["skins"] = [{"joints": [jn], "inverseBindMatrices": ibm}]
        m = mat(g)
        p = g.prim([small(dx=-10.0)], m)
        p["attributes"]["JOINTS_0"] = g.acc([(0, 0, 0, 0)] * 4, "VEC4", comp=5123)
        p["attributes"]["WEIGHTS_0"] = g.acc([(1.0, 0, 0, 0)] * 4, "VEC4")
        g.mesh_node([p], name="skinned")
        g.j["nodes"][-1]["skin"] = 0
        if static:
            # glTF space: the plane at joint-local (10, -2, 0) = world (10, 0, 0) at rest
            g.j["nodes"].append({"name": "static", "mesh": len(g.j["meshes"]), "translation": [10.0, -2.0, 0.0]})
            g.j["meshes"].append({"primitives": [g.prim([small()], m)]})
            g.j["nodes"][jn]["children"] = [len(g.j["nodes"]) - 1]
        else:
            q = g.prim([small(dx=10.0)], m)
            q["attributes"]["JOINTS_0"] = g.acc([(0, 0, 0, 0)] * 4, "VEC4", comp=5123)
            q["attributes"]["WEIGHTS_0"] = g.acc([(1.0, 0, 0, 0)] * 4, "VEC4")
            g.j["meshes"][-1]["primitives"].append(q)
        ti = g.acc([0.0, 0.4], "SCALAR", minmax=True)
        ro = g.acc([(0, 0, 0, 1), (0, math.sin(0.4), 0, math.cos(0.4))], "VEC4")
        g.j["animations"] = [{"name": "turn", "samplers": [{"input": ti, "output": ro}], "channels": [{"sampler": 0, "target": {"node": jn, "path": "rotation"}}]}]
    out.append(model("nodes_skel_static", lambda g: skel(g, True), frames=5))
    out.append(model("nodes_skel_static_ref", lambda g: skel(g, False), frames=5))
    cases.append({"kind": "same", "a": "nodes_skel_static", "b": "nodes_skel_static_ref", "tol": 2, "maxpx": 12, "tiles": ["plain", "lerp", "dir", "scale", "fullbright"],
                  "spec": "design 20.3 (a static node under a joint follows it; glTF 2.0 3.7.3)"})
    return out, cases

def cases_item4():
    """design 20.4, .gltf with external files (glTF 2.0 2.8 URIs, 3.6.1 buffers): the same models as .gltf must draw as the .glb ones"""
    out, cases = [], []
    w, h, px = checker()
    tex = png(w, h, px)

    def build(g):
        t = g.texture(g.image(tex))
        m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": t}, "metallicFactor": 0.0})
        g.mesh_node([g.prim([plane()], m)])
    g = Glb()
    build(g)
    out.append(("gltf_files", g.gltf("gltf_files", bin_uri="bin/gltf_files.bin", images_as_files=True), 1, None))
    g = Glb()
    build(g)
    out.append(("gltf_data", g.gltf("gltf_data"), 1, None))
    g = Glb()
    build(g)
    out.append(("gltf_bin_inline_img", g.gltf("gltf_bin_inline_img", bin_uri="gltf_bin_inline_img.bin"), 1, None))
    for n in ("gltf_files", "gltf_data", "gltf_bin_inline_img"):
        cases.append({"kind": "same", "a": n, "b": "base_tex", "spec": "glTF 2.0 2.8 / 3.6.1 (.gltf: %s)" % {"gltf_files": "external .bin in a subfolder, the image as a file",
                      "gltf_data": "buffer as a data: URI", "gltf_bin_inline_img": "external .bin holding the image"}[n]})
    return out, cases


CASE_SETS = [cases_item1, cases_item2, cases_item3, cases_item4]


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    root = sys.argv[1]
    mdir = os.path.join(root, "kpg3", "models", "g3")
    os.makedirs(mdir, exist_ok=True)
    models, cases = [], []
    for fn in CASE_SETS:
        m, c = fn()
        models += m
        cases += c
    names = []
    for name, data, frames, sidecar in models:
        open(os.path.join(mdir, name + ".md2"), "wb").write(md2_noskin(frames))
        if isinstance(data, dict):
            # a .gltf with its external files (design 20.4)
            for fn, b in data.items():
                os.makedirs(os.path.dirname(os.path.join(mdir, fn)), exist_ok=True)
                open(os.path.join(mdir, fn), "wb").write(b)
        else:
            open(os.path.join(mdir, name + ".glb"), "wb").write(data)
        if sidecar is not None:
            open(os.path.join(mdir, name + ".frames"), "w").write(sidecar)
        open(os.path.join(mdir, name + ".md2.props"), "w").write("skin = embedded\n")
        names.append("models/g3/%s.md2" % name)
    open(os.path.join(root, "list.txt"), "w").write("\n".join(names) + "\n")
    json.dump({"models": names, "cases": cases}, open(os.path.join(root, "cases.json"), "w"), indent=1)
    print("%d models, %d cases -> %s" % (len(names), len(cases), root))


if __name__ == "__main__":
    main()
