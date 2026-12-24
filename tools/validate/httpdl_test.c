/*
 * httpdl_test.c -- Comprehensive offline & live loopback unit test for cl_httpdl.{h,c}
 *                  and XDL_P_HTTPDL in cl_xdl.{h,c}.
 *
 * Usage:
 *   httpdl_test.exe               (runs all offline SSRF / path / redirect / DNS tests)
 *   httpdl_test.exe --port <N>    (also runs live WinHTTP FastDL tests against 127.0.0.1:<N>)
 */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/engine/client/cl_xdl.h"
#include "../../src/engine/client/cl_httpdl.h"
#include "../../src/engine/qcommon/sha256.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, ...) \
	do { \
		g_checks++; \
		if (!(cond)) { \
			g_failures++; \
			printf ("FAIL %s:%d: ", __FILE__, __LINE__); \
			printf (__VA_ARGS__); \
			printf ("\n"); \
		} \
	} while (0)

static int FileExistsWin (const char *path)
{
#ifdef _WIN32
	DWORD attr = GetFileAttributesA (path);
	return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
	FILE *f = fopen (path, "rb");
	if (f) { fclose (f); return 1; }
	return 0;
#endif
}

static int ReadAllFile (const char *path, char *buf, size_t cap, size_t *out_len)
{
	FILE *f = fopen (path, "rb");
	size_t n;
	if (!f) return 0;
	n = fread (buf, 1, cap - 1, f);
	fclose (f);
	buf[n] = '\0';
	if (out_len) *out_len = n;
	return 1;
}

static httpdl_poll_t WaitForDownload (int timeout_ms, int *out_pct, char *err, int err_sz)
{
	int waited = 0;
	while (waited < timeout_ms)
	{
		httpdl_poll_t st = CL_HttpDL_Poll (out_pct, err, err_sz);
		if (st != HTTPDL_POLL_RUNNING)
			return st;
#ifdef _WIN32
		Sleep (15);
#endif
		waited += 15;
	}
	return HTTPDL_POLL_RUNNING;
}

