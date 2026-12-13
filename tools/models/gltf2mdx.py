"""gltf2mdx.py: bake the .mdx (or .md2) that servers and 1999 clients need from a glTF model (design doc section 20.5).

    python tools/models/gltf2mdx.py IN.glb|IN.gltf OUT.mdx|OUT.md2 [--name models/x/y.mdx] [--frames FILE] [--skin NAME ...]
                                   [--write-skin] [--emitters FILE.json] [--compare ORIG.mdx]

The modern client draws the glTF file itself (as a replacement when OUT is installed next to it, or stand-alone when it is not); servers
(hit boxes, gi.GetObjectBounds) and 1999 clients read the baked file. Both come from the same glTF, sampled by the engine's own rules:

- the mesh nodes the engine draws (extras.kingpin.model / extras.kingpin.draw, design 20.3), each with its node transform (a skinned node follows
  its skeleton, static nodes in a skeletal model follow the joint they hang under);
- the frames (design 20.2 / 11.10): a morph file one target per frame, or its `weights` animation sampled at the game frames; a skeletal file
  its clips; the frame mapping from FILE (default: X.frames next to IN), else extras.kingpin.frames, else the first clip at 10 frames a second;
- positions in the game's axes (glTF x, y, z = game x, -z, y), quantised to 8 bits per frame (scale = (max - min) / 255, translate = min),
  normals to the nearest of the engine's 162 table normals;
- triangles in the engine's order (the winding flip of design 11.4), one strip of three per triangle, sub-object numbers from the primitive's or
  material's extras.kingpin.subobject or a material name ending in .sub<N> (MDX; an .md2 must have one sub-object);
- per-frame bounding boxes of every sub-object (the MDX hit boxes) from the quantised positions;
- emitters: the `sfx_emitters` that tools/models/mdx2gltf.py writes into the mesh node's extras (round trip), or --emitters (a JSON list of
  {"node": NAME, "type": T, "flags": F, "mode": M, "speed": S, "offset": O, "frames": "all" | [n, ...]}), attached to the pose vertex nearest
  to the node in frame 0;
- skins: --skin NAME (repeatable), else OUT's name with .tga; --write-skin writes the first material's base colour (texture x factor, PNG only)
  as that TGA next to OUT.

--compare ORIG.mdx decodes both files and compares what the engine draws (triangles in draw order with texture coordinates, decoded positions
of every frame, normal indices, sub-objects, emitters, hit boxes): the round-trip test of mdx2gltf -> gltf2mdx.

Standard library only. Nothing here reads game data unless you give it game files.
"""
import argparse, base64, json, math, os, re, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ANORMS_H = os.path.join(HERE, "..", "..", "src", "ref_gl", "anorms.h")
MAX_POSEVERTS = 2048            # the 1999 loaders (MAX_VERTS)


class Fail(Exception):
    pass


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def load_normals():
    txt = open(ANORMS_H).read()
    vals = [tuple(float(x) for x in m) for m in re.findall(r"\{\s*([-\d.]+),\s*([-\d.]+),\s*([-\d.]+)\s*\}", txt)]
    assert len(vals) == 162
    return vals


# ---------------------------------------------------------------- glTF reading

COMP = {5120: ("b", 1, 127.0), 5121: ("B", 1, 255.0), 5122: ("h", 2, 32767.0), 5123: ("H", 2, 65535.0), 5125: ("I", 4, None), 5126: ("f", 4, None)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def safe_join(root, uri):
    """a relative URI inside root (design 20.4: no absolute paths, no drive, no '..' leaving the folder)"""
    from urllib.parse import unquote
    u = unquote(uri).replace("\\", "/")
    if u.startswith("/") or re.match(r"^[A-Za-z]:", u) or "://" in u:
        raise Fail("uri '%s': only relative paths are allowed" % uri)
    parts = []
    for p in u.split("/"):
        if p in ("", "."):
            continue
        if p == "..":
            if not parts:
                raise Fail("uri '%s' leaves the model's folder" % uri)
            parts.pop()
        else:
            parts.append(p)
    return os.path.join(root, *parts)


def data_uri(uri):
    m = re.match(r"data:([^;,]*)(;base64)?,(.*)$", uri, re.S)
    if not m or not m.group(2):
        raise Fail("data: URI without base64")
    return base64.b64decode(m.group(3))


class Gltf:
    def __init__(self, path):
        raw = open(path, "rb").read()
        self.dir = os.path.dirname(os.path.abspath(path))
        self.bin = None
        if raw[:4] == b"glTF":
            ver, total = struct.unpack_from("<II", raw, 4)
            if ver != 2:
                raise Fail("glTF binary version %d" % ver)
            off, js = 12, None
            while off + 8 <= len(raw):
                n, typ = struct.unpack_from("<II", raw, off)
                chunk = raw[off + 8:off + 8 + n]
                if typ == 0x4E4F534A:
                    js = chunk
                elif typ == 0x004E4942 and self.bin is None:
                    self.bin = chunk
                off += 8 + n + (-n % 4)
            self.j = json.loads(js.decode("utf-8"))
        else:
            self.j = json.loads(raw.decode("utf-8-sig"))
        self.bufs = []
        for i, b in enumerate(self.j.get("buffers", [])):
            uri = b.get("uri")
            if uri is None:
                if i != 0 or self.bin is None:
                    raise Fail("buffer %d has no data" % i)
                self.bufs.append(self.bin)
            elif uri.startswith("data:"):
                self.bufs.append(data_uri(uri))
            else:
                self.bufs.append(open(safe_join(self.dir, uri), "rb").read())
            if len(self.bufs[-1]) < b["byteLength"]:
                raise Fail("buffer %d is shorter than its byteLength" % i)
        for e in self.j.get("extensionsRequired", []):
            if e not in ("KHR_texture_transform", "KHR_materials_emissive_strength"):
                raise Fail("required extension %s is not supported" % e)
        self.nodes = self.j.get("nodes", [])
        self.parent = {}
        for i, n in enumerate(self.nodes):
            for c in n.get("children", []):
                self.parent[c] = i

    def view(self, i):
        v = self.j["bufferViews"][i]
        b = self.bufs[v["buffer"]]
        o = v.get("byteOffset", 0)
        return b[o:o + v["byteLength"]], v.get("byteStride")

    def acc(self, i):
        a = self.j["accessors"][i]
        fmt, size, norm = COMP[a["componentType"]]
        nc = NCOMP[a["type"]]
        count = a["count"]
        if "bufferView" not in a:
            out = [tuple([0.0] * nc) if nc > 1 else 0.0 for _ in range(count)]
        else:
            data, stride = self.view(a["bufferView"])
            base = a.get("byteOffset", 0)
            stride = stride or size * nc
            out = []
            for k in range(count):
                vals = struct.unpack_from("<%d%s" % (nc, fmt), data, base + k * stride)
                if a.get("normalized") and norm:
                    vals = tuple(max(v / norm, -1.0) for v in vals)
                out.append(vals if nc > 1 else vals[0])
        if "sparse" in a:
            # glTF 2.0 3.6.2.3: the listed elements replace the base values (Blender writes morph target deltas this way)
            sp = a["sparse"]
            ifmt, isize, _ = COMP[sp["indices"]["componentType"]]
            idata, _ = self.view(sp["indices"]["bufferView"])
            vdata, _ = self.view(sp["values"]["bufferView"])
            io, vo = sp["indices"].get("byteOffset", 0), sp["values"].get("byteOffset", 0)
            for k in range(sp["count"]):
                ix = struct.unpack_from("<" + ifmt, idata, io + k * isize)[0]
                vals = struct.unpack_from("<%d%s" % (nc, fmt), vdata, vo + k * size * nc)
                if a.get("normalized") and norm:
                    vals = tuple(max(v / norm, -1.0) for v in vals)
                out[ix] = vals if nc > 1 else vals[0]
        return out

    def image_bytes(self, img):
        im = self.j["images"][img]
        if "bufferView" in im:
            return self.view(im["bufferView"])[0], im.get("mimeType")
        uri = im["uri"]
        if uri.startswith("data:"):
            return data_uri(uri), uri[5:].split(";")[0]
        return open(safe_join(self.dir, uri), "rb").read(), ("image/png" if uri.lower().endswith(".png") else "image/jpeg")


# ---------------------------------------------------------------- matrices (column-major 4x4 as in glTF)

def mmul(a, b):
    return [sum(a[k * 4 + r] * b[c * 4 + k] for k in range(4)) for c in range(4) for r in range(4)]


def ident():
    return [1.0 if i % 5 == 0 else 0.0 for i in range(16)]


def trs(t, r, s):
    x, y, z, w = r
    m = [1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0,
         2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w), 0,
         2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0,
         t[0], t[1], t[2], 1]
    for c in range(3):
        for r_ in range(3):
            m[c * 4 + r_] *= s[c]
    return m


