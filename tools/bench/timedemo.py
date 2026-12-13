"""Timedemo benchmark for a Kingpin install: `+timedemo 1 +map poison.dm2` (any demo with --demo), reads the fps line from main/qconsole.log.

Usage (standard library only):
    python tools/bench/timedemo.py --game D:\\Games\\Kingpin-recon --exe EXE --ref REF_GL.DLL [--runs 3] [--label NAME]

The given kingpin.exe and ref_gl.dll are copied into the install for the run and the install's own files are put
back afterwards (wsock32.dll included: it is moved aside, because the community patch refuses a non-retail renderer
and would change the timing anyway). The game needs `logfile` set (autoexec.cfg: `logfile 3`); the log is rewritten on
each launch. The game is killed once the result line appears, so config.cfg is not rewritten.
"""
import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time

FPS_RE = re.compile(r"(\d+) frames, ([\d.]+) seconds: ([\d.]+) fps")
SWAPPED = ("kingpin.exe", "ref_gl.dll", "wsock32.dll")
GAMEDIR = "main"		# --gamedir: the game directory the run uses; its log and r_shot files are read from there


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


REFRESH_RE = re.compile(r"([\d.]+) seconds \(([\d.]+) fps\)")
DONE = "KPBENCH_DONE"
PROFILE_RE = re.compile(r"r_profile: \d+ frames, ([\d.]+) ms/frame")
IDLE_SKIP = 2		# reports while the map settles
IDLE_REPORTS = 10	# reports averaged (1000 frames each)
BENCH_CFG = "kpbench.cfg"
SPIN_CFG = "kpspin.cfg"
USER_CFG = "kpuser.cfg"


def write_refresh_cfg(game, loops):
    """Waits about 3000 frames (aliases expand lazily, so the command buffer stays small), prints the view position,
    then runs `timerefresh` `loops` times (128 frames each, a full turn) and echoes DONE."""
    lines = [
        'alias kpw10 "wait;wait;wait;wait;wait;wait;wait;wait;wait;wait"',
        'alias kpw100 "kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10;kpw10"',
        'alias kpw1000 "kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100;kpw100"',
        "kpw1000", "kpw1000", "kpw1000", "viewpos",
    ] + ["timerefresh"] * loops + ["echo " + DONE]
    with open(os.path.join(game, "main", BENCH_CFG), "w") as f:
        f.write("\n".join(lines) + "\n")


