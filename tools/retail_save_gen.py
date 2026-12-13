"""Self-contained SDK preparation, retail savegame offset binding, and link verification."""

import argparse
import collections
import json
from pathlib import Path
import re
import sys
import zipfile


ROOT = Path(__file__).resolve().parents[1]
COMPAT_DIR = ROOT / 'src/game_compat'
TARGETS_JSON = COMPAT_DIR / 'retail_save_targets.json'
RETENTION_JSON = COMPAT_DIR / 'retail_save_retention.json'
FLAME_HEADER = COMPAT_DIR / 'retail_flame_frames.h'

# The 54 public Kingpin 1.21 SDK C translation units (excluding NavLib).
SDK_UNITS = (
    'ai_bitch', 'ai_bum_sit', 'ai_dog', 'ai_punk', 'ai_runt', 'ai_shorty',
    'ai_skinny', 'ai_thug', 'ai_thug_sit', 'ai_whore', 'ep_all',
    'ep_crystalpalace', 'ep_log', 'ep_posionville', 'ep_radiocity',
    'ep_shipyards', 'ep_skidrow', 'ep_steeltown', 'ep_trainyard', 'g_ai',
    'g_ai_ents', 'g_ai_fight', 'g_ai_memory', 'g_cast', 'g_chase', 'g_cmds',
    'g_combat', 'g_fog', 'g_func', 'g_items', 'g_joe_misc', 'g_main',
    'g_misc', 'g_pawn', 'g_phys', 'g_save', 'g_spawn', 'g_svcmds',
    'g_target', 'g_teamplay', 'g_trigger', 'g_utils', 'g_weapon', 'm_bbox',
    'm_move', 'p_client', 'p_hud', 'p_view', 'p_weapon', 'q_shared',
    'vehicles', 'voice', 'voice_bitch', 'voice_punk',
)

RETAIL_SAVE_DATE = 'Sep  8 1999'
RETAIL_INIT_GAME = 0x2007db80
RETAIL_MMOVE_RELOC = 0x2013e410

# Under /O2, dead-code elimination removes unreachable statements after the early
# `return;` in SP_misc_explobox (g_misc.c), dropping the sole reference to barrel_delay
# and barrel_explode. Keep _barrel_explode linked via /INCLUDE: so all 1,050 retail
# save targets resolve under optimizing builds without modifying SDK source.
OPT_INCLUDE_ROOTS = ('_barrel_explode',)

