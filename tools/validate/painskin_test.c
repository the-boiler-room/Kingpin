/*
 * painskin_test.c: Offline unit test and visual PNG audit tool for KPX dynamic
 * pain-skin overlay fallback (src/ref_gl/gl_painskin.c).
 *
 * Tests:
 *   1. Model/body-part classification across all Kingpin & Crash models
 *      (male_thug, female_chick, male_runt, male_vip, punk, whore, shorty,
 *      bald/ski/weld/pony heads, custom player skins, and non-actor rejections).
 *   2. Exact 1:1 (128x256, 256x128) and resampled (256x512, 256x256, 96x96)
 *      alpha-over compositing: base alpha preserved, transparent overlay pixels
 *      untouched, progressive p1 vs p2 distinctness, level=0 no-op.
 *   3. Optional visual audit mode (--audit-dir <dir> --crash-pak1 <pak1> [--crash-pak2 <pak2>]):
 *      reads real Crash skins from PAK archives, composites p1/p2 using the exact
 *      engine code, and writes side-by-side PNG contact sheets for inspection.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_painskin.h"
#include "gl_imgenc.h"

#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); \
		fprintf(stderr, "\n"); \
	} \
} while (0)

static void TestClassify (void)
{
	ps_arch_t arch;
	ps_part_t part;

	CHECK(R_PainSkinClassify("models/actors/thug/body_031.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_BODY, "Crash thug body_031");
	CHECK(R_PainSkinClassify("models/actors/thug/legs_057.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_LEGS, "Crash thug legs_057");
	CHECK(R_PainSkinClassify("models/actors/thug/head_001.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_HEAD, "thug head_001");
	CHECK(R_PainSkinClassify("models/actors/bitch/body_031.tga", &arch, &part) == 1
		&& arch == PS_ARCH_BITCH && part == PS_PART_BODY, "Crash bitch body_031");
	CHECK(R_PainSkinClassify("models/actors/bitch/legs_057.tga", &arch, &part) == 1
		&& arch == PS_ARCH_BITCH && part == PS_PART_LEGS, "Crash bitch legs_057");
	CHECK(R_PainSkinClassify("players/female_chick/head_004.tga", &arch, &part) == 1
		&& arch == PS_ARCH_BITCH && part == PS_PART_HEAD, "female_chick head");
	CHECK(R_PainSkinClassify("models/actors/whore/body_010.tga", &arch, &part) == 1
		&& arch == PS_ARCH_BITCH && part == PS_PART_BODY, "whore body -> bitch");
	CHECK(R_PainSkinClassify("models/actors/runt/body_056.tga", &arch, &part) == 1
		&& arch == PS_ARCH_RUNT && part == PS_PART_BODY, "Crash runt body_056");
	CHECK(R_PainSkinClassify("players/male_runt/legs_002.tga", &arch, &part) == 1
		&& arch == PS_ARCH_RUNT && part == PS_PART_LEGS, "male_runt legs");
	CHECK(R_PainSkinClassify("models/actors/shorty/body_003.tga", &arch, &part) == 1
		&& arch == PS_ARCH_RUNT && part == PS_PART_BODY, "shorty body -> runt");
	CHECK(R_PainSkinClassify("players/male_vip/body_056.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_BODY, "Crash male_vip body_056");
	CHECK(R_PainSkinClassify("players/male_vip/body_gm1.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_BODY, "Crash G-Man body_gm1");
	CHECK(R_PainSkinClassify("players/male_vip/head_gm1.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_HEAD, "Crash G-Man head_gm1");
	CHECK(R_PainSkinClassify("players/male_vip/legs_057.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_LEGS, "Crash male_vip legs_057");
	CHECK(R_PainSkinClassify("models/actors/punk/bald_002.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_HEAD, "punk bald head");
	CHECK(R_PainSkinClassify("players/custom_mob/body_boss.tga", &arch, &part) == 1
		&& arch == PS_ARCH_THUG && part == PS_PART_BODY, "custom player skin fallback to thug");
	CHECK(R_PainSkinClassify("players\\female_chick\\body_001.tga", &arch, &part) == 1
		&& arch == PS_ARCH_BITCH && part == PS_PART_BODY, "backslash path normalization");

	/* Rejections */
	CHECK(R_PainSkinClassify(NULL, &arch, &part) == 0, "reject NULL");
	CHECK(R_PainSkinClassify("*painskin_0_p2", &arch, &part) == 0, "reject synthetic skin");
	CHECK(R_PainSkinClassify("models/weapons/v_colt/body_001.tga", &arch, &part) == 0, "reject weapons");
	CHECK(R_PainSkinClassify("textures/skidrow/body_wall.tga", &arch, &part) == 0, "reject textures");
	CHECK(R_PainSkinClassify("players/male_thug/w_mp5.tga", &arch, &part) == 0, "reject world weapon skin");
}

