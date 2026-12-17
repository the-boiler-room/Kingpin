"""Generate authentic Kingpin (1999) Weathered Alley Notice & Radio City Art Deco
UI textures for KPX:
  1. Crash Pre-Round Countdown cardstock (shared LIA -> blue/red/gold), header & digits 1..5
  2. F4 Vote Menu & Active Vote HUD weathered smoked-espresso cardstock, oxblood header bar,
     and Radio City Art Deco title headers.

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
SCRATCH = r'C:\Users\eayoc\.gemini\antigravity\brain\5f218962-4524-4163-8fed-55ab9182f98a\scratch'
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


def tile_value_noise(w, h, grid_w, grid_h, seed):
    """Seamlessly tileable periodic smooth value noise."""
    rng = np.random.default_rng(seed)
    g = rng.random((grid_h, grid_w), dtype=np.float32)
    y = np.linspace(0, grid_h, h, endpoint=False, dtype=np.float32)
    x = np.linspace(0, grid_w, w, endpoint=False, dtype=np.float32)
    yi = np.floor(y).astype(np.int32) % grid_h
    xi = np.floor(x).astype(np.int32) % grid_w
    yi1 = (yi + 1) % grid_h
    xi1 = (xi + 1) % grid_w
    yf = y - np.floor(y)
    xf = x - np.floor(x)
    u = xf * xf * xf * (xf * (xf * 6 - 15) + 10)
    v = yf * yf * yf * (yf * (yf * 6 - 15) + 10)
    g00 = g[yi[:, None], xi[None, :]]
    g10 = g[yi[:, None], xi1[None, :]]
    g01 = g[yi1[:, None], xi[None, :]]
    g11 = g[yi1[:, None], xi1[None, :]]
    nx0 = g00 * (1.0 - u[None, :]) + g10 * u[None, :]
    nx1 = g01 * (1.0 - u[None, :]) + g11 * u[None, :]
    return nx0 * (1.0 - v[:, None]) + nx1 * v[:, None]


def fbm(w, h, octaves, seed_base, tileable=False):
    acc = np.zeros((h, w), dtype=np.float32)
    amp_sum = 0.0
    fn = tile_value_noise if tileable else value_noise
    for i, (gx, gy, amp) in enumerate(octaves):
        acc += fn(w, h, gx, gy, seed_base + i * 37) * amp
        amp_sum += amp
    return acc / amp_sum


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
# 1. CRASH PRE-ROUND COUNTDOWN CARD (256x128 shared LIA -> blue/red/gold)
#    Matches autobal_v3 Weathered Alley Notice cardstock 100%!
# =============================================================================
def generate_countdown_card_lia():
    W, H = 256, 128
    SW, SH = W * 2, H * 2
    yy, xx = np.mgrid[0:SH, 0:SW].astype(np.float32)
    x0, y0, x1, y1 = 16.0, 12.0, SW - 18.0, SH - 16.0

    # Organic weathered paper edges (matching autobal_v3)
    edge_jit = (value_noise(SW, SH, 28, 14, 141) - 0.5) * 2.4 + (value_noise(SW, SH, 96, 48, 142) - 0.5) * 1.1

    def nick(cx, cy, rx, ry, depth):
        d = ((xx - cx) / rx) ** 2 + ((yy - cy) / ry) ** 2
        return depth * np.exp(-d * 2.5)

    nicks = (
        nick(SW * 0.24, y0, 4.4, 3.8, 3.0)
        + nick(SW * 0.78, y1, 5.2, 4.0, 3.2)
        + nick(x0, SH * 0.58, 3.8, 4.4, 2.5)
        + nick(x1, SH * 0.34, 3.8, 4.4, 2.4)
    )
    dl = (xx - x0) + edge_jit - nicks
    dr = (x1 - xx) + edge_jit - nicks
    dt = (yy - y0) + edge_jit - nicks
    db = (y1 - yy) + edge_jit - nicks
    d_in = np.minimum(np.minimum(dl, dr), np.minimum(dt, db))
    card_mask = np.clip((d_in + 0.8) / 1.8, 0.0, 1.0)

    # Drop shadow
    sh_im = Image.fromarray((card_mask * 255).astype(np.uint8), 'L')
    sh_off = Image.new('L', (SW, SH), 0)
    sh_off.paste(sh_im, (5, 7))
    sh_arr = np.asarray(sh_off.filter(ImageFilter.GaussianBlur(radius=5.0)), dtype=np.float32) / 255.0 * 0.68

    # Weathered cardstock grain, fibers & subtle pocket fold crease
    coarse = fbm(SW, SH, [(5, 3, 0.44), (11, 6, 0.32), (24, 12, 0.24)], 223)
    grain = fbm(SW, SH, [(64, 32, 0.55), (160, 80, 0.45)], 331)
    fibers = value_noise(SW, SH, 28, 140, 439) - 0.5
    rng = np.random.default_rng(541)
    speck = (rng.random((SH, SW), dtype=np.float32) - 0.5) * 0.065

    luma = 0.60 + (coarse - 0.5) * 0.38 + (grain - 0.5) * 0.18 + fibers * 0.055 + speck

    wob = (value_noise(SW, SH, 10, 6, 631) - 0.5) * 12.0
    d_crease = (xx - SW * 0.72) * 0.36 + (yy - SH * 0.44) * 0.93 + wob
    luma += -0.095 * np.exp(-((d_crease - 1.5) / 5.5) ** 2) + 0.060 * np.exp(-((d_crease + 3.2) / 4.2) ** 2)

    nx = (xx - SW * 0.5) / ((x1 - x0) * 0.5)
    ny = (yy - SH * 0.5) / ((y1 - y0) * 0.5)
    edge_prox = np.maximum(np.abs(nx), np.abs(ny))
    corner_prox = np.sqrt(nx * nx + ny * ny) / math.sqrt(2.0)
    vignette = np.clip((edge_prox - 0.58) / 0.42, 0.0, 1.0) ** 1.65 * 0.32
    vignette += np.clip((corner_prox - 0.48) / 0.52, 0.0, 1.0) ** 1.85 * 0.22
    grad_v = (yy - y0) / (y1 - y0)
    luma = luma + (0.5 - grad_v) * 0.12 - vignette

    # Tactile paper bevel
    rim_t = np.clip(1.0 - np.abs(dt - 2.0) / 3.0, 0.0, 1.0) * 0.15
    rim_b = np.clip(1.0 - np.abs(db - 2.0) / 3.5, 0.0, 1.0) * 0.20
    rim_l = np.clip(1.0 - np.abs(dl - 2.0) / 3.0, 0.0, 1.0) * 0.09
    rim_r = np.clip(1.0 - np.abs(dr - 2.0) / 3.5, 0.0, 1.0) * 0.14
    luma = np.clip(luma + rim_t + rim_l - rim_b - rim_r, 0.04, 0.96)

    # Printed charcoal letterpress ink: double notched Art Deco frame + header divider + numeral recess + fuse trough
    ink_img = Image.new('L', (SW, SH), 0)
    drw = ImageDraw.Draw(ink_img)

    drw.polygon(notched_rect_poly(x0 + 13, y0 + 13, x1 - 13, y1 - 13, 18), outline=244, width=4)
    drw.polygon(notched_rect_poly(x0 + 23, y0 + 23, x1 - 23, y1 - 23, 14), outline=202, width=2)

    # Header horizontal rule beneath "ROUND START" (y = 84 at 2x => 42 at 1x)
    drw.line([(x0 + 42, 84), (x1 - 42, 84)], fill=232, width=3)
    drw.line([(x0 + 62, 89), (x1 - 62, 89)], fill=145, width=2)

    # Recessed Art Deco numeral emblem well in center (x=184..328, y=100..198 at 2x => x=92..164, y=50..99 at 1x)
    p_well = notched_rect_poly(182, 99, 330, 199, 12)
    drw.polygon(p_well, fill=166, outline=242, width=4)
    drw.polygon(notched_rect_poly(189, 106, 323, 192, 8), outline=150, width=2)

    # Decorative Art Deco flanking double speed-lines left & right of the numeral well
    for dy_line in (142, 156):
        w_line = 3 if dy_line == 142 else 2
        drw.line([(x0 + 42, dy_line), (168, dy_line)], fill=210, width=w_line)
        drw.line([(344, dy_line), (x1 - 42, dy_line)], fill=210, width=w_line)

    # Recessed fuse / progress trough along bottom (x=54..458, y=211..225 at 2x => x=27..229, y=105.5..112.5 at 1x)
    drw.rectangle([54, 211, 458, 225], fill=195, outline=245, width=3)

    ink_arr = np.asarray(ink_img, dtype=np.float32) / 255.0
    ink_wear = fbm(SW, SH, [(36, 18, 0.50), (110, 54, 0.50)], 789)
    ink_soft = np.asarray(ink_img.filter(ImageFilter.GaussianBlur(radius=0.6)), dtype=np.float32) / 255.0
    ink_arr = np.maximum(ink_arr * 0.85, ink_soft) * (0.74 + 0.26 * ink_wear)

    outer_soot = np.clip(1.0 - d_in / 8.5, 0.0, 1.0) ** 1.55 * 0.38 * card_mask
    ink_arr = np.clip(np.maximum(ink_arr, outer_soot), 0.0, 1.0) * card_mask

    total_alpha = np.clip(card_mask + sh_arr * (1.0 - card_mask), 0.0, 1.0)
    shadow_only = np.clip(1.0 - card_mask, 0.0, 1.0)
    final_ink = np.clip(ink_arr * card_mask + shadow_only, 0.0, 1.0)
    final_luma = luma * card_mask

    # Store LIA as RGB image (R=luma, G=ink, B=alpha) so GL_DecodeImage decodes RGBA where [0]=L,[1]=I,[2]=A!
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
# 2. RADIO CITY ART DECO DISPLAY TEXT GENERATOR (matching TEAMS AUTO-BALANCED!)
# =============================================================================
def generate_deco_text(text, W, H, font_px, track=4, centered=True,
                       top_col=(0.99, 0.95, 0.87), bot_col=(0.89, 0.81, 0.67),
                       sh_col=(0.06, 0.02, 0.01), seed=901):
    SW, SH = W * 2, H * 2
    font = ImageFont.truetype(FONT_TCB, font_px)

    glyph_adv = []
    tot_w = 0
    for idx, ch in enumerate(text):
        gw = int(round(font.getlength(ch)))
        glyph_adv.append((ch, gw))
        tot_w += gw + (track if idx < len(text) - 1 else 0)

    # Measure vertical ink bounds using exact rendered mask for dead-center placement!
    tmp = Image.new('L', (SW, SH), 0)
    dt = ImageDraw.Draw(tmp)
    cx0 = (SW - tot_w) // 2 if centered else 8
    tb = font.getbbox(text)
    th = tb[3] - tb[1]
    by0 = (SH - th) // 2 - tb[1]
    cx = cx0
    for ch, gw in glyph_adv:
        dt.text((cx, by0), ch, font=font, fill=255)
        cx += gw + track

    arr_t = np.asarray(tmp)
    ys, xs = np.where(arr_t > 20)
    fill_mask = Image.new('L', (SW, SH), 0)
    if len(xs):
        cur_cx = (xs.min() + xs.max()) * 0.5
        cur_cy = (ys.min() + ys.max()) * 0.5
        dx = int(round((SW * 0.5 - cur_cx) if centered else (10.0 - xs.min())))
        dy = int(round(SH * 0.5 - cur_cy))
        fill_mask.paste(tmp, (dx, dy))
    else:
        fill_mask = tmp

    sh_mask = Image.new('L', (SW, SH), 0)
    sh_mask.paste(fill_mask, (4, 5))
    sh_soft = sh_mask.filter(ImageFilter.GaussianBlur(radius=1.8))
    out_mask = fill_mask.filter(ImageFilter.MaxFilter(3))

    fa = np.asarray(fill_mask, dtype=np.float32) / 255.0
    oa = np.asarray(out_mask, dtype=np.float32) / 255.0 * 0.48
    sa = np.asarray(sh_soft, dtype=np.float32) / 255.0 * 0.88

    yy = np.linspace(0.0, 1.0, SH, dtype=np.float32)[:, None]
    grain = fbm(SW, SH, [(max(4, SW // 16), max(4, SH // 8), 0.5), (max(8, SW // 6), max(4, SH // 3), 0.5)], seed)
    tc = np.array(top_col, dtype=np.float32)
    bc = np.array(bot_col, dtype=np.float32)
    fill_rgb = np.clip((tc * (1.0 - yy[..., None]) + bc * yy[..., None]) * (0.94 + 0.08 * grain[..., None]), 0.0, 1.0)
    sc = np.array(sh_col, dtype=np.float32)

    bg_a = np.maximum(sa, oa)
    out_a = fa + bg_a * (1.0 - fa)
    safe_a = np.maximum(out_a, 1e-5)
    out_rgb = (fill_rgb * fa[..., None] + sc * (bg_a * (1.0 - fa))[..., None]) / safe_a[..., None]

    rgba_2x = np.zeros((SH, SW, 4), dtype=np.uint8)
    rgba_2x[..., :3] = np.clip(out_rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    rgba_2x[..., 3] = np.clip(out_a * 255.0 + 0.5, 0, 255).astype(np.uint8)
    return Image.fromarray(rgba_2x, 'RGBA').resize((W, H), Image.Resampling.LANCZOS)


# =============================================================================
# 3. KINGPIN VOTE MENU WEATHERED CARDSTOCK & CRIMSON HEADER STRIP
# =============================================================================
def generate_vote_paper():
    """256x256 dark smoked Kingpin espresso-soot weathered cardstock (tactile, high contrast)."""
    W, H = 256, 256
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)

    coarse = fbm(W, H, [(4, 4, 0.45), (9, 9, 0.33), (20, 20, 0.22)], 1201, tileable=False)
    grain = fbm(W, H, [(48, 48, 0.55), (112, 112, 0.45)], 1307, tileable=False)
    fibers = value_noise(W, H, 24, 128, 1409) - 0.5
    rng = np.random.default_rng(1511)
    speck = (rng.random((H, W), dtype=np.float32) - 0.5) * 0.055

    luma = 0.54 + (coarse - 0.5) * 0.36 + (grain - 0.5) * 0.18 + fibers * 0.05 + speck

    # Subtle weathered paper diagonal crease & vertical fold
    wob = (value_noise(W, H, 8, 8, 1613) - 0.5) * 10.0
    d1 = (xx - W * 0.68) * 0.42 + (yy - H * 0.38) * 0.91 + wob
    luma += -0.08 * np.exp(-((d1 - 1.0) / 5.0) ** 2) + 0.045 * np.exp(-((d1 + 2.8) / 4.0) ** 2)

    # Dark alley-soot perimeter vignette + warm subtle overhead lamp glow near top-center
    nx = (xx - W * 0.5) / (W * 0.5)
    ny = (yy - H * 0.5) / (H * 0.5)
    edge = np.maximum(np.abs(nx), np.abs(ny))
    rad = np.sqrt(nx * nx + ny * ny) / math.sqrt(2.0)
    vig = np.clip((edge - 0.58) / 0.42, 0.0, 1.0) ** 1.6 * 0.34 + np.clip((rad - 0.45) / 0.55, 0.0, 1.0) ** 1.8 * 0.20
    lamp = 0.12 * np.exp(-((nx * 0.85) ** 2 + ((ny + 0.65) * 0.9) ** 2) * 1.4)
    luma = np.clip(luma + lamp - vig, 0.04, 0.95)

    # Smoked Kingpin espresso-charcoal palette (warm brown-black with tangible cardstock texture!)
    d = np.array([0.050, 0.038, 0.029], dtype=np.float32)
    m = np.array([0.115, 0.088, 0.065], dtype=np.float32)
    hi = np.array([0.198, 0.148, 0.104], dtype=np.float32)
    lo_t = np.clip(luma * 2.0, 0.0, 1.0)[..., None]
    hi_t = np.clip((luma - 0.5) * 2.0, 0.0, 1.0)[..., None]
    rgb = np.where((luma < 0.5)[..., None], d * (1.0 - lo_t) + m * lo_t, m * (1.0 - hi_t) + hi * hi_t)

    out = np.zeros((H, W, 4), dtype=np.uint8)
    out[..., :3] = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = 244  # ~95.7% solid opaque weathered cardstock
    return Image.fromarray(out, 'RGBA')


def generate_vote_hdrbg():
    """512x32 weathered Kingpin crimson-oxblood Art Deco header band (matches Dragons/Mafia cardstock)."""
    W, H = 512, 32
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    coarse = fbm(W, H, [(8, 2, 0.45), (20, 4, 0.33), (48, 8, 0.22)], 1701)
    grain = fbm(W, H, [(96, 12, 0.55), (220, 24, 0.45)], 1747)
    rng = np.random.default_rng(1777)
    speck = (rng.random((H, W), dtype=np.float32) - 0.5) * 0.06

    nx = (xx - W * 0.5) / (W * 0.5)
    ny = yy / float(H - 1)
    luma = 0.58 + (coarse - 0.5) * 0.34 + (grain - 0.5) * 0.16 + speck
    luma += (0.45 - ny) * 0.24 - np.clip((np.abs(nx) - 0.65) / 0.35, 0.0, 1.0) ** 1.6 * 0.30
    luma = np.clip(luma, 0.05, 0.96)

    # Rich Kingpin weathered oxblood/crimson header strip
    d = np.array([0.16, 0.032, 0.024], dtype=np.float32)
    m = np.array([0.38, 0.078, 0.058], dtype=np.float32)
    hi = np.array([0.55, 0.135, 0.095], dtype=np.float32)
    lo_t = np.clip(luma * 2.0, 0.0, 1.0)[..., None]
    hi_t = np.clip((luma - 0.5) * 2.0, 0.0, 1.0)[..., None]
    rgb = np.where((luma < 0.5)[..., None], d * (1.0 - lo_t) + m * lo_t, m * (1.0 - hi_t) + hi * hi_t)

    # Subtle weathered brass top highlight & dark ink bottom lip
    rgb[0:2, :] = np.clip(rgb[0:2, :] * 0.5 + np.array([0.78, 0.56, 0.22]) * 0.5, 0, 1)
    rgb[H - 2:H, :] *= 0.35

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
    cd_hdr = generate_deco_text("ROUND START", 256, 32, font_px=42, track=4, centered=True, seed=911)

    cd_digits = {}
    for d in range(1, 6):
        cd_digits[d] = generate_deco_text(
            str(d), 64, 64, font_px=108, track=0, centered=True,
            top_col=(1.00, 0.96, 0.80), bot_col=(0.94, 0.74, 0.30),
            sh_col=(0.04, 0.02, 0.01), seed=920 + d
        )

    vote_paper = generate_vote_paper()
    vote_hdrbg = generate_vote_hdrbg()

    vote_titles = {
        'main':   ("CALL A VOTE",      256, 32),
        'map':    ("CHANGE MAP",       256, 32),
        'srv':    ("MOVE TO SERVER",   256, 32),
        'kick':   ("KICK PLAYER",      256, 32),
        'bots':   ("BOT SETTINGS",     256, 32),
        'addbot': ("ADD SPECIFIC BOT", 256, 32),
        'opts':   ("SERVER SETTINGS",  256, 32),
        'dbg':    ("BOT DEBUG",        256, 32),
    }
    vote_title_imgs = {}
    for k, (txt, w, h) in vote_titles.items():
        vote_title_imgs[k] = generate_deco_text(
            txt, w, h, font_px=42, track=3, centered=False,
            top_col=(0.99, 0.95, 0.85), bot_col=(0.90, 0.76, 0.48),
            sh_col=(0.05, 0.015, 0.01), seed=950 + hash(k) % 97
        )

    blobs = [
        ('kpx_cd_card_lia_png', to_png_bytes(cd_lia)),
        ('kpx_cd_hdr_png',      to_png_bytes(cd_hdr)),
    ]
    for d in range(1, 6):
        blobs.append((f'kpx_cd_d{d}_png', to_png_bytes(cd_digits[d])))
    blobs.append(('kpx_vote_paper_png', to_png_bytes(vote_paper)))
    blobs.append(('kpx_vote_hdrbg_png', to_png_bytes(vote_hdrbg)))
    for k in ('main', 'map', 'srv', 'kick', 'bots', 'addbot', 'opts', 'dbg'):
        blobs.append((f'kpx_vote_title_{k}_png', to_png_bytes(vote_title_imgs[k])))

    total_bytes = sum(len(b) for _, b in blobs)
    print(f'Generated {len(blobs)} Kingpin UI PNG assets, total compressed = {total_bytes:,} bytes:')
    for nm, b in blobs:
        print(f'  {nm:26s}: {len(b):6,} bytes')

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

    # =========================================================================
    # VISUAL VERIFICATION PREVIEW SHEET (over real 1080p Crash screenshot!)
    # =========================================================================
    PAL_BLUE = ((0.05, 0.11, 0.22), (0.14, 0.29, 0.50), (0.25, 0.44, 0.67), (0.02, 0.04, 0.07))
    PAL_RED  = ((0.23, 0.04, 0.03), (0.56, 0.12, 0.10), (0.74, 0.21, 0.16), (0.06, 0.02, 0.02))
    cd_blue = colorize_lia(cd_lia, PAL_BLUE)
    cd_red  = colorize_lia(cd_lia, PAL_RED)

    def compose_countdown(card_rgba, digit_im, frac, bar_col):
        cw, ch = 260, 130
        out = card_rgba.resize((cw, ch), Image.Resampling.LANCZOS)
        # Header centered in top band
        hw, hh = int(cw * 0.86), int(cw * 0.86 / 8.0)
        hdr_r = cd_hdr.resize((hw, hh), Image.Resampling.LANCZOS)
        out.alpha_composite(hdr_r, ((cw - hw) // 2, int(ch * 0.130)))
        # Digit dead-centered in numeral well (center x=0.50, y=0.585)
        dsz = int(ch * 0.45)
        dig_r = digit_im.resize((dsz, dsz), Image.Resampling.LANCZOS)
        out.alpha_composite(dig_r, ((cw - dsz) // 2, int(ch * 0.585 - dsz * 0.5)))
        # Antique brass fuse bar inside recessed bottom trough
        dr = ImageDraw.Draw(out, 'RGBA')
        bx0 = int(cw * (58.0 / 512.0))
        bx1 = int(cw * (454.0 / 512.0))
        by0 = int(ch * (213.0 / 256.0))
        by1 = int(ch * (223.0 / 256.0))
        fw = max(2, int((bx1 - bx0) * frac))
        dr.rectangle([bx0, by0, bx0 + fw, by1], fill=bar_col + (242,))
        dr.line([(bx0, by0), (bx0 + fw, by0)], fill=(255, 240, 185, 220), width=1)
        return out

    # Load user's actual screenshot as background
    bg_shot = Image.open(USER_SHOT).convert('RGBA').resize((1280, 720), Image.Resampling.LANCZOS)

    # Panel A: Zoomed Last-Alive Glow (OLD vs NEW centered & smooth) on real conchars_high_11x11.tga!
    import struct
    with open(r'C:\Games\kingpin2\main\pak0.pak', 'rb') as f:
        _, do, dl = struct.unpack('<4sII', f.read(12)); f.seek(do)
        for _ in range(dl // 64):
            n, o, s = struct.unpack('<56sII', f.read(64))
            if n.split(b'\0', 1)[0].decode('latin1').lower() == 'pics/conchars_high_11x11.tga':
                f.seek(o); fscore = Image.open(io.BytesIO(f.read(s))).convert('RGBA'); break

    def draw_score_str(canvas, x, y, text, color_rgb, sc=1.0):
        pitch = int(round(10.0 * sc))
        qsz = int(round(22.0 * sc))
        cx = int(round(x))
        for ch in text:
            cell = (ord(ch) & 127) - 32
            if cell > 0:
                r, c = cell // 11, cell % 11
                sx = int(round(c * 23)); sy = int(round(r * 23))
                gl = fscore.crop((sx, sy, sx + 22, sy + 22)).resize((qsz, qsz), Image.Resampling.LANCZOS)
                ga = np.asarray(gl, dtype=np.float32)
                ga[..., 0] = ga[..., 0] * color_rgb[0]
                ga[..., 1] = ga[..., 1] * color_rgb[1]
                ga[..., 2] = ga[..., 2] * color_rgb[2]
                canvas.alpha_composite(Image.fromarray(np.clip(ga, 0, 255).astype(np.uint8), 'RGBA'), (cx, int(round(y))))
            cx += pitch

    def render_glow_tile(mode):
        tw, th = 140, 76
        tile = Image.new('RGBA', (tw, th), (42, 34, 28, 255))
        sc = 1.6
        draw_x, draw_y = 38, 22
        yy, xx = np.mgrid[0:th, 0:tw].astype(np.float32)
        if mode == 'old':
            gx, gy = draw_x + 5.0 * sc, draw_y + 10.5 * sc
            dr = ImageDraw.Draw(tile, 'RGBA')
            for rad, col in [
                (19.5 * sc, (245, 173, 61, 71)),
                (13.0 * sc, (255, 189, 41, 115)),
                (7.6 * sc,  (255, 235, 138, 153)),
            ]:
                dr.ellipse([gx - rad, gy - rad, gx + rad, gy + rad], fill=col)
        else:
            gx, gy = draw_x + 8.8 * sc, draw_y + 9.0 * sc
            dist = np.sqrt((xx - gx) ** 2 + (yy - gy) ** 2)
            base = np.asarray(tile, dtype=np.float32)
            for r0, r1, col, a0 in [
                (3.0 * sc, 20.0 * sc, (245, 178, 66), 0.48),
                (0.0,      13.0 * sc, (255, 200, 56), 0.62),
                (0.0,       6.8 * sc, (255, 240, 158), 0.52),
            ]:
                t = np.clip((dist - r0) / max(r1 - r0, 1e-3), 0.0, 1.0)
                al = np.where(dist <= r0, a0, a0 * (1.0 - t))
                for c_i in range(3):
                    base[..., c_i] = base[..., c_i] * (1.0 - al) + col[c_i] * al
            tile = Image.fromarray(np.clip(base, 0, 255).astype(np.uint8), 'RGBA')
        draw_score_str(tile, draw_x + 1, draw_y + 1, "1 v 1", (0.04, 0.05, 0.08), sc)
        draw_score_str(tile, draw_x, draw_y, "1", (0.64, 0.80, 1.00), sc)
        draw_score_str(tile, draw_x + int(round(10 * sc)), draw_y, " v ", (0.86, 0.84, 0.78), sc)
        draw_score_str(tile, draw_x + int(round(40 * sc)), draw_y, "1", (1.00, 0.64, 0.60), sc)
        return tile.resize((tw * 2, th * 2), Image.Resampling.NEAREST)

    # Panel B: Kingpin-themed Vote Menu preview
    def render_vote_mockup():
        mw, mh = 660, 460
        pan = Image.new('RGBA', (mw + 24, mh + 24), (0, 0, 0, 0))
        ox, oy = 10, 8
        # Soft drop shadow
        sh = Image.new('L', (mw + 24, mh + 24), 0)
        ImageDraw.Draw(sh).rectangle([ox + 5, oy + 7, ox + mw + 5, oy + mh + 7], fill=185)
        sh = sh.filter(ImageFilter.GaussianBlur(radius=6))
        pan.paste(Image.new('RGBA', pan.size, (0, 0, 0, 255)), (0, 0), sh)

        # Weathered Kingpin cardstock backdrop
        paper_s = vote_paper.resize((mw, mh), Image.Resampling.LANCZOS)
        pan.alpha_composite(paper_s, (ox, oy))

        dr = ImageDraw.Draw(pan, 'RGBA')
        # Outer dark letterpress rim + antique brass notched Art Deco frame + inner dark rule
        dr.rectangle([ox, oy, ox + mw - 1, oy + mh - 1], outline=(16, 11, 8, 255), width=2)
        dr.polygon(notched_rect_poly(ox + 3, oy + 3, ox + mw - 4, oy + mh - 4, 8), outline=(196, 146, 62, 238), width=2)
        dr.polygon(notched_rect_poly(ox + 6, oy + 6, ox + mw - 7, oy + mh - 7, 6), outline=(22, 14, 9, 215), width=1)

        # Weathered crimson-oxblood header plaque
        hh = 38
        hdr_s = vote_hdrbg.resize((mw - 14, hh), Image.Resampling.LANCZOS)
        pan.alpha_composite(hdr_s, (ox + 7, oy + 7))
        dr.line([(ox + 7, oy + 7 + hh), (ox + mw - 8, oy + 7 + hh)], fill=(218, 162, 66, 240), width=2)
        dr.line([(ox + 7, oy + 9 + hh), (ox + mw - 8, oy + 9 + hh)], fill=(18, 10, 6, 220), width=1)

        # Radio City Art Deco title in header
        t_im = vote_title_imgs['map'].resize((240, 30), Image.Resampling.LANCZOS)
        pan.alpha_composite(t_im, (ox + 16, oy + 11))
        f_sm = ImageFont.truetype(r'C:\Windows\Fonts\consolab.ttf', 13)
        f_md = ImageFont.truetype(r'C:\Windows\Fonts\consolab.ttf', 15)
        dr.text((ox + mw - 148, oy + 18), "F4 / Esc: Close", font=f_sm, fill=(224, 198, 152, 220))

        # Recessed filter well
        fx, fy, fw, fh = ox + 18, oy + 58, mw - 36, 30
        dr.rectangle([fx, fy, fx + fw, fy + fh], fill=(14, 10, 8, 235), outline=(186, 138, 58, 230), width=2)
        dr.line([(fx + 2, fy + 2), (fx + fw - 2, fy + 2)], fill=(0, 0, 0, 180), width=2)
        dr.text((fx + 10, fy + 7), "Filter: _  Type BSP name or map title...", font=f_sm, fill=(214, 168, 86, 225))

        # Column headers
        cy = fy + fh + 10
        dr.text((fx + 6, cy), "BSP NAME", font=f_sm, fill=(208, 158, 72, 235))
        dr.text((fx + 195, cy), "MAP TITLE", font=f_sm, fill=(208, 158, 72, 235))
        dr.text((fx + fw - 125, cy), "516 / 516 maps", font=f_sm, fill=(186, 164, 128, 220))

        # Recessed list well
        ly = cy + 20
        lh = 286
        dr.rectangle([fx, ly, fx + fw, ly + lh], fill=(12, 9, 7, 225), outline=(98, 74, 44, 220), width=2)
        dr.line([(fx + 2, ly + 2), (fx + fw - 2, ly + 2)], fill=(0, 0, 0, 170), width=2)

        rows = [
            ("bom_550hope",       "550 South Hope",               "2026-12-12"),
            ("vip_felicity_ext",  "Felicity VIP Escape",          "2026-12-10"),
            ("team_valley_2026",  "Team Valley by doozcoopey",    "2026-11-07"),
            ("team_aperture_b11", "Aperture - Trickle 2026",      "2026-11-01"),
            ("team_fragcity",     "Welcome to Fragcity",          "2026-06-24"),
            ("team_tsunami_2026", "Team Tsunami by Mr Damage",    "2026-06-02"),
            ("team_srljoy_b1",    "Skidrow (Bagman) - Joyeuse",   "2026-02-08"),
            ("bom_dust_cz_b7",    "Dust CZ Crash Edition",        "2026-01-18"),
            ("bom_cold",          "Cold Winter Alley",            "2025-12-29"),
            ("bom_heat",          "Heat Street Warehouse",        "2025-12-29"),
        ]
        rh = 27
        for i, (bsp, title, dt) in enumerate(rows):
            ry = ly + 6 + i * rh
            if i == 1:
                # Selected row: weathered crimson-brass highlight + gold left notch
                dr.rectangle([fx + 3, ry, fx + fw - 16, ry + rh - 2], fill=(128, 36, 26, 232), outline=(222, 168, 68, 240), width=1)
                dr.rectangle([fx + 3, ry, fx + 7, ry + rh - 2], fill=(238, 186, 74, 255))
                c1, c2 = (255, 244, 210, 255), (255, 224, 132, 255)
            else:
                if i % 2 == 1:
                    dr.rectangle([fx + 3, ry, fx + fw - 16, ry + rh - 2], fill=(28, 22, 17, 110))
                c1, c2 = (232, 218, 192, 240), (190, 172, 142, 230)
            dr.text((fx + 14, ry + 5), bsp, font=f_sm, fill=c1)
            dr.text((fx + 195, ry + 5), title, font=f_sm, fill=c2)
            dr.text((fx + fw - 108, ry + 5), dt, font=f_sm, fill=c2)

        # Tactile Kingpin bottom buttons
        by = oy + mh - 40
        for bx, bw, lbl, accent in [(fx, 92, "< Back", False), (fx + fw - 104, 104, "Date", True)]:
            fill_c = (104, 34, 24, 238) if accent else (48, 36, 26, 238)
            brd_c  = (216, 164, 68, 240) if accent else (162, 122, 58, 228)
            dr.rectangle([bx, by, bx + bw, by + 26], fill=fill_c, outline=brd_c, width=2)
            dr.line([(bx + 2, by + 2), (bx + bw - 2, by + 2)], fill=(255, 226, 160, 110), width=1)
            dr.line([(bx + 2, by + 24), (bx + bw - 2, by + 24)], fill=(0, 0, 0, 160), width=1)
            dr.text((bx + 18, by + 6), lbl, font=f_sm, fill=(250, 238, 210, 255))
        dr.text((fx + 112, by + 6), "Type to filter    Enter/Click: Start Map vote", font=f_sm, fill=(190, 168, 134, 220))
        return pan

    # Assemble single review sheet
    sheet = Image.new('RGBA', (1280, 820), (18, 16, 14, 255))
    # Top row: real Crash screenshot crop behind countdowns + glow compare
    bg_crop = bg_shot.crop((0, 0, 1280, 320))
    sheet.alpha_composite(bg_crop, (0, 0))
    dr = ImageDraw.Draw(sheet, 'RGBA')
    f_lbl = ImageFont.truetype(r'C:\Windows\Fonts\consolab.ttf', 15)

    # Glow Before / After
    g_old = render_glow_tile('old')
    g_new = render_glow_tile('new')
    sheet.alpha_composite(g_old, (24, 36))
    sheet.alpha_composite(g_new, (324, 36))
    dr.text((24, 14),  "OLD Glow (off-center + 3 flat rings)", font=f_lbl, fill=(255, 160, 140, 255))
    dr.text((324, 14), "NEW Glow (dead-center + smooth fade)", font=f_lbl, fill=(160, 255, 170, 255))

    # Countdowns (Crash Blue & Mafia Red)
    c_blue = compose_countdown(cd_blue, cd_digits[3], 0.78, (232, 186, 78))
    c_red  = compose_countdown(cd_red,  cd_digits[2], 0.48, (238, 180, 68))
    sheet.alpha_composite(c_blue, (650, 42))
    sheet.alpha_composite(c_red,  (950, 42))
    dr.text((650, 16), "NEW Crash Squad Countdown (Navy)", font=f_lbl, fill=(180, 215, 255, 255))
    dr.text((950, 16), "NEW Crenshaw Mafia Countdown (Crimson)", font=f_lbl, fill=(255, 180, 170, 255))

    # Bottom: Kingpin Vote Menu over darkened game frame
    bg_bot = bg_shot.crop((0, 180, 1280, 680))
    dim = Image.new('RGBA', bg_bot.size, (0, 0, 0, 115))
    bg_bot.alpha_composite(dim)
    sheet.alpha_composite(bg_bot, (0, 320))
    vm = render_vote_mockup()
    sheet.alpha_composite(vm, ((1280 - vm.width) // 2, 330))

    out_prev = os.path.join(SCRATCH, 'kpx_ui_theme_preview.png')
    sheet.convert('RGB').save(out_prev)
    print('Saved preview:', out_prev)


if __name__ == '__main__':
    main()
