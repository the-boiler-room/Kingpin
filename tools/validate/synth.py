"""Synthetic test files for the format validator and the loaders: tiny MD2 / MDX originals, glTF binaries and PNG / JPEG-like images,
written from scratch (nothing here comes from game data). Standard library only. Imported by mkcorpus.py."""
import json
import struct
import zlib


# ---------------------------------------------------------------------------------------------------------------- originals
def md2(num_frames=1, name="t.md2"):
    """a 4-vertex, 2-triangle MD2 with `num_frames` frames and one fan command"""
    num_xyz, num_st, num_tris = 4, 4, 2
    framesize = 40 + 4 * num_xyz
    ofs_skins = 68
    ofs_st = ofs_skins + 64
    ofs_tris = ofs_st + num_st * 4
    ofs_frames = ofs_tris + num_tris * 12
    glcmds = struct.pack("<i", -4) + b"".join(struct.pack("<ffi", s, t, i) for i, (s, t) in enumerate([(0, 0), (1, 0), (1, 1), (0, 1)])) + struct.pack("<i", 0)
    ofs_glcmds = ofs_frames + framesize * num_frames
    ofs_end = ofs_glcmds + len(glcmds)
    hdr = struct.pack("<17i", 0x32504449, 8, 16, 16, framesize, 1, num_xyz, num_st, num_tris, len(glcmds) // 4, num_frames,
                      ofs_skins, ofs_st, ofs_tris, ofs_frames, ofs_glcmds, ofs_end)
    skin = b"models/t/skin.tga".ljust(64, b"\0")
    st = b"".join(struct.pack("<hh", s, t) for s, t in [(0, 0), (16, 0), (16, 16), (0, 16)])
    tris = struct.pack("<6h", 0, 1, 2, 0, 1, 2) + struct.pack("<6h", 0, 2, 3, 0, 2, 3)
    frames = b""
    for f in range(num_frames):
        frames += struct.pack("<3f3f", 1, 1, 1, 0, 0, 0) + ("frame%d" % f).encode().ljust(16, b"\0")
        frames += bytes([0, 0, 0, 0, 255, 0, 0, 0, 255, 255, 0, 0, 0, 255, 0, 0])
    return hdr + skin + st + tris + frames + glcmds


def mdx(num_frames=1, num_objects=2, emitters=None):
    """a 4-vertex, 2-triangle MDX; triangle 0 belongs to sub-object 0, triangle 1 to sub-object 1 (num_objects >= 2); no emitters, or
    `emitters`: a list of (vertex, sfx type, frames), each one sfx entry (kind 0) with its own define (design 24.3)"""
    num_xyz, num_tris = 4, 2
    framesize = 40 + 4 * num_xyz
    ofs_skins = 92
    ofs_tris = ofs_skins + 64
    ofs_frames = ofs_tris + num_tris * 12
    ofs_glcmds = ofs_frames + framesize * num_frames
    g = b""
    for obj, idx in ((0, (0, 1, 2)), (1 if num_objects > 1 else 0, (0, 2, 3))):
        g += struct.pack("<ii", 3, obj) + b"".join(struct.pack("<ffi", s, t, i) for i, (s, t) in zip(idx, [(0, 0), (1, 0), (1, 1)]))
    g += struct.pack("<i", 0)
    ofs_vi = ofs_glcmds + len(g)
    ofs_bbox = ofs_vi + 4 * num_xyz
    ofs_end = ofs_bbox + num_objects * num_frames * 0x18
    nsfx = len(emitters) if emitters else 0
    ofs_defs = ofs_end if nsfx else ofs_vi
    ofs_ents = ofs_end + 0x44 * nsfx if nsfx else ofs_vi
    sfx = b""
    if nsfx:
        for (vertex, typ, frames) in emitters:      # the defines: type, flags, mode, speed, offset, timing, then 11 floats (chance .. size_var)
            sfx += struct.pack("<4i", typ, 0, 0, 0) + struct.pack("<f", 0) + struct.pack("<i", 0) + struct.pack("<11f", 1, 1, 1, 0.1, 0.1, 0, 4, 4, 4, 4, 0)
        for k, (vertex, typ, frames) in enumerate(emitters):
            mask = bytearray(128)
            for f in frames:
                mask[f >> 3] |= 0x80 >> (f & 7)
            sfx += struct.pack("<3i", vertex, k, 0) + bytes(mask)
        ofs_end += len(sfx)
    hdr = struct.pack("<23i", 0x58504449, 4, 16, 16, framesize, 1, num_xyz, num_tris, len(g) // 4, num_frames, nsfx, nsfx, num_objects,
                      ofs_skins, ofs_tris, ofs_frames, ofs_glcmds, ofs_vi, ofs_defs, ofs_ents, ofs_bbox, 0, ofs_end)
    skin = b"models/t/skin.tga".ljust(64, b"\0")
    tris = struct.pack("<6h", 0, 1, 2, 0, 1, 2) + struct.pack("<6h", 0, 2, 3, 0, 2, 3)
    frames = b""
    for f in range(num_frames):
        frames += struct.pack("<3f3f", 1, 1, 1, 0, 0, 0) + ("frame%d" % f).encode().ljust(16, b"\0")
        frames += bytes([0, 0, 0, 0, 255, 0, 0, 0, 255, 255, 0, 0, 0, 255, 0, 0])
    bbox = struct.pack("<6f", 0, 0, 0, 255, 255, 0) * (num_objects * num_frames)
    return hdr + skin + tris + frames + g + b"\0" * (4 * num_xyz) + bbox + sfx


