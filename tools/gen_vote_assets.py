"""Generate retail-calibrated Vote-O-Matic 3D Pawn-O-Matic UI textures and bake
them as PNG-Sub-filtered + raw-DEFLATE (RFC 1951) compressed C arrays into:
    src/engine/client/cl_vote_assets.h

Assets generated:
  1. vom_neon_sign    (544x128 RGBA): Curved matte-black arch rail + arched glowing
                                      warm-amber 'Vote-O-Matic' neon tubes & bloom
  2. vom_neon_font    (384x96  RGBA): Glowing crimson-red script neon glyph atlas
                                      (ASCII 32..95, 16x4 cells of 24x24) + advance table
  3. vom_metal        (192x192 RGB):  1:1 seamless retail Kingpin Pawn-O-Matic weathered
                                      olive-gray steel with burnt-ochre rust patina
  4. vom_card_rest    (256x48  RGB):  EVENLY LIT resting slate-sage split-flap card
                                      (identical top & bottom brightness, 1-2px hairline seam)
  5. vom_card_sel     (256x48  RGB):  EVENLY LIT selected split-flap card with soft left
                                      ruby glow fading rightward (ZERO vertical accent strip!)
  6. vom_ruby_off     (48x48   RGB):  Recessed iron socket + dark 3D faceted ruby dome
  7. vom_ruby_on      (48x48   RGB):  Recessed socket + glowing bright crimson ruby dome
  8. vom_sort_btn     (192x38  RGB):  Raised 3D beveled weathered brass/pewter push button
  9. vom_sort_btn_hov (192x38  RGB):  Hover-lit raised 3D beveled push button
 10. vom_odom_cell    (40x48   RGB):  Mechanical odometer drum wheel with sprocket notches
 11. vom_rivet        (24x24   RGBA): Darkened recessed iron hex rivet with soot/rust halo

Usage:
    python tools/gen_vote_assets.py [--preview-dir <dir>]
"""
import argparse
import math
import os
import zlib
import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import distance_transform_edt, gaussian_filter

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(SCRIPT_DIR)
OUT_HEADER = os.path.join(REPO_ROOT, "src", "engine", "client", "cl_vote_assets.h")

PAWN_ASSETS_DIR = r"C:\Users\eayoc\.gemini\antigravity\brain\614b0126-ffce-4109-91ab-c026ad4ca875\scratch\pawn_assets"
FONT_DIR = r"C:\Windows\Fonts"
FONT_SEGOESC = os.path.join(FONT_DIR, "segoescb.ttf")
FONT_SEGOEPRB = os.path.join(FONT_DIR, "segoeprb.ttf")


# ---------------------------------------------------------------------------
# PERIODIC / SEAMLESS NOISE & RETAIL PAWN-O-MATIC MATERIAL CALIBRATION
# ---------------------------------------------------------------------------
def periodic_value_noise(w, h, gx, gy, seed):
    rng = np.random.default_rng(seed)
    g = rng.random((gy, gx), dtype=np.float32)
    y = np.linspace(0, gy, h, endpoint=False, dtype=np.float32)
    x = np.linspace(0, gx, w, endpoint=False, dtype=np.float32)
    yi = np.floor(y).astype(np.int32)
    xi = np.floor(x).astype(np.int32)
    yi1 = (yi + 1) % gy
    xi1 = (xi + 1) % gx
    yf = y - yi
    xf = x - xi
    u = xf * xf * (3.0 - 2.0 * xf)
    v = yf * yf * (3.0 - 2.0 * yf)
    g00 = g[yi[:, None], xi[None, :]]
    g10 = g[yi[:, None], xi1[None, :]]
    g01 = g[yi1[:, None], xi[None, :]]
    g11 = g[yi1[:, None], xi1[None, :]]
    return (g00 * (1.0 - u[None, :]) + g10 * u[None, :]) * (1.0 - v[:, None]) + \
           (g01 * (1.0 - u[None, :]) + g11 * u[None, :]) * v[:, None]


def periodic_fbm(w, h, octaves, seed):
    acc = np.zeros((h, w), dtype=np.float32)
    tot = 0.0
    for i, (gx, gy, amp) in enumerate(octaves):
        acc += periodic_value_noise(w, h, gx, gy, seed + i * 53) * amp
        tot += amp
    return acc / tot


