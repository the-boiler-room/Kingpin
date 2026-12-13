"""pbr_dfgfit.py: the split-sum scale and bias of glTF 2.0 appendix B's specular BRDF (Trowbridge-Reitz D, height-correlated Smith V, Schlick
Fresnel), integrated over the hemisphere for a uniform environment (importance sampled), and the analytic fit the engine uses for them: Chebyshev
polynomials T_i (roughness) T_j (sqrt N.V), i, j = 0..5, one linear least-squares fit (design doc section 22.6). numpy only. Run once; the
coefficients it prints go into the pbr fragment shader (gl_rmgpu.c, DFGA / DFGB) and tools/models/pbr_ref.py (DFG_A / DFG_B).

    python tools/models/pbr_dfgfit.py

Karis's EnvBRDFApprox (Unreal Engine 4, "Physically Based Shading on Mobile", 2014) was fitted to UE4's BRDF (Schlick-Smith G); against appendix B
its coefficients are off by up to 51 % (metal) and 79 % (dielectric specular), and its functional form cannot fit appendix B within 10 %: printed
for the record.
"""
import math
import numpy as np


PI = math.pi


def hammersley(n):
    i = np.arange(n, dtype=np.uint32)
    b = i.copy()
    b = ((b << 16) | (b >> 16)) & 0xFFFFFFFF
    b = (((b & 0x55555555) << 1) | ((b & 0xAAAAAAAA) >> 1)) & 0xFFFFFFFF
    b = (((b & 0x33333333) << 2) | ((b & 0xCCCCCCCC) >> 2)) & 0xFFFFFFFF
    b = (((b & 0x0F0F0F0F) << 4) | ((b & 0xF0F0F0F0) >> 4)) & 0xFFFFFFFF
    b = (((b & 0x00FF00FF) << 8) | ((b & 0xFF00FF00) >> 8)) & 0xFFFFFFFF
    return (i + 0.5) / n, b.astype(np.float64) / 4294967296.0


def dfg(rough, nv, n=1 << 16):
    """(A, B): the hemisphere integrals of V D (1 - s5) N.L and V D s5 N.L, s5 = (1 - V.H)^5, by importance sampling the half vector from
    D (n.h) (Karis 2013's IntegrateBRDF with appendix B's height-correlated V); F0 A + B is the specular albedo"""
    r = max(rough, 0.045)
    a = r * r
    a2 = a * a
    u, v = hammersley(n)
    phi = 2 * PI * v
    ct = np.sqrt((1 - u) / (1 + (a2 - 1) * u))
    st = np.sqrt(1 - ct * ct)
    H = np.stack([st * np.cos(phi), st * np.sin(phi), ct], -1)
    V = np.array([math.sqrt(max(0, 1 - nv * nv)), 0, nv])
    VH = (H * V).sum(-1)
    L = 2 * VH[:, None] * H - V
    NL = L[:, 2]
    NH = H[:, 2]
    ok = (NL > 0) & (VH > 0)
    vv = NL * np.sqrt(nv * nv * (1 - a2) + a2) + nv * np.sqrt(NL * NL * (1 - a2) + a2)
    Vis = 0.5 / np.maximum(vv, 1e-12)
    # V D N.L / pdf_L, pdf_L = D NH / (4 VH)
    w = np.where(ok, Vis * NL * 4 * VH / np.maximum(NH, 1e-12), 0)
    s5 = (1 - np.abs(VH)) ** 5
    return float((w * (1 - s5)).mean()), float((w * s5).mean())


def form(p, rough, nv):
    """Karis's EnvBRDFApprox with the coefficients p: (scale of F0, bias)"""
    rough = np.asarray(rough, dtype=np.float64)[..., None]
    nv = np.asarray(nv, dtype=np.float64)
    r = rough * np.array(p[0:4]) + np.array(p[4:8])
    a004 = np.minimum(r[..., 0] * r[..., 0], 2 ** (p[8] * nv)) * r[..., 0] + r[..., 1]
    return a004 * p[9] + r[..., 2], a004 * p[10] + r[..., 3]


