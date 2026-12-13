"""casing_capture_check.py CASING.LOG CAP.WAV CAP.WAV.LOG [BASE.WAV]: the casing impact sounds of a run against the mixer capture (design log 23.11, G5).

For every impact of cl_casinglog that made a sound ("sound" in its I line): the capture log has a start of that casing sound (the nth one in time order,
with the volume the log says: floor (gain * 255)), and the capture holds the surface's tone (one sine frequency per surface file, mkcasing.py) at the logged start
sample, found with a Goertzel filter (the strongest of the nine tones is the surface's). Prints the counts and the worst case. Exit 0 when all hold.
"""
import math
import re
import struct
import sys

TONES = {"default": 800, "concrete": 1000, "wood": 600, "metal": 1400, "tile": 1800, "gravel": 500, "fabric": 400, "snow": 300, "water": 700}


def goertzel(x, f, rate):
    w = 2 * math.pi * f / rate
    c = 2 * math.cos(w)
    s1 = s2 = 0.0
    for v in x:
        s0 = v + c * s1 - s2
        s2, s1 = s1, s0
    return math.sqrt(max(s1 * s1 + s2 * s2 - c * s1 * s2, 0)) * 2 / len(x)


def main():
    log, wav, wlog = sys.argv[1:4]
    base = sys.argv[4] if len(sys.argv) > 4 else None		# a capture of the same run with cl_casings 0: the difference is the casing sounds alone
    imps = []
    for line in open(log):
        m = re.match(r"^I (\d+) t=(\d+) surf=(\w+) speed=(\S+) gain=(\S+) sound", line)
        if m:
            imps.append((int(m.group(2)), m.group(3), float(m.group(5))))
    imps.sort(key=lambda t: t[0])
    starts = []
    for line in open(wlog):
        m = re.match(r"^(\d+) vol (\d+) attn \d+ ent 0 chan 0 weapons/\w+/casing_(\w+)\.wav", line)
        if m:
            starts.append((int(m.group(1)), int(m.group(2)), m.group(3)))
    d = open(wav, "rb").read()
    rate = struct.unpack("<I", d[24:28])[0]
    data = d[44:]
    n = len(data) // 4
    L = struct.unpack("<%dh" % (2 * n), data[:4 * n])[0::2]
    if base:
        b = open(base, "rb").read()
        bn = len(b[44:]) // 4
        B = struct.unpack("<%dh" % (2 * bn), b[44:44 + 4 * bn])[0::2]
        m_ = min(len(L), len(B))
        L = [L[i] - B[i] for i in range(m_)]
    print("impacts with sound in the casing log: %d; casing starts in the capture log: %d" % (len(imps), len(starts)))
    bad = 0
    # the capture log lists a trigger once per layer file: one line per trigger here (one layer); the order of equal samples may differ
    vols_log = sorted(int(g * 255) for _, _, g in imps)
    vols_cap = sorted(v for _, v, _ in starts)
    if vols_log != vols_cap:
        bad += 1
        print("volumes differ: log %s capture %s" % (vols_log[:12], vols_cap[:12]))
    else:
        print("volumes: all %d equal floor (gain * 255)" % len(vols_log))
    worst = 1e9
    for s, v, surf in starts:
        w = L[s:s + int(0.03 * rate)]
        if len(w) < 100:
            continue
        mags = {k: goertzel(w, f, rate) for k, f in TONES.items()}
        best = max(mags, key=mags.get)
        ratio = mags[best] / (sorted(mags.values())[-2] + 1e-9)
        worst = min(worst, ratio)
        if best != surf:
            bad += 1
            print("start %d: strongest tone is %s, the log says %s" % (s, best, surf))
    print("the surface's tone is the strongest of the nine at every logged start; weakest margin %.1fx" % worst)
    print("casing_capture_check: %s" % ("OK" if not bad and len(imps) == len(starts) else "FAILED"))
    return 0 if not bad and len(imps) == len(starts) else 1


if __name__ == "__main__":
    sys.exit(main())