def mirror_block(patch, tw, th):
    hx = max(1, tw // 2)
    hy = max(1, th // 2)
    p = cv2.resize(patch, (hx, hy), interpolation=cv2.INTER_CUBIC)
    top = np.concatenate([p, p[:, ::-1]], axis=1)
    bot = top[::-1, :]
    blk = np.concatenate([top, bot], axis=0)
    if blk.shape[0] != th or blk.shape[1] != tw:
        blk = cv2.resize(blk, (tw, th), interpolation=cv2.INTER_CUBIC)
    return blk


def kp_lift(arr, gamma=0.50, gain=(1.04, 1.00, 0.92)):
    g = np.array(gain, dtype=np.float32)[None, None, :]
    return np.clip(np.power(np.clip(arr, 1e-4, 1.0), gamma) * g, 0.0, 1.0)


def load_retail_patches():
    def load_rgb(name):
        p = os.path.join(PAWN_ASSETS_DIR, name)
        return np.array(Image.open(p).convert("RGB"), dtype=np.float32) / 255.0

    sf = load_rgb("menu_mdx_skin_frame.png")
    slot8 = load_rgb("menu_mdx_slot8.png")

    # Strictly border-free mottled olive-gray & burnt-ochre steel swatches from Xatrix's skin_frame.pcx!
    # Patch A: upper-right clean weathered steel (y=24..102, x=112..164)
    # Patch B: inner recessed clean flat steel plate (y=124..190, x=122..140)
    # Patch C: left-middle oxidized steel between rivets & text bar (y=58..194, x=32..60)
    # Patch D: top-middle steel between SELECTION and COST (y=16..44, x=82..126)
    slat_clean = kp_lift(slot8[35:49, 24:232], gamma=0.48, gain=(0.94, 1.03, 0.94))
    # Flatten any vertical gradient inside the raw PCX slat crop so resting cards are 100% evenly lit
    row_means = slat_clean.mean(axis=(1, 2), keepdims=True)
    slat_clean = np.clip(slat_clean * (row_means.mean() / np.maximum(row_means, 0.05)), 0.0, 1.0)

    return {
        "sf_a": kp_lift(sf[24:102, 112:164], gamma=0.49, gain=(1.03, 1.00, 0.92)),
        "sf_b": kp_lift(sf[26:98, 116:162], gamma=0.49, gain=(1.04, 1.00, 0.92)),
        "sf_c": kp_lift(sf[62:188, 36:58], gamma=0.50, gain=(1.05, 0.99, 0.89)),
        "sf_d": kp_lift(sf[18:42, 84:124], gamma=0.48, gain=(1.03, 1.00, 0.92)),
        "slat": slat_clean,
    }


# ---------------------------------------------------------------------------
# 1. SEAMLESS RETAIL PAWN-O-MATIC WEATHERED STEEL (128x128 POW2 RGB, ZERO SEAMS!)
# ---------------------------------------------------------------------------
def gen_vom_metal(patches, size=128):
    w = h = size
    ta = np.roll(mirror_block(patches["sf_a"], w, h), shift=37, axis=1)
    tb = np.roll(mirror_block(np.rot90(patches["sf_b"]), w, h), shift=71, axis=0)
    tc = np.roll(np.roll(mirror_block(patches["sf_c"], w, h), shift=113, axis=1), shift=43, axis=0)
    td = np.roll(mirror_block(patches["sf_d"], w, h), shift=19, axis=1)

    m1 = periodic_fbm(w, h, [(2, 2, 0.50), (4, 4, 0.32), (8, 8, 0.18)], seed=101)
    m2 = periodic_fbm(w, h, [(2, 2, 0.48), (6, 6, 0.34), (12, 12, 0.18)], seed=118)
    base = (
        ta * (0.34 + 0.18 * m1[..., None])
        + td * (0.24 + 0.16 * (1.0 - m2[..., None]))
        + tc * (0.16 + 0.14 * m2[..., None])
        + tb * 0.18
    )

    # Smooth any subtle residual low-frequency luminance imbalance before adding organic rust
    target_mid = np.array([0.365, 0.352, 0.302], dtype=np.float32)
    cur_mid = base.mean(axis=(0, 1))
    base = base * (target_mid / np.maximum(cur_mid, 0.05))[None, None, :]

    luma = base.mean(axis=2, keepdims=True)
    base = np.clip(luma + (base - luma) * 1.12, 0.0, 1.0)
    mean_l = float(luma.mean())
    base = np.clip(mean_l + (base - mean_l) * 1.08, 0.0, 1.0)

    # Subtle periodic rolled-steel brush wear (gentle enough to compress cleanly!)
    fine_h = periodic_value_noise(w, h, 8, 32, seed=131)
    fine_v = periodic_value_noise(w, h, 32, 8, seed=147)
    base *= (0.91 + 0.09 * fine_h[..., None] + 0.07 * fine_v[..., None])

    # Authentic organic burnt-ochre rust patina clouds + subtle charcoal soot mottling
    rust_broad = periodic_fbm(w, h, [(3, 3, 0.48), (6, 6, 0.34), (12, 12, 0.18)], seed=191)
    rust_fleck = periodic_fbm(w, h, [(8, 8, 0.58), (18, 18, 0.42)], seed=237)

    fleck_pat = np.clip(
        np.clip(rust_broad - 0.47, 0.0, 1.0) * (0.62 + 0.85 * rust_fleck) * 1.42,
        0.0, 0.74
    )
    soot_speck = np.clip((0.35 - rust_fleck) * 2.0, 0.0, 0.38) * 0.42

    ochre_warm = np.array([0.36, 0.21, 0.085], dtype=np.float32)[None, None, :]
    umber_dark = np.array([0.20, 0.13, 0.068], dtype=np.float32)[None, None, :]
    soot_col = np.array([0.095, 0.092, 0.076], dtype=np.float32)[None, None, :]

    rust_col = np.where((rust_fleck > 0.50)[..., None], ochre_warm, umber_dark)
    base = base * (1.0 - fleck_pat[..., None] * 0.65) + rust_col * (fleck_pat[..., None] * 0.65)
    base = base * (1.0 - soot_speck[..., None] * 0.50) + soot_col * (soot_speck[..., None] * 0.50)

    # Light periodic gentle denoise (0.5px wrap blur) keeps crisp tactile metal while improving deflate 2x!
    for c in range(3):
        base[..., c] = gaussian_filter(base[..., c], sigma=0.55, mode="wrap")

    return (np.clip(base, 0.0, 1.0) * 255.0).astype(np.uint8)


# ---------------------------------------------------------------------------
# 2. EVENLY LIT SPLIT-FLAP CARD PLATES (256x48 RGB)
#    CRITICAL USER REQUIREMENT: Top and bottom halves MUST have IDENTICAL
#    resting brightness with ONLY a subtle 1-2px dark center hairline seam!
# ---------------------------------------------------------------------------
def gen_vom_card(patches, selected=False, w=256, h=48):
    slat = patches["slat"]
    half_h = h // 2
    half_strip = cv2.resize(slat, (w, half_h), interpolation=cv2.INTER_CUBIC)
    strip = np.concatenate([half_strip, half_strip[::-1, :]], axis=0)

    # Calibrate directly to retail Pawn-O-Matic dusty slate-sage green
    target_sage = np.array([0.292, 0.324, 0.282], dtype=np.float32)
    cur_m = strip.mean(axis=(0, 1))
    strip = np.clip(strip * (target_sage / np.maximum(cur_m, 0.04))[None, None, :], 0.0, 1.0)

    # Horizontally-brushed symmetric micro-grain (mirrored top/bottom -> 100% even!)
    wear_half = periodic_fbm(w, half_h, [(4, 2, 0.58), (12, 3, 0.42)], seed=404 if not selected else 419)
    wear = np.concatenate([wear_half, wear_half[::-1, :]], axis=0)

    yy = np.arange(h, dtype=np.float32)[:, None]
    dist_mid = np.abs(yy - (h - 1) * 0.5)
    fine_grain = 0.985 + 0.015 * np.cos(dist_mid * 1.4)

    # Tiny symmetric 2px outer frame lip (identical top and bottom!)
    edge_sym = np.minimum(yy, (h - 1) - yy)
    rim_shade = np.clip(0.84 + 0.16 * (edge_sym / 2.5), 0.84, 1.0)

    col = strip * fine_grain[..., None] * (0.93 + 0.13 * wear[..., None]) * rim_shade[..., None]

    if selected:
        # Evenly lifted bright sage-pewter with warm ruby backlight spilling softly
        # from the left ruby dome (fading smoothly rightward; ZERO vertical accent bar!)
        col = col * np.array([1.22, 1.20, 1.12], dtype=np.float32)[None, None, :]
        xx = np.linspace(0.0, 1.0, w, dtype=np.float32)[None, :]
        glow = np.exp(-xx * 5.6) * 0.34
        col[..., 0] = np.clip(col[..., 0] + glow * 0.96, 0.0, 1.0)
        col[..., 1] = np.clip(col[..., 1] + glow * 0.14, 0.0, 1.0)
        col[..., 2] = np.clip(col[..., 2] + glow * 0.08, 0.0, 1.0)

    # Crisp 1-2px dark center split-flap hinge hairline seam ONLY (y = 23, 24)
    col[half_h - 1, :, :] *= 0.38
    col[half_h, :, :] *= 0.38

    arr = (np.clip(col, 0.0, 1.0) * 255.0).astype(np.uint8)
    im = Image.fromarray(arr, "RGB")
    dr = ImageDraw.Draw(im)

    # Tiny symmetric darkened mechanical hinge pin dimples at far left & right ends
    for rx in (4, w - 5):
        for ry in (half_h - 7, half_h + 6):
            dr.ellipse((rx - 1, ry - 1, rx + 1, ry + 1), fill=(22, 26, 22), outline=(66, 74, 62))

    # Crisp 1px dark perimeter outline
    dr.rectangle((0, 0, w - 1, h - 1), outline=(22, 26, 21), width=1)
    out = np.array(im, dtype=np.uint8)

    # Verify strict resting top/bottom luminance parity!
    top_luma = float(out[2:half_h - 2].mean())
    bot_luma = float(out[half_h + 2:h - 2].mean())
    assert abs(top_luma - bot_luma) < 0.8, f"Uneven card lighting! top={top_luma:.2f} bot={bot_luma:.2f}"
    return out


# ---------------------------------------------------------------------------
# 3. RECESSED RUBY INDICATOR BUTTONS (48x48 RGB, OFF & ON)
# ---------------------------------------------------------------------------
def gen_vom_ruby(lit=False, size=48):
    s = size * 2
    y, x = np.mgrid[0:s, 0:s].astype(np.float32)
    xn = (x / (s - 1)) * 2.0 - 1.0
    yn = (y / (s - 1)) * 2.0 - 1.0
    r = np.sqrt(xn * xn + yn * yn)

    img = np.zeros((s, s, 3), dtype=np.float32)
    top_w = (yn < -0.68) & (np.abs(xn) < -yn)
    bot_w = (yn > 0.68) & (np.abs(xn) < yn)
    lft_w = (xn < -0.68) & (np.abs(yn) <= -xn)
    rgt_w = (xn > 0.68) & (np.abs(yn) <= xn)

    if lit:
        img[:, :] = np.array([0.48, 0.05, 0.03], dtype=np.float32)
        img[top_w] = np.array([0.36, 0.04, 0.02], dtype=np.float32)
        img[bot_w] = np.array([0.82, 0.16, 0.08], dtype=np.float32)
        img[lft_w] = np.array([0.44, 0.06, 0.03], dtype=np.float32)
        img[rgt_w] = np.array([0.66, 0.11, 0.06], dtype=np.float32)
    else:
        img[:, :] = np.array([0.065, 0.060, 0.048], dtype=np.float32)
        img[top_w] = np.array([0.050, 0.045, 0.035], dtype=np.float32)
        img[bot_w] = np.array([0.24, 0.21, 0.16], dtype=np.float32)
        img[lft_w] = np.array([0.085, 0.078, 0.060], dtype=np.float32)
        img[rgt_w] = np.array([0.19, 0.17, 0.13], dtype=np.float32)

    collar = (r < 0.73) & (r >= 0.56)
    img[collar] = np.array([0.16, 0.04, 0.025] if lit else [0.045, 0.04, 0.03], dtype=np.float32)

    lens = r < 0.58
    rn = np.clip(r / 0.58, 0.0, 1.0)
    nz = np.sqrt(np.clip(1.0 - rn * rn, 0.0, 1.0))
    ang = np.arctan2(yn, xn)
    facet = 0.94 + 0.06 * np.cos(ang * 8.0)
    hd = np.sqrt((xn + 0.20) ** 2 + (yn + 0.22) ** 2)

    if lit:
        core = np.clip(1.0 - rn * 0.56, 0.0, 1.0) ** 0.72 * facet
        spec = np.exp(-(hd / 0.18) ** 2)
        hot = np.exp(-(r / 0.36) ** 2)
        img[lens, 0] = np.clip(0.62 + 0.42 * core + 0.38 * hot + 0.40 * spec, 0, 1)[lens]
        img[lens, 1] = np.clip(0.06 + 0.24 * core + 0.36 * hot + 0.78 * spec, 0, 1)[lens]
        img[lens, 2] = np.clip(0.03 + 0.09 * core + 0.18 * hot + 0.68 * spec, 0, 1)[lens]
    else:
        shade = np.clip(0.16 + 0.84 * (nz ** 1.45) * (0.76 - 0.35 * yn), 0, 1) * facet
        spec = np.exp(-(hd / 0.14) ** 2) * 0.58
        img[lens, 0] = np.clip(0.08 + 0.48 * shade + 0.52 * spec, 0, 1)[lens]
        img[lens, 1] = np.clip(0.015 + 0.045 * shade + 0.32 * spec, 0, 1)[lens]
        img[lens, 2] = np.clip(0.015 + 0.035 * shade + 0.28 * spec, 0, 1)[lens]

    img[0:3, :] *= 0.42
    img[:, 0:3] *= 0.42
    img[-3:, :] = np.clip(img[-3:, :] * 1.35 + 0.07, 0, 1)
    img[:, -3:] = np.clip(img[:, -3:] * 1.25 + 0.05, 0, 1)

    im = Image.fromarray((np.clip(img, 0, 1) * 255.0).astype(np.uint8), "RGB")
    im = im.resize((size, size), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 4. RAISED 3D BEVELED CLICKABLE SORT / ACTION BUTTON (192x38 RGB)
# ---------------------------------------------------------------------------
def gen_vom_sort_btn(metal_rgb, hover=False, w=192, h=38):
    W, H = w * 2, h * 2
    # Crop a clean horizontal brushed slice of the borderless metal
    src = cv2.resize(metal_rgb[:96, :], (W, H), interpolation=cv2.INTER_CUBIC).astype(np.float32)
    yy = np.linspace(0.0, 1.0, H, dtype=np.float32)[:, None]
    cap_grad = (1.30 - 0.34 * yy)
    brass_tint = np.array([1.34, 1.22, 0.96] if hover else [1.20, 1.10, 0.88], dtype=np.float32)[None, None, :]
    col = np.clip(src * cap_grad[..., None] * brass_tint, 0, 255).astype(np.uint8)
    im = Image.fromarray(col, "RGB")
    dr = ImageDraw.Draw(im)

    dr.rectangle((0, 0, W - 1, H - 1), outline=(14, 12, 9), width=3)
    top_hi = (242, 226, 182) if hover else (216, 200, 158)
    in_hi = (196, 178, 136) if hover else (168, 152, 116)
    dr.line([(3, H - 4), (3, 3), (W - 4, 3)], fill=top_hi, width=4)
    dr.line([(7, H - 8), (7, 7), (W - 8, 7)], fill=in_hi, width=2)
    dr.line([(4, H - 4), (W - 4, H - 4), (W - 4, 4)], fill=(22, 18, 12), width=5)
    dr.line([(8, H - 8), (W - 8, H - 8), (W - 8, 8)], fill=(48, 40, 28), width=2)

    dr.rectangle((12, 10, W - 13, H - 11), outline=(66, 56, 38) if hover else (52, 44, 30), width=2)
    for rx in (20, W - 21):
        ry = H // 2
        dr.ellipse((rx - 4, ry - 4, rx + 4, ry + 4), fill=(26, 22, 16), outline=(168, 154, 118))

    im = im.resize((w, h), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 5. MECHANICAL ODOMETER DRUM CELL (40x48 RGB)
# ---------------------------------------------------------------------------
def gen_vom_odom_cell(w=40, h=48):
    W, H = w * 2, h * 2
    im = Image.new("RGB", (W, H), (14, 14, 12))
    dr = ImageDraw.Draw(im)

    yn = np.linspace(-1.0, 1.0, H, dtype=np.float32)[:, None]
    cyl = np.clip(np.cos(yn * math.pi * 0.46) ** 0.72, 0.22, 1.0)
    base_col = np.array([68, 84, 70], dtype=np.float32)
    drum_rgb = (cyl[..., None] * base_col[None, None, :]).astype(np.uint8)
    drum_im = Image.fromarray(np.repeat(drum_rgb, W, axis=1), "RGB")
    im.paste(drum_im, (0, 0))

    for ty in range(8, H - 8, 12):
        dr.rectangle((2, ty, 7, ty + 4), fill=(18, 22, 18))
        dr.rectangle((W - 8, ty, W - 3, ty + 4), fill=(18, 22, 18))

    arr = np.array(im, dtype=np.float32)
    sh_len = max(8, int(H * 0.22))
    sh = np.linspace(0.42, 1.0, sh_len, dtype=np.float32)[:, None, None]
    arr[:sh_len, :, :] *= sh
    im = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB")
    dr = ImageDraw.Draw(im)
    dr.rectangle((0, 0, W - 1, H - 1), outline=(18, 20, 16), width=2)
    dr.line([(2, H - 2), (W - 2, H - 2), (W - 2, 2)], fill=(90, 96, 82), width=1)
    im = im.resize((w, h), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 6. RETAIL DARKENED IRON HEX RIVET WITH SOOT/RUST HALO (24x24 RGBA)
# ---------------------------------------------------------------------------
def gen_vom_rivet(size=24):
    S = size * 3
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    dr = ImageDraw.Draw(im, "RGBA")
    cx, cy = S * 0.5, S * 0.5
    r = S * 0.22

    for i in range(6):
        t = i / 5.0
        pad = r * (0.35 + t * 1.35)
        a_soot = int(58 * ((1.0 - t) ** 1.35))
        dr.ellipse((cx - r - pad, cy - r - pad * 0.9, cx + r + pad, cy + r + pad * 1.05),
                   fill=(24, 18, 11, a_soot))
    for i in range(3):
        alpha = int(38 - i * 10)
        pad = r * (0.45 + i * 0.35)
        dr.ellipse((cx - r - pad, cy - r - pad * 0.6, cx + r + pad, cy + r + pad * 0.95),
                   fill=(58, 34, 13, alpha))

    dr.ellipse((cx - r * 1.32, cy - r * 1.32, cx + r * 1.32, cy + r * 1.32), fill=(12, 11, 8, 240))
    pts = [(cx + math.cos(math.radians(k * 60 + 15)) * r,
            cy + math.sin(math.radians(k * 60 + 15)) * r) for k in range(6)]
    dr.polygon(pts, fill=(46, 44, 36, 255), outline=(14, 12, 9, 255))
    dr.line([pts[3], pts[4], pts[5], pts[0]], fill=(104, 98, 82, 225), width=max(1, int(r * 0.24)))
    dr.line([pts[0], pts[1], pts[2], pts[3]], fill=(12, 10, 8, 245), width=max(1, int(r * 0.24)))
    dr.ellipse((cx - r * 0.42, cy - r * 0.42, cx + r * 0.42, cy + r * 0.42), fill=(26, 24, 19, 245))
    dr.line([(cx - r * 0.56, cy - r * 0.18), (cx + r * 0.56, cy + r * 0.18)],
            fill=(10, 9, 7, 245), width=max(1, int(r * 0.22)))

    im = im.resize((size, size), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 7. NEON TUBE SHADER HELPER (STRAIGHT ALPHA WITH BRIGHT NON-MUDDY BLOOM!)
# ---------------------------------------------------------------------------
def shade_neon_rgba(mask_u8, core_rgb, mid_rgb, rim_rgb, bloom_rgb, bloom_strength=0.92,
                    sigmas=(5.0, 15.0, 34.0), weights=(0.58, 0.42, 0.20), dilate_k=7):
    binary = (mask_u8 > 90).astype(np.uint8)
    dist = distance_transform_edt(binary).astype(np.float32)
    dmax = max(1.0, float(np.percentile(dist[binary > 0], 96))) if np.any(binary > 0) else 1.0
    dn = np.clip(dist / dmax, 0.0, 1.0)

    k_out = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (dilate_k, dilate_k))
    outer = cv2.dilate(binary, k_out, iterations=1)
    out_soft = gaussian_filter(outer.astype(np.float32), sigma=1.4)

    rim = np.array(rim_rgb, dtype=np.float32)[None, None, :]
    mid = np.array(mid_rgb, dtype=np.float32)[None, None, :]
    core = np.array(core_rgb, dtype=np.float32)[None, None, :]
    bcol = np.array(bloom_rgb, dtype=np.float32)[None, None, :]

    t_mid = np.clip(dn / 0.46, 0.0, 1.0)[..., None]
    t_core = np.clip((dn - 0.38) / 0.62, 0.0, 1.0)[..., None] ** 0.85
    inside_col = rim * (1.0 - t_mid) + mid * t_mid
    inside_col = inside_col * (1.0 - t_core) + core * t_core

    in_a = gaussian_filter(binary.astype(np.float32), sigma=0.75)
    tube_a = np.clip(out_soft * 0.86 + in_a, 0.0, 1.0)
    tube_rgb = (rim * 0.62) * (1.0 - in_a[..., None]) + inside_col * in_a[..., None]

    b_map = (
        gaussian_filter(in_a, sigma=sigmas[0]) * weights[0]
        + gaussian_filter(in_a, sigma=sigmas[1]) * weights[1]
        + gaussian_filter(in_a, sigma=sigmas[2]) * weights[2]
    ) * bloom_strength
    bloom_a = np.clip(b_map, 0.0, 0.72)

    out_a = tube_a + bloom_a * (1.0 - tube_a)
    denom = np.maximum(out_a, 1e-4)[..., None]
    premul = tube_rgb * tube_a[..., None] + bcol * (bloom_a * (1.0 - tube_a))[..., None]
    out_rgb = np.clip(premul / denom, 0.0, 255.0)
    # Zero imperceptible background noise (< 1.5% alpha) so DEFLATE packs huge clean runs
    out_a = np.where(out_a > 0.015, out_a, 0.0)
    out_rgb = np.where((out_a > 0.0)[..., None], out_rgb, bcol)
    return out_rgb, np.clip(out_a, 0.0, 1.0)


# ---------------------------------------------------------------------------
# 8. OVERHEAD CURVED MATTE-BLACK ARCH RAIL + AMBER NEON 'Vote-O-Matic' (544x128 RGBA)
# ---------------------------------------------------------------------------
def gen_vom_neon_sign(w=544, h=128):
    W, H = w * 2, h * 2  # 1088 x 256

    rail_im = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    drr = ImageDraw.Draw(rail_im, "RGBA")

    # Left/right ferrule endpoints at u = 64/1088 (~0.059) and u = 1024/1088 (~0.941)
    # Arch tucked cleanly behind the upper curve of 'Vote-O-Matic' matching v3 1:1!
    p_lx, p_rx = 64.0, W - 64.0
    arch_mid_y = 52.0
    arch_end_y = 170.0

    xs = np.linspace(p_lx, p_rx, 49)
    pts = []
    half_span = (p_rx - p_lx) * 0.5
    for x in xs:
        t = (x - W * 0.5) / half_span
        y = arch_mid_y + (arch_end_y - arch_mid_y) * (t * t)
        pts.append((float(x), float(y)))

    pts_sh = [(p[0], p[1] + 4.0) for p in pts]
    drr.line(pts_sh, fill=(8, 7, 6, 145), width=15)
    drr.line(pts, fill=(18, 18, 17, 252), width=12)
    pts_hi = [(p[0], p[1] - 2.0) for p in pts]
    drr.line(pts_hi, fill=(78, 76, 72, 210), width=3)

    for ex, ey in (pts[0], pts[-1]):
        drr.rectangle((ex - 10, ey - 9, ex + 10, ey + 10), fill=(24, 24, 22, 255), outline=(88, 84, 76, 235), width=2)
        drr.line([(ex - 7, ey - 6), (ex + 7, ey - 6)], fill=(120, 114, 104, 215), width=2)

    for frac in (-0.54, -0.18, 0.18, 0.54):
        sx = W * 0.5 + frac * half_span
        sy = arch_mid_y + (arch_end_y - arch_mid_y) * (frac * frac)
        drr.rectangle((sx - 5, sy - 7, sx + 5, sy + 12), fill=(20, 20, 19, 248), outline=(74, 72, 68, 215), width=2)

    for side in (-1, 1):
        p0 = (W * 0.5 + side * 172, 138)
        p1 = (W * 0.5 + side * 222, H - 6)
        drr.line([p0, p1], fill=(16, 15, 14, 238), width=6)
        drr.line([p0, p1], fill=(88, 82, 74, 205), width=2)
        drr.ellipse((p0[0] - 4, p0[1] - 4, p0[0] + 4, p0[1] + 4), fill=(26, 24, 22, 255), outline=(104, 96, 86, 220))

    rail_arr = np.array(rail_im, dtype=np.float32)

    tw, th = 900, 210
    m_main = Image.new("L", (tw, th), 0)
    dr = ImageDraw.Draw(m_main)
    f_main = ImageFont.truetype(FONT_SEGOESC, 114)

    parts = ["Vote", "O", "Matic"]
    widths = [dr.textbbox((0, 0), p, font=f_main)[2] - dr.textbbox((0, 0), p, font=f_main)[0] for p in parts]
    dot_gap = 38
    total_w = sum(widths) + dot_gap * 2
    cx = (tw - total_w) // 2
    base_y = 38
    for idx, p in enumerate(parts):
        bb = dr.textbbox((0, 0), p, font=f_main)
        dr.text((cx - bb[0], base_y), p, font=f_main, fill=255)
        cx += widths[idx]
        if idx < 2:
            dcx = cx + dot_gap // 2
            dcy = base_y + 72
            dr.ellipse((dcx - 10, dcy - 8, dcx + 10, dcy + 8), fill=255)
            cx += dot_gap

    k_main = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (6, 6))
    m_arr = cv2.dilate(np.array(m_main), k_main, iterations=1)

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    half_text = max(310.0, total_w * 0.52)
    xn = (xx - W * 0.5) / half_text
    arch_drop = 84.0 * (xn ** 2)
    slope = 2.0 * 84.0 * xn / half_text
    sx = (xx - (W - tw) * 0.5) + (yy - 82.0 - arch_drop) * slope * 0.52
    sy = (yy + 4.0 - arch_drop)
    arched = cv2.remap(m_arr, sx, sy, interpolation=cv2.INTER_LINEAR, borderValue=0)

    n_rgb, n_a = shade_neon_rgba(
        arched,
        core_rgb=(255, 248, 212),
        mid_rgb=(255, 148, 22),
        rim_rgb=(112, 42, 8),
        bloom_rgb=(255, 142, 24),
        bloom_strength=0.95,
        sigmas=(5.0, 15.0, 34.0),
        weights=(0.60, 0.44, 0.20),
        dilate_k=7,
    )

    r_rgb = rail_arr[..., :3]
    r_a = rail_arr[..., 3] / 255.0
    out_a = n_a + r_a * (1.0 - n_a)
    denom = np.maximum(out_a, 1e-4)[..., None]
    out_rgb = (n_rgb * n_a[..., None] + r_rgb * (r_a * (1.0 - n_a))[..., None]) / denom
    # Canonicalize fully transparent pixels to (0,0,0,0) for massive deflate compression!
    a_u8 = np.clip(out_a * 255.0, 0, 255).astype(np.uint8)
    rgb_u8 = np.clip(out_rgb, 0, 255).astype(np.uint8)
    rgba = np.concatenate([rgb_u8, a_u8[..., None]], axis=2)

    im = Image.fromarray(rgba, "RGBA").resize((w, h), Image.LANCZOS)
    out = np.array(im, dtype=np.uint8)
    zero_mask = out[..., 3] <= 3
    out[zero_mask] = 0
    return out


# ---------------------------------------------------------------------------
# 9. CRIMSON-RED NEON SUBTITLE GLYPH ATLAS (384x96 RGBA, ASCII 32..95)
# ---------------------------------------------------------------------------
def gen_vom_neon_font(cols=16, rows=4, cell_sz=24):
    SS = 2
    cs = cell_sz * SS
    W, H = cols * cs, rows * cs
    mask_im = Image.new("L", (W, H), 0)
    dr = ImageDraw.Draw(mask_im)
    fnt = ImageFont.truetype(FONT_SEGOEPRB, int(cs * 0.62))

    advances = []
    for idx in range(cols * rows):
        ch = chr(32 + idx)
        col = idx % cols
        row = idx // cols
        x0 = col * cs
        y0 = row * cs
        if ch == " ":
            advances.append(int(round(cell_sz * 0.42)))
            continue
        bb = dr.textbbox((0, 0), ch, font=fnt)
        gw = bb[2] - bb[0]
        gh = bb[3] - bb[1]
        tx = x0 + (cs - gw) // 2 - bb[0]
        ty = y0 + (cs - gh) // 2 - bb[1]
        dr.text((tx, ty), ch, font=fnt, fill=255)
        adv = max(7, min(cell_sz - 2, int(round((gw / float(SS)) + 2.5))))
        advances.append(adv)

    k = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3))
    m_arr = cv2.dilate(np.array(mask_im), k, iterations=1)

    rgb, a = shade_neon_rgba(
        m_arr,
        core_rgb=(255, 214, 198),
        mid_rgb=(255, 38, 28),
        rim_rgb=(96, 12, 10),
        bloom_rgb=(255, 42, 30),
        bloom_strength=0.92,
        sigmas=(2.0, 5.0, 9.5),
        weights=(0.64, 0.40, 0.14),
        dilate_k=3,
    )

    for r_i in range(rows):
        y_edge = r_i * cs
        a[y_edge:y_edge + 2, :] = 0.0
        a[y_edge + cs - 2:y_edge + cs, :] = 0.0
    for c_i in range(cols):
        x_edge = c_i * cs
        a[:, x_edge:x_edge + 2] = 0.0
        a[:, x_edge + cs - 2:x_edge + cs] = 0.0

    rgba = np.concatenate([
        np.clip(rgb, 0, 255).astype(np.uint8),
        np.clip(a * 255.0, 0, 255).astype(np.uint8)[..., None],
    ], axis=2)

    im = Image.fromarray(rgba, "RGBA").resize((cols * cell_sz, rows * cell_sz), Image.LANCZOS)
    out = np.array(im, dtype=np.uint8)
    out[out[..., 3] <= 3] = 0
    return out, advances


# ---------------------------------------------------------------------------
# LOSSLESS PNG-STYLE SUB FILTER + RAW-DEFLATE (RFC 1951) PACKER
# ---------------------------------------------------------------------------
def sub_filter_encode(arr):
    """Per-row horizontal byte delta per channel: out[x] = (in[x] - in[x-1]) & 0xff."""
    h, w, ch = arr.shape
    a = arr.astype(np.int16)
    out = np.empty_like(arr, dtype=np.uint8)
    out[:, 0, :] = arr[:, 0, :]
    out[:, 1:, :] = ((a[:, 1:, :] - a[:, :-1, :]) & 0xFF).astype(np.uint8)
    return out.tobytes()


def sub_filter_decode(raw_bytes, w, h, ch):
    buf = bytearray(raw_bytes)
    stride = w * ch
    for y in range(h):
        row_off = y * stride
        for i in range(ch, stride):
            buf[row_off + i] = (buf[row_off + i] + buf[row_off + i - ch]) & 0xFF
    return bytes(buf)


def deflate_raw(raw_bytes):
    co = zlib.compressobj(9, zlib.DEFLATED, -15)
    return co.compress(raw_bytes) + co.flush()


def format_c_bytes(name, data, cols=16):
    lines = [f"static const unsigned char {name}[{len(data)}] = {{"]
    for i in range(0, len(data), cols):
        chunk = data[i:i + cols]
        lines.append("\t" + ",".join(f"0x{b:02x}" for b in chunk) + ("," if i + cols < len(data) else ""))
    lines.append("};")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview-dir", default="", help="Optional directory to save preview PNGs of every baked texture")
    args = ap.parse_args()

    patches = load_retail_patches()

    metal = gen_vom_metal(patches, size=128)
    card_rest = gen_vom_card(patches, selected=False, w=256, h=48)
    card_sel = gen_vom_card(patches, selected=True, w=256, h=48)
    ruby_off = gen_vom_ruby(lit=False, size=48)
    ruby_on = gen_vom_ruby(lit=True, size=48)
    sort_btn = gen_vom_sort_btn(metal, hover=False, w=192, h=38)
    sort_btn_hov = gen_vom_sort_btn(metal, hover=True, w=192, h=38)
    odom_cell = gen_vom_odom_cell(w=40, h=48)
    rivet = gen_vom_rivet(size=24)
    neon_sign = gen_vom_neon_sign(w=512, h=120)
    neon_font, neon_adv = gen_vom_neon_font(cols=16, rows=4, cell_sz=24)

    # Gentle 6-bit quantization on large textures (invisible visually, ~2x better DEFLATE!)
    def q6(a):
        return (a & 0xFC).astype(np.uint8)

    neon_sign = q6(neon_sign)
    neon_font = q6(neon_font)
    metal = q6(metal)
    card_rest = q6(card_rest)
    card_sel = q6(card_sel)
    sort_btn = q6(sort_btn)
    sort_btn_hov = q6(sort_btn_hov)

    assets = [
        ("vom_neon_sign",    neon_sign,    4, 0),
        ("vom_neon_font",    neon_font,    4, 0),
        ("vom_metal",        metal,        3, 1),
        ("vom_card_rest",    card_rest,    3, 0),
        ("vom_card_sel",     card_sel,     3, 0),
        ("vom_ruby_off",     ruby_off,     3, 0),
        ("vom_ruby_on",      ruby_on,      3, 0),
        ("vom_sort_btn",     sort_btn,     3, 0),
        ("vom_sort_btn_hov", sort_btn_hov, 3, 0),
        ("vom_odom_cell",    odom_cell,    3, 0),
        ("vom_rivet",        rivet,        4, 0),
    ]

    if args.preview_dir:
        os.makedirs(args.preview_dir, exist_ok=True)
        for name, arr, ch, _ in assets:
            mode = "RGBA" if ch == 4 else "RGB"
            Image.fromarray(arr, mode).save(os.path.join(args.preview_dir, f"{name}.png"))

    out_lines = [
        "/*",
        " * cl_vote_assets.h: Auto-generated by tools/gen_vote_assets.py — DO NOT EDIT BY HAND.",
        " * Retail-calibrated 3D Pawn-O-Matic UI textures for Vote-O-Matic",
        " * (lossless PNG-Sub-filtered + raw RFC 1951 DEFLATE; inflated on demand via Inf_Buffer).",
        " */",
        "#ifndef CL_VOTE_ASSETS_H",
        "#define CL_VOTE_ASSETS_H",
        "",
        "#define VOM_NEON_FONT_COLS  16",
        "#define VOM_NEON_FONT_ROWS  4",
        "#define VOM_NEON_FONT_CELL  24",
        "",
        "static const unsigned char vom_neon_font_adv[64] = {",
        "\t" + ", ".join(str(v) for v in neon_adv[:16]) + ",",
        "\t" + ", ".join(str(v) for v in neon_adv[16:32]) + ",",
        "\t" + ", ".join(str(v) for v in neon_adv[32:48]) + ",",
        "\t" + ", ".join(str(v) for v in neon_adv[48:64]),
        "};",
        "",
        "typedef struct {",
        "\tconst char          *name;",
        "\tint                  width;",
        "\tint                  height;",
        "\tint                  channels;  /* 3 = RGB24 (expand A=255), 4 = RGBA32 */",
        "\tint                  repeat;    /* 1 = GL_REPEAT, 0 = GL_CLAMP_TO_EDGE */",
        "\tconst unsigned char *zdata;",
        "\tint                  zlen;",
        "} vom_asset_def_t;",
        "",
    ]

    total_raw = 0
    total_z = 0
    defs = []
    for name, arr, ch, rep in assets:
        h, w, _ = arr.shape
        raw = arr.tobytes()
        filt = sub_filter_encode(arr)
        zdata = deflate_raw(filt)
        # Strict lossless round-trip verification!
        chk_filt = zlib.decompress(zdata, -15)
        chk_raw = sub_filter_decode(chk_filt, w, h, ch)
        assert chk_raw == raw, f"Round-trip deflate+sub mismatch for {name}!"
        total_raw += len(raw)
        total_z += len(zdata)
        print(f"  {name:18s}: {w:3d}x{h:3d} ch={ch} raw={len(raw):7d} -> z={len(zdata):6d} ({100.0*len(zdata)/len(raw):.1f}%)")
        out_lines.append(format_c_bytes(f"{name}_zdata", zdata))
        out_lines.append("")
        defs.append((name, w, h, ch, rep, len(zdata)))

    print(f"TOTAL: raw={total_raw} bytes -> compressed={total_z} bytes ({total_z / 1024.0:.1f} KB)")

    out_lines.append("enum {")
    for idx, (name, _, _, _, _, _) in enumerate(defs):
        out_lines.append(f"\tVOM_TEX_{name[4:].upper()} = {idx},")
    out_lines.append(f"\tVOM_TEX_COUNT = {len(defs)}")
    out_lines.append("};")
    out_lines.append("")
    out_lines.append("static const vom_asset_def_t vom_assets[VOM_TEX_COUNT] = {")
    for idx, (name, w, h, ch, rep, zlen) in enumerate(defs):
        comma = "," if idx + 1 < len(defs) else ""
        out_lines.append(f'\t{{ "vom/{name}", {w}, {h}, {ch}, {rep}, {name}_zdata, {zlen} }}{comma}')
    out_lines.append("};")
    out_lines.append("")
    out_lines.append("#endif /* CL_VOTE_ASSETS_H */")
    out_lines.append("")

    with open(OUT_HEADER, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out_lines))
    print(f"Wrote {OUT_HEADER} ({os.path.getsize(OUT_HEADER) / 1024.0:.1f} KB)")


if __name__ == "__main__":
    main()
