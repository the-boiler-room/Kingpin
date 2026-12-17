"""Generate authentic Kingpin (1999) UI textures for KPX:
  1. Crash Pre-Round Countdown (Option 1: Weathered Alley Notice — Refined Current):
     384x192 shared LIA cardstock (-> Crash Squad navy / Crenshaw Mafia crimson / antique gold),
     ROUND START header, glowing numerals 1..5, and glowing GO!
  2. F4 Vote Menu & Active Vote HUD (Option 7: Stepped Art Deco Marquee Crown):
     256x256 smoked obsidian/espresso weathered cardstock, 512x64 continuous stepped oxblood
     marquee crown inlay, 512x32 oxblood header strip, and 8 centered Radio City Art Deco
     title plaques.

Outputs compact PNG-compressed byte arrays to:
  src/ref_gl/gl_kpx_ui_data.h
and renders a full visual inspection sheet over a real in-game Crash frame.
"""
import io
import math
import os
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

REPO_KP = r'C:\Repos\kpx\deps\kingpin'
HDR_OUT = os.path.join(REPO_KP, r'src\ref_gl\gl_kpx_ui_data.h')
SCRATCH = r'C:\Users\eayoc\.gemini\antigravity\brain\0d7fa943-0848-4218-a12f-3318abd0282f\scratch'
USER_SHOT = r'C:\Users\eayoc\.gemini\antigravity\brain\5f218962-4524-4163-8fed-55ab9182f98a\.user_uploaded\media_1797494502790_e4dd1eb7.jpg'
FONT_TCB = r'C:\Windows\Fonts\TCB_____.TTF'


def value_noise(w, h, grid_w, grid_h, seed):
    rng = np.random.default_rng(seed)
    g = rng.random((grid_h + 1, grid_w + 1), dtype=np.float32)
    y = np.linspace(0, grid_h, h, endpoint=False, dtype=np.float32)
    x = np.linspace(0, grid_w, w, endpoint=False, dtype=np.float32)
    yi = np.floor(y).astype(np.int32)
    xi = np.floor(x).astype(np.int32)
    yf = y - yi
    xf = x - xi
    u = xf * xf * xf * (xf * (xf * 6 - 15) + 10)
    v = yf * yf * yf * (yf * (yf * 6 - 15) + 10)
    g00 = g[yi[:, None], xi[None, :]]
    g10 = g[yi[:, None], xi[None, :] + 1]
    g01 = g[yi[:, None] + 1, xi[None, :]]
    g11 = g[yi[:, None] + 1, xi[None, :] + 1]
    nx0 = g00 * (1.0 - u[None, :]) + g10 * u[None, :]
    nx1 = g01 * (1.0 - u[None, :]) + g11 * u[None, :]
    return nx0 * (1.0 - v[:, None]) + nx1 * v[:, None]


def fbm(w, h, octaves, seed_base):
    acc = np.zeros((h, w), dtype=np.float32)
    amp_sum = 0.0
    for i, (gx, gy, amp) in enumerate(octaves):
        acc += value_noise(w, h, gx, gy, seed_base + i * 37) * amp
        amp_sum += amp
    return acc / amp_sum


def ramp3(luma, pal3):
    d, m, hi = [np.array(c, dtype=np.float32) for c in pal3]
    lo_t = np.clip(luma * 2.0, 0.0, 1.0)[..., None]
    hi_t = np.clip((luma - 0.5) * 2.0, 0.0, 1.0)[..., None]
    return np.where((luma < 0.5)[..., None], d * (1.0 - lo_t) + m * lo_t, m * (1.0 - hi_t) + hi * hi_t)


def notched_rect_poly(x0, y0, x1, y1, notch):
    n = notch
    return [
        (x0 + n, y0), (x1 - n, y0),
        (x1 - n, y0 + n), (x1, y0 + n),
        (x1, y1 - n), (x1 - n, y1 - n),
        (x1 - n, y1), (x0 + n, y1),
        (x0 + n, y1 - n), (x0, y1 - n),
        (x0, y0 + n), (x0 + n, y0 + n),
    ]


def to_png_bytes(im):
    buf = io.BytesIO()
    im.save(buf, format='PNG', optimize=True)
    return buf.getvalue()


