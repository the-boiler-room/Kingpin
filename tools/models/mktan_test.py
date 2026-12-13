"""mktan_test.py: generated tangent test models (design doc section 22.3). Nothing here comes from game data. Standard library only.

    python tools/models/mktan_test.py OUTDIR

Writes OUTDIR/models/tan/*.glb and OUTDIR/tan.txt, read by `rmgltf_test tan OUTDIR`: for every model the frame count and, per triangle
(found by its centroid in a frame, Quake axes), the tangent every corner of it must have in that frame (unit xyz, Quake axes, and w), as
the engine's vertex shader would use it: skeletal models skinned with the pose of the frame, morph models without tangent deltas with
the base tangent re-orthogonalised against the frame's normal. The expected values are worked out here from the construction (the
direction of +u on the surface, and +Y of the normal map = up the image = decreasing glTF v, glTF 2.0 3.9.3), not from the engine.

Cases: a plane with generated and with the file's TANGENT (they must agree); two quads with the u direction mirrored on the second
(w = -1 there, the shared vertices split); a UV island turned by 90 degrees; a mirrored node (scale x -1: w flips); a skinned strip
whose second joint is turned by 90 degrees in the rest pose; a morphed strip whose second half turns about the hinge with TANGENT
deltas and twists in its plane without them (base tangent kept, as documented); determinism (one file loaded twice).
"""
import json, math, os, struct, sys


def q(v):
    """glTF (x, y, z) -> Quake (x, -z, y)"""
    return (v[0], -v[2], v[1])


def norm(v):
    l = math.sqrt(sum(c * c for c in v))
    return tuple(c / l for c in v)


class Glb:
    def __init__(self):
        self.j = {"asset": {"version": "2.0", "generator": "kingpin-source tools/models/mktan_test.py"}, "scene": 0, "scenes": [{"nodes": []}],
                  "nodes": [], "meshes": [], "buffers": [], "bufferViews": [], "accessors": []}
        self.bin = bytearray()

    def acc(self, vals, typ, comp=5126, minmax=False):
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[typ]
        flat = [x for v in vals for x in (v if n > 1 else (v,))]
        while len(self.bin) % 4:
            self.bin.append(0)
        data = struct.pack("<%d%s" % (len(flat), {5126: "f", 5123: "H", 5121: "B"}[comp]), *flat)
        self.j["bufferViews"].append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)})
        self.bin += data
        a = {"bufferView": len(self.j["bufferViews"]) - 1, "componentType": comp, "count": len(vals), "type": typ}
        if minmax:
            a["min"] = [min(v[i] for v in vals) for i in range(n)]
            a["max"] = [max(v[i] for v in vals) for i in range(n)]
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def material(self):
        # a pbr material with a normal map (a flat one: the test is about the tangent frame, not the map)
        flat = png_flat()
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["bufferViews"].append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(flat)})
        self.bin += flat
        self.j["images"] = [{"bufferView": len(self.j["bufferViews"]) - 1, "mimeType": "image/png"}]
        self.j["textures"] = [{"source": 0}]
        self.j["materials"] = [{"name": "m", "normalTexture": {"index": 0}, "extras": {"kingpin": {"shading": "pbr"}}}]
        return 0

    def bytes(self):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        return (struct.pack("<III", 0x46546C67, 2, total) + struct.pack("<II", len(js), 0x4E4F534A) + js
                + struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin))


def png_flat():
    import zlib

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + bytes([128, 128, 255]) * 2 for _ in range(2))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def prim(g, pos, nrm, uv, idx, tangents=None, targets=None, joints=None):
    p = {"attributes": {"POSITION": g.acc(pos, "VEC3", minmax=True), "NORMAL": g.acc(nrm, "VEC3"), "TEXCOORD_0": g.acc(uv, "VEC2")},
         "indices": g.acc(idx, "SCALAR", 5123), "material": g.material()}
    if tangents:
        p["attributes"]["TANGENT"] = g.acc(tangents, "VEC4")
    if joints:
        p["attributes"]["JOINTS_0"] = g.acc([j for j, w in joints], "VEC4", 5121)
        p["attributes"]["WEIGHTS_0"] = g.acc([w for j, w in joints], "VEC4")
    if targets:
        p["targets"] = targets
    return p


def node(g, p, **kw):
    g.j["meshes"].append({"primitives": [p]})
    n = {"name": "m", "mesh": len(g.j["meshes"]) - 1}
    n.update(kw)
    g.j["nodes"].append(n)
    g.j["scenes"][0]["nodes"].append(len(g.j["nodes"]) - 1)


def centroid(pos, tri):
    return tuple(sum(pos[i][k] for i in tri) / 3 for k in range(3))


OUT = []          # lines of tan.txt
FILES = {}


def emit(name, glb, nframes, tris, kind="morph", extra=None):
    FILES[name] = glb
    OUT.append("model %s %d %s" % (name, nframes, kind))
    for f, c, t, w in tris:
        cq, tq = q(c), q(norm(t))
        OUT.append("tri %d %.6f %.6f %.6f %.6f %.6f %.6f %d" % (f, cq[0], cq[1], cq[2], tq[0], tq[1], tq[2], w))
    for x in extra or []:
        OUT.append(x)
    OUT.append("end")


