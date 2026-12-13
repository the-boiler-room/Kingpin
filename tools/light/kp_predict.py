"""Predict what the engine shows for a baked overlay, from the passes of kp_predict_passes.py. Plain Python (numpy + Pillow), no Blender.

    python kp_predict.py --passes DIR --out DIR [--frames 2 20 24 31] [--background DIR] [--foreground DIR] [--verify DIR]
                         [--ev 0 --curve none|reinhard|aces --white 4 --floor 0 --floor-tint r g b --light-tint r g b --contrast 1 --pivot 0.05 --lm-scale 1]      (only with passes rendered --lm exr)
                         [--no-fog | --fog r g b density] [--gl-modulate 1] [--water r g b alpha] [--label NAME]

--passes      folder with passes_fNNNN.npz
--background  in-game shots WITHOUT the overlay (kpshot_N.tga / .png): shown wherever the overlay is not (the 1999 map, sky)
--foreground  in-game shots WITH some overlay of the same geometry: pixels that are identical in --background and --foreground are the gun, the HUD and the
              untouched 1999 map; they are copied from the shot (so the picture looks like the game's)
--verify      in-game shots of THIS bake: prints the error of the prediction on the overlay's own lit pixels (gun / HUD / unlit bulbs / water excluded) and writes side-by-sides
With --lm exr passes the page values are computed here with kp_transfer.encode_page (what `kp_encode_pages.py` writes for the same arguments), then clipped to 255 as
the loader does. Output: OUT/pred_<label>_fN.png (the predicted screen, 1:1 values), OUT/stats_<label>.json."""
import argparse
import json
import os

import numpy as np
from PIL import Image

import kp_transfer as tf

WATER = (0.16, 0.146, 0.115, 0.33)      # pv_h sewer water (metals/mt_sr_mn3 [trans33]): unlit, measured from the v3 shots (display value before fog, alpha)


def load_shot(d, f, size):
    for n in ("kpshot_%d.tga" % f, "kpshot_%d.png" % f, "f%d.png" % f):
        p = os.path.join(d, n)
        if os.path.exists(p):
            return np.asarray(Image.open(p).convert("RGB").resize(size, Image.BOX), np.float64) / 255
    raise FileNotFoundError("no shot of frame %d in %s" % (f, d))


def page_bytes(d, a):
    """the lightmap in byte units at every pixel"""
    L = d["L"].astype(np.float64)
    if str(d["lm"]) == "hdr":
        return L
    ft = np.array(a.floor_tint, np.float64)
    b = tf.encode_page(L * a.lm_scale, d["alb"], d["Tm"], a.ev, a.curve, a.white, a.floor, ft, a.light_tint, a.contrast, a.pivot)
    b = np.where(d["unlit"][..., None] > 0.5, 255.0, b)
    return np.minimum(b, 255.0)                       # the bake tool clips at the loader's limit