static void TestOfflineValidation (void)
{
	char norm[HTTPDL_MAX_URL_LEN];
	char full[HTTPDL_MAX_URL_LEN];
	char rel[HTTPDL_MAX_RELPATH_LEN];
	char sha[65];
	unsigned long long sz = 0;
	xdl_pcmd_t p;

	static const char *const blocked_private_urls[] = {
		"http://127.0.0.1/kp/",
		"http://127.255.255.254:8080/kp/",
		"http://10.0.0.1/kp/",
		"http://172.16.0.1/kp/",
		"http://172.31.255.254/kp/",
		"http://192.168.1.10/kp/",
		"http://169.254.169.254/latest/meta-data/",
		"http://100.64.0.1/kp/",
		"http://100.127.255.254/kp/",
		"http://0.0.0.0/kp/",
		"http://192.0.0.1/kp/",
		"http://192.0.2.1/kp/",
		"http://198.18.0.1/kp/",
		"http://198.19.255.254/kp/",
		"http://224.0.0.1/kp/",
		"http://255.255.255.255/kp/",
		"http://[::]/kp/",
		"http://[::1]/kp/",
		"http://[fc00::1]/kp/",
		"http://[fd12:3456::1]/kp/",
		"http://[fe80::1]/kp/",
		"http://[fec0::1]/kp/",
		"http://[ff02::1]/kp/",
		"http://[::ffff:127.0.0.1]/kp/",
		"http://[::ffff:10.0.0.1]/kp/",
		"http://[::ffff:169.254.169.254]/kp/",
		"http://[::127.0.0.1]/kp/",
		"http://[::192.168.1.1]/kp/",
		"http://[64:ff9b::127.0.0.1]/kp/",
		"http://[64:ff9b::10.0.0.1]/kp/",
		"http://[64:ff9b:1::1]/kp/",
		"http://[2002:7f00:0001::1]/kp/",
		"http://[2002:c0a8:0101::1]/kp/",
		"http://localhost/kp/",
		"http://sub.localhost/kp/",
		"http://printer.local/kp/",
		"http://api.internal/kp/",
		"http://metadata.google.internal/kp/",
		NULL
	};
	static const char *const allowed_public_urls[] = {
		"https://dl.example.com/kingpin",
		"HTTP://1.1.1.1:8080/kp/",
		"https://93.184.216.34/kp/",
		"http://172.15.0.1/kp/",
		"http://172.32.0.1/kp/",
		"http://100.63.255.255/kp/",
		"http://100.128.0.1/kp/",
		"https://[2606:4700:4700::1111]/kp/",
		"https://[::ffff:1.1.1.1]/kp/",
		"https://[64:ff9b::1.1.1.1]/kp/",
		"https://[2002:0101:0101::1]/kp/",
		NULL
	};
	static const char *const obfuscated_hosts[] = {
		"http://0177.0.0.1/kp/",
		"http://0x7f000001/kp/",
		"http://2130706433/kp/",
		"http://127.1/kp/",
		"http://foo.0x7f/kp/",
		NULL
	};
	static const char *const bad_relpaths[] = {
		"",
		"/etc/passwd",
		"\\windows\\win.ini",
		"../secret.cfg",
		"maps/../secret.cfg",
		"maps/foo..bar.bsp",
		"maps/con.bsp",
		"maps/prn.tga",
		"maps/aux.wav",
		"maps/nul",
		"maps/com1.bsp",
		"maps/lpt9.tga",
		"maps/evil.exe",
		"maps/evil.dll",
		"maps/evil.so",
		"maps/evil.dylib",
		"maps/evil.bat",
		"maps/evil.cmd",
		"maps/evil.ps1",
		"maps/evil.sh",
		"maps/evil.vbs",
		"maps/evil.js",
		"maps/evil.scr",
		"maps/evil.com",
		"maps/evil.msi",
		"maps/evil.pif",
		"maps/$rcon_password.bsp",
		"maps/a;b.bsp",
		"maps/a\"b.bsp",
		"maps/a?x=1",
		"maps/a#frag",
		"maps//a.bsp",
		"maps/a.",
		"C:/Windows/win.ini",
		"@main/pak0.pak",
		"@packs/pak0.pak",
		"@con/pak0.pak",
		"@nul/maps/a.bsp",
		"@../maps/a.bsp",
		"@bad.mod/maps/a.bsp",
		"@bad$mod/maps/a.bsp",
		"@kpx/../evil.cfg",
		"@kpx/evil.dll",
		"@kpx/@nested/a.bsp",
		NULL
	};
	int i;

	CL_HttpDL_Init ();
	CL_HttpDL_Reset ();

	/* CL_HttpDL_IsPrivateAddress checks */
	{
		const unsigned char ip_lo[4]   = { 127, 0, 0, 1 };
		const unsigned char ip_10[4]   = { 10, 1, 2, 3 };
		const unsigned char ip_172[4]  = { 172, 20, 0, 1 };
		const unsigned char ip_192[4]  = { 192, 168, 0, 1 };
		const unsigned char ip_cg[4]   = { 100, 64, 0, 1 };
		const unsigned char ip_ll[4]   = { 169, 254, 169, 254 };
		const unsigned char ip_pub[4]  = { 93, 184, 216, 34 };
		const unsigned char ip_cf[4]   = { 1, 1, 1, 1 };
		CHECK (CL_HttpDL_IsPrivateAddress (ip_lo) == 1, "127.0.0.1 is private");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_10) == 1, "10.1.2.3 is private");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_172) == 1, "172.20.0.1 is private");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_192) == 1, "192.168.0.1 is private");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_cg) == 1, "100.64.0.1 is private");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_ll) == 1, "169.254.169.254 is private");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_pub) == 0, "93.184.216.34 is public");
		CHECK (CL_HttpDL_IsPrivateAddress (ip_cf) == 0, "1.1.1.1 is public");
	}

	/* Private & reserved SSRF URLs must be rejected when server_is_private=0 */
	for (i = 0; blocked_private_urls[i]; i++)
	{
		httpdl_status_t st = CL_HttpDL_ValidateBaseUrl (blocked_private_urls[i], 0, norm, sizeof(norm));
		CHECK (st == HTTPDL_ERR_PRIVATE_HOST, "expected PRIVATE_HOST for %s, got %s",
			blocked_private_urls[i], CL_HttpDL_StatusString (st));
	}

	/* Public URLs accepted when server_is_private=0 */
	for (i = 0; allowed_public_urls[i]; i++)
	{
		httpdl_status_t st = CL_HttpDL_ValidateBaseUrl (allowed_public_urls[i], 0, norm, sizeof(norm));
		CHECK (st == HTTPDL_OK, "expected OK for %s, got %s",
			allowed_public_urls[i], CL_HttpDL_StatusString (st));
	}
	CHECK (CL_HttpDL_ValidateBaseUrl ("HTTPS://dl.example.com/kingpin", 0, norm, sizeof(norm)) == HTTPDL_OK
		&& strcmp (norm, "https://dl.example.com/kingpin/") == 0, "scheme normalized + trailing slash added: %s", norm);

	/* Obfuscated numeric IPv4 hosts blocked unconditionally */
	for (i = 0; obfuscated_hosts[i]; i++)
	{
		CHECK (CL_HttpDL_ValidateBaseUrl (obfuscated_hosts[i], 0, norm, sizeof(norm)) == HTTPDL_ERR_BAD_HOST,
			"obfuscated host rejected (priv=0): %s", obfuscated_hosts[i]);
		CHECK (CL_HttpDL_ValidateBaseUrl (obfuscated_hosts[i], 1, norm, sizeof(norm)) == HTTPDL_ERR_BAD_HOST,
			"obfuscated host rejected (priv=1): %s", obfuscated_hosts[i]);
	}

	/* Bad schemes, userinfo, query/fragment, $cvar, quotes, control chars */
	CHECK (CL_HttpDL_ValidateBaseUrl ("file:///C:/Windows/win.ini", 1, norm, sizeof(norm)) == HTTPDL_ERR_BAD_SCHEME, "file:// blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("ftp://dl.example.com/kp/", 0, norm, sizeof(norm)) == HTTPDL_ERR_BAD_SCHEME, "ftp:// blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("http://user:pass@dl.example.com/kp/", 0, norm, sizeof(norm)) == HTTPDL_ERR_USERINFO, "userinfo blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp/?a=1", 0, norm, sizeof(norm)) == HTTPDL_ERR_QUERY_OR_FRAG, "query blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp/#frag", 0, norm, sizeof(norm)) == HTTPDL_ERR_QUERY_OR_FRAG, "fragment blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("https://dl.example.com/$rcon_password/", 0, norm, sizeof(norm)) == HTTPDL_ERR_BAD_CHAR, "$cvar in URL blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp/../etc/", 0, norm, sizeof(norm)) == HTTPDL_ERR_BAD_PATH, ".. in URL path blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("https://dl.example.com:0/kp/", 0, norm, sizeof(norm)) == HTTPDL_ERR_BAD_PORT, "port 0 blocked");
	CHECK (CL_HttpDL_ValidateBaseUrl ("https://dl.example.com:70000/kp/", 0, norm, sizeof(norm)) == HTTPDL_ERR_BAD_PORT, "port >65535 blocked");

	/* Post-DNS resolution SSRF checks */
	CHECK (CL_HttpDL_ValidateResolvedHost ("127.0.0.1", 0) == HTTPDL_ERR_PRIVATE_HOST, "post-DNS 127.0.0.1 blocked (priv=0)");
	CHECK (CL_HttpDL_ValidateResolvedHost ("localhost", 0) == HTTPDL_ERR_PRIVATE_HOST, "post-DNS localhost blocked (priv=0)");
	CHECK (CL_HttpDL_ValidateResolvedHost ("127.0.0.1", 1) == HTTPDL_OK, "post-DNS 127.0.0.1 allowed (priv=1)");

	/* Relative paths & @moddir mapping */
	for (i = 0; bad_relpaths[i]; i++)
	{
		CHECK (CL_HttpDL_ValidateRelPath (bad_relpaths[i]) != HTTPDL_OK,
			"bad relpath rejected: '%s'", bad_relpaths[i]);
	}
	CHECK (CL_HttpDL_BuildFileUrl ("https://dl.example.com/kp", "maps/kpdm1.bsp", 0, full, sizeof(full)) == HTTPDL_OK
		&& strcmp (full, "https://dl.example.com/kp/maps/kpdm1.bsp") == 0, "plain file URL: %s", full);
	CHECK (CL_HttpDL_BuildFileUrl ("https://dl.example.com/kp/", "@kpx/pak0.pak", 0, full, sizeof(full)) == HTTPDL_OK
		&& strcmp (full, "https://dl.example.com/kp/kpx/pak0.pak") == 0, "@moddir URL mapping: %s", full);
	CHECK (CL_HttpDL_BuildFileUrl ("https://dl.example.com/kp", "@packs/hd_v1/maps/m.bsp", 0, full, sizeof(full)) == HTTPDL_OK
		&& strcmp (full, "https://dl.example.com/kp/packs/hd_v1/maps/m.bsp") == 0, "@packs/name URL mapping: %s", full);

	/* Redirect validation (SSRF, scheme downgrade, $cvar, valid relative) */
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "http://127.0.0.1/secret", 0, full, sizeof(full)) == HTTPDL_ERR_PRIVATE_HOST,
		"redirect to 127.0.0.1 blocked");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "//127.0.0.1/secret", 0, full, sizeof(full)) == HTTPDL_ERR_PRIVATE_HOST,
		"scheme-relative redirect to 127.0.0.1 blocked");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "https://[::1]/secret", 0, full, sizeof(full)) == HTTPDL_ERR_PRIVATE_HOST,
		"redirect to [::1] blocked");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "http://169.254.169.254/latest/meta-data", 0, full, sizeof(full)) == HTTPDL_ERR_PRIVATE_HOST,
		"redirect to cloud metadata blocked");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "file:///C:/Windows/win.ini", 1, full, sizeof(full)) == HTTPDL_ERR_BAD_SCHEME,
		"redirect to file:// blocked even when priv=1");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "http://cdn.example.com/kp/maps/a.bsp", 0, full, sizeof(full)) == HTTPDL_ERR_BAD_SCHEME,
		"HTTPS->HTTP downgrade redirect blocked");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "/kp/$rcon_password", 0, full, sizeof(full)) == HTTPDL_ERR_BAD_CHAR,
		"redirect with $cvar blocked");
	CHECK (CL_HttpDL_ResolveRedirectUrl ("https://cdn.example.com/kp/maps/a.bsp", "/mirror/maps/a.bsp", 0, full, sizeof(full)) == HTTPDL_OK
		&& strcmp (full, "https://cdn.example.com/mirror/maps/a.bsp") == 0, "valid relative redirect: %s", full);

	/* End-to-end \x7Fp httpdl parsing (XDL_ParsePatchCmd + CL_HttpDL_HandlePatchArgs) */
	CHECK (XDL_ParsePatchCmd ("\x7fp httpdl base https://dl.example.com/kp\n", &p) == XDL_P_HTTPDL, "XDL_ParsePatchCmd base");
	CHECK (CL_HttpDL_HandlePatchArgs (p.args, 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_BASE
		&& CL_HttpDL_HasBaseUrl () && strcmp (CL_HttpDL_GetBaseUrl (), "https://dl.example.com/kp/") == 0,
		"HandlePatchArgs base stored normalized URL");

	CHECK (XDL_ParsePatchCmd ("\x7fp httpdl base http://evil.example/$rcon_password\n", &p) == XDL_P_HTTPDL,
		"$rcon_password consumed by XDL_ParsePatchCmd (never reaches Cbuf_Execute)");
	CHECK (CL_HttpDL_HandlePatchArgs (p.args, 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_INVALID,
		"$rcon_password rejected by HandlePatchArgs");

	CHECK (XDL_ParsePatchCmd ("\x7fp httpdl base http://127.0.0.1:8080/kp/\n", &p) == XDL_P_HTTPDL, "XDL loopback base parsed");
	CHECK (CL_HttpDL_HandlePatchArgs (p.args, 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_INVALID,
		"loopback base rejected when server_is_private=0");

	CHECK (XDL_ParsePatchCmd ("\x7fp httpdl get @kpx/pak0.pak 4096 ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789\n", &p) == XDL_P_HTTPDL,
		"XDL get with sha256 parsed");
	CHECK (CL_HttpDL_HandlePatchArgs (p.args, 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_GET
		&& strcmp (rel, "@kpx/pak0.pak") == 0 && sz == 4096ULL
		&& strcmp (sha, "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789") == 0,
		"HandlePatchArgs get @kpx/pak0.pak parsed and lowercased sha");

	CHECK (CL_HttpDL_HandlePatchArgs ("get maps/$rcon_password 100\n", 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_INVALID,
		"get with $cvar rejected");
	CHECK (CL_HttpDL_HandlePatchArgs ("get maps/a.bsp 999999999999\n", 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_INVALID,
		"get exceeding 256 MiB cap rejected");
	CHECK (CL_HttpDL_HandlePatchArgs ("get maps/a.bsp 100 badhash\n", 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_INVALID,
		"get with malformed sha256 rejected");
	CHECK (CL_HttpDL_HandlePatchArgs ("base https://dl.example.com/kp/;quit\n", 0, rel, sizeof(rel), &sz, sha, sizeof(sha)) == HTTPDL_CMD_INVALID,
		"semicolon command injection rejected");

	CL_HttpDL_Reset ();
	CHECK (!CL_HttpDL_HasBaseUrl (), "Reset clears base_url");
}

static void TestLiveLoopback (int port)
{
#ifdef _WIN32
	char tmp_root[MAX_PATH], work_dir[MAX_PATH];
	char base_cmd[128], dest[MAX_PATH], tmpf[MAX_PATH], err[256], buf[4096];
	char good_sha[SHA256_HEX], bad_sha[SHA256_HEX];
	const char *expected_body = "KPX_FASTDL_TEST_PAYLOAD_0123456789_ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	const char *mod_body = "KPX_MODSTACK_PAK_PAYLOAD";
	size_t expected_len = strlen (expected_body);
	size_t got_len = 0;
	int pct = 0;
	httpdl_poll_t st;

	SHA256_Of (expected_body, expected_len, good_sha);
	memcpy (bad_sha, good_sha, sizeof(bad_sha));
	bad_sha[0] = (bad_sha[0] == 'a') ? 'b' : 'a';

	GetTempPathA (sizeof(tmp_root), tmp_root);
	_snprintf (work_dir, sizeof(work_dir), "%skpx_httpdl_test_%lu", tmp_root, (unsigned long)GetCurrentProcessId ());
	work_dir[sizeof(work_dir) - 1] = '\0';
	CreateDirectoryA (work_dir, NULL);

	CL_HttpDL_Reset ();

	/* 1. server_is_private=0 MUST refuse 127.0.0.1 base URL */
	_snprintf (base_cmd, sizeof(base_cmd), "base http://127.0.0.1:%d/kp\n", port);
	CHECK (CL_HttpDL_HandlePatchArgs (base_cmd, 0, NULL, 0, NULL, NULL, 0) == HTTPDL_CMD_INVALID,
		"live: 127.0.0.1 refused when server_is_private=0");

	/* 2. server_is_private=1 accepts 127.0.0.1 base URL */
	CHECK (CL_HttpDL_HandlePatchArgs (base_cmd, 1, NULL, 0, NULL, NULL, 0) == HTTPDL_CMD_BASE,
		"live: 127.0.0.1 accepted when server_is_private=1");

	/* 3. Valid download with size + SHA-256 verification */
	_snprintf (dest, sizeof(dest), "%s\\maps\\test.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/test.bsp", dest, (unsigned long long)expected_len, good_sha, err, sizeof(err)) == 1,
		"live: start valid download (%s)", err);
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_DONE && pct == 100, "live: valid download completed (st=%d pct=%d err=%s)", (int)st, pct, err);
	CHECK (!CL_HttpDL_IsActive (), "live: inactive after DONE consumed");
	CHECK (FileExistsWin (dest) && !FileExistsWin (tmpf), "live: destination installed and .http.tmp removed");
	CHECK (ReadAllFile (dest, buf, sizeof(buf), &got_len) && got_len == expected_len && strcmp (buf, expected_body) == 0,
		"live: downloaded bytes match exactly");
	DeleteFileA (dest);

	/* 4. @<moddir>/<rel_path> mapping */
	_snprintf (dest, sizeof(dest), "%s\\kpx\\pak0.pak", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("@kpx/pak0.pak", dest, (unsigned long long)strlen (mod_body), NULL, err, sizeof(err)) == 1,
		"live: start @kpx/pak0.pak (%s)", err);
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_DONE, "live: @kpx/pak0.pak completed (st=%d err=%s)", (int)st, err);
	CHECK (ReadAllFile (dest, buf, sizeof(buf), &got_len) && strcmp (buf, mod_body) == 0,
		"live: @kpx/pak0.pak content matches");
	DeleteFileA (dest);

	/* 5. HTTP 404 -> FAILED, .tmp cleaned, cached as failed for UDP fallback */
	_snprintf (dest, sizeof(dest), "%s\\maps\\missing.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/missing.bsp", dest, 0, NULL, err, sizeof(err)) == 1, "live: start 404 download");
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_FAILED && strstr (err, "404") != NULL, "live: 404 reported FAILED (%s)", err);
	CHECK (!FileExistsWin (dest) && !FileExistsWin (tmpf), "live: 404 left no files behind");
	CHECK (CL_HttpDL_IsFailed ("maps/missing.bsp") == 1, "live: 404 cached in failed list");
	CHECK (CL_HttpDL_Start ("maps/missing.bsp", dest, 0, NULL, err, sizeof(err)) == 0,
		"live: failed file immediately falls back without retrying HTTP");

	/* 6. Bad SHA-256 -> FAILED, .tmp deleted, destination untouched */
	_snprintf (dest, sizeof(dest), "%s\\maps\\badhash.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/badhash.bsp", dest, (unsigned long long)expected_len, bad_sha, err, sizeof(err)) == 1,
		"live: start bad-hash download");
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_FAILED && strstr (err, "SHA-256") != NULL, "live: SHA-256 mismatch caught (%s)", err);
	CHECK (!FileExistsWin (dest) && !FileExistsWin (tmpf), "live: bad SHA-256 cleaned up .http.tmp and never installed dest");

	/* 7. Valid 302 redirect -> DONE */
	_snprintf (dest, sizeof(dest), "%s\\maps\\redir.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/redir.bsp", dest, (unsigned long long)expected_len, good_sha, err, sizeof(err)) == 1,
		"live: start 302 redirect download");
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_DONE && FileExistsWin (dest) && !FileExistsWin (tmpf),
		"live: 302 redirect succeeded (st=%d err=%s)", (int)st, err);
	DeleteFileA (dest);

	/* 8. Redirect loop (>5 hops) -> FAILED */
	_snprintf (dest, sizeof(dest), "%s\\maps\\loop.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/loop.bsp", dest, 0, NULL, err, sizeof(err)) == 1, "live: start redirect loop");
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_FAILED && strstr (err, "redirect") != NULL, "live: redirect loop aborted (%s)", err);
	CHECK (!FileExistsWin (dest) && !FileExistsWin (tmpf), "live: redirect loop left no files");

	/* 9. Redirect to disallowed scheme (file://) -> FAILED */
	_snprintf (dest, sizeof(dest), "%s\\maps\\badredir.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/badredir.bsp", dest, 0, NULL, err, sizeof(err)) == 1, "live: start file:// redirect");
	st = WaitForDownload (5000, &pct, err, sizeof(err));
	CHECK (st == HTTPDL_POLL_FAILED && strstr (err, "bad_scheme") != NULL, "live: file:// redirect blocked (%s)", err);
	CHECK (!FileExistsWin (dest) && !FileExistsWin (tmpf), "live: file:// redirect left no files");

	/* 10. Clean cancellation mid-stream */
	_snprintf (dest, sizeof(dest), "%s\\maps\\slow.bsp", work_dir);
	_snprintf (tmpf, sizeof(tmpf), "%s.http.tmp", dest);
	CHECK (CL_HttpDL_Start ("maps/slow.bsp", dest, 0, NULL, err, sizeof(err)) == 1, "live: start slow download");
	Sleep (120);
	{
		DWORD t0 = GetTickCount ();
		CL_HttpDL_Cancel ();
		DWORD dt = GetTickCount () - t0;
		CHECK (dt < 2000, "live: Cancel returned promptly (%lu ms)", (unsigned long)dt);
		CHECK (!CL_HttpDL_IsActive (), "live: inactive after Cancel");
		CHECK (!FileExistsWin (dest) && !FileExistsWin (tmpf), "live: Cancel cleaned .http.tmp");
	}

	/* 11. Reset clears base_url and failed cache */
	CL_HttpDL_Reset ();
	CHECK (!CL_HttpDL_HasBaseUrl (), "live: Reset cleared base_url");
	CHECK (!CL_HttpDL_IsFailed ("maps/missing.bsp"), "live: Reset cleared failed cache");

	/* Cleanup test dirs */
	{
		char sub[MAX_PATH];
		_snprintf (sub, sizeof(sub), "%s\\maps", work_dir); RemoveDirectoryA (sub);
		_snprintf (sub, sizeof(sub), "%s\\kpx", work_dir);  RemoveDirectoryA (sub);
		RemoveDirectoryA (work_dir);
	}
#else
	(void)port;
#endif
}

int main (int argc, char **argv)
{
	int port = 0;
	int i;

	for (i = 1; i < argc; i++)
	{
		if (strcmp (argv[i], "--port") == 0 && i + 1 < argc)
			port = atoi (argv[++i]);
	}

	TestOfflineValidation ();
	if (port > 0)
		TestLiveLoopback (port);

	CL_HttpDL_Shutdown ();
	printf ("httpdl_test: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
