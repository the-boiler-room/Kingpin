"""Convert Kingpin .mdx / .md2 models to one glTF 2.0 binary (.glb) with every animation frame as a morph target.

Usage: python tools/models/mdx2gltf.py GAMEDIR OUT.glb MODEL [MODEL ...] [--game main] [--fps 10]
  e.g. python tools/models/mdx2gltf.py "D:/Games/Kingpin-recon" tomgun.glb \
           models/weapons/v_tomgun/tomgun.mdx models/weapons/v_tomgun/lhand.mdx models/weapons/v_tomgun/rhand.mdx

Standard library only (image decoding / PNG writing from tools/textures/mkreplace.py). The output is derived from game
data: keep it out of the repository.

What it writes, per model (one node + mesh each):
- vertices: one per distinct (xyz index, s, t) of the GL command list, as the renderer draws them; triangles from the
  strips / fans (MDX: one primitive per sub-object); winding chosen so face normals agree with the model's normals;
- base shape = frame 0; morph target k = frame k (POSITION and NORMAL deltas), positions = byte * scale + translate;
- one animation "frames" stepping through the frames at --fps (linear blend between neighbours, like the game's lerp);
- the first skin as an embedded PNG texture (material per skin file);
- MDX sfx emitters in node extras (vertex number, render-vertex indices, define fields) and an empty child node per
  emitter at its frame-0 position (named after the sfx define, e.g. "emitter_0_type_103").
Axes: Quake (x forward, y left, z up) -> glTF (x, z, -y), units unchanged; Blender's importer turns it back to Z-up.
"""
import argparse
import json
import math
import os
import re
import struct
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "textures"))
import mkreplace  # noqa: E402  (Install, load_image, write_png)

ANORMS_H = os.path.join(HERE, "..", "..", "src", "ref_gl", "anorms.h")


def load_normals():
    txt = open(ANORMS_H).read()
    vals = [tuple(float(x) for x in m) for m in re.findall(r"\{\s*([-\d.]+),\s*([-\d.]+),\s*([-\d.]+)\s*\}", txt)]
    assert len(vals) == 162, len(vals)
    return vals


def q2gl(v):
    return (v[0], v[2], -v[1])