def node_local(n, over=None):
    if "matrix" in n and not over:
        return list(n["matrix"])
    t = list(n.get("translation", [0, 0, 0]))
    r = list(n.get("rotation", [0, 0, 0, 1]))
    s = list(n.get("scale", [1, 1, 1]))
    if over:
        t, r, s = over.get("t", t), over.get("r", r), over.get("s", s)
    return trs(t, r, s)


def inverse(m):
    # general 4x4 inverse (cofactors)
    a = [[m[c * 4 + r] for c in range(4)] for r in range(4)]
    n = 4
    aug = [row[:] + [1.0 if i == j else 0.0 for j in range(n)] for i, row in enumerate(a)]
    for col in range(n):
        piv = max(range(col, n), key=lambda r: abs(aug[r][col]))
        if abs(aug[piv][col]) < 1e-20:
            raise Fail("a singular matrix")
        aug[col], aug[piv] = aug[piv], aug[col]
        p = aug[col][col]
        aug[col] = [v / p for v in aug[col]]
        for r in range(n):
            if r != col:
                f = aug[r][col]
                aug[r] = [aug[r][k] - f * aug[col][k] for k in range(2 * n)]
    inv = [[aug[r][n + c] for c in range(n)] for r in range(n)]
    return [inv[r][c] for c in range(4) for r in range(4)]


def xform(m, v, w=1.0):
    return tuple(m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * w for r in range(3))


def det3(m):
    return (m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]))


def to_quake(v):
    return (v[0], -v[2], v[1])


def normalize(v):
    l = math.sqrt(sum(x * x for x in v))
    return tuple(x / l for x in v) if l > 1e-12 else (0.0, 0.0, 1.0)


# ---------------------------------------------------------------- animation sampling

def sample(times, vals, interp, t, nc, rotation=False):
    """glTF 3.11 / Appendix C sampling of one channel at time t (clamped); vals: list of tuples (cubic: in, value, out per key)"""
    n = len(times)
    cubic = interp == "CUBICSPLINE"
    val = (lambda k: vals[3 * k + 1]) if cubic else (lambda k: vals[k])
    if t <= times[0] or n == 1:
        return val(0)
    if t >= times[-1]:
        return val(n - 1)
    k = 0
    while k + 1 < n and times[k + 1] <= t:
        k += 1
    t0, t1 = times[k], times[k + 1]
    u = (t - t0) / (t1 - t0) if t1 > t0 else 0.0
    if interp == "STEP":
        return val(k)
    if cubic:
        d = t1 - t0
        p0, m0 = vals[3 * k + 1], vals[3 * k + 2]
        p1, m1 = vals[3 * (k + 1) + 1], vals[3 * (k + 1)]
        u2, u3 = u * u, u * u * u
        out = tuple((2 * u3 - 3 * u2 + 1) * p0[i] + (u3 - 2 * u2 + u) * d * m0[i] + (-2 * u3 + 3 * u2) * p1[i] + (u3 - u2) * d * m1[i] for i in range(nc))
        return normalize4(out) if rotation else out
    a, b = val(k), val(k + 1)
    if rotation:
        return slerp(a, b, u)
    return tuple(a[i] + (b[i] - a[i]) * u for i in range(nc))


def normalize4(q):
    l = math.sqrt(sum(x * x for x in q))
    return tuple(x / l for x in q)


