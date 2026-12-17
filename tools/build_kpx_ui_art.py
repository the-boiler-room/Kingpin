"""Generate authentic Kingpin (1999) UI textures for KPX:
  1. Crash Pre-Round Countdown (Timer Option 7: Circular Deco Medallion + Wings):
     424x172 weathered cardstock notched wings ("ROUND" / "START" fixed across ALL states)
     + central brushed-bronze circular Deco dial (red Mafia, blue Crash Squad, urgent ember,
     and burnished gold launch states), plus 96x64 glowing numerals 1..5 (ember 1) and GO!.
  2. F4 Vote Menu & Active Vote HUD (Option 7: Stepped Art Deco Marquee Crown):
     256x256 smoked obsidian/espresso weathered cardstock, 512x64 continuous stepped oxblood
     marquee crown inlay, 512x32 oxblood header strip, and 8 centered Radio City Art Deco
     title plaques.

Outputs compact PNG-compressed byte arrays to:
  src/ref_gl/gl_kpx_ui_data.h
"""
import io
import math
import os
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

REPO_KP = r'C:\Repos\kpx\deps\kingpin'
HDR_OUT = os.path.join(REPO_KP, r'src\ref_gl\gl_kpx_ui_data.h')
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


def draw_poly_outline(draw, pts, fill, width=2):
    n = len(pts)
    for i in range(n):
        p0 = pts[i]
        p1 = pts[(i + 1) % n]
        draw.line([p0, p1], fill=fill, width=width)
    if width >= 2:
        r = width // 2
        for px, py in pts:
            draw.rectangle([px - r, py - r, px + r, py + r], fill=fill)


def add_drop_shadow(canvas, mask_l, offset=(5, 8), blur=10, opacity=0.66, color=(4, 2, 1)):
    sh = Image.new('L', canvas.size, 0)
    sh.paste(mask_l, offset)
    sh = sh.filter(ImageFilter.GaussianBlur(radius=blur))
    arr = np.asarray(sh, dtype=np.float32) * opacity
    sh_rgba = np.zeros((canvas.height, canvas.width, 4), dtype=np.uint8)
    sh_rgba[..., 0] = color[0]
    sh_rgba[..., 1] = color[1]
    sh_rgba[..., 2] = color[2]
    sh_rgba[..., 3] = np.clip(arr, 0, 255).astype(np.uint8)
    canvas.alpha_composite(Image.fromarray(sh_rgba, 'RGBA'))


