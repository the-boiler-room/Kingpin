"""Summarise <gamedir>/kpsample.txt (ref_gl r_sample 1) by module and, with .map files, by function.

Usage: python tools/bench/samples.py KPSAMPLE.TXT [--map ref_gl.dll=build-opt/ref_gl/ref_gl.map ...] [--top 40]
Standard library only.
"""
import argparse
import bisect
import collections
import re

SYM_RE = re.compile(r"^\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{8})\s")
BASE_RE = re.compile(r"Preferred load address is ([0-9a-fA-F]{8})")


def load_map(path):
    base = None
    syms = []
    with open(path, errors="replace") as f:
        for line in f:
            if base is None:
                m = BASE_RE.search(line)
                if m:
                    base = int(m.group(1), 16)
                    continue
            m = SYM_RE.match(line)
            if m and base is not None:
                va = int(m.group(2), 16)
                if va >= base:
                    syms.append((va - base, m.group(1)))
    syms.sort()
    return [s[0] for s in syms], [s[1] for s in syms]


def load_pe_exports(path):
    """Named exports of a PE file as a sorted (rva list, name list); a sample maps to the nearest export below it."""
    import struct
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    magic = struct.unpack_from("<H", d, pe + 24)[0]
    ddir = pe + 24 + (96 if magic == 0x10B else 112)
    exp_rva, _ = struct.unpack_from("<II", d, ddir)
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    sopt = struct.unpack_from("<H", d, pe + 20)[0]
    secs = []
    for i in range(nsec):
        o = pe + 24 + sopt + 40 * i
        vsize, va, rsize, raw = struct.unpack_from("<IIII", d, o + 8)
        secs.append((va, max(vsize, rsize), raw))

    def off(rva):
        for va, size, raw in secs:
            if va <= rva < va + size:
                return rva - va + raw
        raise ValueError(rva)

    e = off(exp_rva)
    nfun, nnames, afun, anames, aord = struct.unpack_from("<IIIII", d, e + 20)
    funcs = struct.unpack_from("<%dI" % nfun, d, off(afun))
    syms = []
    for i in range(nnames):
        nrva = struct.unpack_from("<I", d, off(anames) + 4 * i)[0]
        ordn = struct.unpack_from("<H", d, off(aord) + 2 * i)[0]
        o = off(nrva)
        name = d[o:d.index(bytes(1), o)].decode("ascii", "replace")
        syms.append((funcs[ordn], name))
    syms.sort()
    return [s[0] for s in syms], [s[1] for s in syms]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("samples")
    ap.add_argument("--map", action="append", default=[], help="module.dll=path/to/module.map")
    ap.add_argument("--pe", action="append", default=[], help="module.dll=path/to/module.dll (named exports)")
    ap.add_argument("--top", type=int, default=40)
    a = ap.parse_args()

    maps = {}
    for spec in a.map:
        mod, path = spec.split("=", 1)
        maps[mod.lower()] = load_map(path)
    for spec in a.pe:
        mod, path = spec.split("=", 1)
        maps[mod.lower()] = load_pe_exports(path)

    total = 0
    by_mod = collections.Counter()
    by_fn = collections.Counter()
    header = ""
    with open(a.samples) as f:
        for line in f:
            if line.startswith("#"):
                header = line.strip()
                continue
            mod, rva, n = line.split()
            rva, n = int(rva, 16), int(n)
            total += n
            by_mod[mod] += n
            key = mod.lower()
            if key in maps:
                addrs, names = maps[key]
                i = bisect.bisect_right(addrs, rva) - 1
                fn = names[i] if i >= 0 else "?"
                by_fn[mod + "!" + fn] += n
            else:
                by_fn[mod] += n

    print(header)
    print(f"{total} samples")
    print("\nby module:")
    for mod, n in by_mod.most_common():
        print(f"  {100.0 * n / total:5.1f}%  {mod}")
    print(f"\nby function (top {a.top}):")
    for fn, n in by_fn.most_common(a.top):
        print(f"  {100.0 * n / total:5.1f}%  {fn}")


if __name__ == "__main__":
    main()