def slerp(a, b, u):
    d = sum(a[i] * b[i] for i in range(4))
    if d < 0:
        b = tuple(-x for x in b)
        d = -d
    if d > 0.9995:
        return normalize4(tuple(a[i] + (b[i] - a[i]) * u for i in range(4)))
    th = math.acos(d)
    s = math.sin(th)
    wa, wb = math.sin((1 - u) * th) / s, math.sin(u * th) / s
    return tuple(wa * a[i] + wb * b[i] for i in range(4))


# ---------------------------------------------------------------- the engine's rules

def extras_kp(obj):
    e = obj.get("extras") or {}
    k = e.get("kingpin") if isinstance(e, dict) else None
    out = dict(k) if isinstance(k, dict) else {}
    if isinstance(e, dict):
        for flat, key in (("kingpin_model", "model"), ("kingpin_subobject", "subobject"), ("kingpin_emitter", "emitter"), ("kingpin_frames", "frames")):
            if flat in e and key not in out:
                out[key] = e[flat]
        if "winding_reversed" in e and "winding_reversed" not in out:
            out["winding_reversed"] = e["winding_reversed"]
    return out


def mesh_nodes(g, name):
    """the mesh nodes the engine draws for model `name` (design 20.3)"""
    cand = [i for i, n in enumerate(g.nodes) if "mesh" in n and extras_kp(n).get("draw", True) is not False]
    named = [i for i in cand if extras_kp(g.nodes[i]).get("model")]
    mine = [i for i in named if name and extras_kp(g.nodes[i])["model"].lower() == name.lower()]
    if mine:
        return mine
    if not named:
        return cand
    rest = [i for i in cand if not extras_kp(g.nodes[i]).get("model")]
    if not rest:
        raise Fail("no mesh node for %s: the nodes name %s" % (name, ", ".join(sorted(set(extras_kp(g.nodes[i])["model"] for i in named)))))
    return rest


def world(g, i, over=None):
    m = node_local(g.nodes[i], over.get(i) if over else None)
    p = g.parent.get(i)
    while p is not None:
        m = mmul(node_local(g.nodes[p], over.get(p) if over else None), m)
        p = g.parent.get(p)
    return m


def subobject(g, prim):
    k = extras_kp(prim).get("subobject")
    if isinstance(k, int):
        return k
    if "material" in prim:
        mat = g.j["materials"][prim["material"]]
        k = extras_kp(mat).get("subobject")
        if isinstance(k, int):
            return k
        m = re.search(r"\.sub(\d+)(\.\d+)?$", mat.get("name", ""))
        if m:
            return int(m.group(1))
    return 0


def uv_set(g, prim):
    if "material" not in prim:
        return 0
    m = g.j["materials"][prim["material"]]
    for tv in (m.get("pbrMetallicRoughness", {}).get("baseColorTexture"), m.get("pbrMetallicRoughness", {}).get("metallicRoughnessTexture"), m.get("emissiveTexture")):
        if tv:
            x = tv.get("extensions", {}).get("KHR_texture_transform", {})
            return x.get("texCoord", tv.get("texCoord", 0))
    return 0


def parse_mapping(text):
    """'range FIRST COUNT CLIP START [END]' lines (design 11.10); the animation layer's lines are skipped"""
    out = []
    for line in re.split(r"[\n;]", text):
        line = line.split("#", 1)[0].split()
        if not line or line[0].lower() in ("use", "states", "state", "blend", "blendmode", "layer", "skin", "event", "mute"):
            continue
        if line[0].lower() != "range" or not 5 <= len(line) <= 6:
            raise Fail("frame mapping: expected 'range FIRST COUNT CLIP START [END]': %s" % " ".join(line))
        first, count, clip, t0 = int(line[1]), int(line[2]), line[3], f32(float(line[4]))
        t1 = f32(t0 + (count - 1) * f32(0.1))
        if len(line) == 6 and line[5] != "-":
            t1 = f32(float(line[5]))
        out.append((first, count, clip, t0, t1))
    return out


class Clips:
    def __init__(self, g):
        self.g = g
        self.anims = g.j.get("animations", [])
        self.names = [a.get("name") or "clip%d" % i for i, a in enumerate(self.anims)]

    def duration(self, ci, pred=None):
        d = 0.0
        a = self.anims[ci]
        for ch in a["channels"]:
            if pred and not pred(ch):
                continue
            ts = self.g.acc(a["samplers"][ch["sampler"]]["input"])
            d = max(d, ts[-1])
        return d

    def channel(self, ci, node, path):
        a = self.anims[ci]
        for ch in a["channels"]:
            t = ch["target"]
            if t.get("node") == node and t.get("path") == path:
                s = a["samplers"][ch["sampler"]]
                return self.g.acc(s["input"]), self.g.acc(s["output"]), s.get("interpolation", "LINEAR")
        return None


def frame_times(g, clips, mapping, nframes, first_clip):
    """[(clip, time)] per game frame; nframes None: from the mapping (stand-alone models)"""
    if mapping is None:
        if first_clip is None:
            return None
        d = clips.duration(first_clip)
        n = nframes if nframes else int(math.floor(d * 10 + 1e-4)) + 1
        return [(first_clip, f32(k * f32(0.1))) for k in range(n)]
    n = nframes if nframes else max(m[0] + m[1] for m in mapping)
    out = [(first_clip, 0.0)] * n if first_clip is not None else [(None, 0.0)] * n
    for first, count, clip, t0, t1 in mapping:
        lc = [x.lower() for x in clips.names]
        if clip.lower() not in lc:
            raise Fail("frame mapping names the clip '%s', which the file does not have" % clip)
        c = lc.index(clip.lower())
        if first + count > n:
            raise Fail("frame mapping: frames %d to %d, the model has %d" % (first, first + count - 1, n))
        for f in range(first, first + count):
            out[f] = (c, t0 + (t1 - t0) * (f - first) / (count - 1) if count > 1 else t0)
    return out


# ---------------------------------------------------------------- frames of the model

