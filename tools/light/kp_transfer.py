"""The Kingpin remaster world-surface transfer function (ref_gl as built, 2026-12-04), as plain numpy.

    screen = fog( T(texel) * min(lightmap_byte * style * gl_modulate, 255) / 255 )         (all in display / encoded space, 0..1)

    T(t)   = gamma(intensity(t))            wall textures (GL_LightScaleTexture, gl_image.c): intensity first, then vid_gamma
             intensity(t) = min(255, int(t * intensity))                 cvar intensity, default 2, not archived
             gamma(i)     = int(255 * ((i + 0.5) / 255.5) ** vid_gamma + 0.5)
           = gamma(t)                       emissive (unlit) overlay materials and "texscale gamma"; = t for "texscale raw"
    lightmap: the .hdr value IS the 1999 byte (0..255, clamped by the loader; no curve of any kind). Styles add; when the largest channel is above 255 the
              three channels are scaled down together (hue kept) (world lighting shader, gl_rworld.c wl_fs). Dynamic lights add in byte units before that.
    fog:   mix(fog_rgb, c, exp(-density * eye_z))        GL_EXP on the eye-space depth, map worldspawn fogval / fogdensity (gl_program.c fog_apply; gl_fog 1)

Nothing after that: no tone curve, no bloom, no hardware gamma ramp (vid_gamma is baked into the texture uploads). The 8-bit back buffer is what the monitor gets.
Source of every line: D:/src/kingpin-source/src/ref_gl (gl_rworld.c, gl_image.c, gl_rovl.c, gl_program.c). Verified against in-game shots: see tools/light/README.md."""
import numpy as np

DEFAULTS = {"vid_gamma": 0.6, "intensity": 2.0, "gl_modulate": 1.0, "fog_rgb": (0.16, 0.16, 0.04), "fog_density": 0.001}   # the user's config.cfg + pv_h worldspawn


def srgb_enc(lin):
    lin = np.asarray(lin, np.float64)
    return np.where(lin <= 0.0031308, lin * 12.92, 1.055 * np.power(np.maximum(lin, 1e-12), 1 / 2.4) - 0.055)


def srgb_dec(enc):
    enc = np.asarray(enc, np.float64)
    return np.where(enc <= 0.04045, enc / 12.92, np.power((np.maximum(enc, 0) + 0.055) / 1.055, 2.4))


def gamma_table(vid_gamma):
    i = np.arange(256)
    if vid_gamma == 1:
        return i.astype(np.uint8)
    return np.clip(255 * ((i + 0.5) / 255.5) ** vid_gamma + 0.5, 0, 255).astype(np.uint8)


def intensity_table(intensity):
    return np.minimum((np.arange(256) * max(intensity, 1.0)).astype(int), 255).astype(np.uint8)


def texture_display(t, vid_gamma=0.6, intensity=2.0, mode="wall"):
    """encoded texel t (0..1, the PNG / TGA byte / 255, or sRGB(baseColorFactor)) -> the value the GPU texture holds (0..1). mode: wall | gamma | raw"""
    b = np.clip(np.round(np.asarray(t, np.float64) * 255), 0, 255).astype(int)
    if mode == "raw":
        return b / 255.0
    if mode == "wall":
        b = intensity_table(intensity)[b]
    return gamma_table(vid_gamma)[b] / 255.0


def texture_display_cont(t, vid_gamma=0.6, intensity=2.0, mode="wall"):
    """the same without the byte rounding (for filtered renders)"""
    t = np.asarray(t, np.float64)
    if mode == "raw":
        return t
    if mode == "wall":
        t = np.minimum(t * max(intensity, 1.0), 1.0)
    return np.clip(((t * 255 + 0.5) / 255.5) ** vid_gamma, 0, 1) if vid_gamma != 1 else t


def texture_for_display(d, vid_gamma=0.6, intensity=2.0):
    """inverse: the texel byte value (0..1) to author so that a wall texture shows the display value d. Values above gamma(1/intensity) cannot be asked for"""
    d = np.asarray(d, np.float64)
    return np.clip((d ** (1.0 / vid_gamma) * 255.5 - 0.5) / 255.0 / max(intensity, 1.0), 0, 1)


def lightmap_factor(lm_bytes, gl_modulate=1.0):
    """(…, 3) lightmap in byte units (styles already summed) -> the 0..1 factor the shader multiplies with"""
    bl = np.maximum(np.asarray(lm_bytes, np.float64) * gl_modulate, 0)
    m = bl.max(axis=-1, keepdims=True)
    return np.where(m > 255, bl * (255.0 / np.maximum(m, 1e-9)), bl) / 255.0


def fog(c, z, fog_rgb=(0.16, 0.16, 0.04), fog_density=0.001):
    f = np.clip(np.exp(-fog_density * np.asarray(z, np.float64)), 0, 1)[..., None]
    return np.asarray(fog_rgb) * (1 - f) + c * f