# a unit quad in the glTF XY plane, normal +Z; uv: image up (decreasing v) along +Y, u along +X
QUAD = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
QUV = [(0, 1), (1, 1), (1, 0), (0, 0)]
QIDX = [0, 1, 2, 0, 2, 3]
NZ = [(0, 0, 1)] * 4


def plane(supplied):
    g = Glb()
    node(g, prim(g, QUAD, NZ, QUV, QIDX, tangents=[(1, 0, 0, 1)] * 4 if supplied else None))
    tris = [(0, centroid(QUAD, QIDX[i:i + 3]), (1, 0, 0), 1) for i in (0, 3)]
    return g.bytes(), tris


def mirror_u():
    # two quads sharing x = 1; the second runs u back from 1 to 0: tangent -X there, w = -1 (B = up the image = +Y = w * cross (N, T))
    pos = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0), (2, 1, 0)]
    uv = [(0, 1), (1, 1), (1, 0), (0, 0), (0, 1), (0, 0)]
    idx = [0, 1, 2, 0, 2, 3, 1, 4, 5, 1, 5, 2]
    g = Glb()
    node(g, prim(g, pos, [(0, 0, 1)] * 6, uv, idx))
    tris = [(0, centroid(pos, idx[0:3]), (1, 0, 0), 1), (0, centroid(pos, idx[3:6]), (1, 0, 0), 1),
            (0, centroid(pos, idx[6:9]), (-1, 0, 0), -1), (0, centroid(pos, idx[9:12]), (-1, 0, 0), -1)]
    return g.bytes(), tris


def rot90():
    # u runs along +Y, v along +X (up the image = -X): T = +Y, cross (N, T) = -X = up: w = +1
    uv = [(0, 0), (0, 1), (1, 1), (1, 0)]
    g = Glb()
    node(g, prim(g, QUAD, NZ, uv, QIDX))
    return g.bytes(), [(0, centroid(QUAD, QIDX[i:i + 3]), (0, 1, 0), 1) for i in (0, 3)]


def mirror_node(supplied):
    # scale x -1: positions mirrored; T = dP/du = -X; B still up (+Y); cross (N, T) = -Y: w = -1
    g = Glb()
    node(g, prim(g, QUAD, NZ, QUV, QIDX, tangents=[(1, 0, 0, 1)] * 4 if supplied else None), scale=[-1, 1, 1])
    mp = [(-x, y, z) for x, y, z in QUAD]
    return g.bytes(), [(0, centroid(mp, QIDX[i:i + 3]), (-1, 0, 0), -1) for i in (0, 3)]


def skinned():
    # a strip along +X, joint 0 (root) holds x <= 1, joint 1 (at x = 1) holds the second quad and is turned 90 degrees about +Z in its rest pose
    # (inverse bind matrices: the unturned bind pose). The second quad then runs along +Y: its tangent (+u = +X in the bind pose) is +Y
    pos = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0), (2, 1, 0)]
    uv = [(0, 1), (0.5, 1), (0.5, 0), (0, 0), (1, 1), (1, 0)]
    idx = [0, 1, 2, 0, 2, 3, 1, 4, 5, 1, 5, 2]
    jw = [((0, 0, 0, 0), (1, 0, 0, 0))] * 4 + [((1, 0, 0, 0), (1, 0, 0, 0))] * 2
    # the shared vertices 1, 2 stay on joint 0: the second quad's triangles have two vertices on joint 0, one on joint 1; give the whole second
    # quad to joint 1 instead with its own copies of the shared edge
    pos = pos + [(1, 0, 0), (1, 1, 0)]
    uv = uv + [(0.5, 1), (0.5, 0)]
    jw = jw + [((1, 0, 0, 0), (1, 0, 0, 0))] * 2
    idx = [0, 1, 2, 0, 2, 3, 6, 4, 5, 6, 5, 7]
    g = Glb()
    c, s = math.cos(math.pi / 4), math.sin(math.pi / 4)        # quaternion of 90 degrees about +Z: (0, 0, sin 45, cos 45)
    g.j["nodes"].append({"name": "root"})                     # node 0
    g.j["nodes"].append({"name": "j1", "translation": [1, 0, 0], "rotation": [0, 0, s, c]})     # node 1
    g.j["nodes"][0]["children"] = [1]
    g.j["scenes"][0]["nodes"].append(0)
    ibm = g.acc([(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1), (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1, 0, 0, 1)], "MAT4")
    g.j["skins"] = [{"joints": [0, 1], "inverseBindMatrices": ibm}]
    p = prim(g, pos, [(0, 0, 1)] * len(pos), uv, idx, joints=jw)
    node(g, p, skin=0)
    # joint 1's matrix: translate (1,0,0) * rot90z * translate (-1,0,0): (x, y) -> (1 - y, x - 1)
    turned = lambda v: (1 - v[1], v[0] - 1, v[2])
    p2 = [turned(pos[i]) for i in (6, 4, 5)]
    p3 = [turned(pos[i]) for i in (6, 5, 7)]
    tris = [(0, centroid(pos, idx[0:3]), (1, 0, 0), 1), (0, centroid(pos, idx[3:6]), (1, 0, 0), 1),
            (0, tuple(sum(v[k] for v in p2) / 3 for k in range(3)), (0, 1, 0), 1),
            (0, tuple(sum(v[k] for v in p3) / 3 for k in range(3)), (0, 1, 0), 1)]
    return g.bytes(), tris