def predict(d, a, bg=None, fg=None, fgd=None):
    fogkw = {"fog_density": 0.0} if a.no_fog else {"fog_rgb": a.fog[:3], "fog_density": a.fog[3]}
    b = page_bytes(d, a)
    c = tf.screen(d["T"], b, d["z"], gl_modulate=a.gl_modulate, quantise=False, **fogkw)
    wz = d["water_z"]
    if a.water[3] > 0:
        wat = (wz > 1)[..., None]
        wc = tf.fog(np.array(a.water[:3]), wz, fogkw.get("fog_rgb", (0, 0, 0)), fogkw["fog_density"]) if fogkw["fog_density"] > 0 else np.array(a.water[:3])
        c = np.where(wat, c * (1 - a.water[3]) + wc * a.water[3], c)
    al = d["alpha"][..., None].astype(np.float64)
    out = c * al + (bg if bg is not None else 0.0) * (1 - al)
    mask = d["alpha"] > 0.98
    if bg is not None and fg is not None:
        same = np.abs(fg - bg).max(-1) < 0.008
        if fgd is not None:                           # the foreground shot is brighter than its own bake predicts: HUD, gun, flares, sparks
            hd = argparse.Namespace(**vars(a))
            pf = predict(fgd, hd, bg, None)[0]
            same |= (fg - pf).max(-1) > 0.05
        out = np.where(same[..., None], fg, out)
        mask &= ~same
    return np.round(np.clip(out, 0, 1) * 255) / 255, mask, b


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--passes", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--frames", type=int, nargs="+", default=[2, 20, 24, 31])
    ap.add_argument("--background")
    ap.add_argument("--foreground")
    ap.add_argument("--foreground-passes", help="passes (--lm hdr) of the bake the --foreground shots show: finds the HUD and gun pixels that differ between the shots")
    ap.add_argument("--verify")
    ap.add_argument("--label", default="pred")
    ap.add_argument("--ev", type=float, default=0.0)
    ap.add_argument("--curve", default="none")
    ap.add_argument("--white", type=float, default=4.0)
    ap.add_argument("--floor", type=float, default=0.0)
    ap.add_argument("--floor-tint", type=float, nargs=3, default=[1, 1, 1])
    ap.add_argument("--lm-scale", type=float, default=1.0)
    ap.add_argument("--light-tint", type=float, nargs=3, default=[1, 1, 1])
    ap.add_argument("--contrast", type=float, default=1.0)
    ap.add_argument("--pivot", type=float, default=0.05)
    ap.add_argument("--no-fog", action="store_true")
    ap.add_argument("--fog", type=float, nargs=4, default=list(tf.DEFAULTS["fog_rgb"]) + [tf.DEFAULTS["fog_density"]])
    ap.add_argument("--gl-modulate", type=float, default=1.0)
    ap.add_argument("--water", type=float, nargs=4, default=list(WATER))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    stats = {}
    for f in a.frames:
        d = np.load(os.path.join(a.passes, "passes_f%04d.npz" % f))
        h, w = d["alpha"].shape
        bg = load_shot(a.background, f, (w, h)) if a.background else None
        fg = load_shot(a.foreground, f, (w, h)) if a.foreground else None
        fgd = np.load(os.path.join(a.foreground_passes, "passes_f%04d.npz" % f)) if a.foreground_passes and fg is not None else None
        img, mask, b = predict(d, a, bg, fg, fgd)
        Image.fromarray((img * 255 + 0.5).astype(np.uint8)).save(os.path.join(a.out, "pred_%s_f%d.png" % (a.label, f)))
        st = {"frame": tf.frame_stats(img), "overlay_pixels": tf.frame_stats(img[mask][None]) if mask.any() else None,
              "page_bytes": {"max": float(b[mask].max()) if mask.any() else 0, "clipped_255_fraction": float((b[mask].max(-1) >= 255).mean()) if mask.any() else 0,
                             "median": float(np.median(b[mask].max(-1))) if mask.any() else 0}}
        if a.verify:
            shot = load_shot(a.verify, f, (w, h))
            m = mask & (d["unlit"] < 0.5) & (d["water_z"] < 1)        # lit overlay surfaces not under the (textured, unlit) 1999 water
            e = (img - shot)[m]
            ys, yp = tf.luminance(shot)[m], tf.luminance(img)[m]
            st["verify"] = {"pixels_fraction": float(m.mean()), "shot_meanY": float(ys.mean()), "pred_meanY": float(yp.mean()), "mean_err_rgb": [float(v) for v in e.mean(0)],
                            "mae": float(np.abs(e).mean()), "rmse": float(np.sqrt((e ** 2).mean())), "p95_abs_Y": float(np.percentile(np.abs(yp - ys), 95)),
                            "corr_Y": float(np.corrcoef(ys, yp)[0, 1]), "within_2_bytes": float((np.abs(yp - ys) < 2.5 / 255).mean()), "within_4_bytes": float((np.abs(yp - ys) < 4.5 / 255).mean())}
            print("frame %d: overlay px %.0f%%  shot Y %.4f  pred Y %.4f  bias %+.4f  MAE %.4f (%.1f/255)  within 2/255: %.0f%%  4/255: %.0f%%  corr %.3f" % (
                f, 100 * m.mean(), ys.mean(), yp.mean(), yp.mean() - ys.mean(), np.abs(e).mean(), 255 * np.abs(e).mean(), 100 * st["verify"]["within_2_bytes"],
                100 * st["verify"]["within_4_bytes"], st["verify"]["corr_Y"]))
            side = np.concatenate([img, shot], 1)
            Image.fromarray((side * 255 + 0.5).astype(np.uint8)).save(os.path.join(a.out, "verify_%s_f%d.png" % (a.label, f)))
            Image.fromarray((np.clip(side * 4, 0, 1) * 255 + 0.5).astype(np.uint8)).save(os.path.join(a.out, "verify4x_%s_f%d.png" % (a.label, f)))
        else:
            s = st["frame"]
            print("frame %d: Y mean %.4f median %.4f p95 %.4f p99 %.4f | black<0.02 %.0f%% dark<0.10 %.0f%% mid %.0f%% bright>0.40 %.1f%% | page max %.0f clip %.2f%%" % (
                f, s["mean"], s["median"], s["p95"], s["p99"], 100 * s["black<0.02"], 100 * s["dark<0.10"], 100 * s["mid0.10-0.40"], 100 * s["bright>0.40"],
                st["page_bytes"]["max"], 100 * st["page_bytes"]["clipped_255_fraction"]))
        stats[f] = st
    with open(os.path.join(a.out, "stats_%s.json" % a.label), "w") as fh:
        json.dump(stats, fh, indent=1)


if __name__ == "__main__":
    main()
