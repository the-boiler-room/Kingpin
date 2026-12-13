"""Compare r_shot screenshots (uncompressed 24-bit TGA) of two runs.

Usage: python tools/bench/shotdiff.py DIR_A DIR_B [--diff OUTDIR] [--tolerance N]
Compares every kpshot_N.tga present in both directories and prints, per frame: pixels that differ by more than the
tolerance in any channel, the largest channel difference and the mean absolute difference. With --diff it writes
diff_N.tga (differences scaled x8, grey where equal). Exit code 1 if any frame differs beyond the tolerance.
Standard library only.
"""
import argparse
import glob
import os
import re
import sys


def read_tga(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[2] != 2 or d[16] != 24:
        raise ValueError(f"{path}: not an uncompressed 24-bit TGA")
    w = d[12] | d[13] << 8
    h = d[14] | d[15] << 8
    off = 18 + d[0]
    return w, h, d[off:off + w * h * 3]


def write_tga(path, w, h, pix):
    header = bytearray(18)
    header[2] = 2
    header[12], header[13] = w & 255, w >> 8
    header[14], header[15] = h & 255, h >> 8
    header[16] = 24
    with open(path, "wb") as f:
        f.write(bytes(header) + bytes(pix))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--diff", help="write diff_N.tga here")
    ap.add_argument("--tolerance", type=int, default=0, help="channel difference counted as equal")
    a = ap.parse_args()

    frames = {}
    for p in glob.glob(os.path.join(a.a, "kpshot_*.tga")):
        n = int(re.search(r"kpshot_(\d+)\.tga$", p).group(1))
        q = os.path.join(a.b, os.path.basename(p))
        if os.path.exists(q):
            frames[n] = (p, q)
    if not frames:
        sys.exit("no frames in common")
    if a.diff:
        os.makedirs(a.diff, exist_ok=True)

    bad = 0
    for n in sorted(frames):
        wa, ha, pa = read_tga(frames[n][0])
        wb, hb, pb = read_tga(frames[n][1])
        if (wa, ha) != (wb, hb):
            print(f"frame {n}: sizes differ ({wa}x{ha} vs {wb}x{hb})")
            bad += 1
            continue
        npix = wa * ha
        differ = 0
        maxd = 0
        total = 0
        out = bytearray(len(pa)) if a.diff else None
        for i in range(0, len(pa), 3):
            d0 = abs(pa[i] - pb[i])
            d1 = abs(pa[i + 1] - pb[i + 1])
            d2 = abs(pa[i + 2] - pb[i + 2])
            m = max(d0, d1, d2)
            total += d0 + d1 + d2
            if m > maxd:
                maxd = m
            if m > a.tolerance:
                differ += 1
            if out is not None:
                if m == 0:
                    out[i] = out[i + 1] = out[i + 2] = 64
                else:
                    out[i] = min(255, d0 * 8)
                    out[i + 1] = min(255, d1 * 8)
                    out[i + 2] = min(255, d2 * 8)
        if out is not None:
            write_tga(os.path.join(a.diff, f"diff_{n}.tga"), wa, ha, out)
        mean = total / (3.0 * npix)
        print(f"frame {n}: {differ} of {npix} pixels differ ({100.0 * differ / npix:.3f}%), max {maxd}, mean {mean:.4f}")
        if differ:
            bad += 1
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