static int CountDiffPixels (const unsigned char *a, const unsigned char *b, int w, int h)
{
	int i, n = w * h, diff = 0;
	for (i = 0; i < n; i++)
	{
		if (a[i * 4 + 0] != b[i * 4 + 0]
			|| a[i * 4 + 1] != b[i * 4 + 1]
			|| a[i * 4 + 2] != b[i * 4 + 2])
			diff++;
	}
	return diff;
}

static void TestCompositeSizes (void)
{
	const struct {
		int w, h;
		ps_arch_t arch;
		ps_part_t part;
		const char *label;
	} cases[] = {
		{ 128, 256, PS_ARCH_THUG,  PS_PART_BODY, "thug body 128x256 (1:1)" },
		{ 256, 512, PS_ARCH_BITCH, PS_PART_BODY, "bitch body 256x512 (2x Crash)" },
		{ 256, 512, PS_ARCH_RUNT,  PS_PART_BODY, "runt body 256x512 (2x Crash)" },
		{ 128, 256, PS_ARCH_THUG,  PS_PART_LEGS, "thug legs 128x256 (1:1)" },
		{ 256, 512, PS_ARCH_BITCH, PS_PART_LEGS, "bitch legs 256x512 (2x Crash)" },
		{ 256, 128, PS_ARCH_THUG,  PS_PART_HEAD, "male head 256x128 (1:1)" },
		{ 256, 128, PS_ARCH_BITCH, PS_PART_HEAD, "bitch head 256x128 (1:1)" },
		{ 256, 256, PS_ARCH_THUG,  PS_PART_BODY, "male_vip body 256x256" },
		{  96,  96, PS_ARCH_THUG,  PS_PART_LEGS, "male_vip legs 96x96" }
	};
	int c;

	for (c = 0; c < (int)(sizeof(cases) / sizeof(cases[0])); c++)
	{
		size_t sz = (size_t)cases[c].w * (size_t)cases[c].h * 4u;
		unsigned char *base = (unsigned char *)malloc(sz);
		unsigned char *p1 = (unsigned char *)malloc(sz);
		unsigned char *p2 = (unsigned char *)malloc(sz);
		int i, alpha_ok = 1;
		int d1, d2, d12;

		for (i = 0; i < cases[c].w * cases[c].h; i++)
		{
			base[i * 4 + 0] = 180;
			base[i * 4 + 1] = 170;
			base[i * 4 + 2] = 160;
			base[i * 4 + 3] = 240; /* sentinel alpha to verify preservation */
		}
		memcpy(p1, base, sz);
		memcpy(p2, base, sz);

		/* Invalid level 0 must fail and not modify pixels */
		CHECK(R_PainSkinCompositeRGBA(p1, cases[c].w, cases[c].h, cases[c].arch, cases[c].part, 0) == 0,
			"%s: level 0 rejected", cases[c].label);
		CHECK(memcmp(p1, base, sz) == 0, "%s: level 0 untouched", cases[c].label);

		CHECK(R_PainSkinCompositeRGBA(p1, cases[c].w, cases[c].h, cases[c].arch, cases[c].part, 1) == 1,
			"%s: level 1 composited", cases[c].label);
		CHECK(R_PainSkinCompositeRGBA(p2, cases[c].w, cases[c].h, cases[c].arch, cases[c].part, 2) == 1,
			"%s: level 2 composited", cases[c].label);

		d1 = CountDiffPixels(base, p1, cases[c].w, cases[c].h);
		d2 = CountDiffPixels(base, p2, cases[c].w, cases[c].h);
		d12 = CountDiffPixels(p1, p2, cases[c].w, cases[c].h);

		for (i = 0; i < cases[c].w * cases[c].h; i++)
		{
			if (p1[i * 4 + 3] != 240 || p2[i * 4 + 3] != 240)
			{
				alpha_ok = 0;
				break;
			}
		}

		CHECK(alpha_ok, "%s: base alpha preserved", cases[c].label);
		CHECK(d1 > 100 && d1 < cases[c].w * cases[c].h, "%s: p1 modifies blood pixels only (%d)", cases[c].label, d1);
		CHECK(d2 >= d1 && d2 < cases[c].w * cases[c].h, "%s: p2 covers >= p1 (%d vs %d)", cases[c].label, d2, d1);
		CHECK(d12 > 100, "%s: p1 and p2 are visually distinct (%d diff px)", cases[c].label, d12);

		free(base);
		free(p1);
		free(p2);
	}
}

