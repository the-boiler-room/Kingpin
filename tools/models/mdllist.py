"""Write the model list that the renderer's r_modeldigest command reads: one model name per line, for every .md2 / .mdx in
an install (loose files and the contents of .pak files). Read-only; standard library only. The output is a list of file
names from game data: keep it out of the repository.

Usage:
    python tools/models/mdllist.py GAMEDIR [--game NAME] > models.txt
    (in the game console)  r_modeldigest models.txt          -> <gamedir>/kpmodeldigest.txt

The engine loads a name through its search path, so only the names that exist for the running game directory are found.
--game NAME lists what is visible with "+set game NAME": the base directory (main) plus NAME. Without it, every game
directory is merged, and the names that do not exist for the running game show up as "NOT FOUND" in the log (run the
digest once per game directory, or use --game, to cover all of them). Names keep the case they have in the pak or on disk.
GAMEDIR is the install directory that holds main/, crash/ and so on.
"""
import argparse
import os
import struct
import sys

SKIP_DIRS = {"variants", "trace", "gamespy", "ereg", ".bench-backup"}      # as tools/models/mdlscan.py
EXTS = (".md2", ".mdx")


def pak_names(path):
    """Names in a .pak directory (the directory only: the file data is not read)."""
    with open(path, "rb") as f:
        head = f.read(12)
        if head[:4] != b"PACK":
            return
        dirofs, dirlen = struct.unpack_from("<ii", head, 4)
        f.seek(dirofs)
        d = f.read(dirlen)
    for i in range(dirlen // 64):
        name = struct.unpack_from("<56s", d, 64 * i)[0].split(b"\0", 1)[0].decode("latin-1")
        yield name


def dir_names(topdir):
    for dirpath, _, files in os.walk(topdir):
        for f in files:
            full = os.path.join(dirpath, f)
            if f.lower().endswith(".pak"):
                yield from pak_names(full)
            else:
                yield os.path.relpath(full, topdir).replace("\\", "/")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gamedir")
    ap.add_argument("--game", help="list only main + this game directory (what '+set game NAME' sees)")
    args = ap.parse_args()

    tops = sorted(t for t in os.listdir(args.gamedir)
                  if os.path.isdir(os.path.join(args.gamedir, t)) and t.lower() not in SKIP_DIRS)
    if args.game:
        want = {"main", args.game.lower()}
        tops = [t for t in tops if t.lower() in want]
    seen = {}
    for top in tops:
        for name in dir_names(os.path.join(args.gamedir, top)):
            if name.lower().endswith(EXTS):
                seen.setdefault(name.lower(), name)
    for key in sorted(seen):
        sys.stdout.write(seen[key] + "\n")
    sys.stderr.write("%d model names from %s\n" % (len(seen), ", ".join(tops)))


if __name__ == "__main__":
    main()
