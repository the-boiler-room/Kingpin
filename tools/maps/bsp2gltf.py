"""bsp2gltf: export a Kingpin map (Quake II engine, IBSP v38) as a reference glTF 2.0 scene for Blender.

Phase 0.2 of the environment roadmap (docs/model-renderer-design.md section 25, E1). Standard library only. The output is
derived from game data: write it OUTSIDE any repository.

    python tools/maps/bsp2gltf.py --game "D:\\Games\\Kingpin-recon" --map pv_h --out "C:\\...\\environment\\pv_h\\reference" [--demo poison.dm2]

Files written to --out (names are a contract other tools depend on):
    NAME_ref.glb                          the scene (self-contained except images)
    textures/<texture path>.png           decoded base textures (the engine's own TGA / PCX / WAL decode)
    lightmaps/NAME_lm_style<slot>_<page>.png    the 1999 lightmap samples laid out as the engine lays them out (see below)
    lightmaps/NAME_lightmap_layout.json   per face: page, x, y, w, h, styles, texturemins (the record of the layout)
    demo_camera.json                      (--demo) per demo frame: number, time, origin, angles, fov, and the frame numbering

Coordinates: positions are in KINGPIN UNITS, converted only by axis: glTF (x, y, z) = (kp.x, kp.z, -kp.y). No scaling.
Blender's glTF importer turns +Y back into +Z. asset.extras.kingpin = {units, up, map, map_sha256, tool_version, ...}.

World geometry: model 0 only (its face range; the BSP walk from model 0's head node supplies the area of each face, because
the leaf lump also holds the leafs of the inline models). One mesh node per (texture, area, surface flags, lightmap page);
each node's extras.kingpin.bsp = {map_sha256, faces: [face ids]}. Sky faces are separate nodes (the flags separate them)
flagged "sky": true; translucent / warped / nodraw / flowing are flagged in the node's extras. Inline models (doors,
func_wall ...): one node `bmodel_<N>_<classname>` (one mesh, one primitive per material and lightmap page).

Per vertex: POSITION, NORMAL (the face plane, flipped for side 1), TEXCOORD_0 (texture UV: s, t as the engine computes them
(gl_rsurf.c GL_BuildPolygonFromSurface) divided by the texture's file size, no flip: glTF's origin is the top-left of the
image and so is the engine's t = 0), TEXCOORD_1 (lightmap UV into the node's atlas page, the engine's formula including its
+8 half-texel sample centre, page 128 x 128), `_KP_FACE` (face id, FLOAT SCALAR; see "Blender" below).

Lightmaps: replays the engine's allocator (gl_model.c CalcSurfaceExtents, gl_rsurf.c LM_AllocBlock / GL_CreateSurfaceLightmap,
one allocator for the whole lump in face order, pages of 128 x 128, first-fit by lowest column; faces with SKY / WARP /
TRANS33 / TRANS66 (SURF_ALPHA 0x1000 counts as TRANS33, as Mod_LoadTexinfo sets it) have no lightmap). Page numbers in file names
are 0-based (the engine's lightmaptexturenum minus 1). One atlas image per style SLOT (0 to 3: the face's styles[slot]) and
page; slot k of a face sits at the same rectangle as its slot 0. The images hold the RAW 1999 samples: no gl_modulate, no
style values applied, no overbright. A face without samples is full bright (255) in slot 0, as the engine builds it.
Which style each slot has per face is in the layout json. Texels no face owns are black.

Lights: `light` entities become KHR_lights_punctual (point; spot when the entity has a `target`, cone = `_cone` degrees
(INFERRED: qrad's half angle, default 10)). Colour = `_color` (0 to 1; INFERRED: components above 1 are 0 to 255).
INTENSITY MAPPING IS PROVISIONAL (INFERRED, not verified against anything): candela = `light` x --light-scale
(default 54351 = 1000 W per light unit in Blender's standard lighting mode, W = cd x 4 pi / 683, assuming 1 Blender unit
= 1 Kingpin unit as written), so a `light 200` becomes a 200 kW Blender lamp, a rough match for a room 100 to 400 units across.
The original keys (light, _color, style, _cone, _fade, target, spawnflags ...) are in the node's extras.kingpin.entity.
`junior` become point lights the same way (INFERRED: `light` default 300 when absent); `lightflare`, `light_sconce` and every
other entity with an origin become empties with their keys in extras (--entities lights limits that to light classes).

Materials: one per (texture, alpha class), baseColorTexture = the PNG; translucent classes use alphaMode BLEND (INFERRED
alpha: 0.33 / 0.66 as the flags say; SURF_ALPHA uses the texture's own alpha).

Blender: the importer keeps `_KP_FACE` as a float mesh attribute named `_KP_FACE` (tools/maps/bsp2gltf_blender_test.py checks
it; the result is in the report). FLOAT was chosen because it round-trips through any importer as a plain attribute and a
face id (< 16.7 million) is exact in a float32; a 2-byte integer attribute would need a 4-byte stride padding and is the
type importers drop most often. Face ids are exact integers in the float.

Demo camera (--demo): follows the client's own parse (src/engine/client/cl_parse.c CL_ParseMessages, cl_ents.c CL_ParseFrame /
CL_ParsePlayerstate / CL_CalcViewValues): origin = pmove.origin / 8 + viewoffset, angles = viewangles + kick_angles, fov = the
playerstate's fov byte (the horizontal fov at 4:3). One keyframe per svc_frame (10 Hz, time = (serverframe - first) / 10).
The sidecar says which numbering it uses: "demo_frame" = 1-based count of svc_frame messages in the file; "serverframe" =
the server's frame number. INFERRED, not established: the engine's r_shot "world frame N" (gl_prof.c Shot_CheckFrame: renders
of a world view since BeginRegistration) equals demo_frame N in a timedemo, because each client frame consumes one demo block
and the first world view happens on the first svc_frame; this was not run (the game is not to be run by this job).
The camera does not add the renderer's +1/16 unit nudge and does not interpolate (lerp = 1, as in a timedemo).
"""
import argparse
import hashlib
import json
import math
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "textures"))
import mkreplace  # noqa: E402  (read_pak, load_tga, load_pcx)

TOOL_VERSION = "bsp2gltf 0.1"
PAGE = 128                      # gl_rsurf.c BLOCK_WIDTH / BLOCK_HEIGHT

LUMP_NAMES = ["entities", "planes", "vertexes", "visibility", "nodes", "texinfo", "faces", "lighting", "leafs",
              "leaffaces", "leafbrushes", "edges", "surfedges", "models", "brushes", "brushsides", "pop", "areas",
              "areaportals"]
SURF_NAMES = {0x1: "light", 0x2: "slick", 0x4: "sky", 0x8: "warp", 0x10: "trans33", 0x20: "trans66", 0x40: "flowing",
              0x80: "nodraw", 0x100: "burnt", 0x400: "specular", 0x800: "diffuse", 0x1000: "alpha",
              0x10000000: "reflect_fake", 0x20000000: "reflect_light"}
SURF_SKY, SURF_WARP, SURF_TRANS33, SURF_TRANS66, SURF_ALPHA = 0x4, 0x8, 0x10, 0x20, 0x1000


class ToolError(Exception):
    pass


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


# ---------------------------------------------------------------- game files (the engine's search order: loose files of the game dir, then paks, later pak first)

