"""mkgltf_pbr.py: the synthetic test set of the pbr materials (design doc section 22). Nothing here comes from game data. Standard library only.

    python tools/models/mkgltf_pbr.py OUTDIR [--nokey] [--sheets]

--nokey writes the same set without extras.kingpin.shading and without the normal and occlusion textures: what r_pbr 0 and a driver without
the capability must draw (design 22.7). --sheets writes only the models of the author's two comparison sheets (design 22.8; 128-pixel tiles).

Writes OUTDIR/kppbr/models/pbrt/ (one-frame MD2 originals without skins, .glb replacements, .md2.props) and OUTDIR/cases.txt, the case file
of the development command `r_pbrtest` (gl_rmtest.c): per model the tiles to draw (eye direction in model space, the forced light point or
light set). OUTDIR/sets.json says what every model is (material values, the geometry's normal, the tangent frame), for tools/models/pbr_ref.py,
which computes the expected tiles from the glTF 2.0 specification and the light mapping of design 22.1 (not from the shader) and compares.

Model space is Quake's (x forward, y left, z up); a glTF file has (x, y, z) = Quake (x, z, -y). A test plane is 32 x 32 units through the
model's origin.

Sets:
  brdf_*     flat quads (normal +z), baseColorFactor / metallicFactor / roughnessFactor, no textures; tiles: directional lighting, one light,
             N.L x N.V in {0.2, 0.5, 0.9}
  anchor_*   white rough dielectric planes facing the table light, across it, away from it, pbr and retail (skin = embedded, a white image);
             tiles: table lighting at light points 0.1, 0.25, 0.5, 1.0; directional, one light, faced
  nrm_*      normal-map orientation: a flat quad whose map encodes a tilt, against a quad really tilted that way (pairs)
  dent       a round dent, light from above in UV space (the texgen convention check: the lower rim bright)
  dl_*       dynamic lights per pixel, the three falloffs (22.5); furnace_*, occ*, env_* the ambient terms (22.6)
  mf_*       maps and factors (22.8): emission in linear light, baseColorFactor against a baked texture, vid_gamma on colour and data maps
  mem_20k    a 20,000-vertex plane with four 256 x 256 maps: what a pbr model costs (22.8)
  sheet_*    (--sheets) the author's sheets of 22.8
"""
import json, math, os, struct, sys, zlib


# ---------------------------------------------------------------- files

def png(w, h, px):
    """RGBA bytes (w * h * 4) -> PNG"""
    rows = [bytes(px[y * w * 4:(y + 1) * w * 4]) for y in range(h)]

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + r for r in rows), 9)) + chunk(b"IEND", b""))


def md2_noskin(num_frames=1):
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
    def __init__(self):
        self.j = {"asset": {"version": "2.0", "generator": "kingpin-source tools/models/mkgltf_pbr.py"}, "scene": 0, "scenes": [{"nodes": []}],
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
        data = struct.pack("<%d%s" % (len(flat), {5126: "f", 5123: "H", 5121: "B"}[comp]), *flat)
        a = {"bufferView": self.view(data), "componentType": comp, "count": len(vals), "type": typ}
        if minmax:
            a["min"] = [min(v[i] for v in vals) for i in range(n)]
            a["max"] = [max(v[i] for v in vals) for i in range(n)]
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def texture(self, data):
        self.j.setdefault("images", []).append({"bufferView": self.view(data), "mimeType": "image/png"})
        self.j.setdefault("textures", []).append({"source": len(self.j["images"]) - 1})
        return len(self.j["textures"]) - 1

    def material(self, **kw):
        kw.setdefault("name", "mat%d" % len(self.j.get("materials", [])))
        if NOKEY:
            # --nokey: the same material without the key and without the maps a retail material does not draw (design 22.7's fallback reference)
            kw.pop("extras", None)
            kw.pop("normalTexture", None)
            kw.pop("occlusionTexture", None)
        self.j.setdefault("materials", []).append(kw)
        return len(self.j["materials"]) - 1

    def prim(self, pos, nrm, uv, idx, material, tangents=None, extra=None):
        p = {"attributes": {"POSITION": self.acc(pos, "VEC3", minmax=True), "NORMAL": self.acc(nrm, "VEC3"), "TEXCOORD_0": self.acc(uv, "VEC2")},
             "indices": self.acc(idx, "SCALAR", 5123), "material": material}
        if tangents:
            p["attributes"]["TANGENT"] = self.acc(tangents, "VEC4")
        if extra:
            p.update(extra)
        return p

    def node(self, prims, **kw):
        self.j["meshes"].append({"primitives": prims})
        n = {"name": "m", "mesh": len(self.j["meshes"]) - 1}
        n.update(kw)
        self.j["nodes"].append(n)
        self.j["scenes"][0]["nodes"].append(len(self.j["nodes"]) - 1)
        return len(self.j["nodes"]) - 1

    def bytes(self):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        return (struct.pack("<III", 0x46546C67, 2, total) + struct.pack("<II", len(js), 0x4E4F534A) + js
                + struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin))