class Model:
    """Frames, render vertices and triangles of one .md2 / .mdx file."""

    def __init__(self, name, data, normals):
        self.name = name
        ident = data[:4]
        if ident == b"IDPX":
            h = struct.unpack_from("<23i", data, 0)
            (_, ver, sw, sh, framesize, nskins, nxyz, ntris, nglcmds, nframes, nsfxdef, nsfxent, nobj,
             oskins, otris, oframes, oglcmds, ovinfo, osfxdef, osfxent, obbox, odist, oend) = h
            self.mdx = True
        elif ident == b"IDP2":
            h = struct.unpack_from("<17i", data, 0)
            (_, ver, sw, sh, framesize, nskins, nxyz, nst, ntris, nglcmds, nframes,
             oskins, ost, otris, oframes, oglcmds, oend) = h
            nsfxdef = nsfxent = 0
            nobj = 1
            self.mdx = False
        else:
            raise ValueError(f"{name}: not an md2/mdx file")
        self.skins = [data[oskins + 64 * k:oskins + 64 * (k + 1)].split(b"\0", 1)[0].decode("latin-1")
                      for k in range(nskins)]
        # frames: positions and normal indices per xyz vertex
        self.frames = []
        for f in range(nframes):
            base = oframes + f * framesize
            scale = struct.unpack_from("<3f", data, base)
            trans = struct.unpack_from("<3f", data, base + 12)
            fname = data[base + 24:base + 40].split(b"\0", 1)[0].decode("latin-1")
            pos, nrm = [], []
            for i in range(nxyz):
                x, y, z, ni = data[base + 40 + 4 * i:base + 44 + 4 * i]
                pos.append((x * scale[0] + trans[0], y * scale[1] + trans[1], z * scale[2] + trans[2]))
                nrm.append(normals[ni] if ni < len(normals) else (0.0, 0.0, 1.0))
            self.frames.append((fname, pos, nrm))
        # command list -> render vertices and triangles per sub-object
        words = struct.unpack_from("<%di" % nglcmds, data, oglcmds) if nglcmds else ()
        self.verts = []                 # (xyz index, s, t)
        vindex = {}
        self.tris = {}                  # object -> [(a, b, c)]
        i = 0
        while i < nglcmds:
            count = words[i]
            i += 1
            if count == 0:
                break
            obj = 0
            if self.mdx:
                obj = words[i]
                i += 1
            fan = count < 0
            count = abs(count)
            if i + 3 * count > nglcmds:
                break
            run = []
            for k in range(count):
                s, t = struct.unpack_from("<ff", data, oglcmds + 4 * (i + 3 * k))
                xyz = words[i + 3 * k + 2]
                key = (xyz, s, t)
                if key not in vindex:
                    vindex[key] = len(self.verts)
                    self.verts.append(key)
                run.append(vindex[key])
            i += 3 * count
            out = self.tris.setdefault(obj, [])
            for k in range(count - 2):
                if fan:
                    out.append((run[0], run[k + 1], run[k + 2]))
                elif k % 2 == 0:
                    out.append((run[k], run[k + 1], run[k + 2]))
                else:
                    out.append((run[k + 1], run[k], run[k + 2]))
        self._fix_winding()
        # sfx emitters
        self.emitters = []
        for k in range(nsfxent):
            vtx, dfn, kind = struct.unpack_from("<3i", data, osfxent + 0x8c * k)
            d = struct.unpack_from("<4if7f", data, osfxdef + 0x44 * dfn) if 0 <= dfn < nsfxdef else None
            entry = {"vertex": vtx, "define": dfn, "kind": kind,
                     "framemask_hex": data[osfxent + 0x8c * k + 12:osfxent + 0x8c * (k + 1)].hex()}
            if d:
                entry["define_fields"] = {"type": d[0], "flags": d[1], "mode": d[2], "speed": d[3], "offset": d[4]}
                entry["define_raw_hex"] = data[osfxdef + 0x44 * dfn:osfxdef + 0x44 * (dfn + 1)].hex()     # all 0x44 bytes (gltf2mdx round trip)
            if kind == 0:
                entry["render_vertices"] = [n for n, v in enumerate(self.verts) if v[0] == vtx]
            self.emitters.append(entry)

    def _fix_winding(self):
        """Keep or reverse every triangle so its geometric normal agrees with the model normals on frame 0."""
        _, pos, nrm = self.frames[0]
        agree = disagree = 0
        for tris in self.tris.values():
            for a, b, c in tris:
                pa, pb, pc = (pos[self.verts[x][0]] for x in (a, b, c))
                u = [pb[j] - pa[j] for j in range(3)]
                v = [pc[j] - pa[j] for j in range(3)]
                fn = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                vn = [sum(nrm[self.verts[x][0]][j] for x in (a, b, c)) for j in range(3)]
                if sum(fn[j] * vn[j] for j in range(3)) >= 0:
                    agree += 1
                else:
                    disagree += 1
        self.reversed = disagree > agree
        if self.reversed:
            for obj in self.tris:
                self.tris[obj] = [(a, c, b) for a, b, c in self.tris[obj]]
        self.winding_stats = (agree, disagree)