class Install:
    def __init__(self, root, game="main"):
        self.dir = os.path.join(root, game)
        if not os.path.isdir(self.dir):
            raise ToolError("game directory not found: " + self.dir)
        self.paks = []
        names = sorted(n for n in os.listdir(self.dir) if n.lower().endswith(".pak"))
        for n in names:
            self.paks.append(mkreplace.read_pak(os.path.join(self.dir, n)))

    def read(self, name):
        name = name.lower().replace("\\", "/")
        p = os.path.join(self.dir, *name.split("/"))
        if os.path.isfile(p):
            with open(p, "rb") as f:
                return f.read()
        for data, files in reversed(self.paks):
            if name in files:
                pos, ln = files[name]
                return data[pos:pos + ln]
        raise FileNotFoundError(name)

    def exists(self, name):
        try:
            self.read(name)
            return True
        except FileNotFoundError:
            return False


# ---------------------------------------------------------------- BSP

class Bsp:
    def __init__(self, data):
        self.data = data
        self.sha256 = hashlib.sha256(data).hexdigest()
        if len(data) < 8 + 19 * 8:
            raise ToolError("not a BSP (too short)")
        ident, ver = struct.unpack_from("<4si", data, 0)
        if ident != b"IBSP" or ver != 38:
            raise ToolError("not an IBSP version 38 file (got %r, %d)" % (ident, ver))
        self.lump = {}
        for i, n in enumerate(LUMP_NAMES):
            o, l = struct.unpack_from("<ii", data, 8 + 8 * i)
            if o < 0 or l < 0 or o + l > len(data):
                raise ToolError("lump %s outside the file" % n)
            self.lump[n] = (o, l)

        def table(name, fmt):
            o, l = self.lump[name]
            sz = struct.calcsize(fmt)
            if l % sz:
                raise ToolError("lump %s: size %d is not a multiple of %d" % (name, l, sz))
            return list(struct.iter_unpack(fmt, data[o:o + l]))

        self.planes = table("planes", "<3ffi")
        self.verts = table("vertexes", "<3f")
        self.nodes = table("nodes", "<i2i3h3hHH")
        self.texinfo = []
        for t in table("texinfo", "<8f2i32si"):
            self.texinfo.append({"vecs": (t[0:4], t[4:8]), "flags": t[8], "value": t[9],
                                 "name": t[10].split(b"\0")[0].decode("latin-1"), "next": t[11]})
        self.faces = []
        for f in table("faces", "<HhiHh4Bi"):
            self.faces.append({"plane": f[0], "side": f[1], "firstedge": f[2], "numedges": f[3], "texinfo": f[4],
                               "styles": list(f[5:9]), "lightofs": f[9]})
        o, l = self.lump["lighting"]
        self.lighting = data[o:o + l]
        self.leafs = table("leafs", "<ihh3h3hHHHH")
        self.leaffaces = [x[0] for x in table("leaffaces", "<H")]
        self.edges = table("edges", "<HH")
        self.surfedges = [x[0] for x in table("surfedges", "<i")]
        self.models = table("models", "<9f3i")
        o, l = self.lump["entities"]
        self.entities = parse_entities(data[o:o + l].split(b"\0")[0].decode("latin-1"))
        for i, f in enumerate(self.faces):
            if not (0 <= f["texinfo"] < len(self.texinfo)):
                raise ToolError("face %d: bad texinfo %d" % (i, f["texinfo"]))
            if not (0 <= f["plane"] < len(self.planes)):
                raise ToolError("face %d: bad plane" % i)
            if f["firstedge"] < 0 or f["firstedge"] + f["numedges"] > len(self.surfedges) or f["numedges"] < 3:
                raise ToolError("face %d: bad edge range" % i)

    def face_vertices(self, fi):
        f = self.faces[fi]
        out = []
        for k in range(f["numedges"]):
            e = self.surfedges[f["firstedge"] + k]
            ed = self.edges[e] if e >= 0 else self.edges[-e]
            vi = ed[0] if e >= 0 else ed[1]
            if vi >= len(self.verts):
                raise ToolError("face %d: bad vertex index" % fi)
            out.append(self.verts[vi])
        return out

    def face_normal(self, fi):
        f = self.faces[fi]
        n = self.planes[f["plane"]][:3]
        return (-n[0], -n[1], -n[2]) if f["side"] else tuple(n)

    def tex_st(self, fi, v):
        vecs = self.texinfo[self.faces[fi]["texinfo"]]["vecs"]
        return tuple(v[0] * vecs[j][0] + v[1] * vecs[j][1] + v[2] * vecs[j][2] + vecs[j][3] for j in range(2))

    def effective_flags(self, fi):
        fl = self.texinfo[self.faces[fi]["texinfo"]]["flags"]
        if fl & SURF_ALPHA:
            fl |= SURF_TRANS33          # Mod_LoadTexinfo
        return fl

    def surface_extents(self, fi):
        """gl_model.c CalcSurfaceExtents: (texturemins[2], extents[2]) with float32 intermediate values"""
        vecs = self.texinfo[self.faces[fi]["texinfo"]]["vecs"]
        mins = [999999.0, 999999.0]
        maxs = [-99999.0, -99999.0]
        for v in self.face_vertices(fi):
            for j in range(2):
                val = f32(v[0] * vecs[j][0] + v[1] * vecs[j][1] + v[2] * vecs[j][2] + vecs[j][3])
                mins[j] = min(mins[j], val)
                maxs[j] = max(maxs[j], val)
        tmin, ext = [], []
        for j in range(2):
            b0 = math.floor(mins[j] / 16)
            b1 = math.ceil(maxs[j] / 16)
            tmin.append(b0 * 16)
            ext.append((b1 - b0) * 16)
        return tmin, ext

    def world_walk(self):
        """walk model 0's head node: (leaf indexes, {face: area}, number of faces seen in leafs of different areas)"""
        head = self.models[0][9]
        leafs, seen, stack = [], set(), [head]
        while stack:
            n = stack.pop()
            if n < 0:
                li = -(n + 1)
                if li in seen:
                    continue
                seen.add(li)
                leafs.append(li)
                continue
            node = self.nodes[n]
            stack.append(node[2])
            stack.append(node[1])
        area = {}
        conflicts = 0
        for li in leafs:
            lf = self.leafs[li]
            for k in range(lf[9], lf[9] + lf[10]):
                fi = self.leaffaces[k]
                if fi not in area:
                    area[fi] = lf[2]
                elif area[fi] != lf[2]:
                    conflicts += 1
        return leafs, area, conflicts


def parse_entities(txt):
    ents, cur = [], None
    for line in txt.split("\n"):
        line = line.strip()
        if line == "{":
            cur = {}
        elif line == "}":
            if cur is not None:
                ents.append(cur)
            cur = None
        elif cur is not None and line.startswith('"'):
            parts = line.split('"')
            if len(parts) >= 4:
                cur[parts[1]] = parts[3]
    return ents


def flag_names(fl):
    names = [n for b, n in SURF_NAMES.items() if fl & b]
    rest = fl & ~sum(SURF_NAMES)
    if rest:
        names.append("bits_0x%x" % rest)
    return names


# ---------------------------------------------------------------- lightmap layout (replays the engine)

class LmAlloc:
    def __init__(self):
        self.pages = 0
        self.allocated = None
        self.new_page()

    def new_page(self):
        self.pages += 1
        self.allocated = [0] * PAGE

    def alloc_block(self, w, h):
        best = PAGE
        x = y = 0
        for i in range(PAGE - w):               # gl_rsurf.c: i < BLOCK_WIDTH - w
            best2 = 0
            j = 0
            while j < w:
                a = self.allocated[i + j]
                if a >= best:
                    break
                if a > best2:
                    best2 = a
                j += 1
            if j == w:
                x, y, best = i, best2, best2
        if best + h > PAGE:
            return None
        for i in range(w):
            self.allocated[x + i] = best + h
        return x, y