# ---------------------------------------------------------------- geometry (Quake model space; converted to glTF on output)

def g_of(v):
    """Quake (x, y, z) -> glTF (x, z, -y)"""
    return (v[0], v[2], -v[1])


def norm(v):
    l = math.sqrt(sum(c * c for c in v))
    return tuple(c / l for c in v)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def quad(n, u, half=16.0):
    """a square through the origin with normal n and +u (the texture's u axis) along u (Quake axes, perpendicular unit vectors); up the image
    (decreasing glTF v) along b = cross (n, u). Corners in glTF order with uv, triangles counter-clockwise about n (glTF front faces)."""
    b = cross(n, u)
    c = [tuple(half * (su * u[k] + sb * b[k]) for k in range(3)) for su, sb in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    uv = [(0, 1), (1, 1), (1, 0), (0, 0)]
    return c, uv, [0, 1, 2, 0, 2, 3]


def write_plane(g, n, u, material, tangents=False, uv=None, node_kw=None, flip_tri=False):
    c, quv, idx = quad(n, u)
    if uv:
        quv = uv
    if flip_tri:
        idx = [0, 2, 1, 0, 3, 2]
    pos = [g_of(p) for p in c]
    nrm = [g_of(n)] * 4
    tan = [g_of(u) + (1.0,)] * 4 if tangents else None
    g.node([g.prim(pos, nrm, quv, idx, material, tangents=tan)], **(node_kw or {}))


PBR = {"kingpin": {"shading": "pbr"}}
NOKEY = False
WHITE = png(4, 4, [255] * 64)


def nmap_png(t, w=8, h=8, scale_tilt=None):
    """a flat normal map (one tangent-space normal t everywhere), 8 x 8"""
    px = []
    for _ in range(w * h):
        px += [int(round((c * 0.5 + 0.5) * 255)) for c in t] + [255]
    return png(w, h, px)


def tilt(deg, toward):
    """the tangent-space normal tilted by deg toward +u ("u") or toward +v-up ("v")"""
    s, c = math.sin(math.radians(deg)), math.cos(math.radians(deg))
    return (s, 0, c) if toward == "u" else (0, s, c)


# ---------------------------------------------------------------- the sets

MODELS = []          # (name, glb bytes, props text)
SETS = {}            # name -> description for pbr_ref.py
CASES = []           # case-file lines


def model(name, glb, props, desc, tiles):
    MODELS.append((name, glb, props))
    SETS[name] = desc
    CASES.append("model models/pbrt/%s.md2" % name)
    for t in tiles:
        CASES.append(t)


def dir_tile(name, eye, light, col):
    return "tile %s %.6f %.6f %.6f dir 1 %.6f %.6f %.6f %.6f %.6f %.6f" % ((name,) + tuple(eye) + tuple(light) + tuple(col))


NLS = [0.2, 0.5, 0.9]
NVS = [0.2, 0.5, 0.9]
LCOL = (0.5, 0.5, 0.5)


def brdf_set():
    cols = {"white": (1.0, 1.0, 1.0), "orange": (0.9, 0.45, 0.1), "grey": (0.25, 0.25, 0.25)}
    for cname, col in cols.items():
        for metal in (0, 1):
            for rough in (0.1, 0.3, 0.6, 1.0):
                name = "brdf_%s_m%d_r%02d" % (cname, metal, int(rough * 10))
                g = Glb()
                m = g.material(pbrMetallicRoughness={"baseColorFactor": list(col) + [1.0], "metallicFactor": metal, "roughnessFactor": rough}, extras=PBR)
                write_plane(g, (0, 0, 1), (1, 0, 0), m)
                tiles = []
                for nl in NLS:
                    L = (math.sqrt(1 - nl * nl), 0, nl)
                    for nv in NVS:
                        s = math.sqrt(1 - nv * nv)
                        V = (s * math.cos(math.radians(120)), s * math.sin(math.radians(120)), nv)
                        tiles.append(dir_tile("nl%02d_nv%02d" % (nl * 10, nv * 10), V, L, LCOL))
                model(name, g.bytes(), "env = none\n", {"kind": "brdf", "base": col, "metal": metal, "rough": rough, "n": (0, 0, 1)}, tiles)


LT = norm((1, 0, 1))          # the table light in model space at angles 0


def anchor_set():
    normals = {"facing": LT, "across": norm((1, 0, -1)), "away": tuple(-c for c in LT)}
    for nname, n in normals.items():
        u = norm(cross((0, 1, 0), n)) if abs(n[1]) < 0.9 else (1, 0, 0)
        u = (0, 1, 0)                     # every anchor normal lies in the x-z plane: +y is perpendicular to it
        for kind in ("pbr", "retail"):
            name = "anchor_%s_%s" % (nname, kind)
            g = Glb()
            kw = {"pbrMetallicRoughness": {"baseColorTexture": {"index": g.texture(WHITE)}, "metallicFactor": 0.0, "roughnessFactor": 1.0}}
            if kind == "pbr":
                kw["extras"] = PBR
            m = g.material(**kw)
            write_plane(g, n, u, m)
            tiles = ["tile table%03d %.6f %.6f %.6f table %.3f" % (int(sp * 100), n[0], n[1], n[2], sp) for sp in (0.1, 0.25, 0.5, 1.0)]
            tiles.append(dir_tile("dir_faced", n, n, LCOL))
            props = "skin = embedded\nlighting directional = lights\n" if kind == "retail" else "lighting directional = lights\nenv = none\n"
            model(name, g.bytes(), props, {"kind": "anchor", "normal": n, "pbr": kind == "pbr"}, tiles)


# normal-map orientation: the flat quad (normal +z, +u along u0) with a map of tangent-space normal t, against a quad whose geometric
# normal is the mapped one: n' = t.x T + t.y B + t.z N, T = +u on the surface, B = up the image = cross (N, T) (w = +1)
OL = norm((0.6, -0.5, 1.0))           # the light of the orientation tiles (model space), eye along +z


def orient_pair(name, t, u0=(1, 0, 0), uv=None, node_kw=None, tangents=False, mscale=1.0, mtrans=None, flip_tri=False, doubled=False, eye=(0, 0, 1)):
    N = (0, 0, 1)
    # the mirrored-UV and rotated-island variants change T and B on the surface; the caller gives the expected geometric normal through u0 / uv
    g = Glb()
    nt = {"index": g.texture(nmap_png(t))}
    if mscale != 1.0:
        nt["scale"] = mscale
    if mtrans:
        nt["extensions"] = {"KHR_texture_transform": mtrans}
        g.j["extensionsUsed"] = ["KHR_texture_transform"]
    kw = {"pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.6}, "normalTexture": nt, "extras": PBR}
    if doubled:
        kw["doubleSided"] = True
    m = g.material(**kw)
    write_plane(g, N, u0, m, tangents=tangents, uv=uv, node_kw=node_kw, flip_tri=flip_tri)
    return g.bytes()


def real_plane(n, eye):
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.6}, extras=PBR)
    u = norm(cross((0, 1, 0), n)) if abs(n[1]) < 0.9 else norm(cross(n, (1, 0, 0)))
    write_plane(g, n, u, m)
    return g.bytes()


