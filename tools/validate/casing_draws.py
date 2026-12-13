"""casing_draws.py LOG [--seed N]: an independent re-implementation of the casing generator (design log 23.4 / 23.11) checked against a cl_casinglog file.

Written from the specification, not translated from cl_casingcore.c: a xorshift32 (13, 17, 5) seeded with N (cl_casingseed); a normal value is
sqrt (-2 ln u1) cos (2 pi u2) of two successive words, u1 = ((w1 >> 8) + 1) / 2^24, u2 = (w2 >> 8) / 2^24, clamped to -3..3; an ejection draws speed, yaw,
pitch, spin pitch, spin yaw, spin roll (each: mean + sd * normal), then one word, the casing's own seed. The means and sds are the defaults of the
design table (or the file given with --eject). The E lines of the log (n, seed, speed, yaw, pitch, spin) are compared to the precision the log prints.
Exit 0 when every ejection of the log matches. Standard library only.
"""
import math
import re
import struct
import sys

DEFAULTS = {"speed": (160, 25), "yaw": (-130, 12), "pitch": (14, 8), "spin pitch": (7200, 1500), "spin yaw": (0, 400), "spin roll": (900, 600)}
ORDER = ["speed", "yaw", "pitch", "spin pitch", "spin yaw", "spin roll"]


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


class Rng:
    def __init__(self, s):
        self.s = s & 0xFFFFFFFF

    def word(self):
        x = self.s
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self.s = x
        return x

    def normal(self):
        w1, w2 = self.word(), self.word()
        u1 = ((w1 >> 8) + 1) / 16777216.0
        u2 = (w2 >> 8) / 16777216.0
        z = math.sqrt(-2.0 * math.log(u1)) * math.cos(2.0 * math.pi * u2)
        return max(-3.0, min(3.0, z))


def load_numbers(path):
    d = dict(DEFAULTS)
    for line in open(path, encoding="utf-8", errors="replace"):
        line = line.split("#")[0].strip()
        if "=" not in line:
            continue
        k, v = [t.strip() for t in line.split("=", 1)]
        k = " ".join(k.lower().split())
        if k in d:
            p = [float(t) for t in v.split(",")]
            d[k] = (p[0], p[1] if len(p) > 1 else 0.0)
    return d


def main():
    a = sys.argv[1:]
    if not a:
        print(__doc__)
        return 2
    log, seed, nums = a[0], 1, dict(DEFAULTS)
    i = 1
    while i < len(a):
        if a[i] == "--seed":
            seed = int(a[i + 1]); i += 2
        elif a[i] == "--eject":
            nums = load_numbers(a[i + 1]); i += 2
        else:
            print("unknown argument", a[i]); return 2
    rng = Rng(seed)
    expect = []
    pat = re.compile(r"^E (\d+) t=(-?\d+) seed=(\d+) speed=(\S+) yaw=(\S+) pitch=(\S+) spin=(\S+),(\S+),(\S+)")
    n_checked = n_bad = 0
    for line in open(log):
        m = pat.match(line)
        if not m:
            continue
        n = int(m.group(1))
        vals = []
        for k in ORDER:
            mean, sd = nums[k]
            vals.append(f32(mean + sd * rng.normal()))
        sd_word = rng.word() or 0x9E3779B9
        want = vals + [float(sd_word)]
        got = [float(m.group(j)) for j in (4, 5, 6, 7, 8, 9)] + [float(m.group(3))]
        n_checked += 1
        ok = n == n_checked and all(abs(w - g) <= (0.00051 if j < 3 else 0.00051 if j < 6 else 0.5) for j, (w, g) in enumerate(zip(want, got)))
        if not ok:
            n_bad += 1
            print("MISMATCH ejection %d: log %s, independent %s" % (n, got, want))
    print("casing_draws: %d ejections checked, %d mismatches (seed %d)" % (n_checked, n_bad, seed))
    return 1 if n_bad or not n_checked else 0


if __name__ == "__main__":
    sys.exit(main())
