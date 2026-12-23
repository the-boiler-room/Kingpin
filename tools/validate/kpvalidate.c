/*
 * kpvalidate.c: command-line validator for the modder formats (format version 1; design log section 18, moddocs "Validator").
 * It is NOT a second parser: it links the engine's own loaders (gl_rmload.c, gl_rmgltf.c, gl_rmprops.c, gl_rmanim.c) with a stub import
 * table, so it accepts and rejects exactly what the game does and says it in the engine's own words.
 *
 *   kpvalidate [--strict] [--game DIR] PATH...        (--base is a synonym of --game)
 *
 * PATH is a file or a folder (a mod directory, searched recursively). A file is judged inside the game directory tree it lies in: the
 * first path component named models, textures, sprites, pics, hires, env, players or maps starts the game-relative name. --game DIR is
 * the retail install (DIR or DIR\main, loose files and *.pak, read-only): originals of models and images are read from it.
 *
 * Checks: X.glb (a replacement model, against its original), X.<mdx|md2|sp2>.props, X.<tga|png|jpg|pcx>.props, a bare X.props (deprecated
 * or ambiguous), sprites/effects.props, X.frames, replacement images (PNG, JPEG: decode, size, alpha against the original, the JPEG
 * rule) and hires/ layouts; music/ layouts (track names, Ogg Vorbis decoded whole with the engine's own reader, snd_codec.c); sound/
 * WAV files (the engine's whole-file check) and X.ogg replacements (decoded whole; is there an original X.wav).
 *
 * Output: one line per finding, `file:line: error|warning: message` (line 0: not a line of a text file).
 * Exit code: 0 ok (warnings allowed), 1 warnings under --strict, 2 errors. Under --strict a glTF feature the loader ignores is an error.
 */
#include <stdarg.h>
#include <ctype.h>
#include <windows.h>
#include "gl_local.h"
#include "gl_rmodel.h"
#include "../../src/engine/client/cl_animcore.h"
#include "stb_image.h"
#include "../../src/engine/client/snd_codec.h"
#include "../../src/engine/client/snd_set.h"
#include "../../src/engine/client/cl_casingcore.h"

#define NUMVERTEXNORMALS	162
float	r_avertexnormals[NUMVERTEXNORMALS][3] = {
#include "anorms.h"
};

refimport_t	ri;

void *Hunk_Alloc (int size) { return calloc (1, size); }

void Com_sprintf (char *dest, int size, char *fmt, ...)
{
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (dest, size, fmt, ap);
	va_end (ap);
	dest[size - 1] = 0;
}

unsigned char *GL_DecodeImage (const unsigned char *buf, int len, int *width, int *height, const char **reason);

void Mdl_TestInit (void) { }
void Mdl_TestShutdown (void) { }

//=============================================================================
// findings

static int		opt_strict;
static int		opt_report;		// --report: the loudness figures of every sound set (design log 21.7)
static int		n_errors, n_warnings;
static char		cur_file[512];		// the file being judged (disk path): what a message with no file of its own is about

#define MAX_SEEN	20000
static unsigned	seen[MAX_SEEN];
static int		n_seen;

static unsigned Hash (const char *s)
{
	unsigned	h = 2166136261u;

	while (*s)
		h = (h ^ (unsigned char)*s++) * 16777619u;
	return h;
}