def nrm_set():
    deg = 20
    ts = math.sin(math.radians(deg))
    tc = math.cos(math.radians(deg))
    cases = []
    # (name, tangent-space normal, expected geometric normal, kwargs of orient_pair)
    cases.append(("u", tilt(deg, "u"), (ts, 0, tc), {}))                              # +u = +x: tilts toward +x
    cases.append(("v", tilt(deg, "v"), (0, ts, tc), {}))                              # up the image = cross (+z, +x) = +y
    cases.append(("given", tilt(deg, "u"), (ts, 0, tc), {"tangents": True}))         # the file's TANGENT
    # mirrored UVs: u runs along -x (uv mirrored in u); T = -x, B = up the image = +y = w cross (N, T) = w (-y): w = -1
    mir_uv = [(1, 1), (0, 1), (0, 0), (1, 0)]
    cases.append(("mirror_u", tilt(deg, "u"), (-ts, 0, tc), {"uv": mir_uv}))
    cases.append(("mirror_u_v", tilt(deg, "v"), (0, ts, tc), {"uv": mir_uv}))
    # a UV island turned by 90 degrees: +u along +y, up the image along -x
    rot_uv = [(0, 0), (0, 1), (1, 1), (1, 0)]                 # u = (y + 16) / 32, v = (x + 16) / 32: the standard mapping turned by 90 degrees
    cases.append(("rot90", tilt(deg, "u"), (0, ts, tc), {"uv": rot_uv}))
    cases.append(("rot90_v", tilt(deg, "v"), (-ts, 0, tc), {"uv": rot_uv}))
    # a mirrored node (glTF scale x -1 = Quake x -1): T = -x, B = +y (the image is not mirrored on the surface's y), w = -1
    cases.append(("mirror_node", tilt(deg, "u"), (-ts, 0, tc), {"node_kw": {"scale": [-1, 1, 1]}}))
    cases.append(("mirror_node_v", tilt(deg, "v"), (0, ts, tc), {"node_kw": {"scale": [-1, 1, 1]}}))
    # winding reversed (the triangles clockwise in the file, extras.kingpin.winding_reversed false keeps them): the same frame
    cases.append(("winding", tilt(deg, "u"), (ts, 0, tc), {"flip_tri": True, "node_kw": {"extras": {"kingpin": {"winding_reversed": False}}}}))
    # normalTexture.scale 0.5 and 2: the tilt it implies: atan (scale tan 20)
    for sc in (0.5, 2.0):
        a = math.atan(sc * math.tan(math.radians(deg)))
        cases.append(("scale%02d" % int(sc * 10), tilt(deg, "u"), (math.sin(a), 0, math.cos(a)), {"mscale": sc}))
    # KHR_texture_transform offset and scale on the normal texture (positive): the same tilt (the map is flat)
    cases.append(("xform", tilt(deg, "u"), (ts, 0, tc), {"mtrans": {"offset": [0.25, 0.5], "scale": [2.0, 3.0]}}))
    for cname, t, expect, kw in cases:
        name = "nrm_%s" % cname
        model(name, orient_pair(name, t, **kw), "", {"kind": "nmap", "t": t}, [dir_tile("o", (0, 0, 1), OL, LCOL)])
        rname = "nrmref_%s" % cname
        model(rname, real_plane(norm(expect), (0, 0, 1)), "", {"kind": "nmapref", "n": norm(expect)}, [dir_tile("o", (0, 0, 1), OL, LCOL)])
    # the back face of a double-sided material: seen from -z, the map's tilt toward +u gives the back normal -(t.x T + t.z N) ... the
    # front-face frame negated: geometric normal (-ts, 0, -tc) seen from below
    model("nrm_back", orient_pair("nrm_back", tilt(deg, "u"), doubled=True), "", {"kind": "nmap"},
          [dir_tile("o", (0, 0, -1), tuple(-c for c in OL), LCOL)])
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.6}, extras=PBR)
    write_plane(g, norm((-ts, 0, -tc)), (0, 1, 0), m)
    model("nrmref_back", g.bytes(), "", {"kind": "nmapref"}, [dir_tile("o", (0, 0, -1), tuple(-c for c in OL), LCOL)])
    skin_morph_pairs(deg)


