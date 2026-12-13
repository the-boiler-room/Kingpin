"""kp_overlay_check: check an exported map overlay (maps/NAME.overlay.glb) against the contract of moddocs/docs/environment.md (a DRAFT format).

Runs outside Blender (Python 3 + numpy). It encodes the rules the validator corpus cases (tools/validate/corpus.py, the `overlay-*` cases) encode, with the
same message wording where one exists, and the extension `lightmap_styles` proposed by kp_overlay.py (1999 lightmap style slots).

    python kp_overlay_check.py PATH/maps/pv_h.overlay.glb --game "D:\\Games\\Kingpin-recon"     # the map is read from the install (read only)
    python kp_overlay_check.py PATH/maps/pv_h.overlay.glb --bsp pv_h.bsp [--root STAGING_DIR] [--reach X0 Y0 [Z0] X1 Y1 [Z1] ...]

`--root` is the directory that holds `maps/` (default: two levels above the .glb); lightmap paths are relative to it. Exit code 0 = no error,
1 = errors (warnings do not count), 2 = the input could not be read.

Rules checked (E = error, W = warning):
  asset.extras.kingpin.map_sha256 present, 64 lowercase hex, equal to the sha256 of the BSP (when one is given); units absent or "kingpin"
  extras.kingpin keys known and typed (hide_faces, bmodel, lightmap, free, lightmap_styles); extensions: EXT_mesh_gpu_instancing refused
  hide_faces: integers, in range (0 .. faces-1), world faces only (model 0), not sky; duplicates inside a piece (W)
  materials: alphaMode BLEND refused, except on a water material (extras.kingpin.water: true or {flow: number, warp: bool}), which needs BLEND and cannot be unlit
  hide_faces naming a water or translucent face (warp, trans33, trans66): only a piece with a water material (design 25.13)
  asset.extras.kingpin.fog: "off" or {color: [r, g, b] 0..1, density: 0..1} (both)
  asset.extras.kingpin.bloom (design 26.4): an object, members optional: strength 0..4, threshold 0..1, radius 0.5..25, emissive 0..16
  drip emitters (design 25.16): extras.kingpin.drip only on a node without a mesh (the only key such a node takes), its members known and in range
      (rate 0.01..20, jitter 0..1, size 0.05..8, color [r, g, b] 0..1, alpha 0..1, streak 0..64, gravity 1..10000, fall 1..4096, splash integer 0..32,
      splash_speed 0..4, brightness 0..16, ring / lit booleans); at most 64 emitters; an overlay of emitters only (no mesh) is valid. Not checked here:
      what is below an emitter (the engine refuses one inside the map's solid or water, or with nothing below within 4096 units and no fall)
  rippled water (design 25.14): water.specular (number or [r, g, b], 0..10000) and water.ripple ({scroll: [[u, v], [u, v]] -64..64, tiling: [a, b] 0.001..1024})
      need a normalTexture; the water's normalTexture uses TEXCOORD_0, no KHR_texture_transform, scale 0..100, its image decodes and is a tangent-space normal
      map (the engine's RM_NormalMapCheck: not all grey, blue >= 128 on 99 %, lengths 1 +- 0.25 on 90 %); roughnessFactor 0..1; no KHR_lights_punctual
      light in the file: a warning (the water draws without highlights)
  lightmap <-> TEXCOORD_1 on every primitive of the node, file exists and is a Radiance .hdr whose size matches its header
  lightmap_styles (extension): list of {style, path}, at most 4, [0].path == lightmap, files exist
  extensionsRequired: refused except KHR_lights_punctual (a warning: the engine accepts it, older ones refuse; the toolkit strips it); lightmap / texture / image paths over 63 characters (MAX_QPATH) refused;
      TEXCOORD_1 inside 0..1; .hdr values above 255 refused (the loader refuses them); an all-zero lightmap page is a warning; more than 128 pages refused;
      a piece whose materials are all unlit (extras.kingpin.unlit on the material, or emission reaching 1) but that has a lightmap: a warning (the page is wasted)
  placement (not for `free` pieces, rules in kp_overlay_rules.py, shared with kp_maptools): a sample (triangle vertices + centroid) of a triangle that faces the way a hidden face of the piece faces (within ~11
      degrees) and lies over that face (within 16 units of its plane) must satisfy the rule for AT LEAST ONE such face, or lie on the own polygon of one of the piece's hidden faces (a fan of its BSP vertices, within 0.02: BSP faces are not always planar to the last 0.5 unit) (BSP faces overlap, and real maps
      have sliver and non-planar faces, so a nearest-face rule gave false errors on the neutral overlay): floors (normal.z > 0.7): |offset| <= 0.05;
      walls and ceilings: offset in [-1, 0] (never in front, at most 1 unit behind). INFERRED: the sampling, the 16-unit association radius, the
      11-degree facing test and the 0.01 float tolerance are this checker's choice (the engine's validator may differ)
  dressing (a piece without hide_faces, not free, not water; rules in kp_overlay_rules.py): within reach (height over the floor; `--reach` boxes when given:
      the checker cannot see bars, rails or clip brushes) every sample (vertices, centroid, a 4-unit barycentric grid) of a non-film part lies at most 8 units
      from the nearest BSP surface that is not a flat floor (12 in an inside corner); the jump zone warns; a sample inside the map's solid (behind a wall) is
      not measured. FLAT FILMS are exempt (the rule): a connected part (vertex positions welded at 1/64 unit) whose every triangle faces
      up (normal.z > 0.95) and whose every vertex is at most 1 unit over the one floor or water surface it rests on (BSP floor and water faces, overlay water
      pieces; footprints grown by 16 units; see kp_overlay_rules.py for how that surface is found). Judged per part, so a block with a flat top is not a film
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    import numpy as np
except ImportError:  # pragma: no cover
    sys.exit("kp_overlay_check needs numpy")

import kp_overlay_rules as R  # noqa: E402

SURF_SKY, SURF_WARP, SURF_TRANS33, SURF_TRANS66, SURF_NODRAW = 4, 8, 0x10, 0x20, 0x80
KNOWN_KEYS = {"hide_faces": list, "bmodel": int, "lightmap": str, "free": bool, "lightmap_styles": list}
FLOOR_TOL = R.FLOOR_TOL
FLOAT_TOL = 0.01
FACING_DOT = 0.98         # a triangle "faces the same way" as a hidden face within about 11 degrees


class CheckError(Exception):
    pass


# ----------------------------------------------------------------------------------------------------------------------- BSP (IBSP 38, read only)
class Bsp:
    def __init__(self, data):
        if data[:4] != b"IBSP" or struct.unpack_from("<i", data, 4)[0] != 38:
            raise CheckError("not an IBSP version 38 map")
        self.sha256 = hashlib.sha256(data).hexdigest()
        lumps = [struct.unpack_from("<ii", data, 8 + 8 * i) for i in range(19)]

        def lump(i, fmt):
            ofs, ln = lumps[i]
            sz = struct.calcsize(fmt)
            return [struct.unpack_from(fmt, data, ofs + k * sz) for k in range(ln // sz)]
        self.planes = lump(1, "<3ffi")
        self.verts = lump(2, "<3f")
        self.texinfo = lump(5, "<8fii32si")
        self.faces = lump(6, "<HhiHh4Bi")
        self.edges = lump(11, "<HH")
        self.surfedges = [s[0] for s in lump(12, "<i")]
        self.models = lump(13, "<9fiii")
        self.nodes = lump(4, "<iii3h3hHH")
        self.leafs = lump(8, "<ihh3h3hHHHH")
        self.nfaces = len(self.faces)
        m0 = self.models[0]
        self.world_first, self.world_num = m0[10], m0[11]

    def floor_index(self):
        """flat floors of the world (normal.z > 0.95, no sky / warp / translucent / nodraw): (n, 7) rows xmin ymin xmax ymax z (plane height) 0 0. Water is not the floor"""
        if getattr(self, "_floors", None) is None:
            rows = []
            for fi in range(self.world_first, self.world_first + self.world_num):
                if self.texinfo[self.faces[fi][4]][8] & (SURF_SKY | SURF_WARP | SURF_TRANS33 | SURF_TRANS66 | SURF_NODRAW):
                    continue
                n, d = self.plane(fi)
                if n[2] <= R.FLOOR_NZ:
                    continue
                p = self.polygon(fi)
                rows.append((p[:, 0].min(), p[:, 1].min(), p[:, 0].max(), p[:, 1].max(), d / n[2]))
            self._floors = np.array(rows, dtype=np.float64).reshape(-1, 5)
        return self._floors

    def height_over_floor(self, pts, window=96.0):
        """height of each point (n, 3) over the highest flat floor face below it whose footprint (grown by `window` units) contains the point's x, y. NaN when
        there is none (the caller then counts the point as within reach)"""
        fl = self.floor_index()
        out = np.full(len(pts), np.nan)
        if not len(fl):
            return out
        for i in range(0, len(pts), 4096):
            p = pts[i:i + 4096]
            ok = ((p[:, None, 0] >= fl[None, :, 0] - window) & (p[:, None, 0] <= fl[None, :, 2] + window) &
                  (p[:, None, 1] >= fl[None, :, 1] - window) & (p[:, None, 1] <= fl[None, :, 3] + window) & (fl[None, :, 4] <= p[:, None, 2] + 1.0))
            z = np.where(ok, fl[None, :, 4], -np.inf).max(axis=1)
            out[i:i + 4096] = np.where(np.isfinite(z), p[:, 2] - z, np.nan)
        return out

    def in_solid(self, pts):
        """True for each point (n, 3) that lies in a SOLID leaf of the map (inside a wall, behind its surface). All False when the map has no node tree"""
        out = np.zeros(len(pts), bool)
        if not self.nodes or not self.leafs:
            return out
        if getattr(self, "_tree", None) is None:
            pl = np.array([p[:4] for p in self.planes], dtype=np.float64)
            nd = np.array([(n[0], n[1], n[2]) for n in self.nodes], dtype=np.int64)
            self._tree = (pl, nd, np.array([l[0] for l in self.leafs], dtype=np.int64))
        pl, nd, cont = self._tree
        node = np.zeros(len(pts), np.int64)
        live = np.ones(len(pts), bool)
        leaf = np.zeros(len(pts), np.int64)
        for _ in range(4096):
            if not live.any():
                break
            i = np.nonzero(live)[0]
            n = nd[node[i]]
            pp = pl[n[:, 0]]
            side = (pts[i] * pp[:, :3]).sum(1) - pp[:, 3] < 0
            ch = np.where(side, n[:, 2], n[:, 1])
            done = ch < 0
            leaf[i[done]] = -ch[done] - 1
            live[i[done]] = False
            node[i[~done]] = ch[~done]
        return (cont[leaf] & 1).astype(bool) & ~live

    def is_sky(self, fi):
        return bool(self.texinfo[self.faces[fi][4]][8] & SURF_SKY)

    def polygon(self, fi):
        f = self.faces[fi]
        pts = []
        for k in range(f[3]):
            se = self.surfedges[f[2] + k]
            e = self.edges[abs(se)]
            pts.append(self.verts[e[0] if se >= 0 else e[1]])
        return np.array(pts, dtype=np.float64)

    def plane(self, fi):
        """(normal, d) with n . p = d on the plane, n pointing to the side the room is on (the face's normal)"""
        f = self.faces[fi]
        p = self.planes[f[0]]
        n = np.array(p[:3], dtype=np.float64)
        d = float(p[3])
        if f[1]:
            n, d = -n, -d
        return n, d


# ----------------------------------------------------------------------------------------------------------------------- glTF
def read_glb(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"glTF":
        raise CheckError("not a .glb file: " + path)
    n, kind = struct.unpack_from("<II", d, 12)
    if kind != 0x4E4F534A:
        raise CheckError("first glb chunk is not JSON")
    j = json.loads(d[20:20 + n])
    binchunk = b""
    o = 20 + n
    if o + 8 <= len(d):
        bl, bk = struct.unpack_from("<II", d, o)
        if bk == 0x004E4942:
            binchunk = d[o + 8:o + 8 + bl]
    return j, binchunk


_CT = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
_NC = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def accessor(j, binchunk, idx):
    a = j["accessors"][idx]
    code, size = _CT[a["componentType"]]
    nc = _NC[a["type"]]
    bv = j["bufferViews"][a["bufferView"]]
    stride = bv.get("byteStride", size * nc)
    base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    cnt = a["count"]
    if stride == size * nc:
        arr = np.frombuffer(binchunk, dtype=np.dtype("<" + code), count=cnt * nc, offset=base).reshape(cnt, nc)
    else:
        arr = np.array([struct.unpack_from("<%d%s" % (nc, code), binchunk, base + i * stride) for i in range(cnt)])
    return arr


def node_matrices(j):
    """world matrix of every node (glTF space)"""
    nodes = j.get("nodes", [])
    local = []
    for n in nodes:
        if "matrix" in n:
            m = np.array(n["matrix"], dtype=np.float64).reshape(4, 4).T
        else:
            t = n.get("translation", [0, 0, 0])
            q = n.get("rotation", [0, 0, 0, 1])
            s = n.get("scale", [1, 1, 1])
            x, y, z, w = q
            r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                          [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                          [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
            m = np.eye(4)
            m[:3, :3] = r * np.array(s)
            m[:3, 3] = t
        local.append(m)
    world = [None] * len(nodes)

    def walk(i, parent):
        world[i] = parent @ local[i]
        for c in nodes[i].get("children", []):
            walk(c, world[i])
    roots = set(range(len(nodes))) - {c for n in nodes for c in n.get("children", [])}
    for r in sorted(roots):
        walk(r, np.eye(4))
    return world


def to_game(p):
    """glTF (x, y, z) -> game (x, -z, y): the inverse of game (x, y, z) -> glTF (x, z, -y)"""
    return np.stack([p[:, 0], -p[:, 2], p[:, 1]], axis=1)


# ----------------------------------------------------------------------------------------------------------------------- Radiance .hdr
def read_hdr_info(data):
    """(width, height) of a Radiance RGBE file, checking the header and that the pixel data is there (flat or new-style RLE). Raises CheckError"""
    if not data.startswith(b"#?RADIANCE") and not data.startswith(b"#?RGBE"):
        raise CheckError("not a Radiance .hdr (no #?RADIANCE signature)")
    i = data.find(b"\n\n")
    if i < 0:
        raise CheckError("no end of header")
    m = re.match(rb"-Y (\d+) \+X (\d+)\n", data[i + 2:i + 40])
    if not m:
        raise CheckError("unsupported resolution line (only '-Y h +X w')")
    h, w = int(m.group(1)), int(m.group(2))
    body = data[i + 2 + m.end():]
    return w, h, body


def read_hdr(data):
    """-> float32 array h x w x 3 (rows top to bottom), flat or new-style RLE scanlines. Standard decode: m * 2^(e - 136)"""
    w, h, body = read_hdr_info(data)
    out = np.zeros((h, w, 4), np.uint8)
    pos = 0
    for y in range(h):
        if 8 <= w < 32768 and body[pos:pos + 2] == b"\x02\x02" and (body[pos + 2] & 0x80) == 0:
            if ((body[pos + 2] << 8) | body[pos + 3]) != w:
                raise CheckError("RLE scanline width mismatch")
            pos += 4
            for c in range(4):
                x = 0
                while x < w:
                    n = body[pos]
                    pos += 1
                    if n > 128:
                        n -= 128
                        out[y, x:x + n, c] = body[pos]
                        pos += 1
                    else:
                        out[y, x:x + n, c] = np.frombuffer(body, np.uint8, n, pos)
                        pos += n
                    x += n
        else:
            out[y] = np.frombuffer(body, np.uint8, w * 4, pos).reshape(w, 4)
            pos += w * 4
    e = out[..., 3].astype(np.int32)
    f = np.where(e > 0, np.ldexp(1.0, e - 136), 0.0)
    return (out[..., :3] * f[..., None]).astype(np.float32)


# ----------------------------------------------------------------------------------------------------------------------- the check
class Report:
    def __init__(self):
        self.items = []
        self.notes = []                 # information (printed as `note:`, never a finding)

    def err(self, msg):
        self.items.append(("error", msg))

    def warn(self, msg):
        self.items.append(("warning", msg))

    def info(self, msg):
        self.notes.append(msg)

    @property
    def errors(self):
        return [m for l, m in self.items if l == "error"]

    @property
    def warnings(self):
        return [m for l, m in self.items if l == "warning"]


def _is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def check_overlay(glb_path, bsp=None, root=None, reach=None):
    """-> (Report, stats dict). `bsp` is a Bsp (or None: then the map-dependent checks are skipped with a warning). `reach`: optional list of (x0, y0, x1, y1)
    boxes (game units) of the floor area the player can get to; the dressing rule then measures only points over them (the checker cannot see that bars, a
    rail or a clip brush keep the player out of a channel). None: every point is in reach by its height over the floor (the strict side)"""
    rep = Report()
    j, bin_ = read_glb(glb_path)
    stats = {"pieces": 0, "hidden_faces": 0, "triangles": 0, "lightmaps": 0}
    base = os.path.basename(glb_path)
    if root is None:
        root = os.path.dirname(os.path.dirname(os.path.abspath(glb_path)))
    mname = base[:-len(".overlay.glb")] if base.endswith(".overlay.glb") else base
    if not base.endswith(".overlay.glb"):
        rep.err("file name must be maps/NAME.overlay.glb")
    if os.path.basename(os.path.dirname(os.path.abspath(glb_path))) != "maps":
        rep.warn("the file is not in a maps/ folder")

    # asset
    ak = (j.get("asset", {}).get("extras") or {}).get("kingpin")
    if not isinstance(ak, dict):
        rep.err("asset.extras.kingpin is missing")
        ak = {}
    h = ak.get("map_sha256")
    if h is None:
        rep.err("asset.extras.kingpin.map_sha256 is missing")
    elif not isinstance(h, str) or not re.fullmatch(r"[0-9a-f]{64}", h):
        rep.err("map_sha256 must be 64 hexadecimal digits (lowercase)")
    elif bsp is not None and h != bsp.sha256:
        rep.err("map_sha256 does not match maps/%s.bsp" % mname)
    u = ak.get("units")
    if u is not None and u != "kingpin":
        rep.err('asset.extras.kingpin.units is "%s": overlay files are in Kingpin units' % u)
    if "fog" in ak:
        _check_fog(rep, ak["fog"])
    if "bloom" in ak:
        _check_bloom(rep, ak["bloom"])
    if bsp is None:
        rep.warn("no BSP given: hide ids, sky and placement are not checked")

    for ext in j.get("extensionsUsed", []):
        if ext == "EXT_mesh_gpu_instancing":
            rep.err("EXT_mesh_gpu_instancing is not accepted yet")
    for ext in j.get("extensionsRequired", []):
        if ext in R.ACCEPTED_REQUIRED:
            rep.warn("extensionsRequired lists %s: the current engine accepts it, an older one refuses the overlay (the toolkit's export strips it: Blender's exporter "
                     "writes KHR_lights_punctual as required)" % ext)
        else:
            rep.err("extensionsRequired lists %s: the engine refuses a required extension it does not support (only %s is accepted); use extensionsUsed"
                    % (ext, ", ".join(sorted(R.ACCEPTED_REQUIRED))))

    # materials
    for mi, m in enumerate(j.get("materials", [])):
        water = _check_water(rep, m)
        if water:
            _check_ripple(rep, j, bin_, m, root)
        else:
            _check_relief(rep, j, bin_, m, mi, root)
        _check_detail(rep, j, bin_, m, mi, root, water)
        if m.get("alphaMode") == "BLEND" and not water:
            rep.err("material '%s': alphaMode BLEND is not supported on an overlay (opaque or MASK; BLEND only with extras.kingpin.water)" % m.get("name", ""))
        tex = ((m.get("extras") or {}).get("kingpin") or {}).get("texture")
        if isinstance(tex, str) and len(tex) > R.MAX_QPATH:
            rep.err("material '%s': texture name is %d characters (the engine's limit is %d)" % (m.get("name", ""), len(tex), R.MAX_QPATH))
    for im in j.get("images", []):
        uri = im.get("uri")
        if isinstance(uri, str) and not uri.startswith("data:") and len(uri) > R.MAX_QPATH:
            rep.err("image '%s': path is %d characters (the engine's limit is %d)" % (uri[:24] + "...", len(uri), R.MAX_QPATH))

    world = node_matrices(j)
    face_cache = {}

    # drip emitters (design 25.16): nodes without a mesh
    ndrips = 0
    for ni, node in enumerate(j.get("nodes", [])):
        name = node.get("name", "node%d" % ni)
        ek = (node.get("extras") or {}).get("kingpin")
        if ek is None:
            continue
        if "mesh" in node:
            if isinstance(ek, dict) and "drip" in ek:
                rep.err("piece '%s': extras.kingpin.drip goes on an empty node (no mesh), not on a piece" % name)
            continue
        if not isinstance(ek, dict):
            rep.err("node '%s': extras.kingpin is not an object" % name)
            continue
        for k, v in ek.items():
            if k != "drip":
                rep.err("node '%s': unknown key extras.kingpin.%s (a node without a mesh takes only drip)" % (name, k))
            else:
                ndrips += 1
                _check_drip(rep, name, v)
    if ndrips > DRIP_MAX:
        rep.err("more than %d drip emitters" % DRIP_MAX)
    stats["drips"] = ndrips
    if not any("mesh" in n for n in j.get("nodes", [])) and not ndrips:
        rep.err("no mesh nodes (and no drip emitters)")

    def face_geom(fi):
        g = face_cache.get(fi)
        if g is None:
            n, d = bsp.plane(fi)
            poly = bsp.polygon(fi)
            g = (n, d, poly)
            face_cache[fi] = g
        return g

    dressing, water_tris = [], []
    for ni, node in enumerate(j.get("nodes", [])):
        if "mesh" not in node:
            continue
        name = node.get("name", "node%d" % ni)
        stats["pieces"] += 1
        ek = (node.get("extras") or {}).get("kingpin") or {}
        if not isinstance(ek, dict):
            rep.err("node '%s': extras.kingpin is not an object" % name)
            continue
        for k, v in ek.items():
            if k == "drip":
                continue        # reported above (design 25.16)
            if k not in KNOWN_KEYS:
                rep.err("node '%s': unknown key extras.kingpin.%s" % (name, k))
            elif not isinstance(v, KNOWN_KEYS[k]) or (k == "bmodel" and isinstance(v, bool)):
                rep.err("node '%s': extras.kingpin.%s has the wrong type" % (name, k))
        hide = ek.get("hide_faces", [])
        if not isinstance(hide, list) or not all(_is_int(x) for x in hide):
            rep.err("node '%s': hide_faces must be an array of integers" % name)
            hide = []
        if len(set(hide)) != len(hide):
            rep.warn("node '%s': hide_faces repeats an id" % name)
        hide = sorted(set(hide))
        stats["hidden_faces"] += len(hide)
        if bsp is not None:
            ok_ids = []
            for fi in hide:
                if fi < 0 or fi >= bsp.nfaces:
                    rep.err("node '%s': hidden face %d is out of range (the map has %d faces)" % (name, fi, bsp.nfaces))
                elif not (bsp.world_first <= fi < bsp.world_first + bsp.world_num):
                    rep.err("node '%s': hidden face %d is not a world face (model 0 has faces %d to %d)" % (name, fi, bsp.world_first, bsp.world_first + bsp.world_num - 1))
                elif bsp.is_sky(fi):
                    rep.err("node '%s': hidden face %d is a sky face" % (name, fi))
                elif bsp.texinfo[bsp.faces[fi][4]][8] & (SURF_WARP | SURF_TRANS33 | SURF_TRANS66) and not _node_water(j, node):
                    rep.err("node '%s': hidden face %d is water or translucent (only a piece with a water material may hide it)" % (name, fi))
                else:
                    ok_ids.append(fi)
        else:
            ok_ids = []

        # lightmap
        prims = j["meshes"][node["mesh"]]["primitives"]
        has_uv1 = [("TEXCOORD_1" in p["attributes"]) for p in prims]
        lm = ek.get("lightmap")
        if lm is not None and prims and all(_material_unlit(j, p) for p in prims):
            rep.warn("node '%s': every material of the piece is unlit (extras.kingpin.unlit or emission of 1 or more): its lightmap page is never used" % name)
        if any(has_uv1):
            bad_uv = _uv1_out_of_range(j, bin_, prims)
            if bad_uv:
                rep.err("node '%s': TEXCOORD_1 leaves the 0..1 square (%.3f .. %.3f): the lightmap is sampled outside its page" % ((name,) + bad_uv))
        if any(has_uv1) and lm is None:
            rep.err("node '%s': has TEXCOORD_1 but no extras.kingpin.lightmap" % name)
        if lm is not None:
            if not all(has_uv1):
                rep.err("node '%s': extras.kingpin.lightmap needs TEXCOORD_1" % name)
            _check_hdr(rep, root, name, lm, stats)
            stats.setdefault("pages", set()).add(lm)
        ls = ek.get("lightmap_styles")
        if ls is not None:
            if lm is None:
                rep.err("node '%s': lightmap_styles without lightmap" % name)
            if not isinstance(ls, list) or not 1 <= len(ls) <= 4 or not all(isinstance(e, dict) and set(e) == {"style", "path"} and _is_int(e["style"])
                                                                              and 0 <= e["style"] < 255 and isinstance(e["path"], str) for e in ls):
                rep.err("node '%s': lightmap_styles must be 1 to 4 entries {style (0..254), path}" % name)
            else:
                if lm is not None and ls[0]["path"] != lm:
                    rep.err("node '%s': lightmap_styles[0].path must equal lightmap" % name)
                for e in ls[1:]:
                    _check_hdr(rep, root, name, e["path"], stats)
                    stats.setdefault("pages", set()).add(e["path"])

        # placement
        if bsp is not None and _node_water(j, node):
            water_tris.append(_triangles_game(j, bin_, node, world[ni]))
        if bsp is not None and ek.get("free") is not True and not hide and not _node_water(j, node):
            dressing.append((name, _triangles_game(j, bin_, node, world[ni])))
        if bsp is None or ek.get("free") is True or not ok_ids:
            continue
        pts_tris = _triangles_game(j, bin_, node, world[ni])
        stats["triangles"] += len(pts_tris)
        _placement(rep, name, pts_tris, [(fi,) + face_geom(fi) for fi in ok_ids], bsp)
    if dressing:
        wt = np.concatenate(water_tris) if water_tris else np.zeros((0, 3, 3))
        _dressing(rep, dressing, bsp, wt, stats, reach)
    pages = stats.pop("pages", set())
    stats["pages"] = len(pages)
    if len(pages) > R.MAX_PAGES:
        rep.err("the overlay uses %d lightmap pages: the map's pages and the overlay's together may not exceed %d (share pages between pieces)" % (len(pages), R.MAX_PAGES))
    return rep, stats


DRIP_MAX = 64
# member: (lo, hi, what) as the engine words its refusal (gl_rovl.c OVL_DripKey)
DRIP_NUMS = {"rate": (0.01, 20, "drops per second"), "jitter": (0, 1, "0 = a drop every 1/rate seconds, 1 = anywhere in its interval"),
             "size": (0.05, 8, "the drop's width in units"), "alpha": (0, 1, "opacity"), "streak": (0, 64, "the drop's length in units at impact"),
             "splash_speed": (0, 4, "a factor on the splash droplets' speed"),
             "brightness": (0, 16, "with lit: a factor on the light at the landing point (a drop glints)")}


def _num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _g(x):
    """%g as C prints it"""
    return "%g" % x


def _check_drip(rep, name, d):
    """extras.kingpin.drip (design 25.16), the engine's wording"""
    if not isinstance(d, dict):
        rep.err("node '%s': extras.kingpin.drip must be an object" % name)
        return
    for k, v in d.items():
        if k in DRIP_NUMS:
            lo, hi, what = DRIP_NUMS[k]
            if not _num(v) or not lo <= v <= hi:
                rep.err("node '%s': drip.%s must be a number %s..%s (%s)" % (name, k, _g(lo), _g(hi), what))
        elif k == "gravity":
            if not _num(v) or not 1 <= v <= 10000:
                rep.err("node '%s': drip.gravity must be a number 1..10000 (units per second squared; absent: the world's sv_gravity)" % name)
        elif k == "fall":
            if not _num(v) or not 1 <= v <= 4096:
                rep.err("node '%s': drip.fall must be a number 1..4096 (units; absent: down to the first surface)" % name)
        elif k == "splash":
            if not _is_int(v) or not 0 <= v <= 32:
                rep.err("node '%s': drip.splash must be an integer 0..32 (droplets per impact)" % name)
        elif k == "color":
            if not isinstance(v, list) or len(v) != 3 or not all(_num(x) and 0 <= x <= 1 for x in v):
                rep.err("node '%s': drip.color must be an array of 3 numbers 0..1" % name)
        elif k in ("ring", "lit"):
            if not isinstance(v, bool):
                rep.err("node '%s': drip.%s must be true or false" % (name, k))
        else:
            rep.err("node '%s': unknown key extras.kingpin.drip.%s" % (name, k))


def _check_bloom(rep, b):
    """asset.extras.kingpin.bloom (design 26.4): {strength 0..4, threshold 0..1, radius 0.5..25, emissive 0..16}, every member optional (the engine's cvar fills in)"""
    if not isinstance(b, dict):
        rep.err('asset.extras.kingpin.bloom must be an object {"strength": s, "threshold": t, "radius": r} (members optional)')
        return
    rng = {"strength": (0, 4), "threshold": (0, 1), "radius": (0.5, 25), "emissive": (0, 16)}
    for k, v in b.items():
        if k not in rng:
            rep.err("unknown key asset.extras.kingpin.bloom.%s (strength, threshold, radius, emissive)" % k)
        elif not (_is_num(v) and rng[k][0] <= v <= rng[k][1]):
            rep.err("asset.extras.kingpin.bloom.%s must be a number %g..%g" % (k, rng[k][0], rng[k][1]))


def _check_fog(rep, fog):
    """asset.extras.kingpin.fog (design 25.13): "off", or {color: [r, g, b] 0..1, density: 0..1}, both members"""
    usage = 'asset.extras.kingpin.fog must be "off" or {"color": [r, g, b], "density": d}'
    if isinstance(fog, str):
        if fog != "off":
            rep.err(usage)
        return
    if not isinstance(fog, dict):
        rep.err(usage)
        return
    for k in fog:
        if k not in ("color", "density"):
            rep.err("unknown key asset.extras.kingpin.fog.%s" % k)
    c, d = fog.get("color"), fog.get("density")
    if c is None or d is None:
        rep.err('asset.extras.kingpin.fog needs both color and density (or the value "off")')
    if c is not None and not (isinstance(c, list) and len(c) == 3 and all(_is_num(x) and 0 <= x <= 1 for x in c)):
        rep.err("asset.extras.kingpin.fog.color must be an array of 3 numbers 0..1")
    if d is not None and not (_is_num(d) and 0 <= d <= 1):
        rep.err("asset.extras.kingpin.fog.density must be a number 0..1 (per unit of distance; pv_h's own is 0.001)")


def _is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _check_water(rep, m):
    """extras.kingpin.water on a material (design 25.13): true or {flow, warp}; needs alphaMode BLEND; not unlit. -> True when the material is water"""
    w = ((m.get("extras") or {}).get("kingpin") or {}).get("water")
    nm = m.get("name", "")
    if w is None or w is False:
        return False
    if isinstance(w, dict):
        for k, v in w.items():
            if k == "flow":
                if not (_is_num(v) and -4096 <= v <= 4096):
                    rep.err("material '%s': water.flow is not a number -4096..4096 (texels per second)" % nm)
            elif k == "warp":
                if not isinstance(v, bool):
                    rep.err("material '%s': water.warp is not a boolean" % nm)
            elif k in ("specular", "ripple"):
                pass                                    # design 25.14: _check_ripple
            else:
                rep.err("material '%s': unknown key extras.kingpin.water.%s" % (nm, k))
    elif w is not True:
        rep.err("material '%s': water is not true or an object {flow, warp}" % nm)
        return False
    if m.get("alphaMode") != "BLEND":
        rep.err("material '%s': extras.kingpin.water needs alphaMode BLEND (its opacity is the baseColorFactor alpha)" % nm)
    if _mat_unlit(m):
        rep.err("material '%s': water is lit by the piece's lightmap; it cannot be unlit or emissive" % nm)
    return True


def _check_ripple(rep, j, bin_, m, root):
    """rippled water (design 25.14): normalTexture on a water material + extras.kingpin.water.specular / ripple; the engine's rules and wording"""
    nm = m.get("name", "")
    w = ((m.get("extras") or {}).get("kingpin") or {}).get("water")
    w = w if isinstance(w, dict) else {}
    nt = m.get("normalTexture")
    if "specular" in w:
        v = w["specular"]
        if not ((_is_num(v) and 0 <= v <= 10000) or (isinstance(v, list) and len(v) == 3 and all(_is_num(x) and 0 <= x <= 10000 for x in v))):
            rep.err("material '%s': water.specular is not a number or [r, g, b] 0..10000" % nm)
    if "ripple" in w:
        r = w["ripple"]
        if not isinstance(r, dict):
            rep.err("material '%s': water.ripple is not an object {scroll, tiling}" % nm)
        else:
            for k, v in r.items():
                if k == "scroll":
                    if not (isinstance(v, list) and len(v) == 2 and all(isinstance(e, list) and len(e) == 2 and all(_is_num(x) and -64 <= x <= 64 for x in e) for e in v)):
                        rep.err("material '%s': water.ripple.scroll is not [[u, v], [u, v]] (TEXCOORD_0 units per second, -64..64)" % nm)
                elif k == "tiling":
                    if not (isinstance(v, list) and len(v) == 2 and all(_is_num(x) and 0.001 <= x <= 1024 for x in v)):
                        rep.err("material '%s': water.ripple.tiling is not [a, b] (repeats per TEXCOORD_0 unit, 0.001..1024)" % nm)
                else:
                    rep.err("material '%s': unknown key extras.kingpin.water.ripple.%s" % (nm, k))
    if nt is None:
        for k in ("specular", "ripple"):
            if k in w:
                rep.err("material '%s': water.%s needs a normalTexture on the material (the highlights are drawn on its ripples)" % (nm, k))
                break
        return
    if not isinstance(nt, dict) or not _is_int(nt.get("index")):
        rep.err("material '%s': normalTexture has no image" % nm)
        return
    if nt.get("texCoord", 0) != 0:
        rep.err("material '%s': the normal texture uses TEXCOORD_%s (it must use TEXCOORD_0)" % (nm, nt.get("texCoord")))
    if "KHR_texture_transform" in (nt.get("extensions") or {}):
        rep.err("material '%s': KHR_texture_transform on a water normalTexture is not supported (use extras.kingpin.water.ripple.tiling)" % nm)
    sc = nt.get("scale", 1.0)
    if not (_is_num(sc) and 0 <= sc <= 100):
        rep.err("material '%s': normalTexture.scale %s is not 0..100" % (nm, sc))
    rf = (m.get("pbrMetallicRoughness") or {}).get("roughnessFactor", 1.0)
    if not (_is_num(rf) and 0 <= rf <= 1):
        rep.err("material '%s': roughnessFactor %s is outside 0..1" % (nm, rf))
    if not (j.get("extensions") or {}).get("KHR_lights_punctual", {}).get("lights") or not any("KHR_lights_punctual" in (n.get("extensions") or {}) for n in j.get("nodes", [])):
        rep.warn("material '%s': rippled water but the overlay has no KHR_lights_punctual light: the water draws without highlights" % nm)
    # the image: embedded or a file beside the overlay; content as the engine checks it
    tex = (j.get("textures") or [])
    img = tex[nt["index"]].get("source") if nt["index"] < len(tex) else None
    ims = j.get("images") or []
    if not _is_int(img) or img >= len(ims):
        rep.err("material '%s': normalTexture has no image" % nm)
        return
    im = ims[img]
    data = None
    if "bufferView" in im:
        bv = j["bufferViews"][im["bufferView"]]
        data = bytes(bin_[bv.get("byteOffset", 0):bv.get("byteOffset", 0) + bv["byteLength"]])
    elif isinstance(im.get("uri"), str) and not im["uri"].startswith("data:"):
        p = os.path.join(root, "maps", im["uri"])
        if not os.path.isfile(p):
            rep.err("material '%s': normal texture maps/%s does not exist" % (nm, im["uri"]))
            return
        data = open(p, "rb").read()
    else:
        rep.err("material '%s': the normal texture's image is neither embedded nor a file beside the overlay" % nm)
        return
    px = _png_rgba(data)
    if px is None:
        rep.warn("material '%s': the normal texture is not an 8-bit PNG this checker reads: its content is not checked (the engine checks it at load)" % nm)
        return
    msg = _normal_map_problem(px)
    if msg:
        rep.err("material '%s': normal texture: %s" % (nm, msg))


def _relief_image(rep, j, bin_, nm, idx, root):
    """the bytes of a normalTexture's image (embedded or beside the overlay), or None after an error"""
    tex = (j.get("textures") or [])
    img = tex[idx].get("source") if idx < len(tex) else None
    ims = j.get("images") or []
    if not _is_int(img) or img >= len(ims):
        rep.err("material '%s': normalTexture has no image" % nm)
        return None
    im = ims[img]
    if "bufferView" in im:
        bv = j["bufferViews"][im["bufferView"]]
        return bytes(bin_[bv.get("byteOffset", 0):bv.get("byteOffset", 0) + bv["byteLength"]])
    if isinstance(im.get("uri"), str) and not im["uri"].startswith("data:"):
        p = os.path.join(root, "maps", im["uri"])
        if not os.path.isfile(p):
            rep.err("material '%s': normal texture maps/%s does not exist" % (nm, im["uri"]))
            return None
        return open(p, "rb").read()
    rep.err("material '%s': the normal texture's image is neither embedded nor a file beside the overlay" % nm)
    return None


def _decode_png(data):
    """PIL when it is there (fast; Blender's Python has none), else the small reader below (8-bit PNG)"""
    try:
        from PIL import Image
        import io
        return np.asarray(Image.open(io.BytesIO(data)).convert("RGBA"))
    except ImportError:
        return _png_rgba(data)
    except Exception:
        return None


def _green_problem(px):
    """the engine's RM_NormalMapGreen (gl_rmprops.c, design 25.17): a map read with +Y up must be a gradient field (no curl); DirectX green has curl"""
    h, w = px.shape[:2]
    if w < 8 or h < 8:
        return None
    step = 1
    while (w // step) * (h // step) > 4.0e6:
        step += 1
    v = px[..., :3].astype(np.float32) / np.float32(255.0) * 2 - 1
    z = np.maximum(v[..., 2], 0.1)
    p, q = v[..., 0] / z, v[..., 1] / z
    dpdy = (-0.5 * (np.roll(p, -1, 0) - np.roll(p, 1, 0)))[::step, ::step]
    dqdx = (0.5 * (np.roll(q, -1, 1) - np.roll(q, 1, 1)))[::step, ::step]
    n = dpdy.size
    ec = float(((dpdy - dqdx) ** 2).sum())
    ea = float(((dpdy + dqdx) ** 2).sum())
    if (ec + ea) / n < 1e-5 or not ec > 2 * ea:
        return None
    return ("the map's slopes are not a height field read with +Y up but are one read with -Y up (curl %.2g against %.2g): "
            "DirectX convention (green down)? Flip the green channel (OpenGL / +Y up, as glTF specifies)" % (ec / n, ea / n))


def _check_relief(rep, j, bin_, m, mi, root):
    """relief (design 25.17): a normalTexture on an opaque or MASK lit material + extras.kingpin.relief {direct, specular}; the engine's rules and wording"""
    nm = m.get("name", "")
    r = ((m.get("extras") or {}).get("kingpin") or {}).get("relief")
    nt = m.get("normalTexture")
    if r is not None:
        if not isinstance(r, dict):
            rep.err("material '%s': relief is not an object {direct, specular}" % nm)
        else:
            for k, v in r.items():
                if k == "direct":
                    if not (_is_num(v) and 0 <= v <= 4):
                        rep.err("material '%s': relief.direct is not a number 0..4 (the share of the lightmap that is the lamps' direct light)" % nm)
                elif k == "specular":
                    if not ((_is_num(v) and 0 <= v <= 10000) or (isinstance(v, list) and len(v) == 3 and all(_is_num(x) and 0 <= x <= 10000 for x in v))):
                        rep.err("material '%s': relief.specular is not a number or [r, g, b] 0..10000" % nm)
                else:
                    rep.err("material '%s': unknown key extras.kingpin.relief.%s" % (nm, k))
    if nt is not None and _mat_unlit(m):
        rep.warn("material '%s': a normal map on an unlit material is not applied" % nm)
        nt = None
    if nt is None:
        det = ((m.get("extras") or {}).get("kingpin") or {}).get("detail")
        if r is not None and not (isinstance(det, dict) and det.get("normal") is not None and not _mat_unlit(m)):
            if isinstance(det, dict) and not _mat_unlit(m):
                rep.err("material '%s': extras.kingpin.relief needs a normalTexture or a detail.normal on the material" % nm)
            else:
                rep.err("material '%s': extras.kingpin.relief needs a normalTexture on the material (an opaque or MASK lit material, not water)" % nm)
        return
    if not isinstance(nt, dict) or not _is_int(nt.get("index")):
        rep.err("material '%s': normalTexture has no image" % nm)
        return
    if nt.get("texCoord", 0) != 0:
        rep.err("material '%s': the normal texture uses TEXCOORD_%s (it must use TEXCOORD_0, the base colour's)" % (nm, nt.get("texCoord")))
    if "KHR_texture_transform" in (nt.get("extensions") or {}):
        rep.err("material '%s': KHR_texture_transform on a normalTexture is not supported (put the tiling into TEXCOORD_0, as for the base colour)" % nm)
    sc = nt.get("scale", 1.0)
    if not (_is_num(sc) and 0 <= sc <= 10):
        rep.err("material '%s': normalTexture.scale %s is not 0..10" % (nm, sc))
    rf = (m.get("pbrMetallicRoughness") or {}).get("roughnessFactor", 1.0)
    if not (_is_num(rf) and 0 <= rf <= 1):
        rep.err("material '%s': roughnessFactor %s is outside 0..1" % (nm, rf))
    if not (j.get("extensions") or {}).get("KHR_lights_punctual", {}).get("lights") or not any("KHR_lights_punctual" in (n.get("extensions") or {}) for n in j.get("nodes", [])):
        rep.warn("material '%s': a normal map but the overlay has no KHR_lights_punctual light: the relief is not drawn (it is lit by the lamps)" % nm)
    if (m.get("pbrMetallicRoughness") or {}).get("metallicRoughnessTexture") or m.get("occlusionTexture"):
        rep.warn("material '%s': metallicRoughnessTexture and occlusionTexture are not applied to overlay relief" % nm)
    _relief_tangents(rep, j, bin_, mi, nm)
    data = _relief_image(rep, j, bin_, nm, nt["index"], root)
    if data is None:
        return
    px = _decode_png(data)
    if px is None:
        rep.warn("material '%s': the normal texture is not a PNG this checker reads: its content is not checked (the engine checks it at load)" % nm)
        return
    msg = _normal_map_problem(px) or _green_problem(px)
    if msg:
        rep.err("material '%s': normal texture: %s" % (nm, msg))
    elif max(px.shape[:2]) > 2048:
        rep.warn("material '%s': the normal texture is %dx%d: the engine uploads relief maps at most 2048 on a side (r_overlay_reliefmax; memory of the "
                 "32-bit engine): ship it at 2048" % (nm, px.shape[1], px.shape[0]))


def _texinfo_image(rep, j, bin_, nm, key, ti, root):
    """the bytes of the image of a glTF textureInfo {"index": n} named `key` in extras.kingpin.detail, or None after an error"""
    tex = j.get("textures") or []
    if not (_is_int(ti) and 0 <= ti < len(tex)):
        rep.err("material '%s': detail.%s.index is not a texture of the file (0..%d)" % (nm, key, len(tex) - 1))
        return None
    img = tex[ti].get("source")
    ims = j.get("images") or []
    if not _is_int(img) or img >= len(ims):
        rep.err("material '%s': detail.%s: texture %d has no image" % (nm, key, ti))
        return None
    im = ims[img]
    what = "detail texture" if key == "texture" else "detail normal texture"
    if "bufferView" in im:
        bv = j["bufferViews"][im["bufferView"]]
        return bytes(bin_[bv.get("byteOffset", 0):bv.get("byteOffset", 0) + bv["byteLength"]])
    if isinstance(im.get("uri"), str) and not im["uri"].startswith("data:"):
        p = os.path.join(root, "maps", im["uri"])
        if not os.path.isfile(p):
            rep.err("material '%s': %s maps/%s does not exist" % (nm, what, im["uri"]))
            return None
        return open(p, "rb").read()
    rep.err("material '%s': the %s's image is neither embedded nor a file beside the overlay" % (nm, what))
    return None


def _check_detail(rep, j, bin_, m, mi, root, water):
    """detail (design 25.20): extras.kingpin.detail {texture, normal, tiling, strength, fade} on a lit opaque or MASK material; the engine's rules
    and wording (gl_rovl.c OVL_Materials, OVL_DetailColour, OVL_RMap)"""
    nm = m.get("name", "")
    d = ((m.get("extras") or {}).get("kingpin") or {}).get("detail")
    if d is None:
        return
    if not isinstance(d, dict):
        rep.err("material '%s': detail is not an object {texture, normal, tiling, strength, fade}" % nm)
        return
    ok = True
    for k, v in d.items():
        if k in ("texture", "normal"):
            if not isinstance(v, dict):
                rep.err("material '%s': detail.%s is not an object {\"index\": n%s} (a glTF textureInfo)" % (nm, k, ", \"scale\": s" if k == "normal" else ""))
                ok = False
                continue
            for tk, tv in v.items():
                if tk == "index":
                    pass
                elif k == "normal" and tk == "scale":
                    if not (_is_num(tv) and 0 <= tv <= 10):
                        rep.err("material '%s': detail.normal.scale is not a number 0..10" % nm)
                        ok = False
                else:
                    rep.err("material '%s': unknown key extras.kingpin.detail.%s.%s" % (nm, k, tk))
                    ok = False
            if "index" not in v:
                rep.err("material '%s': detail.%s has no index" % (nm, k))
                ok = False
        elif k == "tiling":
            if not ((_is_num(v) and 0.01 <= v <= 4096) or (isinstance(v, list) and len(v) == 2 and all(_is_num(x) and 0.01 <= x <= 4096 for x in v))):
                rep.err("material '%s': detail.tiling is not a number or [s, t] 0.01..4096 (repeats per TEXCOORD_0 unit)" % nm)
                ok = False
        elif k == "strength":
            if not ((_is_num(v) and 0 <= v <= 4) or (isinstance(v, list) and len(v) == 2 and all(_is_num(x) and 0 <= x <= 4 for x in v))):
                rep.err("material '%s': detail.strength is not a number or [colour, normal] 0..4" % nm)
                ok = False
        elif k == "fade":
            if not (isinstance(v, list) and len(v) == 2 and all(_is_num(x) and 0 <= x <= 65536 for x in v) and v[0] < v[1]):
                rep.err("material '%s': detail.fade is not [start, end] with 0 <= start < end <= 65536 (game units from the eye)" % nm)
                ok = False
        else:
            rep.err("material '%s': unknown key extras.kingpin.detail.%s" % (nm, k))
            ok = False
    if not ok:
        return
    if "texture" not in d and "normal" not in d:
        rep.err("material '%s': detail needs a texture or a normal (or both)" % nm)
        return
    if water or _mat_unlit(m):
        rep.err("material '%s': extras.kingpin.detail is for lit opaque or MASK materials (not water, not unlit or emissive)" % nm)
        return
    if "texture" in d:
        data = _texinfo_image(rep, j, bin_, nm, "texture", d["texture"]["index"], root)
        px = _decode_png(data) if data is not None else None
        if data is not None and px is None:
            rep.warn("material '%s': the detail texture is not a PNG this checker reads: its content is not checked (the engine checks it at load)" % nm)
        elif px is not None:
            mean = px[..., :3].reshape(-1, 3).astype(np.float64).mean(0) / 255.0
            for c, name in enumerate(("red", "green", "blue")):
                if not 0.35 <= mean[c] <= 0.65:
                    rep.err("material '%s': detail texture: the mean of its %s channel is %.2f; a detail texture modulates the surface and must be "
                            "centred on mid-grey (every channel's mean 0.35..0.65, 0.5 ideal): a base colour or a normal map?" % (nm, name, mean[c]))
                    break
            if max(px.shape[:2]) > 2048:
                rep.warn("material '%s': the detail texture is %dx%d: the engine uploads it at most 2048 on a side (r_overlay_reliefmax); a detail tile "
                         "of 512 or 1024 is enough" % (nm, px.shape[1], px.shape[0]))
    if "normal" in d:
        data = _texinfo_image(rep, j, bin_, nm, "normal", d["normal"]["index"], root)
        px = _decode_png(data) if data is not None else None
        if data is not None and px is None:
            rep.warn("material '%s': the detail normal texture is not a PNG this checker reads: its content is not checked (the engine checks it at load)" % nm)
        elif px is not None:
            msg = _normal_map_problem(px) or _green_problem(px)
            if msg:
                rep.err("material '%s': detail normal texture: %s" % (nm, msg))
        if not (j.get("extensions") or {}).get("KHR_lights_punctual", {}).get("lights") or not any("KHR_lights_punctual" in (n.get("extensions") or {}) for n in j.get("nodes", [])):
            rep.warn("material '%s': a detail normal map but the overlay has no KHR_lights_punctual light: the detail relief is not drawn (it is lit by the lamps)" % nm)
    if m.get("normalTexture") is None:
        _relief_tangents(rep, j, bin_, mi, nm)
    fade = d.get("fade", [96, 256])
    tl = d.get("tiling", 1)
    tl = tl if isinstance(tl, list) else [tl, tl]
    size = _uv_units(j, bin_, mi)
    if size:
        # the detail tile's size on the wall (game units per repeat), from the median of the material's TEXCOORD_0 density
        rep.info("material '%s': the detail tile spans about %.1f x %.1f units on the surface; it fades out from %g to %g units"
                 % (nm, size[0] / tl[0], size[1] / tl[1], fade[0], fade[1]))


def _uv_units(j, bin_, mi):
    """the median game units per TEXCOORD_0 unit along s and t of the triangles of material mi (None: no triangles with UV area)"""
    su, sv = [], []
    for mesh in j.get("meshes", []):
        for p in mesh.get("primitives", []):
            if p.get("material") != mi or "TEXCOORD_0" not in p["attributes"]:
                continue
            at = p["attributes"]
            idx = accessor(j, bin_, p["indices"]).reshape(-1).astype(np.int64) if "indices" in p else np.arange(j["accessors"][at["POSITION"]]["count"])
            tri = idx[:len(idx) // 3 * 3].reshape(-1, 3)
            pos = accessor(j, bin_, at["POSITION"]).astype(np.float64)[tri]
            uv = accessor(j, bin_, at["TEXCOORD_0"]).astype(np.float64)[tri]
            e1, e2 = pos[:, 1] - pos[:, 0], pos[:, 2] - pos[:, 0]
            d1, d2 = uv[:, 1] - uv[:, 0], uv[:, 2] - uv[:, 0]
            det = d1[:, 0] * d2[:, 1] - d2[:, 0] * d1[:, 1]
            ok = np.abs(det) > 1e-12
            if not ok.any():
                continue
            # dP/ds and dP/dt: the world length of one TEXCOORD_0 unit along s and t
            dps = (e1[ok] * d2[ok, 1:2] - e2[ok] * d1[ok, 1:2]) / det[ok, None]
            dpt = (e2[ok] * d1[ok, 0:1] - e1[ok] * d2[ok, 0:1]) / det[ok, None]
            su.append(np.linalg.norm(dps, axis=1))
            sv.append(np.linalg.norm(dpt, axis=1))
    if not su:
        return None
    return float(np.median(np.concatenate(su))), float(np.median(np.concatenate(sv)))


def _relief_tangents(rep, j, bin_, mi, nm):
    """the TANGENT rules of the primitives that use material mi (as gl_rovl.c OVL_PrimFrames, the models' rules), and the triangles whose tangent
    space is undefined (area but no TEXCOORD_0 area): the engine draws them without relief (a warning with the count)"""
    nbad = 0
    for mesh in j.get("meshes", []):
        for p in mesh.get("primitives", []):
            if p.get("material") != mi:
                continue
            at = p["attributes"]
            if "TEXCOORD_0" not in at:
                continue                                  # the engine: a primitive without TEXCOORD_0 is refused already
            idx = accessor(j, bin_, p["indices"]).reshape(-1).astype(np.int64) if "indices" in p else np.arange(j["accessors"][at["POSITION"]]["count"])
            tri = idx[:len(idx) // 3 * 3].reshape(-1, 3)
            if "TANGENT" in at:
                a = j["accessors"][at["TANGENT"]]
                if a.get("type") != "VEC4" or a.get("componentType") != 5126 or a.get("normalized"):
                    rep.err("material '%s': TANGENT is not VEC4 float" % nm)
                    continue
                t = accessor(j, bin_, at["TANGENT"]).astype(np.float64)
                ln = np.sqrt((t[:, :3] ** 2).sum(-1))
                bad = np.nonzero(~((ln >= 0.99) & (ln <= 1.01)) | ((t[:, 3] != 1) & (t[:, 3] != -1)))[0]
                if len(bad):
                    rep.err("material '%s': TANGENT of vertex %d has an xyz length of %g and w = %g (1 +- 0.01 and +-1 are required)" % (nm, bad[0], ln[bad[0]], t[bad[0], 3]))
                    continue
                w = t[tri, 3]
                mixed = np.nonzero((w[:, 0] != w[:, 1]) | (w[:, 0] != w[:, 2]))[0]
                if len(mixed):
                    rep.err("material '%s': TANGENT: the corners of triangle %d have different handedness (w); glTF leaves its tangent space undefined" % (nm, mixed[0]))
                continue
            pos = accessor(j, bin_, at["POSITION"]).astype(np.float64)[tri]
            uv = accessor(j, bin_, at["TEXCOORD_0"]).astype(np.float64)[tri]
            area = np.linalg.norm(np.cross(pos[:, 1] - pos[:, 0], pos[:, 2] - pos[:, 0]), axis=-1)
            ua = (uv[:, 1, 0] - uv[:, 0, 0]) * (uv[:, 2, 1] - uv[:, 0, 1]) - (uv[:, 2, 0] - uv[:, 0, 0]) * (uv[:, 1, 1] - uv[:, 0, 1])
            nbad += int(np.count_nonzero((area > 1e-6) & (np.abs(ua) < 1e-14)))
    if nbad:
        rep.warn("material '%s': %d triangles have no TEXCOORD_0 area (their texture is a line and their tangent space undefined): they draw without relief" % (nm, nbad))


def _png_rgba(data):
    """an 8-bit, non-interlaced PNG (grey, grey+alpha, RGB, RGBA) -> (h, w, 4) uint8 array, else None"""
    import zlib
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    pos, idat, hdr = 8, b"", None
    while pos + 8 <= len(data):
        ln, typ = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            hdr = struct.unpack(">IIBBBBB", body)
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
        pos += 12 + ln
    if not hdr:
        return None
    w, h, depth, ctype, _c, _f, inter = hdr
    ch = {0: 1, 2: 3, 4: 2, 6: 4}.get(ctype)
    if depth != 8 or ch is None or inter != 0:
        return None
    raw = np.frombuffer(zlib.decompress(idat), np.uint8)
    stride = w * ch
    out = np.zeros((h, stride), np.int32)
    prev = np.zeros(stride, np.int32)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)].astype(np.int32)
        cur = np.zeros(stride, np.int32)
        if f == 0:
            cur = line
        elif f == 2:
            cur = (line + prev) & 255
        elif f in (1, 3, 4):
            for x in range(stride):
                a = cur[x - ch] if x >= ch else 0
                b = prev[x]
                c = prev[x - ch] if x >= ch else 0
                if f == 1:
                    p = a
                elif f == 3:
                    p = (a + b) >> 1
                else:
                    pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                    p = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                cur[x] = (line[x] + p) & 255
        else:
            return None
        out[y] = cur
        prev = cur
    px = out.reshape(h, w, ch).astype(np.uint8)
    if ch == 1:
        px = np.concatenate([px, px, px, np.full_like(px, 255)], -1)
    elif ch == 2:
        px = np.concatenate([px[..., :1]] * 3 + [px[..., 1:]], -1)
    elif ch == 3:
        px = np.concatenate([px, np.full_like(px[..., :1], 255)], -1)
    return px


def _normal_map_problem(px):
    """the engine's RM_NormalMapCheck (gl_rmprops.c) on an (h, w, 4) uint8 array: a message, or None"""
    p = px.reshape(-1, 4).astype(np.float64)
    n = len(p)
    if n == 0:
        return None
    v = p[:, :3] / 255.0 * 2 - 1
    ln = np.sqrt((v ** 2).sum(-1))
    grey = np.count_nonzero((px[..., 0] == px[..., 1]) & (px[..., 1] == px[..., 2]))
    lowb = np.count_nonzero(px[..., 2] < 128)
    far = np.count_nonzero((ln < 0.75) | (ln > 1.25))
    if grey == n:
        return "every texel is grey (R = G = B): a height map, not a tangent-space normal map (bake a normal map, OpenGL / +Y)"
    if lowb * 100.0 > n:
        return "%.1f %% of the texels have blue below 128 (the limit is 1 %%): not a tangent-space normal map" % (lowb * 100.0 / n)
    if far * 10.0 > n:
        return ("%.1f %% of the texels are vectors whose length is outside 1 +- 0.25 (the limit is 10 %%): an sRGB-converted or two-channel map? "
                "(save the normal map as linear data, RGB)" % (far * 100.0 / n))
    return None


def _node_water(j, node):
    """a piece with a water material on one of its primitives (it may hide water and translucent faces)"""
    mats = j.get("materials", [])
    for p in j["meshes"][node["mesh"]]["primitives"]:
        if "material" in p and ((mats[p["material"]].get("extras") or {}).get("kingpin") or {}).get("water") not in (None, False):
            return True
    return False


def _mat_unlit(m):
    if ((m.get("extras") or {}).get("kingpin") or {}).get("unlit") is True:
        return True
    st = ((m.get("extensions") or {}).get("KHR_materials_emissive_strength") or {}).get("emissiveStrength", 1.0)
    return max(m.get("emissiveFactor", [0, 0, 0])) * st >= 1.0 - 1e-6


def _material_unlit(j, prim):
    """the engine draws this primitive without a lightmap: extras.kingpin.unlit, or emission (emissiveFactor x KHR_materials_emissive_strength) reaching 1 in a channel"""
    if "material" not in prim:
        return False
    m = j["materials"][prim["material"]]
    if ((m.get("extras") or {}).get("kingpin") or {}).get("unlit") is True:
        return True
    st = ((m.get("extensions") or {}).get("KHR_materials_emissive_strength") or {}).get("emissiveStrength", 1.0)
    return max(m.get("emissiveFactor", [0, 0, 0])) * st >= 1.0 - 1e-6


def _uv1_out_of_range(j, bin_, prims, tol=1e-3):
    """(min, max) of TEXCOORD_1 over the primitives when it leaves 0..1, else None"""
    lo, hi = 0.0, 1.0
    for p in prims:
        if "TEXCOORD_1" in p["attributes"]:
            a = accessor(j, bin_, p["attributes"]["TEXCOORD_1"])
            if len(a):
                lo, hi = min(lo, float(a.min())), max(hi, float(a.max()))
    return (lo, hi) if lo < -tol or hi > 1.0 + tol else None


def _check_hdr(rep, root, name, rel, stats):
    if len(rel) > R.MAX_QPATH:
        rep.err("node '%s': lightmap path is %d characters (the engine's limit is %d: shorten the piece name): %s" % (name, len(rel), R.MAX_QPATH, rel))
        return
    p = os.path.join(root, *rel.split("/"))
    if not os.path.isfile(p):
        rep.err("node '%s': lightmap %s does not exist" % (name, rel))
        return
    if not rel.lower().endswith(".hdr"):
        rep.err("node '%s': lightmap %s is not a .hdr" % (name, rel))
        return
    with open(p, "rb") as f:
        data = f.read()
    try:
        w, h, body = read_hdr_info(data)
        px = read_hdr(data)
    except (CheckError, IndexError, ValueError) as e:
        rep.err("node '%s': lightmap %s: %s" % (name, rel, e))
        return
    mx = float(px.max()) if px.size else 0.0
    if mx > R.LM_MAX_VALUE + 1e-3:
        rep.err("node '%s': lightmap %s has a value of %.2f: the engine refuses values above %d (clip or lower the light power)" % (name, rel, mx, R.LM_MAX_VALUE))
    elif mx <= 0.0:
        rep.warn("node '%s': lightmap %s is all black (every texel 0): the piece will draw black. Bake problem? (missing light, image not on disk, enclosed light)" % (name, rel))
    stats["lightmaps"] += 1
    stats.setdefault("lm_max", {})[rel] = mx


def _triangles_game(j, bin_, node, wm):
    """(T, 3, 3) array of the node's triangles in game coordinates"""
    out = []
    for p in j["meshes"][node["mesh"]]["primitives"]:
        pos = accessor(j, bin_, p["attributes"]["POSITION"]).astype(np.float64)
        pos = pos @ wm[:3, :3].T + wm[:3, 3]
        pos = to_game(pos)
        if "indices" in p:
            idx = accessor(j, bin_, p["indices"]).reshape(-1)
        else:
            idx = np.arange(len(pos))
        mode = p.get("mode", 4)
        if mode != 4:
            continue
        out.append(pos[idx.reshape(-1, 3)])
    return np.concatenate(out) if out else np.zeros((0, 3, 3))


def _placement(rep, name, tris, faces, bsp):
    """A sample (a triangle vertex or centroid) belongs to the hidden faces it lies over (same facing, inside the polygon, up to ASSOC_BEHIND behind and ASSOC_FRONT
    in front of its plane). It is fine when ANY of them accepts it (BSP faces overlap and have slivers; a trim triangle over no hidden face is not checked).
    The rule (kp_overlay_rules): a flat floor (hidden face normal.z > 0.95) exactly on the plane; anything else within reach (up to 80 u over the floor) in
    [-8, +0.5]; the jump zone (80..126) only warns; above that free. Otherwise the face with the smallest offset is blamed."""
    if len(tris) == 0:
        return
    nrm = np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0])
    ln = np.linalg.norm(nrm, axis=1)
    e2 = np.maximum.reduce([((tris[:, 1] - tris[:, 0]) ** 2).sum(1), ((tris[:, 2] - tris[:, 1]) ** 2).sum(1), ((tris[:, 0] - tris[:, 2]) ** 2).sum(1)])
    keep = (ln > 1e-2) & (ln > 2e-3 * e2)          # skip slivers (collinear points of a fan: their normal is float noise)
    tris, nrm, ln = tris[keep], nrm[keep], ln[keep]
    nrm = nrm / ln[:, None]
    samples = np.concatenate([tris, tris.mean(axis=1, keepdims=True)], axis=1)     # T x 4 x 3
    shape = samples.shape[:2]
    zrel = bsp.height_over_floor(samples.reshape(-1, 3)).reshape(shape)
    zone_free = np.nan_to_num(zrel, nan=0.0) > R.JUMP_Z
    zone_jump = (np.nan_to_num(zrel, nan=0.0) > R.REACH_Z) & ~zone_free
    has_cand = np.zeros(shape, bool)
    ok_any = np.zeros(shape, bool)
    jump_any = np.zeros(shape, bool)
    best_abs = np.full(shape, np.inf)
    best_off = np.zeros(shape)
    best_face = np.full(shape, -1)
    for fi, n, d, poly in faces:
        same = nrm @ n > FACING_DOT
        if not same.any():
            continue
        t_idx = np.nonzero(same)[0]
        pts = samples[t_idx]
        s = pts @ n - d
        cand = (s >= -R.ASSOC_BEHIND) & (s <= R.ASSOC_FRONT) & _in_polygon(pts.reshape(-1, 3), n, poly, 1.0).reshape(pts.shape[:2])
        has_cand[t_idx] |= cand
        if R.is_floor_normal(n[2]):
            good = np.abs(s) <= R.FLOOR_TOL + 1e-9
            acc = cand & good
            jmp = np.zeros_like(cand)
        else:
            good = (s >= -R.MAX_BEHIND - 1e-6) & (s <= R.FRONT_TOL + 1e-6)
            acc = cand & (good | zone_free[t_idx])
            jmp = cand & ~acc & zone_jump[t_idx]
        rest = cand & ~acc & ~jmp
        if rest.any():          # a sample on the face's own polygon (a fan of the BSP vertices) is as good as the BSP itself, whatever its plane says
            acc |= rest & _on_polygon(pts.reshape(-1, 3), poly).reshape(pts.shape[:2])
        ok_any[t_idx] |= acc
        jump_any[t_idx] |= jmp
        better = cand & (np.abs(s) < best_abs[t_idx])
        best_abs[t_idx] = np.where(better, np.abs(s), best_abs[t_idx])
        best_off[t_idx] = np.where(better, s, best_off[t_idx])
        best_face[t_idx] = np.where(better, fi, best_face[t_idx])
    bad = has_cand & ~ok_any
    if bad.any():           # samples lying on the polygon of ANY hidden face of the piece are copies of the BSP itself (whatever the facing test said)
        idx = np.argwhere(bad)
        pts = samples[idx[:, 0], idx[:, 1]]
        on = np.zeros(len(pts), bool)
        for fi, n, d, poly in faces:
            on |= _on_polygon(pts, poly)
        bad[idx[on, 0], idx[on, 1]] = False
    warn = bad & jump_any
    bad &= ~jump_any
    for mask, label in ((warn, "w"), (bad, "e")):
        if not mask.any():
            continue
        by_face = {}
        for fi in np.unique(best_face[mask]):
            sel = mask & (best_face == fi)
            by_face[int(fi)] = best_off[sel]
        for fi, n, d, poly in faces:
            offs = by_face.get(fi)
            if offs is None:
                continue
            hi, lo = offs.max(), offs.min()
            if label == "w":
                rep.warn("node '%s': jump zone: %.2f units %s the BSP plane of face %d (only a jumping player touches the old surface there: the author decides)"
                         % (name, hi if hi > R.FRONT_TOL else -lo, "in front of" if hi > R.FRONT_TOL else "behind", fi))
            elif R.is_floor_normal(n[2]):
                if hi > R.FLOOR_TOL + 1e-9:
                    rep.err("node '%s': %.2f units above the BSP plane of face %d (floors sit exactly on it)" % (name, hi, fi))
                else:
                    rep.err("node '%s': %.2f units below the BSP plane of face %d (floors sit exactly on it)" % (name, -lo, fi))
            elif hi > R.FRONT_TOL + 1e-6:
                rep.err("node '%s': %.2f units in front of the BSP plane of face %d (walls within reach sit on it or up to %d units behind, never in front)"
                        % (name, hi, fi, R.MAX_BEHIND))
            else:
                rep.err("node '%s': %.2f units behind the BSP plane of face %d (walls within reach sit on it or up to %d units behind; coves bow at most 7.99)"
                        % (name, -lo, fi, R.MAX_BEHIND))


# ----------------------------------------------------------------------------------------------------------------------- dressing (kp_overlay_rules: DRESSING_MAX, FILM_*)
def tri_normals(tris):
    """unit normals (T, 3) of triangles (T, 3, 3) (glTF winding: counter-clockwise is the front); degenerate triangles get (0, 0, 0)"""
    n = np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0])
    ln = np.linalg.norm(n, axis=1)
    return np.where(ln[:, None] > 1e-9, n / np.maximum(ln, 1e-12)[:, None], 0.0)


def connected_parts(tris):
    """part id per triangle: triangles that share a vertex POSITION (welded at kp_overlay_rules.FILM_WELD) are one part"""
    if not len(tris):
        return np.zeros(0, int)
    key = np.round(tris.reshape(-1, 3) / R.FILM_WELD).astype(np.int64)
    _, inv = np.unique(key, axis=0, return_inverse=True)
    inv = inv.reshape(-1, 3)
    lab = np.arange(int(inv.max()) + 1)
    while True:
        m = lab[inv].min(axis=1)
        new = lab.copy()
        for k in range(3):
            np.minimum.at(new, inv[:, k], m)
        new = new[new]
        if np.array_equal(new, lab):
            break
        lab = new
    _, part = np.unique(lab[inv[:, 0]], return_inverse=True)
    return part.reshape(-1)


def rest_rows(bsp, water_tris=None):
    """the surfaces a film may rest on: (n, 5) rows xmin ymin xmax ymax z: the BSP's flat up-facing floor and water / translucent faces of the world (not sky,
    not nodraw) and the up-facing triangles of the overlay's water pieces"""
    if getattr(bsp, "_rest", None) is None:
        rows = []
        for fi in range(bsp.world_first, bsp.world_first + bsp.world_num):
            if bsp.texinfo[bsp.faces[fi][4]][8] & (SURF_SKY | SURF_NODRAW):
                continue
            n, d = bsp.plane(fi)
            if n[2] <= R.FILM_NZ:
                continue
            p = bsp.polygon(fi)
            rows.append((p[:, 0].min(), p[:, 1].min(), p[:, 0].max(), p[:, 1].max(), d / n[2]))
        bsp._rest = np.array(rows, dtype=np.float64).reshape(-1, 5)
    rows = bsp._rest
    if water_tris is not None and len(water_tris):
        up = tri_normals(water_tris)[:, 2] > R.FILM_NZ
        w = water_tris[up]
        if len(w):
            rows = np.concatenate([rows, np.stack([w[:, :, 0].min(1), w[:, :, 1].min(1), w[:, :, 0].max(1), w[:, :, 1].max(1), w[:, :, 2].mean(1)], 1)])
    return rows


def film_mask(tris, rows):
    """-> (film per triangle (bool), part id per triangle). A part is a film by kp_overlay_rules.is_film: every triangle faces up, every vertex within FILM_LIFT
    over the ONE surface the part rests on (the highest row under any of its vertices, no higher than its lowest vertex + FILM_TOL)"""
    part = connected_parts(tris)
    film = np.zeros(len(tris), bool)
    if not len(tris):
        return film, part
    nz = tri_normals(tris)[:, 2]
    for pid in range(int(part.max()) + 1):
        sel = part == pid
        if nz[sel].min() <= R.FILM_NZ:
            continue                                    # not all up: no need to look for its surface
        v = tris[sel].reshape(-1, 3)
        zmin = v[:, 2].min()
        r = rows + np.array([-R.FILM_GROW, -R.FILM_GROW, R.FILM_GROW, R.FILM_GROW, 0.0])          # the footprints grown (coves lie behind the old water edge)
        r = r[(r[:, 0] <= v[:, 0].max()) & (r[:, 2] >= v[:, 0].min()) & (r[:, 1] <= v[:, 1].max()) & (r[:, 3] >= v[:, 1].min())
              & (r[:, 4] <= zmin + R.FILM_TOL + 1e-9)]
        if not len(r):
            continue
        under = ((v[:, None, 0] >= r[None, :, 0]) & (v[:, None, 0] <= r[None, :, 2]) & (v[:, None, 1] >= r[None, :, 1]) & (v[:, None, 1] <= r[None, :, 3])).any(0)
        if not under.any():
            continue
        rest_z = r[under, 4].max()
        film[sel] = R.is_film(nz[sel].tolist(), (v[:, 2] - rest_z).tolist())
    return film, part


def tri_samples(tris, spacing=None):
    """points on triangles: vertices, centroid and a barycentric grid of `spacing` (kp_overlay_rules.DRESS_SAMPLE) on triangles longer than that"""
    spacing = spacing or R.DRESS_SAMPLE
    out = [tris.reshape(-1, 3), tris.mean(axis=1)]
    if len(tris):
        e = np.maximum.reduce([np.linalg.norm(tris[:, 1] - tris[:, 0], axis=1), np.linalg.norm(tris[:, 2] - tris[:, 1], axis=1),
                               np.linalg.norm(tris[:, 0] - tris[:, 2], axis=1)])
        for t in np.nonzero(e > spacing)[0]:
            k = int(np.ceil(e[t] / spacing))
            i, jj = np.mgrid[0:k + 1, 0:k + 1]
            m = (i + jj) <= k
            a, b = i[m] / k, jj[m] / k
            A, B, C = tris[t]
            out.append(A + a[:, None] * (B - A) + b[:, None] * (C - A))
    return np.concatenate(out)


def wall_tris(bsp):
    """(T, 3, 3) fan triangles and (T, 3) normals of the BSP world faces a dressing point is measured against: every face that is not a flat floor
    (normal.z <= FLOOR_NZ: walls, chamfers, ceilings, caps), not sky, nodraw or water (warp)"""
    if getattr(bsp, "_walls", None) is None:
        ts, ns = [], []
        for fi in range(bsp.world_first, bsp.world_first + bsp.world_num):
            if bsp.texinfo[bsp.faces[fi][4]][8] & (SURF_SKY | SURF_NODRAW | SURF_WARP):
                continue
            n, d = bsp.plane(fi)
            if R.is_floor_normal(n[2]):
                continue
            p = bsp.polygon(fi)
            for i in range(1, len(p) - 1):
                ts.append((p[0], p[i], p[i + 1]))
                ns.append(n)
        bsp._walls = (np.array(ts, dtype=np.float64).reshape(-1, 3, 3), np.array(ns, dtype=np.float64).reshape(-1, 3))
    return bsp._walls


def _pt_tri_dist(P, T):
    """distances (N, M) from points P (N, 3) to triangles T (M, 3, 3)"""
    A, B, C = T[None, :, 0], T[None, :, 1], T[None, :, 2]
    p = P[:, None, :]
    n = np.cross(B - A, C - A)
    nl = np.linalg.norm(n, axis=-1)
    nu = n / np.maximum(nl, 1e-12)[..., None]
    dpl = np.abs(((p - A) * nu).sum(-1))
    inside = np.broadcast_to(nl > 1e-9, dpl.shape).copy()
    for u, v in ((A, B), (B, C), (C, A)):
        inside &= (np.cross(v - u, p - u) * n).sum(-1) >= 0
    best = np.where(inside, dpl, np.inf)
    for u, v in ((A, B), (B, C), (C, A)):
        e = v - u
        t = np.clip(((p - u) * e).sum(-1) / np.maximum((e * e).sum(-1), 1e-12), 0, 1)
        best = np.minimum(best, np.linalg.norm(p - (u + t[..., None] * e), axis=-1))
    return best


def standoff(pts, walls, cell=16.0):
    """-> (distance of each point to the nearest wall triangle, capped at CORNER_ZONE + cell; corner flag: two non-parallel walls within CORNER_ZONE)"""
    tri, nrm = walls
    dist = np.full(len(pts), R.CORNER_ZONE + cell)
    corner = np.zeros(len(pts), bool)
    if not len(tri) or not len(pts):
        return dist, corner
    lo = np.floor((tri.min(axis=1) - R.CORNER_ZONE) / cell).astype(int)
    hi = np.floor((tri.max(axis=1) + R.CORNER_ZONE) / cell).astype(int)
    grid = {}
    for t in range(len(tri)):
        for x in range(lo[t, 0], hi[t, 0] + 1):
            for y in range(lo[t, 1], hi[t, 1] + 1):
                for z in range(lo[t, 2], hi[t, 2] + 1):
                    grid.setdefault((x, y, z), []).append(t)
    pc = np.floor(pts / cell).astype(int)
    keys, inv = np.unique(pc, axis=0, return_inverse=True)
    inv = inv.reshape(-1)
    for k, key in enumerate(map(tuple, keys)):
        cand = grid.get(key)
        if not cand:
            continue
        idx = np.nonzero(inv == k)[0]
        cand = np.array(cand)
        d = _pt_tri_dist(pts[idx], tri[cand])
        dist[idx] = d.min(axis=1)
        near = d <= R.CORNER_ZONE + 0.05
        nn = nrm[cand]
        for r, i in enumerate(idx):
            ns = nn[near[r]]
            if len(ns) > 1:
                corner[i] = bool(((ns @ ns.T) < R.CORNER_DOT).any())
    return dist, corner


def _dressing(rep, pieces, bsp, water_tris, stats, reach=None):
    """the dressing rule (kp_overlay_rules): a piece without a hide list, not free, not water. Its flat-film parts are exempt; every other part is sampled
    and, within reach, must lie within DRESSING_MAX of a non-floor BSP surface (CORNER_MAX in an inside corner); jump zone: a warning. A sample inside the
    map's solid (behind a wall: a decal on a recessed vault) is never in the player's way and is not measured; with `reach` boxes, neither is a sample
    outside them"""
    rows = rest_rows(bsp, water_tris)
    walls = wall_tris(bsp)
    nf = nt = 0
    for name, tris in pieces:
        if not len(tris):
            continue
        film, part = film_mask(tris, rows)
        nt += len(tris)
        nf += int(film.sum())
        rest = tris[~film]
        if not len(rest):
            continue
        pts = tri_samples(rest)
        zrel = bsp.height_over_floor(pts)
        zr = np.nan_to_num(zrel, nan=0.0)
        inreach = zr <= R.REACH_Z
        injump = (zr > R.REACH_Z) & (zr <= R.JUMP_Z)
        sel = (inreach | injump) & ~bsp.in_solid(pts)
        if reach is not None:
            box = np.zeros(len(pts), bool)
            for b in reach:
                lo, hi = (b[:2], b[2:]) if len(b) == 4 else (b[:3], b[3:])
                k = len(lo)
                box |= ((pts[:, :k] >= np.array(lo)) & (pts[:, :k] <= np.array(hi))).all(axis=1)
            sel &= box
        if not sel.any():
            continue
        d, corner = standoff(pts[sel], walls)
        ok = np.array([R.dressing_ok(x, c) for x, c in zip(d, corner)]) if len(d) else np.zeros(0, bool)
        bad = ~ok
        for mask, lvl in ((bad & inreach[sel], "e"), (bad & injump[sel], "w")):
            if not mask.any():
                continue
            i = int(np.argmax(np.where(mask, d, -1)))
            x, y, z = pts[sel][i]
            far = "more than %.0f" % (R.CORNER_ZONE + 16.0) if d[i] >= R.CORNER_ZONE + 16.0 - 1e-6 else "%.1f" % d[i]
            msg = ("node '%s': dressing stands %s units from the nearest wall at (%.0f, %.0f, %.0f) (%d points over the limit; within reach at most %d, %d in "
                   "an inside corner; flat films lying on the floor or water are exempt)" % (name, far, x, y, z, int(mask.sum()), R.DRESSING_MAX, R.CORNER_MAX))
            if lvl == "e":
                rep.err(msg)
            else:
                rep.warn("jump zone: " + msg + " (only a jumping player reaches it: the author decides)")
    stats["dressing_triangles"] = nt
    stats["film_triangles"] = nf


def _on_polygon(pts, poly, tol=0.02):
    """points (N, 3) lying on the surface of the polygon drawn as a triangle fan from its first vertex (how the engine draws a BSP face). BSP faces are
    not always planar to the last 0.5 unit (welded vertices), so the plane rule alone fails on an exact copy of such a face."""
    ok = np.zeros(len(pts), bool)
    for fan in (poly, poly[::-1]):          # bsp2gltf reverses the polygon when it disagrees with the plane normal: the fan then starts at the other end
        ok |= _on_fan(pts, fan, tol)
    return ok


def _on_fan(pts, poly, tol):
    ok = np.zeros(len(pts), bool)
    p0 = poly[0]
    for i in range(1, len(poly) - 1):
        a, b = poly[i] - p0, poly[i + 1] - p0
        nn = np.cross(a, b)
        ln = np.linalg.norm(nn)
        if ln < 1e-6:
            continue
        nn = nn / ln
        q = pts - p0
        dist = np.abs(q @ nn)
        aa, ab, bb = a @ a, a @ b, b @ b
        qa, qb = q @ a, q @ b
        den = aa * bb - ab * ab
        u = (bb * qa - ab * qb) / den
        v = (aa * qb - ab * qa) / den
        e = 1e-3
        ok |= (dist <= tol) & (u >= -e) & (v >= -e) & (u + v <= 1 + e)
    return ok


def _in_polygon(pts, n, poly, tol):
    """points (N, 3) projected on the plane of a convex polygon: inside, with an in-plane margin `tol`"""
    k = int(np.argmax(np.abs(n)))
    ax = [a for a in range(3) if a != k]
    P = poly[:, ax]
    Q = pts[:, ax]
    # orientation of the 2D polygon
    area = 0.5 * np.sum(P[:, 0] * np.roll(P[:, 1], -1) - np.roll(P[:, 0], -1) * P[:, 1])
    sgn = 1.0 if area > 0 else -1.0
    ok = np.ones(len(Q), bool)
    for i in range(len(P)):
        a, b = P[i], P[(i + 1) % len(P)]
        e = b - a
        el = np.hypot(e[0], e[1])
        if el < 1e-9:
            continue
        cross = (e[0] * (Q[:, 1] - a[1]) - e[1] * (Q[:, 0] - a[0])) / el * sgn
        ok &= cross >= -tol
    return ok


# ----------------------------------------------------------------------------------------------------------------------- command line
def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("overlay", help="maps/NAME.overlay.glb")
    ap.add_argument("--bsp", help="the map's .bsp file")
    ap.add_argument("--game", help="Kingpin install directory (reads maps/NAME.bsp from main/ and the paks, read only)")
    ap.add_argument("--root", help="directory that holds maps/ (default: from the .glb path)")
    ap.add_argument("--reach", nargs="+", type=float, action="append", metavar="N",
                    help="a box the player can get to: X0 Y0 X1 Y1 (game x, y) or X0 Y0 Z0 X1 Y1 Z1; repeatable. The dressing rule then measures only points "
                         "inside these boxes (default: every point, by its height over the floor). The checker cannot see bars, rails or clip brushes")
    a = ap.parse_args(argv)
    if a.reach and any(len(b) not in (4, 6) for b in a.reach):
        print("cannot check: --reach takes 4 numbers (X0 Y0 X1 Y1) or 6 (X0 Y0 Z0 X1 Y1 Z1)")
        return 2
    try:
        bsp = None
        base = os.path.basename(a.overlay)
        mname = base[:-len(".overlay.glb")] if base.endswith(".overlay.glb") else os.path.splitext(base)[0]
        if a.bsp:
            with open(a.bsp, "rb") as f:
                bsp = Bsp(f.read())
        elif a.game:
            sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "maps"))
            import bsp2gltf
            bsp = Bsp(bsp2gltf.Install(a.game).read("maps/%s.bsp" % mname))
        rep, stats = check_overlay(a.overlay, bsp, a.root, a.reach)
    except (CheckError, OSError, KeyError, ValueError) as e:
        print("cannot check: %s" % e)
        return 2
    for lvl, msg in rep.items:
        print("%s: %s" % (lvl, msg))
    for msg in rep.notes:
        print("note: %s" % msg)
    print("%d pieces, %d hidden-face ids, %d triangles placement-checked, %d lightmap pages, %d drip emitters: %d errors, %d warnings"
          % (stats["pieces"], stats["hidden_faces"], stats["triangles"], stats["pages"], stats.get("drips", 0), len(rep.errors), len(rep.warnings)))
    return 1 if rep.errors else 0


if __name__ == "__main__":
    sys.exit(main())
