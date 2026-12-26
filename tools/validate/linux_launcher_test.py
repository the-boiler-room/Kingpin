#!/usr/bin/env python3
"""End-to-end automated verification for the native Linux x86_64 KPX launcher."""
import hashlib
import http.server
import io
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
from pathlib import Path


def make_pak_with_maps(map_names) -> bytes:
    """Create a minimal valid Quake2/Kingpin PACK archive containing maps/<name>.bsp entries."""
    body = bytearray()
    dir_entries = []
    offset = 12
    for name in map_names:
        data = b"IBSP" + b"\x00" * 16
        entry_name = f"maps/{name}.bsp".encode("ascii")[:55]
        dir_entries.append((entry_name.ljust(56, b"\x00"), offset, len(data)))
        body.extend(data)
        offset += len(data)
    dirofs = 12 + len(body)
    dirlen = len(dir_entries) * 64
    out = bytearray()
    out.extend(b"PACK")
    out.extend(struct.pack("<II", dirofs, dirlen))
    out.extend(body)
    for ename, eofs, elen in dir_entries:
        out.extend(ename)
        out.extend(struct.pack("<II", eofs, elen))
    return bytes(out)


def make_tar_gz(entries) -> bytes:
    """Create a .tar.gz archive in memory.

    Each entry is (name, data_bytes, mode) or (name, None, mode, tar_type, linkname).
    """
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz") as tf:
        for entry in entries:
            if len(entry) == 3:
                name, data, mode = entry
                ti = tarfile.TarInfo(name)
                ti.size = len(data)
                ti.mode = mode
                tf.addfile(ti, io.BytesIO(data))
            else:
                name, data, mode, ttype, linkname = entry
                ti = tarfile.TarInfo(name)
                ti.type = ttype
                ti.mode = mode
                ti.linkname = linkname or ""
                if data is not None:
                    ti.size = len(data)
                    tf.addfile(ti, io.BytesIO(data))
                else:
                    ti.size = 0
                    tf.addfile(ti)
    return buf.getvalue()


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
        (sd_lib / "steamapps/compatdata/38430").mkdir(parents=True)

        # Create many dummy maps (+ a valid .pak containing BSP entries) so --version/--help timing
        # catches any eager scan regression AND --test-async-maps exercises realistic loose + PAK scanning.
        maps_dir = kp_dir / "MAIN/maps"
        maps_dir.mkdir(parents=True)
        for idx in range(150):
            (maps_dir / f"dm_test_{idx:03d}.bsp").write_bytes(b"IBSP" + b"\x00" * 64)
        (kp_dir / "MAIN/PAK0.PAK").write_bytes(
            make_pak_with_maps([f"pak_map_{idx:02d}" for idx in range(20)])
        )

        # Create <game_root>/packs/<name> (correct) and decoy main/packs/<name> (must NOT be scanned!)
        (kp_dir / "packs/hd_textures").mkdir(parents=True)
        (kp_dir / "packs/hd_textures/pak0.pak").write_bytes(b"PACK")
        (kp_dir / "packs/custom_added").mkdir(parents=True)
        (kp_dir / "packs/custom_added/pak0.pak").write_bytes(b"PACK")
        (kp_dir / "MAIN/packs/wrong_main_pack").mkdir(parents=True)
        (kp_dir / "MAIN/packs/wrong_main_pack/pak0.pak").write_bytes(b"PACK")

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

        env = dict(os.environ, HOME=str(fake_home), DISPLAY="")
        env.pop("KPX_ALLOW_LOOPBACK_HTTP", None)
        env.pop("KPX_STEAM_MEDIA_ROOT", None)
        env.pop("XDG_DATA_HOME", None)
        env.pop("STEAM_COMPAT_DATA_PATH", None)

        # 1. Fast --version & --help (< 50 ms warmed, zero X11, zero map scan) + --list-runners
        ver_r = subprocess.run([str(launcher), "--version"], env=env, capture_output=True, text=True, check=True)
        assert "KPX v" in ver_r.stdout and "Linux launcher" in ver_r.stdout, ver_r.stdout

        t0 = time.perf_counter()
        ver_r2 = subprocess.run([str(launcher), "--version"], env=env, capture_output=True, text=True, check=True)
        ver_ms = (time.perf_counter() - t0) * 1000.0
        assert "KPX v" in ver_r2.stdout, ver_r2.stdout
        assert ver_ms < 50.0, f"--version took {ver_ms:.1f} ms (expected < 50 ms)"

        t0 = time.perf_counter()
        help_r = subprocess.run([str(launcher), "--help"], env=env, capture_output=True, text=True, check=True)
        help_ms = (time.perf_counter() - t0) * 1000.0
        assert "Usage: kpx_launcher" in help_r.stdout, help_r.stdout
        assert help_ms < 50.0, f"--help took {help_ms:.1f} ms (expected < 50 ms)"

        run_r = subprocess.run([str(launcher), "--list-runners"], env=env, capture_output=True, text=True, check=True)
        assert "Proton: Proton - Experimental" in run_r.stdout, run_r.stdout

        # 2. Auto-detect Steam secondary library + compatdata/38430 + case-insensitive MAIN/PAK0.PAK + --dry-run
        dry_r = subprocess.run(
            [str(launcher), "--preset", "full", "--dry-run"],
            env=env, capture_output=True, text=True, check=True,
        )
        assert f"CWD: {kp_dir}" in dry_r.stdout, dry_r.stdout
        assert f"COMPATDATA: {sd_lib / 'steamapps/compatdata/38430'}" in dry_r.stdout, dry_r.stdout
        assert "Proton - Experimental/proton" in dry_r.stdout, dry_r.stdout
        assert "+set] [kp_writedir] [Z:" in dry_r.stdout, dry_r.stdout
        prof = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set sv_auto_balance "1"' in prof, "sv_auto_balance must be 1 in Full KPX"
        assert 'set sv_stealth_doors "1"' in prof, "sv_stealth_doors must be 1 in Full KPX"
        assert 'set sv_pull_doors "1"' in prof, "sv_pull_doors must be 1 in Full KPX"

        # 3. Patched preset turns KPX-only features OFF + atomic .bak created
        subprocess.run(
            [str(launcher), "--preset", "patched", "--dry-run"],
            env=env, capture_output=True, text=True, check=True,
        )
        prof_p = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set sv_auto_balance "0"' in prof_p, "sv_auto_balance must be 0 in Patched"
        assert (kpx_dir / "main/profiles/active.cfg.bak").is_file(), "atomic profile save must keep .bak"

        # 3b. 0-byte active.cfg recovery from .bak
        (kpx_dir / "main/profiles/active.cfg").write_bytes(b"")
        (kpx_dir / "main/profiles/active.cfg.bak").write_text(prof_p)
        subprocess.run([str(launcher), "--test-close-save"], env=env, capture_output=True, text=True, check=True)
        prof_rec = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set sv_auto_balance "0"' in prof_rec, "0-byte active.cfg must recover Patched profile from .bak"

        # 3c. Save-on-close persists dirty preset edits without clicking Launch
        subprocess.run(
            [str(launcher), "--preset", "vanilla", "--test-close-save"],
            env=env, capture_output=True, text=True, check=True,
        )
        prof_v = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set r_hires "0"' in prof_v, "save-on-close must persist Vanilla edits to active.cfg"

        # 4. Pack scanning (<game_root>/packs, NOT main/packs), "Bottom Wins" hint, and Add Folder packs/ preservation
        packs_r = subprocess.run(
            [str(launcher), "--list-packs"],
            env=env, capture_output=True, text=True, check=True,
        )
        assert "Bottom Wins" in packs_r.stdout, packs_r.stdout
        assert "top-most overrides lower" not in packs_r.stdout, packs_r.stdout
        assert "\tpacks/hd_textures\t" in packs_r.stdout, packs_r.stdout
        assert "wrong_main_pack" not in packs_r.stdout, packs_r.stdout

        add_r = subprocess.run(
            [str(launcher), "--add-pack", str(kp_dir / "packs/custom_added")],
            env=env, capture_output=True, text=True, check=True,
        )
        assert "ADDED_PACK=packs/custom_added" in add_r.stdout, add_r.stdout
        prof_pack = (kpx_dir / "main/profiles/active.cfg").read_text()
        assert 'set kp_packdirs "packs/custom_added"' in prof_pack, prof_pack

        outside_dir = td / "outside_pack"
        outside_dir.mkdir()
        bad_add = subprocess.run(
            [str(launcher), "--add-pack", str(outside_dir)],
            env=env, capture_output=True, text=True,
        )
        assert bad_add.returncode != 0, "Add Folder outside Kingpin root must be rejected"

        # 5. Unified kpx_launcher.ini parity (Windows <-> Linux round-trip, legacy + [launcher] section)
        ini_path = kpx_dir / "kpx_launcher.ini"
        ini_path.write_text(
            "C:\\Games\\Kingpin\n"
            "latest_version=0.4.99\n"
            "auto_update=0\n"
            "beta_branch=1\n"
            "close_after_launch=0\n"
        )
        subprocess.run(
            [str(launcher), "--gamedir", str(kp_dir), "--dry-run"],
            env=env, capture_output=True, text=True, check=True,
        )
        ini_after = ini_path.read_text()
        assert "[launcher]" in ini_after, ini_after
        assert "game_root_win=C:\\Games\\Kingpin" in ini_after, ini_after
        assert f"game_root={kp_dir}" in ini_after, ini_after
        assert f"game_root_linux={kp_dir}" in ini_after, ini_after
        assert "latest_version=0.4.99" in ini_after, ini_after
        assert "auto_update=0" in ini_after, ini_after
        assert "beta_branch=1" in ini_after, ini_after
        assert "close_after_launch=0" in ini_after, ini_after

        # 6. Steam Deck SD card (/run/media/*) discovery & read-only basedir -> $XDG_DATA_HOME/kpx kp_writedir
        deck_media = td / "fake_media"
        deck_sd = deck_media / "mmcblk0p1"
        deck_kp = deck_sd / "steamapps/common/Kingpin"
        (deck_kp / "main").mkdir(parents=True)
        (deck_kp / "main/pak0.pak").write_bytes(b"PACK_DECK")
        (deck_sd / "steamapps/compatdata/38430").mkdir(parents=True)

        deck_home = td / "deck_home"
        deck_home.mkdir()
        deck_launcher_dir = td / "deck_kpx"
        deck_launcher_dir.mkdir()
        deck_launcher = deck_launcher_dir / "kpx_launcher"
        shutil.copy2(bin_src, deck_launcher)
        os.chmod(deck_launcher, 0o755)
        (deck_launcher_dir / "kingpin_kpx.exe").write_bytes(b"EXE")
        (deck_launcher_dir / "ref_kpx.dll").write_bytes(b"REF")
        deck_proton = deck_home / ".local/share/Steam/steamapps/common/Proton - Experimental"
        deck_proton.mkdir(parents=True)
        (deck_proton / "proton").write_text("#!/usr/bin/env python3\n")

        deck_env = dict(env, HOME=str(deck_home), KPX_STEAM_MEDIA_ROOT=str(deck_media))
        deck_dry = subprocess.run(
            [str(deck_launcher), "--preset", "full", "--dry-run"],
            env=deck_env, capture_output=True, text=True, check=True,
        )
        assert f"CWD: {deck_kp}" in deck_dry.stdout, deck_dry.stdout
        assert f"COMPATDATA: {deck_sd / 'steamapps/compatdata/38430'}" in deck_dry.stdout, deck_dry.stdout

        # Read-only in-place basedir must automatically redirect kp_writedir & active.cfg to $XDG_DATA_HOME/kpx
        ro_kp = td / "ro_kingpin"
        (ro_kp / "main").mkdir(parents=True)
        (ro_kp / "main/pak0.pak").write_bytes(b"PACK_RO")
        ro_launcher = ro_kp / "kpx_launcher"
        shutil.copy2(bin_src, ro_launcher)
        os.chmod(ro_launcher, 0o755)
        (ro_kp / "kingpin_kpx.exe").write_bytes(b"EXE")
        (ro_kp / "ref_kpx.dll").write_bytes(b"REF")
        xdg_data = td / "xdg_data"
        os.chmod(ro_kp, 0o555)
        try:
            ro_env = dict(env, XDG_DATA_HOME=str(xdg_data))
            ro_dry = subprocess.run(
                [str(ro_launcher), "--preset", "full", "--dry-run"],
                env=ro_env, capture_output=True, text=True, check=True,
            )
            assert "+set] [kp_writedir] [Z:" in ro_dry.stdout, ro_dry.stdout
            assert "xdg_data\\kpx]" in ro_dry.stdout, ro_dry.stdout
            assert (xdg_data / "kpx/main/profiles/active.cfg").is_file(), "active.cfg must be written under XDG_DATA_HOME/kpx"
            assert (xdg_data / "kpx/kpx_launcher.ini").is_file(), "kpx_launcher.ini must be written under XDG_DATA_HOME/kpx"
        finally:
            os.chmod(ro_kp, 0o755)

        # 7. GUI offline render check (both Cairo and no-Cairo built-in bitmap font fallback!)
        ppm_path = td / "ui.ppm"
        subprocess.run([str(launcher), "--dump-screenshot", str(ppm_path)], env=env, check=True)
        head = ppm_path.read_bytes()[:32]
        assert head.startswith(b"P6\n1020 710\n255\n"), head

        ppm_nocairo = td / "ui_nocairo.ppm"
        nocairo_env = dict(env, KPX_DISABLE_CAIRO="1")
        subprocess.run([str(launcher), "--tab", "1", "--dump-screenshot", str(ppm_nocairo)], env=nocairo_env, check=True)
        raw = ppm_nocairo.read_bytes()
        assert raw.startswith(b"P6\n1020 710\n255\n"), raw[:32]
        hdr_end = raw.index(b"\n255\n") + 5
        rgb = raw[hdr_end:]
        # Verify title text region (x=210..420, y=10..36) rendered visible bright bitmap glyphs (not blank dark bg!)
        bright_px = 0
        for yy in range(10, 36):
            for xx in range(210, 420):
                off = (yy * 1020 + xx) * 3
                if rgb[off] > 180 and rgb[off + 1] > 180 and rgb[off + 2] > 180:
                    bright_px += 1
        assert bright_px > 100, f"no-Cairo bitmap fallback rendered too few title pixels ({bright_px})"

        # 7b. Async Maps-tab scanning (non-blocking < 16 ms switch, wake pipe, gen cancellation, sorted results)
        async_r = subprocess.run(
            [str(launcher), "--gamedir", str(kp_dir), "--test-async-maps"],
            env=env, capture_output=True, text=True, check=True,
        )
        kv = {}
        for ln in async_r.stdout.splitlines():
            if "=" in ln:
                k, v = ln.split("=", 1)
                kv[k.strip()] = v.strip()
        assert int(kv.get("ASYNC_SWITCH_MS", "9999")) < 16, async_r.stdout
        assert kv.get("ASYNC_GEN_CANCEL_OK") == "1", async_r.stdout
        assert kv.get("ASYNC_WAKE_PIPE_OK") == "1", async_r.stdout
        assert int(kv.get("ASYNC_MAPS_COUNT", "0")) == 170, async_r.stdout
        assert int(kv.get("ASYNC_VIEW_COUNT", "0")) == 170, async_r.stdout
        assert kv.get("ASYNC_FIRST_MAP") == "dm_test_000", async_r.stdout
        assert kv.get("ASYNC_LAST_MAP") == "pak_map_19", async_r.stdout
        assert kv.get("ASYNC_SHUTDOWN_OK") == "1", async_r.stdout

        ppm_maps = td / "ui_maps.ppm"
        subprocess.run(
            [str(launcher), "--gamedir", str(kp_dir), "--tab", "2", "--dump-screenshot", str(ppm_maps)],
            env=env, check=True,
        )
        assert ppm_maps.read_bytes()[:32].startswith(b"P6\n1020 710\n255\n")

        # 8. Linux auto-updater security (HTTPS enforcement, shell metachars, traversal, subdirs, kpx_*.pak, rollback)
        for bad_url in [
            "http://example.com/manifest.json",
            "http://127.0.0.1:9/manifest.json",
            "file:///etc/passwd",
            "https://example.com/manifest.json;id",
            "https://example.com/a/../b/manifest.json",
            "https://example.com/%2e%2e/manifest.json",
        ]:
            rej = subprocess.run(
                [str(launcher), "--manifest-url", bad_url, "--check-update"],
                env=env, capture_output=True, text=True,
            )
            assert rej.returncode != 0, f"expected bad URL rejected: {bad_url}"

        good_tgz = make_tar_gz([
            ("kingpin_kpx.exe", b"NEW_EXE_999", 0o4777),
            ("ref_kpx.dll", b"NEW_REF_999", 0o2777),
            ("mmod/gamex86_kpx.dll", b"NEW_MMOD_999", 0o666),
            ("crash/gamex86_kpx.dll", b"NEW_CRASH_999", 0o644),
            ("kpx_crash_gman.pak", b"PACK_GMAN_999", 0o644),
            ("kpx_custom_wild.pak", b"PACK_WILD_999", 0o644),
            ("packs/kpx_hd/kpx_hd0.pak", b"PACK_HD0_999", 0o644),
            ("kpx_launcher", b"#!/bin/sh\necho NEW_LAUNCHER_999\n", 0o4777),
        ])
        # Huge archive whose `tar -tvzf` listing exceeds the 256 KB pipe-capture ceiling, with a
        # disallowed tail member placed past 256 KB to prove truncation fails closed before extraction (CG2-01).
        huge_entries = [
            (f"packs/kpx_pad_{idx:04d}/kpx_pad_{idx:04d}_overflow_listing_guard.pak", b"", 0o644)
            for idx in range(3200)
        ]
        huge_entries.append(("main/pak0.pak", b"TAIL_SHOULD_NEVER_EXTRACT", 0o644))
        huge_tgz = make_tar_gz(huge_entries)
        trav_tgz = make_tar_gz([
            ("kingpin_kpx.exe", b"TRAV_EXE", 0o644),
            ("../escaped.txt", b"EVIL", 0o644),
        ])
        disallowed_tgz = make_tar_gz([
            ("kingpin_kpx.exe", b"DIS_EXE", 0o644),
            ("main/pak0.pak", b"CORRUPT_PAK0", 0o644),
        ])
        symlink_tgz = make_tar_gz([
            ("kingpin_kpx.exe", b"SYM_EXE", 0o644),
            ("mmod", None, 0o777, tarfile.SYMTYPE, "/tmp"),
        ])
        rollback_tgz = make_tar_gz([
            ("kingpin_kpx.exe", b"ROLLBACK_SHOULD_REVERT", 0o644),
            ("kpx_brand_new.pak", b"NEW_SHOULD_DELETE", 0o644),
            ("mmod/gamex86_kpx.dll", b"WILL_FAIL_ON_DIR", 0o644),
        ])

        state = {
            "mode": "good",
            "sha": "0" * 64,
            "pkg_url": None,
            "notes": "Mock test",
        }
        pkgs = {
            "/good.tar.gz": good_tgz,
            "/trav.tar.gz": trav_tgz,
            "/dis.tar.gz": disallowed_tgz,
            "/sym.tar.gz": symlink_tgz,
            "/rollback.tar.gz": rollback_tgz,
            "/huge.tar.gz": huge_tgz,
        }

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                if self.path == "/manifest.json":
                    pkg_url = state["pkg_url"] or f"http://127.0.0.1:{port}/good.tar.gz"
                    body = json.dumps({
                        "version": "9.9.9",
                        "released": "2026-12-26",
                        "notes": state["notes"],
                        "linux_package_url": pkg_url,
                        "linux_package_sha256": state["sha"],
                        "linux_package_bytes": len(pkgs.get("/" + pkg_url.rsplit("/", 1)[-1], b"")),
                    }).encode()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                elif self.path in pkgs:
                    data = pkgs[self.path]
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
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
        lb_env = dict(env, KPX_ALLOW_LOOPBACK_HTTP="1")
        try:
            # Even in loopback test mode, non-loopback http:// and bad package URLs in manifest must be rejected
            for bad_pkg in [
                "http://evil.example.com/good.tar.gz",
                "http://127.0.0.1.evil.com/good.tar.gz",
                "file:///tmp/good.tar.gz",
                "https://example.com/a;id.tar.gz",
                "https://example.com/a/../good.tar.gz",
            ]:
                state["pkg_url"] = bad_pkg
                state["sha"] = hashlib.sha256(good_tgz).hexdigest()
                r_bad = subprocess.run(
                    [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--check-update"],
                    env=lb_env, capture_output=True, text=True,
                )
                assert r_bad.returncode != 0, f"manifest bad linux_package_url must fail: {bad_pkg}"

            # Bad SHA-256 rejected
            state["pkg_url"] = f"http://127.0.0.1:{port}/good.tar.gz"
            state["sha"] = "0" * 64
            bad_r = subprocess.run(
                [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--apply-update"],
                env=lb_env, capture_output=True, text=True,
            )
            assert bad_r.returncode != 0 and "SHA-256" in bad_r.stderr, (bad_r.returncode, bad_r.stderr)
            assert (kpx_dir / "kingpin_kpx.exe").read_bytes() == b"OLD_EXE"

            # Path traversal, disallowed retail pak0.pak, symlink, and huge/truncated listing archives all rejected
            for path_key, payload in [
                ("/trav.tar.gz", trav_tgz),
                ("/dis.tar.gz", disallowed_tgz),
                ("/sym.tar.gz", symlink_tgz),
                ("/huge.tar.gz", huge_tgz),
            ]:
                state["pkg_url"] = f"http://127.0.0.1:{port}{path_key}"
                state["sha"] = hashlib.sha256(payload).hexdigest()
                mal_r = subprocess.run(
                    [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--apply-update"],
                    env=lb_env, capture_output=True, text=True,
                )
                assert mal_r.returncode != 0, f"malicious/oversized archive {path_key} must be rejected"
                assert (kpx_dir / "kingpin_kpx.exe").read_bytes() == b"OLD_EXE"
                assert not (kpx_dir / "packs/kpx_pad_0000").exists(), "oversized archive must not extract before rejection"

            # Mid-update failure triggers atomic .upd.bak rollback!
            # Create a directory at mmod/gamex86_kpx.dll so rename() fails on the 3rd file AFTER
            # kingpin_kpx.exe was overwritten and kpx_brand_new.pak was created.
            (kpx_dir / "mmod/gamex86_kpx.dll").mkdir(parents=True)
            state["pkg_url"] = f"http://127.0.0.1:{port}/rollback.tar.gz"
            state["sha"] = hashlib.sha256(rollback_tgz).hexdigest()
            rb_r = subprocess.run(
                [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--apply-update"],
                env=lb_env, capture_output=True, text=True,
            )
            assert rb_r.returncode != 0, "mid-update failure should fail cleanly"
            assert (kpx_dir / "kingpin_kpx.exe").read_bytes() == b"OLD_EXE", "kingpin_kpx.exe must roll back to OLD_EXE"
            assert not (kpx_dir / "kpx_brand_new.pak").exists(), "newly added file must be deleted on rollback"
            assert not (kpx_dir / "kingpin_kpx.exe.upd.bak").exists(), "no stale .upd.bak left after rollback"
            shutil.rmtree(kpx_dir / "mmod")

            # Good update with subdirs + kpx_*.pak + notes JSON spoof resistance applies cleanly!
            state["notes"] = 'ignore "linux_package_url": "http://evil.example.com/pwn.tar.gz"'
            state["pkg_url"] = f"http://127.0.0.1:{port}/good.tar.gz"
            state["sha"] = hashlib.sha256(good_tgz).hexdigest()
            ok_r = subprocess.run(
                [str(launcher), "--manifest-url", f"http://127.0.0.1:{port}/manifest.json", "--apply-update"],
                env=lb_env, capture_output=True, text=True, check=True,
            )
            assert "APPLIED=9.9.9" in ok_r.stdout, ok_r.stdout
            assert (kpx_dir / "kingpin_kpx.exe").read_bytes() == b"NEW_EXE_999"
            assert (kpx_dir / "ref_kpx.dll").read_bytes() == b"NEW_REF_999"
            assert (kpx_dir / "mmod/gamex86_kpx.dll").read_bytes() == b"NEW_MMOD_999"
            assert (kpx_dir / "crash/gamex86_kpx.dll").read_bytes() == b"NEW_CRASH_999"
            assert (kpx_dir / "kpx_crash_gman.pak").read_bytes() == b"PACK_GMAN_999"
            assert (kpx_dir / "kpx_custom_wild.pak").read_bytes() == b"PACK_WILD_999"
            assert (kpx_dir / "packs/kpx_hd/kpx_hd0.pak").read_bytes() == b"PACK_HD0_999"
            # Verify CG2-01 clean extraction permissions (--no-same-permissions + strict target_mode):
            # archive carried 04777 / 02777 / 0666, installed files must strip setuid/setgid/world-write!
            exe_mode = stat.S_IMODE((kpx_dir / "kingpin_kpx.exe").stat().st_mode)
            ref_mode = stat.S_IMODE((kpx_dir / "ref_kpx.dll").stat().st_mode)
            mmod_mode = stat.S_IMODE((kpx_dir / "mmod/gamex86_kpx.dll").stat().st_mode)
            lnch_mode = stat.S_IMODE(launcher.stat().st_mode)
            assert exe_mode == 0o644, f"expected kingpin_kpx.exe 0644, got {oct(exe_mode)}"
            assert ref_mode == 0o644, f"expected ref_kpx.dll 0644, got {oct(ref_mode)}"
            assert mmod_mode == 0o644, f"expected mmod/gamex86_kpx.dll 0644, got {oct(mmod_mode)}"
            assert lnch_mode == 0o755, f"expected kpx_launcher 0755, got {oct(lnch_mode)}"
            assert b"NEW_LAUNCHER_999" in launcher.read_bytes()
            assert not (kpx_dir / "kingpin_kpx.exe.upd.bak").exists()
        finally:
            stop_ev.set()
            th.join(timeout=5)
            srv.server_close()

    print("linux_launcher_test: ALL PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