def rot_x(v, deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return (v[0], v[1] * c - v[2] * s, v[1] * s + v[2] * c)


def rot_y(v, deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return (v[0] * c + v[2] * s, v[1], -v[0] * s + v[2] * c)


def skin_morph_pairs(deg):
    """the skinned and morphed tangents in the shader: the mapped quad turned by a joint (rest pose) or by a morph target, against a real
    quad turned the same way; eye along the turned normal, the light turned with it"""
    t = tilt(deg, "u")
    expect = (math.sin(math.radians(deg)), 0, math.cos(math.radians(deg)))
    nmat = lambda g: g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.6},
                                normalTexture={"index": g.texture(nmap_png(t))}, extras=PBR)
    c, quv, idx = quad((0, 0, 1), (1, 0, 0))
    pos = [g_of(p) for p in c]
    # skinned: one joint, its rest rotation 90 degrees about x (glTF and Quake share the axis), identity inverse bind
    g = Glb()
    s45 = math.sin(math.radians(45))
    g.j["nodes"].append({"name": "bone", "rotation": [s45, 0, 0, s45]})
    g.j["scenes"][0]["nodes"].append(0)
    g.j["skins"] = [{"joints": [0], "inverseBindMatrices": g.acc([(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)], "MAT4")}]
    p = g.prim(pos, [g_of((0, 0, 1))] * 4, quv, idx, nmat(g))
    p["attributes"]["JOINTS_0"] = g.acc([(0, 0, 0, 0)] * 4, "VEC4", 5121)
    p["attributes"]["WEIGHTS_0"] = g.acc([(1, 0, 0, 0)] * 4, "VEC4")
    g.node([p], skin=0)
    n1, l1 = rot_x((0, 0, 1), 90), rot_x(OL, 90)
    tile = [dir_tile("o", n1, l1, LCOL)]
    model("nrm_skin", g.bytes(), "", {"kind": "nmap"}, tile)
    model("nrmref_skin", real_plane(norm(rot_x(expect, 90)), n1), "", {"kind": "nmapref"}, tile)
    # morphed: frame 0 = base + target 0, the target turns the quad (positions, normals and, with deltas, tangents)
    for name, rot, deltas in (("morph", lambda v: rot_x(v, 90), True), ("morph_notan", lambda v: rot_y(v, 60), False)):
        g = Glb()
        moved = [rot(p) for p in c]
        dp = [tuple(g_of(moved[i])[k] - pos[i][k] for k in range(3)) for i in range(4)]
        dn = [tuple(g_of(rot((0, 0, 1)))[k] - g_of((0, 0, 1))[k] for k in range(3))] * 4
        tgt = {"POSITION": g.acc(dp, "VEC3", minmax=True), "NORMAL": g.acc(dn, "VEC3")}
        if deltas:
            tgt["TANGENT"] = g.acc([tuple(g_of(rot((1, 0, 0)))[k] - g_of((1, 0, 0))[k] for k in range(3))] * 4, "VEC3")
        # with deltas the primitive has its own TANGENT (+u): a target attribute adds to the base one (glTF-Validator: an error otherwise)
        p = g.prim(pos, [g_of((0, 0, 1))] * 4, quv, idx, nmat(g), tangents=[g_of((1, 0, 0)) + (1.0,)] * 4 if deltas else None)
        p["targets"] = [tgt]
        g.node([p])
        n1, l1 = rot((0, 0, 1)), rot(OL)
        tile = [dir_tile("o", n1, l1, LCOL)]
        model("nrm_%s" % name, g.bytes(), "", {"kind": "nmap"}, tile)
        model("nrmref_%s" % name, real_plane(norm(rot(expect)), n1), "", {"kind": "nmapref"}, tile)