/* Minimal 24/32-bit uncompressed/RLE TGA reader for visual audit from real Crash PAKs */
static unsigned char *DecodeTGAMem (const unsigned char *buf, int len, int *ow, int *oh)
{
	int idlen, cmap, itype, w, h, bpp, desc, topdown, pb;
	const unsigned char *src, *end;
	unsigned char *pix;
	int row, col, y;

	if (!buf || len < 18) return NULL;
	idlen = buf[0]; cmap = buf[1]; itype = buf[2];
	w = buf[12] | (buf[13] << 8);
	h = buf[14] | (buf[15] << 8);
	bpp = buf[16]; desc = buf[17];
	if (cmap != 0 || (itype != 2 && itype != 10) || (bpp != 24 && bpp != 32) || w <= 0 || h <= 0)
		return NULL;
	topdown = (desc & 0x20) ? 1 : 0;
	pb = bpp / 8;
	src = buf + 18 + idlen;
	end = buf + len;
	pix = (unsigned char *)calloc((size_t)w * (size_t)h, 4u);
	if (!pix) return NULL;

	if (itype == 2)
	{
		for (row = 0; row < h; row++)
		{
			y = topdown ? row : (h - 1 - row);
			for (col = 0; col < w; col++)
			{
				unsigned char *d = pix + ((size_t)y * (size_t)w + (size_t)col) * 4u;
				if (end - src < pb) { free(pix); return NULL; }
				d[2] = src[0]; d[1] = src[1]; d[0] = src[2];
				d[3] = (pb == 4) ? src[3] : 255;
				src += pb;
			}
		}
	}
	else
	{
		int total = w * h, idx = 0;
		while (idx < total && src < end)
		{
			unsigned char hdr = *src++;
			int cnt = (hdr & 0x7F) + 1;
			if (hdr & 0x80)
			{
				unsigned char px[4] = { 0, 0, 0, 255 };
				int k;
				if (end - src < pb) { free(pix); return NULL; }
				px[2] = src[0]; px[1] = src[1]; px[0] = src[2];
				if (pb == 4) px[3] = src[3];
				src += pb;
				for (k = 0; k < cnt && idx < total; k++, idx++)
				{
					int r = idx / w, c = idx % w;
					y = topdown ? r : (h - 1 - r);
					memcpy(pix + ((size_t)y * (size_t)w + (size_t)c) * 4u, px, 4);
				}
			}
			else
			{
				int k;
				for (k = 0; k < cnt && idx < total; k++, idx++)
				{
					int r = idx / w, c = idx % w;
					unsigned char *d;
					if (end - src < pb) { free(pix); return NULL; }
					y = topdown ? r : (h - 1 - r);
					d = pix + ((size_t)y * (size_t)w + (size_t)c) * 4u;
					d[2] = src[0]; d[1] = src[1]; d[0] = src[2];
					d[3] = (pb == 4) ? src[3] : 255;
					src += pb;
				}
			}
		}
	}
	*ow = w; *oh = h;
	return pix;
}

static unsigned char *ReadPakTGA (const char *pak_path, const char *entry_name, int *ow, int *oh)
{
	FILE *f = fopen(pak_path, "rb");
	unsigned char hdr[12];
	int dirofs, dirlen, i, count;
	unsigned char *dirbuf;
	unsigned char *res = NULL;

	if (!f) return NULL;
	if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "PACK", 4) != 0)
	{
		fclose(f);
		return NULL;
	}
	dirofs = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | (hdr[7] << 24);
	dirlen = hdr[8] | (hdr[9] << 8) | (hdr[10] << 16) | (hdr[11] << 24);
	count = dirlen / 64;
	dirbuf = (unsigned char *)malloc((size_t)dirlen);
	if (!dirbuf) { fclose(f); return NULL; }
	fseek(f, dirofs, SEEK_SET);
	if ((int)fread(dirbuf, 1, (size_t)dirlen, f) == dirlen)
	{
		for (i = 0; i < count; i++)
		{
			const unsigned char *e = dirbuf + i * 64;
			char name[57];
			memcpy(name, e, 56);
			name[56] = 0;
			if (_stricmp(name, entry_name) == 0)
			{
				int pos = e[56] | (e[57] << 8) | (e[58] << 16) | (e[59] << 24);
				int flen = e[60] | (e[61] << 8) | (e[62] << 16) | (e[63] << 24);
				unsigned char *raw = (unsigned char *)malloc((size_t)flen);
				if (raw)
				{
					fseek(f, pos, SEEK_SET);
					if ((int)fread(raw, 1, (size_t)flen, f) == flen)
						res = DecodeTGAMem(raw, flen, ow, oh);
					free(raw);
				}
				break;
			}
		}
	}
	free(dirbuf);
	fclose(f);
	return res;
}

