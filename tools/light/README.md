# tools/light: brightness predictor and page encoder (uncommitted, 2026-12-04)

What the engine shows for a world / overlay surface (ref_gl as built; `kp_transfer.py` has the code references):

    screen = fog( T(texel) * min(page_byte * style * gl_modulate, 255) / 255 )       display space, 8 bit, nothing after it
    T(t)   = gammatable[ min(255, t * intensity) ]        intensity 2 (default, not archived), vid_gamma 0.6 (user): byte 94 -> 212, bytes >= 128 -> 255
    fog    = mix(fogval, c, exp(-fogdensity * eye_z))     pv_h: 0.16 0.16 0.04, 0.001 per unit
    1999 translucent water ([trans33]): unlit, drawn over everything: + 0.33 * (0.16, 0.146, 0.115) on pv_h (measured)

| file | runs in | does |
|---|---|---|
| `kp_transfer.py` | any Python (numpy) | the transfer function, its inverse for textures, `encode_page` (what to write into a page), frame statistics. `python kp_transfer.py TEXEL LIGHTMAP [DEPTH]` |
| `kp_predict_passes.py` | Blender, on a baked overlay .blend (read only) | renders per demo frame: texture value, page value (`--lm hdr` game file / `--lm exr` linear master), depth, coverage, water |
| `kp_predict.py` | any Python (numpy, Pillow) | passes -> predicted screen PNG + statistics; `--verify SHOTS` compares with in-game shots; with `--lm exr` passes it tries looks (`--ev --contrast --curve --floor --light-tint`) without a re-bake |
| `kp_encode_pages.py` | Blender | linear masters -> game `.hdr` pages: a thin command line over `kp_overlay.encode_masters` (the encode itself lives in `tools/blender/kp_overlay.py` since 2026-12-04: `bake_all(look={...})` writes the pages through it at bake time; `look_params`, `encode_look`, `page_group_constants`) |

Accuracy (lit overlay pixels, gun / HUD / bulbs / water excluded, 4 demo frames each, 4K shots box-filtered to 1920): v3 pages MAE 0.2 / 255, bias under 0.1 / 255;
v4 options A, A2, B, C and B with gl_fog 0: MAE 0.2 to 0.7 / 255, 98 to 100 % of pixels within 2 / 255. Without the fog term the v3 error is 3.3 / 255 (mean 40 to 50 % low).

Limits: the 1999 map outside the overlay is not predicted (it is copied from a no-overlay shot); water is a constant colour (its texture is not drawn); coplanar
overlay faces give specks in the prediction that the game does not show; dynamic lights and styles other than 0 are not modelled (they add in byte units before the clamp).
Example: a v4 run (kept outside the repo) (build_v4.py, make_option.py, run_option.sh, sheets.py).