def dent_set():
    # a round dent (a spherical cap pushed in), height map -> normals (OpenGL / +Y up: +Y = up the image = decreasing v); light from up the image
    W = 64
    px = []
    for y in range(W):
        for x in range(W):
            dx, dy = (x + 0.5 - W / 2) / (W / 4), (y + 0.5 - W / 2) / (W / 4)
            r2 = dx * dx + dy * dy
            if r2 < 1:
                # depth d (r) = -(1 - r2) * k: the slope points the normal toward the centre on the rim: d/dx of height = 2 k dx
                k = 0.6
                gx, gy = 2 * k * dx, 2 * k * dy           # dh/dx (x right), dh/dy (y down the image)
                n = norm((-gx, gy, 1))                     # +Y up: dh/d(up) = -dh/dy
            else:
                n = (0, 0, 1)
            px += [int(round((c * 0.5 + 0.5) * 255)) for c in n] + [255]
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.8},
                   normalTexture={"index": g.texture(png(W, W, px))}, extras=PBR)
    write_plane(g, (0, 0, 1), (1, 0, 0), m)
    # up the image on the quad = +y (B = cross (+z, +x)); the light comes from +y, low
    model("dent", g.bytes(), "", {"kind": "dent"}, ["tile up 0 0 1 dir 1 0 0.8 0.6 0.6 0.6 0.6"])
    # the marker: the same quad and view, its base colour black in the top half of the image and white in the bottom half, so the check
    # finds which side of the tile is up the image without assuming the screen orientation
    mk = []
    for y in range(W):
        mk += ([0, 0, 0, 255] if y < W // 2 else [255, 255, 255, 255]) * W
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": g.texture(png(W, W, mk))}, "metallicFactor": 0.0, "roughnessFactor": 0.8}, extras=PBR)
    write_plane(g, (0, 0, 1), (1, 0, 0), m)
    model("dent_marker", g.bytes(), "", {"kind": "dentmarker"}, ["tile up 0 0 1 dir 1 0 0.8 0.6 0.6 0.6 0.6"])


def sphere(g, material, radius=10.0, nlat=48, nlon=96):
    """a UV sphere about the origin (smooth normals), Quake axes in, glTF out; u around +z, v from the top"""
    pos, nrm, uv, idx = [], [], [], []
    for i in range(nlat + 1):
        th = math.pi * i / nlat
        for j in range(nlon + 1):
            ph = 2 * math.pi * j / nlon
            n = (math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph), math.cos(th))
            pos.append(g_of(tuple(radius * c for c in n)))
            nrm.append(g_of(n))
            uv.append((j / nlon, i / nlat))
    w = nlon + 1
    for i in range(nlat):
        for j in range(nlon):
            a, b, c, d = i * w + j, i * w + j + 1, (i + 1) * w + j + 1, (i + 1) * w + j
            # counter-clockwise seen from outside (glTF front faces)
            idx += [a, d, c, a, c, b]
    g.node([g.prim(pos, nrm, uv, idx, material)])


