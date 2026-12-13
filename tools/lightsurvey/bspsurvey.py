"""Lighting survey of Kingpin BSP files (Q2 BSP version 38, 19 lumps).

usage: python bspsurvey.py INSTALL_DIR OUT_DIR

Reads every maps/*.bsp of every game directory below INSTALL_DIR (loose files and the contents of *.pak), writes
OUT_DIR/survey.json and OUT_DIR/survey.md. Nothing of the game is copied; only statistics are written.
Standard library + numpy. The atlas page count replays the renderer's LM_AllocBlock (128x128 pages, first-fit by lowest
column, faces in file order, one allocator for the whole file: an approximation for maps with brush models, whose pages the
renderer starts per model).
"""
import json, os, struct, sys, glob
import numpy as np

SURF = {0x1: "light", 0x4: "sky", 0x8: "warp", 0x10: "trans33", 0x20: "trans66", 0x40: "flowing", 0x80: "nodraw",
        0x100: "burnt", 0x400: "specular", 0x800: "diffuse", 0x1000: "alpha", 0x10000000: "reflect_fake", 0x20000000: "reflect_light"}
LUMPS = ["entities", "planes", "vertexes", "visibility", "nodes", "texinfo", "faces", "lighting", "leafs", "leaffaces",
         "leafbrushes", "edges", "surfedges", "models", "brushes", "brushsides", "pop", "areas", "areaportals"]