def screen(T, lm_bytes, z=None, gl_modulate=1.0, fog_rgb=(0.16, 0.16, 0.04), fog_density=0.001, quantise=True, **_):
    """T: display-space texture value (texture_display), lm_bytes: lightmap in byte units, z: eye depth in game units (None = no fog) -> screen value 0..1"""
    c = np.asarray(T, np.float64) * lightmap_factor(lm_bytes, gl_modulate)
    if z is not None and fog_density > 0:
        c = fog(c, z, fog_rgb, fog_density)
    c = np.clip(c, 0, 1)
    return np.round(c * 255) / 255 if quantise else c


# ---------------------------------------------------------------------------------------------------------------------- the bake encode (what to WRITE into a page)
def tone(x, kind="none", white=4.0):
    """display-linear x (1 = display white) -> 0..1. none: clip; reinhard: extended Reinhard with white point `white`; aces: Narkowicz fit"""
    x = np.maximum(np.asarray(x, np.float64), 0)
    if kind == "none":
        return np.minimum(x, 1)
    if kind == "reinhard":
        return np.minimum(x * (1 + x / (white * white)) / (1 + x), 1)
    if kind == "aces":
        return np.clip(x * (2.51 * x + 0.03) / (x * (2.43 * x + 0.59) + 0.14), 0, 1)
    raise ValueError(kind)


def encode_page(L, albedo_lin, T_display, exposure_ev=0.0, curve="none", white=4.0, floor=0.0, tint=(1, 1, 1), light_tint=(1, 1, 1), contrast=1.0, pivot=0.05):
    """bake value L (Cycles diffuse bake, colour off: the radiance of a white wall, linear, (…, 3)) -> lightmap bytes (float, clip to 255 yourself) such that
           T_display * bytes / 255 == sRGB( tone( C(2^ev * albedo_lin * L * light_tint) + 2^ev * albedo_lin * floor * tint ) )        C(x) = pivot * (x / pivot) ^ contrast
    i.e. the engine shows what a linear renderer with a Standard (sRGB) view would show. albedo_lin: the material's linear albedo (3,), T_display: what the engine's
    texture holds for it (texture_display). For a textured material pass albedo_lin = the texture's mean linear colour and T_display = its mean display value: the
    lightmap then carries the correct mean and the texture its own contrast. floor: an ambient term in bake units (the radiance of a white wall), tint its colour.
    contrast / pivot: 1 = what a linear renderer shows; 2.2 with pivot 1 is close to what the engine did with a raw linear page (v2 / v3).
    light_tint: re-colours the baked light (exact when every baked light has the same colour: new colour / baked colour per channel)."""
    k = (2.0 ** exposure_ev) * np.asarray(albedo_lin, np.float64)
    lin = k * np.asarray(L, np.float64) * np.asarray(light_tint, np.float64)
    if contrast != 1.0:                                # a grade on the display-linear LUMINANCE of the baked light (hue kept): above the pivot up, below down
        y = np.maximum(luminance(lin), 1e-9)[..., None]
        lin = lin * (pivot * (y / pivot) ** contrast / y)
    lin = lin + k * floor * np.asarray(tint, np.float64)      # the ambient floor is added after the grade: the grade cannot crush it
    d = srgb_enc(tone(lin, curve, white))
    return 255.0 * d / np.maximum(np.asarray(T_display, np.float64), 1e-6)


def luminance(rgb):
    return np.asarray(rgb)[..., :3] @ np.array([0.2126, 0.7152, 0.0722])


def frame_stats(rgb, box=None):
    """encoded-luminance statistics of a screen image (h, w, 3) 0..1; box = (x0, y0, x1, y1) fractions"""
    a = np.asarray(rgb, np.float64)
    if box:
        h, w = a.shape[:2]
        a = a[int(box[1] * h):int(box[3] * h), int(box[0] * w):int(box[2] * w)]
    y = luminance(a).ravel()
    p = np.percentile(y, [1, 5, 25, 50, 75, 95, 99])
    return {"mean": float(y.mean()), "p1": p[0], "p5": p[1], "p25": p[2], "median": p[3], "p75": p[4], "p95": p[5], "p99": p[6],
            "black<0.02": float((y < 0.02).mean()), "dark<0.10": float((y < 0.10).mean()), "mid0.10-0.40": float(((y >= 0.10) & (y < 0.40)).mean()),
            "bright>0.40": float((y >= 0.40).mean()), "rgb": [float(v) for v in a.reshape(-1, 3).mean(0)]}


if __name__ == "__main__":
    import sys
    a = [float(v) for v in sys.argv[1:]]
    if len(a) < 2:
        print("usage: kp_transfer.py TEXEL_BYTE LIGHTMAP_BYTE [DEPTH_UNITS]   -> screen byte with the default cvars")
    else:
        T = texture_display(a[0] / 255.0)
        s = screen(np.array([T] * 3), np.array([a[1]] * 3), a[2] if len(a) > 2 else None)
        print("texture %d -> GPU %d; x lightmap %g -> screen rgb %s" % (a[0], round(T * 255), a[1], [int(round(v * 255)) for v in s]))