def ambient_set():
    """design 22.6: the furnace (env = none, lighting = flat: a uniform environment of radiance A_side), occlusion, the environment shapes"""
    for kind, metal in (("metal", 1), ("diel", 0)):
        for rough in (0.1, 0.5, 1.0):
            name = "furnace_%s_r%02d" % (kind, int(rough * 10))
            g = Glb()
            m = g.material(pbrMetallicRoughness={"baseColorFactor": [1, 1, 1, 1], "metallicFactor": metal, "roughnessFactor": rough}, extras=PBR)
            sphere(g, m)
            model(name, g.bytes(), "lighting = flat\nenv = none\n", {"kind": "furnace", "metal": metal, "rough": rough, "radius": 10.0},
                  ["tile flat 0 0 1 flat 0.5"])
    # occlusion: a constant R = 0.5 occlusion image, strengths 0 / 0.5 / 1 (flat lighting, env = none), and the same as an ORM image shared
    # with the metallic-roughness texture
    occ = png(4, 4, [128, 255, 255, 255] * 16)
    orm = png(4, 4, [128, 153, 0, 255] * 16)        # R AO 0.5, G roughness 0.6, B metallic 0
    for st in (0.0, 0.5, 1.0):
        g = Glb()
        m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.6},
                       occlusionTexture={"index": g.texture(occ), "strength": st}, extras=PBR)
        write_plane(g, (0, 0, 1), (1, 0, 0), m)
        model("occ_s%02d" % int(st * 10), g.bytes(), "lighting = flat\nenv = none\n",
              {"kind": "occ", "strength": st, "ao": 128 / 255.0, "base": (0.8, 0.8, 0.8), "metal": 0, "rough": 0.6}, ["tile flat 0 0 1 flat 0.5"])
    g = Glb()
    t = g.texture(orm)
    m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicRoughnessTexture": {"index": t}, "metallicFactor": 1.0,
                   "roughnessFactor": 1.0}, occlusionTexture={"index": t, "strength": 1.0}, extras=PBR)
    write_plane(g, (0, 0, 1), (1, 0, 0), m)
    model("occ_orm", g.bytes(), "lighting = flat\nenv = none\n",
          {"kind": "occ", "strength": 1.0, "ao": 128 / 255.0, "base": (0.8, 0.8, 0.8), "metal": 0, "rough": 0.6}, ["tile flat 0 0 1 flat 0.5"])
    # occlusion leaves direct light alone: a strong directional light and no ambient (lighting ambient = 0), with and without the map
    for with_occ in (1, 0):
        g = Glb()
        kw = {"pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": 0.0, "roughnessFactor": 0.6}, "extras": PBR}
        if with_occ:
            kw["occlusionTexture"] = {"index": g.texture(png(4, 4, [40, 255, 255, 255] * 16)), "strength": 1.0}
        m = g.material(**kw)
        write_plane(g, (0, 0, 1), (1, 0, 0), m)
        model("occdir_%s" % ("with" if with_occ else "without"), g.bytes(), "lighting ambient = 0\nenv = none\n", {"kind": "occdir"},
              [dir_tile("dir", (0.3, 0.2, 0.933), norm((0.5, 0.3, 1.0)), (0.9, 0.9, 0.9))])
    # the environment's shape (env = engine: the engine's reflection map; none; PATH: a synthetic gradient image), a polished metal sphere
    grad = []
    for y in range(32):
        for x in range(32):
            grad += [int(255 * x / 31), int(255 * y / 31), 128, 255]
    for env in ("engine", "none", "path"):
        g = Glb()
        m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.9, 0.9, 0.9, 1], "metallicFactor": 1.0, "roughnessFactor": 0.2}, extras=PBR)
        sphere(g, m)
        props = "lighting = flat\n" + ("env = models/pbrt/envgrad.png\n" if env == "path" else "env = %s\n" % env)
        model("env_%s" % env, g.bytes(), props, {"kind": "env", "env": env}, ["tile flat 0 0 1 flat 0.5"])
    OTHER_FILES["envgrad.png"] = png(32, 32, grad)


