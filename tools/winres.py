"""Extract and verify the original Kingpin 1.21 Windows PE resources."""

import argparse
import hashlib
from pathlib import Path
import struct
import sys

ORIGINAL_SHA256 = 'a2b2702049d27f7d61295033a38edc68c397aca3567625347ef4cac47659ca1c'
ORIGINAL_BYTES = 376832
RECORDS = ((3, 1, 1033), (5, 108, 1033), (6, 1, 1033), (14, 1, 1033))


def resource_payloads(image):
    """Read the four numeric resource leaves, including their language IDs."""
    result = {}
    for kind in getattr(getattr(image, 'DIRECTORY_ENTRY_RESOURCE', None), 'entries', ()):
        for item in kind.directory.entries:
            for lang in item.directory.entries:
                row = lang.data.struct
                data = image.get_data(row.OffsetToData, row.Size)
                key = (kind.id, item.id, lang.id)
                if (key in result or any(part.name is not None for part in (kind, item, lang))
                        or len(data) != row.Size):
                    raise RuntimeError('Unexpected or truncated PE resource')
                result[key] = data
    if tuple(sorted(result)) != RECORDS:
        raise RuntimeError('Expected the four original Kingpin 1.21 Windows resources')
    return result


def load_source_payloads(path, *, allow_any=False):
    import pefile

    path = Path(path)
    if not path.is_file():
        raise RuntimeError(f'Missing source executable: {path}')
    data = path.read_bytes()
    if not allow_any:
        if len(data) != ORIGINAL_BYTES:
            raise RuntimeError(f'Expected the ordinary Kingpin 1.21 engine ({ORIGINAL_BYTES} bytes), got {len(data)}')
        digest = hashlib.sha256(data).hexdigest()
        if digest != ORIGINAL_SHA256:
            raise RuntimeError(f'Original Windows resources require Kingpin 1.21 SHA-256 {ORIGINAL_SHA256}, got {digest}')
    with pefile.PE(data=data) as image:
        return resource_payloads(image)


def encode_res(payloads):
    """Encode numeric Windows .res headers and DWORD-aligned payloads."""
    def entry(kind, name, language, data):
        header = struct.pack('<IIHHHHIHHII', len(data), 32, 0xffff, kind,
                             0xffff, name, 0, 0, language, 0, 0)
        return header + data + bytes((-len(data)) % 4)

    return entry(0, 0, 0, b'') + b''.join(entry(*key, payloads[key]) for key in RECORDS)


def verify_target(source_exe, built_exe, *, allow_any=False):
    import pefile

    expected = load_source_payloads(source_exe, allow_any=allow_any)
    built_path = Path(built_exe)
    if not built_path.is_file():
        raise RuntimeError(f'Missing built executable: {built_path}')
    with pefile.PE(str(built_path)) as image:
        actual = resource_payloads(image)
    if actual != expected:
        raise RuntimeError('Built executable resource payloads differ from retail 1.21')
    sizes = ', '.join(f'{k}:{len(v)}B' for k, v in sorted(actual.items()))
    print(f'winres verify: PASS ({len(actual)} resources matched: {sizes})')


def main(argv=None):
    parser = argparse.ArgumentParser(description='Extract or verify Kingpin 1.21 Windows PE resources.')
    parser.add_argument('--exe', required=True, help='Path to original retail 1.21 kingpin.exe')
    parser.add_argument('--out', help='Output .res file path to write')
    parser.add_argument('--verify', help='Built kingpin.exe to verify against --exe')
    parser.add_argument('--allow-any', action='store_true', help='Skip exact retail 1.21 size/SHA-256 check')
    args = parser.parse_args(argv)

    if bool(args.out) == bool(args.verify):
        parser.error('Specify exactly one of --out or --verify')

    if args.out:
        payloads = load_source_payloads(args.exe, allow_any=args.allow_any)
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_bytes(encode_res(payloads))
        print(f'winres: wrote {out_path} ({len(payloads)} resources)')
    else:
        verify_target(args.exe, args.verify, allow_any=args.allow_any)


if __name__ == '__main__':
    try:
        main()
    except Exception as exc:
        print(f'winres error: {exc}', file=sys.stderr)
        sys.exit(1)
