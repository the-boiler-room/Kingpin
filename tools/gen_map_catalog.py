#!/usr/bin/env python3
"""
gen_map_catalog.py: Build the unified, strictly read-only KPX map metadata catalog.

Merges:
  1. Existing CSV (--existing-csv) or legacy kp_vote_baseline.h (--legacy-header) demo play counts
  2. Local Kingpin install roots (--scan-dir <path>, loose maps/*.bsp + *.pak)
  3. Remote/VPS TSV scans (--scan-tsv <path>, columns: bsp, flags, mtime, filesize, source, title)

Writes:
  - Checked-in CSV: tools/data/kpx_map_catalog.csv (bsp,flags,base_plays,base_mtime,title)
  - Read-only C lookup header: src/engine/qcommon/kp_vote_baseline.h

The generated C table is sorted strictly in lowercase ASCII order for O(log N) binary search
and is strictly read-only at runtime (live per-server plays remain in <gamedir>/kpx_mapplays.dat).
"""

import argparse
import csv
import os
import re
import struct
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

IDBSPHEADER = int.from_bytes(b"IBSP", "little")
IDQBSPHEADER = int.from_bytes(b"QBSP", "little")
BSPVERSION = 38
IDPAKHEADER = int.from_bytes(b"PACK", "little")
KP_STOCK_MAP_MTIME = 930700800  # 1999-06-30 00:00:00 UTC (Kingpin retail release)
MIN_VALID_MTIME = 852076800
MAX_VALID_MTIME = int(time.time()) + 86400
MAX_BSP_LEN = 63
MAX_TITLE_LEN = 95

KP_MAPFLAG_SP = 1
KP_MAPFLAG_DM = 2
KP_MAPFLAG_BAGMAN = 4
KP_MAPFLAG_CRASH = 8


def map_name_safe(name: str) -> bool:
    if not name or len(name) > MAX_BSP_LEN or ".." in name:
        return False
    for ch in name:
        c = ord(ch)
        if c <= 32 or c >= 127 or ch in '/\\:":;|\t':
            return False
    return True


def sanitize_title(title: str) -> str:
    if not title:
        return ""
    out = []
    for ch in title[:MAX_TITLE_LEN]:
        if ch in "\t|\r\n":
            out.append(" ")
        elif ord(ch) < 32 or ord(ch) >= 127:
            # Keep ASCII printable; replace non-ASCII/control safely so C string literals stay pure ASCII
            out.append(" " if ord(ch) < 32 else "?")
        else:
            out.append(ch)
    return "".join(out)


def parse_ent_token(s: str, pos: int):
    n = len(s)
    while pos < n:
        while pos < n and ord(s[pos]) <= 32:
            pos += 1
        if pos + 1 < n and s[pos] == "/" and s[pos + 1] == "/":
            nl = s.find("\n", pos)
            if nl < 0:
                return None, n
            pos = nl + 1
            continue
        break
    if pos >= n:
        return None, pos
    if s[pos] == '"':
        pos += 1
        end = s.find('"', pos)
        if end < 0:
            return s[pos:pos + 255], n
        return s[pos:min(end, pos + 255)], end + 1
    start = pos
    while pos < n and ord(s[pos]) > 32 and s[pos] != '"':
        pos += 1
    return s[start:min(pos, start + 255)], pos


def parse_ent_lump(raw: bytes):
    nul = raw.find(b"\x00")
    if nul >= 0:
        raw = raw[:nul]
    s = raw.decode("cp1252", errors="replace")
    pos = 0
    in_ent = False
    ent_index = -1
    is_worldspawn = False
    has_crash_start = False
    has_gang_start = False
    pending_msg = ""
    title = ""
    flags = 0

    while pos < len(s):
        key, pos = parse_ent_token(s, pos)
        if key is None:
            break
        if key == "{":
            in_ent = True
            ent_index += 1
            is_worldspawn = False
            pending_msg = ""
            continue
        if key == "}":
            if in_ent and is_worldspawn and pending_msg and not title:
                title = pending_msg[:MAX_TITLE_LEN]
            in_ent = False
            continue
        if not in_ent:
            continue
        val, pos = parse_ent_token(s, pos)
        if val is None:
            break
        if key == "classname":
            if val == "worldspawn":
                is_worldspawn = True
            elif val == "info_player_deathmatch":
                flags |= KP_MAPFLAG_DM
            elif val in ("dm_safebag", "team_cash_spawner", "dm_cashspawn"):
                flags |= KP_MAPFLAG_BAGMAN | KP_MAPFLAG_DM
            elif val in ("trigger_bomb", "trigger_vip", "info_vip_start"):
                flags |= KP_MAPFLAG_CRASH
            elif val == "info_crash_start":
                has_crash_start = True
            elif val == "info_gang_start":
                has_gang_start = True
            elif val == "info_player_start":
                flags |= KP_MAPFLAG_SP
        elif key == "message" and (is_worldspawn or ent_index == 0):
            pending_msg = val[:MAX_TITLE_LEN]

    if has_crash_start and has_gang_start:
        flags |= KP_MAPFLAG_CRASH
    return sanitize_title(title), flags