class Glb:
    def __init__(self):
        self.j = {"asset": {"version": "2.0", "generator": "kingpin-source tools/models/mdx2gltf.py"},
                  "scene": 0, "scenes": [{"nodes": []}], "nodes": [], "meshes": [], "materials": [],
                  "textures": [], "images": [], "samplers": [{"magFilter": 9729, "minFilter": 9987}],
                  "buffers": [{"byteLength": 0}], "bufferViews": [], "accessors": [], "animations": []}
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
        data = b"".join(struct.pack("<3f", *v) for v in vals)
        return self.accessor(data, 5126, len(vals), "VEC3", 34962, (mn, mx))

    def write(self, path):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"][0]["byteLength"] = len(self.bin)
        js = json.dumps(self.j, separators=(",", ":")).encode()
        while len(js) % 4:
            js += b" "
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        with open(path, "wb") as f:
            f.write(struct.pack("<4sII", b"glTF", 2, total))
            f.write(struct.pack("<I4s", len(js), b"JSON") + js)
            f.write(struct.pack("<I4s", len(self.bin), b"BIN\0") + bytes(self.bin))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gamedir")
    ap.add_argument("out")
    ap.add_argument("models", nargs="+")
    ap.add_argument("--game", default="main")
    ap.add_argument("--fps", type=float, default=10.0)
    a = ap.parse_args()

    inst = mkreplace.Install(a.gamedir, a.game)
    normals = load_normals()
    g = Glb()
    material_of = {}
    anim = {"name": "frames", "samplers": [], "channels": []}

    for mname in a.models:
        m = Model(mname, inst.read(mname), normals)
        nframes = len(m.frames)
        # material from the first skin
        mat = None
        if m.skins:
            skin = m.skins[0]
            if skin not in material_of:
                w, h, px = mkreplace.load_image(inst, skin.lower())
                tmp = os.path.join(tempfile.gettempdir(), "mdx2gltf_skin.png")
                mkreplace.write_png(tmp, w, h, px)
                png = open(tmp, "rb").read()
                os.remove(tmp)
                g.j["images"].append({"name": os.path.basename(skin), "mimeType": "image/png",
                                      "bufferView": g.view(png)})
                g.j["textures"].append({"sampler": 0, "source": len(g.j["images"]) - 1})
                g.j["materials"].append({"name": skin, "pbrMetallicRoughness": {
                    "baseColorTexture": {"index": len(g.j["textures"]) - 1}, "metallicFactor": 0.0,
                    "roughnessFactor": 1.0}})
                material_of[skin] = len(g.j["materials"]) - 1
            mat = material_of[skin]

        # attributes shared by every primitive of this mesh
        def frame_attr(f):
            _, pos, nrm = m.frames[f]
            return ([q2gl(pos[v[0]]) for v in m.verts], [q2gl(nrm[v[0]]) for v in m.verts])

        base_p, base_n = frame_attr(0)
        a_pos = g.vec3(base_p)
        a_nrm = g.vec3(base_n)
        a_uv = g.accessor(b"".join(struct.pack("<2f", v[1], v[2]) for v in m.verts), 5126, len(m.verts), "VEC2", 34962)
        targets = []
        for f in range(nframes):
            p, n = frame_attr(f)
            dp = [tuple(p[i][k] - base_p[i][k] for k in range(3)) for i in range(len(p))]
            dn = [tuple(n[i][k] - base_n[i][k] for k in range(3)) for i in range(len(n))]
            targets.append({"POSITION": g.vec3(dp), "NORMAL": g.vec3(dn)})
        prims = []
        for obj in sorted(m.tris):
            idx = b"".join(struct.pack("<3H", *t) for t in m.tris[obj])
            prim = {"attributes": {"POSITION": a_pos, "NORMAL": a_nrm, "TEXCOORD_0": a_uv},
                    "indices": g.accessor(idx, 5123, 3 * len(m.tris[obj]), "SCALAR", 34963),
                    "targets": targets, "extras": {"kingpin": {"subobject": obj}}}
            if mat is not None:
                prim["material"] = mat
            prims.append(prim)
        g.j["meshes"].append({"name": os.path.basename(mname), "primitives": prims,
                              "weights": [1.0] + [0.0] * (nframes - 1),
                              "extras": {"targetNames": [fr[0] or f"frame{k}" for k, fr in enumerate(m.frames)]}})
        node = {"name": os.path.splitext(os.path.basename(mname))[0], "mesh": len(g.j["meshes"]) - 1,
                "extras": {"kingpin": {"model": mname, "winding_reversed": m.reversed}, "frames": nframes, "sfx_emitters": m.emitters,
                           "winding_agree_disagree": list(m.winding_stats)}}
        children = []
        for k, e in enumerate(m.emitters):
            if e.get("kind") == 0 and 0 <= e["vertex"] < len(m.frames[0][1]):
                t = e.get("define_fields", {}).get("type", "x")
                g.j["nodes"].append({"name": f"emitter_{k}_type_{t}", "translation": list(q2gl(m.frames[0][1][e["vertex"]]))})
                children.append(len(g.j["nodes"]) - 1)
        if children:
            node["children"] = children
        g.j["nodes"].append(node)
        nidx = len(g.j["nodes"]) - 1
        g.j["scenes"][0]["nodes"].append(nidx)

        # animation: one-hot weights stepping through the frames
        times = [f / a.fps for f in range(nframes)]
        w = []
        for f in range(nframes):
            w += [1.0 if k == f else 0.0 for k in range(nframes)]
        t_acc = g.accessor(struct.pack("<%df" % nframes, *times), 5126, nframes, "SCALAR",
                           minmax=([times[0]], [times[-1]]))
        w_acc = g.accessor(struct.pack("<%df" % len(w), *w), 5126, len(w), "SCALAR")
        anim["samplers"].append({"input": t_acc, "output": w_acc, "interpolation": "LINEAR"})
        anim["channels"].append({"sampler": len(anim["samplers"]) - 1, "target": {"node": nidx, "path": "weights"}})
        print(f"{mname}: {len(m.verts)} render vertices, {sum(len(t) for t in m.tris.values())} triangles, "
              f"{nframes} frames, objects {sorted(m.tris)}, emitters {len(m.emitters)}, "
              f"winding {'reversed' if m.reversed else 'kept'} {m.winding_stats}")

    g.j["animations"].append(anim)
    for k in ("textures", "images", "materials"):
        if not g.j[k]:
            del g.j[k]
    if "textures" not in g.j:
        del g.j["samplers"]
    g.write(a.out)
    print("wrote", a.out, os.path.getsize(a.out), "bytes")


if __name__ == "__main__":
    main()
