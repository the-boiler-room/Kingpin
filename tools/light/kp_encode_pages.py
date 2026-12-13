"""Write the game lightmap pages (.hdr, 1999 byte units) of a baked overlay from its linear masters, through the display encode of kp_transfer.encode_page:

    page = 255 * sRGB( tone( 2^ev * albedo * (L * light_tint + floor * floor_tint) ) ) / T        clipped to 255

so the engine (which multiplies texture and lightmap in display space, with no curve of its own) shows what a linear renderer with a Standard view would show.
albedo and T are per PAGE: the mean linear albedo and the mean engine texture value of the materials on it (bake_all(atlas=True) makes one page group per material).

    blender -b BAKED.blend --python kp_encode_pages.py -- --masters STAGING --out STAGING2 [--ev 3] [--curve reinhard] [--white 4] [--floor 0.003]
                                                           [--floor-tint r g b] [--light-tint r g b] [--contrast 1 --pivot 0.05] [--vid-gamma 0.6] [--intensity 2]
or from a build script:  import kp_encode_pages as ep;  ep.encode_pages(scene, masters_dir, out_dir, ev=3, curve="reinhard", ...)
The masters (STAGING/_masters/<map>/lm_*.exr) are what kp_overlay's bake leaves (unclipped, linear, before any scale). Never saves the .blend.
Since 2026-12-04 the encode lives in kp_overlay (look_params / encode_look / encode_masters, and bake_all(look=...) writes the pages at bake time); this script is a
thin command line over kp_overlay.encode_masters."""
import json
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, r"D:\src\kingpin-source\tools\blender")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kp_overlay as kp  # noqa: E402


def page_constants(scene):
    """-> {hdr base name: (albedo_lin (3), T (3), [piece names])} from the pieces that use the page (kp_overlay.page_group_constants per page)"""
    groups = {}
    for p in kp.pieces(scene):
        lm = kp.plain(p["kp_lm"]) if "kp_lm" in p else None
        if not (lm and lm.get("path")) or p.get("kp_unlit"):
            continue
        groups.setdefault(os.path.basename(lm["path"]), []).append(p)
    out = {}
    for k, objs in groups.items():
        warns = []
        alb, T = kp.page_group_constants(objs, warns)
        for w in warns:
            print("kp_encode_pages: WARNING " + w)
        out[k] = (alb, T, [o.name for o in objs])
    return out


def encode_pages(scene, masters_dir, out_dir, ev=0.0, curve="none", white=4.0, floor=0.0, floor_tint=(1, 1, 1), light_tint=(1, 1, 1), contrast=1.0, pivot=0.05):
    """the encode moved into kp_overlay (encode_masters / bake_all(look=...)); this keeps the old signature and the old report keys"""
    rep = kp.encode_masters(scene, masters_dir, out_dir, {"ev": ev, "curve": curve, "white": white, "floor": floor, "floor_tint": floor_tint, "light_tint": light_tint,
                                                           "contrast": contrast, "pivot": pivot})
    lk = rep["look"]
    return {"ev": lk["ev"], "curve": lk["curve"], "white": lk["white"], "floor": lk["floor"], "floor_tint": lk["floor_tint"], "light_tint": lk["light_tint"],
            "contrast": lk["contrast"], "pivot": lk["pivot"], "pages": rep["pages"]}


if __name__ == "__main__":
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []

    def opt(name, default, n=1):
        if name not in argv:
            return default
        i = argv.index(name)
        return argv[i + 1] if n == 1 else [float(v) for v in argv[i + 1:i + 1 + n]]
    r = encode_pages(bpy.context.scene, os.path.abspath(opt("--masters", ".")), os.path.abspath(opt("--out", opt("--masters", "."))), float(opt("--ev", 0)), opt("--curve", "none"),
                     float(opt("--white", 4)), float(opt("--floor", 0)), opt("--floor-tint", [1, 1, 1], 3), opt("--light-tint", [1, 1, 1], 3), float(opt("--contrast", 1)), float(opt("--pivot", 0.05)))
    for p in r["pages"]:
        print("PAGE %-28s max %7.1f clipped %.3f%% median %5.1f  (%s)" % (p["page"], p["max"], 100 * p["clipped_fraction"], p["median_byte"], ", ".join(p["pieces"])[:60]))
