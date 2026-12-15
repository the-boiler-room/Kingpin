#!/usr/bin/env python3
"""End-to-end automated verification for the native Linux x86_64 KPX launcher."""
import hashlib
import http.server
import io
import json
import os
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
from pathlib import Path


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: linux_launcher_test.py <path-to-kpx_launcher>", file=sys.stderr)
        return 2
    bin_src = Path(sys.argv[1]).resolve()
    if not bin_src.is_file():
        print(f"Missing binary: {bin_src}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory() as td_str:
        td = Path(td_str)
        fake_home = td / "home"
        steam_primary = fake_home / ".local/share/Steam"
        sd_lib = td / "sd_steamlib"
        kp_dir = sd_lib / "steamapps/common/Kingpin"
        (kp_dir / "MAIN").mkdir(parents=True)
        (kp_dir / "MAIN/PAK0.PAK").write_bytes(b"PACK_FAKE")
        (kp_dir / "crash").mkdir()
        (kp_dir / "crash/gamex86.dll").write_bytes(b"MZ")

        proton_dir = steam_primary / "steamapps/common/Proton - Experimental"
        proton_dir.mkdir(parents=True)
        (proton_dir / "proton").write_text("#!/usr/bin/env python3\n")
        (steam_primary / "steamapps").mkdir(parents=True, exist_ok=True)
        (steam_primary / "steamapps/libraryfolders.vdf").write_text(
            '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t"' + str(sd_lib) + '"\n\t}\n}\n'
        )

        kpx_dir = td / "kpx_install"
        kpx_dir.mkdir()
        launcher = kpx_dir / "kpx_launcher"
        shutil.copy2(bin_src, launcher)
        os.chmod(launcher, 0o755)
        (kpx_dir / "kingpin_kpx.exe").write_bytes(b"OLD_EXE")
        (kpx_dir / "ref_kpx.dll").write_bytes(b"OLD_REF")

        env = dict(os.environ, HOME=str(fake_home))

        # 1. --version & --list-runners
        ver_r = subprocess.run([str(launcher), "--version"], env=env, capture_output=True, text=True, check=True)
        assert "KPX v" in ver_r.stdout and "Linux launcher" in ver_r.stdout, ver_r.stdout

        run_r = subprocess.run([str(launcher), "--list-runners"], env=env, capture_output=True, text=True, check=True)
        assert "Proton: Proton - Experimental" in run_r.stdout, run_r.stdout

        # 2. Auto-detect Steam secondary library + case-insensitive MAIN/PAK0.PAK + --dry-run
        dry_r = subprocess.run(
            [str(launcher), "--preset", "full", "--dry-run"],
            env=env, capture_output=True, text=True, check=True,
        )
        assert f"CWD: {kp_dir}" in dry_r.stdout, dry_r.stdout
        assert "Proton - Experimental/proton" in dry_r.stdout, dry_r.stdout
        assert "+set] [kp_writedir] [Z:" in dry_r.stdout, dry_r.stdout
        prof = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set sv_auto_balance "1"' in prof, "sv_auto_balance must be 1 in Full KPX"
        assert 'set sv_stealth_doors "1"' in prof, "sv_stealth_doors must be 1 in Full KPX"
        assert 'set sv_pull_doors "1"' in prof, "sv_pull_doors must be 1 in Full KPX"

        # 3. Patched preset turns KPX-only features OFF
        subprocess.run(
            [str(launcher), "--preset", "patched", "--dry-run"],
            env=env, capture_output=True, text=True, check=True,
        )
        prof_p = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set sv_auto_balance "0"' in prof_p, "sv_auto_balance must be 0 in Patched"

        # 4. GUI offline render check (PPM non-empty and expected 1020x710)
        ppm_path = td / "ui.ppm"
        subprocess.run([str(launcher), "--dump-screenshot", str(ppm_path)], env=env, check=True)
        head = ppm_path.read_bytes()[:32]
        assert head.startswith(b"P6\n1020 710\n255\n"), head

        # 5. End-to-end Linux auto-updater against mock HTTP server (bad SHA rejected, good SHA applied)
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w:gz") as tf:
            for name, data, mode in [
                ("kingpin_kpx.exe", b"NEW_EXE_999", 0o644),
                ("ref_kpx.dll", b"NEW_REF_999", 0o644),
                ("kpx_launcher", b"#!/bin/sh\necho NEW_LAUNCHER_999\n", 0o755),
            ]:
                ti = tarfile.TarInfo(name)
                ti.size = len(data)
                ti.mode = mode
                tf.addfile(ti, io.BytesIO(data))
        tgz = buf.getvalue()
        good_sha = hashlib.sha256(tgz).hexdigest()
        state = {"sha": "0" * 64}

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                if self.path == "/manifest.json":
                    body = json.dumps({
                        "version": "9.9.9",
                        "released": "2026-12-16",
                        "notes": "Mock test",
                        "linux_package_url": f"http://127.0.0.1:{port}/KPX-v9.9.9-linux.tar.gz",
                        "linux_package_sha256": state["sha"],
                        "linux_package_bytes": len(tgz),
                    }).encode()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                elif self.path == "/KPX-v9.9.9-linux.tar.gz":
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(tgz)))
                    self.end_headers()
                    self.wfile.write(tgz)
                else:
                    self.send_response(404)
                    self.end_headers()

            def log_message(self, *args):
                pass

        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        srv.timeout = 0.05
        port = srv.server_address[1]
        stop_ev = threading.Event()

        def serve_loop():
            while not stop_ev.is_set():
                srv.handle_request()

        th = threading.Thread(target=serve_loop)
        th.start()
        try:
            bad_r = subprocess.run(
                [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--apply-update"],
                env=env, capture_output=True, text=True,
            )
            assert bad_r.returncode != 0 and "SHA-256" in bad_r.stderr, (bad_r.returncode, bad_r.stderr)
            assert (kpx_dir / "kingpin_kpx.exe").read_bytes() == b"OLD_EXE"

            state["sha"] = good_sha
            ok_r = subprocess.run(
                [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--apply-update"],
                env=env, capture_output=True, text=True, check=True,
            )
            assert "APPLIED=9.9.9" in ok_r.stdout, ok_r.stdout
            assert (kpx_dir / "kingpin_kpx.exe").read_bytes() == b"NEW_EXE_999"
            assert (kpx_dir / "ref_kpx.dll").read_bytes() == b"NEW_REF_999"
            assert (launcher.stat().st_mode & stat.S_IXUSR) != 0
            assert b"NEW_LAUNCHER_999" in launcher.read_bytes()
        finally:
            stop_ev.set()
            th.join(timeout=5)
            srv.server_close()

    print("linux_launcher_test: ALL PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