def read_bsp_meta_from_fp(fp, base_ofs: int, file_len: int):
    if file_len < 16:
        return None
    fp.seek(base_ofs)
    hdr = fp.read(16)
    if len(hdr) != 16:
        return None
    ident, ver, ent_ofs, ent_len = struct.unpack("<4i", hdr)
    if ident not in (IDBSPHEADER, IDQBSPHEADER) or ver != BSPVERSION:
        return None
    if ent_ofs < 16 or ent_len <= 0 or ent_ofs + ent_len > file_len:
        return "", 0
    read_len = min(ent_len, 524288)
    fp.seek(base_ofs + ent_ofs)
    raw = fp.read(read_len)
    return parse_ent_lump(raw)


def valid_mtime(ts: int) -> int:
    if MIN_VALID_MTIME <= ts <= MAX_VALID_MTIME:
        return int(ts)
    return 0


def scan_kingpin_root(root_dir: Path, source_tag: str):
    rows = []
    if not root_dir.is_dir():
        return rows
    for mod_dir in sorted(root_dir.iterdir()):
        if not mod_dir.is_dir():
            continue
        mod_name = mod_dir.name
        if mod_name.startswith("_") or mod_name.startswith("ec-backup") or mod_name.startswith("shortcut-backup"):
            continue
        maps_dir = mod_dir / "maps"
        if maps_dir.is_dir():
            for bsp_path in sorted(maps_dir.glob("*.bsp")):
                try:
                    st = bsp_path.stat()
                    mt = valid_mtime(int(st.st_mtime))
                    with bsp_path.open("rb") as fp:
                        res = read_bsp_meta_from_fp(fp, 0, st.st_size)
                    if res is None:
                        continue
                    title, flags = res
                    stem = bsp_path.stem.lower()
                    if map_name_safe(stem):
                        rows.append((stem, flags, mt, st.st_size, f"{source_tag}:{mod_name}", title))
                except OSError:
                    continue
        for pak_path in sorted(mod_dir.glob("*.pak")):
            try:
                st = pak_path.stat()
                is_stock_pak0 = pak_path.name.lower() == "pak0.pak"
                pak_mt = KP_STOCK_MAP_MTIME if is_stock_pak0 else valid_mtime(int(st.st_mtime))
                with pak_path.open("rb") as fp:
                    ph = fp.read(12)
                    if len(ph) != 12:
                        continue
                    ident, dir_ofs, dir_len = struct.unpack("<3i", ph)
                    if ident != IDPAKHEADER or dir_ofs < 12 or dir_len <= 0 or dir_ofs + dir_len > st.st_size:
                        continue
                    fp.seek(dir_ofs)
                    directory = fp.read(dir_len)
                    count = len(directory) // 64
                    for i in range(count):
                        entry_raw = directory[i * 64:(i + 1) * 64]
                        name_raw = entry_raw[:56].split(b"\x00", 1)[0].decode("ascii", errors="ignore").replace("\\", "/")
                        if not name_raw.lower().startswith("maps/") or not name_raw.lower().endswith(".bsp"):
                            continue
                        sub = name_raw[5:]
                        if "/" in sub:
                            continue
                        f_ofs, f_len = struct.unpack("<2i", entry_raw[56:64])
                        if f_ofs < 12 or f_len < 16 or f_ofs + f_len > st.st_size:
                            continue
                        res = read_bsp_meta_from_fp(fp, f_ofs, f_len)
                        if res is None:
                            continue
                        title, flags = res
                        stem = sub[:-4].lower()
                        if map_name_safe(stem):
                            rows.append((stem, flags, pak_mt, f_len, f"{source_tag}:{mod_name}/{pak_path.name}", title))
            except OSError:
                continue
    return rows