KARIS = [-1, -0.0275, -0.572, 0.022, 1, 0.0425, 1.04, -0.04, -9.28, -1.04, 1.04]


R0, R1 = 0.045, 1.0                     # the fit's domain: roughness (clamped to it), sqrt (N.V)
S0, S1 = math.sqrt(0.02), 1.0


def basis(r, nv):
    """the fit's terms: Chebyshev polynomials T_i (x) T_j (y), i, j = 0..5, x the roughness and y sqrt (N.V) mapped to -1..1 (small,
    well-conditioned coefficients: float arithmetic in the shader)"""
    x = (2 * np.clip(np.asarray(r, dtype=np.float64), R0, R1) - (R0 + R1)) / (R1 - R0)
    y = (2 * np.clip(np.sqrt(np.asarray(nv, dtype=np.float64)), S0, S1) - (S0 + S1)) / (S1 - S0)
    tx = [np.ones_like(x), x]
    ty = [np.ones_like(y), y]
    for k in range(2, 6):
        tx.append(2 * x * tx[-1] - tx[-2])
        ty.append(2 * y * ty[-1] - ty[-2])
    return np.stack([tx[i] * ty[j] for i in range(6) for j in range(6)], -1)


def main():
    rs = np.linspace(0.045, 1.0, 32)
    nvs = np.linspace(0.02, 1.0, 32)
    G = np.array([[dfg(r, v) for v in nvs] for r in rs])
    R, Vv = np.meshgrid(rs, nvs, indexing="ij")
    X = basis(R, Vv).reshape(-1, 36)
    A, B = G[..., 0].ravel(), G[..., 1].ravel()
    # one linear least-squares system: the relative error of the metal albedo (A + B) and of the dielectric specular albedo (0.04 A + B)
    wm, wd = 1 / (A + B), 1 / (0.04 * A + B)
    M = np.vstack([np.hstack([X * wm[:, None], X * wm[:, None]]), np.hstack([0.04 * X * wd[:, None], X * wd[:, None]])])
    y = np.ones(2 * len(A))
    c = np.linalg.lstsq(M, y, rcond=None)[0]
    ca, cb = c[:36], c[36:]
    fa, fb = X @ ca, X @ cb
    print("Chebyshev fit (T_i (roughness) T_j (sqrt N.V), i, j = 0..5) on 32 x 32 points, roughness 0.045..1, N.V 0.02..1:")
    print("  worst relative error: metal %.2f %%, dielectric specular %.2f %%" % (100 * abs((fa + fb) / (A + B) - 1).max(), 100 * abs((0.04 * fa + fb) / (0.04 * A + B) - 1).max()))
    ka, kb = form(KARIS, R.ravel(), Vv.ravel())
    print("  Karis 2014 on the same points: metal %.2f %%, dielectric specular %.2f %%" % (100 * abs((ka + kb) / (A + B) - 1).max(), 100 * abs((0.04 * ka + kb) / (0.04 * A + B) - 1).max()))
    print("CA = [%s]" % ", ".join("%.8g" % x for x in ca))
    print("CB = [%s]" % ", ".join("%.8g" % x for x in cb))
    for r in (0.1, 0.5, 1.0):
        for v in (1.0, 0.7, 0.4):
            Aa, Bb = dfg(r, v)
            x = basis(r, v)
            a, b = float(x @ ca), float(x @ cb)
            k1, k2 = form(KARIS, r, v)
            print("  rough %.1f nv %.1f: metal integral %.4f fit %.4f (%+.2f %%) Karis %.4f (%+.1f %%); dielectric specular %.4f fit %.4f (%+.2f %%)" % (
                r, v, Aa + Bb, a + b, 100 * ((a + b) / (Aa + Bb) - 1), k1 + k2, 100 * ((k1 + k2) / (Aa + Bb) - 1), 0.04 * Aa + Bb, 0.04 * a + b, 100 * ((0.04 * a + b) / (0.04 * Aa + Bb) - 1)))


if __name__ == "__main__":
    main()