# ---------------------------------------------------------------------------------------------------------------- images
def png_px(w, h, px):
    """an RGBA PNG of the given texels: px is a list of w * h (r, g, b, a) tuples, row by row (design 22: normal and data maps)"""
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    raw = b"".join(b"\0" + b"".join(bytes(px[y * w + x]) for x in range(w)) for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def png(w=4, h=4, alpha=False, rgb=(200, 100, 50)):
    """a flat-colour PNG (RGB or RGBA)"""
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    ch = 4 if alpha else 3
    px = bytes(rgb) + (b"\x80" if alpha else b"")
    raw = b"".join(b"\0" + px * w for _ in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6 if alpha else 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def tga(w=4, h=4, alpha=False):
    """an uncompressed 32-bit TGA (alpha=False: all 255, True: half)"""
    hdr = bytearray(18)
    hdr[2] = 2
    hdr[12], hdr[13], hdr[14], hdr[15] = w & 255, w >> 8, h & 255, h >> 8
    hdr[16] = 32
    hdr[17] = 8
    return bytes(hdr) + bytes([50, 100, 200, 128 if alpha else 255]) * (w * h)


# ---------------------------------------------------------------------------------------------------------------- glTF
class Glb:
    """a minimal glTF builder. One quad of two triangles per primitive; everything the loader's checks look at can be set per case."""

    def __init__(self):
        self.j = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": []}], "nodes": [], "meshes": [], "buffers": [], "bufferViews": [], "accessors": []}
        self.bin = bytearray()

    def view(self, data, target=None):
        while len(self.bin) % 4:
            self.bin.append(0)
        v = {"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)}
        if target:
            v["target"] = target
        self.bin += data
        self.j["bufferViews"].append(v)
        return len(self.j["bufferViews"]) - 1

    def accessor(self, data, comp, count, typ, mn=None, mx=None):
        a = {"bufferView": self.view(data), "componentType": comp, "count": count, "type": typ}
        if mn is not None:
            a["min"], a["max"] = mn, mx
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def prim(self, material=None, extras=None, skinned=False, shift=0.0):
        pos = [(0 + shift, 0, 0), (1 + shift, 0, 0), (1 + shift, 1, 0), (0 + shift, 1, 0)]
        p = {"attributes": {
            "POSITION": self.accessor(b"".join(struct.pack("<3f", *v) for v in pos), 5126, 4, "VEC3", [min(v[i] for v in pos) for i in range(3)], [max(v[i] for v in pos) for i in range(3)]),
            "NORMAL": self.accessor(struct.pack("<3f", 0, 0, 1) * 4, 5126, 4, "VEC3"),
            "TEXCOORD_0": self.accessor(b"".join(struct.pack("<2f", s, t) for s, t in [(0, 0), (1, 0), (1, 1), (0, 1)]), 5126, 4, "VEC2")},
            "indices": self.accessor(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 5123, 6, "SCALAR")}
        if skinned:
            p["attributes"]["JOINTS_0"] = self.accessor(bytes([0, 0, 0, 0]) * 4, 5121, 4, "VEC4")
            p["attributes"]["WEIGHTS_0"] = self.accessor(struct.pack("<4f", 1, 0, 0, 0) * 4, 5126, 4, "VEC4")
        if material is not None:
            p["material"] = material
        if extras is not None:
            p["extras"] = extras
        return p

    def image(self, data, mime="image/png", name="img"):
        self.j.setdefault("images", []).append({"bufferView": self.view(data), "mimeType": mime, "name": name})
        return len(self.j["images"]) - 1

    def texture(self, image=None, sampler=None, extra=None):
        t = {}
        if image is not None:
            t["source"] = image
        if sampler is not None:
            t["sampler"] = sampler
        if extra:
            t.update(extra)
        self.j.setdefault("textures", []).append(t)
        return len(self.j["textures"]) - 1

    def material(self, name, **kw):
        m = {"name": name}
        m.update(kw)
        self.j.setdefault("materials", []).append(m)
        return len(self.j["materials"]) - 1

    def mesh_node(self, prims, name="m", extras=None, skin=None, mesh_extras=None):
        mesh = {"primitives": prims}
        if mesh_extras:
            mesh["extras"] = mesh_extras
        self.j["meshes"].append(mesh)
        n = {"name": name, "mesh": len(self.j["meshes"]) - 1}
        if extras is not None:
            n["extras"] = extras
        if skin is not None:
            n["skin"] = skin
        self.j["nodes"].append(n)
        self.j["scenes"][0]["nodes"].append(len(self.j["nodes"]) - 1)
        return len(self.j["nodes"]) - 1

    def skeleton(self, nclips=1):
        """a one-joint skin (joint node 'bone') and `nclips` clips that each move it"""
        self.j["nodes"].append({"name": "bone"})
        jn = len(self.j["nodes"]) - 1
        self.j["scenes"][0]["nodes"].append(jn)
        ibm = self.accessor(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1), 5126, 1, "MAT4")
        self.j["skins"] = [{"joints": [jn], "inverseBindMatrices": ibm}]
        t = self.accessor(struct.pack("<2f", 0, 0.1), 5126, 2, "SCALAR", [0], [0.1])
        o = self.accessor(struct.pack("<6f", 0, 0, 0, 0, 0.1, 0), 5126, 2, "VEC3")
        self.j["animations"] = [{"name": "clip%d" % i, "samplers": [{"input": t, "output": o}],
                                 "channels": [{"sampler": 0, "target": {"node": jn, "path": "translation"}}]} for i in range(nclips)]
        return 0

    def bytes(self):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        return struct.pack("<III", 0x46546C67, 2, total) + struct.pack("<II", len(js), 0x4E4F534A) + js + struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin)