# =============================================================================
# 1. CRASH PRE-ROUND COUNTDOWN CARD (Option 1 — Weathered Alley Notice Refined)
#    384x192 shared LIA (2x supersampled from 768x384 -> blue / red / gold)
#    Exact Option 1 proportions (normalized to 648x324 reference design).
# =============================================================================
def generate_countdown_card_lia():
    W, H = 384, 192
    SW, SH = W * 2, H * 2
    s = SW / 648.0
    yy, xx = np.mgrid[0:SH, 0:SW].astype(np.float32)
    x0 = 14.0 * s
    y0 = 10.0 * s
    x1 = SW - 16.0 * s
    y1 = SH - 14.0 * s

    # Refined organic weathered cardstock edge contour (Option 1 jit_amp = 2.0)
    jit_amp = 2.0 * s
    edge_jit = (
        (value_noise(SW, SH, 28, 14, 141) - 0.5) * jit_amp
        + (value_noise(SW, SH, 96, 48, 142) - 0.5) * (jit_amp * 0.45)
    )

    def nick(cx, cy, rx, ry, depth):
        d = ((xx - cx) / rx) ** 2 + ((yy - cy) / ry) ** 2
        return depth * np.exp(-d * 2.5)

    ns = 0.95 * s
    nicks = (
        nick(SW * 0.24, y0, 4.6 * s, 3.8 * s, 3.0 * ns)
        + nick(SW * 0.78, y1, 5.4 * s, 4.0 * s, 3.2 * ns)
        + nick(x0, SH * 0.58, 3.8 * s, 4.4 * s, 2.6 * ns)
        + nick(x1, SH * 0.34, 3.8 * s, 4.4 * s, 2.5 * ns)
    )
    dl = (xx - x0) + edge_jit - nicks
    dr = (x1 - xx) + edge_jit - nicks
    dt = (yy - y0) + edge_jit - nicks
    db = (y1 - yy) + edge_jit - nicks
    d_in = np.minimum(np.minimum(dl, dr), np.minimum(dt, db))
    card_mask = np.clip((d_in + 0.8 * s) / (1.8 * s), 0.0, 1.0)

    # Soft drop shadow
    sh_im = Image.fromarray((card_mask * 255).astype(np.uint8), 'L')
    sh_off = Image.new('L', (SW, SH), 0)
    sh_off.paste(sh_im, (int(round(5 * s)), int(round(8 * s))))
    sh_arr = np.asarray(sh_off.filter(ImageFilter.GaussianBlur(radius=5.2 * s)), dtype=np.float32) / 255.0 * 0.66

    # Weathered cardstock grain, fibers & subtle diagonal fold crease
    coarse = fbm(SW, SH, [(5, 3, 0.44), (11, 6, 0.32), (24, 12, 0.24)], 223)
    grain = fbm(SW, SH, [(64, 32, 0.55), (160, 80, 0.45)], 331)
    fibers = value_noise(SW, SH, 28, 140, 439) - 0.5
    rng = np.random.default_rng(541)
    speck = (rng.random((SH, SW), dtype=np.float32) - 0.5) * 0.065

    luma = 0.60 + (coarse - 0.5) * 0.38 + (grain - 0.5) * 0.18 + fibers * 0.055 + speck

    wob = (value_noise(SW, SH, 10, 6, 631) - 0.5) * (14.0 * s)
    d_crease = (xx - SW * 0.72) * 0.36 + (yy - SH * 0.44) * 0.93 + wob
    luma += 0.95 * (
        -0.095 * np.exp(-((d_crease - 1.5 * s) / (5.8 * s)) ** 2)
        + 0.060 * np.exp(-((d_crease + 3.2 * s) / (4.5 * s)) ** 2)
    )

    nx = (xx - SW * 0.5) / ((x1 - x0) * 0.5)
    ny = (yy - SH * 0.5) / ((y1 - y0) * 0.5)
    edge_prox = np.maximum(np.abs(nx), np.abs(ny))
    corner_prox = np.sqrt(nx * nx + ny * ny) / math.sqrt(2.0)
    vignette = np.clip((edge_prox - 0.56) / 0.44, 0.0, 1.0) ** 1.65 * 0.34
    vignette += np.clip((corner_prox - 0.48) / 0.52, 0.0, 1.0) ** 1.85 * 0.24
    grad_v = (yy - y0) / (y1 - y0)
    luma = luma + (0.5 - grad_v) * 0.12 - vignette

    # Tactile paper edge bevel
    rim_t = np.clip(1.0 - np.abs(dt - 2.2 * s) / (3.2 * s), 0.0, 1.0) * 0.15
    rim_b = np.clip(1.0 - np.abs(db - 2.2 * s) / (3.8 * s), 0.0, 1.0) * 0.20
    rim_l = np.clip(1.0 - np.abs(dl - 2.2 * s) / (3.2 * s), 0.0, 1.0) * 0.09
    rim_r = np.clip(1.0 - np.abs(dr - 2.2 * s) / (3.8 * s), 0.0, 1.0) * 0.14
    luma = np.clip(luma + rim_t + rim_l - rim_b - rim_r, 0.04, 0.96)

    # Dark charcoal letterpress ink: double notched Art Deco frame, header double rule,
    # recessed notched numeral well, flanking speed-lines, and bottom recessed fuse trough
    ink_img = Image.new('L', (SW, SH), 0)
    di = ImageDraw.Draw(ink_img)

    w_thick = max(4, int(round(4.0 * s)))
    w_med = max(3, int(round(3.0 * s)))
    w_thin = max(2, int(round(2.0 * s)))

    di.polygon(notched_rect_poly(x0 + 14 * s, y0 + 14 * s, x1 - 14 * s, y1 - 14 * s, 20 * s),
               outline=244, width=w_thick)
    di.polygon(notched_rect_poly(x0 + 25 * s, y0 + 25 * s, x1 - 25 * s, y1 - 25 * s, 15 * s),
               outline=202, width=w_thin)

    # Header double rule beneath "ROUND START" (y = 98/324 and 104/324)
    hy1 = int(round(SH * (98.0 / 324.0)))
    hy2 = int(round(SH * (104.0 / 324.0)))
    di.line([(x0 + 48 * s, hy1), (x1 - 48 * s, hy1)], fill=232, width=w_med)
    di.line([(x0 + 72 * s, hy2), (x1 - 72 * s, hy2)], fill=148, width=w_thin)

    # Recessed Art Deco notched numeral chamber (center y = 0.570)
    wx0 = int(round(SW * 0.355))
    wy0 = int(round(SH * 0.370))
    wx1 = int(round(SW * 0.645))
    wy1 = int(round(SH * 0.770))
    di.polygon(notched_rect_poly(wx0, wy0, wx1, wy1, 14 * s), fill=172, outline=242, width=w_thick)
    di.polygon(notched_rect_poly(wx0 + 8 * s, wy0 + 8 * s, wx1 - 8 * s, wy1 - 8 * s, 9 * s),
               outline=150, width=w_thin)

    # Flanking horizontal Art Deco double speed-lines left & right of numeral well
    mid_y = (wy0 + wy1) // 2
    for dy_off, lw in [(-8 * s, w_med), (8 * s, w_thin)]:
        di.line([(x0 + 48 * s, mid_y + dy_off), (wx0 - 16 * s, mid_y + dy_off)], fill=214, width=lw)
        di.line([(wx1 + 16 * s, mid_y + dy_off), (x1 - 48 * s, mid_y + dy_off)], fill=214, width=lw)

    # Bottom recessed fuse trough (exact match to Option 1: x=66..582/648, y=268..286/324)
    tx0 = int(round(SW * (66.0 / 648.0)))
    tx1 = int(round(SW * (582.0 / 648.0)))
    ty0 = int(round(SH * ((324.0 - 56.0) / 324.0)))
    ty1 = int(round(SH * ((324.0 - 38.0) / 324.0)))
    di.rectangle([tx0, ty0, tx1, ty1], fill=202, outline=245, width=w_med)

    ink_arr = np.asarray(ink_img, dtype=np.float32) / 255.0
    ink_wear = fbm(SW, SH, [(36, 18, 0.50), (110, 54, 0.50)], 789)
    ink_soft = np.asarray(ink_img.filter(ImageFilter.GaussianBlur(radius=0.7 * s)), dtype=np.float32) / 255.0
    ink_arr = np.maximum(ink_arr * 0.86, ink_soft) * (0.72 + 0.28 * ink_wear)

    outer_soot = np.clip(1.0 - d_in / (9.0 * s), 0.0, 1.0) ** 1.55 * 0.40 * card_mask
    ink_arr = np.clip(np.maximum(ink_arr, outer_soot), 0.0, 1.0) * card_mask

    total_alpha = np.clip(card_mask + sh_arr * (1.0 - card_mask), 0.0, 1.0)
    shadow_only = np.clip(1.0 - card_mask, 0.0, 1.0)
    final_ink = np.clip(ink_arr * card_mask + shadow_only, 0.0, 1.0)
    final_luma = luma * card_mask

    def down_u8(arr):
        im = Image.fromarray(np.clip(arr * 255.0 + 0.5, 0, 255).astype(np.uint8), 'L')
        return np.asarray(im.resize((W, H), Image.Resampling.LANCZOS), dtype=np.uint8)

    lia = np.stack([down_u8(final_luma), down_u8(final_ink), down_u8(total_alpha)], axis=2)
    return Image.fromarray(lia, 'RGB')