def build(g, name, frames_text, nframes_wanted=None):
    """-> verts: [(st, [pos per frame], [normal per frame])] in Quake axes, tris: [(a, b, c, obj)] in draw order, frame names"""
    nodes = mesh_nodes(g, name)
    if not nodes:
        raise Fail("no mesh in the file")
    clips = Clips(g)
    mapping = parse_mapping(frames_text) if frames_text is not None else None
    if mapping is None:
        for i in nodes:
            ft = extras_kp(g.nodes[i]).get("frames")
            if isinstance(ft, str):
                mapping = parse_mapping(ft)
                break
    skinned = [i for i in nodes if "skin" in g.nodes[i]]
    verts, tris = [], []
    if skinned:
        skins = set(g.nodes[i]["skin"] for i in skinned)
        if len(skins) > 1:
            raise Fail("mesh nodes with different skins")
        skin = g.j["skins"][g.nodes[skinned[0]]["skin"]]
        joints = skin["joints"]
        ibm = g.acc(skin["inverseBindMatrices"]) if "inverseBindMatrices" in skin else [tuple(ident())] * len(joints)
        ft = frame_times(g, clips, mapping, nframes_wanted, 0 if clips.anims else None)
        if ft is None:
            ft = [(None, 0.0)] * (nframes_wanted or 1)

        def pose_mats(clip, t):
            over = {}
            if clip is not None:
                for j in joints:
                    o = {}
                    for path, key in (("translation", "t"), ("rotation", "r"), ("scale", "s")):
                        ch = clips.channel(clip, j, path)
                        if ch:
                            o[key] = list(sample(ch[0], ch[1], ch[2], t, 4 if key == "r" else 3, key == "r"))
                    if o:
                        n = g.nodes[j]
                        base = {"t": n.get("translation", [0, 0, 0]), "r": n.get("rotation", [0, 0, 0, 1]), "s": n.get("scale", [1, 1, 1])}
                        base.update(o)
                        over[j] = base
            return [mmul(world(g, j, over), list(ibm[k])) for k, j in enumerate(joints)], over
        poses = [pose_mats(c, t) for c, t in ft]
        for ni in nodes:
            node = g.nodes[ni]
            mesh = g.j["meshes"][node["mesh"]]
            flip = extras_kp(node).get("winding_reversed", True) is not False
            rigid = None
            if "skin" not in node:
                # a static node: follows the joint it hangs under (or nothing)
                p = g.parent.get(ni)
                while p is not None and p not in joints:
                    p = g.parent.get(p)
                rigid = p
            for prim in mesh["primitives"]:
                a = prim["attributes"]
                pos = g.acc(a["POSITION"])
                nrm = g.acc(a["NORMAL"])
                st = g.acc(a["TEXCOORD_%d" % uv_set(g, prim)]) if "TEXCOORD_%d" % uv_set(g, prim) in a else [(0.0, 0.0)] * len(pos)
                if "skin" in node:
                    jj, ww = g.acc(a["JOINTS_0"]), g.acc(a["WEIGHTS_0"])
                base = len(verts)
                for v in range(len(pos)):
                    pf, nf = [], []
                    for (mats, over) in poses:
                        if "skin" in node:
                            m = [0.0] * 16
                            s = sum(ww[v])
                            for k in range(4):
                                if ww[v][k]:
                                    mk = mats[jj[v][k]]
                                    m = [m[i] + mk[i] * ww[v][k] / s for i in range(16)]
                        else:
                            if rigid is None:
                                m = world(g, ni)
                            else:
                                m = mmul(world(g, rigid, over), mmul(inverse(world(g, rigid)), world(g, ni)))
                        pf.append(to_quake(xform(m, pos[v])))
                        nf.append(normalize(to_quake(xform(inverse_transpose(m), nrm[v], 0.0))))
                    verts.append((st[v], pf, nf))
                idx = g.acc(prim["indices"]) if "indices" in prim else list(range(len(pos)))
                obj = subobject(g, prim)
                for t in range(0, len(idx) - len(idx) % 3, 3):
                    a_, b_, c_ = base + idx[t], base + idx[t + 1], base + idx[t + 2]
                    tris.append((a_, c_, b_, obj) if flip else (a_, b_, c_, obj))
        names = [("%s%03d" % (clips.names[c] if c is not None else "rest", k))[:15] for k, (c, t) in enumerate(ft)]
        return verts, tris, names
    # morph-target (or static) nodes: the frame count, then each node's plan (the engine's RM_GltfOrigin and Gltf_MorphPlan, design 20.2 / 20.5)
    ntargets = [len(g.j["meshes"][g.nodes[i]["mesh"]]["primitives"][0].get("targets", [])) for i in nodes]

    def wchannel(ci, ni):
        return clips.channel(ci, ni, "weights")
    wclip = wnode = None
    for ni in nodes:
        for ci in range(len(clips.anims)):
            if wchannel(ci, ni):
                wclip, wnode = ci, ni
                break
        if wclip is not None:
            break
    if nframes_wanted:
        nf = nframes_wanted
    elif wclip is None or extras_kp(g.nodes[nodes[0]]).get("morph") == "frames":
        nf = max(ntargets) or 1
    elif mapping:
        nf = max(m[0] + m[1] for m in mapping)
    else:
        dur = max(clips.g.acc(clips.anims[wclip]["samplers"][ch["sampler"]]["input"])[-1] for ch in clips.anims[wclip]["channels"]
                  if ch["target"].get("node") == wnode and ch["target"].get("path") == "weights")
        nf = int(math.floor(dur * 10 + 1e-4)) + 1
    W = []
    any_anim = False
    for i, ni in enumerate(nodes):
        nt = ntargets[i]
        explicit = extras_kp(g.nodes[ni]).get("morph")
        first = next((ci for ci in range(len(clips.anims)) if wchannel(ci, ni)), None)
        if explicit == "frames" or (not explicit and first is None):
            if nt > 0 and nt != nf:
                raise Fail("node '%s' has %d morph targets (one per frame), the model %d frames" % (g.nodes[ni].get("name", ""), nt, nf))
            W.append(None)
            continue
        if nt < 1 or first is None:
            raise Fail("extras.kingpin.morph is \"animation\" but the node has no targets or no weights channel")
        if mapping:
            ft = [(None, 0.0)] * nf
            lc = [x.lower() for x in clips.names]
            for f0, cnt, clip, t0, t1 in mapping:
                if clip.lower() not in lc:
                    raise Fail("frame mapping names the clip '%s', which the file does not have" % clip)
                if f0 + cnt > nf:
                    raise Fail("frame mapping: frames %d to %d, the model has %d" % (f0, f0 + cnt - 1, nf))
                c = lc.index(clip.lower())
                for f in range(f0, f0 + cnt):
                    ft[f] = (c, f32(t0 + (t1 - t0) * (f - f0) / (cnt - 1)) if cnt > 1 else t0)
        else:
            ft = [(first, f32(f * f32(0.1))) for f in range(nf)]
        mesh = g.j["meshes"][g.nodes[ni]["mesh"]]
        default = g.nodes[ni].get("weights") or mesh.get("weights") or [0.0] * nt
        rows = []
        for c, t in ft:
            ch = wchannel(c, ni) if c is not None else None
            rows.append(weights_at(ch, t, nt) if ch else list(default))
        agree = nt == nf and all(abs(rows[f][k] - (1.0 if k == f else 0.0)) <= 1e-4 for f in range(nf) for k in range(nt))
        if not explicit:
            if agree:
                W.append(None)
                continue
            if nt == nf:
                raise Fail("%d morph targets = %d frames and a weights animation that is not one target per frame: set extras.kingpin.morph to \"frames\" or \"animation\"" % (nt, nf))
        W.append(rows)
        any_anim = True
        names_ft = ft
    mode = "animation" if any_anim else "frames"
    for i, ni in enumerate(nodes):
        node = g.nodes[ni]
        mesh = g.j["meshes"][node["mesh"]]
        M = world(g, ni)
        N = inverse_transpose(M)
        flip = extras_kp(node).get("winding_reversed", True) is not False
        if det3(M) < 0:
            flip = not flip          # glTF 2.0 3.7.4: a negative determinant reverses the winding
        for prim in mesh["primitives"]:
            a = prim["attributes"]
            pos, nrm = g.acc(a["POSITION"]), g.acc(a["NORMAL"])
            key = "TEXCOORD_%d" % uv_set(g, prim)
            st = g.acc(a[key]) if key in a else [(0.0, 0.0)] * len(pos)
            tg = [(g.acc(t["POSITION"]) if "POSITION" in t else None, g.acc(t["NORMAL"]) if "NORMAL" in t else None) for t in prim.get("targets", [])]
            base = len(verts)
            for v in range(len(pos)):
                pf, nfr = [], []
                for f in range(nf):
                    w = W[i][f] if W[i] is not None else None
                    if w is None:
                        if tg and f < len(tg):
                            dp = tg[f][0][v] if tg[f][0] else (0, 0, 0)
                            dn = tg[f][1][v] if tg[f][1] else (0, 0, 0)
                        else:
                            dp = dn = (0, 0, 0)
                        p = tuple(f32(pos[v][k] + dp[k]) for k in range(3))
                        n = tuple(nrm[v][k] + dn[k] for k in range(3))
                    else:
                        p = list(pos[v])
                        n = list(nrm[v])
                        for k, wk in enumerate(w):
                            if wk and k < len(tg):
                                if tg[k][0]:
                                    p = [p[c] + wk * tg[k][0][v][c] for c in range(3)]
                                if tg[k][1]:
                                    n = [n[c] + wk * tg[k][1][v][c] for c in range(3)]
                    pf.append(to_quake(xform(M, p)))
                    nfr.append(normalize(to_quake(xform(N, n, 0.0))))
                verts.append((st[v], pf, nfr))
            idx = g.acc(prim["indices"]) if "indices" in prim else list(range(len(pos)))
            obj = subobject(g, prim)
            for t in range(0, len(idx) - len(idx) % 3, 3):
                a_, b_, c_ = base + idx[t], base + idx[t + 1], base + idx[t + 2]
                tris.append((a_, c_, b_, obj) if flip else (a_, b_, c_, obj))
    if mode == "frames":
        mesh = g.j["meshes"][g.nodes[nodes[0]]["mesh"]]
        tn = (mesh.get("extras") or {}).get("targetNames") if isinstance(mesh.get("extras"), dict) else None
        names = [(tn[k] if tn and k < len(tn) else "frame%03d" % k)[:15] for k in range(nf)]
    else:
        names = [("%s%03d" % (clips.names[c] if c is not None else "rest", k))[:15] for k, (c, t) in enumerate(names_ft)]
    return verts, tris, names


