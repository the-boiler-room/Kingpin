"""Runtime regression cases of design 22.9 (standard library only): the faults found after the PBR merge, each played in the game
and judged from an r_framecap capture (gl_prof.c, design 22.9.1).

Usage:
    python tools/bench/runtime_regress.py --game D:\\Games\\Kingpin-recon --exe EXE --ref REF_GL.DLL [--out DIR] [--cases view,view60,view120,load,pickup]

Cases (each a separate launch with the install's own config.cfg):
  view    KPDM1, turning and walking at the uncapped frame rate (cl_async 1, r_maxfps 0): 8000 frames logged; FAIL when the view angle
          jumps more than 10 degrees from one frame to the next (22.9.2: frames that looked along yaw 0 between commands).
  view60  the same with gl_swapinterval 1 and cl_maxfps 60 (vertical sync on, 60 commands a second): 600 frames.
  view120 the same with r_maxfps 120 (a typical setting): 1200 frames.
  load    the map started from the menu (map kpdm1 with the console up), 32 frames 120 ms apart through the load; FAIL when a frame
          drawn without the world has fewer than 1000 colours in its upper half (a sample of every 7th pixel; the console picture has tens
          of thousands): the flat grey loading screen of 22.9.3 (a model program and texture unit 1 left bound by the load).
  pickup  KPDM1 with cheats: give tommygun, then use tommygun, 600 frames logged around each; FAIL when a frame takes longer than 50 ms (22.9.4: the
          glTF hands loaded at the first pickup). Needs glTF replacements in main/models/weapons/v_tomgun (else SKIP).

The given kingpin.exe and ref_gl.dll are copied in for the run (wsock32.dll is moved aside) and the install's files are put back; the
test config and the capture folders are removed from the install (the captures are moved to --out). The game is killed when the
config echoes its end marker, so config.cfg is not rewritten. Exit status 1 when a case fails.
"""
import argparse
import glob
import os
import shutil
import struct
import subprocess
import sys
import time

SWAPPED = ("kingpin.exe", "ref_gl.dll", "wsock32.dll")
CFG = "kpregress.cfg"
DONE = "KPREGRESS_DONE"
WAITS = ('alias kpw10 "wait;wait;wait;wait;wait;wait;wait;wait;wait;wait"\n'
         'alias kpw100 "kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10"\n'
         'alias kpw1000 "kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100"\n')

CASES = {
    # cvars go in the config, not on the command line: config.cfg runs after the command line's +set and would override them
    "view": {"map": "kpdm1", "extra": ["+set", "deathmatch", "1"],
             "cfg": "r_maxfps 0\ngl_swapinterval 0\nkpw1000\nkpw1000\nkpw1000\nr_framecap_pics -1\n+right\n+forward\nkpw100\nr_framecap 8000\n"
                    + "kpw1000\n" * 9 + "-forward\n-right\n"},
    "view60": {"map": "kpdm1", "extra": ["+set", "deathmatch", "1"],
               "cfg": "gl_swapinterval 1\ncl_maxfps 60\nkpw100\nkpw100\nkpw100\nr_framecap_pics -1\n+right\n+forward\nkpw10\nr_framecap 600\n"
                      + "kpw1000\nkpw1000\nkpw100\n" + "-forward\n-right\n"},		# a frame that sends a command also runs the waits
    "view120": {"map": "kpdm1", "extra": ["+set", "deathmatch", "1"],
                "cfg": "r_maxfps 120\ngl_swapinterval 0\nkpw100\nkpw100\nkpw100\nr_framecap_pics -1\n+right\n+forward\nkpw10\nr_framecap 1200\n"
                       + "kpw1000\nkpw1000\nkpw1000\n" + "-forward\n-right\n"},
    "load": {"map": None, "extra": [],
             "cfg": "kpw1000\nr_framecap_gap 120\nr_framecap_pics 1\nr_framecap 32\nset deathmatch 1\nmap kpdm1\n" + "kpw1000\n" * 3},
    "pickup": {"map": "kpdm1", "extra": ["+set", "deathmatch", "1", "+set", "cheats", "1"],
               # two captures of 600 frames, one around each command: they finish at any frame rate (r_maxfps 120 included)
               "cfg": "kpw1000\nkpw1000\nkpw1000\nr_framecap_pics -1\nr_framecap 600\nkpw10\ngive tommygun\nkpw1000\nkpw1000\n"
                      "r_framecap 600\nkpw10\nuse tommygun\nkpw1000\nkpw1000\n"},
}


def read_log(path):
    rows = []
    for line in open(path):
        if line.startswith("#"):
            continue
        f = line.split()
        rows.append({"n": int(f[0]), "dt": float(f[1]), "time": float(f[2]), "ang": [float(x) for x in f[4].split(",")], "ents": int(f[5])})
    return rows


def read_tga(path):
    d = open(path, "rb").read()
    w, h = struct.unpack_from("<HH", d, 12)
    return w, h, d[18 + d[0]:]


def judge_view(rows):
    worst, jumps = 0.0, 0
    for a, b in zip(rows, rows[1:]):
        step = max(abs(((b["ang"][k] - a["ang"][k] + 180) % 360) - 180) for k in range(3))
        worst = max(worst, step)
        jumps += step > 10
    ok = len(rows) > 100 and jumps == 0
    return ok, "%d frames, %d angle jumps over 10 degrees, largest step %.2f" % (len(rows), jumps, worst)