static void WriteTriptychPNG (const char *out_path, const unsigned char *base,
	const unsigned char *p1, const unsigned char *p2, int w, int h)
{
	int gap = 8;
	int sw = w * 3 + gap * 2;
	int sh = h;
	unsigned char *rgb = (unsigned char *)calloc((size_t)sw * (size_t)sh, 3u);
	int y, x;
	const unsigned char *srcs[3] = { base, p1, p2 };
	int k;

	if (!rgb) return;
	for (y = 0; y < sh; y++)
	{
		for (x = 0; x < sw; x++)
		{
			rgb[(y * sw + x) * 3 + 0] = 28;
			rgb[(y * sw + x) * 3 + 1] = 30;
			rgb[(y * sw + x) * 3 + 2] = 34;
		}
	}
	for (k = 0; k < 3; k++)
	{
		int ox = k * (w + gap);
		for (y = 0; y < h; y++)
		{
			for (x = 0; x < w; x++)
			{
				const unsigned char *s = srcs[k] + (y * w + x) * 4;
				unsigned char *d = rgb + (y * sw + (ox + x)) * 3;
				d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
			}
		}
	}
	CHECK(GL_WriteImage(out_path, rgb, sw, sh, 0, GL_IMG_PNG, 0) != 0, "wrote audit PNG %s", out_path);
	free(rgb);
}

static void RunAuditSheet (const char *pak_path, const char *skin_name, const char *out_png)
{
	int w = 0, h = 0;
	unsigned char *base, *p1, *p2;
	ps_arch_t arch;
	ps_part_t part;
	size_t sz;

	if (!R_PainSkinClassify(skin_name, &arch, &part))
		return;
	base = ReadPakTGA(pak_path, skin_name, &w, &h);
	if (!base)
		return;
	sz = (size_t)w * (size_t)h * 4u;
	p1 = (unsigned char *)malloc(sz);
	p2 = (unsigned char *)malloc(sz);
	memcpy(p1, base, sz);
	memcpy(p2, base, sz);
	CHECK(R_PainSkinCompositeRGBA(p1, w, h, arch, part, 1) == 1, "audit p1 %s", skin_name);
	CHECK(R_PainSkinCompositeRGBA(p2, w, h, arch, part, 2) == 1, "audit p2 %s", skin_name);
	WriteTriptychPNG(out_png, base, p1, p2, w, h);
	free(base);
	free(p1);
	free(p2);
}

int main (int argc, char **argv)
{
	const char *audit_dir = NULL;
	const char *pak1 = NULL;
	const char *pak2 = NULL;
	int i;

	for (i = 1; i + 1 < argc; i++)
	{
		if (strcmp(argv[i], "--audit-dir") == 0) audit_dir = argv[++i];
		else if (strcmp(argv[i], "--crash-pak1") == 0) pak1 = argv[++i];
		else if (strcmp(argv[i], "--crash-pak2") == 0) pak2 = argv[++i];
	}

	TestClassify();
	TestCompositeSizes();

	if (audit_dir && pak1)
	{
		char path[512];
		snprintf(path, sizeof(path), "%s\\crash_thug_body_031_triptych.png", audit_dir);
		RunAuditSheet(pak1, "models/actors/thug/body_031.tga", path);
		snprintf(path, sizeof(path), "%s\\crash_thug_body_056_triptych.png", audit_dir);
		RunAuditSheet(pak1, "models/actors/thug/body_056.tga", path);
		snprintf(path, sizeof(path), "%s\\crash_thug_legs_031_triptych.png", audit_dir);
		RunAuditSheet(pak1, "models/actors/thug/legs_031.tga", path);
		snprintf(path, sizeof(path), "%s\\crash_vip_body_056_triptych.png", audit_dir);
		RunAuditSheet(pak1, "players/male_vip/body_056.tga", path);
	}
	if (audit_dir && pak2)
	{
		char path[512];
		snprintf(path, sizeof(path), "%s\\crash_bitch_body_031_triptych.png", audit_dir);
		RunAuditSheet(pak2, "models/actors/bitch/body_031.tga", path);
		snprintf(path, sizeof(path), "%s\\crash_runt_body_056_triptych.png", audit_dir);
		RunAuditSheet(pak2, "models/actors/runt/body_056.tga", path);
	}

	R_PainSkinFreeOverlays();

	if (g_fails == 0)
	{
		printf("painskin_test: ALL PASSED (%d checks)\n", g_checks);
		return 0;
	}
	fprintf(stderr, "painskin_test: %d FAILURE(S) out of %d checks\n", g_fails, g_checks);
	return 1;
}
