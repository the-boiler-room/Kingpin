"""pbr_ref.py: the numpy reference of the pbr materials (design doc section 22), written from the glTF 2.0 specification (appendix B, the
BRDF as its sample code combines the terms; 3.9.x for the material inputs), Karis 2014 (EnvBRDFApprox) and the light mapping of design 22.1,
not from the shader. Compares the tiles of `r_pbrtest` (tools/models/mkgltf_pbr.py's case file) with the values it computes.

    python tools/models/pbr_ref.py brdf  OUTDIR PREFIX [--gamma G]     BRDF tiles against the reference (centre 8 x 8 mean, per channel)
    python tools/models/pbr_ref.py dl    OUTDIR PREFIX [--gamma G]     dynamic lights per pixel against the reference (three falloffs)
    python tools/models/pbr_ref.py pairs OUTDIR PREFIX                  normal-map orientation pairs: mapped flat quad against the real tilt
    python tools/models/pbr_ref.py anchors OUTDIR PREFIX                pbr against retail planes at the table anchors
    python tools/models/pbr_ref.py dent OUTDIR PREFIX                   the texgen convention check (the lower rim of the dent bright)
OUTDIR: mkgltf_pbr.py's output (sets.json); the pictures are OUTDIR/px/PREFIX_NNN.tga with PREFIX_index.txt. G: the vid_gamma of the run.
"""
import json, math, os, struct, sys
import numpy as np

PI = math.pi


# ---------------------------------------------------------------- colour (IEC 61966-2-1)

def lin(x):
    x = np.asarray(x, dtype=np.float64)
    return np.where(x <= 0.04045, x / 12.92, ((np.maximum(x, 0) + 0.055) / 1.055) ** 2.4)


def enc(x):
    x = np.clip(np.asarray(x, dtype=np.float64), 0, 1)
    return np.where(x <= 0.0031308, 12.92 * x, 1.055 * x ** (1 / 2.4) - 0.055)


def gamma_curve(x, g):
    """the vid_gamma curve of the upload tables (gammatable), continuous: ((x 255 + 0.5) / 255.5) ^ g"""
    return np.clip(((np.asarray(x) * 255 + 0.5) / 255.5) ** g, 0, 1) if g != 1 else np.asarray(x, dtype=np.float64)


def factor(f, g):
    """a colour factor of a pbr material: display (sRGB-encoded), the vid_gamma curve, back to linear (design 22.1 decision 3)"""
    return lin(gamma_curve(enc(f), g))


# ---------------------------------------------------------------- glTF 2.0 appendix B

def brdf_terms(N, V, L, base, metal, rough):
    """returns (diffuse, specular) of one light, each per unit radiance, already multiplied by pi * N.L (so a white Lambertian surface facing
    the light returns 1): f = mix (fresnel_mix (0.04, base / pi, V D), F_metal V D, metallic)"""
    N, V, L = (np.asarray(v, dtype=np.float64) for v in (N, V, L))
    NL = float(np.dot(N, L))
    if NL <= 0:
        return np.zeros(3), np.zeros(3)
    NV = float(np.clip(np.dot(N, V), 0, 1))
    H = (L + V) / np.linalg.norm(L + V)
    NH = float(np.clip(np.dot(N, H), 0, 1))
    VH = abs(float(np.dot(V, H)))
    rough = max(rough, 0.045)
    a = rough * rough
    a2 = a * a
    D = a2 / (PI * (NH * NH * (a2 - 1) + 1) ** 2)
    vv = NL * math.sqrt(NV * NV * (1 - a2) + a2) + NV * math.sqrt(NL * NL * (1 - a2) + a2)
    Vis = 0.5 / vv if vv > 0 else 0.0
    base = np.asarray(base, dtype=np.float64)
    fd = 0.04 + 0.96 * (1 - VH) ** 5                         # dielectric Fresnel (ior 1.5)
    fm = base + (1 - base) * (1 - VH) ** 5                   # conductor Fresnel (f0 = base colour)
    dielectric_diffuse = (1 - fd) * base / PI
    dielectric_spec = fd * Vis * D
    metal_spec = fm * Vis * D
    diffuse = (1 - metal) * dielectric_diffuse
    spec = (1 - metal) * dielectric_spec + metal * metal_spec
    return diffuse * PI * NL, spec * PI * NL