def load_tsv_scan(tsv_path: Path, source_tag: str):
    rows = []
    with tsv_path.open("r", encoding="utf-8", errors="replace") as fp:
        for line in fp:
            line = line.rstrip("\r\n")
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) < 5:
                continue
            stem = parts[0].strip().lower()
            if not map_name_safe(stem):
                continue
            flags = int(parts[1])
            mt = valid_mtime(int(parts[2]))
            size = int(parts[3])
            src = f"{source_tag}:{parts[4]}"
            title = sanitize_title(parts[5] if len(parts) >= 6 else "")
            rows.append((stem, flags, mt, size, src, title))
    return rows


def load_legacy_header_plays(header_path: Path):
    plays = {}
    if not header_path.is_file():
        return plays
    txt = header_path.read_text(encoding="utf-8", errors="replace")
    # Support both old { "bsp", plays } and new { "bsp", "title", flags, plays, mtime }
    for m in re.finditer(r'\{\s*"([^"]+)"\s*,\s*(\d+)\s*\}', txt):
        bsp = m.group(1).strip().lower()
        if map_name_safe(bsp):
            plays[bsp] = max(plays.get(bsp, 0), int(m.group(2)))
    for m in re.finditer(r'\{\s*"([^"]+)"\s*,\s*"(?:\\.|[^"\\])*"\s*,\s*(\d+)u?\s*,\s*(\d+)u?\s*,\s*(\d+)u?\s*\}', txt):
        bsp = m.group(1).strip().lower()
        if map_name_safe(bsp):
            plays[bsp] = max(plays.get(bsp, 0), int(m.group(3)))
    return plays


def load_existing_csv(csv_path: Path):
    entries = {}
    if not csv_path.is_file():
        return entries
    with csv_path.open("r", encoding="utf-8", newline="") as fp:
        reader = csv.DictReader(fp)
        for row in reader:
            bsp = (row.get("bsp") or "").strip().lower()
            if not map_name_safe(bsp):
                continue
            entries[bsp] = {
                "flags": int(row.get("flags") or 0),
                "base_plays": int(row.get("base_plays") or 0),
                "base_mtime": valid_mtime(int(row.get("base_mtime") or 0)),
                "title": sanitize_title(row.get("title") or ""),
            }
    return entries


def c_escape(s: str) -> str:
    out = []
    for ch in s:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ord(ch) < 32 or ord(ch) >= 127:
            out.append(" ")
        else:
            out.append(ch)
    return "".join(out)


def write_csv(csv_path: Path, catalog: list):
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    with csv_path.open("w", encoding="utf-8", newline="\n") as fp:
        w = csv.writer(fp, lineterminator="\n")
        w.writerow(["bsp", "flags", "base_plays", "base_mtime", "title"])
        for row in catalog:
            w.writerow([row["bsp"], row["flags"], row["base_plays"], row["base_mtime"], row["title"]])


def write_header(header_path: Path, catalog: list):
    total_plays = sum(r["base_plays"] for r in catalog)
    with_titles = sum(1 for r in catalog if r["title"])
    with_mtimes = sum(1 for r in catalog if r["base_mtime"] > 0)
    lines = [
        "/*",
        " * kp_vote_baseline.h: Auto-generated, strictly read-only KPX map metadata catalog.",
        f" * Generated from tools/data/kpx_map_catalog.csv ({len(catalog)} unique maps,",
        f" * {with_titles} titles, {with_mtimes} canonical timestamps, {total_plays} demo baseline plays).",
        " * Sorted strictly in lowercase ASCII order for O(log N) binary search.",
        " * DO NOT mutate at runtime; live per-server play counts stay in <gamedir>/kpx_mapplays.dat.",
        " */",
        "#ifndef KP_VOTE_BASELINE_H",
        "#define KP_VOTE_BASELINE_H",
        "",
        "typedef struct",
        "{",
        "\tconst char\t\t*bsp;",
        "\tconst char\t\t*title;",
        "\tunsigned char\tflags;",
        "\tunsigned short\tbase_plays;",
        "\tunsigned int\tbase_mtime;",
        "} kp_vote_catalog_entry_t;",
        "",
        f"#define KP_VOTE_CATALOG_COUNT {len(catalog)}",
        "",
        "static const kp_vote_catalog_entry_t kp_vote_catalog[] = {",
    ]
    for r in catalog:
        bp = min(max(0, int(r["base_plays"])), 65535)
        fl = int(r["flags"]) & 0xFF
        mt = int(r["base_mtime"]) & 0xFFFFFFFF
        lines.append(
            f'\t{{ "{c_escape(r["bsp"])}", "{c_escape(r["title"])}", {fl}u, {bp}u, {mt}u }},'
        )
    lines.extend([
        "};",
        "",
        "#endif /* KP_VOTE_BASELINE_H */",
        "",
    ])
    header_path.write_text("\n".join(lines), encoding="utf-8", newline="\n")