def maps_set():
    """design 22.8, maps and factors (lighting = flat 0.5, env = none, eye along the normal): emission in linear light (off / factor / factor
    times a texture: the lit result plus the computed emission), baseColorFactor against the same colour baked into a texture, a base colour
    texture against vid_gamma (computed: the texels through the vid_gamma table, decoded), a data material (black base colour, a
    metallic-roughness map and a normal map) that vid_gamma must not change"""
    flat = ["tile flat 0 0 1 flat 0.5"]
    props = "lighting = flat\nenv = none\n"
    for name, ef, tex in (("mf_emis_off", None, None), ("mf_emis_f", (0.6, 0.3, 0.05), None), ("mf_emis_t", (1.0, 1.0, 1.0), (200, 120, 40))):
        g = Glb()
        kw = {"pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1], "metallicFactor": 0.0, "roughnessFactor": 0.8}, "extras": PBR}
        if ef:
            kw["emissiveFactor"] = list(ef)
        if tex:
            kw["emissiveTexture"] = {"index": g.texture(png(4, 4, (list(tex) + [255]) * 16))}
        m = g.material(**kw)
        write_plane(g, (0, 0, 1), (1, 0, 0), m)
        model(name, g.bytes(), props, {"kind": "emis", "factor": ef, "tex": tex}, flat)
    col = (0.9, 0.45, 0.1)
    baked = [int(round(float(enc1(c)) * 255)) for c in col]
    for name, kw in (("mf_bcf_factor", {"baseColorFactor": list(col) + [1]}),
                     ("mf_bcf_baked", {"baseColorTexture": "baked"})):
        g = Glb()
        pm = {"metallicFactor": 0.0, "roughnessFactor": 0.8}
        if "baseColorFactor" in kw:
            pm["baseColorFactor"] = kw["baseColorFactor"]
        else:
            pm["baseColorTexture"] = {"index": g.texture(png(4, 4, (baked + [255]) * 16))}
        m = g.material(pbrMetallicRoughness=pm, extras=PBR)
        write_plane(g, (0, 0, 1), (1, 0, 0), m)
        model(name, g.bytes(), props, {"kind": "bcf", "col": col, "baked": baked}, flat)
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": g.texture(png(4, 4, [180, 120, 60, 255] * 16))}, "metallicFactor": 0.0,
                                         "roughnessFactor": 0.8}, extras=PBR)
    write_plane(g, (0, 0, 1), (1, 0, 0), m)
    model("mf_gamma_colour", g.bytes(), props, {"kind": "gammacol", "tex": (180, 120, 60), "metal": 0, "rough": 0.8}, flat)
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorFactor": [0, 0, 0, 1], "metallicRoughnessTexture": {"index": g.texture(png(4, 4, [0, 77, 0, 255] * 16))},
                                         "metallicFactor": 1.0, "roughnessFactor": 1.0},
                   normalTexture={"index": g.texture(nmap_png(tilt(20, "u")))}, extras=PBR)
    write_plane(g, (0, 0, 1), (1, 0, 0), m)
    model("mf_gamma_data", g.bytes(), "env = none\n", {"kind": "gammadata"}, flat + [dir_tile("dir", (0, 0, 1), OL, (0.8, 0.8, 0.8))])


def enc1(x):
    """the sRGB encode of one linear value (IEC 61966-2-1)"""
    return 12.92 * x if x <= 0.0031308 else 1.055 * x ** (1 / 2.4) - 0.055


def mem_set():
    """design 22.8, memory: a 20,000-vertex pbr plane (141 x 141 grid, base colour, metallic-roughness, normal and occlusion maps of 256 x 256);
    with --nokey its normal and occlusion maps are gone and so is its tangent stream. The skinned strip is nrm_skin"""
    N = 141
    pos, nrm, uv, idx = [], [], [], []
    for i in range(N):
        for j in range(N):
            x, y = -16 + 32.0 * j / (N - 1), -16 + 32.0 * i / (N - 1)
            pos.append(g_of((x, y, 0)))
            nrm.append(g_of((0, 0, 1)))
            uv.append((j / (N - 1), 1 - i / (N - 1)))
    for i in range(N - 1):
        for j in range(N - 1):
            a, b, c, d = i * N + j, i * N + j + 1, (i + 1) * N + j + 1, (i + 1) * N + j
            idx += [a, b, c, a, c, d]
    W = 256
    grey = png(W, W, [128, 128, 128, 255] * (W * W))
    g = Glb()
    m = g.material(pbrMetallicRoughness={"baseColorTexture": {"index": g.texture(grey)}, "metallicRoughnessTexture": {"index": g.texture(png(W, W, [0, 128, 0, 255] * (W * W)))},
                                         "metallicFactor": 1.0, "roughnessFactor": 1.0},
                   normalTexture={"index": g.texture(png(W, W, [128, 128, 255, 255] * (W * W)))},
                   occlusionTexture={"index": g.texture(png(W, W, [200, 255, 255, 255] * (W * W)))}, extras=PBR)
    g.node([g.prim(pos, nrm, uv, idx, m)])
    model("mem_20k", g.bytes(), "", {"kind": "mem", "vertices": N * N}, ["tile o 0 0 1 table 0.5"])