DATE_PATTERN = re.compile(r'^(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec) [ 1-3][0-9] [0-9]{4}$')
MAP_LINE = re.compile(r'^\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{8,16})\s+(?:(f)\s+)?(\S+)\s*$')
ALLOWED_EXTS = {'.c', '.h', '.def', '.dsp'}


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def write_if_changed(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and path.read_bytes() == data:
        return False
    path.write_bytes(data)
    return True


def validate_date(marker):
    require(marker != RETAIL_SAVE_DATE, 'Own save date must differ from retail "Sep  8 1999"')
    require(DATE_PATTERN.fullmatch(marker) is not None,
            f'GAMEDATE must match "__DATE__" format (e.g. "Dec  6 2026"), got {marker!r}')
    return marker


def read_link_order():
    return list(SDK_UNITS)


def load_targets():
    data = json.loads(TARGETS_JSON.read_text(encoding='utf-8'))
    require(data.get('schema_version') == 1, 'Unsupported retail_save_targets.json schema')
    require(data.get('anchors') == {'9': hex(RETAIL_INIT_GAME), '10': hex(RETAIL_MMOVE_RELOC)},
            'Retail save anchor table differs')
    rows = data['targets']
    keys = [(r['kind'], r['retail_offset']) for r in rows]
    require(0 < len(rows) <= 65536 and keys == sorted(set(keys)),
            'Retail save targets must be nonempty, sorted, and unique')
    for row in rows:
        require(row['kind'] in (9, 10) and isinstance(row['retail_offset'], int)
                and -(2**31) <= row['retail_offset'] < 2**31 and row['retail_offset'] != 0
                and row['symbol'] and row['owner'].lower().endswith('.obj'),
                f'Invalid retail save target row: {row}')
    return data


def load_retention():
    data = json.loads(RETENTION_JSON.read_text(encoding='utf-8'))
    require(data.get('schema_version') == 1, 'Unsupported retail_save_retention.json schema')
    callbacks = data.get('callbacks', [])
    require(callbacks, 'Empty callback retention table')
    names = []
    for row in callbacks:
        names.append(row['symbol'])
        require(re.fullmatch(r'_[A-Za-z][A-Za-z0-9_]*', row['symbol']) is not None,
                f'Invalid retention symbol: {row["symbol"]}')
        require(re.fullmatch(r'_[A-Za-z][A-Za-z0-9_]*', row['link_root']) is not None,
                f'Invalid retention root: {row["link_root"]}')
        require(re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*\.obj', row['owner']) is not None,
                f'Invalid retention owner: {row["owner"]}')
    require(len(names) == len(set(names)), 'Duplicate callbacks in retail_save_retention.json')
    return data


def replace_once(text, old, new):
    count = text.count(old)
    require(count == 1, f'Expected 1 occurrence of SDK anchor, found {count}: {old[:72]!r}')
    return text.replace(old, new, 1)


def patch_g_save(raw_bytes, marker):
    text = raw_bytes.decode('latin-1').replace('\r\n', '\n')
    require(text.count('__DATE__') == 3,
            f'Expected 3 __DATE__ tokens in G_save.c, found {text.count("__DATE__")}')
    text = text.replace('__DATE__', f'"{marker}"')

    wfirst = text.index('void WriteField1 (')
    first = text.index('void ReadField (')
    last = text.index('void ReadGame (')
    before, write_blk, field, tail = text[:wfirst], text[wfirst:first], text[first:last], text[last:]

    write_blk = '#include "retail_save_reader.inc"\n\n' + write_blk
    write_blk = replace_once(
        write_blk,
        '\tcase F_FUNCTION:\n\t\tif (*(byte **)p == NULL)\n\t\t\tindex = 0;\n\t\telse\n\t\t\tindex = *(byte **)p - ((byte *)InitGame);\n\t\t*(int *)p = index;\n',
        '\tcase F_FUNCTION:\n\t\tif (*(byte **)p == NULL)\n\t\t\tindex = 0;\n\t\telse\n\t\t\tindex = *(byte **)p - ((byte *)InitGame);\n\t\t*(int *)p = kp_save_write_offset(F_FUNCTION, index);\n',
    )
    write_blk = replace_once(
        write_blk,
        '\tcase F_MMOVE:\n\t\tif (*(byte **)p == NULL)\n\t\t\tindex = 0;\n\t\telse\n\t\t\tindex = *(byte **)p - (byte *)&mmove_reloc;\n\t\t*(int *)p = index;\n',
        '\tcase F_MMOVE:\n\t\tif (*(byte **)p == NULL)\n\t\t\tindex = 0;\n\t\telse\n\t\t\tindex = *(byte **)p - (byte *)&mmove_reloc;\n\t\t*(int *)p = kp_save_write_offset(F_MMOVE, index);\n',
    )

    for kind in ('F_FUNCTION', 'F_MMOVE'):
        old = f'case {kind}:\n\t\tindex = *(int *)p;'
        field = replace_once(field, old, f'case {kind}:\n\t\tindex = kp_save_read_offset({kind}, *(int *)p);')

    field = replace_once(
        field,
        '\tfwrite (&temp, sizeof(temp), 1, f);\n',
        '\tfwrite (&temp, kp_write_retail_mode ? KP_SAVE_RETAIL_CLIENT_BYTES : sizeof(temp), 1, f);\n',
    )
    field = replace_once(
        field,
        f'\tmemset (str, 0, sizeof(str));\n\tstrcpy (str, "{marker}");\n\tfwrite (str, sizeof(str), 1, f);\n\n\tgame.autosaved = autosave;\n\tfwrite (&game, sizeof(game), 1, f);\n\tgame.autosaved = false;\n\n\tfor (i=0 ; i<game.maxclients ; i++)\n\t\tWriteClient (f, &game.clients[i]);\n\n\tfclose (f);',
        f'\tkp_write_retail_mode = kp_save_game_can_write_retail();\n\tmemset (str, 0, sizeof(str));\n\tstrcpy (str, kp_write_retail_mode ? "{RETAIL_SAVE_DATE}" : "{marker}");\n\tfwrite (str, sizeof(str), 1, f);\n\n\t{{\n\t\tgame_locals_t saved_game = game;\n\t\tsaved_game.autosaved = autosave;\n\t\tif (kp_write_retail_mode && saved_game.maxentities > 2048)\n\t\t\tsaved_game.maxentities = 2048;\n\t\tfwrite (&saved_game, sizeof(saved_game), 1, f);\n\t}}\n\tgame.autosaved = false;\n\n\tfor (i=0 ; i<game.maxclients ; i++)\n\t\tWriteClient (f, &game.clients[i]);\n\n\tkp_write_retail_mode = 0;\n\tfclose (f);',
    )

    game_end = tail.index('//==========================================================')
    game, tail = tail[:game_end], tail[game_end:]
    game = replace_once(game, '\tgi.FreeTags (TAG_GAME);\n', '\tkp_retail_mode = 0;\n')
    old_fread = '\tfread (str, sizeof(str), 1, f);'
    new_fread = (
        '\tif (!kp_save_game_preflight(f)) {\n'
        '\t\tfclose(f);\n'
        '\t\tgi.error("Unsupported save game header or record");\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tgi.FreeTags(TAG_GAME);\n' + old_fread
    )
    game = replace_once(game, old_fread, new_fread)
    date_check = f'if (strcmp (str, "{marker}"))'
    game = replace_once(game, date_check, f'if (strcmp (str, "{marker}") && strcmp(str, "{RETAIL_SAVE_DATE}"))')
    game = replace_once(
        game,
        '\tfread (&game, sizeof(game), 1, f);\n',
        '\t{\n'
        '\t\tint kp_prev_maxentities = game.maxentities;\n'
        '\t\tfread (&game, sizeof(game), 1, f);\n'
        '\t\tif (kp_retail_mode && kp_prev_maxentities > game.maxentities)\n'
        '\t\t{\n'
        '\t\t\tgame.maxentities = kp_prev_maxentities;\n'
        '\t\t\tglobals.max_edicts = kp_prev_maxentities;\n'
        '\t\t}\n'
        '\t}\n',
    )

    start = tail.index('void ReadLevel (')
    between, level = tail[:start], tail[start:]
    between = replace_once(
        between,
        '\t// write out a function pointer for checking\n\tbase = (void *)InitGame;\n\tfwrite (&base, sizeof(base), 1, f);\n',
        '\tkp_write_retail_mode = kp_save_level_can_write_retail();\n\t// write out a function pointer for checking\n\tbase = kp_write_retail_mode ? (void *)KP_RETAIL_SAVE_INIT : (void *)InitGame;\n\tfwrite (&base, sizeof(base), 1, f);\n',
    )
    between = replace_once(
        between,
        '\tfclose (f);\n\n// BEGIN:\tXatrix/Ridah/Navigator/18-apr-1998\n\t// restore the nav data\n',
        '\tkp_write_retail_mode = 0;\n\tfclose (f);\n\n// BEGIN:\tXatrix/Ridah/Navigator/18-apr-1998\n\t// restore the nav data\n',
    )

    anchor = '\t// free any dynamic memory allocated by loading the level'
    level = replace_once(
        level,
        anchor,
        '\tif (!kp_save_level_preflight(f)) {\n'
        '\t\tfclose(f);\n'
        '\t\tgi.error("Unsupported save level header or record");\n'
        '\t\treturn;\n'
        '\t}\n\n' + anchor,
    )
    level = replace_once(
        level,
        'if (base != (void *)InitGame)',
        'if (base != (void *)InitGame && !(kp_retail_mode && base == (void *)KP_RETAIL_SAVE_INIT))',
    )
    return (before + write_blk + field + game + between + level).encode('latin-1')


def patch_p_weapon(raw_bytes):
    require(FLAME_HEADER.is_file(), f'Missing flame header: {FLAME_HEADER}')
    text = raw_bytes.decode('latin-1').replace('\r\n', '\n')
    start = 'void Weapon_FlameThrower (edict_t *ent)\n{'
    old = '\tstatic int\tfire_frames[]\t= {6, 7, 8, 9, 10, 11, 12, 13};'
    require(text.count(start) == 1, 'P_WEAPON.C flamethrower function anchor differs')
    at = text.index(start)
    end = text.index('\n}', at) + 2
    body = text[at:end]
    require(
        body.count(old) == 1
        and body.count('Weapon_Generic (ent, 5, 13, 25, 31, pause_frames, fire_frames, FlameThrower_Fire);') == 1,
        'P_WEAPON.C flamethrower fire_frames anchor differs',
    )
    body = body.replace(old, '\tstatic int\tfire_frames[]\t= KP_RETAIL_FLAME_FIRE_FRAMES;', 1)
    return (text[:at] + '#include "retail_flame_frames.h"\n' + body + text[end:]).encode('latin-1')


def format_map_header(marker, bindings):
    validate_date(marker)
    require(bindings, 'Bindings table cannot be empty')
    keys = [(k, o) for k, o, _ in bindings]
    require(keys == sorted(set(keys)), 'Bindings must be sorted and unique')
    for kind, retail_ofs, cur_ofs in bindings:
        require(kind in (9, 10), f'Invalid binding kind: {kind}')
        require(-(2**31) <= retail_ofs < 2**31 and retail_ofs != 0, f'Invalid retail offset: {retail_ofs}')
        require(-(2**31) <= cur_ofs < 2**31 and cur_ofs != 0, f'Invalid current offset: {cur_ofs}')
    lines = [
        '/* Generated final-link metadata; not executable payload. */',
        f'#define KP_RETAIL_SAVE_INIT {RETAIL_INIT_GAME:#x}UL',
        f'#define KP_OWN_SAVE_DATE "{marker}"',
        'static const kp_save_binding kp_retail_bindings[] = {',
        *[f'    {{{kind}, {retail_ofs}, {cur_ofs}}},' for kind, retail_ofs, cur_ofs in bindings],
        '};',
        '',
    ]
    return '\n'.join(lines).encode('ascii')


def stage_sdk_from_zip(zip_path, sdk_out):
    zip_path = Path(zip_path)
    require(zip_path.is_file(), f'SDKZIP does not exist: {zip_path}')
    staged = {}
    with zipfile.ZipFile(zip_path) as zf:
        names = zf.namelist()
        markers = [n for n in names if n.lower().endswith('/gamesrc/game.def') or n.lower() == 'gamesrc/game.def']
        if not markers:
            markers = [n for n in names if n.lower() == 'game.def']
        require(len(markers) == 1, f'Could not uniquely locate gamesrc/GAME.DEF in {zip_path}')
        prefix = markers[0].rsplit('/', 1)[0] + '/' if '/' in markers[0] else ''
        for member in names:
            if not member.startswith(prefix) or member.endswith('/'):
                continue
            rel = member[len(prefix):]
            if '/' in rel:
                continue
            ext = Path(rel).suffix.lower()
            if ext not in ALLOWED_EXTS:
                continue
            low = rel.lower()
            require(low not in staged, f'Colliding SDK filenames: {rel}')
            staged[low] = zf.read(member)
    sdk_out.mkdir(parents=True, exist_ok=True)
    for name, data in staged.items():
        write_if_changed(sdk_out / name, data)
    return staged


def stage_sdk_from_dir(sdk_dir, sdk_out):
    sdk_dir = Path(sdk_dir)
    require(sdk_dir.is_dir(), f'SDKDIR does not exist: {sdk_dir}')
    candidate = sdk_dir / 'gamesrc'
    src_dir = candidate if candidate.is_dir() else sdk_dir
    staged = {}
    for entry in src_dir.iterdir():
        if not entry.is_file() or entry.suffix.lower() not in ALLOWED_EXTS:
            continue
        low = entry.name.lower()
        require(low not in staged, f'Colliding SDK filenames: {entry.name}')
        staged[low] = entry.read_bytes()
    require('game.def' in staged, f'No GAME.DEF found under {src_dir}')
    if sdk_out.resolve() != src_dir.resolve():
        sdk_out.mkdir(parents=True, exist_ok=True)
        for name, data in staged.items():
            write_if_changed(sdk_out / name, data)
    return staged


def cmd_prepare(args):
    marker = validate_date(args.date)
    out = Path(args.out)
    sdk_out = out / 'sdk'
    gen_dir = out / 'gen'
    seed_dir = out / 'gen-seed'
    final_dir = out / 'gen-final'
    for d in (out, sdk_out, gen_dir, seed_dir, final_dir):
        d.mkdir(parents=True, exist_ok=True)

    if args.sdk_zip:
        staged = stage_sdk_from_zip(args.sdk_zip, sdk_out)
    else:
        staged = stage_sdk_from_dir(args.sdk_dir, sdk_out)

    stems = read_link_order()
    missing = [s for s in stems if f'{s}.c' not in staged]
    require(not missing, f'Missing SDK source files required by game/link_order.txt: {missing}')

    write_if_changed(gen_dir / 'g_save.c', patch_g_save(staged['g_save.c'], marker))
    write_if_changed(gen_dir / 'p_weapon.c', patch_p_weapon(staged['p_weapon.c']))

    target_rows = load_targets()['targets']
    seed_bindings = [(r['kind'], r['retail_offset'], r['retail_offset']) for r in target_rows]
    write_if_changed(seed_dir / 'retail_save_map.h', format_map_header(marker, seed_bindings))

    retention = load_retention()
    roots = sorted({row['link_root'] for row in retention['callbacks']} | set(OPT_INCLUDE_ROOTS))
    rsp_bytes = ''.join(f'/INCLUDE:{name}\n' for name in roots).encode('ascii')
    write_if_changed(gen_dir / 'retention.rsp', rsp_bytes)

    print(f'retail_save_gen prepare: {len(stems)} units staged in {sdk_out}, '
          f'{len(target_rows)} seed targets, {len(roots)} retention roots')


def parse_map(map_path):
    entries = collections.defaultdict(list)
    for line in Path(map_path).read_text(encoding='latin-1', errors='replace').splitlines():
        m = MAP_LINE.match(line)
        if not m:
            continue
        sym, addr_hex, func_flag, raw_owner = m.groups()
        owner_name = raw_owner.rsplit(':', 1)[-1].casefold()
        entries[int(addr_hex, 16)].append({
            'symbol': sym,
            'function': bool(func_flag),
            'owner': owner_name,
        })
    return entries


def compute_bindings_and_check(map_path, dll_path):
    import pefile

    require(Path(map_path).is_file(), f'Missing map file: {map_path}')
    require(Path(dll_path).is_file(), f'Missing DLL file: {dll_path}')
    entries = parse_map(map_path)
    targets_data = load_targets()
    retention_data = load_retention()

    def resolve(symbol, owner=None, kind=None):
        want_owner = owner.casefold() if owner else None
        matches = [
            addr for addr, rows in entries.items()
            if any(
                r['symbol'] == symbol
                and (want_owner is None or r['owner'] == want_owner)
                and (kind is None or r['function'] == (kind == 9))
                for r in rows
            )
        ]
        require(len(matches) == 1,
                f'Symbol {symbol} (owner={owner}, kind={kind}) resolved to {len(matches)} addresses: {[hex(a) for a in matches]}')
        return matches[0]

    bases = {
        9: resolve('_InitGame', kind=9),
        10: resolve('_mmove_reloc', kind=10),
    }
    require(bases[9] != RETAIL_INIT_GAME, 'Current _InitGame VA matches retail anchor unexpectedly')

    bindings = []
    with pefile.PE(str(dll_path)) as pe:
        require(pe.FILE_HEADER.Machine == 0x14c, f'Expected x86 PE image (0x14c), got {pe.FILE_HEADER.Machine:#x}')
        image_base = pe.OPTIONAL_HEADER.ImageBase

        for row in targets_data['targets']:
            kind = row['kind']
            addr = resolve(row['symbol'], row['owner'], kind)
            rva = addr - image_base
            sec = pe.get_section_by_rva(rva)
            require(sec is not None, f'No PE section at RVA {rva:#x} for {row["symbol"]}')
            is_exec = bool(sec.Characteristics & 0x20000000)
            require(is_exec == (kind == 9),
                    f'Section executable bit ({is_exec}) disagrees with kind {kind} for {row["symbol"]}')
            offset = addr - bases[kind]
            require(-(2**31) <= offset < 2**31 and offset != 0,
                    f'Invalid computed offset {offset} for {row["symbol"]}')
            bindings.append((kind, row['retail_offset'], offset))

        retained_count = 0
        for row in retention_data['callbacks']:
            addr = resolve(row['symbol'], row['owner'], 9)
            rva = addr - image_base
            sec = pe.get_section_by_rva(rva)
            require(sec is not None and bool(sec.Characteristics & 0x20000000),
                    f'Retained callback {row["symbol"]} is not in an executable PE section')
            retained_count += 1

    return bindings, retained_count, bases


def cmd_bind(args):
    marker = validate_date(args.date)
    bindings, retained_count, bases = compute_bindings_and_check(args.map, args.dll)
    header_bytes = format_map_header(marker, bindings)
    write_if_changed(args.out, header_bytes)
    print(f'retail_save_gen bind: {len(bindings)} targets, {retained_count} retained callbacks, '
          f'InitGame={bases[9]:#x}, mmove_reloc={bases[10]:#x}')


def cmd_verify(args):
    marker = validate_date(args.date)
    header_path = Path(args.header)
    require(header_path.is_file(), f'Missing generated header: {header_path}')
    bindings, retained_count, _ = compute_bindings_and_check(args.map, args.dll)
    expected_bytes = format_map_header(marker, bindings)
    actual_bytes = header_path.read_bytes()
    if actual_bytes != expected_bytes:
        exp_lines = expected_bytes.decode('ascii').splitlines()
        act_lines = actual_bytes.decode('ascii').splitlines()
        diffs = [f'  line {i+1}: seed={a!r} vs final={e!r}'
                 for i, (a, e) in enumerate(zip(act_lines, exp_lines)) if a != e][:10]
        raise RuntimeError('Retail save bindings shifted between seed and final link:\n' + '\n'.join(diffs))
    print(f'retail_save_gen verify: PASS ({len(bindings)} targets stable, {retained_count} retained callbacks verified)')


def main(argv=None):
    parser = argparse.ArgumentParser(description='SDK prep, retail save binding generation, and link verification.')
    sub = parser.add_subparsers(dest='cmd', required=True)

    p_prep = sub.add_parser('prepare', help='Stage SDK, patch G_save/P_weapon, emit seed map and retention rsp')
    src_grp = p_prep.add_mutually_exclusive_group(required=True)
    src_grp.add_argument('--sdk-dir', help='External Kingpin 1.21 SDK root or gamesrc directory')
    src_grp.add_argument('--sdk-zip', help='External Kingpin 1.21 SDK archive')
    p_prep.add_argument('--out', required=True, help='Build directory (e.g. build-opt/game)')
    p_prep.add_argument('--date', default='Dec  6 2026', help='Own __DATE__ string differing from Sep  8 1999')
    p_prep.set_defaults(func=cmd_prepare)

    p_bind = sub.add_parser('bind', help='Resolve linked offsets from seed map/dll and write retail_save_map.h')
    p_bind.add_argument('--map', required=True, help='Seed gamex86_seed.map')
    p_bind.add_argument('--dll', required=True, help='Seed gamex86_seed.dll')
    p_bind.add_argument('--out', required=True, help='Output header path (.../gen-final/retail_save_map.h)')
    p_bind.add_argument('--date', default='Dec  6 2026', help='Own __DATE__ string')
    p_bind.set_defaults(func=cmd_bind)

    p_ver = sub.add_parser('verify', help='Verify final map/dll reproduces retail_save_map.h identically')
    p_ver.add_argument('--map', required=True, help='Final gamex86.map')
    p_ver.add_argument('--dll', required=True, help='Final gamex86.dll')
    p_ver.add_argument('--header', required=True, help='Generated retail_save_map.h to verify')
    p_ver.add_argument('--date', default='Dec  6 2026', help='Own __DATE__ string')
    p_ver.set_defaults(func=cmd_verify)

    args = parser.parse_args(argv)
    args.func(args)


if __name__ == '__main__':
    try:
        main()
    except Exception as exc:
        print(f'retail_save_gen error: {exc}', file=sys.stderr)
        sys.exit(1)
