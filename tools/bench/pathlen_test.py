"""pathlen_test.py KINGPIN.EXE: the long-path checks of the engine (design 18.7). Starts the dedicated server (`+set dedicated 1`, no game data needed:
the checks fail before any file is read) with a basedir / cddir / command line argument that is too long, and with a short one, and reads the
error box the engine shows. Expected: 123 characters of basedir -> "basedir is too long"; 123 of cddir -> "cddir is too long"; an argument of 143
characters -> "command line argument ... is too long" (retail replaced it by "" without a word); a short basedir -> no error (the process runs, the
test closes its console window). Take the game lock first if another job may be running the game. Windows only, standard library only.
Exit code 0: all four as expected.

pathlen_test.py KINGPIN.EXE --game INSTALL (design 22.8): the four cases above, then dedicated servers that really run (they need the game: INSTALL is
the Kingpin folder with main/). The long folders are directory junctions to INSTALL made under D:/kp_pathlen (removed afterwards), so nothing is
copied into the install (the server writes its save/current files there, as any server does):
  - basedir of 40 characters, the longest the game DLL's 64-byte file names take with map kpdm1 (SV_CheckGamePaths): `+map kpdm1` runs (the
    dedicated console shows the server initialisation and the game's spawn lines; the process is alive after the wait);
  - basedir of 41 characters: the map is refused with "basedir is too long for the game DLL" (the server stays up, no crash);
  - basedir of 109 characters (the reported crash: the parent build dies with an access violation in the game DLL's strcat): refused the same way;
  - a current folder of 150 characters (`_getcwd` fails), basedir = INSTALL: `+map kpdm1` runs."""
import ctypes, subprocess, sys, time, os
from ctypes import wintypes
u = ctypes.windll.user32
k = ctypes.windll.kernel32
k.SetErrorMode(0x8003)   # no WER dialog, no fault dialog: a crash ends the process with its exception code
WNDENUM = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

def windows_of(pid):
    out = []
    def cb(h, l):
        p = wintypes.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and u.IsWindowVisible(h):
            out.append(h)
        return True
    u.EnumWindows(WNDENUM(cb), 0)
    return out

def text(h):
    b = ctypes.create_unicode_buffer(600)
    u.GetWindowTextW(h, b, 600)
    return b.value

def run(exe, args, wait=15):
    p = subprocess.Popen([exe] + args, cwd=os.path.dirname(exe))
    t0 = time.time()
    msgs = []
    while time.time() - t0 < wait:
        rc = p.poll()
        if rc is not None:
            return rc, msgs
        for h in windows_of(p.pid):
            kids = []
            def ccb(c, l):
                kids.append(text(c)); return True
            u.EnumChildWindows(h, WNDENUM(ccb), 0)
            msgs.append((text(h), [x for x in kids if len(x) > 8]))
            u.PostMessageW(h, 0x10, 0, 0)
        time.sleep(0.5)
    p.kill()
    return "timeout", msgs



def expect(args, needle):
    rc, msgs = run(EXE, args, wait=8)
    text = " ".join(" ".join(m[1]) for m in msgs)
    ok = (needle in text) if needle else (rc == "timeout" or rc == 0 or any("console" in m[0].lower() or m[0].lower().endswith(".exe") for m in msgs)) and "too long" not in text
    print("%-4s %s -> exit %s, %s" % ("ok" if ok else "FAIL", " ".join(args[-2:]), hex(rc) if isinstance(rc, int) else rc, text[:140] or "(no error box)"))
    return ok


def console_text(pid):
    """the text of the console a process allocated (a dedicated server): attach to it and read its screen buffer"""
    k.FreeConsole()
    if not k.AttachConsole(pid):
        return ""
    try:
        h = k.CreateFileW("CONOUT$", 0xC0000000, 3, None, 3, 0, None)
        class INFO(ctypes.Structure):
            _fields_ = [("w", wintypes.SHORT), ("h", wintypes.SHORT), ("cx", wintypes.SHORT), ("cy", wintypes.SHORT), ("a", wintypes.WORD),
                        ("l", wintypes.SHORT), ("t", wintypes.SHORT), ("r", wintypes.SHORT), ("b", wintypes.SHORT), ("mx", wintypes.SHORT), ("my", wintypes.SHORT)]
        inf = INFO()
        if not k.GetConsoleScreenBufferInfo(h, ctypes.byref(inf)):
            k.CloseHandle(h)
            return ""
        n = inf.w * (inf.cy + 1)
        buf = ctypes.create_unicode_buffer(n + 1)
        got = wintypes.DWORD()
        k.ReadConsoleOutputCharacterW(h, buf, n, 0, ctypes.byref(got))
        k.CloseHandle(h)
        rows = [buf.value[i:i + inf.w].rstrip() for i in range(0, got.value, inf.w)]
        return "\n".join(r for r in rows if r)
    finally:
        k.FreeConsole()