static void Finding (int err, const char *file, int line, const char *fmt, ...)
{
	char		msg[600], out[1200];
	va_list		ap;
	unsigned	h;
	int			i;

	va_start (ap, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = 0;
	_snprintf (out, sizeof(out) - 1, "%s:%i: %s: %s", file && file[0] ? file : cur_file, line, err == 2 ? "note" : err ? "error" : "warning", msg);
	out[sizeof(out) - 1] = 0;
	h = Hash (out);
	for (i = 0; i < n_seen; i++)
		if (seen[i] == h)
			return;		// the same finding twice (a model's props are read both as a file and as part of the model)
	if (n_seen < MAX_SEEN)
		seen[n_seen++] = h;
	if (err == 2)
		;			// a note (RMD_NOTE): information, no exit code
	else if (err)
		n_errors++;
	else
		n_warnings++;
	printf ("%s\n", out);
}

//=============================================================================
// paths

static void Slashes (char *s)
{
	for (; *s; s++)
		if (*s == '\\')
			*s = '/';
}

static int HasPrefixI (const char *s, const char *p)
{
	return !_strnicmp (s, p, strlen (p));
}

static int EndsWithI (const char *s, const char *e)
{
	size_t	a = strlen (s), b = strlen (e);

	return a >= b && !_stricmp (s + a - b, e);
}

static const char *const tops[] = { "models", "textures", "sprites", "pics", "hires", "env", "players", "maps", "music", "sound" };

// the offset in rel (a path below a folder or an absolute path) where the game-relative name starts, or -1
static int GameNameStart (const char *p)
{
	int		i;

	for (i = 0; p[i]; i++)
		if (i == 0 || p[i - 1] == '/')
		{
			int		t;

			for (t = 0; t < (int)(sizeof(tops) / sizeof(tops[0])); t++)
			{
				size_t	n = strlen (tops[t]);

				if (!_strnicmp (p + i, tops[t], n) && p[i + n] == '/')
					return i;
			}
		}
	return -1;
}

//=============================================================================
// the virtual file system: the roots of the files being judged (rank 1), then the retail game directory and its paks (rank 0)

#define MAX_ROOTS	32
static char		roots[MAX_ROOTS][512];
static int		n_roots;
static char		game_dir[512];

typedef struct
{
	char	name[64];
	int		ofs, len;
	int		pak;
} pakent_t;

static char		pak_names[16][512];
static int		n_paks;
static pakent_t	*pak_ents;
static int		n_pak_ents;

static void AddRoot (const char *root)
{
	int		i;

	for (i = 0; i < n_roots; i++)
		if (!_stricmp (roots[i], root))
			return;
	if (n_roots < MAX_ROOTS)
		strcpy (roots[n_roots++], root);
}

static int ReadWhole (const char *path, void **buf)
{
	FILE	*f = fopen (path, "rb");
	long	len;

	if (!f)
		return -1;
	fseek (f, 0, SEEK_END);
	len = ftell (f);
	fseek (f, 0, SEEK_SET);
	if (len < 0)
	{
		fclose (f);
		return -1;
	}
	if (buf)
	{
		*buf = malloc (len + 1);
		if (!*buf || fread (*buf, 1, len, f) != (size_t)len)
		{
			fclose (f);
			return -1;
		}
		((char *)*buf)[len] = 0;
	}
	fclose (f);
	return (int)len;
}

static void LoadPaks (void)
{
	WIN32_FIND_DATAA	fd;
	HANDLE				h;
	char				pat[600];

	_snprintf (pat, sizeof(pat), "%s/*.pak", game_dir);
	h = FindFirstFileA (pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		FILE	*f;
		char	hdr[12], path[600];
		int		ofs, len, n, i;

		if (n_paks >= 16)
			break;
		_snprintf (path, sizeof(path), "%s/%s", game_dir, fd.cFileName);
		f = fopen (path, "rb");
		if (!f)
			continue;
		if (fread (hdr, 1, 12, f) != 12 || memcmp (hdr, "PACK", 4))
		{
			fclose (f);
			continue;
		}
		memcpy (&ofs, hdr + 4, 4);
		memcpy (&len, hdr + 8, 4);
		n = len / 64;
		pak_ents = (pakent_t *)realloc (pak_ents, (n_pak_ents + n) * sizeof(pakent_t));
		fseek (f, ofs, SEEK_SET);
		for (i = 0; i < n; i++)
		{
			char	e[64];
			pakent_t	*pe = &pak_ents[n_pak_ents];

			if (fread (e, 1, 64, f) != 64)
				break;
			memcpy (pe->name, e, 56);
			pe->name[55] = 0;
			Slashes (pe->name);
			memcpy (&pe->ofs, e + 56, 4);
			memcpy (&pe->len, e + 60, 4);
			pe->pak = n_paks;
			n_pak_ents++;
		}
		fclose (f);
		strcpy (pak_names[n_paks++], path);
	} while (FindNextFileA (h, &fd));
	FindClose (h);
}

// where a name is: rank 1 and a disk path (a root), 0 and a disk path (the game directory), 0 and a pak entry, -1 not found
static int Find (const char *name, char *path, size_t size, pakent_t **pe)
{
	int		i;
	FILE	*f;

	if (pe)
		*pe = NULL;
	for (i = 0; i < n_roots; i++)
	{
		_snprintf (path, size, "%s/%s", roots[i], name);
		f = fopen (path, "rb");
		if (f)
		{
			fclose (f);
			return 1;
		}
	}
	if (game_dir[0])
	{
		_snprintf (path, size, "%s/%s", game_dir, name);
		f = fopen (path, "rb");
		if (f)
		{
			fclose (f);
			return 0;
		}
		for (i = 0; i < n_pak_ents; i++)
			if (!_stricmp (pak_ents[i].name, name))
			{
				_snprintf (path, size, "%s", pak_names[pak_ents[i].pak]);
				if (pe)
					*pe = &pak_ents[i];
				return 0;
			}
	}
	return -1;
}

static int Stub_LoadFile (char *name, void **buf)
{
	char		path[1024];
	pakent_t	*pe;

	if (buf)
		*buf = NULL;
	if (Find (name, path, sizeof(path), &pe) < 0)
		return -1;
	if (pe)
	{
		FILE	*f;

		if (!buf)
			return pe->len;
		f = fopen (path, "rb");
		if (!f)
			return -1;
		*buf = malloc (pe->len + 1);
		fseek (f, pe->ofs, SEEK_SET);
		if (!*buf || fread (*buf, 1, pe->len, f) != (size_t)pe->len)
		{
			fclose (f);
			free (*buf);
			*buf = NULL;
			return -1;
		}
		((char *)*buf)[pe->len] = 0;
		fclose (f);
		return pe->len;
	}
	return ReadWhole (path, buf);
}

static void Stub_FreeFile (void *buf) { free (buf); }

static int Stub_FileGamedir (char *name)
{
	char	path[1024];

	return Find (name, path, sizeof(path), NULL);
}

// the disk path a game-relative name (a message's file) stands for, else the name itself
static const char *DiskName (const char *name, char *out, size_t size)
{
	pakent_t	*pe;

	if (Find ((char *)name, out, size, &pe) >= 0 && !pe)
		return out;
	return name;
}

static void Stub_Con_Printf (int level, char *fmt, ...) { }
static void Stub_Sys_Error (int level, char *fmt, ...)
{
	char		msg[400];
	va_list		ap;

	va_start (ap, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = 0;
	Finding (1, NULL, 0, "%s", msg);
}

static cvar_t	cv_one;

static cvar_t *Stub_Cvar_Get (char *name, char *value, int flags)
{
	cv_one.value = (float)atof (value);
	return &cv_one;
}

//=============================================================================
// the engine's diagnostics

static void Diag (int severity, const char *file, int line, const char *msg)
{
	char	disk[600];
	int		err = severity == RMD_NOTE ? 2 : severity == RMD_ERROR || (severity == RMD_IGNORED && opt_strict);

	if (!file || !file[0] || !strcmp (file, cur_file))
		file = cur_file;
	else
		file = DiskName (file, disk, sizeof(disk));
	Finding (err, file, line, "%s%s", severity == RMD_DEPRECATED ? "deprecated: " : severity == RMD_IGNORED ? "ignored: " : "", msg);
}

// RM_PropsParse and friends: "LABEL line N: reason", "LABEL rejected: ..." (a summary of lines already reported), other text
static void PropsReport (const char *msg)
{
	const char	*p = strstr (msg, " line ");
	char		file[300];
	int			line = 0, n;

	if (strstr (msg, " rejected: ") && strstr (msg, "none of the file is applied"))
		return;
	if (p && sscanf (p + 6, "%d%n", &line, &n) == 1 && p[6 + n] == ':' && (size_t)(p - msg) < sizeof(file))
	{
		const char	*why = p + 6 + n + 1;
		char		disk[600];

		memcpy (file, msg, p - msg);
		file[p - msg] = 0;
		while (*why == ' ')
			why++;
		Finding (!strstr (why, "(line ignored"), DiskName (file, disk, sizeof(disk)), line, "%s", why);
		return;
	}
	Finding (!strstr (msg, "ignored"), cur_file, 0, "%s", msg);
}

//=============================================================================
// models

static rmodel_t *LoadOriginal (const char *base, char *name, size_t namesize, rm_arena_t *a)
{
	static const char *const ext[2] = { ".mdx", ".md2" };
	int			k;

	for (k = 0; k < 2; k++)
	{
		void		*buf = NULL;
		int			len;
		rm_error_t	err;
		rmodel_t	*rm;

		_snprintf (name, namesize, "%s%s", base, ext[k]);
		len = Stub_LoadFile (name, &buf);
		if (len <= 0)
			continue;
		RM_ArenaInit (a, 0);
		memset (&err, 0, sizeof(err));
		rm = RM_Load (a, name, (const byte *)buf, len, 0, &err);
		free (buf);
		if (!rm)
		{
			Finding (1, NULL, 0, "the original model %s is rejected: %s", name, err.drop_msg);
			return NULL;
		}
		return rm;
	}
	return NULL;
}

static void ReportAnim (const char *model, const char *msg)
{
	char		side[300], disk[600];
	const char	*p = strstr (msg, " line ");
	int			line = 0, n;

	_snprintf (side, sizeof(side), "%.*s.frames", (int)strlen (model) - 4, model);
	if (p && sscanf (p + 6, "%d%n", &line, &n) == 1 && p[6 + n] == ':')
		Finding (1, DiskName (side, disk, sizeof(disk)), line, "%s", p + 6 + n + 1 + (p[6 + n + 1] == ' '));
	else
		Finding (1, DiskName (side, disk, sizeof(disk)), 0, "%s", msg);
}

// design 20.4: images a glTF file or a texture .props (normal texture) reads by path (no "no original" warning)
#define MAX_GLTF_IMAGES	512
static char		gltf_images[MAX_GLTF_IMAGES][MAX_QPATH];
static int		n_gltf_images;

static void NoteExtraImage (const char *path)
{
	int		i;

	if (!path || !path[0])
		return;
	for (i = 0; i < n_gltf_images; i++)
		if (!_stricmp (gltf_images[i], path))
			return;
	if (n_gltf_images < MAX_GLTF_IMAGES)
		_snprintf (gltf_images[n_gltf_images++], MAX_QPATH - 1, "%s", path);
}

static void NoteGltfImages (const rmodel_t *g)
{
	int		m, k;

	for (m = 0; m < g->num_materials; m++)
		for (k = 0; k < RM_TEX_SLOTS; k++)
			if (g->materials[m].src_path[k][0])
				NoteExtraImage (g->materials[m].src_path[k]);
}

static int IsGltfImage (const char *rel)
{
	int		i;

	for (i = 0; i < n_gltf_images; i++)
		if (!_stricmp (gltf_images[i], rel))
			return 1;
	return 0;
}

// design 22.2: the images of the materials with shading = pbr, decoded and checked as the engine does when it uploads them (gl_model.c,
// Mod_PbrImages): the normal map's content (errors), a single-channel metallic-roughness image (warning), the files the .props names
static int PbrFileOk (const char *path)
{
	char	p[600], alt[320];
	int		n = (int)strlen (path);

	if (Find (path, p, sizeof(p), NULL) >= 0)
		return 1;
	if (n > 4 && (EndsWithI (path, ".tga") || EndsWithI (path, ".pcx")))
	{
		_snprintf (alt, sizeof(alt), "%.*s.png", n - 4, path);
		if (Find (alt, p, sizeof(p), NULL) >= 0)
			return 1;
		_snprintf (alt, sizeof(alt), "%.*s.jpg", n - 4, path);
		if (Find (alt, p, sizeof(p), NULL) >= 0)
			return 1;
	}
	return 0;
}

static void CheckPbrImages (const rmodel_t *g, const char *name, const byte *glb)
{
	char	label[300];
	int		m, s, k;

	if (!RM_GltfName (name, label, sizeof(label)))
		_snprintf (label, sizeof(label), "%s", name);
	for (m = 0; m < g->num_mats; m++)
	{
		const rm_matprops_t	*mp = &g->mats[m];
		const rm_material_t	*mat = (m > 0 && m <= g->num_materials) ? &g->materials[m - 1] : NULL;

		if (mp->shading != RMP_SHADING_PBR)
			continue;
		if (mp->skin == RMP_SKIN_PATH && !PbrFileOk (mp->skin_path))
			Finding (1, NULL, 0, "skin %s: no such file", mp->skin_path);
		for (k = 0; k < mp->num_skinvars; k++)
			if (!PbrFileOk (mp->skinvars[k].path))
				Finding (1, NULL, 0, "skin N %s: no such file", mp->skinvars[k].path);
		if (mp->mr == RMP_MR_PATH && !PbrFileOk (mp->mr_path))
			Finding (1, NULL, 0, "mr texture %s: no such file", mp->mr_path);
		if (mp->env == RMP_ENV_PATH && !PbrFileOk (mp->env_path))
			Finding (1, NULL, 0, "env %s: no such file", mp->env_path);
		if (!mat)
			continue;
		for (s = 0; s < 2; s++)
		{
			int			slot = s ? RM_TEX_MR : RM_TEX_NORMAL;
			int			ofs = s ? mat->mr_ofs : mat->nrm_ofs, len = s ? mat->mr_len : mat->nrm_len, w, h;
			void		*fbuf = NULL;
			const byte	*bytes = NULL;
			const char	*reason = NULL;
			byte		*px;

			if (s && mp->mr != RMP_MR_EMBEDDED)
				continue;
			if (ofs >= 0 && glb)
				bytes = glb + ofs;
			else if (mat->src_ptr[slot])
				bytes = mat->src_ptr[slot];
			else if (mat->src_path[slot][0] && (len = Stub_LoadFile ((char *)mat->src_path[slot], &fbuf)) > 0)
				bytes = (const byte *)fbuf;
			if (!bytes)
				continue;
			px = GL_DecodeImage (bytes, len, &w, &h, &reason);
			free (fbuf);
			if (!px)
			{
				Finding (1, NULL, 0, "material '%s': an image does not decode: %s", mat->name[0] ? mat->name : "(unnamed)", reason ? reason : "unknown error");
				continue;
			}
			RM_PbrImageCheck (label, mat->name[0] ? mat->name : "(unnamed)", slot, px, w, h);
			free (px);
		}
	}
}

// X.glb: the replacement against its original, then its X.mdx.props and X.frames the way the engine reads them for the replacement
static void CheckGlb (const char *rel, const char *disk)
{
	char		base[300], name[300];
	rm_arena_t	oa, ga;
	rmodel_t	*o, *g;
	rm_error_t	err;
	void		*buf = NULL;
	int			len;

	_snprintf (base, sizeof(base), "%.*s", (int)strlen (rel) - (EndsWithI (rel, ".gltf") ? 5 : 4), rel);
	{
		// design 20.4: X.glb and X.gltf in one folder: the engine uses neither
		char	other[320], p2[600];

		_snprintf (other, sizeof(other), "%s%s", base, EndsWithI (rel, ".gltf") ? ".glb" : ".gltf");
		if (Find (other, p2, sizeof(p2), NULL) >= 0 && EndsWithI (rel, ".gltf"))
		{
			Finding (1, NULL, 0, "both %s.glb and %s.gltf: the engine uses neither (remove one)", base, base);
			return;
		}
		if (Find (other, p2, sizeof(p2), NULL) >= 0)
			return;		// (reported once, with the .gltf)
	}
	{
		int		said = n_errors + n_warnings;

		o = LoadOriginal (base, name, sizeof(name), &oa);
		if (!o && n_errors + n_warnings != said)
			return;			// the original exists and was reported
	}
	len = ReadWhole (disk, &buf);
	if (len <= 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	if (!o)
	{
		// design 20.5: no original: a glTF-only model, judged as the engine loads one (its synthetic original). Modern clients draw it; servers
		// (hit boxes) and 1999 clients need the X.mdx that tools/models/gltf2mdx.py bakes from it
		_snprintf (name, sizeof(name), "%s.mdx", base);
		RM_ArenaInit (&oa, 0);
		memset (&err, 0, sizeof(err));
		o = RM_GltfOrigin (&oa, name, (const byte *)buf, len, &err);
		if (!o)
		{
			free (buf);
			Finding (1, NULL, 0, "%s", err.drop_msg);
			return;
		}
		Finding (0, NULL, 0, "no %s.mdx or %s.md2: a glTF-only model (%i frames, %i sub-object(s)), drawn by modern clients only; servers (hit boxes) and 1999 clients need the .mdx that tools/models/gltf2mdx.py bakes from it%s",
			base, base, o->num_frames, o->num_objects, game_dir[0] ? "" : " (or give the retail install with --game DIR if it replaces a stock model)");
	}
	RM_ArenaInit (&ga, 0);
	memset (&err, 0, sizeof(err));
	g = RM_LoadGltf (&ga, name, o, (const byte *)buf, len, 0, &err);
	if (!g)
	{
		free (buf);
		Finding (1, NULL, 0, "%s", err.drop_msg);
		return;
	}
	NoteGltfImages (g);
	{
		char	msg[400];
		int		bad = RM_PropsResolve (g, name, 0);		// reports through PropsReport: the model's .props

		(void)bad;
		RM_GltfColourCheck (g, name);
		CheckPbrImages (g, name, (const byte *)buf);	// design 22.2
		RM_PbrCheck (g, name);
		free (buf);
		msg[0] = 0;
		if (RM_AnimAttach (g, name, msg, sizeof(msg)) < 0)
			ReportAnim (name, msg);
	}
}

// X.<mdx|md2|sp2>.props, X.<tga|png|jpg|pcx>.props, sprites/effects.props, a bare X.props
//=============================================================================
// sound sets (design log 21): sound/X.wav.props, parsed by the engine's own snd_set.c

static void SetReport (void *ctx, int warn, const char *file, int line, const char *text)
{
	(void)ctx;
	(void)file;
	Finding (warn ? 0 : 1, NULL, line, "%s", text);
}

// the file the engine plays for a sound name: X.ogg or X.mp3 beside a requested X.wav, else the name itself; NULL if none exists
static const char *SoundFile (const char *name, char *out, size_t size)
{
	char	p[600];
	size_t	n = strlen (name);

	if (n > 4 && EndsWithI (name, ".wav"))
	{
		char	ogg[300], mp3[300];
		int		ro, rm;

		_snprintf (ogg, sizeof(ogg), "sound/%.*s.ogg", (int)(n - 4), name);
		_snprintf (mp3, sizeof(mp3), "sound/%.*s.mp3", (int)(n - 4), name);
		ro = Find (ogg, p, sizeof(p), NULL);
		rm = Find (mp3, p, sizeof(p), NULL);
		if (ro >= 0 && (rm < 0 || ro >= rm))
		{
			_snprintf (out, size, "%s", ogg);
			return out;
		}
		if (rm >= 0)
		{
			_snprintf (out, size, "%s", mp3);
			return out;
		}
	}
	_snprintf (out, size, "sound/%s", name);
	return Find (out, p, sizeof(p), NULL) >= 0 ? out : NULL;
}

// ss_fileinfo_t: the layer file decoded by the engine's readers
static int SetFileInfo (void *ctx, const char *name, ss_file_t *out)
{
	char			file[300];
	void			*buf = NULL;
	int				len;
	const char		*why;
	snd_wavinfo_t	w;

	(void)ctx;
	if (!SoundFile (name, file, sizeof(file)))
		return 0;
	out->found = 1;
	len = Stub_LoadFile (file, &buf);
	if (len < 0 || !buf)
	{
		out->refused = "it cannot be read";
		return 0;
	}
	if (EndsWithI (file, ".ogg") || EndsWithI (file, ".mp3"))
	{
		float	*pcm = NULL;

		why = EndsWithI (file, ".mp3")
			? SND_Mp3Decode ((const unsigned char *)buf, len, &pcm, &out->frames, &out->channels, &out->rate)
			: SND_OggDecode ((const unsigned char *)buf, len, &pcm, &out->frames, &out->channels, &out->rate);
		free (pcm);
		out->loopstart = -1;
		if (!why && EndsWithI (name, ".wav"))
		{
			// an Ogg / MP3 replacement takes the original's loop point (design log 19.3)
			char	orig[300];
			void	*ob = NULL;
			int		ol;

			_snprintf (orig, sizeof(orig), "sound/%s", name);
			ol = Stub_LoadFile (orig, &ob);
			if (ol > 0 && ob && !SND_WavInfo ((const unsigned char *)ob, ol, &w) && w.loopstart >= 0)
				out->loopstart = 0;
			free (ob);
		}
	}
	else
	{
		why = SND_WavInfo ((const unsigned char *)buf, len, &w);
		out->frames = w.frames;
		out->channels = w.channels;
		out->rate = w.rate;
		out->loopstart = w.loopstart;
	}
	free (buf);
	if (why)
	{
		static char	reason[300];

		_snprintf (reason, sizeof(reason) - 1, "%s", why);
		reason[sizeof(reason) - 1] = 0;
		out->refused = reason;
		return 0;
	}
	return 1;
}

/*
design log 21.7: the loudness report of a set. For each way the set can sound (the listener's own sound or another's, indoors or outdoors), the layers
that can play there are mixed as they would play at their loudest: each layer's loudest file (by peak) at its highest `volume`, after its `delay`,
at the distance where the layers' fade gains add up to the most (0 for the listener's own sound: the worst point of a crossfade). Peak: the sum of the layers' sample peaks times their gains (every channel; the worst alignment). Loudness: the
largest RMS over 400 ms windows (every 100 ms) of the mono mix at 22050 Hz, in dBFS, unweighted (a short-term level; not ITU-R BS.1770, which needs
K-weighting and gating that this tool does not implement). The original is measured the same way. Warnings: a peak above 0 dBFS (the mixer clamps,
it does not limit), a loudness more than 6 dB from the original. `--report` prints the figures as a note.
*/
#define SET_RATE	22050

typedef struct { float *mono; int n; float peak; } setaudio_t;

static int SetAudio (const char *name, setaudio_t *a)
{
	char			file[300];
	void			*buf = NULL;
	int				len, frames = 0, ch = 0, rate = 0, i, c;
	float			*pcm = NULL, *rs = NULL;
	snd_wavinfo_t	w;

	memset (a, 0, sizeof(*a));
	if (!SoundFile (name, file, sizeof(file)))
		return 0;
	len = Stub_LoadFile (file, &buf);
	if (len < 0 || !buf)
		return 0;
	if (EndsWithI (file, ".ogg"))
	{
		if (SND_OggDecode ((const unsigned char *)buf, len, &pcm, &frames, &ch, &rate))
			pcm = NULL;
	}
	else if (EndsWithI (file, ".mp3"))
	{
		if (SND_Mp3Decode ((const unsigned char *)buf, len, &pcm, &frames, &ch, &rate))
			pcm = NULL;
	}
	else if (!SND_WavInfo ((const unsigned char *)buf, len, &w))
	{
		pcm = SND_WavFloats ((const unsigned char *)buf, &w);
		frames = w.frames;
		ch = w.channels;
		rate = w.rate;
	}
	free (buf);
	if (!pcm)
		return 0;
	for (i = 0; i < frames * ch; i++)
		if (fabs (pcm[i]) > a->peak)
			a->peak = (float)fabs (pcm[i]);
	if (rate != SET_RATE)
	{
		frames = SND_Resample (pcm, frames, ch, rate, SET_RATE, &rs);
		free (pcm);
		pcm = rs;
		if (!pcm)
			return 0;
	}
	a->mono = (float *)malloc (sizeof(float) * (frames > 0 ? frames : 1));
	a->n = frames;
	for (i = 0; i < frames; i++)
	{
		float	s = 0;

		for (c = 0; c < ch; c++)
			s += pcm[i * ch + c];
		a->mono[i] = s / ch;
	}
	free (pcm);
	return 1;
}

static double SetLoudness (const float *x, int n)
{
	int		win = SET_RATE * 4 / 10, hop = SET_RATE / 10, i, k;
	double	best = 0;

	if (n < win)
		win = n;
	for (i = 0; i + win <= n || i == 0; i += hop)
	{
		double	e = 0;

		for (k = 0; k < win && i + k < n; k++)
			e += (double)x[i + k] * x[i + k];
		e = win > 0 ? sqrt (e / win) : 0;
		if (e > best)
			best = e;
		if (i + win >= n)
			break;
	}
	return best > 0 ? 20 * log10 (best) : -200;
}

static void SetLoudnessReport (const ss_set_t *set, const char *self)
{
	static const char	*persp4[4] = { "own, indoors", "own, outdoors", "another's, indoors", "another's, outdoors" };
	static const char	*persp2[4] = { "own", "", "another's", "" };
	const char			**persp = persp4;
	int					uses_env = 0;
	setaudio_t			orig, best[SS_MAX_LAYERS];
	int					l, f, p;
	double				lo, worst_peak = -200, worst_dev = 0;
	int					wp = -1, wd = -1;
	char				note[600];
	int					n = 0;

	if (!SetAudio (self, &orig))
		return;
	lo = SetLoudness (orig.mono, orig.n);
	for (l = 0; l < set->nlayers; l++)
	{
		const ss_layer_t	*L = &set->layers[l];

		memset (&best[l], 0, sizeof(best[l]));
		for (f = 0; f < L->nfiles; f++)
		{
			setaudio_t	a;

			if (!SetAudio (L->files[f], &a))
				continue;
			if (a.peak >= best[l].peak)
			{
				free (best[l].mono);
				best[l] = a;
			}
			else
				free (a.mono);
		}
	}
	note[0] = 0;
	for (l = 0; l < set->nlayers; l++)
		uses_env |= set->layers[l].env != SS_ENV_ANY;
	if (!uses_env)
		persp = persp2;		// indoors and outdoors sound the same: two figures, not four
	for (p = 0; p < 4; p++)
	{
		if (!uses_env && (p & 1))
			continue;
		int		own = p < 2, env = (p & 1) ? SS_OUTDOOR : SS_INDOOR, len = 0, any = 0;
		double	peak = 0, loud, pdb;
		float	*mix, dist = 0, dd;

		// the distance where the layers' fades add up to the most (0 for the listener's own sound): the worst case of a crossfade
		if (!own)
			for (dd = 0; dd <= 4096; dd += 4)
			{
				double	sum = 0;

				for (l = 0; l < set->nlayers; l++)
				{
					const ss_layer_t	*L = &set->layers[l];

					if (SS_LayerCanPlay (L, own) && (L->env == SS_ENV_ANY || L->env == env) && best[l].mono)
						sum += best[l].peak * SS_DbToGain (L->vol[1]) * SS_FadeGain (L, dd);
				}
				if (sum > peak)
				{
					peak = sum;
					dist = dd;
				}
			}
		peak = 0;

		for (l = 0; l < set->nlayers; l++)
		{
			const ss_layer_t	*L = &set->layers[l];
			int					d = (int)(L->delay_ms * SET_RATE * 0.001f + 0.5f);

			if (!SS_LayerCanPlay (L, own) || (L->env != SS_ENV_ANY && L->env != env) || !best[l].mono)
				continue;
			if (d + best[l].n > len)
				len = d + best[l].n;
		}
		mix = (float *)calloc (len > 0 ? len : 1, sizeof(float));
		for (l = 0; l < set->nlayers; l++)
		{
			const ss_layer_t	*L = &set->layers[l];
			int					d = (int)(L->delay_ms * SET_RATE * 0.001f + 0.5f), i;
			float				g = SS_DbToGain (L->vol[1]) * SS_FadeGain (L, dist);

			if (!SS_LayerCanPlay (L, own) || (L->env != SS_ENV_ANY && L->env != env) || !best[l].mono || !(g > 0))
				continue;
			any = 1;
			peak += best[l].peak * g;
			for (i = 0; i < best[l].n; i++)
				mix[d + i] += best[l].mono[i] * g;
		}
		if (any)
		{
			loud = SetLoudness (mix, len);
			pdb = peak > 0 ? 20 * log10 (peak) : -200;
			if (pdb > worst_peak)
			{
				worst_peak = pdb;
				wp = p;
			}
			if (fabs (loud - lo) > fabs (worst_dev))
			{
				worst_dev = loud - lo;
				wd = p;
			}
			n += _snprintf (note + n, sizeof(note) - n, own || dist == 0 ? "%s%s: peak %+.1f dBFS, loudness %.1f dBFS" : "%s%s: peak %+.1f dBFS, loudness %.1f dBFS (at %.0f units)",
				n ? "; " : "", persp[p], pdb, loud, dist);
		}
		free (mix);
	}
	if (wp >= 0 && worst_peak > 0.005)
		Finding (0, NULL, 0, "the layers can sum to a peak of %+.1f dBFS (%s, loudest files at their highest volume): the mixer clamps, so it can clip", worst_peak, persp[wp]);
	if (wd >= 0 && fabs (worst_dev) > 6.0)
		Finding (0, NULL, 0, "loudness %+.1f dB against the original (%s; the largest 400 ms RMS, %.1f dBFS for the original): more than 6 dB", worst_dev, persp[wd], lo);
	if (opt_report)
		Finding (2, NULL, 0, "loudness report: original %.1f dBFS (peak %+.1f dBFS); %s", lo, orig.peak > 0 ? 20 * log10 (orig.peak) : -200.0, note);
	free (orig.mono);
	for (l = 0; l < set->nlayers; l++)
		free (best[l].mono);
}

static void CheckSoundSet (const char *rel, const char *disk)
{
	static ss_set_t	set;
	char		self[300], file[300];
	void		*buf = NULL;
	int			len;

	len = ReadWhole (disk, &buf);
	if (len < 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	_snprintf (self, sizeof(self), "%.*s", (int)strlen (rel) - 6 - 6, rel + 6);		// sound/X.wav.props -> X.wav
	if (!EndsWithI (self, ".wav") && !EndsWithI (self, ".ogg") && !EndsWithI (self, ".mp3"))
	{
		Finding (0, NULL, 0, "not named after a sound (sound/X.wav.props, or X.ogg.props / X.mp3.props for a sound asked for by that name): the engine does not read it");
		free (buf);
		return;
	}
	if (!SoundFile (self, file, sizeof(file)))
		Finding (1, NULL, 0, "no original sound/%s%s: a set describes an existing sound (it is what 1999 clients and a rejected set play)", self,
			game_dir[0] ? "" : " (give the retail install with --game DIR)");
	SS_Parse ((const char *)buf, len, rel, self, &set, SetReport, NULL);
	free (buf);
	if (set.errors)
		return;
	if (set.use[0])
	{
		char	tp[300];
		void	*tb = NULL;
		int		tl;

		if (!SoundFile (set.use, file, sizeof(file)))
		{
			Finding (1, NULL, set.use_line, "'use': sound/%s does not exist or does not load", set.use);
			return;
		}
		_snprintf (tp, sizeof(tp), "sound/%s.props", set.use);
		tl = Stub_LoadFile (tp, &tb);
		if (tl < 0 || !tb)
			Finding (1, NULL, set.use_line, "'use': sound/%s has no set (no sound/%s.props, or it was rejected)", set.use, set.use);
		else
		{
			static ss_set_t	t;

			if (SS_Parse ((const char *)tb, tl, tp, set.use, &t, NULL, NULL))
				Finding (1, NULL, set.use_line, "'use': sound/%s has no set (no sound/%s.props, or it was rejected)", set.use, set.use);
			else if (t.use[0])
				Finding (1, NULL, set.use_line, "'use': sound/%s is itself a 'use' of another sound (no chains: name the sound that holds the set)", set.use);
		}
		free (tb);
		return;
	}
	if (!SS_CheckFiles (&set, rel, SetFileInfo, NULL, opt_strict, SetReport, NULL))
		SetLoudnessReport (&set, self);
}

// X.eject (design log 23): parsed by the engine's own cl_casingcore.c; the files it names must exist; and the X.frames beside it must have an eject event
static void EjReport (void *ctx, int warn, const char *file, int line, const char *text)
{
	(void)ctx;
	(void)file;
	Finding (warn ? 0 : 1, NULL, line, "%s", text);
}

static int EjExists (void *ctx, int kind, const char *name)
{
	char	p[600], s[200];
	size_t	n = strlen (name);

	(void)ctx;
	if (kind == 1)
	{
		_snprintf (s, sizeof(s), "sound/%s", name);
		return SoundFile (s + 6, p, sizeof(p)) != NULL;
	}
	if (Find ((char *)name, p, sizeof(p), NULL) >= 0)
		return 1;
	if (n > 4 && (EndsWithI (name, ".mdx") || EndsWithI (name, ".md2")))
	{
		_snprintf (s, sizeof(s), "%.*s.glb", (int)n - 4, name);
		if (Find (s, p, sizeof(p), NULL) >= 0)
			return 1;
		_snprintf (s, sizeof(s), "%.*s.gltf", (int)n - 4, name);
		return Find (s, p, sizeof(p), NULL) >= 0;
	}
	return 0;
}

static int EjUse (void *ctx, const char *path, char *buf, int bufsize)
{
	char	full[600], *b = NULL;
	int		n;

	if (strchr (path, '/'))
		_snprintf (full, sizeof(full), "%s", path);
	else
		_snprintf (full, sizeof(full), "%s%s", (const char *)ctx, path);
	n = Stub_LoadFile (full, (void **)&b);
	if (n < 0 || !b || n > bufsize)
	{
		free (b);
		return -1;
	}
	memcpy (buf, b, n);
	free (b);
	return n;
}

static void CheckEject (const char *rel, const char *disk)
{
	static cas_def_t	def;
	void		*buf = NULL, *fb = NULL;
	char		frames[320], dir[320], msg[300], *slash;
	int			len, fl, i, n_eject = 0;
	ranim_def_t	*ad;

	len = ReadWhole (disk, &buf);
	if (len < 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	CAS_Parse ((const char *)buf, len, rel, &def, EjReport, NULL);
	free (buf);
	if (def.errors)
		return;
	CAS_CheckFiles (&def, rel, EjExists, NULL, EjReport, NULL);
	// the X.frames beside it: an eject event is what triggers it
	_snprintf (frames, sizeof(frames), "%.*s.frames", (int)strlen (rel) - 6, rel);
	strcpy (dir, frames);
	slash = strrchr (dir, '/');
	if (slash)
		slash[1] = 0;
	else
		dir[0] = 0;
	fl = Stub_LoadFile (frames, &fb);
	if (fl < 0 || !fb)
	{
		Finding (1, NULL, 0, "no %s beside it: the casings are triggered by 'event ... eject' lines in the X.frames of the same name", frames);
		return;
	}
	{
		char	*text = (char *)malloc (fl + 1);

		memcpy (text, fb, fl);
		text[fl] = 0;
		free (fb);
		msg[0] = 0;
		ad = RM_AnimParse (text, 1024, NULL, EjUse, dir, msg, sizeof(msg));
		free (text);
	}
	if (!ad)
		return;		// the X.frames is rejected on its own account (its own findings); its eject events cannot be told
	for (i = 0; i < ad->num_events; i++)
		if (ad->events[i].kind == RANIM_EV_EJECT && !ad->events[i].file[0])
			n_eject++;
	free (ad);
	if (!n_eject)
		Finding (1, NULL, 0, "%s has no 'event frame POS eject' or 'event clip CLIP SECONDS eject' line: nothing would trigger this file", frames);
}

static byte *TgaDecodeRgba (const byte *d, int len, int *w, int *h)
{
	int			bpp, cols, rows, row, col, i;
	byte		*out;

	if (len < 18 || (d[2] != 2 && d[2] != 10) || d[1] != 0 || (d[16] != 24 && d[16] != 32))
		return NULL;
	cols = d[12] | (d[13] << 8);
	rows = d[14] | (d[15] << 8);
	bpp = d[16] / 8;
	if (cols < 1 || rows < 1 || cols > 8192 || rows > 8192)
		return NULL;
	i = 18 + d[0];
	if (i > len)
		return NULL;
	out = (byte *)malloc ((size_t)cols * rows * 4);
	if (!out)
		return NULL;
	if (d[2] == 2)
	{
		if (len - i < cols * rows * bpp)
		{
			free (out);
			return NULL;
		}
		for (row = rows - 1; row >= 0; row--)
		{
			byte *dst = out + (size_t)row * cols * 4;
			for (col = 0; col < cols; col++, dst += 4, i += bpp)
			{
				dst[0] = d[i + 2];
				dst[1] = d[i + 1];
				dst[2] = d[i + 0];
				dst[3] = (bpp == 4) ? d[i + 3] : 255;
			}
		}
	}
	else
	{
		for (row = rows - 1; row >= 0; row--)
		{
			byte *dst = out + (size_t)row * cols * 4;
			for (col = 0; col < cols; )
			{
				int hdr, cnt, k;
				byte run[4];

				if (i >= len) { free (out); return NULL; }
				hdr = d[i++];
				cnt = (hdr & 0x7f) + 1;
				if (hdr & 0x80)
				{
					if (i + bpp > len) { free (out); return NULL; }
					run[0] = d[i + 2]; run[1] = d[i + 1]; run[2] = d[i + 0]; run[3] = (bpp == 4) ? d[i + 3] : 255;
					i += bpp;
					for (k = 0; k < cnt; k++)
					{
						memcpy (dst, run, 4);
						dst += 4;
						if (++col == cols)
						{
							col = 0;
							if (--row < 0) break;
							dst = out + (size_t)row * cols * 4;
						}
					}
				}
				else
				{
					for (k = 0; k < cnt; k++)
					{
						if (i + bpp > len) { free (out); return NULL; }
						dst[0] = d[i + 2]; dst[1] = d[i + 1]; dst[2] = d[i + 0]; dst[3] = (bpp == 4) ? d[i + 3] : 255;
						i += bpp;
						dst += 4;
						if (++col == cols)
						{
							col = 0;
							if (--row < 0) break;
							dst = out + (size_t)row * cols * 4;
						}
					}
				}
				if (row < 0) break;
			}
		}
	}
	*w = cols;
	*h = rows;
	return out;
}

static void CheckWorldNormal (const rm_propset_t *set)
{
	char		normal_path[RMP_MAX_PATH] = "";
	char		resolved[320] = "", p[600], msg[256];
	int			normal_line = 0, has_ripple = 0, nlen, flen, w = 0, h = 0;
	void		*fbuf = NULL;
	byte		*px = NULL;
	const char	*reason = NULL;

	if (!RM_ImagePropsNormal (set, normal_path, sizeof (normal_path), &normal_line, &has_ripple))
		return;

	NoteExtraImage (normal_path);
	nlen = (int)strlen (normal_path);
	if (nlen > 4 && (EndsWithI (normal_path, ".tga") || EndsWithI (normal_path, ".pcx")))
	{
		_snprintf (resolved, sizeof (resolved), "%.*s.png", nlen - 4, normal_path);
		if (Find (resolved, p, sizeof (p), NULL) < 0)
		{
			_snprintf (resolved, sizeof (resolved), "%.*s.jpg", nlen - 4, normal_path);
			if (Find (resolved, p, sizeof (p), NULL) < 0)
				_snprintf (resolved, sizeof (resolved), "%s", normal_path);
		}
	}
	else
		_snprintf (resolved, sizeof (resolved), "%s", normal_path);

	NoteExtraImage (resolved);
	flen = Stub_LoadFile (resolved, &fbuf);
	if (flen <= 0 || !fbuf)
	{
		free (fbuf);
		Finding (1, NULL, normal_line, "normal texture %s: no such file", normal_path);
		return;
	}
	if (EndsWithI (resolved, ".tga"))
		px = TgaDecodeRgba ((const byte *)fbuf, flen, &w, &h);
	else
		px = GL_DecodeImage ((const byte *)fbuf, flen, &w, &h, &reason);
	free (fbuf);
	if (!px)
	{
		Finding (1, NULL, normal_line, "normal texture %s: does not decode (%s)", normal_path, reason ? reason : "unsupported or damaged image");
		return;
	}
	if (RM_NormalMapCheck (px, w, h, msg, sizeof (msg)))
		Finding (1, NULL, normal_line, "normal texture %s: %s", normal_path, msg);
	else if (!has_ripple && RM_NormalMapGreen (px, w, h, msg, sizeof (msg)))
		Finding (1, NULL, normal_line, "normal texture %s: %s", normal_path, msg);
	free (px);
}

static void CheckProps (const char *rel, const char *disk)
{
	static rm_propset_t	set;
	void		*buf = NULL;
	char		*text, label[300], base[300], name[300];
	int			len, kind, k;
	static const char *const mdl[3] = { ".mdx", ".md2", ".sp2" };
	static const char *const img[4] = { ".tga", ".png", ".jpg", ".pcx" };

	if (HasPrefixI (rel, "sound/"))
	{
		CheckSoundSet (rel, disk);
		return;
	}
	len = ReadWhole (disk, &buf);
	if (len < 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	if (len > 65536)
	{
		Finding (1, NULL, 0, "larger than 64 KB: the engine ignores the file");
		free (buf);
		return;
	}
	text = (char *)buf;
	_snprintf (label, sizeof(label), "%s", rel);
	_snprintf (base, sizeof(base), "%.*s", (int)strlen (rel) - 6, rel);		// without ".props"
	kind = -1;
	if (!_stricmp (rel, "sprites/effects.props"))
		kind = RMP_FILE_EFFECTS;
	else
		for (k = 0; k < 3 && kind < 0; k++)
			if (EndsWithI (base, mdl[k]))
				kind = k == 2 ? RMP_FILE_SPRITE : RMP_FILE_MODEL;
	if (kind < 0)
		for (k = 0; k < 4 && kind < 0; k++)
			if (EndsWithI (base, img[k]))
				kind = RMP_FILE_TEXTURE;
	if (kind < 0)
	{
		// the bare name of the earlier format: ask the engine what it makes of it
		char		o[300];
		rm_arena_t	a;
		rmodel_t	*rm;
		int			found = 0, said = n_errors + n_warnings;

		for (k = 0; k < 4; k++)
		{
			_snprintf (o, sizeof(o), "%s%s", base, img[k]);
			if (Stub_FileGamedir (o) >= 0)
			{
				rm_propset_t	*s = RM_ImagePropsLoad (o);

				free (s);
				found = 1;
				break;
			}
		}
		rm = found && n_errors + n_warnings != said ? NULL : LoadOriginal (base, name, sizeof(name), &a);
		if (rm)
		{
			RM_PropsResolve (rm, name, 0);
			found = 1;
		}
		if (!found)
			Finding (0, NULL, 0, "no model or image of this name: the file is not read (name it after the model or image, with its extension, plus .props)");
		free (buf);
		return;
	}
	if (kind == RMP_FILE_TEXTURE)
	{
		// the engine asks for X.tga (or X.pcx): X.tga.props, X.png.props and X.jpg.props are its candidates, more than one is an error
		char	rq[300];

		_snprintf (rq, sizeof(rq), "%.*s", (int)strlen (base) - 4, base);
		strcat (rq, EndsWithI (base, ".pcx") ? ".pcx" : ".tga");
		if (!EndsWithI (base, ".pcx") && !EndsWithI (base, ".tga"))
		{
			char	pcx[300];

			_snprintf (pcx, sizeof(pcx), "%.*s.pcx", (int)strlen (base) - 4, base);
			if (Stub_FileGamedir (rq) < 0 && Stub_FileGamedir (pcx) >= 0)
				strcpy (rq, pcx);
		}
		free (RM_ImagePropsLoad (rq));
	}
	if (RM_PropsParse (text, label, kind, &set, PropsReport) == 0)
	{
		if (kind == RMP_FILE_TEXTURE)
			CheckWorldNormal (&set);
		else if (kind == RMP_FILE_MODEL)
		{
			rm_arena_t	a;
			rmodel_t	*rm;

			char	mb[300], gp[600], gn[320];

			_snprintf (mb, sizeof(mb), "%.*s", (int)strlen (base) - 4, base);		// models/x/y.mdx -> models/x/y
			_snprintf (gn, sizeof(gn), "%s.glb", mb);
			if (Find (gn, gp, sizeof(gp), NULL) < 0)
				_snprintf (gn, sizeof(gn), "%s.gltf", mb);
			if (Find (gn, gp, sizeof(gp), NULL) >= 0)
				;	// design 22.2: the engine resolves this file against the glTF replacement, which CheckGlb did (with the file's own lines)
			else if ((rm = LoadOriginal (mb, name, sizeof(name), &a)) != NULL && !_stricmp (name + strlen (name) - 4, base + strlen (base) - 4))
				RM_PropsResolve (rm, name, 0);		// the whole resolve: blocks that name no material, values that need the model
		}
	}
	free (buf);
}

// X.frames: against the replacement when X.glb exists, else against the original
static void CheckFrames (const char *rel, const char *disk)
{
	char		base[300], name[300], glb[320], p[600];
	rm_arena_t	a;
	rmodel_t	*rm;
	char		msg[400];

	_snprintf (base, sizeof(base), "%.*s", (int)strlen (rel) - 7, rel);
	_snprintf (glb, sizeof(glb), "%s.glb", base);
	if (Find (glb, p, sizeof(p), NULL) >= 0)
		return;		// judged with the model
	_snprintf (glb, sizeof(glb), "%s.gltf", base);
	if (Find (glb, p, sizeof(p), NULL) >= 0)
		return;
	rm = LoadOriginal (base, name, sizeof(name), &a);
	if (!rm)
	{
		Finding (1, NULL, 0, "no model %s.mdx or %s.md2 for this sidecar%s", base, base, game_dir[0] ? "" : " (give the retail install with --game DIR)");
		return;
	}
	msg[0] = 0;
	if (RM_AnimAttach (rm, name, msg, sizeof(msg)) < 0)
		ReportAnim (name, msg);
}

//=============================================================================
// images

typedef struct
{
	int		w, h, alpha, found;
	char	path[600];
	char	name[300];
} orig_t;

static int PcxInfo (const byte *d, int len, int *w, int *h, int *alpha)
{
	int		x, y, i = 128, o = 0, n, c;
	byte	*pix;

	if (len < 129 || d[0] != 10 || d[2] != 1 || d[3] != 8)
		return 0;
	*w = (d[8] | d[9] << 8) - (d[4] | d[5] << 8) + 1;
	*h = (d[10] | d[11] << 8) - (d[6] | d[7] << 8) + 1;
	if (*w < 1 || *h < 1 || *w > 8192 || *h > 8192)
		return 0;
	n = *w * *h;
	pix = (byte *)malloc (n);
	*alpha = 0;
	for (y = 0; y < *h; y++)
		for (x = 0; x < *w;)
		{
			if (i >= len)
			{
				free (pix);
				return 0;
			}
			c = d[i++];
			if ((c & 0xC0) == 0xC0)
			{
				int	rl = c & 0x3F;

				if (i >= len)
				{
					free (pix);
					return 0;
				}
				c = d[i++];
				while (rl-- > 0 && x < *w)
				{
					if (c == 255)
						*alpha = 1;
					pix[o++] = (byte)c;
					x++;
				}
			}
			else
			{
				if (c == 255)
					*alpha = 1;
				pix[o++] = (byte)c;
				x++;
			}
		}
	free (pix);
	return 1;
}

// the 1999 loader's TGA subset (true colour 24 / 32 bit, uncompressed or RLE): size and whether any alpha is not 255
static int TgaInfo (const byte *d, int len, int *w, int *h, int *alpha)
{
	int		bpp, n, i = 18 + d[0], o = 0, px = 0;

	if (len < 18 || (d[2] != 2 && d[2] != 10) || d[1] != 0 || (d[16] != 24 && d[16] != 32))
		return 0;
	*w = d[12] | d[13] << 8;
	*h = d[14] | d[15] << 8;
	bpp = d[16] / 8;
	n = *w * *h;
	*alpha = 0;
	if (*w < 1 || *h < 1 || n > 8192 * 8192)
		return 0;
	if (bpp == 3)
		return 1;
	while (px < n)
	{
		if (d[2] == 2)
		{
			if (i + 4 > len)
				return 0;
			if (d[i + 3] != 255)
				*alpha = 1;
			i += 4;
			px++;
		}
		else
		{
			int		c, k;

			if (i >= len)
				return 0;
			c = d[i++];
			if (c & 0x80)
			{
				c = (c & 0x7f) + 1;
				if (i + 4 > len)
					return 0;
				if (d[i + 3] != 255)
					*alpha = 1;
				i += 4;
				px += c;
			}
			else
			{
				c++;
				for (k = 0; k < c; k++)
				{
					if (i + 4 > len)
						return 0;
					if (d[i + 3] != 255)
						*alpha = 1;
					i += 4;
				}
				px += c;
			}
		}
	}
	(void)o;
	return 1;
}

static void OriginalInfo (const char *name_noext, orig_t *o)
{
	static const char *const ext[2] = { ".tga", ".pcx" };
	int		k;

	memset (o, 0, sizeof(*o));
	for (k = 0; k < 2; k++)
	{
		void	*buf = NULL;
		int		len;

		_snprintf (o->name, sizeof(o->name), "%s%s", name_noext, ext[k]);
		len = Stub_LoadFile (o->name, &buf);
		if (len <= 0)
			continue;
		o->found = 1;
		if (k == 1)
		{
			if (!PcxInfo ((const byte *)buf, len, &o->w, &o->h, &o->alpha))
				o->found = 0;
		}
		else
		{
			if (!TgaInfo ((const byte *)buf, len, &o->w, &o->h, &o->alpha))
				o->found = 0;
		}
		free (buf);
		if (o->found)
			return;
	}
}

static void CheckTga (const char *disk)
{
	byte	h[18];
	FILE	*f = fopen (disk, "rb");

	if (!f)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	if (fread (h, 1, 18, f) != 18)
		Finding (1, NULL, 0, "not a TGA file (too short)");
	else if ((h[2] != 2 && h[2] != 10) || h[1] != 0 || (h[16] != 24 && h[16] != 32))
		Finding (1, NULL, 0, "the 1999 loader reads only true-colour TGA, 24 or 32 bit, uncompressed or RLE (type %i, %i bit)", h[2], h[16]);
	else if ((h[12] | h[13] << 8) < 1 || (h[14] | h[15] << 8) < 1)
		Finding (1, NULL, 0, "TGA with no pixels");
	fclose (f);
}

static void CheckImage (const char *rel, const char *disk)
{
	char		name[300], p[600], req[300];
	int			hires = HasPrefixI (rel, "hires/"), w, h, c, i, alpha = 0, len, jpg = EndsWithI (rel, ".jpg") || EndsWithI (rel, ".jpeg");
	void		*buf = NULL;
	byte		*px;
	orig_t		o;
	const char	*reason;

	_snprintf (name, sizeof(name), "%s", hires ? rel + 6 : rel);
	{
		char	*dot = strrchr (name, '.');

		if (dot)
			*dot = 0;
	}
	if (EndsWithI (rel, ".tga"))
	{
		CheckTga (disk);
		if (!hires)
			return;		// an original-format file: the 1999 loader, nothing to compare
	}
	OriginalInfo (name, &o);
	if (!o.found && !hires && IsGltfImage (rel))
		o.found = 0;		// design 20.4: a glTF model's own image (the decode check above is all)
	else if (!o.found)
	{
		Finding (0, NULL, 0, "no original %s.tga or %s.pcx%s: %s", name, name, game_dir[0] ? "" : " (give the retail install with --game DIR)",
			hires ? "a hires/ file is used only for a requested image of that name" : "a replacement is used only for a requested image of that name");
		if (EndsWithI (rel, ".tga"))
			return;
	}
	if (EndsWithI (rel, ".tga"))
		return;
	len = ReadWhole (disk, &buf);
	if (len <= 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	reason = NULL;
	px = GL_DecodeImage ((const byte *)buf, len, &w, &h, &reason);
	free (buf);
	if (!px)
	{
		Finding (1, NULL, 0, "does not decode (%s): the engine skips it and uses the next candidate", reason ? reason : "unknown error");
		return;
	}
	for (i = 0, c = w * h; i < c; i++)
		if (px[i * 4 + 3] != 255)
		{
			alpha = 1;
			break;
		}
	stbi_image_free (px);
	if (w > 8192 || h > 8192)
		Finding (1, NULL, 0, "%ix%i: larger than 8192 on a side (refused)", w, h);
	else if (w > 4096 || h > 4096)
		Finding (0, NULL, 0, "%ix%i: larger than 4096 on a side, scaled down on upload", w, h);
	if (o.found)
	{
		if (jpg && o.alpha)
			Finding (1, NULL, 0, "ignored by the engine: a JPEG cannot replace %s, which has alpha (use a PNG)", o.name);
		if (alpha != o.alpha && !(jpg && o.alpha))
			Finding (0, NULL, 0, "%s alpha, the original %s %s", alpha ? "has" : "has no", o.name, o.alpha ? "has" : "has none");
		if ((double)w * o.h != (double)h * o.w)
			Finding (0, NULL, 0, "%ix%i has another aspect ratio than the original %s (%ix%i): it is stretched to the original's logical size", w, h, o.name, o.w, o.h);
	}
	if (!hires)
	{
		// a second candidate beside it: .png wins over .jpg
		_snprintf (req, sizeof(req), "%s.png", name);
		if (jpg && Find (req, p, sizeof(p), NULL) >= 0)
			Finding (0, NULL, 0, "unused: %s is found first", req);
	}
}

//=============================================================================
// music (design log 19.2): CD track N is music/TrackNN.{ogg,mp3} or music/NN.{ogg,mp3}

// the track number of a music file name (TrackNN.{ogg,mp3} or NN.{ogg,mp3}, any case), else -1
static int MusicTrack (const char *base)
{
	int		t, n = 0;

	if (!_strnicmp (base, "track", 5))
		base += 5;
	if (sscanf (base, "%2d%n", &t, &n) != 1 || n != 2 || !isdigit ((unsigned char)base[0]) || !isdigit ((unsigned char)base[1]) ||
		(_stricmp (base + 2, ".ogg") && _stricmp (base + 2, ".mp3")))
		return -1;
	return t;
}

static void CheckMusic (const char *rel, const char *disk)
{
	const char	*base = rel + 6, *why;
	char		other[64], p[600];
	int			t, len, frames, ch, rate, is_mp3;
	void		*buf = NULL;
	float		*pcm;

	if (strchr (base, '/'))
	{
		Finding (0, NULL, 0, "unused: the engine plays only music/TrackNN.{ogg,mp3} and music/NN.{ogg,mp3} for CD tracks, not files in sub-folders (unless named by worldspawn music)");
		return;
	}
	is_mp3 = EndsWithI (base, ".mp3");
	if (!EndsWithI (base, ".ogg") && !is_mp3)
	{
		Finding (0, NULL, 0, "unused: the engine plays only Ogg Vorbis or MP3 music (music/TrackNN.{ogg,mp3} or music/NN.{ogg,mp3})");
		return;
	}
	t = MusicTrack (base);
	if (t < 0)
	{
		Finding (0, NULL, 0, "unused: not a CD track name (TrackNN.{ogg,mp3} or NN.{ogg,mp3}, two digits; used only if named by worldspawn music)");
		return;
	}
	if (t == 0)
		Finding (0, NULL, 0, "unused: track 0 means no music");
	len = ReadWhole (disk, &buf);
	if (len <= 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	why = is_mp3
		? SND_Mp3Decode ((const unsigned char *)buf, len, &pcm, &frames, &ch, &rate)
		: SND_OggDecode ((const unsigned char *)buf, len, &pcm, &frames, &ch, &rate);
	free (buf);
	if (why)
	{
		Finding (1, NULL, 0, "rejected by the engine: %s", why);
		return;
	}
	free (pcm);
	if (is_mp3)
	{
		_snprintf (other, sizeof(other), "music/Track%02d.ogg", t);
		if (Find (other, p, sizeof(p), NULL) >= 1)
			Finding (0, NULL, 0, "unused: %s is found first (the same game directory, and .ogg wins)", other);
		else if (!_strnicmp (base, "track", 5))
		{
			/* TrackNN.mp3 beats NN.ogg at same rank */
		}
		else
		{
			_snprintf (other, sizeof(other), "music/Track%02d.mp3", t);
			if (Find (other, p, sizeof(p), NULL) >= 1)
				Finding (0, NULL, 0, "unused: %s is found first (the same game directory, and TrackNN wins)", other);
			else
			{
				_snprintf (other, sizeof(other), "music/%02d.ogg", t);
				if (Find (other, p, sizeof(p), NULL) >= 1)
					Finding (0, NULL, 0, "unused: %s is found first (the same game directory, and .ogg wins)", other);
			}
		}
	}
	else if (_strnicmp (base, "track", 5))
	{
		_snprintf (other, sizeof(other), "music/Track%02d.ogg", t);
		if (Find (other, p, sizeof(p), NULL) >= 1)
			Finding (0, NULL, 0, "unused: %s is found first (the same game directory, and TrackNN.ogg wins)", other);
	}
}

//=============================================================================
// sound effects (design log 19.3): sound/X.wav, and sound/X.{ogg,mp3} beside (or instead of) it

static void CheckSound (const char *rel, const char *disk)
{
	char			orig[300], p[600];
	const char		*why;
	int				len, frames, ch, rate, ogg = EndsWithI (rel, ".ogg"), mp3 = EndsWithI (rel, ".mp3");
	void			*buf = NULL;
	float			*pcm;
	snd_wavinfo_t	w;

	len = ReadWhole (disk, &buf);
	if (len < 0)
	{
		Finding (1, NULL, 0, "cannot read the file");
		return;
	}
	if (ogg || mp3)
	{
		_snprintf (orig, sizeof(orig), "%.*s.wav", (int)strlen (rel) - 4, rel);
		why = mp3
			? SND_Mp3Decode ((const unsigned char *)buf, len, &pcm, &frames, &ch, &rate)
			: SND_OggDecode ((const unsigned char *)buf, len, &pcm, &frames, &ch, &rate);
		free (buf);
		if (why)
		{
			Finding (1, NULL, 0, "rejected by the engine: %s (%s is used instead)", why, Find (orig, p, sizeof(p), NULL) >= 0 ? orig : "no sound");
			return;
		}
		free (pcm);
		if (Find (orig, p, sizeof(p), NULL) < 0)
			Finding (0, NULL, 0, "no original %s%s: the file is used only for a requested %s, or when a sound is asked for by this %s name",
				orig, game_dir[0] ? "" : " (give the retail install with --game DIR)", orig, mp3 ? ".mp3" : ".ogg");
		return;
	}
	why = SND_WavInfo ((const unsigned char *)buf, len, &w);
	free (buf);
	if (why)
	{
		Finding (1, NULL, 0, "rejected by the engine: %s", why);
		return;
	}
	if (w.retail && w.rate > 22050)
		Finding (0, NULL, 0, "mono %i-bit PCM at %i Hz plays as in 1999: the default 22 kHz mixer resamples it by dropping samples (aliasing); "
			"use 22050 Hz, or 48 kHz, stereo or Ogg Vorbis for band-limited resampling", w.bits, w.rate);
}

//=============================================================================
// the walk

static void CheckOne (const char *rel, const char *disk, const char *root)
{
	char	d[600];

	n_roots = 0;		// a file is judged inside its own mod folder (and the retail game), never overlaid by another folder's files
	AddRoot (root);

	strcpy (d, disk);
	_snprintf (cur_file, sizeof(cur_file), "%s", d);
	if (EndsWithI (rel, ".glb") || EndsWithI (rel, ".gltf"))
		CheckGlb (rel, disk);
	else if (EndsWithI (rel, ".props"))
		CheckProps (rel, disk);
	else if (EndsWithI (rel, ".frames"))
		CheckFrames (rel, disk);
	else if (EndsWithI (rel, ".eject"))
		CheckEject (rel, disk);
	else if (EndsWithI (rel, ".png") || EndsWithI (rel, ".jpg") || EndsWithI (rel, ".jpeg") || (EndsWithI (rel, ".tga") && HasPrefixI (rel, "hires/")))
		CheckImage (rel, disk);
	else if (EndsWithI (rel, ".tga"))
		CheckImage (rel, disk);
	else if (HasPrefixI (rel, "music/"))
		CheckMusic (rel, disk);
	else if (HasPrefixI (rel, "sound/") && (EndsWithI (rel, ".wav") || EndsWithI (rel, ".ogg") || EndsWithI (rel, ".mp3")))
		CheckSound (rel, disk);
}

static int Known (const char *rel)
{
	return EndsWithI (rel, ".glb") || EndsWithI (rel, ".gltf") || EndsWithI (rel, ".props") || EndsWithI (rel, ".frames") || EndsWithI (rel, ".eject") || EndsWithI (rel, ".png") || EndsWithI (rel, ".jpg") ||
		EndsWithI (rel, ".jpeg") || EndsWithI (rel, ".tga") || HasPrefixI (rel, "music/") || strstr (rel, "/music/") ||
		EndsWithI (rel, ".wav") || EndsWithI (rel, ".ogg") || EndsWithI (rel, ".mp3");
}

#define MAX_FILES	20000
static char		*file_disk[MAX_FILES], *file_rel[MAX_FILES], *file_root[MAX_FILES];
static int		n_files;

static void AddFile (const char *disk, const char *startdir)
{
	char	d[600], root[600];
	int		at;

	strcpy (d, disk);
	Slashes (d);
	if (!Known (d))
		return;
	if (startdir && strlen (d) > strlen (startdir) && GameNameStart (d) >= 0 && GameNameStart (d) < (int)strlen (startdir))
		at = -1;		// the folder given is itself inside the game tree (.../main/sound): its first game folder starts the name (sound/music/x.wav)
	else
		at = GameNameStart (startdir ? d + strlen (startdir) + 1 : d);
	if (at >= 0)
		at += startdir ? (int)strlen (startdir) + 1 : 0;
	else if (startdir)
		at = GameNameStart (d);		// the folder given is itself inside the game tree (.../models/weapons/x)
	if (at < 0)
	{
		char	save[600];

		strcpy (save, cur_file);
		Finding (0, d, 0, "skipped: not below a models, textures, sprites, pics, hires, env, players or maps folder, so its game name is unknown");
		strcpy (cur_file, save);
		return;
	}
	memcpy (root, d, at > 0 ? at - 1 : 0);
	root[at > 0 ? at - 1 : 0] = 0;
	AddRoot (root);
	if (n_files < MAX_FILES)
	{
		file_disk[n_files] = _strdup (d);
		file_rel[n_files] = _strdup (d + at);
		file_root[n_files] = _strdup (root);
		n_files++;
	}
}

static void Walk (const char *dir, const char *startdir)
{
	WIN32_FIND_DATAA	fd;
	HANDLE				h;
	char				pat[700], p[700];

	_snprintf (pat, sizeof(pat), "%s/*", dir);
	h = FindFirstFileA (pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (fd.cFileName[0] == '.')
			continue;
		_snprintf (p, sizeof(p), "%s/%s", dir, fd.cFileName);
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			Walk (p, startdir);
		else
			AddFile (p, startdir);
	} while (FindNextFileA (h, &fd));
	FindClose (h);
}

static int Rank (const char *rel)
{
	// models first (their props and frames are judged with them), then everything else
	return EndsWithI (rel, ".glb") || EndsWithI (rel, ".gltf") ? 0 : EndsWithI (rel, ".props") ? 1 : EndsWithI (rel, ".frames") ? 2 : 3;
}

int main (int argc, char **argv)
{
	int		i, k, npaths = 0;
	char	*paths[256];

	ri.Con_Printf = Stub_Con_Printf;
	ri.Sys_Error = Stub_Sys_Error;
	ri.Cvar_Get = Stub_Cvar_Get;
	ri.FS_FreeFile = Stub_FreeFile;
	ri.FS_LoadFile = Stub_LoadFile;
	ri.FS_FileGamedir = Stub_FileGamedir;
	rmp_report = PropsReport;
	rm_diag = Diag;

	for (i = 1; i < argc; i++)
	{
		if (!strcmp (argv[i], "--strict"))
			opt_strict = 1;
		else if (!strcmp (argv[i], "--report"))
			opt_report = 1;
		else if ((!strcmp (argv[i], "--game") || !strcmp (argv[i], "--base")) && i + 1 < argc)
		{
			char	t[600];

			strcpy (game_dir, argv[++i]);
			Slashes (game_dir);
			while (strlen (game_dir) > 1 && game_dir[strlen (game_dir) - 1] == '/')
				game_dir[strlen (game_dir) - 1] = 0;
			_snprintf (t, sizeof(t), "%s/main", game_dir);
			if (GetFileAttributesA (t) != INVALID_FILE_ATTRIBUTES)
				strcpy (game_dir, t);
		}
		else if (argv[i][0] == '-' && argv[i][1])
		{
			fprintf (stderr, "kpvalidate: unknown option %s\n", argv[i]);
			return 2;
		}
		else if (npaths < 256)
			paths[npaths++] = argv[i];
	}
	if (!npaths)
	{
		fprintf (stderr, "usage: kpvalidate [--strict] [--report] [--game DIR] PATH...\n"
			"  PATH: a file, or a folder (a mod directory) searched recursively\n"
			"  --report: the loudness figures of every sound set (a note per set)\n"
			"  --game DIR (or --base): the retail install; originals of models and images are read from it (read-only)\n"
			"  output: file:line: error|warning: message     exit: 0 ok, 1 warnings under --strict, 2 errors\n");
		return 2;
	}
	if (game_dir[0])
		LoadPaks ();
	for (i = 0; i < npaths; i++)
	{
		DWORD	a;
		char	p[600];

		strcpy (p, paths[i]);
		Slashes (p);
		while (strlen (p) > 1 && p[strlen (p) - 1] == '/')
			p[strlen (p) - 1] = 0;
		a = GetFileAttributesA (p);
		if (a == INVALID_FILE_ATTRIBUTES)
		{
			Finding (1, p, 0, "no such file or folder");
			continue;
		}
		if (a & FILE_ATTRIBUTE_DIRECTORY)
			Walk (p, p);
		else
			AddFile (p, NULL);
	}
	for (k = 0; k < 4; k++)
		for (i = 0; i < n_files; i++)
			if (Rank (file_rel[i]) == k)
				CheckOne (file_rel[i], file_disk[i], file_root[i]);
	if (!n_files && !n_errors)
		Finding (0, paths[0], 0, "nothing to validate (no .glb, .gltf, .props, .frames, .eject, image or audio files)");
	fprintf (stderr, "kpvalidate: %i file(s), %i error(s), %i warning(s)\n", n_files, n_errors, n_warnings);
	return n_errors ? 2 : (opt_strict && n_warnings) ? 1 : 0;
}