DFG_A = [0.70433653, 0.081904194, -0.024523457, -0.015756065, 0.010826082, -0.0011995771, -0.05186135, -0.4030163, 0.089752218, 0.021991247, -0.020059215, 0.0035798192, -0.097944593, 0.018409471, -0.051277571, 0.0073229699, 0.0067792791, -0.0028920784, 0.0012566997, 0.013016337, 0.0087552422, -0.01624058, 0.0043954008, 0.00040559939, 0.015137312, -0.0058331504, 0.011401406, 0.0057078761, -0.0074014624, 0.0023616546, -0.003921719, 0.0053626107, -0.0064954989, 0.0043760627, 0.0011790466, -0.0015576244]
DFG_B = [0.12575074, -0.17621231, 0.045253945, 0.015358548, -0.011906289, 0.0015419626, -0.15648048, 0.22415848, -0.062610787, -0.019866097, 0.018206459, -0.0031261959, 0.050555061, -0.080136025, 0.033951881, 0.001134438, -0.0082727544, 0.0029126916, -0.002163963, 0.0090853376, -0.013426981, 0.007434834, 0.00021852683, -0.0014869005, -0.0060138469, 0.0065973651, 0.0032733774, -0.0065668298, 0.0029744373, -4.6324334e-05, 0.0025994796, -0.0035799792, -8.2757881e-05, 0.0025262776, -0.0019534938, 0.00044540342]


def env_brdf_approx(rough, nv):
    """the engine's split-sum fit (tools/models/pbr_dfgfit.py: a Chebyshev fit to appendix B's integrals; the role of Karis 2014's
    EnvBRDFApprox): (scale of F0, bias)"""
    x = (2 * min(max(rough, 0.045), 1.0) - 1.045) / 0.955
    y = (2 * min(max(math.sqrt(max(nv, 0)), math.sqrt(0.02)), 1.0) - (math.sqrt(0.02) + 1)) / (1 - math.sqrt(0.02))
    tx, ty = [1.0, x], [1.0, y]
    for k in range(2, 6):
        tx.append(2 * x * tx[-1] - tx[-2])
        ty.append(2 * y * ty[-1] - ty[-2])
    a = sum(DFG_A[i * 6 + j] * tx[i] * ty[j] for i in range(6) for j in range(6))
    b = sum(DFG_B[i * 6 + j] * tx[i] * ty[j] for i in range(6) for j in range(6))
    return a, b


def env_brdf_karis(rough, nv):
    """Karis 2014, EnvBRDFApprox (for the record: fitted to UE4's BRDF, not appendix B's)"""
    c0 = np.array([-1, -0.0275, -0.572, 0.022])
    c1 = np.array([1, 0.0425, 1.04, -0.04])
    r = rough * c0 + c1
    a004 = min(r[0] * r[0], 2 ** (-9.28 * nv)) * r[0] + r[1]
    return a004 * -1.04 + r[2], a004 * 1.04 + r[3]


# ---------------------------------------------------------------- the light mapping (design 22.1)

def light_set(mode, s=None, amb_disp=0.05, lights=(), ldir0=None):
    """-> (ambient function A (N) [per channel], A_side, [(direction, radiance)])"""
    if mode == "table":
        s = np.asarray(s, dtype=np.float64)
        peak = np.minimum(2 * s, 1)
        l0 = np.asarray(ldir0, dtype=np.float64)
        R = lin(peak) - lin(0.5 * peak)
        return (lambda N: lin(0.5 * peak * (1 + 0.3 * min(float(np.dot(N, l0)), 0)))), lin(0.5 * peak), [(l0, R)]
    if mode == "flat":
        A = lin(np.minimum(np.asarray(s, dtype=np.float64), 1))
        return (lambda N: A), A, []
    A = lin(np.full(3, amb_disp))
    out = []
    for d, c in lights:
        out.append((np.asarray(d, dtype=np.float64), lin(np.minimum(amb_disp + np.asarray(c, dtype=np.float64), 1)) - A))
    return (lambda N: A), A, out


def shade(N, V, base, metal, rough, Afun, lights, emis=0, Aside=None, ao=1.0, envshape=1.0, env_strength=1.0):
    """the pixel (encoded 0..1) of the pbr program for a unit normal N, view V: the lights (appendix B), the ambient diffuse
    c_diff (1 - Fenv_dielectric) A (N) ao and the ambient specular (F0 a + b) A_side envshape ao (env strength) (design 22.6; env = none:
    envshape 1), the 1999 ceiling on the diffuse, emission, the encode"""
    N = np.asarray(N, dtype=np.float64)
    V = np.asarray(V, dtype=np.float64)
    base = np.asarray(base, dtype=np.float64)
    cdiff = base * (1 - metal)
    f0 = 0.04 * (1 - metal) + base * metal
    A = Afun(N)
    E = np.array(A, dtype=np.float64)
    dif = np.zeros(3)
    spe = np.zeros(3)
    for L, R in lights:
        d, s = brdf_terms(N, V, L, base, metal, rough)
        NL = float(np.dot(N, L))
        if NL > 0:
            E = E + R * NL
        dif += d * R
        spe += s * R
    nv = float(np.clip(np.dot(N, V), 0, 1))
    a, b = env_brdf_approx(rough, nv)
    dif += cdiff * (1 - (0.04 * a + b)) * A * ao
    if Aside is None:
        Aside = A
    spe += (f0 * a + b) * Aside * envshape * ao * env_strength
    dif *= np.minimum(E, 1) / np.maximum(E, 1e-6)
    return enc(dif + spe + emis)