def inverse_transpose(m):
    inv = inverse(m)
    return [inv[r * 4 + c] if r < 3 and c < 3 else (1.0 if r == c == 3 else 0.0) for c in range(4) for r in range(4)]


def weights_at(ch, t, n):
    times, vals, interp = ch
    keys = len(times)
    per = n * (3 if interp == "CUBICSPLINE" else 1)
    rows = [tuple(vals[k * n:(k + 1) * n]) for k in range(len(vals) // n)]
    return list(sample(times, rows, interp, t, n))


def one_hot(g, clips, nodes, c, t, f):
    for ni in nodes:
        ch = clips.channel(c, ni, "weights") if c is not None else None
        if not ch:
            return False
        w = weights_at(ch, t, len(ch[1]) // len(ch[0]) if ch[2] != "CUBICSPLINE" else len(ch[1]) // (3 * len(ch[0])))
        if not all(abs(w[k] - (1.0 if k == f else 0.0)) < 1e-4 for k in range(len(w))):
            return False
    return True


# ---------------------------------------------------------------- PNG decoding (for --write-skin)

def png_decode(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise Fail("--write-skin: the base colour image is not a PNG (convert it, or give --skin NAME)")
    off, idat, w = 8, b"", None
    while off < len(data):
        n, typ = struct.unpack_from(">I4s", data, off)
        body = data[off + 8:off + 8 + n]
        if typ == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", body)
            if depth != 8 or inter or ctype not in (2, 6, 0, 4):
                raise Fail("--write-skin: only 8-bit, non-interlaced grey / RGB / RGBA PNGs")
        elif typ == b"IDAT":
            idat += body
        off += 12 + n
    ch = {0: 1, 2: 3, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(idat)
    stride = w * ch
    out = bytearray()
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        ft = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        for i in range(stride):
            a = line[i - ch] if i >= ch else 0
            b = prev[i]
            c = prev[i - ch] if i >= ch else 0
            if ft == 1:
                line[i] = (line[i] + a) & 255
            elif ft == 2:
                line[i] = (line[i] + b) & 255
            elif ft == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif ft == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        prev = line
        for x in range(w):
            px = line[x * ch:(x + 1) * ch]
            if ch == 1:
                out += bytes([px[0]] * 3 + [255])
            elif ch == 2:
                out += bytes([px[0]] * 3 + [px[1]])
            elif ch == 3:
                out += px + b"\xff"
            else:
                out += px
    return w, h, out


def srgb(x):
    if x <= 0:
        return 0.0
    if x <= 0.0031308:
        return 12.92 * x
    return 1.055 * math.pow(x, 1 / 2.4) - 0.055


def write_tga(path, w, h, px):
    hdr = bytearray(18)
    hdr[2] = 2
    hdr[12:14] = struct.pack("<H", w)
    hdr[14:16] = struct.pack("<H", h)
    hdr[16] = 32
    hdr[17] = 0x28          # top-left origin, 8 alpha bits
    body = bytearray()
    for i in range(0, len(px), 4):
        body += bytes([px[i + 2], px[i + 1], px[i], px[i + 3]])
    open(path, "wb").write(bytes(hdr) + bytes(body))


# ---------------------------------------------------------------- writing

def bake(g, name, out, frames_text, skins, write_skin, emitters_json, md2):
    normals = load_normals()
    verts, tris, fnames = build(g, name, frames_text)
    nf = len(fnames)
    if not tris:
        raise Fail("no triangles")
    # pose vertices: glTF vertices with the same path through every frame (positions and normal indices) are one
    def nidx(n):
        return max(range(162), key=lambda i: n[0] * normals[i][0] + n[1] * normals[i][1] + n[2] * normals[i][2])
    pose_of, pose = [], {}
    pverts = []
    for st, pf, nfr in verts:
        ni = tuple(nidx(n) for n in nfr)
        key = (tuple(pf), ni)
        if key not in pose:
            pose[key] = len(pverts)
            pverts.append((pf, ni))
        pose_of.append(pose[key])
    if len(pverts) > MAX_POSEVERTS:
        raise Fail("%d vertices after welding: the 1999 formats allow %d" % (len(pverts), MAX_POSEVERTS))
    objs = sorted(set(t[3] for t in tris))
    nobj = max(objs) + 1
    if md2 and nobj > 1:
        raise Fail("an .md2 has no sub-objects: write an .mdx")
    if nobj > 32:
        raise Fail("sub-object number %d out of range (0 to 31)" % (nobj - 1))
    # quantise every frame
    frames = []
    for f in range(nf):
        ps = [pv[0][f] for pv in pverts]
        mn = [min(p[k] for p in ps) for k in range(3)]
        mx = [max(p[k] for p in ps) for k in range(3)]
        sc = [f32((mx[k] - mn[k]) / 255.0) if mx[k] > mn[k] else f32(1.0 / 255) for k in range(3)]
        tr = [f32(mn[k]) for k in range(3)]
        b = [tuple(min(255, max(0, int(math.floor((p[k] - tr[k]) / sc[k] + 0.5)))) for k in range(3)) for p in ps]
        frames.append((sc, tr, b))

    def dec(f, i):
        sc, tr, b = frames[f]
        return tuple(f32(f32(b[i][k] * sc[k]) + tr[k]) for k in range(3))
    # skins
    skw, skh = 256, 256
    if not skins:
        skins = [os.path.splitext(name)[0] + ".tga"]
    if write_skin:
        mats = g.j.get("materials", [])
        prims = [p for n in mesh_nodes(g, name) for p in g.j["meshes"][g.nodes[n]["mesh"]]["primitives"]]
        mi = next((p["material"] for p in prims if "material" in p), None)
        if mi is None:
            raise Fail("--write-skin: the model has no material")
        if len(set(p["material"] for p in prims if "material" in p)) > 1:
            print("note: the model has several materials; 1999 clients draw it with one skin (material '%s'): paint one atlas for them" % mats[mi].get("name", mi))
        pbr = mats[mi].get("pbrMetallicRoughness", {})
        fac = pbr.get("baseColorFactor", [1, 1, 1, 1])
        if "baseColorTexture" in pbr:
            img = g.j["textures"][pbr["baseColorTexture"]["index"]]["source"]
            data, mime = g.image_bytes(img)
            w, h, px = png_decode(data)
        else:
            w, h, px = 4, 4, bytearray([255] * 64)
        mul = [srgb(fac[0]), srgb(fac[1]), srgb(fac[2]), fac[3]]
        px = bytearray(min(255, int(f32(px[i] * f32(mul[i % 4])) + 0.5)) for i in range(len(px)))
        path = os.path.join(os.path.dirname(os.path.abspath(out)), os.path.basename(skins[0]))
        write_tga(path, w, h, px)
        skw, skh = w, h
        print("wrote skin", path, "%dx%d" % (w, h))
    # emitters
    defines, entries = [], []
    if emitters_json:
        spec = json.load(open(emitters_json))
        for e in spec:
            ni = next((i for i, n in enumerate(g.nodes) if n.get("name") == e["node"]), None)
            if ni is None:
                raise Fail("--emitters: no node '%s'" % e["node"])
            p = to_quake(xform(world(g, ni), (0, 0, 0)))
            v = min(range(len(pverts)), key=lambda i: sum((pverts[i][0][0][k] - p[k]) ** 2 for k in range(3)))
            mask = bytearray(128)
            for f in (range(nf) if e.get("frames", "all") == "all" else e["frames"]):
                mask[f >> 3] |= 0x80 >> (f & 7)
            defines.append(struct.pack("<4if7f", e["type"], e.get("flags", 0), e.get("mode", 0), 0, float(e.get("speed", 0)), *([0.0] * 7))[:0x44].ljust(0x44, b"\0"))
            d = bytearray(defines[-1])
            struct.pack_into("<iii", d, 0, e["type"], e.get("flags", 0), e.get("mode", 0))
            struct.pack_into("<f", d, 16, float(e.get("speed", 0)))
            defines[-1] = bytes(d)
            entries.append(struct.pack("<3i", v, len(defines) - 1, 0) + bytes(mask))
    else:
        for ni in mesh_nodes(g, name):
            ex = g.nodes[ni].get("extras") or {}
            for e in (ex.get("sfx_emitters") or []) if isinstance(ex, dict) else []:
                if e.get("kind") != 0 or not e.get("render_vertices") or "define_raw_hex" not in e and "define_fields" not in e:
                    print("note: emitter entry skipped (only vertex emitters from mdx2gltf are carried over):", e.get("vertex"))
                    continue
                v = pose_of[e["render_vertices"][0]]
                df = e["define_fields"]
                d = bytearray(0x44)
                if "define_raw_hex" in e:
                    d = bytearray(bytes.fromhex(e["define_raw_hex"]))
                else:
                    struct.pack_into("<4if", d, 0, df["type"], df["flags"], df["mode"], df["speed"], df["offset"])
                defines.append(bytes(d))
                entries.append(struct.pack("<3i", v, len(defines) - 1, 0) + bytes.fromhex(e["framemask_hex"]))
    if md2 and entries:
        raise Fail("an .md2 has no emitters: write an .mdx")
    # GL commands: one strip of three per triangle, in draw order
    gl = []
    for a, b, c, obj in tris:
        gl.append(struct.pack("<i", 3))
        if not md2:
            gl.append(struct.pack("<i", obj))
        for v in (a, b, c):
            st = verts[v][0]
            gl.append(struct.pack("<ffi", f32(st[0]), f32(st[1]), pose_of[v]))
    gl.append(struct.pack("<i", 0))
    glb = b"".join(gl)
    nverts = len(pverts)
    framesize = 40 + 4 * nverts
    fr = b""
    for f in range(nf):
        sc, tr, b = frames[f]
        fr += struct.pack("<3f3f", *sc, *tr) + fnames[f].encode("latin-1", "replace")[:15].ljust(16, b"\0")
        fr += b"".join(bytes(b[i]) + bytes([pverts[i][1][f]]) for i in range(nverts))
    skinb = b"".join(s.encode("latin-1")[:63].ljust(64, b"\0") for s in skins)
    # triangles section (index_xyz, index_st: the render vertex for MDX, the st entry for MD2)
    if md2:
        stl, sti = [], {}
        for st, _, _ in verts:
            k = (int(round(st[0] * skw)), int(round(st[1] * skh)))
            if k not in sti:
                sti[k] = len(stl)
                stl.append(k)
        trib = b"".join(struct.pack("<6h", pose_of[a], pose_of[b], pose_of[c],
                                    sti[(int(round(verts[a][0][0] * skw)), int(round(verts[a][0][1] * skh)))],
                                    sti[(int(round(verts[b][0][0] * skw)), int(round(verts[b][0][1] * skh)))],
                                    sti[(int(round(verts[c][0][0] * skw)), int(round(verts[c][0][1] * skh)))]) for a, b, c, o in tris)
        stb = b"".join(struct.pack("<hh", *k) for k in stl)
        ofs_skins = 68
        ofs_st = ofs_skins + len(skinb)
        ofs_tris = ofs_st + len(stb)
        ofs_frames = ofs_tris + len(trib)
        ofs_glcmds = ofs_frames + len(fr)
        ofs_end = ofs_glcmds + len(glb)
        hdr = struct.pack("<17i", 0x32504449, 8, skw, skh, framesize, len(skins), nverts, len(stl), len(tris), len(glb) // 4, nf,
                          ofs_skins, ofs_st, ofs_tris, ofs_frames, ofs_glcmds, ofs_end)
        data = hdr + skinb + stb + trib + fr + glb
    else:
        trib = b"".join(struct.pack("<6h", pose_of[a], pose_of[b], pose_of[c], a, b, c) if max(a, b, c) < 32768 else struct.pack("<6h", pose_of[a], pose_of[b], pose_of[c], 0, 0, 0) for a, b, c, o in tris)
        vinfo = [0] * nverts
        for a, b, c, obj in tris:
            for v in (a, b, c):
                vinfo[pose_of[v]] |= 1 << obj
        vib = struct.pack("<%dI" % nverts, *vinfo)
        bbox = b""
        for o in range(nobj):
            members = sorted(set(pose_of[v] for t in tris if t[3] == o for v in t[:3]))
            for f in range(nf):
                ps = [dec(f, i) for i in members] or [(0.0, 0.0, 0.0)]
                bbox += struct.pack("<6f", *[min(p[k] for p in ps) for k in range(3)], *[max(p[k] for p in ps) for k in range(3)])
        defb, entb = b"".join(defines), b"".join(entries)
        ofs_skins = 92
        ofs_tris = ofs_skins + len(skinb)
        ofs_frames = ofs_tris + len(trib)
        ofs_glcmds = ofs_frames + len(fr)
        ofs_vi = ofs_glcmds + len(glb)
        ofs_def = ofs_vi + len(vib)
        ofs_ent = ofs_def + len(defb)
        ofs_bbox = ofs_ent + len(entb)
        ofs_end = ofs_bbox + len(bbox)
        hdr = struct.pack("<23i", 0x58504449, 4, skw, skh, framesize, len(skins), nverts, len(tris), len(glb) // 4, nf, len(defines), len(entries), nobj,
                          ofs_skins, ofs_tris, ofs_frames, ofs_glcmds, ofs_vi, ofs_def, ofs_ent, ofs_bbox, ofs_end, ofs_end)
        data = hdr + skinb + trib + fr + glb + vib + defb + entb + bbox
    open(out, "wb").write(data)
    print("%s: %d frames, %d pose vertices (%d glTF vertices), %d triangles, %d sub-objects, %d emitters, %d bytes" % (out, nf, nverts, len(verts), len(tris), nobj, len(entries), len(data)))


# ---------------------------------------------------------------- comparison (the round-trip test)

def read_model(path):
    d = open(path, "rb").read()
    mdx = d[:4] == b"IDPX"
    if mdx:
        h = struct.unpack_from("<23i", d, 0)
        nskins, nxyz, ntris, nglc, nf, ndef, nent, nobj = h[5], h[6], h[7], h[8], h[9], h[10], h[11], h[12]
        oskins, oframes, oglc, ovi, odef, oent, obb = h[13], h[15], h[16], h[17], h[18], h[19], h[20]
    else:
        h = struct.unpack_from("<17i", d, 0)
        nskins, nxyz, nglc, nf = h[5], h[6], h[9], h[10]
        oskins, oframes, oglc = h[11], h[14], h[15]
        ndef = nent = 0
        nobj = 1
    framesize = h[4]
    skins = [d[oskins + 64 * k:oskins + 64 * (k + 1)].split(b"\0")[0].decode("latin-1") for k in range(nskins)]
    frames = []
    for f in range(nf):
        b = oframes + f * framesize
        sc = struct.unpack_from("<3f", d, b)
        tr = struct.unpack_from("<3f", d, b + 12)
        pts = []
        for i in range(nxyz):
            x, y, z, n = d[b + 40 + 4 * i:b + 44 + 4 * i]
            pts.append((tuple(f32(f32(v * sc[k]) + tr[k]) for k, v in enumerate((x, y, z))), n))
        frames.append(pts)
    words = struct.unpack_from("<%di" % nglc, d, oglc)
    tris = []
    i = 0
    while i < nglc and words[i]:
        cnt = words[i]
        i += 1
        obj = 0
        if mdx:
            obj = words[i]
            i += 1
        fan, cnt = cnt < 0, abs(cnt)
        run = []
        for k in range(cnt):
            s, t = struct.unpack_from("<ff", d, oglc + 4 * (i + 3 * k))
            run.append((s, t, words[i + 3 * k + 2]))
        i += 3 * cnt
        for k in range(cnt - 2):
            if fan:
                tris.append((run[0], run[k + 1], run[k + 2], obj))
            elif k % 2 == 0:
                tris.append((run[k], run[k + 1], run[k + 2], obj))
            else:
                tris.append((run[k + 1], run[k], run[k + 2], obj))
    ent = []
    for k in range(nent):
        v, df, kind = struct.unpack_from("<3i", d, oent + 0x8c * k)
        ent.append((v, d[odef + 0x44 * df:odef + 0x44 * (df + 1)], kind, d[oent + 0x8c * k + 12:oent + 0x8c * (k + 1)]))
    bbox = [struct.unpack_from("<6f", d, obb + 24 * k) for k in range(nobj * nf)] if mdx else []
    return {"mdx": mdx, "skins": skins, "frames": frames, "tris": tris, "emitters": ent, "bbox": bbox, "nobj": nobj, "nf": nf}


def compare(a_path, b_path):
    A, B = read_model(a_path), read_model(b_path)
    problems = []
    if A["nf"] != B["nf"]:
        problems.append("frames %d / %d" % (A["nf"], B["nf"]))
    if len(A["tris"]) != len(B["tris"]):
        problems.append("triangles %d / %d" % (len(A["tris"]), len(B["tris"])))
    worst = 0.0
    nmis = st_mis = n_mis = obj_mis = 0
    for ta, tb in zip(A["tris"], B["tris"]):
        if ta[3] != tb[3]:
            obj_mis += 1
        for va, vb in zip(ta[:3], tb[:3]):
            if (va[0], va[1]) != (vb[0], vb[1]):
                st_mis += 1
            for f in range(min(A["nf"], B["nf"])):
                pa, na = A["frames"][f][va[2]]
                pb, nb = B["frames"][f][vb[2]]
                worst = max(worst, max(abs(pa[k] - pb[k]) for k in range(3)))
                if na != nb:
                    n_mis += 1
    if st_mis:
        problems.append("%d texture coordinates differ" % st_mis)
    if obj_mis:
        problems.append("%d triangles on another sub-object" % obj_mis)
    if n_mis:
        problems.append("%d normal indices differ" % n_mis)
    em = "emitters %d / %d" % (len(A["emitters"]), len(B["emitters"]))
    em_ok = len(A["emitters"]) == len(B["emitters"]) and all(ea[1] == eb[1] and ea[2] == eb[2] and ea[3] == eb[3] and
                                                             A["frames"][0][ea[0]] == B["frames"][0][eb[0]] for ea, eb in zip(A["emitters"], B["emitters"]))
    if not em_ok:
        problems.append(em + " (or their define, frames or vertex position differ)")
    bb = max((abs(x - y) for p, q in zip(A["bbox"], B["bbox"]) for x, y in zip(p, q)), default=0.0)
    print("compare %s %s: %d frames, %d triangles in draw order; positions differ by at most %.6g units; %s; hit boxes differ by at most %.6g; skins %s / %s"
          % (os.path.basename(a_path), os.path.basename(b_path), A["nf"], len(A["tris"]), worst, em, bb, A["skins"], B["skins"]))
    for p in problems:
        print("  DIFFERS:", p)
    return worst, bb, problems


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--name", help="the model's game path (selects its mesh nodes by extras.kingpin.model); default: models/<output file name>")
    ap.add_argument("--frames", help="frame mapping file (default: the input's .frames next to it, if any)")
    ap.add_argument("--skin", action="append", default=[])
    ap.add_argument("--write-skin", action="store_true")
    ap.add_argument("--emitters")
    ap.add_argument("--compare")
    a = ap.parse_args()
    try:
        g = Gltf(a.input)
        name = a.name or a.output.replace("\\", "/")
        text = None
        fpath = a.frames or os.path.splitext(a.input)[0] + ".frames"
        if os.path.exists(fpath):
            text = open(fpath, encoding="utf-8-sig").read()
        bake(g, name, a.output, text, a.skin, a.write_skin, a.emitters, a.output.lower().endswith(".md2"))
        if a.compare:
            w, bb, probs = compare(a.compare, a.output)
            sys.exit(1 if probs else 0)
    except Fail as e:
        print("%s: %s" % (a.input, e))
        sys.exit(2)


if __name__ == "__main__":
    main()
