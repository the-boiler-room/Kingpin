"""bsp2gltf_check: re-read a bsp2gltf output and verify it against the map.

    python tools/maps/bsp2gltf_check.py --game "D:\\Games\\Kingpin-recon" --map pv_h --dir "C:\\...\\environment\\pv_h\\reference"

Checks (exit code 1 when any fails):
  1. asset.extras.kingpin.map_sha256 equals the sha256 of the .bsp read from the game
  2. every world face id (model 0) appears exactly once across the world nodes, every inline-model face exactly once across
     the bmodel nodes, and together they are every face of the lump
  3. each primitive's `_KP_FACE` values are the node's face ids; each face has numedges vertices; positions equal the BSP
     vertices (glTF axes undone)
  4. TEXCOORD_0 recomputed from the texinfo and the texture PNG's size matches
  5. TEXCOORD_1 recomputed from the layout json matches, and lies inside the face's rectangle of its lightmap page
  6. the lightmap PNGs hold the lump's samples at each face's rectangle (every face, every style slot); rectangles of one
     page do not overlap
  7. node extras are present (world: bsp / texture / area / surface / lightmap_page; bmodel: bmodel + entity keys), light count
     equals the number of light + junior entities
Standard library only.
"""
import argparse
import json
import math
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bsp2gltf as T  # noqa: E402


def read_glb(path):
    with open(path, "rb") as f:
        d = f.read()
    magic, ver, ln = struct.unpack_from("<4sII", d, 0)
    if magic != b"glTF" or ver != 2 or ln != len(d):
        raise SystemExit("not a GLB 2.0 of the stated length: " + path)
    jl, jt = struct.unpack_from("<I4s", d, 12)
    j = json.loads(d[20:20 + jl])
    bl, bt = struct.unpack_from("<I4s", d, 20 + jl)
    return j, d[28 + jl:28 + jl + bl]


def accessor(j, b, i):
    a = j["accessors"][i]
    bv = j["bufferViews"][a["bufferView"]]
    off = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
    fmt = {5126: "f", 5123: "H", 5125: "I"}[a["componentType"]]
    vals = struct.unpack_from("<%d%s" % (a["count"] * ncomp, fmt), b, off)
    if ncomp == 1:
        return list(vals)
    return [vals[k * ncomp:(k + 1) * ncomp] for k in range(a["count"])]