def judge_load(rundir):
    rows = read_log(os.path.join(rundir, "framecap.log"))
    bad, loading = [], 0
    for r in rows:
        if r["ents"] or r["time"] > 0:
            continue			# a world frame
        loading += 1
        w, h, px = read_tga(os.path.join(rundir, "cap_%03d.tga" % r["n"]))
        # rows are bottom-up: the upper half of the screen (the console while loading) is the second half of the data. The console
        # background is a picture (tens of thousands of colours in a sample); the faulty frames were flat colour with a few glyph blocks.
        top = px[len(px) // 2:]
        colours = set(top[i:i + 3] for i in range(0, len(top) - 2, 3 * 7))		# every 7th pixel
        if len(colours) < 1000:
            bad.append("frame %d: %d colours in the upper half" % (r["n"], len(colours)))
    ok = loading > 0 and not bad
    return ok, "%d frames without the world, %d flat%s" % (loading, len(bad), (": " + "; ".join(bad)) if bad else "")


def judge_pickup(logs):
    dts, n = [], 0
    for k, rows in enumerate(logs):
        n += len(rows)
        dts += [(r["dt"], "%d:%d" % (k, r["n"])) for r in rows[1:]]
    dts.sort()
    worst = dts[-1] if dts else (0, "-")
    ok = len(logs) == 2 and n > 1000 and worst[0] <= 50000
    return ok, "%d captures, %d frames, largest frame %.2f ms (capture:frame %s), median %.2f ms" % (len(logs), n, worst[0] / 1000, worst[1],
        dts[len(dts) // 2][0] / 1000 if dts else 0)


def restore(game, backup):
    for name in SWAPPED:
        dst, saved = os.path.join(game, name), os.path.join(backup, name)
        if os.path.exists(saved):
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(saved, dst)
    os.rmdir(backup)


def run_case(game, exe, ref, name, case, out, timeout):
    main = os.path.join(game, "main")
    log = os.path.join(main, "qconsole.log")
    cap = os.path.join(main, "framecap")
    if os.path.exists(cap):
        raise SystemExit("%s exists: an earlier capture is in the install; move it away first" % cap)
    saved_log = log + ".kpregress"
    if os.path.exists(log):
        shutil.copy2(log, saved_log)
        os.remove(log)
    with open(os.path.join(main, CFG), "w") as f:
        f.write(WAITS + case["cfg"] + "echo " + DONE + "\n")
    args = [os.path.join(game, "kingpin.exe"), "+set", "logfile", "2"] + case["extra"]
    if case["map"]:
        args += ["+map", case["map"]]
    args += ["+exec", CFG]
    proc = subprocess.Popen(args, cwd=game)
    t0, done = time.time(), False
    try:
        while time.time() - t0 < timeout and proc.poll() is None:
            time.sleep(0.5)
            if os.path.exists(log) and DONE in open(log, errors="replace").read():
                done = True
                break
        time.sleep(1.0)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.remove(os.path.join(main, CFG))
        dst = os.path.join(out, name)
        if os.path.exists(dst):
            shutil.rmtree(dst)
        os.makedirs(dst)
        if os.path.exists(log):
            shutil.move(log, os.path.join(dst, "qconsole.log"))
        if os.path.exists(saved_log):
            shutil.move(saved_log, log)
        if os.path.exists(cap):
            shutil.move(cap, os.path.join(dst, "framecap"))
    runs = sorted(glob.glob(os.path.join(out, name, "framecap", "*", "framecap.log")))
    if not done or not runs:
        return False, "no result (timeout, exit or no capture)"
    if name in ("view", "view60", "view120"):
        return judge_view(read_log(runs[-1]))
    if name == "load":
        return judge_load(os.path.dirname(runs[-1]))
    return judge_pickup([read_log(r) for r in runs])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--ref", required=True)
    ap.add_argument("--out", default="runtime_regress_out")
    ap.add_argument("--cases", default="view,view60,view120,load,pickup")
    ap.add_argument("--timeout", type=float, default=240)
    a = ap.parse_args()
    game, out = os.path.abspath(a.game), os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    backup = os.path.join(game, ".regress-backup")
    if os.path.exists(backup):
        print("%s left by an interrupted run: restoring the install's files from it first" % backup, file=sys.stderr)
        restore(game, backup)
    os.makedirs(backup)
    failed = 0
    try:
        for name in SWAPPED:
            if os.path.exists(os.path.join(game, name)):
                shutil.move(os.path.join(game, name), os.path.join(backup, name))
        shutil.copy2(a.exe, os.path.join(game, "kingpin.exe"))
        shutil.copy2(a.ref, os.path.join(game, "ref_gl.dll"))
        for name in a.cases.split(","):
            if name == "pickup" and not glob.glob(os.path.join(game, "main", "models", "weapons", "v_tomgun", "*.glb")):
                print("%-7s SKIP  no glTF replacement in main/models/weapons/v_tomgun" % name, flush=True)
                continue
            ok, msg = run_case(game, a.exe, a.ref, name, CASES[name], out, a.timeout)
            failed += not ok
            print("%-7s %s  %s" % (name, "PASS" if ok else "FAIL", msg), flush=True)
    finally:
        restore(game, backup)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