def build_lightmaps(bsp):
    """returns layout {face: dict}, atlases {(slot, page): bytearray(128*128*3)}, pages"""
    alloc = LmAlloc()
    layout = {}
    atlases = {}
    for fi, f in enumerate(bsp.faces):
        if bsp.effective_flags(fi) & (SURF_SKY | SURF_TRANS33 | SURF_TRANS66 | SURF_WARP):
            continue
        tmin, ext = bsp.surface_extents(fi)
        w, h = (ext[0] >> 4) + 1, (ext[1] >> 4) + 1
        pos = alloc.alloc_block(w, h)
        if pos is None:
            alloc.new_page()
            pos = alloc.alloc_block(w, h)
            if pos is None:
                raise ToolError("face %d: lightmap %dx%d does not fit a %d page (the engine stops here too)" % (fi, w, h, PAGE))
        page = alloc.pages - 1
        styles = f["styles"]
        nst = 0
        while nst < 4 and styles[nst] != 255:
            nst += 1
        size = w * h
        have = f["lightofs"] != -1
        if have:
            if f["lightofs"] < 0 or f["lightofs"] + nst * size * 3 > len(bsp.lighting):
                raise ToolError("face %d: lightmap samples outside the lighting lump" % fi)
        layout[fi] = {"page": page, "x": pos[0], "y": pos[1], "w": w, "h": h, "styles": styles[:],
                      "texturemins": tmin, "lightofs": f["lightofs"], "samples": have}
        slots = range(max(nst, 1))
        for slot in slots:
            atlas = atlases.get((slot, page))
            if atlas is None:
                atlas = atlases[(slot, page)] = bytearray(PAGE * PAGE * 3)
            if not have:
                if slot == 0:
                    for r in range(h):
                        o = ((pos[1] + r) * PAGE + pos[0]) * 3
                        atlas[o:o + w * 3] = b"\xff" * (w * 3)
                continue
            base = f["lightofs"] + slot * size * 3
            for r in range(h):
                o = ((pos[1] + r) * PAGE + pos[0]) * 3
                atlas[o:o + w * 3] = bsp.lighting[base + r * w * 3:base + (r + 1) * w * 3]
    return layout, atlases, alloc.pages


# ---------------------------------------------------------------- images

def write_png(path, w, h, px):
    """px = RGBA bytes; writes RGB when every alpha is 255"""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    alpha = px[3::4]
    if alpha.count(255) == len(alpha):
        rgb = bytearray(w * h * 3)
        rgb[0::3] = px[0::4]
        rgb[1::3] = px[1::4]
        rgb[2::3] = px[2::4]
        ctype, stride, data = 2, w * 3, bytes(rgb)
    else:
        ctype, stride, data = 6, w * 4, bytes(px)
    raw = b"".join(b"\0" + data[y * stride:(y + 1) * stride] for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n")
        fh.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0)))
        fh.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        fh.write(chunk(b"IEND", b""))
    return ctype == 6


def load_wal(inst, buf):
    name, w, h = struct.unpack_from("<32sII", buf, 0)
    ofs = struct.unpack_from("<4I", buf, 40)[0]
    pal = inst.read("pics/colormap.pcx")[-768:]
    idx = buf[ofs:ofs + w * h]
    if len(idx) != w * h:
        raise ToolError("truncated WAL")
    px = bytearray(w * h * 4)
    for i, p in enumerate(idx):
        px[i * 4:i * 4 + 4] = bytes((pal[p * 3], pal[p * 3 + 1], pal[p * 3 + 2], 0 if p == 255 else 255))
    return w, h, bytes(px)


def load_texture(inst, name):
    """the engine asks for textures/NAME.tga; we also try .pcx and .wal. Returns (w, h, rgba, source file)."""
    for ext in ("tga", "pcx", "wal"):
        fn = "textures/%s.%s" % (name, ext)
        try:
            buf = inst.read(fn)
        except FileNotFoundError:
            continue
        try:
            if ext == "tga":
                return mkreplace.load_tga(buf) + (fn,)
            if ext == "pcx":
                return mkreplace.load_pcx(buf) + (fn,)
            return load_wal(inst, buf) + (fn,)
        except (ValueError, IndexError, struct.error) as e:
            raise ToolError("cannot decode %s: %s (unsupported format)" % (fn, e))
    return None


# ---------------------------------------------------------------- glTF writer