def read_png(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("not a PNG: " + path)
    p, idat = 8, b""
    w = h = ct = None
    while p < len(d):
        ln, t = struct.unpack_from(">I4s", d, p)
        body = d[p + 8:p + 8 + ln]
        if t == b"IHDR":
            w, h, bd, ct = struct.unpack_from(">IIBB", body, 0)
        elif t == b"IDAT":
            idat += body
        p += 12 + ln
    ch = {2: 3, 6: 4}[ct]
    raw = zlib.decompress(idat)
    stride = w * ch
    rows = []
    for y in range(h):
        row = raw[y * (stride + 1):(y + 1) * (stride + 1)]
        if row[0] != 0:
            raise SystemExit("PNG filter %d not supported by this checker (bsp2gltf writes filter 0)" % row[0])
        rows.append(row[1:])
    return w, h, ch, rows


def png_size(path):
    with open(path, "rb") as f:
        d = f.read(24)
    return struct.unpack_from(">II", d, 16)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True)
    ap.add_argument("--dirname", default="main")
    ap.add_argument("--map", required=True)
    ap.add_argument("--dir", required=True, help="the bsp2gltf output directory")
    a = ap.parse_args()
    fails = []

    def check(cond, msg):
        if not cond:
            fails.append(msg)
            if len(fails) <= 30:
                print("FAIL: " + msg)

    inst = T.Install(a.game, a.dirname)
    bsp = T.Bsp(inst.read("maps/%s.bsp" % a.map.lower()))
    j, b = read_glb(os.path.join(a.dir, "%s_ref.glb" % a.map))
    kp = j["asset"]["extras"]["kingpin"]
    check(kp["map_sha256"] == bsp.sha256, "asset map_sha256 differs from the bsp")
    check(kp["units"] == "kingpin" and kp["map"] == a.map and "tool_version" in kp and "up" in kp, "asset extras incomplete")
    lay = json.load(open(os.path.join(a.dir, "lightmaps", "%s_lightmap_layout.json" % a.map)))
    check(lay["map_sha256"] == bsp.sha256, "layout map_sha256 differs")
    PAGE = lay["page_size"]
    nf = len(bsp.faces)

    world_seen, bm_seen = {}, {}
    nverts = 0
    nuv0 = nuv1 = 0
    maxerr0 = maxerr1 = maxpos = 0.0
    nodes = j["nodes"]
    for ni, node in enumerate(nodes):
        if "mesh" not in node:
            continue
        ek = node.get("extras", {}).get("kingpin")
        check(ek is not None and "bsp" in ek, "node %s has no extras.kingpin.bsp" % node.get("name"))
        if ek is None or "bsp" not in ek:
            continue
        check(ek["bsp"]["map_sha256"] == bsp.sha256, "node %s: bsp.map_sha256" % node["name"])
        faces = ek["bsp"]["faces"]
        is_bm = "bmodel" in ek
        if is_bm:
            check(ek["bmodel"] >= 1 and "entity" in ek and "origin" in ek, "bmodel node %s lacks entity / origin extras" % node["name"])
            check(node["name"].startswith("bmodel_%d_" % ek["bmodel"]), "bmodel node name %s" % node["name"])
        else:
            for k in ("texture", "area", "surface", "lightmap_page", "sky"):
                check(k in ek, "world node %s lacks extras.kingpin.%s" % (node["name"], k))
        seen = bm_seen if is_bm else world_seen
        for fi in faces:
            check(fi not in seen, "face %d appears twice" % fi)
            seen[fi] = node["name"]
        model_ok = {fi for fi in faces}
        prim_faces = set()
        for prim in j["meshes"][node["mesh"]]["primitives"]:
            at = prim["attributes"]
            check("_KP_FACE" in at and "TEXCOORD_1" in at and "TEXCOORD_0" in at and "NORMAL" in at, "primitive attributes of %s" % node["name"])
            pos = accessor(j, b, at["POSITION"])
            uv0 = accessor(j, b, at["TEXCOORD_0"])
            uv1 = accessor(j, b, at["TEXCOORD_1"])
            fid = accessor(j, b, at["_KP_FACE"])
            nverts += len(pos)
            idx = accessor(j, b, prim["indices"])
            check(max(idx) < len(pos) and len(idx) % 3 == 0, "indices of %s" % node["name"])
            # per face
            start = 0
            while start < len(pos):
                fi = int(fid[start])
                end = start
                while end < len(pos) and int(fid[end]) == fi:
                    end += 1
                prim_faces.add(fi)
                check(fi in model_ok, "vertex face id %d not in node %s's face list" % (fi, node["name"]))
                f = bsp.faces[fi]
                check(end - start == f["numedges"], "face %d: %d vertices, numedges %d" % (fi, end - start, f["numedges"]))
                tinfo = bsp.texinfo[f["texinfo"]]
                tw, th = png_size(os.path.join(a.dir, "textures", *tinfo["name"].lower().split("/")) + ".png")
                bverts = sorted(bsp.face_vertices(fi))
                gverts = []
                lf = lay["faces"].get(str(fi))
                for k in range(start, end):
                    kv = (pos[k][0], -pos[k][2], pos[k][1])      # undo (x, z, -y)
                    gverts.append(kv)
                    s, t = bsp.tex_st(fi, kv)
                    e0 = max(abs(uv0[k][0] - s / tw), abs(uv0[k][1] - t / th))
                    maxerr0 = max(maxerr0, e0)
                    nuv0 += 1
                    if lf is not None:
                        u = (s - lf["texturemins"][0] + lf["x"] * 16 + 8) / (PAGE * 16)
                        v = (t - lf["texturemins"][1] + lf["y"] * 16 + 8) / (PAGE * 16)
                        e1 = max(abs(uv1[k][0] - u), abs(uv1[k][1] - v))
                        maxerr1 = max(maxerr1, e1)
                        nuv1 += 1
                        tu, tv = uv1[k][0] * PAGE, uv1[k][1] * PAGE
                        eps = 1e-3
                        check(lf["x"] - eps <= tu <= lf["x"] + lf["w"] + eps and lf["y"] - eps <= tv <= lf["y"] + lf["h"] + eps,
                              "face %d: UV1 (%.3f, %.3f) texels outside its rectangle %d,%d %dx%d" % (fi, tu, tv, lf["x"], lf["y"], lf["w"], lf["h"]))
                    else:
                        check(uv1[k] == (0.0, 0.0), "face %d without lightmap: UV1 not 0" % fi)
                err = max(max(abs(x - y) for x, y in zip(p, q)) for p, q in zip(sorted(gverts), bverts))
                maxpos = max(maxpos, err)
                check(err < 1e-3, "face %d: positions differ from the bsp by %g" % (fi, err))
                if not is_bm:
                    check(ek["lightmap_page"] == (lf["page"] if lf else -1), "face %d: node lightmap_page %s, layout %s" % (fi, ek["lightmap_page"], lf and lf["page"]))
                start = end
        check(prim_faces == set(faces), "node %s: _KP_FACE ids differ from extras faces" % node["name"])

    owner = {}
    for mi, m in enumerate(bsp.models):
        for fi in range(m[10], m[10] + m[11]):
            owner[fi] = mi
    want_world = {fi for fi in range(nf) if owner.get(fi, 0) == 0}
    want_bm = {fi for fi in range(nf) if owner.get(fi, 0) != 0}
    check(set(world_seen) == want_world, "world faces: %d exported, %d expected (missing %s)" % (
        len(world_seen), len(want_world), sorted(want_world - set(world_seen))[:5]))
    check(set(bm_seen) == want_bm, "inline faces: %d exported, %d expected" % (len(bm_seen), len(want_bm)))
    check(len(world_seen) + len(bm_seen) == nf, "total faces %d vs %d" % (len(world_seen) + len(bm_seen), nf))

    # lightmap atlases
    pages = {}
    for key, fn in lay["files"].items():
        slot, page = (int(x) for x in key.split("_"))
        w, h, ch, rows = read_png(os.path.join(a.dir, fn))
        check(w == PAGE and h == PAGE, "%s size %dx%d" % (fn, w, h))
        pages[(slot, page)] = (ch, rows)
    occupied = {}
    nfaces_lm = nsamples = 0
    for fs, lf in lay["faces"].items():
        fi = int(fs)
        f = bsp.faces[fi]
        nfaces_lm += 1
        for yy in range(lf["y"], lf["y"] + lf["h"]):
            for xx in range(lf["x"], lf["x"] + lf["w"]):
                k = (lf["page"], xx, yy)
                check(k not in occupied, "lightmap rectangles overlap at page %d (%d, %d): faces %d and %s" % (lf["page"], xx, yy, fi, occupied.get(k)))
                occupied[k] = fi
        nst = 0
        while nst < 4 and f["styles"][nst] != 255:
            nst += 1
        check(lf["styles"] == f["styles"], "face %d styles in the layout" % fi)
        size = lf["w"] * lf["h"]
        for slot in range(max(nst, 1)):
            ch, rows = pages[(slot, lf["page"])]
            for r in range(lf["h"]):
                got = rows[lf["y"] + r][lf["x"] * ch:(lf["x"] + lf["w"]) * ch]
                got = b"".join(got[q * ch:q * ch + 3] for q in range(lf["w"]))
                if f["lightofs"] == -1:
                    want = b"\xff" * (lf["w"] * 3) if slot == 0 else got
                else:
                    o = f["lightofs"] + slot * size * 3 + r * lf["w"] * 3
                    want = bsp.lighting[o:o + lf["w"] * 3]
                nsamples += lf["w"]
                if got != want:
                    check(False, "face %d slot %d row %d: atlas texels differ from the lighting lump" % (fi, slot, r))
                    break

    # lights
    exts = j.get("extensions", {}).get("KHR_lights_punctual", {}).get("lights", [])
    nl = sum(1 for e in bsp.entities if e.get("classname") in ("light", "junior") and "origin" in e)
    check(len(exts) == nl, "lights: %d in the file, %d light + junior entities" % (len(exts), nl))
    lnodes = [n for n in nodes if "extensions" in n and "KHR_lights_punctual" in n["extensions"]]
    check(len(lnodes) == nl, "light nodes %d vs %d" % (len(lnodes), nl))
    for n in lnodes:
        e = n["extras"]["kingpin"]
        check("entity" in e and "classname" in e, "light node %s lacks entity extras" % n.get("name"))

    print("map %s sha256 %s" % (a.map, bsp.sha256[:16]))
    print("faces: world %d + inline %d = %d of %d" % (len(world_seen), len(bm_seen), len(world_seen) + len(bm_seen), nf))
    print("vertices checked %d; UV0 %d (max error %.2e), UV1 %d (max error %.2e), position max error %.2e" % (nverts, nuv0, maxerr0, nuv1, maxerr1, maxpos))
    print("lightmap: %d faces with a rectangle, %d texel rows compared against the lighting lump" % (nfaces_lm, nsamples))
    print("lights in file %d, light nodes %d" % (len(exts), len(lnodes)))
    if fails:
        print("%d FAILURES" % len(fails))
        return 1
    print("ALL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
