"""Generate retail-calibrated Vote-O-Matic 3D Pawn-O-Matic UI textures and crisp
supersampled bitmap font atlases, baked as PNG-Sub-filtered + raw-DEFLATE
(RFC 1951) compressed C arrays into:
    src/engine/client/cl_vote_assets.h

Assets generated:
  1. vom_neon_sign    (512x120 RGBA): Curved matte-black arch rail + subtle dark
                                      radial outer glow + arched glowing warm-amber
                                      'Vote-O-Matic' neon tubes & bloom
  2. vom_neon_font    (384x96  RGBA): Glowing crimson-red script neon glyph atlas
                                      (ASCII 32..95, 16x4 cells of 24x24) + advance table
  3. vom_soft_glow    (64x64   A8):   Smooth radial Gaussian sprite for feathered
                                      dark outer glow behind crimson subtitle
  4. vom_font_titling (512x192 A8):   4x-supersampled Perpetua Titling MT Bold
                                      (PERTIBD.TTF, ASCII 32..126, 16x6 cells of 32x32,
                                      lowercase a..z as baseline-aligned small-caps)
  5. vom_font_ui      (512x192 A8):   4x-supersampled Consolas Bold (consolab.ttf,
                                      ASCII 32..126, 16x6 cells of 32x32) + trimmed adv
  6. vom_metal        (192x192 RGB):  1:1 seamless retail Kingpin Pawn-O-Matic warm
                                      weathered iron with burnt-ochre rust & dark pitting
  7. vom_card_rest    (256x48  RGB):  EVENLY LIT resting sage-olive split-flap card
                                      (tiny vertical left/right hinge clips + subtle
                                      0.68x hairline center seam, ZERO heavy strikethrough)
  8. vom_card_sel     (256x48  RGB):  EVENLY LIT selected split-flap card with soft left
                                      ruby backlight fading rightward (ZERO accent bars!)
  9. vom_ruby_off     (48x48   RGB):  Deep 3D square recessed pocket + dark glossy ruby dome
 10. vom_ruby_on      (48x48   RGB):  Blazing crimson-red glow filling entire recessed pocket
 11. vom_sort_btn     (192x38  RGB):  Raised 3D beveled weathered brass/pewter push button
 12. vom_sort_btn_hov (192x38  RGB):  Hover-lit raised 3D beveled push button
 13. vom_odom_cell    (40x48   RGB):  Retail hinged sage-olive split-flap odometer digit tile
                                      with tiny vertical hinge pins & delicate center seam
 14. vom_rivet        (24x24   RGBA): Darkened recessed iron hex rivet with soot/rust halo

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
FONT_PERTIBD = os.path.join(FONT_DIR, "PERTIBD.TTF")
FONT_CONSOLAB = os.path.join(FONT_DIR, "consolab.ttf")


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

    # Strictly border-free mottled weathered iron & sage slat swatches from Xatrix's retail PCX textures
    # Rows 15:24 and 43:51 in menu_mdx_slot8.png are pure flat sage slat interior (avoiding slat seams at y=13,40,53)
    slat_clean = kp_lift(slot8[43:51, 24:232], gamma=0.48, gain=(0.94, 1.03, 0.94))
    row_means = slat_clean.mean(axis=(1, 2), keepdims=True)
    slat_clean = np.clip(slat_clean * (row_means.mean() / np.maximum(row_means, 0.05)), 0.0, 1.0)

    # Extract retail Pawn-O-Matic unlit & lit ruby textures (36x36 in menu_mdx_skin_frame.png)
    # calibrated with kp_lift to match in-game OpenGL gamma appearance (media_1797611357907_2e42fc7b.jpg)
    ruby_off_raw = kp_lift(sf[2:36, 178:213], gamma=0.52, gain=(1.04, 0.98, 0.92))
    ruby_on_raw = kp_lift(sf[41:75, 178:213], gamma=0.54, gain=(1.04, 0.94, 0.90))

    return {
        "sf_a": kp_lift(sf[26:96, 114:160], gamma=0.49, gain=(1.05, 1.00, 0.89)),
        "sf_b": kp_lift(sf[30:92, 118:156], gamma=0.49, gain=(1.06, 0.99, 0.88)),
        "sf_c": kp_lift(sf[68:176, 36:52], gamma=0.50, gain=(1.08, 0.98, 0.86)),
        "sf_d": kp_lift(sf[26:46, 84:116], gamma=0.48, gain=(1.05, 0.99, 0.89)),
        "slat": slat_clean,
        "ruby_off_raw": ruby_off_raw,
        "ruby_on_raw": ruby_on_raw,
    }


# ---------------------------------------------------------------------------
# 1. SEAMLESS RETAIL PAWN-O-MATIC WEATHERED IRON (192x192 RGB, repeat=1)
#    Calibrated closely to retail Pawn-O-Matic & vom3d_v3 warm mottled iron
#    (burnt-ochre rust patina, dark pitting, warm midtone [0.37, 0.34, 0.27]).
# ---------------------------------------------------------------------------
def gen_vom_metal(patches, size=192):
    w = h = size
    ta = np.roll(mirror_block(patches["sf_a"], w, h), shift=53, axis=1)
    tb = np.roll(mirror_block(np.rot90(patches["sf_b"]), w, h), shift=97, axis=0)
    tc = np.roll(np.roll(mirror_block(patches["sf_c"], w, h), shift=139, axis=1), shift=61, axis=0)
    td = np.roll(mirror_block(patches["sf_d"], w, h), shift=29, axis=1)

    m1 = periodic_fbm(w, h, [(2, 2, 0.48), (4, 4, 0.34), (8, 8, 0.18)], seed=101)
    m2 = periodic_fbm(w, h, [(2, 2, 0.46), (6, 6, 0.34), (12, 12, 0.20)], seed=118)
    base = (
        ta * (0.34 + 0.18 * m1[..., None])
        + td * (0.24 + 0.16 * (1.0 - m2[..., None]))
        + tc * (0.18 + 0.14 * m2[..., None])
        + tb * 0.18
    )

    # Calibrate to retail Pawn-O-Matic warm weathered iron midtone [0.37, 0.34, 0.27]
    target_mid = np.array([0.375, 0.345, 0.276], dtype=np.float32)
    cur_mid = base.mean(axis=(0, 1))
    base = base * (target_mid / np.maximum(cur_mid, 0.05))[None, None, :]

    luma = base.mean(axis=2, keepdims=True)
    base = np.clip(luma + (base - luma) * 1.18, 0.0, 1.0)
    mean_l = float(luma.mean())
    base = np.clip(mean_l + (base - mean_l) * 1.14, 0.0, 1.0)

    # Fine rolled-iron surface grain + brushed wear
    fine_h = periodic_value_noise(w, h, 12, 48, seed=131)
    fine_v = periodic_value_noise(w, h, 48, 12, seed=147)
    base *= (0.90 + 0.10 * fine_h[..., None] + 0.08 * fine_v[..., None])

    # Rich organic burnt-ochre rust patina clouds + dark iron pitting & charcoal mottling
    rust_broad = periodic_fbm(w, h, [(3, 3, 0.46), (6, 6, 0.34), (12, 12, 0.20)], seed=191)
    rust_fleck = periodic_fbm(w, h, [(8, 8, 0.52), (16, 16, 0.30), (32, 32, 0.18)], seed=237)
    pit_noise = periodic_fbm(w, h, [(12, 12, 0.45), (24, 24, 0.35), (48, 48, 0.20)], seed=313)

    fleck_pat = np.clip(
        np.clip(rust_broad - 0.43, 0.0, 1.0) * (0.68 + 0.90 * rust_fleck) * 1.55,
        0.0, 0.78
    )
    soot_speck = np.clip((0.38 - rust_fleck) * 2.1, 0.0, 0.44) * 0.48
    pits = np.clip((0.28 - pit_noise) * 4.5, 0.0, 0.65) * 0.52

    ochre_warm = np.array([0.42, 0.23, 0.088], dtype=np.float32)[None, None, :]
    umber_dark = np.array([0.23, 0.135, 0.062], dtype=np.float32)[None, None, :]
    soot_col = np.array([0.085, 0.080, 0.064], dtype=np.float32)[None, None, :]
    pit_col = np.array([0.055, 0.050, 0.042], dtype=np.float32)[None, None, :]

    rust_col = np.where((rust_fleck > 0.49)[..., None], ochre_warm, umber_dark)
    base = base * (1.0 - fleck_pat[..., None] * 0.68) + rust_col * (fleck_pat[..., None] * 0.68)
    base = base * (1.0 - soot_speck[..., None] * 0.54) + soot_col * (soot_speck[..., None] * 0.54)
    base = base * (1.0 - pits[..., None] * 0.55) + pit_col * (pits[..., None] * 0.55)

    # Re-center mean strictly to warm iron target [0.37, 0.34, 0.27] after patina passes
    cur_mid2 = base.mean(axis=(0, 1))
    target_final = np.array([0.370, 0.340, 0.270], dtype=np.float32)
    base = np.clip(base * (target_final / np.maximum(cur_mid2, 0.05))[None, None, :], 0.0, 1.0)

    # Subtle periodic wrap smoothing keeps tactile iron grain while keeping DEFLATE compact
    for c in range(3):
        base[..., c] = gaussian_filter(base[..., c], sigma=0.48, mode="wrap")

    return (np.clip(base, 0.0, 1.0) * 255.0).astype(np.uint8)


# ---------------------------------------------------------------------------
# 2. EVENLY LIT RETAIL HINGED SPLIT-FLAP CARD PLATES (256x48 RGB)
#    STRICT INVARIANT: Top and bottom halves MUST have IDENTICAL resting
#    brightness (abs(top_luma - bot_luma) < 0.8), subtle 0.68x center hairline
#    seam (NOT a harsh black strikethrough!), and authentic tiny vertical
#    metallic hinge clips at far left & far right ends!
# ---------------------------------------------------------------------------
def draw_vertical_hinge_clips(arr_u8, x_positions, half_h, clip_half_h=6):
    """Draw subtle, realistic oxidized-steel vertical hinge pins straddling the
    split-flap center seam (calibrated to retail menu_mdx_slot8.png — low-contrast
    dark iron hardware, ZERO bright cartoon outline halos)."""
    h, w, _ = arr_u8.shape
    y0 = max(2, half_h - clip_half_h)
    y1 = min(h - 3, half_h + clip_half_h - 1)
    f = arr_u8.astype(np.float32)
    for cx in x_positions:
        if cx < 2 or cx > w - 3:
            continue
        # Soft multiplicative recessed vertical slot (no harsh flat black box)
        f[y0 - 1:y1 + 2, cx - 1:cx + 2] *= 0.34
        if cx - 2 >= 0:
            f[y0:y1 + 1, cx - 2] *= 0.78
        if cx + 2 < w:
            f[y0:y1 + 1, cx + 2] *= 0.82
        # Subtle oxidized pewter-iron pin inside the narrow slot (symmetric top & bottom)
        for y in range(y0, y1 + 1):
            d = abs((y + 0.5) - half_h) / max(1.0, float(clip_half_h))
            v = 94.0 - 24.0 * (d * d)
            f[y, cx, 0] = v * 0.96
            f[y, cx, 1] = v * 1.01
            f[y, cx, 2] = v * 0.91
        # Delicate dark hinge-cut across exact midpoint of pin
        f[half_h - 1:half_h + 1, cx] *= 0.42
    arr_u8[:] = np.clip(f, 0.0, 255.0).astype(np.uint8)


def gen_vom_card(patches, selected=False, w=256, h=48):
    slat = patches["slat"]
    half_h = h // 2
    half_strip = cv2.resize(slat, (w, half_h), interpolation=cv2.INTER_CUBIC)
    strip = np.concatenate([half_strip, half_strip[::-1, :]], axis=0)

    # Calibrate directly to retail Pawn-O-Matic muted sage-olive plate
    target_sage = np.array([0.280, 0.316, 0.270], dtype=np.float32)
    cur_m = strip.mean(axis=(0, 1))
    strip = np.clip(strip * (target_sage / np.maximum(cur_m, 0.04))[None, None, :], 0.0, 1.0)

    # Horizontally-brushed symmetric micro-grain (mirrored top/bottom -> 100% even!)
    wear_half = periodic_fbm(w, half_h, [(4, 2, 0.58), (12, 3, 0.42)], seed=404 if not selected else 419)
    wear = np.concatenate([wear_half, wear_half[::-1, :]], axis=0)

    yy = np.arange(h, dtype=np.float32)[:, None]
    xx_px = np.arange(w, dtype=np.float32)[None, :]
    dist_mid = np.abs(yy - (h - 1) * 0.5)
    fine_grain = 0.988 + 0.012 * np.cos(dist_mid * 1.35)

    # Soft organic multiplicative recessed AO lip around perimeter (symmetric top/bottom,
    # ZERO hard 1px black cartoon box outline!)
    edge_y = np.minimum(yy, (h - 1) - yy)
    edge_x = np.minimum(xx_px, (w - 1) - xx_px)
    ao_y = np.clip(0.68 + 0.32 * np.power(np.clip(edge_y / 3.5, 0.0, 1.0), 0.75), 0.68, 1.0)
    ao_x = np.clip(0.72 + 0.28 * np.power(np.clip(edge_x / 4.0, 0.0, 1.0), 0.75), 0.72, 1.0)
    rim_shade = ao_y * ao_x

    col = strip * fine_grain[..., None] * (0.94 + 0.12 * wear[..., None]) * rim_shade[..., None]

    if selected:
        # Evenly lifted bright sage-pewter with warm ruby backlight spilling softly
        # rightward from the left ruby dome (ZERO vertical accent bar!)
        col = col * np.array([1.18, 1.16, 1.08], dtype=np.float32)[None, None, :]
        xx = np.linspace(0.0, 1.0, w, dtype=np.float32)[None, :]
        glow = np.exp(-xx * 5.0) * 0.34
        col[..., 0] = np.clip(col[..., 0] + glow * 0.94, 0.0, 1.0)
        col[..., 1] = np.clip(col[..., 1] + glow * 0.13, 0.0, 1.0)
        col[..., 2] = np.clip(col[..., 2] + glow * 0.07, 0.0, 1.0)

    # Subtle weathered center split-flap hairline seam (~0.70x darkening, symmetric!)
    seam_mod = 0.68 + 0.06 * wear[half_h, :, None]
    col[half_h - 1, :, :] *= seam_mod
    col[half_h, :, :] *= seam_mod

    arr = (np.clip(col, 0.0, 1.0) * 255.0).astype(np.uint8)

    # Authentic retail subtle vertical dark-iron hinge clips tucked cleanly at left & right ends
    draw_vertical_hinge_clips(arr, (4, w - 5), half_h, clip_half_h=6)

    # Verify strict resting top/bottom luminance parity!
    top_luma = float(arr[2:half_h - 2].mean())
    bot_luma = float(arr[half_h + 2:h - 2].mean())
    assert abs(top_luma - bot_luma) < 0.8, f"Uneven card lighting! top={top_luma:.2f} bot={bot_luma:.2f}"
    return arr


# ---------------------------------------------------------------------------
# 3. REALISTIC 3D RECESSED PAWN-O-MATIC RUBY CUBBIES (48x48 RGB, OFF & ON)
#    Photo-textured from Xatrix's retail menu_mdx_skin_frame.png rubies seated
#    inside an authentic 3D perspective weathered-iron cubby (matching
#    media_1797611357907_2e42fc7b.jpg — shadowed ceiling, gritty rusted left
#    wall, sunlit weathered iron floor sill, ZERO flat cartoon borders!).
# ---------------------------------------------------------------------------
def gen_vom_ruby(patches, metal_rgb, lit=False, size=48):
    s = size * 2  # 96x96 supersampled
    y, x = np.mgrid[0:s, 0:s].astype(np.float32)
    xn = (x / (s - 1)) * 2.0 - 1.0
    yn = (y / (s - 1)) * 2.0 - 1.0

    # Tile real weathered iron texture onto the 3D recessed cubby interior walls
    m_src = cv2.resize(metal_rgb[12:120, 24:132], (s, s), interpolation=cv2.INTER_CUBIC).astype(np.float32) / 255.0
    m_floor = cv2.resize(metal_rgb[64:164, 40:140], (s, s), interpolation=cv2.INTER_CUBIC).astype(np.float32) / 255.0
    m_side = cv2.resize(np.rot90(metal_rgb[20:124, 52:156]), (s, s), interpolation=cv2.INTER_CUBIC).astype(np.float32) / 255.0

    # Authentic Pawn-O-Matic asymmetric 3D perspective cubby (camera slightly above-left,
    # matching media_1797611357907_2e42fc7b.jpg):
    # Back recess square sits shifted slightly right & down inside the front opening
    bx0, bx1 = -0.52, 0.78
    by0, by1 = -0.60, 0.62

    # Perspective rays from outer corners (-1,-1)..(1,1) to inner back corners (bx0,by0)..(bx1,by1)
    # Parameterize wall planes via 2D cross-product half-spaces of the 4 miter lines
    def cross_line(px, py, ax, ay, bx, by):
        return (bx - ax) * (py - ay) - (by - ay) * (px - ax)

    # Diagonal miter lines: TL=(-1,-1)->(bx0,by0), TR=(1,-1)->(bx1,by0), BR=(1,1)->(bx1,by1), BL=(-1,1)->(bx0,by1)
    c_tl = cross_line(xn, yn, -1.0, -1.0, bx0, by0)  # >0 is below/left of TL miter
    c_tr = cross_line(xn, yn,  1.0, -1.0, bx1, by0)  # >0 is left/above? Let's test analytically:
    # At (0,-1): TR vector is (bx1-1, by0+1)=(-0.22, +0.40); p-a=(-1,0); cross=(-0.22)*0 - 0.40*(-1)=+0.40 > 0
    c_br = cross_line(xn, yn,  1.0,  1.0, bx1, by1)  # At (0,1): vec=(-0.22,-0.38), p-a=(-1,0) -> cross=-0.38 < 0
    c_bl = cross_line(xn, yn, -1.0,  1.0, bx0, by1)  # At (0,1): vec=(+0.48,-0.38), p-a=(+1,0) -> cross=+0.38 > 0

    in_back = (xn >= bx0) & (xn <= bx1) & (yn >= by0) & (yn <= by1)
    top_w = (~in_back) & (yn < by0) & (c_tl <= 0.0) & (c_tr >= 0.0)
    bot_w = (~in_back) & (yn > by1) & (c_bl >= 0.0) & (c_br <= 0.0)
    lft_w = (~in_back) & (xn < bx0) & (c_tl > 0.0) & (c_bl < 0.0)
    rgt_w = (~in_back) & (xn > bx1) & (c_tr < 0.0) & (c_br > 0.0)

    # Normalized depth 0 (front opening rim) -> 1 (back recess plane) for realistic AO falloff!
    depth_top = np.clip((yn + 1.0) / max(1e-3, (by0 + 1.0)), 0.0, 1.0)
    depth_bot = np.clip((1.0 - yn) / max(1e-3, (1.0 - by1)), 0.0, 1.0)
    depth_lft = np.clip((xn + 1.0) / max(1e-3, (bx0 + 1.0)), 0.0, 1.0)
    depth_rgt = np.clip((1.0 - xn) / max(1e-3, (1.0 - bx1)), 0.0, 1.0)

    # Center of the ruby sphere tucked neatly inside the 3D perspective cubby
    rcx, rcy = (bx0 + bx1) * 0.5, (by0 + by1) * 0.5 + 0.04
    rad_orb = 0.58
    dx = xn - rcx
    dy = yn - rcy
    r_orb = np.sqrt(dx * dx + dy * dy)

    # Load & smoothly upscale Xatrix's real retail ruby texture as photo-realistic detail base
    raw_src = patches["ruby_on_raw" if lit else "ruby_off_raw"]
    raw_up = cv2.resize(raw_src, (s, s), interpolation=cv2.INTER_CUBIC)
    for ch in range(3):
        raw_up[..., ch] = gaussian_filter(raw_up[..., ch], sigma=0.7)

    img = np.zeros((s, s, 3), dtype=np.float32)

    if lit:
        # Real fiery crimson-red illumination bouncing off textured rusted iron cubby walls!
        # Start from textured weathered iron lit by a hot crimson point light at (rcx, rcy)
        rad_light = np.exp(-((r_orb / 1.05) ** 2))
        red_tint = np.array([1.95, 0.30, 0.16], dtype=np.float32)[None, None, :]
        hot_add = np.stack([
            0.34 * rad_light,
            0.055 * rad_light,
            0.025 * rad_light,
        ], axis=-1)

        # Back cavity: rich dark red-lit iron
        img[:, :] = np.clip(m_src * red_tint * 0.58 + hot_add * 0.65, 0.0, 1.0)
        # Top wall: shadowed crimson rust ceiling
        top_sh = (0.68 - 0.25 * depth_top)[..., None]
        img[top_w] = np.clip((m_src * red_tint * top_sh + hot_add * 0.45)[top_w], 0.0, 1.0)
        # Bottom floor sill: catching vivid glowing crimson-orange bounce across rough iron grit
        bot_sh = (1.18 - 0.34 * depth_bot)[..., None]
        img[bot_w] = np.clip((m_floor * np.array([2.15, 0.42, 0.22], dtype=np.float32) * bot_sh + hot_add * 0.72)[bot_w], 0.0, 1.0)
        # Left & right walls: textured rusted iron bathed in fiery red spill
        lft_sh = (0.94 - 0.28 * depth_lft)[..., None]
        img[lft_w] = np.clip((m_side * red_tint * lft_sh + hot_add * 0.60)[lft_w], 0.0, 1.0)
        rgt_sh = (0.86 - 0.24 * depth_rgt)[..., None]
        img[rgt_w] = np.clip((m_side * red_tint * rgt_sh + hot_add * 0.56)[rgt_w], 0.0, 1.0)

        # Blend Xatrix's real fiery ruby texture gently onto walls for authentic Kingpin grit
        img = np.clip(img * 0.68 + raw_up * 0.32, 0.0, 1.0)
    else:
        # Authentic Pawn-O-Matic unlit 3D cubby (matches media_1797611357907_2e42fc7b.jpg!):
        # Pitch-dark cavity, dark ceiling, warm weathered rusted left wall, sunlit gritty floor sill
        img[:, :] = m_src * np.array([0.11, 0.10, 0.08], dtype=np.float32)
        # Top ceiling overhang: deeply shadowed
        top_sh = (0.28 - 0.16 * depth_top)[..., None]
        img[top_w] = m_src[top_w] * top_sh[top_w]
        # Bottom floor sill: sunlit gritty warm oxidized iron/brass fading smoothly into back shadow!
        bot_sh = (1.28 - 0.68 * np.power(depth_bot, 0.85))[..., None]
        floor_col = m_floor * np.array([1.08, 1.02, 0.86], dtype=np.float32) * bot_sh
        # Soft cast shadow directly beneath the dark ruby sphere onto the weathered floor sill
        orb_cast = np.exp(-(((xn - rcx - 0.05) / 0.52) ** 2 + ((yn - (by1 + 0.14)) / 0.22) ** 2))
        floor_col *= (1.0 - 0.62 * orb_cast[..., None])
        img[bot_w] = np.clip(floor_col[bot_w], 0.0, 1.0)
        # Left interior wall: medium-warm shadowed rust fading smoothly back
        lft_sh = (0.78 - 0.44 * depth_lft)[..., None]
        img[lft_w] = m_side[lft_w] * np.array([1.04, 0.96, 0.82], dtype=np.float32) * lft_sh[lft_w]
        # Right wall: darker cool shadow
        rgt_sh = (0.48 - 0.24 * depth_rgt)[..., None]
        img[rgt_w] = m_side[rgt_w] * rgt_sh[rgt_w]

    # Soft dark ambient occlusion crease along the 4 inner cubby corners (subtle when lit!)
    d_crease_x = np.minimum(np.abs(xn - bx0), np.abs(xn - bx1))
    d_crease_y = np.minimum(np.abs(yn - by0), np.abs(yn - by1))
    crease_strength = 0.14 if lit else 0.34
    crease_ao = 1.0 - crease_strength * np.exp(-((np.minimum(d_crease_x, d_crease_y) / 0.09) ** 2))
    img *= crease_ao[..., None]

    # Realistic 3D dark-glass / glowing-crimson ruby dome seated inside the recess
    # Soft anti-aliased sphere edge + recessed dark iron socket bezel rim
    orb_alpha = np.clip((rad_orb - r_orb) / 0.055, 0.0, 1.0)
    bezel_ao = np.exp(-(((r_orb - rad_orb) / 0.11) ** 2))
    img *= (1.0 - (0.20 if lit else 0.64) * bezel_ao[..., None])

    rn = np.clip(r_orb / rad_orb, 0.0, 1.0)
    nz = np.sqrt(np.clip(1.0 - rn * rn, 0.0, 1.0))
    # Surface micro-roughness / subtle vintage glass imperfections from real texture
    glass_tex = 0.90 + 0.20 * periodic_fbm(s, s, [(6, 6, 0.55), (16, 16, 0.45)], seed=733 if not lit else 743)
    # Sample retail ruby center scaled onto orb
    retail_orb = cv2.resize(raw_src[4:30, 5:31], (s, s), interpolation=cv2.INTER_CUBIC)
    for ch in range(3):
        retail_orb[..., ch] = gaussian_filter(retail_orb[..., ch], sigma=0.8)

    orb_col = np.zeros((s, s, 3), dtype=np.float32)
    # Curved overhead reflection crescent matching media_1797611357907_2e42fc7b.jpg!
    hd_main = np.sqrt(((dx + 0.04) / 0.32) ** 2 + ((dy + 0.24) / 0.14) ** 2)
    hd_pin = np.sqrt((dx + 0.14) ** 2 + (dy + 0.24) ** 2)

    if lit:
        # Blazing fiery crimson glass bulb matching Xatrix's lit Pawn-O-Matic ruby:
        # vivid deep crimson limb transitioning to bright fiery red-coral glare & curved specular!
        core = np.power(np.clip(1.0 - rn * 0.62, 0.0, 1.0), 0.85) * glass_tex
        hot_center = np.exp(-((r_orb / 0.30) ** 2))
        spec = np.exp(-(hd_main ** 2)) * 0.52 + np.exp(-((hd_pin / 0.12) ** 2)) * 0.65
        orb_col[..., 0] = np.clip(0.76 + 0.26 * core + 0.20 * hot_center + 0.22 * spec, 0.0, 1.0)
        orb_col[..., 1] = np.clip(0.03 + 0.14 * core + 0.24 * hot_center + 0.58 * spec, 0.0, 1.0)
        orb_col[..., 2] = np.clip(0.02 + 0.05 * core + 0.12 * hot_center + 0.48 * spec, 0.0, 1.0)
        # Blend 35% authentic Xatrix lit ruby photo-texture for organic glass flare & depth
        orb_col = np.clip(orb_col * 0.65 + retail_orb * 0.35 + np.array([0.06, 0.0, 0.0]), 0.0, 1.0)
    else:
        # Glossy dark blood-ruby glass dome (deep near-black lower shadow + rich dark crimson top curve!)
        top_light = np.clip(0.10 + 0.90 * (nz ** 1.32) * np.clip(0.65 - 0.72 * (dy / rad_orb), 0.05, 1.25), 0.0, 1.0)
        crescent = np.exp(-(hd_main ** 2)) * 0.62
        glint = np.exp(-((hd_pin / 0.10) ** 2)) * 0.42
        orb_col[..., 0] = np.clip(0.03 + 0.56 * top_light * glass_tex + 0.42 * crescent + 0.44 * glint, 0.0, 1.0)
        orb_col[..., 1] = np.clip(0.006 + 0.028 * top_light + 0.065 * crescent + 0.18 * glint, 0.0, 1.0)
        orb_col[..., 2] = np.clip(0.006 + 0.020 * top_light + 0.050 * crescent + 0.15 * glint, 0.0, 1.0)
        # Blend 35% Xatrix's real dark ruby glass texture for authentic gritty glass depth!
        orb_col = np.clip(orb_col * 0.65 + retail_orb * 0.35, 0.0, 1.0)

    img = img * (1.0 - orb_alpha[..., None]) + orb_col * orb_alpha[..., None]

    # Subtle organic recessed lip shading ONLY (soft 2px AO darkening at top/left cut edge,
    # ZERO cartoon 3px flat bright/black outline stripes!)
    edge_t = np.clip(y / 3.5, 0.0, 1.0)
    edge_l = np.clip(x / 3.5, 0.0, 1.0)
    img *= (0.62 + 0.38 * edge_t)[..., None] * (0.72 + 0.28 * edge_l)[..., None]

    im = Image.fromarray((np.clip(img, 0, 1) * 255.0).astype(np.uint8), "RGB")
    im = im.resize((size, size), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 4. REALISTIC 3D BEVELED WEATHERED IRON/BRONZE PUSH BUTTON (192x38 RGB)
#    Continuous 3D heightfield chamfer lighting directly over vom_metal +
#    forged corroded iron bolts (ZERO PIL vector rectangles, flat bevel lines,
#    or cartoon circle rivets!).
# ---------------------------------------------------------------------------
def gen_vom_sort_btn(metal_rgb, rivet_rgba, hover=False, w=192, h=38):
    W, H = w * 2, h * 2  # 384x76 supersampled
    src = cv2.resize(metal_rgb[18:132, :], (W, H), interpolation=cv2.INTER_CUBIC).astype(np.float32) / 255.0

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    # Distance in pixels from each of the 4 edges for continuous 3D chamfer normal field
    dt = yy
    db = (H - 1.0) - yy
    dl = xx
    dr = (W - 1.0) - xx
    bw = 10.0  # 5px real 3D chamfer bevel at 1x

    # Smooth bevel height profile (0 at outer edge -> 1 on flat face, gently rounded shoulder)
    def bevel_slope(d):
        t = np.clip(d / bw, 0.0, 1.0)
        # Smooth cubic ease so shoulder transition looks like real cast metal, not sharp stripes
        return (1.0 - t) ** 1.25

    st = bevel_slope(dt)
    sb = bevel_slope(db)
    sl = bevel_slope(dl)
    sr = bevel_slope(dr)

    # Surface normal from chamfer slopes + subtle metal surface roughness perturbation
    rough = periodic_fbm(W, H, [(12, 4, 0.55), (28, 8, 0.45)], seed=811 if not hover else 823) - 0.5
    nx = (sr - sl) * 0.85 + rough * 0.08
    ny = (sb - st) * 0.92 + rough * 0.08
    nz = np.sqrt(np.clip(1.0 - np.minimum(0.85, nx * nx + ny * ny), 0.15, 1.0))
    nlen = np.sqrt(nx * nx + ny * ny + nz * nz)
    nx /= nlen
    ny /= nlen
    nz /= nlen

    # Overhead warm studio/streetlamp light coming from upper-left (-0.30, -0.68, 0.67)
    lx, ly, lz = -0.30, -0.68, 0.67
    ndotl = np.clip(nx * lx + ny * ly + nz * lz, 0.0, 1.0)

    # Subtle edge-wear catchlight right along the top-left rounded bevel shoulder (modulated by grit!)
    shoulder = np.exp(-(((np.minimum(dt, dl) - bw * 0.72) / 3.2) ** 2)) * np.clip(0.55 - ny * 0.8 - nx * 0.4, 0.0, 1.0)
    grit_wear = 0.55 + 0.90 * np.clip(src.mean(axis=2) * 1.4, 0.0, 1.0)
    spec = shoulder * grit_wear * (0.22 if hover else 0.15)

    # Gentle top-down light falloff on the flat front plate
    face_grad = 1.08 - 0.18 * (yy / float(H - 1))
    shade = (0.34 + 0.98 * ndotl) * face_grad

    # Subtle outer contact AO (multiplicative, NO opaque solid black cartoon rectangle!)
    d_min = np.minimum(np.minimum(dt, db), np.minimum(dl, dr))
    edge_ao = np.clip(0.42 + 0.58 * np.clip(d_min / 3.5, 0.0, 1.0), 0.42, 1.0)

    # Warm oxidized pewter/bronze patina (cohesive with vom_metal, gently lifted on hover)
    patina = np.array([1.22, 1.12, 0.90] if hover else [1.10, 1.01, 0.82], dtype=np.float32)[None, None, :]
    col = src * patina * shade[..., None] * edge_ao[..., None]
    col += spec[..., None] * np.array([0.96, 0.88, 0.70], dtype=np.float32)[None, None, :]

    # Composite two realistic forged corroded iron bolts near left & right ends
    if rivet_rgba is not None:
        rsz = 20  # 10px at 1x
        rv = np.array(Image.fromarray(rivet_rgba, "RGBA").resize((rsz, rsz), Image.LANCZOS), dtype=np.float32) / 255.0
        ra = rv[..., 3:4] * 0.88
        rrgb = rv[..., :3]
        cy_r = H // 2
        for cx_r in (20, W - 21):
            x0, y0 = cx_r - rsz // 2, cy_r - rsz // 2
            patch = col[y0:y0 + rsz, x0:x0 + rsz]
            col[y0:y0 + rsz, x0:x0 + rsz] = patch * (1.0 - ra) + rrgb * ra

    im = Image.fromarray((np.clip(col, 0.0, 1.0) * 255.0).astype(np.uint8), "RGB")
    im = im.resize((w, h), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 5. RETAIL HINGED SPLIT-FLAP ODOMETER TILE (40x48 RGB)
#    Matches retail Pawn-O-Matic COST '1 0 0' (media_1797611357907_2e42fc7b.jpg):
#    sage-olive split-flap tile with subtle dark oxidized hinge pins, delicate
#    center seam, soft recessed AO (ZERO solid 2px black cartoon borders!).
# ---------------------------------------------------------------------------
def gen_vom_odom_cell(patches, w=40, h=48):
    W, H = w * 2, h * 2  # 80x96 supersampled
    half_h = H // 2
    slat = patches["slat"]
    half_strip = cv2.resize(slat, (W, half_h), interpolation=cv2.INTER_CUBIC)
    strip = np.concatenate([half_strip, half_strip[::-1, :]], axis=0)

    # Slightly deeper sage-olive than main cards so bright titling digits pop cleanly
    target_sage = np.array([0.245, 0.285, 0.240], dtype=np.float32)
    cur_m = strip.mean(axis=(0, 1))
    col = np.clip(strip * (target_sage / np.maximum(cur_m, 0.04))[None, None, :], 0.0, 1.0)

    # Subtle overhanging top bezel recess shadow (like retail COST window)
    sh_len = max(10, int(H * 0.18))
    sh = np.linspace(0.54, 1.0, sh_len, dtype=np.float32)[:, None, None]
    col[:sh_len, :, :] *= sh

    # Soft multiplicative perimeter AO (ZERO flat black cartoon border!)
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    ao_b = np.clip(0.62 + 0.38 * np.clip(((H - 1.0) - yy) / 6.0, 0.0, 1.0), 0.62, 1.0)
    ao_x = np.clip(0.55 + 0.45 * np.clip(np.minimum(xx, (W - 1.0) - xx) / 5.0, 0.0, 1.0), 0.55, 1.0)
    col *= (ao_b * ao_x)[..., None]

    # Delicate center split-flap hairline seam
    col[half_h - 1:half_h + 1, :, :] *= 0.66

    arr = (np.clip(col, 0.0, 1.0) * 255.0).astype(np.uint8)

    # Subtle retail vertical oxidized-iron hinge pins straddling center seam
    draw_vertical_hinge_clips(arr, (6, W - 7), half_h, clip_half_h=12)

    im = Image.fromarray(arr, "RGB").resize((w, h), Image.LANCZOS)
    return np.array(im, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 6. REALISTIC FORGED CORRODED IRON BOLT / RIVET (28x28 RGBA)
#    Continuous 3D heightfield dome-socket bolt textured with real vom_metal
#    rust & pitting + organic soot/oil grime AO halo (matches Xatrix's real
#    corroded iron corner bolts in media_1797611357907_2e42fc7b.jpg — ZERO
#    cartoon PIL polygons or crisp vector line strokes!).
# ---------------------------------------------------------------------------
def gen_vom_rivet(metal_rgb, size=28):
    S = size * 4  # 112x112 supersampled
    y, x = np.mgrid[0:S, 0:S].astype(np.float32)
    xn = (x / (S - 1.0)) * 2.0 - 1.0
    yn = (y / (S - 1.0)) * 2.0 - 1.0
    r = np.sqrt(xn * xn + yn * yn)
    ang = np.arctan2(yn, xn)

    # Sample real weathered iron grain for authentic corroded forged steel finish
    m_grain = cv2.resize(metal_rgb[36:116, 48:128], (S, S), interpolation=cv2.INTER_CUBIC).astype(np.float32) / 255.0
    n_org = periodic_fbm(S, S, [(4, 4, 0.55), (10, 10, 0.45)], seed=907)
    n_fine = periodic_fbm(S, S, [(14, 14, 0.60), (28, 28, 0.40)], seed=929)

    # Slightly organic/irregular forged round-dome radius (looks hand-cast, not CAD circle!)
    r_head = 0.40 * (0.97 + 0.05 * np.cos(ang * 3.0 + 0.6) + 0.03 * (n_org - 0.5))

    # 1. Organic oily soot + rust staining halo fading smoothly to alpha=0 well before edge
    r_halo = r * (0.90 + 0.22 * n_org)
    soot_a = np.clip(np.exp(-((r_halo / 0.62) ** 2)) * 0.52, 0.0, 0.55)
    # Border smooth taper guarantees zero square alpha clip
    edge_win = np.clip((0.96 - r) / 0.24, 0.0, 1.0)
    edge_win = edge_win * edge_win * (3.0 - 2.0 * edge_win)
    soot_a *= edge_win

    # Subtle directional cast shadow shifted down-right beneath the bolt head
    r_sh = np.sqrt((xn - 0.11) ** 2 + (yn - 0.13) ** 2)
    shadow_a = np.clip(np.exp(-((r_sh / 0.44) ** 2.6)) * 0.72, 0.0, 0.78) * edge_win

    bg_a = 1.0 - (1.0 - soot_a) * (1.0 - shadow_a)
    # Warm rust-umber tint in outer grime, deep charcoal in cast shadow
    rust_mix = np.clip((r - 0.36) / 0.38, 0.0, 1.0)[..., None]
    soot_rgb = np.array([0.07, 0.055, 0.04], dtype=np.float32) * (1.0 - rust_mix * 0.5) \
        + np.array([0.22, 0.115, 0.045], dtype=np.float32) * (rust_mix * 0.5)

    # 2. 3D sculpted forged iron bolt dome with recessed center socket dimple (matches Pawn-O-Matic bolts!)
    rn = np.clip(r / np.maximum(r_head, 0.1), 0.0, 1.2)
    head_mask = np.clip((1.03 - rn) / 0.09, 0.0, 1.0)
    head_mask = head_mask * head_mask * (3.0 - 2.0 * head_mask)

    # Dome heightfield z(rn): steep outer shoulder -> rounded top -> deeply recessed dark socket center!
    z_dome = np.sqrt(np.clip(1.0 - np.minimum(1.0, rn * rn), 0.0, 1.0))
    # Smooth recessed socket pit at rn < 0.42
    pit = np.exp(-((rn / 0.34) ** 3.2))
    z = z_dome * (1.0 - 0.68 * pit) + (n_fine - 0.5) * 0.05

    # Compute surface normals from numerical gradient of heightfield z
    gy, gx = np.gradient(z)
    nx = -gx * 16.0
    ny = -gy * 16.0
    nz = np.ones_like(z)
    nlen = np.sqrt(nx * nx + ny * ny + nz * nz)
    nx /= nlen
    ny /= nlen
    nz /= nlen

    # Directional lighting from upper-left (-0.48, -0.62, 0.62)
    ndotl = np.clip(nx * (-0.48) + ny * (-0.62) + nz * 0.62, 0.0, 1.0)
    # Subtle rough metallic grazing highlight (Blinn-Phong half-vector)
    hx, hy, hz = -0.26, -0.34, 0.90
    ndoth = np.clip(nx * hx + ny * hy + nz * hz, 0.0, 1.0)
    spec = np.power(ndoth, 10.0) * 0.24 * (1.0 - 0.7 * pit)

    # Dark corroded iron body color (matches Xatrix's dark oily black-brown forged bolts!)
    iron_base = m_grain * np.array([0.46, 0.44, 0.39], dtype=np.float32)
    # Deepen shadow inside the recessed socket pit & around the outer flange
    pit_ao = 1.0 - 0.72 * pit
    rim_ao = np.clip(0.35 + 0.65 * np.clip((1.0 - rn) / 0.25, 0.0, 1.0), 0.35, 1.0)
    head_rgb = iron_base * (0.20 + 1.05 * ndotl)[..., None] * pit_ao[..., None] * rim_ao[..., None]
    head_rgb += spec[..., None] * np.array([0.78, 0.72, 0.60], dtype=np.float32)

    # Porter-Duff composite bolt head cleanly over grime/cast-shadow halo
    out_a = head_mask + bg_a * (1.0 - head_mask)
    denom = np.maximum(out_a, 1e-4)[..., None]
    out_rgb = (head_rgb * head_mask[..., None] + soot_rgb * (bg_a * (1.0 - head_mask))[..., None]) / denom

    rgba = np.concatenate([
        np.clip(out_rgb * 255.0, 0.0, 255.0).astype(np.uint8),
        np.clip(out_a * 255.0, 0.0, 255.0).astype(np.uint8)[..., None],
    ], axis=2)

    im = Image.fromarray(rgba, "RGBA").resize((size, size), Image.LANCZOS)
    out = np.array(im, dtype=np.uint8)
    out[out[..., 3] <= 2] = 0
    return out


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
    out_a = np.where(out_a > 0.015, out_a, 0.0)
    out_rgb = np.where((out_a > 0.0)[..., None], out_rgb, bcol)
    return out_rgb, np.clip(out_a, 0.0, 1.0)


# ---------------------------------------------------------------------------
# 8. OVERHEAD CURVED MATTE-BLACK ARCH RAIL + SUBTLE DARK OUTER GLOW +
#    AMBER NEON 'Vote-O-Matic' (512x120 RGBA)
# ---------------------------------------------------------------------------
def gen_vom_neon_sign(w=512, h=120):
    W, H = w * 2, h * 2  # 1024 x 240

    rail_im = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    drr = ImageDraw.Draw(rail_im, "RGBA")

    # Left/right ferrule endpoints at u = ~0.059 and u = ~0.941 (matches cl_vote.c stems!)
    p_lx, p_rx = W * 0.059, W * 0.941
    arch_mid_y = H * 0.215
    arch_end_y = H * 0.665

    xs = np.linspace(p_lx, p_rx, 49)
    pts = []
    half_span = (p_rx - p_lx) * 0.5
    for x in xs:
        t = (x - W * 0.5) / half_span
        y = arch_mid_y + (arch_end_y - arch_mid_y) * (t * t)
        pts.append((float(x), float(y)))

    pts_sh = [(p[0], p[1] + 5.0) for p in pts]
    drr.line(pts_sh, fill=(6, 5, 4, 110), width=16)
    drr.line(pts, fill=(22, 20, 18, 250), width=11)
    pts_mid = [(p[0], p[1] - 1.0) for p in pts]
    drr.line(pts_mid, fill=(44, 41, 36, 220), width=5)
    pts_hi = [(p[0], p[1] - 2.5) for p in pts]
    drr.line(pts_hi, fill=(76, 70, 62, 165), width=2)

    # Forged dark wrought-iron end collars & suspension clamps (softly shaded, ZERO crisp outlines!)
    for ex, ey in (pts[0], pts[-1]):
        drr.ellipse((ex - 9, ey - 8, ex + 9, ey + 9), fill=(18, 17, 15, 252))
        drr.ellipse((ex - 6, ey - 6, ex + 6, ey + 5), fill=(44, 40, 35, 230))
        drr.ellipse((ex - 4, ey - 5, ex + 3, ey - 1), fill=(78, 72, 62, 170))

    for frac in (-0.54, -0.18, 0.18, 0.54):
        sx = W * 0.5 + frac * half_span
        sy = arch_mid_y + (arch_end_y - arch_mid_y) * (frac * frac)
        drr.rectangle((sx - 4, sy - 5, sx + 4, sy + 10), fill=(20, 19, 17, 244))
        drr.line([(sx - 2, sy - 4), (sx - 2, sy + 9)], fill=(58, 54, 48, 185), width=2)

    for side in (-1, 1):
        p0 = (W * 0.5 + side * 162, H * 0.54)
        p1 = (W * 0.5 + side * 208, H - 6)
        drr.line([p0, p1], fill=(16, 15, 14, 232), width=6)
        drr.line([(p0[0] - 1, p0[1]), (p1[0] - 1, p1[1])], fill=(60, 56, 50, 175), width=2)
        drr.ellipse((p0[0] - 4, p0[1] - 4, p0[0] + 4, p0[1] + 4), fill=(24, 22, 20, 248))
        drr.ellipse((p0[0] - 2, p0[1] - 3, p0[0] + 2, p0[1] + 1), fill=(66, 62, 54, 185))

    rail_arr = np.array(rail_im, dtype=np.float32)
    for c in range(4):
        rail_arr[..., c] = gaussian_filter(rail_arr[..., c], sigma=0.75)

    tw, th = 860, 200
    m_main = Image.new("L", (tw, th), 0)
    dr = ImageDraw.Draw(m_main)
    f_main = ImageFont.truetype(FONT_SEGOESC, 108)

    parts = ["Vote", "O", "Matic"]
    widths = [dr.textbbox((0, 0), p, font=f_main)[2] - dr.textbbox((0, 0), p, font=f_main)[0] for p in parts]
    dot_gap = 36
    total_w = sum(widths) + dot_gap * 2
    cx = (tw - total_w) // 2
    base_y = 36
    for idx, p in enumerate(parts):
        bb = dr.textbbox((0, 0), p, font=f_main)
        dr.text((cx - bb[0], base_y), p, font=f_main, fill=255)
        cx += widths[idx]
        if idx < 2:
            dcx = cx + dot_gap // 2
            dcy = base_y + 68
            dr.ellipse((dcx - 9, dcy - 7, dcx + 9, dcy + 7), fill=255)
            cx += dot_gap

    k_main = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (6, 6))
    m_arr = cv2.dilate(np.array(m_main), k_main, iterations=1)

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    half_text = max(295.0, total_w * 0.52)
    xn = (xx - W * 0.5) / half_text
    arch_drop = 76.0 * (xn ** 2)
    slope = 2.0 * 76.0 * xn / half_text
    sx = (xx - (W - tw) * 0.5) + (yy - 78.0 - arch_drop) * slope * 0.52
    sy = (yy + 4.0 - arch_drop)
    arched = cv2.remap(m_arr, sx, sy, interpolation=cv2.INTER_LINEAR, borderValue=0)

    n_rgb, n_a = shade_neon_rgba(
        arched,
        core_rgb=(255, 248, 212),
        mid_rgb=(255, 148, 22),
        rim_rgb=(112, 42, 8),
        bloom_rgb=(255, 142, 24),
        bloom_strength=0.95,
        sigmas=(4.8, 14.0, 30.0),
        weights=(0.60, 0.44, 0.18),
        dilate_k=7,
    )

    # Subtle feathered dark noir outer glow behind the arched neon tubes & rail
    # (peaking ~0.52 right behind the tubes, smoothly feathered to 0 well before texture borders!)
    glow_src = np.clip((arched.astype(np.float32) / 255.0) + (rail_arr[..., 3] / 255.0) * 0.25, 0.0, 1.0)
    k_halo = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (21, 21))
    glow_dil = cv2.dilate(glow_src, k_halo, iterations=1)
    h_blur = (
        gaussian_filter(glow_dil, sigma=14.0) * 0.52
        + gaussian_filter(glow_dil, sigma=30.0) * 0.48
    )
    h_peak = max(1e-4, float(h_blur.max()))
    h_norm = np.clip(h_blur / h_peak, 0.0, 1.0)

    # Smooth cosine border window ensures ZERO rectangular box edges!
    mx = np.minimum(xx, (W - 1.0) - xx) / 28.0
    my = np.minimum(yy, (H - 1.0) - yy) / 22.0
    edge_win = np.clip(mx, 0.0, 1.0) * np.clip(my, 0.0, 1.0)
    edge_win = edge_win * edge_win * (3.0 - 2.0 * edge_win)

    halo_a = np.clip(h_norm * edge_win * 0.52, 0.0, 0.54)
    halo_rgb = np.array([8.0, 6.0, 5.0], dtype=np.float32)[None, None, :]

    # Porter-Duff back-to-front: dark halo -> matte-black arch rail -> glowing neon tubes!
    r_rgb = rail_arr[..., :3]
    r_a = rail_arr[..., 3] / 255.0

    bg_a = r_a + halo_a * (1.0 - r_a)
    bg_premul = r_rgb * r_a[..., None] + halo_rgb * (halo_a * (1.0 - r_a))[..., None]

    out_a = n_a + bg_a * (1.0 - n_a)
    denom = np.maximum(out_a, 1e-4)[..., None]
    out_rgb = (n_rgb * n_a[..., None] + bg_premul * (1.0 - n_a)[..., None]) / denom

    a_u8 = np.clip(out_a * 255.0, 0, 255).astype(np.uint8)
    rgb_u8 = np.clip(out_rgb, 0, 255).astype(np.uint8)
    rgba = np.concatenate([rgb_u8, a_u8[..., None]], axis=2)

    im = Image.fromarray(rgba, "RGBA").resize((w, h), Image.LANCZOS)
    out = np.array(im, dtype=np.uint8)
    zero_mask = out[..., 3] <= 2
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
# 10. SMOOTH RADIAL GAUSSIAN SPRITE (64x64 A8 -> RGB=255 + AA alpha)
# ---------------------------------------------------------------------------
def gen_vom_soft_glow(size=64):
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    xn = (x / (size - 1.0)) * 2.0 - 1.0
    yn = (y / (size - 1.0)) * 2.0 - 1.0
    r = np.sqrt(xn * xn + yn * yn)
    g = np.exp(-3.4 * (r * r))
    # Smooth border taper hits exact 0 at r >= 0.96 so zero square edges
    t = np.clip((0.96 - r) / 0.28, 0.0, 1.0)
    win = t * t * (3.0 - 2.0 * t)
    a = np.clip(g * win * 255.0, 0.0, 255.0).astype(np.uint8)
    a[a <= 1] = 0
    return a[..., None]


# ---------------------------------------------------------------------------
# 11. 4x-SUPERSAMPLED PROPORTIONAL FONT ATLASES (512x192 A8 -> White RGB + AA)
#     - vom_font_titling: PERTIBD.TTF (Perpetua Titling MT Bold), lowercase a..z
#       mapped to baseline-aligned small-caps (~83% height)
#     - vom_font_ui:      consolab.ttf (Consolas Bold), trimmed clean UI advances
#     Advances are stored in 4x subpixel units (128 units = 1 full 32px cell) so
#     proportional tracking is razor-accurate at every display scale!
# ---------------------------------------------------------------------------
def gen_vom_font_atlas(ttf_path, font_px_ss, smallcaps_scale=0.0, tracking_ss=10.0,
                       space_adv_ss=34, mono_adv_ss=0, cols=16, rows=6, cell_sz=32):
    SS = 4
    cs = cell_sz * SS  # 128x128 supersampled cell
    W, H = cols * cs, rows * cs
    mask_im = Image.new("L", (W, H), 0)
    dr = ImageDraw.Draw(mask_im)

    f_main = ImageFont.truetype(ttf_path, font_px_ss)
    f_sc = ImageFont.truetype(ttf_path, int(round(font_px_ss * smallcaps_scale))) if smallcaps_scale > 0.0 else None

    main_ascent, _ = f_main.getmetrics()
    sc_ascent = f_sc.getmetrics()[0] if f_sc is not None else main_ascent

    # Compute consistent baseline so uppercase 'H' sits cleanly centered vertically
    h_bb = f_main.getbbox("H")
    # Put shared baseline at y_base = 92 (out of 128), cap top around 26..29
    y_base = 92
    cap_top = y_base - main_ascent + h_bb[1]
    cap_bot = y_base - main_ascent + h_bb[3]
    center_frac = ((cap_top + cap_bot) * 0.5) / float(cs)

    advances = []
    guard = 8  # 2px transparent guard at 1x resolution prevents GL_LINEAR bleed!

    for idx in range(cols * rows):
        code = 32 + idx
        col = idx % cols
        row = idx // cols
        x0 = col * cs
        y0 = row * cs

        if code > 126 or code == 32:
            advances.append(int(space_adv_ss))
            continue

        ch = chr(code)
        use_font = f_main
        use_ascent = main_ascent
        draw_ch = ch
        if f_sc is not None and "a" <= ch <= "z":
            use_font = f_sc
            use_ascent = sc_ascent
            draw_ch = ch.upper()

        bb = use_font.getbbox(draw_ch)
        if bb is None:
            advances.append(int(space_adv_ss))
            continue

        gw = bb[2] - bb[0]
        gh = bb[3] - bb[1]
        # Center glyph ink horizontally in the 128px cell
        tx = int(round(x0 + (cs - gw) * 0.5 - bb[0]))
        # Align glyph baseline strictly to y_base
        ty = int(round(y0 + y_base - use_ascent))

        # Keep extreme tall/deep punctuation (` | @ [ ] _) safely inside the cell guard rails
        top_ink = ty + bb[1]
        bot_ink = ty + bb[3]
        if top_ink < y0 + guard:
            ty += (y0 + guard) - top_ink
        elif bot_ink > y0 + cs - guard:
            ty -= bot_ink - (y0 + cs - guard)

        # Keep extra-wide glyphs safely inside horizontal guard rails
        left_ink = tx + bb[0]
        right_ink = tx + bb[2]
        if left_ink < x0 + guard:
            tx += (x0 + guard) - left_ink
        if right_ink > x0 + cs - guard:
            tx -= right_ink - (x0 + cs - guard)

        dr.text((tx, ty), draw_ch, font=use_font, fill=255)

        if mono_adv_ss > 0:
            # Consolas Bold: clean tabular UI width with gentle trim on narrow punctuation
            if ch in (".", ",", ":", ";", "'", "!", "|"):
                adv = int(round(mono_adv_ss * 0.68))
            elif ch in ("(", ")", "[", "]", "`"):
                adv = int(round(mono_adv_ss * 0.80))
            elif ch in ("i", "l", "I"):
                adv = int(round(mono_adv_ss * 0.88))
            else:
                adv = int(mono_adv_ss)
        else:
            # Perpetua Titling MT Bold: exact proportional ink width + stately tracking
            extra = tracking_ss
            if ch in (".", ",", ":", ";", "'", "\"", "!"):
                extra = tracking_ss * 0.80
            elif ch in ("-", "/"):
                extra = tracking_ss * 0.90
            adv = int(round(gw + extra))
            adv = max(20, min(cs - 10, adv))

        advances.append(adv)

    # Downsample 4x -> 1x with LANCZOS for razor-sharp smooth AA edges
    im_1x = mask_im.resize((cols * cell_sz, rows * cell_sz), Image.LANCZOS)
    arr = np.array(im_1x, dtype=np.float32)

    # Gentle alpha contrast curve (gamma 0.90) gives crisp screen legibility without thinning strokes
    arr = np.clip(np.power(arr / 255.0, 0.90) * 255.0, 0.0, 255.0).astype(np.uint8)

    # Enforce strict 1px transparent perimeter on EVERY 32x32 cell (zero neighbor bleed under GL_LINEAR!)
    for r_i in range(rows):
        ye = r_i * cell_sz
        arr[ye, :] = 0
        arr[ye + cell_sz - 1, :] = 0
    for c_i in range(cols):
        xe = c_i * cell_sz
        arr[:, xe] = 0
        arr[:, xe + cell_sz - 1] = 0

    arr[arr <= 2] = 0
    return arr[..., None], advances, center_frac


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


def format_u8_table(name, vals, cols=16):
    lines = [f"static const unsigned char {name}[{len(vals)}] = {{"]
    for i in range(0, len(vals), cols):
        chunk = vals[i:i + cols]
        comma = "," if i + cols < len(vals) else ""
        lines.append("\t" + ", ".join(f"{v:3d}" for v in chunk) + comma)
    lines.append("};")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview-dir", default="", help="Optional directory to save preview PNGs of every baked texture")
    args = ap.parse_args()

    patches = load_retail_patches()

    metal = gen_vom_metal(patches, size=192)
    rivet = gen_vom_rivet(metal, size=28)
    card_rest = gen_vom_card(patches, selected=False, w=256, h=48)
    card_sel = gen_vom_card(patches, selected=True, w=256, h=48)
    ruby_off = gen_vom_ruby(patches, metal, lit=False, size=48)
    ruby_on = gen_vom_ruby(patches, metal, lit=True, size=48)
    sort_btn = gen_vom_sort_btn(metal, rivet, hover=False, w=192, h=38)
    sort_btn_hov = gen_vom_sort_btn(metal, rivet, hover=True, w=192, h=38)
    odom_cell = gen_vom_odom_cell(patches, w=40, h=48)
    neon_sign = gen_vom_neon_sign(w=512, h=120)
    neon_font, neon_adv = gen_vom_neon_font(cols=16, rows=4, cell_sz=24)
    soft_glow = gen_vom_soft_glow(size=64)

    font_titling, titling_adv, titling_cfrac = gen_vom_font_atlas(
        FONT_PERTIBD, font_px_ss=92, smallcaps_scale=0.83, tracking_ss=10.5,
        space_adv_ss=36, mono_adv_ss=0, cols=16, rows=6, cell_sz=32
    )
    font_ui, ui_adv, ui_cfrac = gen_vom_font_atlas(
        FONT_CONSOLAB, font_px_ss=96, smallcaps_scale=0.0, tracking_ss=0.0,
        space_adv_ss=42, mono_adv_ss=54, cols=16, rows=6, cell_sz=32
    )

    # Gentle 6-bit quantization on RGB metal/card/button surfaces only (never on alpha gradients or fonts!)
    def q6_rgb(a):
        return (a & 0xFC).astype(np.uint8)

    neon_sign_out = neon_sign.copy()
    neon_sign_out[..., :3] = q6_rgb(neon_sign_out[..., :3])
    neon_font_out = neon_font.copy()
    neon_font_out[..., :3] = q6_rgb(neon_font_out[..., :3])
    metal = q6_rgb(metal)
    card_rest = q6_rgb(card_rest)
    card_sel = q6_rgb(card_sel)
    sort_btn = q6_rgb(sort_btn)
    sort_btn_hov = q6_rgb(sort_btn_hov)

    # Re-verify resting card top/bottom luminance parity after quantization!
    for label, c_arr in (("vom_card_rest", card_rest), ("vom_card_sel", card_sel)):
        hh = c_arr.shape[0] // 2
        tl = float(c_arr[2:hh - 2].mean())
        bl = float(c_arr[hh + 2:-2].mean())
        assert abs(tl - bl) < 0.8, f"Post-q6 uneven lighting in {label}: top={tl:.2f} bot={bl:.2f}"
        print(f"  [check] {label}: top_luma={tl:.2f} bot_luma={bl:.2f} diff={abs(tl-bl):.3f}")

    assets = [
        ("vom_neon_sign",    neon_sign_out, 4, 0),
        ("vom_neon_font",    neon_font_out, 4, 0),
        ("vom_soft_glow",    soft_glow,     1, 0),
        ("vom_font_titling", font_titling,  1, 0),
        ("vom_font_ui",      font_ui,       1, 0),
        ("vom_metal",        metal,         3, 1),
        ("vom_card_rest",    card_rest,     3, 0),
        ("vom_card_sel",     card_sel,      3, 0),
        ("vom_ruby_off",     ruby_off,      3, 0),
        ("vom_ruby_on",      ruby_on,       3, 0),
        ("vom_sort_btn",     sort_btn,      3, 0),
        ("vom_sort_btn_hov", sort_btn_hov,  3, 0),
        ("vom_odom_cell",    odom_cell,     3, 0),
        ("vom_rivet",        rivet,         4, 0),
    ]

    if args.preview_dir:
        os.makedirs(args.preview_dir, exist_ok=True)
        for name, arr, ch, _ in assets:
            if ch == 1:
                # Save preview with crisp white glyphs over dark charcoal backdrop for easy visual inspection,
                # plus exact RGBA atlas when requested
                h_a, w_a, _ = arr.shape
                rgba_p = np.zeros((h_a, w_a, 4), dtype=np.uint8)
                rgba_p[..., 0] = 255
                rgba_p[..., 1] = 255
                rgba_p[..., 2] = 255
                rgba_p[..., 3] = arr[..., 0]
                # Composite onto dark slate so preview PNG is immediately legible in any viewer
                bg = np.full((h_a, w_a, 3), (24, 28, 24), dtype=np.float32)
                af = arr[..., 0].astype(np.float32)[..., None] / 255.0
                comp = np.clip(245.0 * af + bg * (1.0 - af), 0, 255).astype(np.uint8)
                Image.fromarray(comp, "RGB").save(os.path.join(args.preview_dir, f"{name}.png"))
            elif ch == 4:
                Image.fromarray(arr, "RGBA").save(os.path.join(args.preview_dir, f"{name}.png"))
            else:
                Image.fromarray(arr, "RGB").save(os.path.join(args.preview_dir, f"{name}.png"))

        # Also render a composite preview of vom_neon_sign over a mid-bright world tone to verify dark outer glow!
        ns = neon_sign_out.astype(np.float32)
        bg_mid = np.full((ns.shape[0], ns.shape[1], 3), (125.0, 122.0, 112.0), dtype=np.float32)
        na = ns[..., 3:4] / 255.0
        comp_ns = np.clip(ns[..., :3] * na + bg_mid * (1.0 - na), 0, 255).astype(np.uint8)
        Image.fromarray(comp_ns, "RGB").save(os.path.join(args.preview_dir, "vom_neon_sign_over_bright.png"))

    out_lines = [
        "/*",
        " * cl_vote_assets.h: Auto-generated by tools/gen_vote_assets.py — DO NOT EDIT BY HAND.",
        " * Retail-calibrated 3D Pawn-O-Matic UI textures & supersampled bitmap fonts for Vote-O-Matic",
        " * (lossless PNG-Sub-filtered + raw RFC 1951 DEFLATE; inflated on demand via Inf_Buffer).",
        " */",
        "#ifndef CL_VOTE_ASSETS_H",
        "#define CL_VOTE_ASSETS_H",
        "",
        "#define VOM_NEON_FONT_COLS    16",
        "#define VOM_NEON_FONT_ROWS    4",
        "#define VOM_NEON_FONT_CELL    24",
        "",
        "#define VOM_FONT_COLS         16",
        "#define VOM_FONT_ROWS         6",
        "#define VOM_FONT_CELL         32",
        "#define VOM_FONT_ADV_UNIT     128.0f",
        f"#define VOM_FONT_TITLING_CY   {titling_cfrac:.4f}f",
        f"#define VOM_FONT_UI_CY        {ui_cfrac:.4f}f",
        "",
        format_u8_table("vom_neon_font_adv", neon_adv, cols=16),
        "",
        format_u8_table("vom_font_titling_adv", titling_adv, cols=16),
        "",
        format_u8_table("vom_font_ui_adv", ui_adv, cols=16),
        "",
        "typedef struct {",
        "\tconst char          *name;",
        "\tint                  width;",
        "\tint                  height;",
        "\tint                  channels;  /* 1 = A8 (white RGB + alpha), 3 = RGB24 (A=255), 4 = RGBA32 */",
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