# ---------------------------------------------------------------- pictures

def read_tga(path):
    d = open(path, "rb").read()
    idlen = d[0]
    w, h, bpp, desc = struct.unpack_from("<HHBB", d, 12)
    n = bpp // 8
    px = np.frombuffer(d[18 + idlen:18 + idlen + w * h * n], dtype=np.uint8).reshape(h, w, n)
    if not (desc & 0x20):
        px = px[::-1]
    return px[:, :, [2, 1, 0]].astype(np.float64)          # BGR -> RGB, top row first


def load(outdir, prefix):
    idx = open(os.path.join(outdir, "px", prefix + "_index.txt")).read().splitlines()
    models, cur = {}, None
    for line in idx:
        p = line.split()
        if p[0] == "model":
            cur = os.path.splitext(os.path.basename(p[2]))[0]
            models[cur] = {"pic": os.path.join(outdir, "px", "%s_%s.tga" % (prefix, p[1])), "tiles": []}
        elif p[0] == "tile" and cur:
            models[cur]["tiles"].append(p[2])
    return models


def tiles_of(m, size=64):
    img = read_tga(m["pic"])
    return {name: img[:, k * size:(k + 1) * size] for k, name in enumerate(m["tiles"])}


def centre(tile, r=4):
    h, w = tile.shape[:2]
    return tile[h // 2 - r:h // 2 + r, w // 2 - r:w // 2 + r].reshape(-1, 3).mean(axis=0)


def cases_of(outdir):
    """model -> {tile name: (eye, mode, args)} from the case file"""
    out, cur = {}, None
    for line in open(os.path.join(outdir, "cases.txt")).read().splitlines():
        p = line.split()
        if not p:
            continue
        if p[0] == "model":
            cur = os.path.splitext(os.path.basename(p[1]))[0]
            out[cur] = {}
        elif p[0] == "tile":
            eye = np.array([float(x) for x in p[2:5]])
            eye /= np.linalg.norm(eye)
            mode = p[5]
            vals = [float(x) for x in (p[6:p.index("dl")] if "dl" in p else p[6:])]
            out[cur][p[1]] = (eye, mode, vals)
    return out


def brdf(outdir, prefix, g):
    sets = json.load(open(os.path.join(outdir, "sets.json")))
    models = load(outdir, prefix)
    cases = cases_of(outdir)
    worst, rows = 0, []
    for name, d in sets.items():
        if d["kind"] != "brdf" or name not in models:
            continue
        tl = tiles_of(models[name])
        base = factor(np.array(d["base"]), g)
        for tname, (eye, mode, v) in cases[name].items():
            L = np.array(v[1:4])
            Afun, Aside, lights = light_set("dir", lights=[(L / np.linalg.norm(L), v[4:7])])
            ref = shade(np.array(d["n"], dtype=np.float64), eye, base, d["metal"], d["rough"], Afun, lights) * 255
            got = centre(tl[tname])
            diff = np.abs(got - ref).max()
            worst = max(worst, diff)
            rows.append((name, tname, ref, got, diff))
    bad = [r for r in rows if r[4] > 2]
    for r in sorted(rows, key=lambda r: -r[4])[:8]:
        print("  %-24s %-10s ref %6.1f %6.1f %6.1f  got %6.1f %6.1f %6.1f  diff %.2f" % (r[0], r[1], *r[2], *r[3], r[4]))
    print("brdf: %d tiles, worst difference %.2f / 255 (limit 2), %d over the limit" % (len(rows), worst, len(bad)))
    return 1 if bad else 0


def dl(outdir, prefix, g):
    """design 22.5: one dynamic light per tile, the centre pixel at the model's origin; the three falloffs of `dlight response`"""
    sets = json.load(open(os.path.join(outdir, "sets.json")))
    models = load(outdir, prefix)
    cases = cases_of_dl(outdir)
    worst, rows = 0, []
    for name, d in sets.items():
        if d["kind"] != "dl" or name not in models:
            continue
        tl = tiles_of(models[name])
        base = factor(np.array(d["base"]), g)
        N = np.array(d["n"], dtype=np.float64)
        for tname, (eye, lights) in cases[name].items():
            lp, I, col = lights[0]
            Afun, Aside, _ = light_set("dir", lights=[])
            # the centre 8 x 8 pixels see a small square of the plane: the falloff (the world one peaks under the light) is averaged over the
            # points those pixels see (pixel centres, the field of view 1.25 degrees over 64 pixels, the eye 1024 units away along `eye`)
            E = eye * 1024.0
            up = np.cross(eye, [1.0, 0, 0]) if abs(eye[0]) < 0.9 else np.cross(eye, [0, 1.0, 0])
            up /= np.linalg.norm(up)
            rt = np.cross(-eye, up)
            px = math.tan(math.radians(1.25 / 2)) * 2 / 64
            acc, a0 = np.zeros(3), None
            for i in range(8):
                for j in range(8):
                    ray = -eye + (i - 3.5) * px * rt + (j - 3.5) * px * up
                    t = -E[2] / ray[2]
                    p = E + t * ray                  # on the plane z = 0
                    dd = lp - p
                    dist = np.linalg.norm(dd)
                    if d["resp"] == "world":
                        fdist = float(np.dot(dd, N))
                        frad = I - abs(fdist)
                        fd = np.linalg.norm(dd - N * fdist)
                        a = ((frad - fd) / frad) ** 2 if frad > 0 and fd < frad else 0.0
                    else:
                        a = max((I - dist) / (128.0 if d["resp"] == "linear128" else 256.0), 0.0)
                    if a0 is None and i == 4 and j == 4:
                        a0 = a
                    V = (E - p) / np.linalg.norm(E - p)
                    acc += shade(N, V, base, d["metal"], d["rough"], Afun, [(dd / dist, lin(a * np.asarray(col)))]) * 255
            ref = acc / 64
            a = a0
            got = centre(tl[tname])
            diff = np.abs(got - ref).max()
            worst = max(worst, diff)
            rows.append((name, tname, ref, got, diff, a))
    for r in rows:
        print("  %-18s %-4s falloff %.4f  ref %6.1f %6.1f %6.1f  got %6.1f %6.1f %6.1f  diff %.2f" % (r[0], r[1], r[5], *r[2], *r[3], r[4]))
    bad = [r for r in rows if r[4] > 2]
    print("dl: %d tiles, worst difference %.2f / 255 (limit 2), %d over the limit" % (len(rows), worst, len(bad)))
    return 1 if bad else 0


def cases_of_dl(outdir):
    out, cur = {}, None
    for line in open(os.path.join(outdir, "cases.txt")).read().splitlines():
        p = line.split()
        if not p:
            continue
        if p[0] == "model":
            cur = os.path.splitext(os.path.basename(p[1]))[0]
            out[cur] = {}
        elif p[0] == "tile" and "dl" in p:
            eye = np.array([float(x) for x in p[2:5]])
            eye /= np.linalg.norm(eye)
            lights = []
            i = p.index("dl")
            while i < len(p) and p[i] == "dl":
                v = [float(x) for x in p[i + 1:i + 8]]
                lights.append((np.array(v[0:3]), v[3], v[4:7]))
                i += 8
            out[cur][p[1]] = (eye, lights)
    return out


def pairs(outdir, prefix):
    models = load(outdir, prefix)
    fails, worst = 0, 0
    for name in sorted(models):
        if not name.startswith("nrm_"):
            continue
        ref = "nrmref_" + name[4:]
        if ref not in models:
            continue
        a, b = tiles_of(models[name]), tiles_of(models[ref])
        for t in a:
            # the centre 24 x 24 (edges excluded: the tilted reference quad's silhouette differs)
            ca, cb = a[t][20:44, 20:44], b[t][20:44, 20:44]
            d = np.abs(ca - cb).max()
            worst = max(worst, d)
            ok = d <= 2
            fails += not ok
            print("  %-3s %-20s %-6s max difference %.0f  mean %s vs %s" % ("ok" if ok else "BAD", name, t, d, np.round(ca.reshape(-1, 3).mean(0), 1), np.round(cb.reshape(-1, 3).mean(0), 1)))
    print("pairs: worst %.0f / 255 (limit 2), %d failures" % (worst, fails))
    return 1 if fails else 0


def anchors(outdir, prefix):
    models = load(outdir, prefix)
    worst = 0
    for nname in ("facing", "across", "away"):
        p, r = models.get("anchor_%s_pbr" % nname), models.get("anchor_%s_retail" % nname)
        if not p or not r:
            continue
        tp, tr = tiles_of(p), tiles_of(r)
        for t in tp:
            cp, cr = centre(tp[t]), centre(tr[t])
            print("  %-7s %-10s pbr %6.1f %6.1f %6.1f  retail %6.1f %6.1f %6.1f  diff %+.1f" % (nname, t, *cp, *cr, (cp - cr).max() if abs((cp - cr).max()) > abs((cp - cr).min()) else (cp - cr).min()))
    return 0


def dent(outdir, prefix):
    models = load(outdir, prefix)
    t = tiles_of(models["dent"])["up"]
    mk = tiles_of(models["dent_marker"])["up"]
    # the marker (same quad and view) is black in the top half of its image, white in the bottom half: it says which way up the image runs on
    # the screen (rows or columns, which end), without assuming the view's orientation
    mrow, mcol = mk[32, :, :].mean(axis=1), mk[:, 32, :].mean(axis=1)
    if abs(mrow[8] - mrow[-8]) > abs(mcol[8] - mcol[-8]):
        line, mline = t[32, :, :].mean(axis=1), mrow
    else:
        line, mline = t[:, 32, :].mean(axis=1), mcol
    if mline[8] > mline[-8]:
        line = line[::-1]            # now the line runs from the top of the image (dark half of the marker) to the bottom
    flat = line[2]
    upper = line[:32].min()
    lower = line[32:].max()
    print("dent: the line through the centre from the top of the image (toward the light) to the bottom: %s" % " ".join("%.0f" % c for c in line[::2]))
    ok = lower > flat + 5 and upper < flat - 5
    print("dent: flat %.0f; lower rim brightest %.0f, upper rim darkest %.0f: %s" % (flat, lower, upper,
          "the lower rim is bright (OpenGL / +Y up, as glTF specifies and texgen writes)" if ok else "UNEXPECTED"))
    return 0 if ok else 1


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    g = float(sys.argv[sys.argv.index("--gamma") + 1]) if "--gamma" in sys.argv else 1.0
    cmd, outdir, prefix = a[0], a[1], a[2]
    if cmd == "brdf":
        return brdf(outdir, prefix, g)
    if cmd == "dl":
        return dl(outdir, prefix, g)
    if cmd == "pairs":
        return pairs(outdir, prefix)
    if cmd == "anchors":
        return anchors(outdir, prefix)
    if cmd == "dent":
        return dent(outdir, prefix)
    if cmd == "furnace":
        return furnace(outdir, prefix)
    if cmd == "occ":
        return occ(outdir, prefix, g)
    if cmd == "env":
        return env(outdir, prefix)
    if cmd == "maps":
        # maps OUTDIR PREFIX_1,PREFIX_2 GAMMA_1,GAMMA_2
        return maps(outdir, prefix.split(","), [float(x) for x in a[3].split(",")])
    if cmd == "blender":
        return blender(outdir, prefix)
    if cmd == "sheets":
        # sheets OUTDIR PREFIX PREFIX_ALT OUT_A.png OUT_B.png
        return sheets(outdir, prefix, a[3], a[4], a[5])
    print(__doc__)
    return 2


# ---------------------------------------------------------------- design 22.6: the ambient terms

def hammersley(n):
    i = np.arange(n, dtype=np.uint64)
    b = i.copy()
    b = ((b << 16) | (b >> 16)) & 0xFFFFFFFF
    b = (((b & 0x55555555) << 1) | ((b & 0xAAAAAAAA) >> 1)) & 0xFFFFFFFF
    b = (((b & 0x33333333) << 2) | ((b & 0xCCCCCCCC) >> 2)) & 0xFFFFFFFF
    b = (((b & 0x0F0F0F0F) << 4) | ((b & 0xF0F0F0F0) >> 4)) & 0xFFFFFFFF
    b = (((b & 0x00FF00FF) << 8) | ((b & 0xFF00FF00) >> 8)) & 0xFFFFFFFF
    return (i + 0.5) / n, b.astype(np.float64) / 4294967296.0


def hemisphere(N, V, base, metal, rough, n=1 << 16):
    """the integral over the hemisphere of the appendix-B BRDF times N.L for a uniform environment of radiance 1, per channel: (diffuse,
    specular). Normal along +z, V in the x-z plane (the tests' setting). The diffuse part by cosine-weighted samples, the specular part by
    sampling the half vector from D (n.h) (exact for sharp lobes)"""
    nv = float(np.clip(V[2], 0, 1))
    V = np.array([math.sqrt(max(0, 1 - nv * nv)), 0, nv])
    base = np.asarray(base, dtype=np.float64)
    u, w = hammersley(n)
    r = max(rough, 0.045)
    a2 = (r * r) ** 2
    # specular: H from D (n.h), L = reflect (-V, H); weight V D N.L / pdf_L = Vis N.L 4 V.H / N.H
    phi = 2 * PI * w
    ct = np.sqrt((1 - u) / (1 + (a2 - 1) * u))
    st = np.sqrt(1 - ct * ct)
    H = np.stack([st * np.cos(phi), st * np.sin(phi), ct], -1)
    VH = (H * V).sum(-1)
    L = 2 * VH[:, None] * H - V
    NL = L[:, 2]
    ok = (NL > 0) & (VH > 0)
    vv = NL * np.sqrt(nv * nv * (1 - a2) + a2) + nv * np.sqrt(NL * NL * (1 - a2) + a2)
    Vis = 0.5 / np.maximum(vv, 1e-12)
    wt = np.where(ok, Vis * NL * 4 * VH / np.maximum(H[:, 2], 1e-12), 0)
    s5 = (1 - np.abs(VH)) ** 5
    out_s = np.zeros(3)
    for k in range(3):
        F = (1 - metal) * (0.04 + 0.96 * s5) + metal * (base[k] + (1 - base[k]) * s5)
        out_s[k] = (F * wt).mean()
    # diffuse: L cosine-distributed (pdf N.L / pi): (1 - F_d (V.H)) c_diff / pi N.L / pdf = (1 - F_d) c_diff
    ct2 = np.sqrt(1 - u)
    st2 = np.sqrt(u)
    L2 = np.stack([st2 * np.cos(phi), st2 * np.sin(phi), ct2], -1)
    H2 = L2 + V
    H2 /= np.linalg.norm(H2, axis=-1)[:, None]
    fd = 0.04 + 0.96 * (1 - np.abs((H2 * V).sum(-1))) ** 5
    out_d = (1 - metal) * base * float((1 - fd).mean())
    return out_d, out_s


def sphere_rings(tile, nvs):
    """the sphere in a tile (background black): mean colour at the given N.V (rings about the centre, orthographic approximation)"""
    m = tile.sum(axis=2) > 0
    ys, xs = np.nonzero(m)
    cy, cx = (ys.min() + ys.max()) / 2, (xs.min() + xs.max()) / 2
    R = ((ys.max() - ys.min()) + (xs.max() - xs.min()) + 2) / 4
    yy, xx = np.mgrid[0:tile.shape[0], 0:tile.shape[1]]
    rr = np.sqrt((yy + 0.0 - cy) ** 2 + (xx + 0.0 - cx) ** 2)
    out = []
    for nv in nvs:
        r = R * math.sqrt(max(0, 1 - nv * nv))
        sel = (np.abs(rr - r) < 0.75) & m if r > 1 else (rr < 1.6) & m
        out.append(tile[sel].mean(axis=0))
    return out


def furnace(outdir, prefix):
    """env = none, lighting = flat (A = A_side = lin (0.5), a uniform environment): the engine against the hemisphere integral of the same BRDF;
    the error of the split-sum fit (EnvBRDFApprox) shows as the difference"""
    sets = json.load(open(os.path.join(outdir, "sets.json")))
    models = load(outdir, prefix)
    L = float(lin(0.5))
    nvs = (1.0, 0.7, 0.4)
    worst = 0
    for name, d in sorted(sets.items()):
        if d["kind"] != "furnace" or name not in models:
            continue
        rings = sphere_rings(tiles_of(models[name])["flat"], nvs)
        for nv, got in zip(nvs, rings):
            V = np.array([math.sqrt(1 - nv * nv), 0, nv])
            hd, hs = hemisphere((0, 0, 1.0), V, (1, 1, 1), d["metal"], d["rough"])
            ref = (hd + hs) * L
            # the fit itself, computed here (no GPU): c_diff (1 - (0.04 a + b)) A + (F0 a + b) A_side
            a, b = env_brdf_approx(d["rough"], nv)
            f0 = 1.0 if d["metal"] else 0.04
            fit = ((1 - d["metal"]) * (1 - (0.04 * a + b)) + (f0 * a + b)) * L
            g_lin = float(lin(got.mean() / 255))
            err_fit = fit / ref[0] - 1
            err_eng = g_lin / ref[0] - 1
            worst = max(worst, abs(err_eng))
            print("  %-18s N.V %.1f  integral %.4f  fit %.4f (%+.1f %%)  engine %.4f (%+.1f %%)" % (name, nv, ref[0], fit, 100 * err_fit, g_lin, 100 * err_eng))
    print("furnace: the largest error of the engine against the hemisphere integral %.1f %% (a property of the fit; a failure above 10 %%)" % (100 * worst))
    return 1 if worst > 0.10 else 0


def occ(outdir, prefix, g):
    sets = json.load(open(os.path.join(outdir, "sets.json")))
    models = load(outdir, prefix)
    worst = 0
    for name, d in sorted(sets.items()):
        if d["kind"] != "occ" or name not in models:
            continue
        got = centre(tiles_of(models[name])["flat"])
        ao = 1 + d["strength"] * (d["ao"] - 1)
        base = factor(np.array(d["base"]), g)
        A = lin(np.full(3, 0.5))
        a, b = env_brdf_approx(d["rough"], 1.0)
        col = base * (1 - d["metal"]) * (1 - (0.04 * a + b)) * A * ao + (0.04 * a + b) * A * ao
        ref = enc(col) * 255
        diff = np.abs(got - ref).max()
        worst = max(worst, diff)
        print("  %-10s strength %.1f  ao %.3f  ref %6.1f %6.1f %6.1f  got %6.1f %6.1f %6.1f  diff %.2f" % (name, d["strength"], ao, *ref, *got, diff))
    a, b = tiles_of(models["occdir_with"])["dir"], tiles_of(models["occdir_without"])["dir"]
    dd = np.abs(a - b).max()
    print("  occlusion and direct light (lighting ambient = 0, one strong light): with the map against without, max difference %.0f (identical: %s)" % (dd, dd == 0))
    print("occ: worst %.2f / 255 (limit 2)" % worst)
    return 1 if worst > 2 or dd > 0 else 0


def env(outdir, prefix):
    models = load(outdir, prefix)
    for e in ("none", "engine", "path"):
        t = tiles_of(models["env_" + e])["flat"]
        m = t.sum(axis=2) > 0
        v = t[m]
        print("  env = %-6s sphere: mean %s, std %s" % (e, np.round(v.mean(0), 1), np.round(v.std(0), 1)))
    return 0


# ---------------------------------------------------------------- design 22.8: maps and factors, the Blender round trip, the sheets

def gammatable(i, g):
    """the upload table of the vid_gamma cvar (GL_InitImages): int (255 ((i + 0.5) / 255.5) ^ g + 0.5), identity at 1"""
    i = np.asarray(i, dtype=np.float64)
    return i if g == 1 else np.clip(np.floor(255 * ((i + 0.5) / 255.5) ** g + 0.5), 0, 255)


def maps(outdir, prefixes, gammas):
    """emission pairs, baseColorFactor against a baked texture, a base colour texture under vid_gamma (computed), a data material that
    vid_gamma must not change; one run per gamma (prefixes and gammas in the same order)"""
    sets = json.load(open(os.path.join(outdir, "sets.json")))
    worst, bad = 0, 0
    data = []
    for prefix, g in zip(prefixes, gammas):
        models = load(outdir, prefix)
        flat = lambda n: centre(tiles_of(models[n])["flat"])
        off = flat("mf_emis_off")
        for n in ("mf_emis_f", "mf_emis_t"):
            d = sets[n]
            E = factor(np.array(d["factor"]), g)
            if d["tex"]:
                E = E * lin(gammatable(np.array(d["tex"]), g) / 255)
            ref = enc(lin(off / 255) + E) * 255
            got = flat(n)
            diff = np.abs(got - ref).max()
            worst = max(worst, diff)
            print("  gamma %-4g %-10s emission %s  off %s  ref %s  got %s  diff %.2f" % (g, n, np.round(E, 4), np.round(off, 1), np.round(ref, 1), np.round(got, 1), diff))
        a, b = flat("mf_bcf_factor"), flat("mf_bcf_baked")
        diff = np.abs(a - b).max()
        worst = max(worst, diff)
        print("  gamma %-4g baseColorFactor %s against the same colour baked into a texture %s: diff %.2f" % (g, np.round(a, 1), np.round(b, 1), diff))
        d = sets["mf_gamma_colour"]
        base = lin(gammatable(np.array(d["tex"]), g) / 255)
        Afun, Aside, lights = light_set("flat", s=0.5)
        ref = shade((0, 0, 1), (0, 0, 1), base, d["metal"], d["rough"], Afun, lights) * 255
        got = flat("mf_gamma_colour")
        diff = np.abs(got - ref).max()
        worst = max(worst, diff)
        print("  gamma %-4g base colour texture %s through the vid_gamma table: ref %s  got %s  diff %.2f" % (g, d["tex"], np.round(ref, 1), np.round(got, 1), diff))
        data.append(read_tga(models["mf_gamma_data"]["pic"]))
    dd = max(np.abs(x - data[0]).max() for x in data[1:]) if len(data) > 1 else 0
    print("  the data material (metallic-roughness and normal maps, black base colour) at every vid_gamma: max difference %.0f (identical: %s)" % (dd, dd == 0))
    print("maps: worst %.2f / 255 (limit 2)" % worst)
    return 1 if worst > 2 or dd > 0 else 0


def interior(tile, margin=8):
    return tile[margin:-margin, margin:-margin]


def blender(outdir, prefix, limit_map=3.0, limit_tan=1.0):
    """the Blender round trip (mkblender_pbr.py): the baked low-poly plane (with and without TANGENT) against the high-poly geometry it was
    baked from, per tile: mean absolute difference over the interior (8 pixels in from the edges), and the two exports against each other"""
    models = load(outdir, prefix)
    size = int(open(os.path.join(outdir, "cases.txt")).readline().split()[1])
    hi = tiles_of(models["bl_high"], size)
    fails = 0
    for low in ("bl_low_tan", "bl_low_notan"):
        lo = tiles_of(models[low], size)
        for t in sorted(hi):
            m = np.abs(interior(lo[t]) - interior(hi[t])).mean()
            mx = np.abs(interior(lo[t]) - interior(hi[t])).max()
            fails += m > limit_map
            print("  %-13s against bl_high, tile %-6s mean abs difference %.2f / 255 (max %.0f; limit on the mean %.1f)" % (low, t, m, mx, limit_map))
    a, b = tiles_of(models["bl_low_tan"], size), tiles_of(models["bl_low_notan"], size)
    for t in sorted(a):
        m = np.abs(interior(a[t]) - interior(b[t])).mean()
        mx = np.abs(interior(a[t]) - interior(b[t])).max()
        fails += m > limit_tan
        print("  with TANGENT against without (MikkTSpace at load), tile %-6s mean abs difference %.2f / 255 (max %.0f; limit on the mean %.1f)" % (t, m, mx, limit_tan))
    print("blender: %d over the limit" % fails)
    return 1 if fails else 0


def write_png(path, rgb):
    """an RGB uint8 array (h, w, 3) -> PNG (standard library zlib)"""
    import zlib
    h, w = rgb.shape[:2]
    raw = b"".join(b"\0" + rgb[y].astype(np.uint8).tobytes() for y in range(h))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def sheets(outdir, prefix, prefix_alt, outpng_a, outpng_b):
    """the author's sheets (mkgltf_pbr.py --sheets): rows the rough dielectric sphere, the dark metal sphere, the dented plane; per light point
    0.2, 0.5, 1.0 a group of three tiles. (a): retail | the light mapping of design 22.1 | decode every light and add (r_pbrlightalt 1).
    (b): retail | env = engine | env = none. Labels with Pillow when it is installed (otherwise a legend file beside the PNG)"""
    m0, m1 = load(outdir, prefix), load(outdir, prefix_alt)
    size = int(open(os.path.join(outdir, "cases.txt")).readline().split()[1])
    lps = ("lp020", "lp050", "lp100")
    objs = (("diel", "rough dielectric sphere"), ("metal", "dark metal sphere"), ("dent", "dented plane"))
    gap, ggap, top, left = 4, 24, 40, 170
    for out, cols, title in ((outpng_a, (("retail", m0, "retail"), ("pbr", m0, "mapping 22.1"), ("pbr", m1, "decode + add")), "sheet (a): the light mapping"),
                             (outpng_b, (("retail", m0, "retail"), ("pbr", m0, "env engine"), ("envnone", m0, "env none")), "sheet (b): env = engine / none")):
        W = left + len(lps) * (3 * size + 2 * gap) + (len(lps) - 1) * ggap + 8
        H = top + len(objs) * (size + gap + 18) + 8
        img = np.full((H, W, 3), 40, dtype=np.uint8)
        labels = [(8, 8, title)]
        for r, (o, oname) in enumerate(objs):
            y = top + r * (size + gap + 18) + 18
            labels.append((8, y + size // 2 - 6, oname))
            for gi, lp in enumerate(lps):
                x0 = left + gi * (3 * size + 2 * gap + ggap)
                if r == 0:
                    labels.append((x0, top - 14, "light point %.1f" % (int(lp[2:]) / 100.0)))
                for ci, (variant, mm, cname) in enumerate(cols):
                    t = tiles_of(mm["sheet_%s_%s" % (o, variant)], size)[lp]
                    x = x0 + ci * (size + gap)
                    img[y:y + size, x:x + size] = np.clip(t, 0, 255).astype(np.uint8)
                    labels.append((x + 2, y - 14, cname))
        try:
            from PIL import Image, ImageDraw
            im = Image.fromarray(img)
            dr = ImageDraw.Draw(im)
            for x, y, t in labels:
                dr.text((x, y), t, fill=(230, 230, 230))
            im.save(out)
        except ImportError:
            write_png(out, img)
            open(out + ".txt", "w").write("\n".join("%d %d %s" % l for l in labels) + "\n")
        print("sheet:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
