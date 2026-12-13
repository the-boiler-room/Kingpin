"""Regression check: a demo plays in REAL TIME (no timedemo) with a private build. 2026-12-05: a "stall at the loading plaque" with `+map poison.dm2`
was reported for the 5c16ec2 pair; it was not the engine. The recording scripts waited for the developer line "model buffers:" in qconsole.log,
which since the logging framework (f6df9ac / 34da246) is a debug record that never reaches qconsole.log; they started recording after their
timeout, when poison.dm2 had ended and the game showed the console over the plaque. This check proves playback by the engine's own r_shot at a world
frame: the frame is rendered only if the demo runs.

    python tools/bench/demoplay.py --game "D:\\Games\\Kingpin-recon" --bin PRIVATE_DIR [--demo poison.dm2] [--frame 200] [--seconds 60] [--lock DIR] [-- +set ...]

PRIVATE_DIR holds kingpin.exe and ref_gl.dll; it is run in place with the install as working directory (the install's own binaries are never run,
moved or replaced). --lock: a lock directory to take (mkdir; waits, never breaks another's). Exit 0 = the frame was rendered, 1 = not within the time.
The shot (main/kpshot_N.tga) is removed afterwards only if this run made it; the process is killed only if this run started it."""
import argparse, os, subprocess, sys, time


def running():
    return "kingpin.exe" in subprocess.run(["tasklist"], capture_output=True, text=True).stdout.lower()


def main():
    argv = sys.argv[1:]
    extra = argv[argv.index("--") + 1:] if "--" in argv else []
    argv = argv[:argv.index("--")] if "--" in argv else argv
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True); ap.add_argument("--bin", required=True)
    ap.add_argument("--demo", default="poison.dm2"); ap.add_argument("--frame", type=int, default=200)
    ap.add_argument("--seconds", type=float, default=60); ap.add_argument("--lock")
    a = ap.parse_args(argv)
    exe = os.path.join(os.path.abspath(a.bin), "kingpin.exe")
    if os.path.normcase(os.path.dirname(exe)) == os.path.normcase(os.path.abspath(a.game)):
        sys.exit("--bin must be a private copy, not the install")
    shot = os.path.join(a.game, "main", "kpshot_%d.tga" % a.frame)
    if a.lock:
        while True:
            while running():
                time.sleep(10)
            try:
                os.mkdir(a.lock)
            except FileExistsError:
                time.sleep(10); continue
            break
    proc = None; ok = False
    try:
        if running():
            sys.exit("another kingpin.exe is running")
        if os.path.exists(shot):
            sys.exit("%s exists (not ours)" % shot)
        t0 = time.time()
        proc = subprocess.Popen([exe, "+set", "logfile", "2", "+set", "r_shot", str(a.frame), "+map", a.demo] + extra, cwd=a.game)
        while time.time() - t0 < a.seconds and proc.poll() is None:
            if os.path.exists(shot):
                ok = True
                break
            time.sleep(0.5)
        print("%s: world frame %d %s after %.1f s" % (a.demo, a.frame, "rendered: the demo plays" if ok else "NOT rendered", time.time() - t0))
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill(); proc.wait()
        time.sleep(1)
        if ok and os.path.exists(shot):
            os.remove(shot)
        if a.lock:
            try:
                os.rmdir(a.lock)
            except OSError:
                pass
    sys.exit(0 if ok else 1)


main()