def morphed(with_deltas):
    # two quads; frame 1 (target 1) turns the second about the hinge x = 1 (the glTF Y axis line) by 45 degrees (with deltas) or twists it by
    # 30 degrees in its plane about its own centre (without): one target per frame, frame 0 = target 0 (zero)
    pos = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (1, 0, 0), (2, 0, 0), (2, 1, 0), (1, 1, 0)]
    uv = [(0, 1), (0.5, 1), (0.5, 0), (0, 0), (0.5, 1), (1, 1), (1, 0), (0.5, 0)]
    idx = [0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7]
    nrm = [(0, 0, 1)] * 8
    g = Glb()
    zero = [(0, 0, 0)] * 8
    if with_deltas:
        a = math.radians(45)
        # rotate about the line x = 1, y any (glTF Y axis direction): x' = 1 + (x - 1) cos a, z' = -(x - 1) sin a
        moved = [(v if i < 4 else (1 + (v[0] - 1) * math.cos(a), v[1], -(v[0] - 1) * math.sin(a))) for i, v in enumerate(pos)]
        n1 = (math.sin(a), 0, math.cos(a))
        t1 = (math.cos(a), 0, -math.sin(a))
        dn = [(0, 0, 0)] * 4 + [tuple(n1[k] - nrm[i][k] for k in range(3)) for i in range(4, 8)]
        dt = [(0, 0, 0)] * 4 + [tuple(t1[k] - (1, 0, 0)[k] for k in range(3)) for _ in range(4)]
        exp_t = t1
    else:
        a = math.radians(30)
        cx, cy = 1.5, 0.5
        moved = [(v if i < 4 else (cx + (v[0] - cx) * math.cos(a) - (v[1] - cy) * math.sin(a), cy + (v[0] - cx) * math.sin(a) + (v[1] - cy) * math.cos(a), 0))
                 for i, v in enumerate(pos)]
        dn = [(0, 0, 0)] * 8
        dt = None
        exp_t = (1, 0, 0)          # the base tangent, kept (re-orthogonalised against an unchanged normal): documented as wrong for a twist
    dp = [tuple(moved[i][k] - pos[i][k] for k in range(3)) for i in range(8)]
    t0 = {"POSITION": g.acc(zero, "VEC3", minmax=True), "NORMAL": g.acc(zero, "VEC3")}
    t1d = {"POSITION": g.acc(dp, "VEC3", minmax=True), "NORMAL": g.acc(dn, "VEC3")}
    if dt:
        t0["TANGENT"] = g.acc(zero, "VEC3")
        t1d["TANGENT"] = g.acc(dt, "VEC3")
    # with deltas the primitive carries its own TANGENT (+X, w +1: a target attribute adds to the base one, design 22.8)
    node(g, prim(g, pos, nrm, uv, idx, tangents=[(1, 0, 0, 1)] * 8 if dt else None, targets=[t0, t1d]))
    tris = []
    for f, P in ((0, pos), (1, moved)):
        for i in range(0, 12, 3):
            t = (1, 0, 0) if (f == 0 or i < 6) else exp_t
            tris.append((f, centroid(P, idx[i:i + 3]), t, 1))
    return g.bytes(), tris


def main():
    out = sys.argv[1]
    d = os.path.join(out, "models", "tan")
    os.makedirs(d, exist_ok=True)
    b, t = plane(False)
    emit("plane_gen", b, 1, t, extra=["gen 1", "split 0", "same plane_gen"])
    b, t = plane(True)
    emit("plane_given", b, 1, t, extra=["gen 0", "split 0"])
    b, t = mirror_u()
    emit("mirror_u", b, 1, t, extra=["gen 1", "split 2"])
    b, t = rot90()
    emit("rot90", b, 1, t, extra=["gen 1"])
    b, t = mirror_node(False)
    emit("mirror_node_gen", b, 1, t, extra=["gen 1"])
    b, t = mirror_node(True)
    emit("mirror_node_given", b, 1, t, extra=["gen 0"])
    b, t = skinned()
    emit("skinned", b, 1, t, kind="skel", extra=["gen 1"])
    b, t = morphed(True)
    emit("morph_deltas", b, 2, t, extra=["frames 2"])
    b, t = morphed(False)
    emit("morph_nodeltas", b, 2, t, extra=["frames 1"])
    for name, data in FILES.items():
        open(os.path.join(d, name + ".glb"), "wb").write(data)
    open(os.path.join(out, "tan.txt"), "w").write("\n".join(OUT) + "\n")
    print("%d models -> %s" % (len(FILES), out))


if __name__ == "__main__":
    main()
