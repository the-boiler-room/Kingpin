"""Compare and inspect s_capture files (design log 19.1, 19.4). Standard library only.

    python tools/bench/capture.py cmp A.wav B.wav            byte comparison of the common length (a capture's tail after the demo ends
                                                             depends on when the harness kills the game); exit 1 if they differ
    python tools/bench/capture.py tones A.wav [WIN] [F...]   per window (default 0.25 s): level and the strongest of the given frequencies
                                                             (default 440 660 880 1000 Hz) on each side, printed when it changes
    python tools/bench/capture.py info A.wav
"""
import math, struct, sys


def readwav(p):
    d = open(p, "rb").read()
    rate = struct.unpack("<I", d[24:28])[0]
    n = struct.unpack("<I", d[40:44])[0]
    data = d[44:44 + n]
    return rate, data


def cmp(a, b):
    ra, da = readwav(a)
    rb, db = readwav(b)
    n = min(len(da), len(db))
    first = None
    ndiff = 0
    maxd = 0
    if da[:n] != db[:n]:
        sa = struct.unpack("<%dh" % (n // 2), da[:n])
        sb = struct.unpack("<%dh" % (n // 2), db[:n])
        for i, (x, y) in enumerate(zip(sa, sb)):
            if x != y:
                ndiff += 1
                maxd = max(maxd, abs(x - y))
                if first is None:
                    first = i // 2
    print("%s vs %s: rate %d/%d, pairs %d / %d, common %d (%.1f s): %s" % (a, b, ra, rb, len(da) // 4, len(db) // 4, n // 4, n / 4.0 / ra,
          "IDENTICAL" if first is None else "differ from pair %d (%.3f s), %d samples, max %d" % (first, first / ra, ndiff, maxd)))
    return first is None


def goertzel(x, f, rate):
    w = 2 * math.pi * f / rate
    c = 2 * math.cos(w)
    s1 = s2 = 0.0
    for v in x:
        s0 = v + c * s1 - s2
        s2, s1 = s1, s0
    p = s1 * s1 + s2 * s2 - c * s1 * s2
    return math.sqrt(max(p, 0)) * 2 / len(x)


def tones(p, win=0.25, freqs=(440, 660, 880, 1000)):
    rate, d = readwav(p)
    s = struct.unpack("<%dh" % (len(d) // 2), d)
    L, R = s[0::2], s[1::2]
    n = int(win * rate)
    rows = []
    for i in range(0, len(L) - n + 1, n):
        l, r = L[i:i + n], R[i:i + n]
        rl = math.sqrt(sum(v * v for v in l) / n)
        rr = math.sqrt(sum(v * v for v in r) / n)
        al = {f: goertzel(l, f, rate) for f in freqs}
        ar = {f: goertzel(r, f, rate) for f in freqs}
        bl = max(al, key=al.get) if rl > 50 else 0
        br = max(ar, key=ar.get) if rr > 50 else 0
        rows.append((i / rate, rl, rr, bl, br, al.get(bl, 0), ar.get(br, 0)))
    return rate, rows


def main():
    if sys.argv[1] == "cmp":
        ok = cmp(sys.argv[2], sys.argv[3])
        sys.exit(0 if ok else 1)
    if sys.argv[1] == "tones":
        win = float(sys.argv[3]) if len(sys.argv) > 3 else 0.25
        freqs = [float(f) for f in sys.argv[4:]] or (440, 660, 880, 1000)
        rate, rows = tones(sys.argv[2], win, freqs)
        print("rate", rate)
        # run-length summary
        cur = None
        for t, rl, rr, bl, br, al, ar in rows:
            key = (bl, br, int(round(al / 500.0)), int(round(ar / 500.0)))
            if key != cur:
                print("%7.2f s  L %5s Hz amp %6.0f (rms %6.0f)  R %5s Hz amp %6.0f (rms %6.0f)" % (t, bl, al, rl, br, ar, rr))
                cur = key
        print("%7.2f s  end" % (rows[-1][0] + win if rows else 0))
    if sys.argv[1] == "info":
        rate, d = readwav(sys.argv[2])
        print(rate, len(d) // 4, "pairs", len(d) / 4.0 / rate, "s")


main()