def colorize_lia(lia_im, pal):
    arr = np.asarray(lia_im, dtype=np.float32) / 255.0
    l, k, a = arr[..., 0], arr[..., 1], arr[..., 2]
    d, m, hi, ink = [np.array(c, dtype=np.float32) for c in pal]
    lo_t = np.clip(l * 2.0, 0.0, 1.0)[..., None]
    hi_t = np.clip((l - 0.5) * 2.0, 0.0, 1.0)[..., None]
    c_lo = d * (1.0 - lo_t) + m * lo_t
    c_hi = m * (1.0 - hi_t) + hi * hi_t
    paper = np.where((l < 0.5)[..., None], c_lo, c_hi)
    rgb = paper * (1.0 - k[..., None]) + ink * k[..., None]
    out = np.zeros((arr.shape[0], arr.shape[1], 4), dtype=np.uint8)
    out[..., :3] = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8)
    return Image.fromarray(out, 'RGBA')


# =============================================================================
# 2. RADIO CITY ART DECO DISPLAY TEXT GENERATOR (2x supersampled + optional glow)
# =============================================================================
def generate_deco_text(text, W, H, font_px, track=4, centered=True,
                       top_col=(0.99, 0.95, 0.87), bot_col=(0.90, 0.78, 0.50),
                       sh_col=(0.05, 0.02, 0.01), seed=901, outline_alpha=0.52,
                       glow_col=None, glow_alpha=0.0):
    SW, SH = W * 2, H * 2
    font = ImageFont.truetype(FONT_TCB, int(round(font_px)))
    tr_i = int(round(track))

    glyph_adv = []
    tot_w = 0
    for idx, ch in enumerate(text):
        gw = int(round(font.getlength(ch)))
        glyph_adv.append((ch, gw))
        tot_w += gw + (tr_i if idx < len(text) - 1 else 0)

    tmp = Image.new('L', (SW, SH), 0)
    dt = ImageDraw.Draw(tmp)
    cx0 = (SW - tot_w) // 2 if centered else 12
    tb = font.getbbox(text)
    th = tb[3] - tb[1]
    by0 = (SH - th) // 2 - tb[1]
    cx = cx0
    for ch, gw in glyph_adv:
        dt.text((cx, by0), ch, font=font, fill=255)
        cx += gw + tr_i

    arr_t = np.asarray(tmp)
    ys, xs = np.where(arr_t > 20)
    fill_mask = Image.new('L', (SW, SH), 0)
    ink_frac_w = 0.0
    if len(xs):
        cur_cx = (xs.min() + xs.max()) * 0.5
        cur_cy = (ys.min() + ys.max()) * 0.5
        ink_frac_w = float(xs.max() - xs.min() + 1) / float(SW)
        dx = int(round((SW * 0.5 - cur_cx) if centered else (12.0 - xs.min())))
        dy = int(round(SH * 0.5 - cur_cy))
        fill_mask.paste(tmp, (dx, dy))
    else:
        fill_mask = tmp

    sh_mask = Image.new('L', (SW, SH), 0)
    sh_mask.paste(fill_mask, (4, 6))
    sh_soft = sh_mask.filter(ImageFilter.GaussianBlur(radius=2.0))
    out_mask = fill_mask.filter(ImageFilter.MaxFilter(3))

    fa = np.asarray(fill_mask, dtype=np.float32) / 255.0
    oa = np.asarray(out_mask, dtype=np.float32) / 255.0 * outline_alpha
    sa = np.asarray(sh_soft, dtype=np.float32) / 255.0 * 0.88

    yy = np.linspace(0.0, 1.0, SH, dtype=np.float32)[:, None]
    grain = fbm(SW, SH, [(max(4, SW // 16), max(4, SH // 8), 0.5),
                         (max(8, SW // 6), max(4, SH // 3), 0.5)], seed)
    tc = np.array(top_col, dtype=np.float32)
    bc = np.array(bot_col, dtype=np.float32)
    fill_rgb = np.clip((tc * (1.0 - yy[..., None]) + bc * yy[..., None])
                       * (0.94 + 0.08 * grain[..., None]), 0.0, 1.0)
    sc = np.array(sh_col, dtype=np.float32)

    bg_a = np.maximum(sa, oa)
    out_a = fa + bg_a * (1.0 - fa)
    safe_a = np.maximum(out_a, 1e-5)
    out_rgb = (fill_rgb * fa[..., None] + sc * (bg_a * (1.0 - fa))[..., None]) / safe_a[..., None]

    if glow_col is not None and glow_alpha > 0.0:
        gm = fill_mask.filter(ImageFilter.GaussianBlur(radius=7.5))
        ga = np.asarray(gm, dtype=np.float32) / 255.0 * glow_alpha
        gc = np.array(glow_col, dtype=np.float32)
        tot_a = out_a + ga * (1.0 - out_a)
        safe_t = np.maximum(tot_a, 1e-5)
        out_rgb = (out_rgb * out_a[..., None] + gc * (ga * (1.0 - out_a))[..., None]) / safe_t[..., None]
        out_a = tot_a

    rgba_2x = np.zeros((SH, SW, 4), dtype=np.uint8)
    rgba_2x[..., :3] = np.clip(out_rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    rgba_2x[..., 3] = np.clip(out_a * 255.0 + 0.5, 0, 255).astype(np.uint8)
    return Image.fromarray(rgba_2x, 'RGBA').resize((W, H), Image.Resampling.LANCZOS), ink_frac_w


# =============================================================================
# 3. OPTION 7 VOTE MENU: SMOKED OBSIDIAN CARDSTOCK, STEPPED OXBLOOD CROWN & HEADER
# =============================================================================
def generate_vote_paper():
    """256x256 smoked obsidian-espresso weathered Kingpin cardstock (Option 7)."""
    W, H = 256, 256
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)

    coarse = fbm(W, H, [(5, 4, 0.44), (11, 9, 0.32), (26, 20, 0.24)], 7201)
    grain = fbm(W, H, [(60, 48, 0.55), (144, 116, 0.45)], 7308)
    fibers = value_noise(W, H, 32, 128, 7410) - 0.5
    rng = np.random.default_rng(7512)
    speck = (rng.random((H, W), dtype=np.float32) - 0.5) * 0.055

    luma = 0.54 + (coarse - 0.5) * 0.36 + (grain - 0.5) * 0.19 + fibers * 0.055 + speck

    # Subtle weathered paper diagonal crease (Option 7 crease_strength = 0.75)
    wob = (value_noise(W, H, 10, 8, 7614) - 0.5) * 10.0
    d1 = (xx - W * 0.68) * 0.42 + (yy - H * 0.38) * 0.91 + wob
    luma += 0.75 * (-0.085 * np.exp(-((d1 - 1.0) / 5.0) ** 2) + 0.050 * np.exp(-((d1 + 2.8) / 4.0) ** 2))

    # Dark alley-soot perimeter vignette + subtle warm overhead lamp glow
    nx = (xx - W * 0.5) / (W * 0.5)
    ny = (yy - H * 0.5) / (H * 0.5)
    edge = np.maximum(np.abs(nx), np.abs(ny))
    rad = np.sqrt(nx * nx + ny * ny) / math.sqrt(2.0)
    vig = np.clip((edge - 0.56) / 0.44, 0.0, 1.0) ** 1.6 * 0.36 + np.clip((rad - 0.45) / 0.55, 0.0, 1.0) ** 1.8 * 0.22
    lamp = 0.12 * np.exp(-((nx * 0.85) ** 2 + ((ny + 0.65) * 0.9) ** 2) * 1.4)
    luma = np.clip(luma + lamp - vig, 0.04, 0.96)

    pal3 = ((0.048, 0.036, 0.027), (0.114, 0.088, 0.064), (0.194, 0.146, 0.102))
    rgb = ramp3(luma, pal3)

    out = np.zeros((H, W, 4), dtype=np.uint8)
    out[..., :3] = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = 248
    return Image.fromarray(out, 'RGBA')


def generate_vote_crown():
    """512x64 continuous weathered crimson-oxblood stepped Art Deco marquee crown inlay.
    Upper Tier 1 occupies y=0..16 (25% height) and x=60..452 (76.56% width), seamlessly
    matching (cw_top - 8) / (cw_mid - 8) across all F4 vote menu screen widths.
    """
    W, H = 512, 64
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    nx = (xx - W * 0.5) / (W * 0.5)
    ny = yy / float(H - 1)

    coarse = fbm(W, H, [(8, 2, 0.45), (20, 4, 0.33), (48, 8, 0.22)], 7701)
    grain = fbm(W, H, [(96, 16, 0.55), (220, 32, 0.45)], 7748)
    rng = np.random.default_rng(7778)
    speck = (rng.random((H, W), dtype=np.float32) - 0.5) * 0.055

    luma = 0.58 + (coarse - 0.5) * 0.34 + (grain - 0.5) * 0.16 + speck
    luma += (0.42 - ny) * 0.26 - np.clip((np.abs(nx) - 0.65) / 0.35, 0.0, 1.0) ** 1.6 * 0.28
    luma = np.clip(luma, 0.05, 0.96)

    pal3 = ((0.18, 0.034, 0.025), (0.42, 0.086, 0.062), (0.60, 0.148, 0.102))
    rgb = ramp3(luma, pal3)

    step_y = 16
    t1_x0 = 60
    t1_x1 = W - 60

    # Subtle warm antique-brass top catchlight on Tier 1 top edge AND Tier 2 shoulder ledges
    glint = np.array([0.94, 0.74, 0.34], dtype=np.float32)
    rgb[0:2, t1_x0:t1_x1] = np.clip(rgb[0:2, t1_x0:t1_x1] * 0.45 + glint * 0.55, 0, 1)
    rgb[step_y:step_y + 2, 0:t1_x0] = np.clip(rgb[step_y:step_y + 2, 0:t1_x0] * 0.50 + glint * 0.50, 0, 1)
    rgb[step_y:step_y + 2, t1_x1:W] = np.clip(rgb[step_y:step_y + 2, t1_x1:W] * 0.50 + glint * 0.50, 0, 1)
    # Dark engraved lower lip just above the brass marquee divider
    rgb[H - 2:H, :] *= 0.34

    alpha = np.full((H, W), 252, dtype=np.uint8)
    alpha[0:step_y, 0:t1_x0] = 0
    alpha[0:step_y, t1_x1:W] = 0

    out = np.zeros((H, W, 4), dtype=np.uint8)
    out[..., :3] = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = alpha
    return Image.fromarray(out, 'RGBA')


def generate_vote_hdrbg():
    """512x32 weathered Kingpin crimson-oxblood header strip (Active Vote HUD & KPX Features)."""
    W, H = 512, 32
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    coarse = fbm(W, H, [(8, 2, 0.45), (20, 4, 0.33), (48, 8, 0.22)], 1701)
    grain = fbm(W, H, [(96, 12, 0.55), (220, 24, 0.45)], 1747)
    rng = np.random.default_rng(1777)
    speck = (rng.random((H, W), dtype=np.float32) - 0.5) * 0.055

    nx = (xx - W * 0.5) / (W * 0.5)
    ny = yy / float(H - 1)
    luma = 0.58 + (coarse - 0.5) * 0.34 + (grain - 0.5) * 0.16 + speck
    luma += (0.42 - ny) * 0.26 - np.clip((np.abs(nx) - 0.65) / 0.35, 0.0, 1.0) ** 1.6 * 0.28
    luma = np.clip(luma, 0.05, 0.96)

    pal3 = ((0.18, 0.034, 0.025), (0.42, 0.086, 0.062), (0.60, 0.148, 0.102))
    rgb = ramp3(luma, pal3)

    glint = np.array([0.94, 0.74, 0.34], dtype=np.float32)
    rgb[0:2, :] = np.clip(rgb[0:2, :] * 0.45 + glint * 0.55, 0, 1)
    rgb[H - 2:H, :] *= 0.34

    out = np.zeros((H, W, 4), dtype=np.uint8)
    out[..., :3] = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = 250
    return Image.fromarray(out, 'RGBA')


def c_array(name, data):
    lines = [f'static const unsigned char {name}[{len(data)}] = {{']
    for i in range(0, len(data), 16):
        chunk = ','.join(f'0x{b:02x}' for b in data[i:i + 16])
        lines.append('    ' + chunk + (',' if i + 16 < len(data) else ''))
    lines.append('};')
    return '\n'.join(lines)


def main():
    cd_lia = generate_countdown_card_lia()
    cd_hdr, _ = generate_deco_text(
        "ROUND START", 320, 36, font_px=46, track=6, centered=True,
        top_col=(0.99, 0.96, 0.88), bot_col=(0.90, 0.80, 0.60),
        sh_col=(0.05, 0.02, 0.01), seed=911
    )

    cd_digits = {}
    for d in range(1, 6):
        cd_digits[d], _ = generate_deco_text(
            str(d), 96, 96, font_px=142, track=0, centered=True,
            top_col=(1.00, 0.97, 0.84), bot_col=(0.94, 0.74, 0.28),
            sh_col=(0.04, 0.02, 0.01), seed=920 + d,
            glow_col=(1.00, 0.82, 0.34), glow_alpha=0.28
        )

    cd_go, go_frac = generate_deco_text(
        "GO!", 128, 80, font_px=106, track=4, centered=True,
        top_col=(1.00, 0.98, 0.86), bot_col=(0.96, 0.78, 0.30),
        sh_col=(0.04, 0.02, 0.01), seed=929,
        glow_col=(1.00, 0.84, 0.36), glow_alpha=0.34
    )

    vote_paper = generate_vote_paper()
    vote_crown = generate_vote_crown()
    vote_hdrbg = generate_vote_hdrbg()

    # Centered Radio City Art Deco marquee crown titles (320x40 RGBA, 2x supersampled)
    vote_titles = {
        'main':   ("CALL A VOTE",      58, 7.0),
        'map':    ("CHANGE MAP",       58, 7.0),
        'srv':    ("MOVE TO SERVER",   54, 5.0),
        'kick':   ("KICK PLAYER",      58, 6.5),
        'bots':   ("BOT SETTINGS",     56, 6.0),
        'addbot': ("ADD SPECIFIC BOT", 50, 4.0),
        'opts':   ("SERVER SETTINGS",  52, 4.5),
        'dbg':    ("BOT DEBUG",        58, 7.0),
    }
    vote_title_imgs = {}
    vote_title_fracs = {}
    for idx_k, (k, (txt, fpx, trk)) in enumerate(vote_titles.items()):
        im, frac = generate_deco_text(
            txt, 320, 40, font_px=fpx, track=trk, centered=True,
            top_col=(1.00, 0.96, 0.86), bot_col=(0.92, 0.76, 0.44),
            sh_col=(0.05, 0.015, 0.01), seed=7901 + idx_k * 13,
            glow_col=(1.00, 0.82, 0.36), glow_alpha=0.14
        )
        vote_title_imgs[k] = im
        vote_title_fracs[k] = frac

    blobs = [
        ('kpx_cd_card_lia_png', to_png_bytes(cd_lia)),
        ('kpx_cd_hdr_png',      to_png_bytes(cd_hdr)),
    ]
    for d in range(1, 6):
        blobs.append((f'kpx_cd_d{d}_png', to_png_bytes(cd_digits[d])))
    blobs.append(('kpx_cd_go_png',      to_png_bytes(cd_go)))
    blobs.append(('kpx_vote_paper_png', to_png_bytes(vote_paper)))
    blobs.append(('kpx_vote_crown_png', to_png_bytes(vote_crown)))
    blobs.append(('kpx_vote_hdrbg_png', to_png_bytes(vote_hdrbg)))
    for k in ('main', 'map', 'srv', 'kick', 'bots', 'addbot', 'opts', 'dbg'):
        blobs.append((f'kpx_vote_title_{k}_png', to_png_bytes(vote_title_imgs[k])))

    total_bytes = sum(len(b) for _, b in blobs)
    print(f'Generated {len(blobs)} Kingpin UI PNG assets, total compressed = {total_bytes:,} bytes:')
    for nm, b in blobs:
        print(f'  {nm:26s}: {len(b):6,} bytes')
    print(f'GO! ink_frac_w = {go_frac:.3f}')
    print('Centered marquee title ink_frac_w:')
    for k in ('main', 'map', 'srv', 'kick', 'bots', 'addbot', 'opts', 'dbg'):
        print(f'  {k:8s}: {vote_title_fracs[k]:.3f}')

    header_parts = [
        '/* Auto-generated by tools/build_kpx_ui_art.py -- DO NOT EDIT BY HAND. */',
        '#ifndef GL_KPX_UI_DATA_H',
        '#define GL_KPX_UI_DATA_H',
        '',
    ]
    for nm, b in blobs:
        header_parts.append(c_array(nm, b))
        header_parts.append('')
    header_parts.append('#endif /* GL_KPX_UI_DATA_H */')
    with open(HDR_OUT, 'w', encoding='ascii', newline='\n') as f:
        f.write('\n'.join(header_parts) + '\n')
    print('Wrote', HDR_OUT)

    # Save quick asset preview if scratch directory exists
    if os.path.exists(USER_SHOT):
        os.makedirs(SCRATCH, exist_ok=True)
        PAL_BLUE = ((0.05, 0.11, 0.22), (0.14, 0.29, 0.50), (0.25, 0.44, 0.67), (0.02, 0.04, 0.07))
        PAL_RED  = ((0.23, 0.04, 0.03), (0.56, 0.12, 0.10), (0.74, 0.21, 0.16), (0.06, 0.02, 0.02))
        cd_blue = colorize_lia(cd_lia, PAL_BLUE)
        cd_red  = colorize_lia(cd_lia, PAL_RED)

        def compose_cd(card_rgba, fg_im, is_go, frac):
            cw, ch = 324, 162
            out = card_rgba.resize((cw, ch), Image.Resampling.LANCZOS)
            hw, hh = int(round(cw * 0.84)), int(round(ch * (28.0 / 162.0)))
            out.alpha_composite(cd_hdr.resize((hw, hh), Image.Resampling.LANCZOS),
                                ((cw - hw) // 2, int(round(ch * (18.0 / 162.0)))))
            if is_go:
                gw = int(round(cw * 0.255))
                gh = int(round(gw * (80.0 / 128.0)))
                out.alpha_composite(fg_im.resize((gw, gh), Image.Resampling.LANCZOS),
                                    ((cw - gw) // 2, int(round(ch * 0.570 - gh * 0.5))))
            else:
                dsz = int(round(ch * 0.46))
                out.alpha_composite(fg_im.resize((dsz, dsz), Image.Resampling.LANCZOS),
                                    ((cw - dsz) // 2, int(round(ch * 0.570 - dsz * 0.5))))
            if frac > 0.002:
                dr = ImageDraw.Draw(out, 'RGBA')
                bx0 = int(round(cw * (70.0 / 648.0)))
                bx1 = int(round(cw * (578.0 / 648.0)))
                by0 = int(round(ch * ((324.0 - 53.0) / 324.0)))
                by1 = int(round(ch * ((324.0 - 41.0) / 324.0)))
                fw = max(2, int(round((bx1 - bx0) * frac)))
                dr.rectangle([bx0, by0, bx0 + fw, by1], fill=(232, 184, 72, 246))
                dr.line([(bx0, by0), (bx0 + fw, by0)], fill=(255, 244, 194, 225), width=1)
                dr.line([(bx0, by1), (bx0 + fw, by1)], fill=(120, 82, 20, 210), width=1)
            return out

        sheet = Image.open(USER_SHOT).convert('RGBA').resize((1280, 420), Image.Resampling.LANCZOS)
        sheet.alpha_composite(compose_cd(cd_blue, cd_digits[3], False, 0.78), (64, 48))
        sheet.alpha_composite(compose_cd(cd_red,  cd_digits[2], False, 0.48), (478, 48))
        sheet.alpha_composite(compose_cd(cd_blue, cd_go,        True,  0.00), (892, 48))
        # Also stamp vote crown + sample centered title beneath
        cr_prev = vote_crown.resize((420, 56), Image.Resampling.LANCZOS)
        sheet.alpha_composite(cr_prev, (430, 260))
        sheet.alpha_composite(vote_title_imgs['map'].resize((260, 32), Image.Resampling.LANCZOS), (510, 276))
        out_prev = os.path.join(SCRATCH, 'kpx_ui_assets_check.png')
        sheet.convert('RGB').save(out_prev)
        print('Saved asset check:', out_prev)


if __name__ == '__main__':
    main()
