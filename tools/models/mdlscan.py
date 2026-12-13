"""Survey every Kingpin model (.md2, .mdx) in an install, loose and inside .pak files, and report the features used
and anything odd. Read-only; standard library only. Its output describes game data: keep it out of the repository.

Usage: python tools/models/mdlscan.py GAMEDIR [--list N]

Formats as the renderer reads them (src/ref_gl/qfiles.h, gl_model.c, gl_mesh.c):
  .md2  IDP2 version 8, dmdl_t (17 dwords); glcmds: count (+strip/-fan), then count x (float s, float t, int index)
  .mdx  IDPX version 4, dmdx_t (23 dwords); glcmds: count, sub-object number, then count x (s, t, index);
        per-vertex sub-object dword, sfx defines (0x44) / entries (0x8c), per-object bbox frames (0x18)
"""
import argparse
import collections
import os
import struct
import sys

MAX_VERTS, MAX_TRIANGLES, MAX_FRAMES, MAX_SKINS = 2048, 4096, 512, 64
NUM_NORMALS = 162
SKIP_DIRS = {"variants", "trace", "gamespy", "ereg", ".bench-backup"}


def iter_files(root):
    """Yields (label, name, loader) for every model file and every file inside a .pak, plus a set of all asset names."""
    for top in sorted(os.listdir(root)):
        topdir = os.path.join(root, top)
        if not os.path.isdir(topdir) or top.lower() in SKIP_DIRS:
            continue
        for dirpath, _, files in os.walk(topdir):
            for f in files:
                full = os.path.join(dirpath, f)
                rel = os.path.relpath(full, topdir).replace("\\", "/").lower()
                if f.lower().endswith(".pak"):
                    for name, data in read_pak(full):
                        yield f"{top}/{os.path.basename(full)}", top, name.lower(), data
                else:
                    yield top, top, rel, full