def serve(args, cwd, needle_console, needle_box, wait=20):
    """a dedicated server that should run (needle_console in its console after `wait` s, still alive) or stop with an error box (needle_box)"""
    p = subprocess.Popen([EXE] + args, cwd=cwd, creationflags=0x10)   # CREATE_NEW_CONSOLE
    t0 = time.time()
    box = []
    con = ""
    while time.time() - t0 < wait:
        if p.poll() is not None:
            break
        for h in windows_of(p.pid):
            cls = ctypes.create_unicode_buffer(64)
            u.GetClassNameW(h, cls, 64)
            if cls.value != "#32770":
                continue                # only message boxes: closing the server's console window would end it (CTRL_CLOSE)
            kids = []
            def ccb(c, l):
                kids.append(text(c)); return True
            u.EnumChildWindows(h, WNDENUM(ccb), 0)
            box += [x for x in kids if len(x) > 8]
            u.PostMessageW(h, 0x10, 0, 0)
        time.sleep(1)
    alive = p.poll() is None
    if alive:
        con = console_text(p.pid) or con
        p.kill()
        p.wait()
    rc = p.returncode
    btxt = " ".join(box)
    if needle_box:
        ok = needle_box in btxt and not (isinstance(rc, int) and rc < 0 and rc != -9 and abs(rc) > 0xC0000000)
    else:
        ok = alive and all(n in con for n in needle_console) and not btxt
    tail = [l for l in con.splitlines() if l.strip()][-3:]
    print("%-4s dedicated, cwd %d chars, %s -> %s, exit %s; box: %s; console tail: %s" % ("ok" if ok else "FAIL", len(cwd), " ".join(args[1:4]),
          "running after %d s" % wait if alive else "stopped", hex(rc & 0xffffffff) if isinstance(rc, int) else rc, btxt[:120] or "-", " | ".join(tail)[:200]))
    return ok


def junction(path, target):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    r = subprocess.run(["cmd", "/c", "mklink", "/J", path.replace("/", "\\"), target], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("mklink /J failed: " + r.stdout + r.stderr)


EXE = os.path.abspath(sys.argv[1])
LONG = "D:/" + "/".join(["abcdefghij"] * 11)[:120]
good = [
    expect(["+set", "dedicated", "1", "+set", "basedir", LONG, "+quit"], "basedir is too long"),
    expect(["+set", "dedicated", "1", "+set", "cddir", LONG, "+set", "basedir", "D:/short", "+quit"], "cddir is too long"),
    expect(["+set", "dedicated", "1", "+set", "basedir", "D:/" + "x" * 140, "+quit"], "command line argument"),
    expect(["+set", "dedicated", "1", "+set", "basedir", "D:/kp_pathlen_test_short", "+quit"], None),
]
if "--game" in sys.argv:
    GAME = os.path.abspath(sys.argv[sys.argv.index("--game") + 1])
    ROOT = "D:/kp_pathlen"
    if os.path.exists(ROOT):
        raise SystemExit(ROOT + " exists: remove it first")
    def deep(n):
        # a folder name of exactly n characters under ROOT: ROOT/aaaa.../bbbb... (components of at most 50 characters)
        s = ROOT
        c = 0
        while len(s) < n:
            part = chr(ord("a") + c) * min(50, n - len(s) - 1)
            s += "/" + part
            c += 1
        assert len(s) == n, (len(s), n)
        return s
    try:
        made = []
        j40, j41, j109, j150 = deep(40), deep(41), deep(109), deep(150)
        for jp in (j40, j41, j109, j150):
            junction(jp, GAME)
            made.append(jp)
        RUNS = ["Server Initialization", "teams with"]          # the map was spawned by the game DLL (G_FindTeams)
        REFUSED = ["basedir is too long for the game DLL"]
        def ded(base):
            return ["+set", "dedicated", "1", "+set", "basedir", base, "+set", "deathmatch", "1", "+map", "kpdm1"]
        good += [
            serve(ded(j40), os.path.dirname(EXE), RUNS, None),
            serve(ded(j41), os.path.dirname(EXE), REFUSED, None),
            serve(ded(j109), os.path.dirname(EXE), REFUSED, None),
            serve(ded(GAME), j150, RUNS, None),
        ]
    finally:
        # junctions: rmdir removes the link, never the target's contents
        for jp in sorted(locals().get("made", []), key=len, reverse=True):
            if os.path.isdir(jp):
                subprocess.run(["cmd", "/c", "rmdir", jp.replace("/", "\\")], capture_output=True)
        for root, dirs, files in os.walk(ROOT, topdown=False):
            for d in dirs:
                q = os.path.join(root, d)
                if os.path.isdir(q) and not os.path.islink(q) and not os.listdir(q):
                    os.rmdir(q)
        if os.path.isdir(ROOT) and not os.listdir(ROOT):
            os.rmdir(ROOT)
sys.exit(0 if all(good) else 1)