def generate_cardstock(w, h, pal3, alpha=250, seed=101, crease=0.85, grain_s=1.0,
                       vig_s=0.34, brushed=False):
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    nx = (xx - w * 0.5) / max(1.0, w * 0.5)
    ny = (yy - h * 0.5) / max(1.0, h * 0.5)

    if brushed:
        coarse = fbm(w, h, [(5, 3, 0.45), (12, 6, 0.33), (26, 12, 0.22)], seed)
        hbrush = value_noise(w, h, 12, max(80, h // 2), seed + 97) - 0.5
        rng = np.random.default_rng(seed + 199)
        speck = (rng.random((h, w), dtype=np.float32) - 0.5) * 0.04
        luma = 0.54 + (coarse - 0.5) * 0.28 + hbrush * 0.14 + speck + (0.45 - (yy / max(1, h))) * 0.14
    else:
        coarse = fbm(w, h, [(5, 3, 0.44), (11, 6, 0.32), (24, 12, 0.24)], seed)
        grain = fbm(w, h, [(64, 32, 0.55), (156, 78, 0.45)], seed + 107)
        fibers = value_noise(w, h, 28, max(96, h // 2), seed + 211) - 0.5
        rng = np.random.default_rng(seed + 313)
        speck = (rng.random((h, w), dtype=np.float32) - 0.5) * 0.06 * grain_s
        luma = (0.56
                + (coarse - 0.5) * 0.36 * grain_s
                + (grain - 0.5) * 0.18 * grain_s
                + fibers * 0.055 * grain_s
                + speck)
        if crease > 0.0:
            wob = (value_noise(w, h, 9, 5, seed + 419) - 0.5) * (w * 0.028)
            d1 = (xx - w * 0.72) * 0.36 + (yy - h * 0.44) * 0.93 + wob
            luma += crease * (
                -0.088 * np.exp(-((d1 - 1.5) / 5.5) ** 2)
                + 0.054 * np.exp(-((d1 + 3.2) / 4.2) ** 2)
            )
        luma += (0.46 - (yy / max(1, h))) * 0.13

    edge = np.maximum(np.abs(nx), np.abs(ny))
    rad = np.sqrt(nx * nx + ny * ny) / math.sqrt(2.0)
    vig = (np.clip((edge - 0.56) / 0.44, 0.0, 1.0) ** 1.65 * vig_s
           + np.clip((rad - 0.46) / 0.54, 0.0, 1.0) ** 1.85 * (vig_s * 0.62))
    luma = np.clip(luma - vig, 0.04, 0.96)

    rgb = ramp3(luma, pal3)
    out = np.zeros((h, w, 4), dtype=np.uint8)
    out[..., :3] = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = int(alpha)
    return Image.fromarray(out, 'RGBA')


def to_png_bytes(im):
    buf = io.BytesIO()
    im.save(buf, format='PNG', optimize=True)
    return buf.getvalue()


# =============================================================================
# 1. RADIO CITY ART DECO DISPLAY TEXT GENERATOR (2x supersampled + optional glow)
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
    sa = np.asarray(sh_soft, dtype=np.float32) / 255.0 * 0.90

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
        gm = fill_mask.filter(ImageFilter.GaussianBlur(radius=8.5))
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
# 2. TIMER OPTION 7 — CIRCULAR DECO MEDALLION + WINGS (424x172 RGBA, 2x SS)
#    Fixed "ROUND" (left wing) and "START" (right wing) across ALL 4 states:
#      red (Mafia/default), blue (Crash Squad), urgent (1s ember), gold (GO!)
#    Dynamic sweeping glowing arc & center numeral are rendered live in cl_kpx_fx.c.
# =============================================================================
PAL_ESPRESSO = ((0.052, 0.038, 0.028), (0.118, 0.090, 0.065), (0.198, 0.148, 0.104))
PAL_OXBLOOD  = ((0.18, 0.034, 0.026),  (0.44, 0.088, 0.066),  (0.64, 0.155, 0.108))
PAL_NAVY     = ((0.05, 0.11, 0.22),    (0.14, 0.29, 0.50),    (0.25, 0.44, 0.67))
PAL_URGENT   = ((0.24, 0.036, 0.024),  (0.56, 0.100, 0.058),  (0.76, 0.190, 0.098))
PAL_GOLD_HDR = ((0.24, 0.155, 0.032),  (0.54, 0.370, 0.085),  (0.76, 0.555, 0.155))
PAL_BRONZE   = ((0.14, 0.10, 0.052),   (0.32, 0.235, 0.115),  (0.52, 0.39, 0.19))

TIMER7_STATES = {
    'red': {
        'body_pal': PAL_ESPRESSO,
        'hdr_pal':  PAL_OXBLOOD,
        'brass':    (218, 168, 72, 245),
        'brass_hi': (246, 212, 126, 248),
        'seed':     701,
    },
    'blue': {
        'body_pal': ((0.038, 0.062, 0.105), (0.082, 0.132, 0.210), (0.142, 0.214, 0.325)),
        'hdr_pal':  PAL_NAVY,
        'brass':    (212, 168, 76, 244),
        'brass_hi': (244, 212, 132, 246),
        'seed':     720,
    },
    'urgent': {
        'body_pal': ((0.072, 0.030, 0.024), (0.152, 0.062, 0.046), (0.240, 0.104, 0.072)),
        'hdr_pal':  PAL_URGENT,
        'brass':    (236, 152, 62, 248),
        'brass_hi': (255, 214, 118, 250),
        'seed':     737,
    },
    'gold': {
        'body_pal': ((0.062, 0.048, 0.024), (0.145, 0.108, 0.052), (0.238, 0.178, 0.084)),
        'hdr_pal':  PAL_GOLD_HDR,
        'brass':    (244, 198, 86, 252),
        'brass_hi': (255, 240, 168, 255),
        'seed':     754,
    },
}


def generate_timer7_base(state_key):
    """Render 424x172 Timer Option 7 base sprite (2x supersampled 848x344).
    Medallion center is dead-centered at (212, 86) with 13px/12px soft drop shadow pad.
    Wings ALWAYS display 'ROUND' (left) and 'START' (right) across all states.
    """
    st = TIMER7_STATES[state_key]
    seed = st['seed']
    cw, ch = 424, 172
    sw, sh = cw * 2, ch * 2
    cx, cy = sw // 2, sh // 2  # (424, 172)

    # Exact build_timer_7 dimensions centered inside padded 848x344 canvas
    rx0, rx1 = cx - 382, cx + 382   # 764px wide (exact 398 - 16 = 382 at 1x)
    ry0, ry1 = cy - 68, cy + 68     # 136px tall
    R = 132                         # 66px radius at 1x -> 132px diameter medallion

    # 1. Soft drop shadow of combined wing + circular medallion silhouette
    card = Image.new('RGBA', (sw, sh), (0, 0, 0, 0))
    rib_poly = notched_rect_poly(rx0, ry0, rx1, ry1, 16)
    sil_mask = Image.new('L', (sw, sh), 0)
    ds = ImageDraw.Draw(sil_mask)
    ds.polygon(rib_poly, fill=255)
    ds.ellipse([cx - R, cy - R, cx + R, cy + R], fill=255)
    add_drop_shadow(card, sil_mask, offset=(8, 12), blur=11, opacity=0.66)

    # 2. Weathered notched Art Deco banner wings behind the medallion
    rib_tex = generate_cardstock(sw, sh, st['body_pal'], alpha=250, seed=seed, crease=0.5)
    m_rib = Image.new('L', (sw, sh), 0)
    ImageDraw.Draw(m_rib).polygon(rib_poly, fill=255)
    rib_layer = Image.new('RGBA', (sw, sh), (0, 0, 0, 0))
    rib_layer.paste(rib_tex, (0, 0), m_rib)

    # Team/state weathered horizontal center inlay band across both wings
    band_tex = generate_cardstock(rx1 - rx0 - 24, 72, st['hdr_pal'], alpha=244, seed=seed + 25, crease=0.25)
    rib_layer.alpha_composite(band_tex, (rx0 + 12, cy - 36))

    dr = ImageDraw.Draw(rib_layer, 'RGBA')
    draw_poly_outline(dr, rib_poly, (14, 9, 6, 255), width=5)
    draw_poly_outline(dr, notched_rect_poly(rx0 + 7, ry0 + 7, rx1 - 7, ry1 - 7, 13), st['brass'], width=4)
    dr.line([(rx0 + 16, cy - 36), (rx1 - 16, cy - 36)], fill=st['brass_hi'], width=3)
    dr.line([(rx0 + 16, cy + 36), (rx1 - 16, cy + 36)], fill=st['brass_hi'], width=3)
    card.alpha_composite(rib_layer)

    # 3. Central Circular Smoked-Brass Art Deco Medallion Dial
    m_med = Image.new('L', (sw, sh), 0)
    ImageDraw.Draw(m_med).ellipse([cx - R, cy - R, cx + R, cy + R], fill=255)
    add_drop_shadow(card, m_med, offset=(0, 4), blur=9, opacity=0.65)

    # Outer brushed antique-bronze circular bezel
    bz_tex = generate_cardstock(sw, sh, PAL_BRONZE, alpha=255, seed=seed + 45, brushed=True, vig_s=0.20)
    med_layer = Image.new('RGBA', (sw, sh), (0, 0, 0, 0))
    med_layer.paste(bz_tex, (0, 0), m_med)

    dr = ImageDraw.Draw(med_layer, 'RGBA')
    dr.ellipse([cx - R, cy - R, cx + R, cy + R], outline=(14, 9, 5, 255), width=5)
    dr.ellipse([cx - R + 5, cy - R + 5, cx + R - 5, cy + R - 5], outline=st['brass_hi'], width=4)

    # Recessed dark smoked dial face (R_in = 114)
    R_in = R - 18
    dr.ellipse([cx - R_in, cy - R_in, cx + R_in, cy + R_in],
               fill=(14, 11, 9, 250), outline=(10, 7, 5, 255), width=4)

    # 12 radial Art Deco clock ticks around dial rim
    for k in range(12):
        ang = math.radians(k * 30 - 90)
        r0 = R_in - 16 if (k % 3 == 0) else R_in - 10
        r1 = R_in - 3
        lw = 4 if (k % 3 == 0) else 2
        dr.line([
            (cx + math.cos(ang) * r0, cy + math.sin(ang) * r0),
            (cx + math.cos(ang) * r1, cy + math.sin(ang) * r1),
        ], fill=st['brass'], width=lw)

    # Dim recessed background arc track ring (r = 82..94 in 2x coords)
    R_arc = R_in - 20  # 94
    dr.ellipse([cx - R_arc, cy - R_arc, cx + R_arc, cy + R_arc], outline=(44, 34, 24, 215), width=12)

    # Inner dark velvet dial core framed by crisp antique-brass ring (r = 0..80 in 2x coords)
    R_core = R_arc - 14  # 80
    dr.ellipse([cx - R_core, cy - R_core, cx + R_core, cy + R_core],
               fill=(16, 12, 10, 248), outline=st['brass'], width=3)

    card.alpha_composite(med_layer)
    out = card.resize((cw, ch), Image.Resampling.LANCZOS)

    # 4. Fixed Art Deco wing labels: ALWAYS "ROUND" (left) and "START" (right)!
    wing_w = 104
    wl, _ = generate_deco_text(
        'ROUND', wing_w, 26, font_px=38, track=6, centered=True,
        top_col=(1.00, 0.96, 0.88), bot_col=(0.92, 0.80, 0.56),
        sh_col=(0.05, 0.02, 0.01), seed=seed + 61, outline_alpha=0.56
    )
    wr, _ = generate_deco_text(
        'START', wing_w, 26, font_px=38, track=6, centered=True,
        top_col=(1.00, 0.96, 0.88), bot_col=(0.92, 0.80, 0.56),
        sh_col=(0.05, 0.02, 0.01), seed=seed + 62, outline_alpha=0.56
    )
    # Center dead-on each wing (exact cx +/- 125 at 1x, matching build_timer_7)
    out.alpha_composite(wl, (cw // 2 - 125 - wing_w // 2, (ch - wl.height) // 2))
    out.alpha_composite(wr, (cw // 2 + 125 - wing_w // 2, (ch - wr.height) // 2))
    return out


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

    wob = (value_noise(W, H, 10, 8, 7614) - 0.5) * 10.0
    d1 = (xx - W * 0.68) * 0.42 + (yy - H * 0.38) * 0.91 + wob
    luma += 0.75 * (-0.085 * np.exp(-((d1 - 1.0) / 5.0) ** 2) + 0.050 * np.exp(-((d1 + 2.8) / 4.0) ** 2))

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
    """512x64 continuous weathered crimson-oxblood stepped Art Deco marquee crown inlay."""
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

    glint = np.array([0.94, 0.74, 0.34], dtype=np.float32)
    rgb[0:2, t1_x0:t1_x1] = np.clip(rgb[0:2, t1_x0:t1_x1] * 0.45 + glint * 0.55, 0, 1)
    rgb[step_y:step_y + 2, 0:t1_x0] = np.clip(rgb[step_y:step_y + 2, 0:t1_x0] * 0.50 + glint * 0.50, 0, 1)
    rgb[step_y:step_y + 2, t1_x1:W] = np.clip(rgb[step_y:step_y + 2, t1_x1:W] * 0.50 + glint * 0.50, 0, 1)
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
    # 1. Timer Option 7 medallion + wings base sprites (fixed ROUND / START labels!)
    t7_bases = {k: generate_timer7_base(k) for k in ('red', 'blue', 'urgent', 'gold')}

    # 2. Timer Option 7 glowing center numerals 1..5 & GO! (96x64 RGBA, exact build_timer_7 proportions)
    cd_digits = {}
    # Numeral 1: Final-second heated ember urgency palette
    cd_digits[1], _ = generate_deco_text(
        '1', 96, 64, font_px=112, track=0, centered=True,
        top_col=(1.00, 0.94, 0.72), bot_col=(0.98, 0.44, 0.18),
        sh_col=(0.05, 0.015, 0.01), seed=781, outline_alpha=0.56,
        glow_col=(1.00, 0.42, 0.14), glow_alpha=0.42
    )
    # Numerals 2..5: Warm ivory-to-antique-gold glow
    for d in range(2, 6):
        cd_digits[d], _ = generate_deco_text(
            str(d), 96, 64, font_px=112, track=0, centered=True,
            top_col=(1.00, 0.96, 0.84), bot_col=(0.94, 0.74, 0.30),
            sh_col=(0.05, 0.02, 0.01), seed=780 + d, outline_alpha=0.56,
            glow_col=(1.00, 0.78, 0.28), glow_alpha=0.28
        )
    # Launch beat GO!: radiant warm ivory/gold glow
    cd_go, go_frac = generate_deco_text(
        'GO!', 96, 64, font_px=72, track=2, centered=True,
        top_col=(1.00, 0.99, 0.90), bot_col=(0.98, 0.80, 0.30),
        sh_col=(0.05, 0.02, 0.01), seed=790, outline_alpha=0.56,
        glow_col=(1.00, 0.86, 0.36), glow_alpha=0.46
    )

    # 3. Option 7 F4 Vote Menu assets (preserved identically)
    vote_paper = generate_vote_paper()
    vote_crown = generate_vote_crown()
    vote_hdrbg = generate_vote_hdrbg()

    vote_titles = {
        'main':   ('CALL A VOTE',      58, 7.0),
        'map':    ('CHANGE MAP',       58, 7.0),
        'srv':    ('MOVE TO SERVER',   54, 5.0),
        'kick':   ('KICK PLAYER',      58, 6.5),
        'bots':   ('BOT SETTINGS',     56, 6.0),
        'addbot': ('ADD SPECIFIC BOT', 50, 4.0),
        'opts':   ('SERVER SETTINGS',  52, 4.5),
        'dbg':    ('BOT DEBUG',        58, 7.0),
    }
    vote_title_imgs = {}
    for idx_k, (k, (txt, fpx, trk)) in enumerate(vote_titles.items()):
        im, _ = generate_deco_text(
            txt, 320, 40, font_px=fpx, track=trk, centered=True,
            top_col=(1.00, 0.96, 0.86), bot_col=(0.92, 0.76, 0.44),
            sh_col=(0.05, 0.015, 0.01), seed=7901 + idx_k * 13,
            glow_col=(1.00, 0.82, 0.36), glow_alpha=0.14
        )
        vote_title_imgs[k] = im

    blobs = []
    for k in ('red', 'blue', 'urgent', 'gold'):
        blobs.append((f'kpx_cd_t7_{k}_png', to_png_bytes(t7_bases[k])))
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


if __name__ == '__main__':
    main()