def read_pak(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"PACK":
        return
    dirofs, dirlen = struct.unpack_from("<ii", d, 4)
    for i in range(dirlen // 64):
        name, pos, size = struct.unpack_from("<56sii", d, dirofs + 64 * i)
        name = name.split(b"\0", 1)[0].decode("latin-1")
        yield name, d[pos:pos + size]


class Report:
    def __init__(self):
        self.odd = collections.defaultdict(list)     # category -> [model]
        self.stats = collections.Counter()
        self.dist = collections.defaultdict(collections.Counter)

    def flag(self, cat, who):
        self.odd[cat].append(who)


def parse_glcmds(d, ofs, n, num_xyz, mdx, who, rep, obj_seen):
    words = struct.unpack_from("<%di" % n, d, ofs) if n else ()
    i = 0
    strips = fans = 0
    st_out = False
    while i < n:
        count = words[i]
        i += 1
        if count == 0:
            break
        if mdx:
            if i >= n:
                rep.flag("glcmds: truncated", who)
                return
            obj = words[i]
            i += 1
            obj_seen[obj] += 1
        if count > 0:
            strips += 1
        else:
            fans += 1
            count = -count
        if i + 3 * count > n:
            rep.flag("glcmds: run past num_glcmds", who)
            return
        for k in range(count):
            s, t = struct.unpack_from("<ff", d, ofs + 4 * (i + 3 * k))
            idx = words[i + 3 * k + 2]
            if not 0 <= idx < num_xyz:
                rep.flag("glcmds: vertex index out of range", who)
                return
            if s < -0.001 or s > 1.001 or t < -0.001 or t > 1.001:
                st_out = True
        i += 3 * count
    else:
        rep.flag("glcmds: no terminating 0", who)
    if i != n:
        rep.flag("glcmds: list ends before num_glcmds (trailing data)", who)
    rep.dist["strips+fans per model"][min((strips + fans) // 50 * 50, 1000)] += 1
    if st_out:
        rep.flag("texture coordinates outside 0..1 (wrapping)", who)


def check_frames(d, ofs, num_frames, framesize, num_xyz, who, rep):
    bad_norm = zero_scale = 0
    for f in range(num_frames):
        base = ofs + f * framesize
        scale = struct.unpack_from("<3f", d, base)
        if any(s == 0 for s in scale):
            zero_scale += 1
        if any(s < 0 for s in scale):
            rep.flag("frame scale negative", who)
        verts = d[base + 40:base + 40 + 4 * num_xyz]
        if any(verts[k] >= NUM_NORMALS for k in range(3, len(verts), 4)):
            bad_norm += 1
    if bad_norm:
        rep.flag("light normal index >= 162 (reads past the normal table)", who)
    if zero_scale:
        rep.flag("frame scale 0 on an axis (flat frame)", who)


def skin_alpha(names, assets, skin):
    """True / False if the skin is a .tga in the install with / without an alpha channel, None if not found / not tga."""
    key = skin.lower().replace("\\", "/")
    if key not in assets or not key.endswith(".tga"):
        return None
    hdr = assets[key]
    return hdr[16] == 32 or (hdr[17] & 15) > 0


def scan_md2(d, who, rep, assets):
    if len(d) < 68:
        rep.flag("file too short", who)
        return
    (ident, ver, sw, sh, framesize, nskins, nxyz, nst, ntris, nglcmds, nframes,
     oskins, ost, otris, oframes, oglcmds, oend) = struct.unpack_from("<17i", d, 0)
    rep.stats["md2"] += 1
    if ver != 8:
        rep.flag(f"md2 version {ver} (8 expected)", who)
        return
    check_limits(rep, who, nxyz, ntris, nframes, nskins, sh)
    if framesize != 40 + 4 * nxyz:
        rep.flag("framesize != 40 + 4*num_xyz", who)
    if oend != len(d):
        rep.flag("ofs_end != file size", who)
    for o, n in ((oskins, nskins * 64), (ost, nst * 4), (otris, ntris * 12), (oframes, nframes * framesize), (oglcmds, nglcmds * 4)):
        if o < 0 or o + n > len(d):
            rep.flag("lump outside the file", who)
            return
    rep.dist["md2 frames"][bucket(nframes)] += 1
    rep.dist["md2 vertices"][bucket(nxyz)] += 1
    parse_glcmds(d, oglcmds, nglcmds, nxyz, False, who, rep, collections.Counter())
    check_frames(d, oframes, nframes, framesize, nxyz, who, rep)
    check_skins(d, oskins, nskins, who, rep, assets)


def scan_mdx(d, who, rep, assets):
    if len(d) < 92:
        rep.flag("file too short", who)
        return
    h = struct.unpack_from("<23i", d, 0)
    (ident, ver, sw, sh, framesize, nskins, nxyz, ntris, nglcmds, nframes, nsfxdef, nsfxent, nobj,
     oskins, otris, oframes, oglcmds, ovinfo, osfxdef, osfxent, obbox, odist, oend) = h
    rep.stats["mdx"] += 1
    if ver != 4:
        rep.flag(f"mdx version {ver} (4 expected)", who)
        return
    check_limits(rep, who, nxyz, ntris, nframes, nskins, sh, md2=False)
    if oend != len(d):
        rep.dist["mdx file size - ofs_end"][len(d) - oend] += 1
    if framesize != 40 + 4 * nxyz:
        rep.flag("framesize != 40 + 4*num_xyz", who)
    if oend != len(d):
        rep.flag("ofs_end != file size", who)
    for o, n in ((oskins, nskins * 64), (otris, ntris * 12), (oframes, nframes * framesize), (oglcmds, nglcmds * 4),
                 (ovinfo, nxyz * 4), (osfxdef, nsfxdef * 0x44), (osfxent, nsfxent * 0x8c), (obbox, nobj * nframes * 0x18)):
        if o < 0 or o + n > len(d):
            rep.flag("lump outside the file", who)
            return
    rep.dist["mdx frames"][bucket(nframes)] += 1
    rep.dist["mdx vertices"][bucket(nxyz)] += 1
    rep.dist["mdx sub-objects"][nobj] += 1
    if nobj > 8:
        rep.flag("more than 8 sub-objects (invisible_objects is a byte)", who)
    if nobj > 32:
        rep.flag("more than 32 sub-objects (mask bit shift overflows)", who)
    if nframes > 1024:
        rep.flag("more than 1024 frames (sfx framemask covers 1024)", who)

    # per-vertex sub-object numbers
    # per-vertex dword: a bit mask (1 << n), not the draw sub-object number; a 7-object body uses only 1, 2, 4
    # (INFERRED: body regions, e.g. for damage / pain skins)
    vinfo = struct.unpack_from("<%di" % nxyz, d, ovinfo)
    vals = collections.Counter(vinfo)
    rep.dist["mdx distinct vertexinfo masks"][len(vals)] += 1
    if 0 in vals:
        rep.flag("vertexinfo mask 0 on some vertices", who)
    if any(v & (v - 1) for v in vals):
        rep.flag("vertexinfo with more than one bit set", who)
    if any(v >= (1 << 8) for v in vals):
        rep.flag("vertexinfo bit above 7", who)

    # command list with object numbers
    obj_seen = collections.Counter()
    parse_glcmds(d, oglcmds, nglcmds, nxyz, True, who, rep, obj_seen)
    if any(not 0 <= o < max(nobj, 1) for o in obj_seen):
        rep.flag("glcmd sub-object number outside 0..num_subobjects-1", who)
    if nobj > 1 and len(obj_seen) < nobj:
        rep.flag("sub-object with no triangles in the command list", who)

    # sfx emitters
    if nsfxent:
        rep.stats["mdx with sfx emitters"] += 1
        for k in range(nsfxdef):
            rep.dist["sfx define sprite types"][struct.unpack_from("<i", d, osfxdef + 0x44 * k)[0]] += 1
        for k in range(nsfxent):
            vtx, dfn, kind = struct.unpack_from("<3i", d, osfxent + 0x8c * k)
            rep.dist["sfx entry kinds"][kind] += 1
            if not 0 <= dfn < nsfxdef:
                rep.flag("sfx entry define index out of range", who)
            lim = nxyz if kind == 0 else ntris
            if kind not in (0, 1):
                rep.flag(f"sfx entry kind {kind} (0 vertex, 1 triangle expected)", who)
            elif not 0 <= vtx < lim:
                rep.flag("sfx entry vertex/triangle out of range", who)
    elif nsfxdef:
        rep.flag("sfx defines but no entries", who)

    # bbox frames: mins <= maxs
    for k in range(nobj * nframes):
        mn = struct.unpack_from("<3f", d, obbox + 0x18 * k)
        mx = struct.unpack_from("<3f", d, obbox + 0x18 * k + 12)
        if any(a > b for a, b in zip(mn, mx)):
            rep.flag("bbox frame with mins > maxs", who)
            break
    if odist and odist != oend:
        rep.stats["mdx with ofs_dist data before ofs_end"] += 1
    check_frames(d, oframes, nframes, framesize, nxyz, who, rep)
    check_skins(d, oskins, nskins, who, rep, assets)


def bucket(n):
    for b in (1, 2, 10, 50, 100, 200, 500, 1000, 2000):
        if n <= b:
            return f"<={b}"
    return ">2000"


def check_limits(rep, who, nxyz, ntris, nframes, nskins, skinheight, md2=True):
    if nxyz > MAX_VERTS:
        rep.flag("num_xyz > 2048 (load error)", who)
    if ntris > MAX_TRIANGLES:
        rep.flag("num_tris > 4096", who)
    if nframes > MAX_FRAMES:
        rep.flag("num_frames > 512 (md2 load error)" if md2 else "num_frames > 512 (allowed for mdx)", who)
    if nskins > MAX_SKINS:
        rep.flag("num_skins > 64", who)
    if skinheight > 480:
        rep.flag("skin taller than 480 (load error)", who)
    if nframes == 1:
        rep.stats["single-frame models"] += 1


def check_skins(d, oskins, nskins, who, rep, assets):
    rep.dist["skins per model"][nskins] += 1
    for k in range(nskins):
        name = d[oskins + 64 * k:oskins + 64 * (k + 1)].split(b"\0", 1)[0].decode("latin-1")
        ext = os.path.splitext(name)[1].lower() or "(none)"
        rep.dist["skin file types"][ext] += 1
        a = skin_alpha(None, assets, name)
        if a is None:
            if name.lower().replace("\\", "/") not in assets:
                rep.flag("skin file not found in the install", who)
        elif a:
            rep.flag("skin with alpha channel (translucent / reflection trigger)", who)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gamedir")
    ap.add_argument("--list", type=int, default=6, help="example models per oddity")
    a = ap.parse_args()

    # pass 1: index every asset (name -> first 18 bytes, enough for TGA headers) and collect models
    assets = {}
    models = []
    for label, top, name, src in iter_files(a.gamedir):
        if isinstance(src, str):
            if name.endswith((".md2", ".mdx")):
                with open(src, "rb") as f:
                    data = f.read()
                models.append((label, name, data))
                assets.setdefault(name, data[:18])
            elif name.endswith((".tga", ".pcx")):
                with open(src, "rb") as f:
                    assets.setdefault(name, f.read(18))
        else:
            if name.endswith((".md2", ".mdx")):
                models.append((label, name, src))
            assets.setdefault(name, src[:18])

    rep = Report()
    unique = {}
    for label, name, data in models:
        who = f"{label}:{name}"
        key = (name, len(data), hash(data))
        if key in unique:
            rep.stats["duplicate copies (same name and bytes)"] += 1
            continue
        unique[key] = who
        try:
            if data[:4] == b"IDP2":
                scan_md2(data, who, rep, assets)
            elif data[:4] == b"IDPX":
                scan_mdx(data, who, rep, assets)
            else:
                rep.flag(f"unknown ident {data[:4]!r}", who)
        except struct.error as e:
            rep.flag(f"parse error: {e}", who)

    print(f"model files found: {len(models)} ({len(unique)} unique)")
    for k, v in sorted(rep.stats.items()):
        print(f"  {k}: {v}")
    for name, c in sorted(rep.dist.items()):
        print(f"\n{name}:")
        for k, v in sorted(c.items(), key=lambda kv: str(kv[0])):
            print(f"  {k}: {v}")
    print("\noddities:")
    if not rep.odd:
        print("  none")
    for cat, who in sorted(rep.odd.items(), key=lambda kv: -len(kv[1])):
        print(f"  {cat}: {len(who)}")
        for w in who[:a.list]:
            print(f"      {w}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