def run_once(game, timeout, extra, demo, bmap, loops, spin, usercfg=None):
    log = os.path.join(game, GAMEDIR, "qconsole.log")
    if GAMEDIR != "main":
        extra = ["+set", "game", GAMEDIR] + extra
    if os.path.exists(log):
        os.remove(log)
    exe = os.path.join(game, "kingpin.exe")
    idle = bmap and loops == 0 and not usercfg
    if usercfg:
        # --cfg: load the map, exec the given config (copied in as USER_CFG); done when it echoes KPBENCH_DONE
        args = [exe, "+set", "logfile", "2", "+map", bmap, "+exec", USER_CFG] + extra
    elif idle:
        # live map, nobody moving; r_profile (optimised ref_gl only) reports the mean frame time every 1000 frames.
        # NOT timedemo 1: it also makes the local server run a game frame every engine frame instead of at 10 Hz
        # (sv_main.c SV_Frame), which multiplies every effect the game spawns. cl_maxfps 1000 lifts the client
        # throttle; the engine's millisecond wait still caps this mode at 1000 fps.
        args = [exe, "+set", "logfile", "2", "+set", "cl_maxfps", "1000", "+set", "r_profile", "1", "+map", bmap]
        if spin:
            args += ["+exec", SPIN_CFG]
        args += extra
    elif bmap:
        args = [exe, "+set", "logfile", "2", "+map", bmap, "+exec", BENCH_CFG] + extra
    else:
        args = [exe, "+set", "logfile", "2", "+timedemo", "1", "+map", demo] + extra
    proc = subprocess.Popen(args, cwd=game)
    deadline = time.time() + timeout
    try:
        while time.time() < deadline:
            if proc.poll() is not None:
                break
            if os.path.exists(log):
                with open(log, "r", errors="replace") as f:
                    text = f.read()
                if usercfg:
                    if DONE in text:
                        return {"frames": 0, "seconds": 1.0, "fps": 0.0}
                elif idle:
                    ms = [float(m.group(1)) for m in PROFILE_RE.finditer(text)]
                    if len(ms) >= IDLE_SKIP + IDLE_REPORTS:
                        ms = ms[IDLE_SKIP:IDLE_SKIP + IDLE_REPORTS]
                        secs = sum(ms) / 1000.0 * 1000
                        return {"frames": 1000 * len(ms), "seconds": secs, "fps": 1000 * len(ms) / secs}
                elif bmap:
                    if DONE in text:
                        runs = [float(m.group(1)) for m in REFRESH_RE.finditer(text)]
                        if len(runs) != loops:
                            return None
                        secs = sum(runs)
                        return {"frames": 128 * loops, "seconds": secs, "fps": 128 * loops / secs}
                else:
                    m = FPS_RE.search(text)
                    if m:
                        return {"frames": int(m.group(1)), "seconds": float(m.group(2)), "fps": float(m.group(3))}
            time.sleep(0.5)
        return None
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def restore(game, backup):
    """Puts the install's own files back from the backup directory and removes it."""
    for name in SWAPPED:
        dst = os.path.join(game, name)
        saved = os.path.join(backup, name)
        if os.path.exists(dst):
            os.remove(dst)
        if os.path.exists(saved):
            shutil.move(saved, dst)
    os.rmdir(backup)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--ref", required=True)
    ap.add_argument("--demo", default="poison.dm2", help="file in main/demos")
    ap.add_argument("--map", help="instead of a demo: load this map and run timerefresh --loops times")
    ap.add_argument("--cfg", help="with --map: exec this config after loading; it must end with 'echo KPBENCH_DONE'")
    ap.add_argument("--loops", type=int, default=20, help="timerefresh laps; 0 = idle mode (needs the optimised ref_gl)")
    ap.add_argument("--spin", type=float, default=90, help="idle mode: turn at this many degrees per second (0 = still)")
    ap.add_argument("--shots", default="", help='world frame numbers to capture with r_shot, e.g. "200 600 1000"')
    ap.add_argument("--shot-dir", help="move the kpshot_N.tga files of the last run here")
    ap.add_argument("--warmup", type=int, default=1, help="with --shots: launches run first and discarded")
    ap.add_argument("--gamedir", default="main", help="run with +set game NAME (a mod directory in the install); log and shots are read from it")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--timeout", type=float, default=300)
    ap.add_argument("--label", default="")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("extra", nargs="*", help="extra command line, e.g. +set gl_mode 3")
    a = ap.parse_args()
    global GAMEDIR
    GAMEDIR = a.gamedir

    game = os.path.abspath(a.game)
    backup = os.path.join(game, ".bench-backup")
    if os.path.exists(backup):
        # an interrupted run (the process killed, so its finally did not run): the backup holds the install's own files
        print(f"{backup} left by an interrupted run: restoring the install's files from it first", file=sys.stderr)
        restore(game, backup)
    os.makedirs(backup)
    try:
        for name in SWAPPED:
            src = os.path.join(game, name)
            if os.path.exists(src):
                shutil.move(src, os.path.join(backup, name))
        shutil.copy2(a.exe, os.path.join(game, "kingpin.exe"))
        shutil.copy2(a.ref, os.path.join(game, "ref_gl.dll"))
        if a.cfg:
            if not a.map:
                sys.exit("--cfg needs --map")
            shutil.copy2(a.cfg, os.path.join(game, "main", USER_CFG))
        elif a.map and a.loops:
            write_refresh_cfg(game, a.loops)
        if a.map and not a.loops and a.spin:
            with open(os.path.join(game, "main", SPIN_CFG), "w") as f:
                f.write("set cl_yawspeed %g\n+right\n" % a.spin)
        if a.shots:
            # Deterministic frames (measured 2026-11-30 on poison.dm2): r_sfx_gametime 1 (sprites age in demo time),
            # fixedtime 100 (client effects such as dynamic-light decay advance by game time, not by how long the
            # frame took), gl_shadows 1 (2 switches on the measured frame rate). Later settings in extra override.
            a.extra = ["+set", "r_sfx_gametime", "1", "+set", "fixedtime", "100", "+set", "gl_shadows", "1",
                       "+set", "r_shot", ",".join(a.shots.replace(",", " ").split())] + a.extra
            # The first launch after a pause renders some frames differently (driver warm-up); run it and throw it away.
            for _ in range(a.warmup):
                run_once(game, a.timeout, a.extra, a.demo, a.map, a.loops, a.spin, a.cfg)
                for p in glob.glob(os.path.join(game, GAMEDIR, "kpshot_*.tga")):
                    os.remove(p)
        results = []
        for i in range(a.runs):
            r = run_once(game, a.timeout, a.extra, a.demo, a.map, a.loops, a.spin, a.cfg)
            if r is None:
                print(f"run {i + 1}: no result (timeout or exit)", file=sys.stderr)
            else:
                print(f"run {i + 1}: {r['frames']} frames, {r['seconds']:.1f} s, {r['fps']:.1f} fps", file=sys.stderr)
                results.append(r)
    finally:
        restore(game, backup)
        shots = glob.glob(os.path.join(game, GAMEDIR, "kpshot_*.tga"))
        if a.shot_dir:
            os.makedirs(a.shot_dir, exist_ok=True)
            for p in shots:
                shutil.move(p, os.path.join(a.shot_dir, os.path.basename(p)))
        else:
            for p in shots:
                os.remove(p)
        for name in (BENCH_CFG, SPIN_CFG, USER_CFG):
            cfg = os.path.join(game, "main", name)
            if os.path.exists(cfg):
                os.remove(cfg)

    fps = sorted(r["fps"] for r in results)
    summary = {
        "label": a.label,
        "exe_sha256": sha256(a.exe),
        "ref_sha256": sha256(a.ref),
        "runs": results,
        "median_fps": fps[len(fps) // 2] if fps else None,
    }
    if a.json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"{a.label or os.path.basename(a.ref)}: median {summary['median_fps']} fps over {len(fps)} runs")
    return 0 if fps else 1


if __name__ == "__main__":
    sys.exit(main())