def main():
    ap = argparse.ArgumentParser(description="Generate unified read-only KPX map metadata catalog.")
    ap.add_argument("--scan-dir", action="append", default=[], help="Local Kingpin install directory to scan")
    ap.add_argument("--scan-tsv", action="append", default=[], help="Pre-scanned TSV file (e.g. from VPS)")
    ap.add_argument("--legacy-header", type=Path, help="Existing kp_vote_baseline.h to preserve demo play counts")
    ap.add_argument("--existing-csv", type=Path, help="Existing CSV to merge/preserve play counts")
    ap.add_argument("--out-csv", type=Path, required=True, help="Output CSV path")
    ap.add_argument("--out-header", type=Path, required=True, help="Output C header path")
    args = ap.parse_args()

    existing = load_existing_csv(args.existing_csv) if args.existing_csv else {}
    legacy_plays = load_legacy_header_plays(args.legacy_header) if args.legacy_header else {}

    observations = defaultdict(list)
    for d in args.scan_dir:
        p = Path(d)
        rows = scan_kingpin_root(p, f"local({p.name})")
        print(f"Scanned local {p}: {len(rows)} BSP observations")
        for row in rows:
            observations[row[0]].append(row)

    for t in args.scan_tsv:
        p = Path(t)
        rows = load_tsv_scan(p, "vps")
        print(f"Loaded TSV {p}: {len(rows)} BSP observations")
        for row in rows:
            observations[row[0]].append(row)

    all_bsps = set(observations.keys()) | set(existing.keys()) | set(legacy_plays.keys())

    catalog = []
    vps_mtime_matches = 0
    vps_maps_total = 0
    vps_title_matches = 0

    for bsp in sorted(all_bsps):
        obs = observations.get(bsp, [])
        ex = existing.get(bsp)
        base_plays = max(legacy_plays.get(bsp, 0), ex["base_plays"] if ex else 0)

        # Canonical title: prefer VPS observations if present (since VPS hosts live servers),
        # choosing most common non-empty title; fall back to local / existing CSV.
        vps_obs = [o for o in obs if o[4].startswith("vps:")]
        nonempty_titles = Counter(o[5] for o in (vps_obs or obs) if o[5])
        if not nonempty_titles:
            nonempty_titles = Counter(o[5] for o in obs if o[5])
        if nonempty_titles:
            title = nonempty_titles.most_common(1)[0][0]
        elif ex:
            title = ex["title"]
        else:
            title = ""

        # Canonical flags: prefer flags from observations matching canonical title (or all obs)
        matching_obs = [o for o in (vps_obs or obs) if o[5] == title] or obs
        if matching_obs:
            flags = Counter(o[1] for o in matching_obs).most_common(1)[0][0]
        elif ex:
            flags = ex["flags"]
        else:
            flags = 0

        # Canonical earliest/stock mtime across all valid observations (and existing CSV)
        mtimes = [o[2] for o in obs if o[2] > 0]
        if ex and ex["base_mtime"] > 0:
            mtimes.append(ex["base_mtime"])
        base_mtime = min(mtimes) if mtimes else 0

        if vps_obs:
            vps_maps_total += 1
            if any(o[5] == title for o in vps_obs):
                vps_title_matches += 1
            if any(o[2] == base_mtime for o in vps_obs):
                vps_mtime_matches += 1

        catalog.append({
            "bsp": bsp,
            "flags": flags,
            "base_plays": base_plays,
            "base_mtime": base_mtime,
            "title": title,
        })

    write_csv(args.out_csv, catalog)
    write_header(args.out_header, catalog)

    with_titles = sum(1 for r in catalog if r["title"])
    with_mtimes = sum(1 for r in catalog if r["base_mtime"] > 0)
    with_plays = sum(1 for r in catalog if r["base_plays"] > 0)
    print(f"Catalog generated: {len(catalog)} unique maps ({with_titles} titled, {with_mtimes} dated, {with_plays} with demo plays)")
    if vps_maps_total:
        print(f"VPS match rates: title={vps_title_matches}/{vps_maps_total} ({100.0*vps_title_matches/vps_maps_total:.1f}%), mtime={vps_mtime_matches}/{vps_maps_total} ({100.0*vps_mtime_matches/vps_maps_total:.1f}%)")


if __name__ == "__main__":
    main()