def sheet_set(size=128):
    """design 22.8, the author's sheets: a rough dielectric sphere, a dark metal sphere, a dented plane; each pbr (env = engine, the default),
    pbr with env = none, and the same file without the key drawn by the retail path (skin = embedded); table lighting at light points 0.2,
    0.5, 1.0. Sheet (a) draws the pbr ones once more with the development cvar r_pbrlightalt 1"""
    CASES.append("size %d" % size)
    tiles = lambda eye: ["tile lp%03d %.6f %.6f %.6f table %.3f" % (int(lp * 100), eye[0], eye[1], eye[2], lp) for lp in (0.2, 0.5, 1.0)]
    seye = norm((0.55, -0.65, 0.5))
    objs = []
    for oname, col, metal, rough in (("diel", (0.7, 0.7, 0.7), 0.0, 0.8), ("metal", (0.25, 0.25, 0.27), 1.0, 0.35)):
        objs.append((oname, lambda g, m: sphere(g, m), {"baseColorFactor": list(col) + [1], "metallicFactor": metal, "roughnessFactor": rough}, None, seye))
    W = 128
    px = []
    for y in range(W):
        for x in range(W):
            dx, dy = (x + 0.5 - W / 2) / (W / 4), (y + 0.5 - W / 2) / (W / 4)
            r2 = dx * dx + dy * dy
            n = norm((-1.2 * dx, 1.2 * dy, 1)) if r2 < 1 else (0, 0, 1)
            px += [int(round((c * 0.5 + 0.5) * 255)) for c in n] + [255]
    objs.append(("dent", lambda g, m: write_plane(g, (0, 0, 1), (1, 0, 0), m), {"baseColorFactor": [0.7, 0.7, 0.7, 1], "metallicFactor": 0.0, "roughnessFactor": 0.5},
                 png(W, W, px), norm((0.3, 0.0, 0.95))))
    for oname, geo, pm, nmap, eye in objs:
        for kind in ("pbr", "envnone", "retail"):
            g = Glb()
            kw = {"pbrMetallicRoughness": dict(pm)}
            if kind != "retail":
                kw["extras"] = PBR
                if nmap:
                    kw["normalTexture"] = {"index": g.texture(nmap)}
            m = g.material(**kw)
            geo(g, m)
            props = {"pbr": "", "envnone": "env = none\n", "retail": "skin = embedded\n"}[kind]
            model("sheet_%s_%s" % (oname, kind), g.bytes(), props, {"kind": "sheet", "obj": oname, "variant": kind}, tiles(eye))


OTHER_FILES = {}
DLS = [(0, 0, 32), (40, 0, 60), (-50, 30, 100)]      # model-space positions of the test dynamic lights (distances 32, 72, 115.8)


def dl_set():
    """design 22.5: dynamic lights per pixel. Flat quads (normal +z), directional lighting with no lights (the ambient 0.05 only), one dynamic
    light per tile at three positions, intensity 200, colour (1, 0.6, 0.2); the three falloffs of `dlight response`"""
    for resp, props in (("origin", "env = none\n"), ("linear128", "env = none\ndlight response = origin linear 128\n"), ("world", "env = none\ndlight response = world\n")):
        for metal, rough in ((0, 0.6), (1, 0.3)):
            name = "dl_%s_m%d" % (resp, metal)
            g = Glb()
            m = g.material(pbrMetallicRoughness={"baseColorFactor": [0.8, 0.8, 0.8, 1], "metallicFactor": metal, "roughnessFactor": rough}, extras=PBR)
            write_plane(g, (0, 0, 1), (1, 0, 0), m)
            tiles = ["tile d%d 0.3 0.2 0.933 dir 0 dl %g %g %g 200 1 0.6 0.2" % (k, *p) for k, p in enumerate(DLS)]
            model(name, g.bytes(), props, {"kind": "dl", "resp": resp, "base": (0.8, 0.8, 0.8), "metal": metal, "rough": rough, "n": (0, 0, 1)}, tiles)


def main():
    global NOKEY
    out = sys.argv[1]
    NOKEY = "--nokey" in sys.argv
    d = os.path.join(out, "kppbr", "models", "pbrt")
    os.makedirs(d, exist_ok=True)
    if "--sheets" in sys.argv:
        sheet_set()
    else:
        brdf_set()
        anchor_set()
        nrm_set()
        dent_set()
        dl_set()
        ambient_set()
        maps_set()
        mem_set()
    for name, glb, props in MODELS:
        open(os.path.join(d, name + ".md2"), "wb").write(md2_noskin(1))
        open(os.path.join(d, name + ".glb"), "wb").write(glb)
        if props:
            open(os.path.join(d, name + ".md2.props"), "w").write(props)
    for name, data in OTHER_FILES.items():
        open(os.path.join(d, name), "wb").write(data)
    # r_pbrtest draws every model with the tile lines that follow its model line
    open(os.path.join(out, "cases.txt"), "w").write(("" if CASES and CASES[0].startswith("size") else "size 64\n") + "\n".join(CASES) + "\n")
    json.dump(SETS, open(os.path.join(out, "sets.json"), "w"), indent=1)
    print("%d models -> %s" % (len(MODELS), out))


if __name__ == "__main__":
    main()