def read_paks(game):
    """yield (label, name, bytes loader) for every maps/*.bsp"""
    for d in sorted(os.listdir(game)):
        gd = os.path.join(game, d)
        if not os.path.isdir(gd):
            continue
        for f in sorted(glob.glob(os.path.join(gd, "maps", "*.bsp"))):
            yield d, os.path.basename(f)[:-4], (lambda f=f: open(f, "rb").read()), "loose"
        for p in sorted(glob.glob(os.path.join(gd, "*.pak"))):
            with open(p, "rb") as fh:
                hdr = fh.read(12)
                if hdr[:4] != b"PACK":
                    continue
                ofs, ln = struct.unpack("<ii", hdr[4:])
                fh.seek(ofs)
                dirb = fh.read(ln)
            for i in range(ln // 64):
                nm, o, l = struct.unpack("<56sii", dirb[i * 64:i * 64 + 64])
                nm = nm.split(b"\0")[0].decode("latin1").lower()
                if nm.startswith("maps/") and nm.endswith(".bsp"):
                    def load(p=p, o=o, l=l):
                        with open(p, "rb") as fh:
                            fh.seek(o)
                            return fh.read(l)
                    yield d, os.path.basename(nm)[:-4], load, os.path.basename(p)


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


def survey(data):
    magic, ver = struct.unpack("<4si", data[:8])
    if magic != b"IBSP":
        return {"error": "not IBSP"}
    lumps = {LUMPS[i]: struct.unpack("<ii", data[8 + i * 8:16 + i * 8]) for i in range(19)}

    def lump(n):
        o, l = lumps[n]
        return data[o:o + l]
    r = {"version": ver, "size": len(data)}
    ent_txt = lump("entities").split(b"\0")[0].decode("latin1")
    ents = parse_entities(ent_txt)
    # entities
    cls = {}
    for e in ents:
        cls[e.get("classname", "?")] = cls.get(e.get("classname", "?"), 0) + 1
    lights = [e for e in ents if e.get("classname", "").startswith("light")]
    r["entity_count"] = len(ents)
    r["light_entities"] = len(lights)
    r["light_classes"] = {k: v for k, v in cls.items() if k.startswith("light")}
    r["light_with_style"] = sum(1 for e in lights if e.get("style", "0") not in ("0", ""))
    r["light_styles_ents"] = sorted({int(e["style"]) for e in lights if e.get("style", "0").lstrip("-").isdigit() and int(e.get("style", "0")) != 0})
    r["light_spawnflags"] = {}
    for e in lights:
        sf = e.get("spawnflags", "0")
        r["light_spawnflags"][sf] = r["light_spawnflags"].get(sf, 0) + 1
    r["light_colored"] = sum(1 for e in lights if "_color" in e or "color" in e)
    r["light_keys"] = sorted({k for e in lights for k in e} - {"classname", "origin", "light", "style", "spawnflags", "_color", "targetname", "target"})
    ws = ents[0] if ents else {}
    r["worldspawn"] = {k: v for k, v in ws.items() if k not in ("classname",)}
    r["fog_keys"] = {k: v for e in ents for k, v in e.items() if "fog" in k.lower()}
    r["fog_entities"] = sum(1 for e in ents if "fog" in e.get("classname", "").lower())
    # geometry
    planes_n = len(lump("planes")) // 20
    verts = np.frombuffer(lump("vertexes"), dtype="<f4").reshape(-1, 3)
    edges = np.frombuffer(lump("edges"), dtype="<u2").reshape(-1, 2)
    surfedges = np.frombuffer(lump("surfedges"), dtype="<i4")
    tex_raw = lump("texinfo")
    ntex = len(tex_raw) // 76
    texd = []
    for i in range(ntex):
        t = struct.unpack("<8f2i32si", tex_raw[i * 76:i * 76 + 76])
        texd.append((np.array(t[:4]), np.array(t[4:8]), t[8], t[9], t[10].split(b"\0")[0].decode("latin1")))
    face_raw = lump("faces")
    nf = len(face_raw) // 20
    light = np.frombuffer(lump("lighting"), dtype=np.uint8)
    r["faces"] = nf
    r["lighting_bytes"] = int(len(light))
    flagc = {n: 0 for n in SURF.values()}
    nstyles_hist = {0: 0, 1: 0, 2: 0, 3: 0, 4: 0}
    style_surf = {}
    nolm = 0
    bad_ext = 0
    nolm_list = []
    texels = 0
    lm_faces = 0
    lum_chunks = []
    ncol = 0.0
    dark = clamp = tot_samples = 0
    # atlas
    alloc = [0] * 128
    pages = 1
    pagefaces = 0
    for fi in range(nf):
        pn, side, fe, ne, ti, st0, st1, st2, st3, lo = struct.unpack("<HhiHhBBBBi", face_raw[fi * 20:fi * 20 + 20])
        if ti < 0 or ti >= ntex:
            continue
        v4, v5, flags, value, name = texd[ti][0], texd[ti][1], texd[ti][2], texd[ti][3], texd[ti][4]
        for bit, nm in SURF.items():
            if flags & bit:
                flagc[nm] += 1
        if flags & (0x4 | 0x8 | 0x10 | 0x20):  # sky, warp, trans: no lightmap
            continue
        styles = [s for s in (st0, st1, st2, st3) if s != 255]
        nstyles_hist[len(styles)] += 1
        for s in styles:
            style_surf[s] = style_surf.get(s, 0) + 1
        se = surfedges[fe:fe + ne]
        ei = np.abs(se)
        vi = np.where(se >= 0, edges[ei, 0], edges[ei, 1])
        pts = verts[vi]
        s = pts @ v4[:3] + v4[3]
        t = pts @ v5[:3] + v5[3]
        smin, smax_, tmin, tmax_ = np.floor(s.min() / 16), np.ceil(s.max() / 16), np.floor(t.min() / 16), np.ceil(t.max() / 16)
        w, h = int(smax_ - smin) + 1, int(tmax_ - tmin) + 1
        if lo < 0 or len(styles) == 0:
            nolm += 1
            if len(nolm_list) < 8:
                nolm_list.append(name)
            continue
        if w > 34 or h > 34 or w < 1 or h < 1:
            bad_ext += 1
            continue
        lm_faces += 1
        texels += w * h
        # atlas first-fit
        best = 128
        x = 0
        for i in range(128 - w + 1):
            best2 = 0
            j = 0
            while j < w:
                if alloc[i + j] >= best:
                    break
                if alloc[i + j] > best2:
                    best2 = alloc[i + j]
                j += 1
            if j == w:
                x, best = i, best2
        if best + h > 128:
            pages += 1
            alloc = [0] * 128
            best = 0
            x = 0
        for i in range(w):
            alloc[x + i] = best + h
        n = w * h * 3 * len(styles)
        samp = light[lo:lo + n]
        if len(samp) < n:
            continue
        # luminance of the first (style) map and of the sum
        a = samp.reshape(len(styles), -1, 3).astype(np.float32)
        lum = (a[0] @ np.array([0.299, 0.587, 0.114], dtype=np.float32))
        lum_chunks.append(lum)
        mx = a[0].max(axis=1)
        dark += int((mx < 4).sum())
        clamp += int((mx >= 250).sum())
        tot_samples += len(mx)
    r["surf_flags"] = flagc
    r["lightmapped_faces"] = lm_faces
    r["lightmap_texels"] = texels
    r["atlas_pages"] = pages
    r["atlas_fill"] = round(texels / (pages * 128 * 128), 3) if pages else 0
    r["surfaces_by_style_count"] = nstyles_hist
    r["styles_used"] = {str(k): v for k, v in sorted(style_surf.items())}
    r["styles_in_use"] = len([k for k in style_surf if k != 0])
    r["faces_without_lightmap"] = nolm
    r["faces_without_lightmap_examples"] = nolm_list
    r["faces_bad_extents"] = bad_ext
    if lum_chunks:
        L = np.concatenate(lum_chunks)
        r["lum_mean"] = round(float(L.mean()), 2)
        r["lum_p10"], r["lum_p50"], r["lum_p90"], r["lum_p99"] = [round(float(x), 1) for x in np.percentile(L, [10, 50, 90, 99])]
        r["dark_share"] = round(dark / tot_samples, 4)
        r["bright_share"] = round(clamp / tot_samples, 4)
    return r


def main():
    game, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    res = {}
    seen = set()
    for gd, name, load, src in read_paks(game):
        key = (gd, name)
        if key in seen:
            continue  # a loose file wins over the pak copy
        seen.add(key)
        try:
            r = survey(load())
        except Exception as e:  # keep going
            r = {"error": repr(e)}
        r["game_dir"], r["source"] = gd, src
        res[gd + "/" + name] = r
        print(gd + "/" + name, r.get("faces"), r.get("lightmap_texels"), r.get("atlas_pages"), flush=True)
    with open(os.path.join(out, "survey.json"), "w") as f:
        json.dump(res, f, indent=1, sort_keys=True)
    ok = {k: v for k, v in res.items() if "error" not in v}
    L = ["# Lighting survey", "", "%d maps (%d failed). Luminance = 0.299R+0.587G+0.114B of the first style's lightmap samples (0..255); dark = max channel < 4, bright = max channel >= 250." % (len(res), len(res) - len(ok)), "",
         "| map | src | faces | lm faces | texels | pages | fill | lum mean | p10 | p50 | p90 | p99 | dark | bright | styles in use | surf 2/3/4 styles | light ents | styled | coloured | sky | warp | t33 | t66 | alpha | no-lm | fog |",
         "|" + "---|" * 26]
    tot = {}
    for k, v in sorted(ok.items()):
        sc = v["surfaces_by_style_count"]
        sf = v["surf_flags"]
        L.append("| %s | %s | %d | %d | %d | %d | %.2f | %s | %s | %s | %s | %s | %s | %s | %d | %d/%d/%d | %d | %d | %d | %d | %d | %d | %d | %d | %d | %s |" % (
            k, v["source"], v["faces"], v["lightmapped_faces"], v["lightmap_texels"], v["atlas_pages"], v["atlas_fill"],
            v.get("lum_mean", "-"), v.get("lum_p10", "-"), v.get("lum_p50", "-"), v.get("lum_p90", "-"), v.get("lum_p99", "-"),
            v.get("dark_share", "-"), v.get("bright_share", "-"), v["styles_in_use"], sc["2"] if "2" in sc else sc[2], sc[3], sc[4],
            v["light_entities"], v["light_with_style"], v["light_colored"], sf["sky"], sf["warp"], sf["trans33"], sf["trans66"], sf["alpha"],
            v["faces_without_lightmap"], ",".join("%s=%s" % kv for kv in v["fog_keys"].items()) or "-"))
        for key in ("faces", "lightmapped_faces", "lightmap_texels", "atlas_pages", "light_entities", "light_with_style", "faces_without_lightmap"):
            tot[key] = tot.get(key, 0) + v[key]
    L += ["", "## Totals", ""] + ["- %s: %d" % kv for kv in tot.items()]
    L += ["", "## Light entity classes and spawnflags (all maps)", ""]
    cl, sfl, keys = {}, {}, {}
    for v in ok.values():
        for k, n in v["light_classes"].items():
            cl[k] = cl.get(k, 0) + n
        for k, n in v["light_spawnflags"].items():
            sfl[k] = sfl.get(k, 0) + n
        for k in v["light_keys"]:
            keys[k] = keys.get(k, 0) + 1
    L += ["- classes: " + ", ".join("%s %d" % kv for kv in sorted(cl.items())),
          "- spawnflags: " + ", ".join("%s: %d" % kv for kv in sorted(sfl.items())),
          "- extra keys on light entities (maps using them): " + ", ".join("%s %d" % kv for kv in sorted(keys.items()))]
    L += ["", "## Worldspawn keys (maps)", ""]
    wk = {}
    for v in ok.values():
        for k in v["worldspawn"]:
            wk[k] = wk.get(k, 0) + 1
    L += ["- " + ", ".join("%s %d" % kv for kv in sorted(wk.items()))]
    bad = {k: v for k, v in res.items() if "error" in v}
    if bad:
        L += ["", "## Failed", ""] + ["- %s: %s" % (k, v["error"]) for k, v in bad.items()]
    with open(os.path.join(out, "survey.md"), "w") as f:
        f.write("\n".join(L) + "\n")


if __name__ == "__main__":
    main()