class Glb:
    def __init__(self):
        self.j = {"asset": {"version": "2.0", "generator": TOOL_VERSION}, "scene": 0, "scenes": [{"nodes": []}],
                  "nodes": [], "meshes": [], "materials": [], "textures": [], "images": [],
                  "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
                  "buffers": [{"byteLength": 0}], "bufferViews": [], "accessors": []}
        self.bin = bytearray()

    def view(self, data, target=None):
        while len(self.bin) % 4:
            self.bin.append(0)
        bv = {"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)}
        if target:
            bv["target"] = target
        self.bin += data
        self.j["bufferViews"].append(bv)
        return len(self.j["bufferViews"]) - 1

    def accessor(self, data, ctype, count, atype, target=None, minmax=None):
        acc = {"bufferView": self.view(data, target), "componentType": ctype, "count": count, "type": atype}
        if minmax:
            acc["min"], acc["max"] = minmax
        self.j["accessors"].append(acc)
        return len(self.j["accessors"]) - 1

    def vec3(self, vals):
        mn = [min(v[k] for v in vals) for k in range(3)]
        mx = [max(v[k] for v in vals) for k in range(3)]
        return self.accessor(struct.pack("<%df" % (3 * len(vals)), *[c for v in vals for c in v]), 5126, len(vals),
                             "VEC3", 34962, (mn, mx))

    def vec2(self, vals):
        return self.accessor(struct.pack("<%df" % (2 * len(vals)), *[c for v in vals for c in v]), 5126, len(vals), "VEC2", 34962)

    def scalar_f(self, vals, target=34962, minmax=None):
        return self.accessor(struct.pack("<%df" % len(vals), *vals), 5126, len(vals), "SCALAR", target, minmax)

    def indices(self, idx, nverts):
        if nverts < 65536:
            return self.accessor(struct.pack("<%dH" % len(idx), *idx), 5123, len(idx), "SCALAR", 34963)
        return self.accessor(struct.pack("<%dI" % len(idx), *idx), 5125, len(idx), "SCALAR", 34963)

    def add_node(self, node, parent=None):
        self.j["nodes"].append(node)
        i = len(self.j["nodes"]) - 1
        if parent is None:
            self.j["scenes"][0]["nodes"].append(i)
        else:
            self.j["nodes"][parent].setdefault("children", []).append(i)
        return i

    def write(self, path):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"][0]["byteLength"] = len(self.bin)
        for k in list(self.j):
            if self.j[k] == [] and k not in ("scenes", "nodes"):
                del self.j[k]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        while len(js) % 4:
            js += b" "
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        with open(path, "wb") as f:
            f.write(struct.pack("<4sII", b"glTF", 2, total))
            f.write(struct.pack("<I4s", len(js), b"JSON") + js)
            f.write(struct.pack("<I4s", len(self.bin), b"BIN\0") + bytes(self.bin))


def gl(v):
    """Kingpin -> glTF axes (the only conversion)"""
    return (v[0], v[2], -v[1])


def quat_from_to(a, b):
    """quaternion (x, y, z, w) rotating unit vector a onto unit vector b"""
    d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
    if d > 0.999999:
        return [0, 0, 0, 1]
    if d < -0.999999:
        ax = (1, 0, 0) if abs(a[0]) < 0.9 else (0, 1, 0)
        c = (a[1] * ax[2] - a[2] * ax[1], a[2] * ax[0] - a[0] * ax[2], a[0] * ax[1] - a[1] * ax[0])
        n = math.sqrt(sum(x * x for x in c))
        return [c[0] / n, c[1] / n, c[2] / n, 0]
    c = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
    q = [c[0], c[1], c[2], 1 + d]
    n = math.sqrt(sum(x * x for x in q))
    return [x / n for x in q]


def quat_from_matrix(m):
    """m = 3 columns (X, Y, Z) of a rotation; returns (x, y, z, w)"""
    r00, r10, r20 = m[0]
    r01, r11, r21 = m[1]
    r02, r12, r22 = m[2]
    tr = r00 + r11 + r22
    if tr > 0:
        s = math.sqrt(tr + 1) * 2
        q = [(r21 - r12) / s, (r02 - r20) / s, (r10 - r01) / s, 0.25 * s]
    elif r00 > r11 and r00 > r22:
        s = math.sqrt(1 + r00 - r11 - r22) * 2
        q = [0.25 * s, (r01 + r10) / s, (r02 + r20) / s, (r21 - r12) / s]
    elif r11 > r22:
        s = math.sqrt(1 + r11 - r00 - r22) * 2
        q = [(r01 + r10) / s, 0.25 * s, (r12 + r21) / s, (r02 - r20) / s]
    else:
        s = math.sqrt(1 + r22 - r00 - r11) * 2
        q = [(r02 + r20) / s, (r12 + r21) / s, 0.25 * s, (r10 - r01) / s]
    n = math.sqrt(sum(x * x for x in q))
    return [x / n for x in q]


# ---------------------------------------------------------------- scene

def safe_name(s):
    return "".join(c if c.isalnum() or c in "_-." else "_" for c in s)


def vec_key(e, key, n=3, default=None):
    s = e.get(key)
    if s is None:
        return default
    try:
        v = [float(x) for x in s.split()]
    except ValueError:
        raise ToolError("entity key %s=%r is not numeric" % (key, s))
    if len(v) != n:
        raise ToolError("entity key %s=%r should have %d numbers" % (key, s, n))
    return v


def alpha_class(fl):
    if fl & SURF_ALPHA:
        return "alpha"
    if fl & SURF_TRANS66:
        return "trans66"
    if fl & SURF_TRANS33:
        return "trans33"
    return "opaque"


def build(args):
    inst = Install(args.game, args.dir)
    mapname = args.map.lower()
    try:
        bsp_bytes = inst.read("maps/%s.bsp" % mapname)
    except FileNotFoundError:
        raise ToolError("map not found (loose or in a pak): maps/%s.bsp" % mapname)
    bsp = Bsp(bsp_bytes)
    out = args.out
    os.makedirs(out, exist_ok=True)
    nf = len(bsp.faces)
    print("%s: %d bytes, sha256 %s" % (mapname, len(bsp_bytes), bsp.sha256))
    print("  faces %d, texinfos %d, vertices %d, leafs %d, models %d, entities %d" % (
        nf, len(bsp.texinfo), len(bsp.verts), len(bsp.leafs), len(bsp.models), len(bsp.entities)))

    # which faces belong to which model
    owner = [None] * nf
    for mi, m in enumerate(bsp.models):
        for fi in range(m[10], m[10] + m[11]):
            if fi >= nf:
                raise ToolError("model %d: face range outside the lump" % mi)
            if owner[fi] is not None:
                raise ToolError("face %d belongs to models %d and %d" % (fi, owner[fi], mi))
            owner[fi] = mi
    unowned = [i for i in range(nf) if owner[i] is None]
    if unowned:
        print("  note: %d faces belong to no model (ids %s ...); exported with the world nodes" % (len(unowned), unowned[:5]))
        for i in unowned:
            owner[i] = 0
    leafs, area_of, conflicts = bsp.world_walk()
    world_faces = [i for i in range(nf) if owner[i] == 0]
    walked = set(area_of)
    outside = walked - set(world_faces)
    if outside:
        raise ToolError("the walk from model 0's head node reaches %d faces that model 0 does not own" % len(outside))
    noarea = [i for i in world_faces if i not in walked]
    print("  world model: %d faces (walk: %d leafs, %d faces seen in leafs, %d faces in no world leaf -> area -1, %d faces in leafs of two areas -> first area)" % (
        len(world_faces), len(leafs), len(walked), len(noarea), conflicts))
    print("  inline models: %d, faces %d" % (len(bsp.models) - 1, nf - len(world_faces)))

    # textures
    names = sorted({t["name"] for t in bsp.texinfo})
    tex = {}
    missing = []
    for n in names:
        r = load_texture(inst, n)
        if r is None:
            missing.append(n)
        else:
            tex[n] = r
    if missing:
        if not args.allow_missing:
            raise ToolError("%d textures not found as .tga / .pcx / .wal: %s (use --allow-missing for an 8x8 stand-in like the engine's notexture)" % (
                len(missing), ", ".join(missing[:10])))
        for n in missing:
            px = bytearray()
            for y in range(8):
                for x in range(8):
                    px += bytes((255, 0, 255, 255)) if (x // 4 + y // 4) % 2 else bytes((0, 0, 0, 255))
            tex[n] = (8, 8, bytes(px), None)
    tex_files = {}
    for n, (w, h, px, src) in tex.items():
        path = os.path.join(out, "textures", *n.lower().split("/")) + ".png"
        has_alpha = write_png(path, w, h, px)
        tex_files[n] = ("textures/" + n.lower() + ".png", w, h, has_alpha, src)
    print("  textures: %d written (%d missing)" % (len(tex), len(missing)))

    # lightmaps
    layout, atlases, npages = build_lightmaps(bsp)
    lmdir = os.path.join(out, "lightmaps")
    os.makedirs(lmdir, exist_ok=True)
    lm_files = {}
    for (slot, page), buf in sorted(atlases.items()):
        fn = "lightmaps/%s_lm_style%d_%d.png" % (mapname, slot, page)
        rgba = bytearray(PAGE * PAGE * 4)
        rgba[0::4] = buf[0::3]
        rgba[1::4] = buf[1::3]
        rgba[2::4] = buf[2::3]
        rgba[3::4] = b"\xff" * (PAGE * PAGE)
        write_png(os.path.join(out, fn), PAGE, PAGE, bytes(rgba))
        lm_files[(slot, page)] = fn
    slots_used = sorted({s for s, _ in atlases})
    styles_hist = {}
    for lf in layout.values():
        for s in lf["styles"]:
            if s != 255:
                styles_hist[s] = styles_hist.get(s, 0) + 1
    layout_json = {
        "map": mapname, "map_sha256": bsp.sha256, "tool_version": TOOL_VERSION, "page_size": PAGE,
        "page_numbering": "0-based = the engine's lightmaptexturenum - 1; one allocator for the whole lump, faces in file order",
        "uv1": "u = (s - texturemins_s + (x * 16) + 8) / (page_size * 16), v likewise with t and y; s, t = the texinfo projection of the vertex; no flip (row 0 of the png = the engine's t = 0)",
        "texel_units": 16, "slots": slots_used, "pages": npages,
        "files": {"%d_%d" % k: v for k, v in lm_files.items()},
        "samples": "raw 1999 samples (no gl_modulate, no style values, no overbright); faces without samples are 255 in slot 0",
        "faces": {str(fi): lf for fi, lf in layout.items()},
    }
    with open(os.path.join(out, "lightmaps", "%s_lightmap_layout.json" % mapname), "w") as f:
        json.dump(layout_json, f, separators=(",", ":"))
    print("  lightmaps: %d pages, slots %s, %d atlas images, %d faces with a lightmap, styles used %s" % (
        npages, slots_used, len(lm_files), len(layout), sorted(styles_hist)))

    g = Glb()
    g.j["extensionsUsed"] = ["KHR_lights_punctual"]
    g.j["extensions"] = {"KHR_lights_punctual": {"lights": []}}
    lights = g.j["extensions"]["KHR_lights_punctual"]["lights"]
    kp_asset = {"units": "kingpin", "up": "+Z in game, +Y in file", "map": mapname, "map_sha256": bsp.sha256,
                "tool_version": TOOL_VERSION,
                "axes": "glTF (x, y, z) = (kp.x, kp.z, -kp.y); no scaling",
                "lightmap_layout": "lightmaps/%s_lightmap_layout.json" % mapname,
                "light_intensity": "PROVISIONAL (INFERRED): candela = light x %g" % args.light_scale}
    g.j["asset"]["extras"] = {"kingpin": kp_asset}

    # materials: one per (texture, alpha class)
    mat_of = {}
    img_of = {}

    def material(texname, ac):
        key = (texname, ac)
        if key in mat_of:
            return mat_of[key]
        uri, w, h, has_alpha, src = tex_files[texname]
        if texname not in img_of:
            g.j["images"].append({"name": texname, "uri": urllib_quote(uri)})
            g.j["textures"].append({"sampler": 0, "source": len(g.j["images"]) - 1})
            img_of[texname] = len(g.j["textures"]) - 1
        m = {"name": texname if ac == "opaque" else "%s [%s]" % (texname, ac),
             "pbrMetallicRoughness": {"baseColorTexture": {"index": img_of[texname]}, "metallicFactor": 0.0,
                                      "roughnessFactor": 1.0},
             "extras": {"kingpin": {"texture": texname, "alpha_class": ac, "source": src, "size": [w, h]}}}
        if ac == "trans33":
            m["pbrMetallicRoughness"]["baseColorFactor"] = [1, 1, 1, 0.33]
        elif ac == "trans66":
            m["pbrMetallicRoughness"]["baseColorFactor"] = [1, 1, 1, 0.66]
        if ac != "opaque":
            m["alphaMode"] = "BLEND"
            m["doubleSided"] = True
        g.j["materials"].append(m)
        mat_of[key] = len(g.j["materials"]) - 1
        return mat_of[key]

    flips = [0, 0]

    def face_geometry(fi):
        """-> positions (glTF), normal, uv0, uv1, triangle index list (local)"""
        verts = bsp.face_vertices(fi)
        n = bsp.face_normal(fi)
        # Newell normal of the polygon in the engine's order: reverse the polygon when it disagrees with the plane normal
        nx = ny = nz = 0.0
        for i in range(len(verts)):
            a, b = verts[i], verts[(i + 1) % len(verts)]
            nx += (a[1] - b[1]) * (a[2] + b[2])
            ny += (a[2] - b[2]) * (a[0] + b[0])
            nz += (a[0] - b[0]) * (a[1] + b[1])
        if nx * n[0] + ny * n[1] + nz * n[2] < 0:
            order = list(range(len(verts) - 1, -1, -1))
            flips[1] += 1
        else:
            order = list(range(len(verts)))
            flips[0] += 1
        tinfo = bsp.texinfo[bsp.faces[fi]["texinfo"]]
        tw, th = tex_files[tinfo["name"]][1:3]
        lf = layout.get(fi)
        pos, uv0, uv1 = [], [], []
        for vi in order:
            v = verts[vi]
            s, t = bsp.tex_st(fi, v)
            uv0.append((s / tw, t / th))
            if lf:
                u1 = (s - lf["texturemins"][0] + lf["x"] * 16 + 8) / (PAGE * 16)
                v1 = (t - lf["texturemins"][1] + lf["y"] * 16 + 8) / (PAGE * 16)
                uv1.append((u1, v1))
            else:
                uv1.append((0.0, 0.0))
            pos.append(gl(v))
        ng = gl(n)
        tris = []
        for i in range(1, len(order) - 1):
            tris.append((0, i, i + 1))
        return pos, [ng] * len(pos), uv0, uv1, tris

    def make_primitive(face_ids, matidx):
        P, N, U0, U1, F, I = [], [], [], [], [], []
        for fi in face_ids:
            pos, nrm, u0, u1, tris = face_geometry(fi)
            base = len(P)
            P += pos
            N += nrm
            U0 += u0
            U1 += u1
            F += [float(fi)] * len(pos)
            for t in tris:
                I += [base + t[0], base + t[1], base + t[2]]
        prim = {"attributes": {"POSITION": g.vec3(P), "NORMAL": g.vec3(N), "TEXCOORD_0": g.vec2(U0),
                               "TEXCOORD_1": g.vec2(U1), "_KP_FACE": g.scalar_f(F)},
                "indices": g.indices(I, len(P)), "material": matidx}
        return prim, len(P), len(I) // 3

    totals = {"verts": 0, "tris": 0, "nodes": 0}

    def page_of(fi):
        return layout[fi]["page"] if fi in layout else -1

    def bsp_extras(faces):
        return {"map_sha256": bsp.sha256, "faces": faces}

    def surface_summary(fl):
        return {"flags": fl, "flag_names": flag_names(fl), "sky": bool(fl & SURF_SKY), "warp": bool(fl & SURF_WARP),
                "translucent": bool(fl & (SURF_TRANS33 | SURF_TRANS66 | SURF_ALPHA)), "nodraw": bool(fl & 0x80),
                "flowing": bool(fl & 0x40)}

    # ---- world nodes
    world_root = g.add_node({"name": "world", "extras": {"kingpin": {"model": 0, "map_sha256": bsp.sha256}}})
    groups = {}
    for fi in world_faces:
        tn = bsp.texinfo[bsp.faces[fi]["texinfo"]]["name"]
        fl = bsp.texinfo[bsp.faces[fi]["texinfo"]]["flags"]
        groups.setdefault((tn, area_of.get(fi, -1), fl, page_of(fi)), []).append(fi)
    for key in sorted(groups):
        tn, area, fl, page = key
        fids = groups[key]
        prim, nv, nt = make_primitive(fids, material(tn, alpha_class(bsp.effective_flags(fids[0]))))
        name = "w_a%d_%s_p%d" % (area, safe_name(tn), page) + ("_f%x" % fl if fl else "")
        kp = {"bsp": bsp_extras(fids), "texture": tn, "area": area, "model": 0,
              "surface": surface_summary(fl), "lightmap_page": page}
        if page >= 0:
            kp["lightmap_files"] = {str(s): lm_files[(s, page)] for s in slots_used if (s, page) in lm_files}
        kp["sky"] = bool(fl & SURF_SKY)
        mi = len(g.j["meshes"])
        g.j["meshes"].append({"name": name, "primitives": [prim]})
        g.add_node({"name": name, "mesh": mi, "extras": {"kingpin": kp}}, world_root)
        totals["verts"] += nv
        totals["tris"] += nt
        totals["nodes"] += 1
    world_nodes = totals["nodes"]
    world_verts = totals["verts"]

    # ---- inline models
    bm_root = g.add_node({"name": "bmodels", "extras": {"kingpin": {"note": "inline models, one node each"}}})
    ent_of_model = {}
    for ei, e in enumerate(bsp.entities):
        m = e.get("model", "")
        if m.startswith("*") and m[1:].isdigit():
            ent_of_model.setdefault(int(m[1:]), (ei, e))
    for mi_ in range(1, len(bsp.models)):
        m = bsp.models[mi_]
        fids = list(range(m[10], m[10] + m[11]))
        ei, e = ent_of_model.get(mi_, (None, {"classname": "unowned"}))
        name = "bmodel_%d_%s" % (mi_, e.get("classname", "unowned"))
        kp = {"bmodel": mi_, "entity_index": ei, "entity": e, "origin": list(m[6:9]), "mins": list(m[0:3]),
              "maxs": list(m[3:6]), "bsp": bsp_extras(fids), "model": mi_}
        if not fids:
            g.add_node({"name": name, "extras": {"kingpin": kp}}, bm_root)
            continue
        pg = {}
        for fi in fids:
            tinfo = bsp.texinfo[bsp.faces[fi]["texinfo"]]
            pg.setdefault((tinfo["name"], tinfo["flags"], page_of(fi)), []).append(fi)
        prims, prim_info = [], []
        for key in sorted(pg):
            tn, fl, page = key
            p, nv, nt = make_primitive(pg[key], material(tn, alpha_class(bsp.effective_flags(pg[key][0]))))
            prims.append(p)
            prim_info.append({"texture": tn, "faces": pg[key], "lightmap_page": page, "surface": surface_summary(fl)})
            totals["verts"] += nv
            totals["tris"] += nt
        kp["primitives"] = prim_info
        kp["lightmap_pages"] = sorted({pi["lightmap_page"] for pi in prim_info})
        kp["sky"] = any(pi["surface"]["sky"] for pi in prim_info)
        mesh = len(g.j["meshes"])
        g.j["meshes"].append({"name": name, "primitives": prims})
        g.add_node({"name": name, "mesh": mesh, "extras": {"kingpin": kp}}, bm_root)
        totals["nodes"] += 1

    # ---- entities
    lights_root = g.add_node({"name": "lights", "extras": {"kingpin": {"note": "light and junior entities"}}})
    ents_root = g.add_node({"name": "entities", "extras": {"kingpin": {"note": "point entities as empties"}}})
    by_targetname = {}
    for e in bsp.entities:
        if "targetname" in e:
            by_targetname.setdefault(e["targetname"], e)
    n_lights = n_empties = 0
    light_classes = ("light", "junior")
    for ei, e in enumerate(bsp.entities):
        cn = e.get("classname", "")
        if cn == "worldspawn" or e.get("model", "").startswith("*"):
            continue
        org = vec_key(e, "origin", 3)
        if org is None:
            continue
        kp = {"entity_index": ei, "classname": cn, "entity": e}
        if cn in light_classes:
            val = float(e.get("light", "300"))
            col = vec_key(e, "_color", 3, [1.0, 1.0, 1.0])
            if max(col) > 1.0:
                col = [c / 255.0 for c in col]
            light = {"type": "point", "color": col, "intensity": val * args.light_scale, "name": "%s_%d" % (cn, ei),
                     "extras": {"kingpin": {"light": val, "light_scale": args.light_scale}}}
            node = {"name": "%s_%d" % (cn, ei), "translation": list(gl(org))}
            tgt = e.get("target")
            if cn == "light" and tgt:
                te = by_targetname.get(tgt)
                if te is None:
                    raise ToolError("light %d: target %r has no entity" % (ei, tgt))
                to = vec_key(te, "origin", 3)
                if to is None:
                    raise ToolError("light %d: target %r has no origin" % (ei, tgt))
                d = [to[k] - org[k] for k in range(3)]
                ln = math.sqrt(sum(x * x for x in d))
                if ln > 0:
                    dg = gl([x / ln for x in d])
                    node["rotation"] = quat_from_to((0, 0, -1), dg)
                cone = float(e.get("_cone", "10"))
                light["type"] = "spot"
                light["spot"] = {"innerConeAngle": 0.0, "outerConeAngle": min(math.radians(cone), math.pi / 2)}
            lights.append(light)
            node["extensions"] = {"KHR_lights_punctual": {"light": len(lights) - 1}}
            kp["kind"] = "light"
            node["extras"] = {"kingpin": kp}
            g.add_node(node, lights_root)
            n_lights += 1
        elif args.entities == "all" or cn.startswith("light"):
            kp["kind"] = "empty"
            g.add_node({"name": "%s_%d" % (cn, ei), "translation": list(gl(org)), "extras": {"kingpin": kp}}, ents_root)
            n_empties += 1
    print("  lights (light + junior) %d, empties %d" % (n_lights, n_empties))

    demo = None
    if args.demo:
        demo = add_demo_camera(g, args, mapname, bsp)

    kp_asset["stats"] = {"faces": nf, "world_faces": len(world_faces), "world_nodes": world_nodes,
                         "textures": len(tex), "lights": n_lights}
    if not lights:
        del g.j["extensions"]
        g.j["extensionsUsed"] = []
    glb_path = os.path.join(out, "%s_ref.glb" % mapname)
    g.write(glb_path)
    size = os.path.getsize(glb_path)
    print("  winding: %d faces kept the engine order, %d reversed" % tuple(flips))
    print("  scene: %d mesh nodes (%d world, %d inline), %d vertices (%d world), %d triangles, %d materials, %d bytes (%.1f MB)" % (
        totals["nodes"], world_nodes, totals["nodes"] - world_nodes, totals["verts"], world_verts, totals["tris"],
        len(g.j["materials"]), size, size / 1048576.0))
    print("  wrote " + glb_path)
    return {"glb": glb_path, "bsp": bsp, "demo": demo}


def urllib_quote(uri):
    from urllib.parse import quote
    return quote(uri)


# ---------------------------------------------------------------- demo (.dm2)

SVC = {"muzzleflash": 1, "muzzleflash2": 2, "muzzleflash3": 3, "temp_entity": 4, "layout": 5, "inventory": 6, "hud": 7,
       "nop": 8, "disconnect": 9, "reconnect": 10, "sound": 11, "print": 12, "stufftext": 13, "serverdata": 14,
       "configstring": 15, "spawnbaseline": 16, "centerprint": 17, "download": 18, "playerinfo": 19, "frame": 22}


class Reader:
    """MSG_Read* of src/engine/qcommon/common.c"""

    def __init__(self, data):
        self.d = data
        self.p = 0

    def need(self, n):
        if self.p + n > len(self.d):
            raise ValueError("read past the end of the block")

    def byte(self):
        self.need(1)
        v = self.d[self.p]
        self.p += 1
        return v

    def char(self):
        v = self.byte()
        return v - 256 if v > 127 else v

    def short(self):
        self.need(2)
        v = struct.unpack_from("<h", self.d, self.p)[0]
        self.p += 2
        return v

    def ushort(self):
        self.need(2)
        v = struct.unpack_from("<H", self.d, self.p)[0]
        self.p += 2
        return v

    def long(self):
        self.need(4)
        v = struct.unpack_from("<i", self.d, self.p)[0]
        self.p += 4
        return v

    def string(self):
        out = bytearray()
        while True:
            c = self.char()
            if c == -1 or c == 0:       # MSG_ReadString stops at 0 and at 0xFF
                break
            out.append(c)
        return out.decode("latin-1")

    def angle16(self):
        return self.short() * (360.0 / 65536)


PS_M_TYPE, PS_M_ORIGIN, PS_M_VELOCITY, PS_M_TIME, PS_M_FLAGS, PS_M_GRAVITY, PS_M_DELTA_ANGLES = 1, 2, 4, 8, 16, 32, 64
PS_VIEWOFFSET, PS_VIEWANGLES, PS_KICKANGLES, PS_BLEND, PS_FOV, PS_WEAPONINDEX, PS_WEAPONFRAME, PS_RDFLAGS = (
    1 << 8, 1 << 9, 1 << 10, 1 << 11, 1 << 12, 1 << 13, 1 << 14, 1 << 15)
MAX_STATS, MAX_MODEL_PARTS, MAX_MODELPART_OBJECTS = 32, 8, 8


def new_ps():
    return {"origin": [0, 0, 0], "viewoffset": [0.0] * 3, "viewangles": [0.0] * 3, "kick": [0.0] * 3, "fov": 0}


def parse_playerstate(r, old):
    """cl_ents.c CL_ParsePlayerstate (the fields a camera needs are kept; every field is read to stay in sync)"""
    ps = {k: (list(v) if isinstance(v, list) else v) for k, v in (old or new_ps()).items()}
    flags = r.ushort()
    if flags & PS_M_TYPE:
        r.byte()
    if flags & PS_M_ORIGIN:
        ps["origin"] = [r.short(), r.short(), r.short()]
    if flags & PS_M_VELOCITY:
        r.short(), r.short(), r.short()
    if flags & PS_M_TIME:
        r.byte()
    if flags & PS_M_FLAGS:
        r.byte()
    if flags & PS_M_GRAVITY:
        r.short()
    if flags & PS_M_DELTA_ANGLES:
        r.short(), r.short(), r.short()
    if flags & PS_VIEWOFFSET:
        ps["viewoffset"] = [r.char() * 0.25, r.char() * 0.25, r.angle16()]
    if flags & PS_VIEWANGLES:
        ps["viewangles"] = [r.angle16(), r.angle16(), r.angle16()]
    if flags & PS_KICKANGLES:
        ps["kick"] = [r.char() * 0.25, r.char() * 0.25, r.char() * 0.25]
    if flags & PS_WEAPONINDEX:
        r.byte()
        partbits = r.byte()
        for i in range(MAX_MODEL_PARTS):
            if not partbits & (1 << i):
                continue
            sub = r.byte()
            if sub & 1:
                r.byte()
            if sub & 2:
                r.byte()
            if sub & 4:
                objbits = r.byte()
                for j in range(MAX_MODELPART_OBJECTS):
                    if objbits & (1 << j):
                        r.byte()
    if flags & PS_WEAPONFRAME:
        r.byte()
        for _ in range(6):
            r.char()
    if flags & PS_BLEND:
        for _ in range(4):
            r.byte()
    if flags & PS_FOV:
        ps["fov"] = r.byte()
    if flags & PS_RDFLAGS:
        r.byte()
    statbits = r.long() & 0xFFFFFFFF
    for i in range(MAX_STATS):
        if statbits & (1 << i):
            r.short()
    return ps


def parse_dm2(data):
    """-> dict(levelname, protocol, frames [dict], blocks, notes). Blocks are [int32 length][message]; the message is what
    CL_ParseMessages reads: reliable messages first, then svc_frame (frame header, playerinfo, packetentities), then the
    datagram. Everything before svc_frame is skipped by its real layout; after the playerinfo the rest of the block is not
    needed (the entities are not parsed: INFERRED that nothing after them matters for a camera)."""
    p, blocks = 0, []
    while True:
        if p + 4 > len(data):
            raise ValueError("demo ends without the -1 terminator at offset %d" % p)
        n = struct.unpack_from("<i", data, p)[0]
        p += 4
        if n == -1:
            break
        if n < 0 or n > 0x10000 or p + n > len(data):
            raise ValueError("bad demo block length %d at offset %d" % (n, p - 4))
        blocks.append(data[p:p + n])
        p += n
    info = {"levelname": None, "protocol": None, "playernum": None, "gamedir": None}
    frames, history, notes = [], {}, []
    skipped = 0
    baseline_blocks = 0
    for bi, blk in enumerate(blocks):
        r = Reader(blk)
        try:
            while r.p < len(blk):
                cmd = r.byte()
                if cmd == SVC["nop"]:
                    continue
                if cmd == SVC["print"]:
                    r.byte()
                    r.string()
                elif cmd in (SVC["stufftext"], SVC["centerprint"], SVC["layout"]):
                    r.string()
                elif cmd == SVC["serverdata"]:
                    info["protocol"] = r.long()
                    r.long()
                    r.byte()
                    info["gamedir"] = r.string()
                    info["playernum"] = r.short()
                    info["levelname"] = r.string()
                elif cmd == SVC["configstring"]:
                    r.short()
                    r.string()
                elif cmd == SVC["sound"]:
                    fl = r.byte()
                    r.byte()
                    if fl & 1:
                        r.byte()
                    if fl & 2:
                        r.byte()
                    if fl & 16:
                        r.byte()
                    elif fl & 32:
                        r.byte()
                    if fl & 8:
                        r.short()
                    if fl & 4:
                        r.short(), r.short(), r.short()
                elif cmd == SVC["spawnbaseline"]:
                    if frames:
                        raise ValueError("svc_spawnbaseline after the first frame (not parsed)")
                    baseline_blocks += 1        # the entity baselines come before the first frame; their delta layout is not needed
                    break
                elif cmd == SVC["inventory"]:
                    for _ in range(256):    # MAX_ITEMS (INFERRED 256; not met in the demos tried: inventory comes after the frame)
                        r.short()
                elif cmd == SVC["frame"]:
                    if info["protocol"] is None:
                        raise ValueError("svc_frame before svc_serverdata")
                    sf = r.long()
                    df = r.long()
                    if info["protocol"] != 26:
                        r.byte()                # surpressCount
                    alen = r.byte()
                    r.need(alen)
                    r.p += alen
                    if r.byte() != SVC["playerinfo"]:
                        raise ValueError("svc_frame not followed by svc_playerinfo")
                    if df <= 0:
                        old = None
                    else:
                        old = history.get(df)
                        if old is None:
                            notes.append("frame %d: delta frame %d not available, delta taken from zero" % (sf, df))
                    ps = parse_playerstate(r, old)
                    history[sf] = ps
                    frames.append({"serverframe": sf, "deltaframe": df, "ps": ps, "block": bi})
                    break
                else:
                    raise ValueError("unhandled svc %d before a frame" % cmd)
        except ValueError as e:
            skipped += 1
            notes.append("block %d skipped: %s" % (bi, e))
    return {"info": info, "frames": frames, "blocks": len(blocks), "skipped": skipped, "baseline_blocks": baseline_blocks, "notes": notes}


def angle_vectors(a):
    """q_shared.c AngleVectors (pitch, yaw, roll degrees) -> forward, right, up in Kingpin axes"""
    sy, cy = math.sin(math.radians(a[1])), math.cos(math.radians(a[1]))
    sp, cp = math.sin(math.radians(a[0])), math.cos(math.radians(a[0]))
    sr, cr = math.sin(math.radians(a[2])), math.cos(math.radians(a[2]))
    fwd = (cp * cy, cp * sy, -sp)
    right = (-1 * sr * sp * cy + -1 * cr * -sy, -1 * sr * sp * sy + -1 * cr * cy, -1 * sr * cp)
    up = (cr * sp * cy + -sr * -sy, cr * sp * sy + -sr * cy, cr * cp)
    return fwd, right, up


def camera_quat(angles):
    fwd, right, up = angle_vectors(angles)
    X, Y, Z = gl(right), gl(up), gl((-fwd[0], -fwd[1], -fwd[2]))
    return quat_from_matrix((X, Y, Z))


def add_demo_camera(g, args, mapname, bsp):
    path = args.demo
    if not os.path.isfile(path):
        cand = os.path.join(args.game, args.dir, "demos", path)
        if os.path.isfile(cand):
            path = cand
        else:
            raise ToolError("demo not found: %s (also tried %s)" % (args.demo, cand))
    with open(path, "rb") as f:
        raw = f.read()
    try:
        d = parse_dm2(raw)
    except ValueError as e:
        raise ToolError("demo %s: %s" % (path, e))
    if not d["frames"]:
        raise ToolError("demo %s has no svc_frame" % path)
    lvl = d["info"]["levelname"]
    frames = d["frames"]
    sf0 = frames[0]["serverframe"]
    missing = sum(1 for a, b in zip(frames, frames[1:]) if b["serverframe"] != a["serverframe"] + 1)
    print("  demo %s: %d blocks, %d svc_frame, %d blocks skipped, %d baseline blocks (before the first frame), %d gaps in server frame numbers, level %r, protocol %s" % (
        os.path.basename(path), d["blocks"], len(frames), d["skipped"], d["baseline_blocks"], missing, lvl, d["info"]["protocol"]))
    for n in d["notes"][:5]:
        print("    note: " + n)
    if d["skipped"]:
        raise ToolError("demo: %d blocks could not be parsed (%s); refusing to write a camera with unknown gaps" % (d["skipped"], d["notes"][0]))
    rows, times, trans, rots = [], [], [], []
    prev = None
    for i, fr in enumerate(frames):
        ps = fr["ps"]
        org = [ps["origin"][k] * 0.125 + ps["viewoffset"][k] for k in range(3)]
        ang = [ps["viewangles"][k] + ps["kick"][k] for k in range(3)]
        t = (fr["serverframe"] - sf0) * 0.1
        q = camera_quat(ang)
        if prev is not None and sum(a * b for a, b in zip(q, prev)) < 0:
            q = [-x for x in q]
        prev = q
        times.append(t)
        trans.append(gl(org))
        rots.append(q)
        rows.append({"demo_frame": i + 1, "serverframe": fr["serverframe"], "time": round(t, 4),
                     "origin": [round(x, 4) for x in org], "angles": [round(x, 4) for x in ang], "fov": ps["fov"]})
    fovs = [r["fov"] for r in rows if r["fov"]]
    fov = max(set(fovs), key=fovs.count) if fovs else 90
    yfov = 2 * math.atan(math.tan(math.radians(fov) / 2) * 3 / 4)
    g.j["cameras"] = [{"name": "demo_camera", "type": "perspective",
                       "perspective": {"yfov": yfov, "aspectRatio": 4 / 3, "znear": 1.0, "zfar": 16384.0}}]
    cam = g.add_node({"name": "demo_camera", "camera": 0, "translation": list(trans[0]), "rotation": rots[0],
                      "extras": {"kingpin": {"demo": os.path.basename(path), "frames": len(rows), "fov_x_4x3": fov,
                                             "sidecar": "demo_camera.json"}}})
    tin = g.scalar_f(times, target=None, minmax=([min(times)], [max(times)]))
    tout = g.accessor(struct.pack("<%df" % (3 * len(trans)), *[c for v in trans for c in v]), 5126, len(trans), "VEC3")
    rout = g.accessor(struct.pack("<%df" % (4 * len(rots)), *[c for v in rots for c in v]), 5126, len(rots), "VEC4")
    g.j["animations"] = [{"name": "demo_camera", "samplers": [
        {"input": tin, "output": tout, "interpolation": "LINEAR"},
        {"input": tin, "output": rout, "interpolation": "LINEAR"}],
        "channels": [{"sampler": 0, "target": {"node": cam, "path": "translation"}},
                     {"sampler": 1, "target": {"node": cam, "path": "rotation"}}]}]
    by = {r["demo_frame"]: r for r in rows}
    sidecar = {
        "demo": os.path.basename(path), "demo_sha256": hashlib.sha256(raw).hexdigest(), "level": lvl,
        "map": mapname, "map_sha256": bsp.sha256, "tool_version": TOOL_VERSION, "units": "kingpin",
        "coordinates": "Kingpin axes (x, y, z up), angles (pitch, yaw, roll) in degrees as the client's refdef; the .glb node uses glTF axes",
        "rate_hz": 10, "view": "origin = pmove.origin/8 + viewoffset, angles = viewangles + kick_angles (cl_ents.c CL_CalcViewValues, no prediction in a demo); no +1/16 nudge, no lerp",
        "numbering": {
            "demo_frame": "1-based count of svc_frame messages in the file (the first svc_frame is 1)",
            "serverframe": "the server's frame number inside svc_frame; glTF animation time = (serverframe - %d) / 10 s" % sf0,
            "world_frame_INFERRED": "the engine's r_shot 'world frame N' (renders of a world view since BeginRegistration) is taken to be demo_frame N in a timedemo (one demo block per client frame, the first world view on the first svc_frame). NOT ESTABLISHED: the game was not run; check against kpshot_2 / kpshot_30 from a poison run.",
        },
        "shot_frames_INFERRED": {"2": by.get(2), "30": by.get(30)},
        "fov_note": "fov = the playerstate fov byte = horizontal degrees at 4:3 (V_AdjustFov); the glTF camera uses yfov for the most common value (%d)" % fov,
        "frames": rows,
    }
    with open(os.path.join(args.out, "demo_camera.json"), "w") as f:
        json.dump(sidecar, f, indent=1)
    print("  demo camera: %d keyframes, %.1f s, fov %d; world frames 2 and 30 (INFERRED numbering) at %s and %s" % (
        len(rows), times[-1], fov, by.get(2, {}).get("origin"), by.get(30, {}).get("origin")))
    return sidecar


def main():
    ap = argparse.ArgumentParser(description="Export a Kingpin map as a reference glTF scene (see the module docstring).")
    ap.add_argument("--game", required=True, help="install directory (the one that holds main/)")
    ap.add_argument("--dir", default="main", help="game subdirectory (default main)")
    ap.add_argument("--map", required=True, help="map name without maps/ and .bsp, e.g. pv_h")
    ap.add_argument("--out", required=True, help="output directory (OUTSIDE any repository)")
    ap.add_argument("--demo", help=".dm2 file (a path, or a name in <game>/<dir>/demos): adds the animated demo_camera")
    ap.add_argument("--light-scale", type=float, default=54351.0, help="candela per `light` unit (provisional; default = 1000 W per unit in Blender)")
    ap.add_argument("--entities", choices=("all", "lights"), default="all", help="empties for every point entity, or only light* classes")
    ap.add_argument("--allow-missing", action="store_true", help="8x8 stand-in for textures that are not in the install")
    args = ap.parse_args()
    out_abs = os.path.abspath(args.out)
    repo = os.path.abspath(os.path.join(HERE, "..", ".."))
    try:
        inside = os.path.commonpath([out_abs, repo]) == repo
    except ValueError:
        inside = False
    if inside:
        print("error: --out is inside the repository; the output is derived from game data", file=sys.stderr)
        return 2
    args.out = out_abs
    try:
        build(args)
    except ToolError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
