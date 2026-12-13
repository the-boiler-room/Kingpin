"""Synthetic map and map-overlay test files for the validator corpus (design 25; moddocs/docs/environment.md): a tiny IBSP 38 map written from
scratch (four quad faces: a floor, a wall, a sky face, a water surface) and builders for `maps/NAME.overlay.glb` files and Radiance `.hdr` lightmaps. Nothing here
comes from game data. Standard library only. Imported by corpus.py.

Game coordinates (x forward, y left, z up, Kingpin units). The glTF file holds (x, z, -y); `Ovl.quad` takes game coordinates and converts."""
import hashlib
import struct

import synth

SURF_SKY = 4
SURF_WARP, SURF_TRANS33 = 8, 0x10

# the map: face 0 the floor (plane z = 0, normal up), face 1 the wall (plane x = 64, normal -x: the room is at x < 64), face 2 the sky (plane z = 128),
# face 3 a water surface (plane z = 16, normal up; warp + trans33, as the 1999 maps' water)
PLANES = [((0, 0, 1), 0.0, 2), ((-1, 0, 0), -64.0, 0), ((0, 0, -1), -128.0, 2), ((0, 0, 1), 16.0, 2)]
QUADS = [[(0, 0, 0), (64, 0, 0), (64, 64, 0), (0, 64, 0)],
         [(64, 0, 0), (64, 0, 64), (64, 64, 64), (64, 64, 0)],
         [(0, 0, 128), (64, 0, 128), (64, 64, 128), (0, 64, 128)],
         [(0, 0, 16), (64, 0, 16), (64, 64, 16), (0, 64, 16)]]
FLAGS = [0, 0, SURF_SKY, SURF_WARP | SURF_TRANS33]
NUM_FACES = 4


def bsp():
    """IBSP 38 with 19 lumps, one model, four faces; the planes, vertexes, texinfo, faces, edges, surfedges and models lumps are real, the rest empty"""
    verts, edges, surfedges, faces = [], [(0, 0)], [], []
    for i, q in enumerate(QUADS):
        base = len(verts)
        verts += q
        first = len(surfedges)
        for k in range(4):
            edges.append((base + k, base + (k + 1) % 4))
            surfedges.append(len(edges) - 1)
        faces.append(struct.pack("<HhiHh4Bi", i, 0, first, 4, i, 0, 255, 255, 255, -1))
    lumps = [b""] * 19
    lumps[0] = b"{\n\"classname\" \"worldspawn\"\n}\n\0"
    lumps[1] = b"".join(struct.pack("<3ffi", *n, d, t) for n, d, t in PLANES)
    lumps[2] = b"".join(struct.pack("<3f", *v) for v in verts)
    lumps[5] = b"".join(struct.pack("<8fii32si", 1, 0, 0, 0, 0, 1, 0, 0, FLAGS[i], 0, b"t/a", -1) for i in range(NUM_FACES))
    lumps[6] = b"".join(faces)
    lumps[11] = b"".join(struct.pack("<HH", *e) for e in edges)
    lumps[12] = b"".join(struct.pack("<i", s) for s in surfedges)
    lumps[13] = struct.pack("<9fiii", 0, 0, 0, 64, 64, 128, 0, 0, 0, 0, 0, NUM_FACES)
    ofs = 8 + 19 * 8
    head = b"IBSP" + struct.pack("<i", 38)
    body = b""
    for l in lumps:
        head += struct.pack("<ii", ofs + len(body), len(l))
        body += l + b"\0" * (-len(l) % 4)
    return head + body


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def hdr(w=2, h=2):
    """a flat Radiance RGBE lightmap (uncompressed scanlines)"""
    return b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n" % (h, w) + bytes([128, 128, 128, 129]) * (w * h)


class Ovl(synth.Glb):
    """an overlay builder: asset extras with the map hash, quads in game coordinates, one mesh node per piece"""

    def __init__(self, map_bytes, map_hash="auto", units=None, fog=None, bloom=None):
        synth.Glb.__init__(self)
        k = {}
        if fog is not None:
            k["fog"] = fog
        if bloom is not None:
            k["bloom"] = bloom
        if map_hash == "auto":
            k["map_sha256"] = sha256(map_bytes)
        elif map_hash is not None:
            k["map_sha256"] = map_hash
        if units is not None:
            k["units"] = units
        self.j["asset"]["extras"] = {"kingpin": k}
        self.png = self.image(synth.png(), name="base")

    def material(self, name="wall", blend=False, water=None, opacity=None, **kw):
        """water: the value of extras.kingpin.water (True or {flow, warp}); opacity: the baseColorFactor alpha"""
        pm = {"baseColorTexture": {"index": self.texture(self.png)}}
        if opacity is not None:
            pm["baseColorFactor"] = [1, 1, 1, opacity]
        kw["pbrMetallicRoughness"] = pm
        if blend:
            kw["alphaMode"] = "BLEND"
        if water is not None:
            kw["extras"] = {"kingpin": {"water": water}}
        return synth.Glb.material(self, name, **kw)

    def quad(self, game_quad, name, hide=None, lightmap=None, uv1=False, mat=None, free=False, extras=None):
        """one piece: a quad (four game-space points) as one mesh node; hide = face ids it replaces; uv1 = it has a lightmap UV set;
        lightmap = the .hdr name written in extras.kingpin.lightmap"""
        return self.quads([game_quad], name, hide, lightmap, uv1, mat, free, extras)

    def _quad_prim(self, game_quad, uv1, mat):
        pos = [(x, z, -y) for x, y, z in game_quad]
        mn = [min(p[i] for p in pos) for i in range(3)]
        mx = [max(p[i] for p in pos) for i in range(3)]
        uv = [(0, 0), (1, 0), (1, 1), (0, 1)]
        a = {"POSITION": self.accessor(b"".join(struct.pack("<3f", *p) for p in pos), 5126, 4, "VEC3", mn, mx),
             "NORMAL": self.accessor(struct.pack("<3f", 0, 1, 0) * 4, 5126, 4, "VEC3"),
             "TEXCOORD_0": self.accessor(b"".join(struct.pack("<2f", *t) for t in uv), 5126, 4, "VEC2")}
        if uv1:
            a["TEXCOORD_1"] = self.accessor(b"".join(struct.pack("<2f", *t) for t in uv), 5126, 4, "VEC2")
        return {"attributes": a, "indices": self.accessor(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 5123, 6, "SCALAR"), "material": mat}

    def quads(self, game_quads, name, hide=None, lightmap=None, uv1=False, mat=None, free=False, extras=None):
        """one piece of several quads (one primitive each, one mesh node); arguments as quad()"""
        mat = mat if mat is not None else self.material(name)
        prims = [self._quad_prim(q, uv1, mat) for q in game_quads]
        k = {}
        if hide is not None:
            k["hide_faces"] = hide
        if lightmap is not None:
            k["lightmap"] = lightmap
        if free:
            k["free"] = True
        e = {"kingpin": k} if k else None
        if extras:
            e = dict(e or {}, **extras)
        return self.mesh_node(prims, name=name, extras=e)
