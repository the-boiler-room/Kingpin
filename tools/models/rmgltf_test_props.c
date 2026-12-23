/*
 * rmgltf_test_props.c: the property model's offline test (gl_rmprops.c, design section 14), included by rmgltf_test.c (it uses that
 * file's stubs of the import table). Parser, resolver, precedence, path rules, smooth normals, the .frames skin alias and a fuzz pass.
 *
 *   rmgltf_test props GAMEDIR GAME SCRATCHDIR [FUZZ]     (SCRATCHDIR: an empty directory the test writes .props files into)
 */

static int		pt_fail, pt_checks;
static char		pt_msgs[16384];
static int		pt_nmsg;

static void PT_Report (const char *msg)
{
	pt_nmsg++;
	if (strlen (pt_msgs) + strlen (msg) + 2 < sizeof(pt_msgs))
	{
		strcat (pt_msgs, msg);
		strcat (pt_msgs, "\n");
	}
}

#define PT_CHECK(cond, ...)	do { pt_checks++; if (!(cond)) { pt_fail++; printf ("  FAIL line %d: ", __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)
#define PT_NEAR(a, b)		(fabs ((double)(a) - (double)(b)) < 1e-6)

static void PT_Clear (void)
{
	pt_msgs[0] = 0;
	pt_nmsg = 0;
}

static int PT_Parse (const char *text, int texture, rm_propset_t *set)
{
	PT_Clear ();
	return RM_PropsParse (text, "t.props", texture, set, PT_Report);
}

static rmodel_t *PT_LoadModel (const char *name, rm_arena_t *a)
{
	char		path[1024];
	void		*buf = NULL;
	int			len;
	rm_error_t	err;
	rmodel_t	*rm;

	Com_sprintf (path, sizeof(path), "%s/%s", g_gamedir, name);
	len = LoadWhole (path, &buf);
	if (len <= 0)
	{
		printf ("  can't read %s\n", path);
		return NULL;
	}
	RM_ArenaInit (a, 0);
	rm = RM_Load (a, name, (const byte *)buf, len, 0, &err);
	free (buf);
	return rm;
}

static void PT_WriteFile (const char *dir, const char *name, const char *text)
{
	char	path[1024], *s;
	FILE	*f;

	Com_sprintf (path, sizeof(path), "%s/%s", dir, name);
	for (s = path + strlen (dir) + 1; *s; s++)
		if (*s == '/')
		{
			*s = 0;
			_mkdir (path);
			*s = '/';
		}
	f = fopen (path, "wb");
	if (f)
	{
		fputs (text, f);
		fclose (f);
	}
}

static void PT_RemoveFile (const char *dir, const char *name)
{
	char	path[1024];

	Com_sprintf (path, sizeof(path), "%s/%s", dir, name);
	remove (path);
}

static unsigned	pt_seed = 12345;
static unsigned PT_Rand (void)
{
	pt_seed = pt_seed * 1664525u + 1013904223u;
	return pt_seed >> 8;
}

/*
 * Effects on the property model (design section 15): the effect keys, `effect N:` blocks, the file kinds, the resolver (derived
 * defaults, precedence of an image's .props under sprites/effects.props), a file that repeats the defaults, fuzz.
 */
static int FxPropsTest (int nfuzz)
{
	static rm_propset_t	set, img;
	fx_props_t			p, d;
	int					e, id, it, bad = 0;
	static const float	ramp51[10] = { 255, 180, 0, 255, 180, 0, 255, 255, 128, 0.5f };

	printf ("effects:\n");
	// ---- every key, every block form (effects file)
	e = PT_Parse (
		"# sprites/effects.props\n"
		"effect 9:\n"
		"  blend = add\n"
		"  color = 255, 180, 120\n"
		"  intensity = 2.5\n"
		"  alpha = blend 0.5\n"
		"  size = 1.5\n"
		"  lifetime = 0.5\n"
		"  fade near = 16, 64\n"
		"  fade far = 900, 1200\n"
		"  fog = fade\n"
		"  soft = 16\n"
		"  texture = sprites/fire2.tga\n"
		"  frames = 4, 2\n"
		"  flip = off\n"
		"effect particle:\n"
		"  size = 2\n"
		"effect particle 51:\n"
		"  ramp = 255,0,0, 255,128,0, 255,255,0, 0.4\n"
		"effect weather:\n"
		"  alpha = mask 0.3\n"
		"effect beam:\n"
		"  width = 3\n"
		"effect *:\n"
		"  soft = 4\n"
		"effect 21:\n"
		"  alpha = blend 0.5\n", RMP_FILE_EFFECTS, &set);
	PT_CHECK (e == 0 && set.num == 19, "effects file: every key parsed (%d errors, %d lines; %s)", e, set.num, pt_msgs);

	// ---- rejections, each reported once with a reason
	e = PT_Parse ("blend = add\ncolor = 1,2,3\ntexture wrap = clamp\n", RMP_FILE_MODEL, &set);
	PT_CHECK (e == 3 && set.num == 0 && pt_nmsg == 3, "effect keys and texture wrap rejected in a model's X.props (%d)", e);
	e = PT_Parse ("metallic = 1\nskin = a/b.tga\nlighting = flat\ntexture scale = raw\ntexture wrap = clamp\nalpha = opaque\n", RMP_FILE_EFFECTS, &set);
	PT_CHECK (e == 6 && set.num == 0, "material, model, texture-level keys and alpha = opaque rejected in sprites/effects.props (%d: %s)", e, pt_msgs);
	e = PT_Parse ("effect 9:\nblend = add\n", RMP_FILE_TEXTURE, &set);
	PT_CHECK (e == 1 && set.num == 1 && !set.lines[0].block, "an effect block in an image's .props rejected, the key kept (%d)", e);
	e = PT_Parse ("effect 9:\nsize = 2\n", RMP_FILE_SPRITE, &set);
	PT_CHECK (e == 1 && set.num == 1, "an effect block in a sprite model's .props rejected (%d)", e);
	e = PT_Parse ("effect 256:\neffect fire:\neffect particle 7:\neffect :\n", RMP_FILE_EFFECTS, &set);
	PT_CHECK (e == 4, "bad effect selectors rejected (%d)", e);
	e = PT_Parse ("blend = sometimes\ncolor = 1, 2\ncolor = 1,2,1025\nsize = 9\nsize = 1,2,3\nlifetime = 5\nfade near = 64, 16\nfade far = auto\n"
		"fog = thick\nsoft = -1\ntrim = maybe\ntrim vertices = 9\ntrim vertices = 5.5\ntexture = ../x.tga\nframes = 0, 4\nframes = 2.5, 2\n"
		"flip = on\nramp = 1,2,3\nramp = 1,2,3,4,5,6,7,8,9,1\nwidth = 9\nintensity = 9\nalpha = blend 2\n", RMP_FILE_EFFECTS, &set);
	PT_CHECK (e == 22 && set.num == 0 && pt_nmsg == 22, "bad effect values rejected, one message each (%d errors, %d kept, %d messages)", e, set.num, pt_nmsg);

	// `trim` and `trim vertices` were removed (format version 1): "unknown key" like any other
	e = PT_Parse ("trim = on\ntrim vertices = 6\n", RMP_FILE_EFFECTS, &set);
	PT_CHECK (e == 2 && set.num == 0 && strstr (pt_msgs, "unknown key"), "trim and trim vertices are unknown keys (%d: %s)", e, pt_msgs);

	// ---- the derived defaults: the 1999 rules
	FX_PropsDefaults (&p);
	FX_PropsDerive (&p, 9, "sprites/fire.tga", NULL);
	PT_CHECK (p.blend == FXB_AUTO && p.blend_auto == FXB_ADD && p.frames[0] == 1 && !strcmp (p.texture, "sprites/fire.tga"), "type 9: auto blend is additive, one frame, its image");
	FX_PropsDefaults (&p);
	FX_PropsDerive (&p, 8, "sprites/smoke_sm.tga", NULL);
	PT_CHECK (p.blend_auto == FXB_ALPHA, "type 8: alpha blend on this renderer");
	FX_PropsDefaults (&p);
	FX_PropsDerive (&p, 0x6e, "sprites/explode/explode1.tga", NULL);
	PT_CHECK (p.blend_auto == FXB_ADD && p.frames[0] == 4 && p.frames[1] == 4, "type 0x6e: additive, 4 x 4 sheet");
	FX_PropsDefaults (&p);
	FX_PropsDerive (&p, FXE_PARTICLE51, NULL, ramp51);
	PT_CHECK (!memcmp (p.ramp, ramp51, sizeof (ramp51)) && p.blend_auto == FXB_AUTO, "particle 51: the 1999 ramp, blend inherited");
	for (id = 0; id < FXE_COUNT; id++)
	{
		FX_PropsDefaults (&p);
		FX_PropsDerive (&p, id, id < 256 ? "sprites/x.tga" : NULL, id == FXE_PARTICLE51 ? ramp51 : NULL);
		d = p;
		FX_PropsDiffers (&p, &d);
		if (p.differs)
			bad++;
	}
	PT_CHECK (bad == 0, "every effect: the derived record differs from nothing (%d do)", bad);

	// ---- a file that repeats the defaults changes nothing
	e = PT_Parse ("blend = auto\ncolor = 255,255,255\nintensity = 1\nalpha = auto\nsize = 1\nsize = 1, 1\nlifetime = 1\nfade near = auto\nfade far = off\n"
		"fog = auto\nsoft = 0\nframes = 1, 1\nflip = auto\nwidth = 1\nalpha = blend 1\ntexture = sprites/fire.tga\n", RMP_FILE_EFFECTS, &set);
	FX_PropsDefaults (&p);
	FX_PropsDerive (&p, 9, "sprites/fire.tga", NULL);
	d = p;
	FX_PropsApply (&p, 9, &set, 5, PT_Report, "t.props");
	FX_PropsDiffers (&p, &d);
	PT_CHECK (e == 0 && p.differs == 0, "a file that repeats the defaults: differs %x (%d errors)", p.differs, e);

	// ---- block selection
	PT_Parse ("effect 9:\nsize = 2\neffect particle:\nwidth = 2\neffect particle 52:\nflip = off\neffect *:\nlifetime = 2\n", RMP_FILE_EFFECTS, &set);
	{
		fx_props_t	a, b, c, q;

		FX_PropsDefaults (&a); FX_PropsApply (&a, 9, &set, 5, NULL, "t");
		FX_PropsDefaults (&b); FX_PropsApply (&b, 0x10, &set, 5, NULL, "t");
		FX_PropsDefaults (&c); FX_PropsApply (&c, FXE_PARTICLE52, &set, 5, NULL, "t");
		FX_PropsDefaults (&q); FX_PropsApply (&q, FXE_BEAM, &set, 5, NULL, "t");
		PT_CHECK (a.size[0] == 2 && b.size[0] == 1 && a.lifetime == 2 && b.lifetime == 2, "effect 9: only type 9; effect *: every SFX type");
		PT_CHECK (c.width == 2 && c.flip == 1 && q.width == 1 && q.lifetime == 1, "effect particle: the particle effects; lifetime is for SFX types only");
	}

	// ---- precedence: the image's .props (layer 4) under sprites/effects.props (layer 5)
	PT_Parse ("color = 255, 180, 120\nsize = 2\nmetallic = 1\n", RMP_FILE_TEXTURE, &img);
	PT_Parse ("effect 9:\nsize = 3\n", RMP_FILE_EFFECTS, &set);
	FX_PropsDefaults (&p);
	FX_PropsDerive (&p, 9, "sprites/fire.tga", NULL);
	d = p;
	FX_PropsApply (&p, 9, &img, 4, NULL, "fire.props");
	FX_PropsApply (&p, 9, &set, 5, NULL, "effects.props");
	FX_PropsDiffers (&p, &d);
	PT_CHECK (p.size[0] == 3 && p.color[1] == 180 && p.lines == 3 && (p.differs & (FXD_SIZE | FXD_COLOR)) == (FXD_SIZE | FXD_COLOR) && !(p.differs & FXD_COLOR_HI),
		"layer 5 over layer 4; layer 4's other keys stay; material keys of an image's file ignored (lines %d, differs %x)", p.lines, p.differs);
	PT_Parse ("color = 300, 100, 100\n", RMP_FILE_EFFECTS, &set);
	FX_PropsDefaults (&p);
	FX_PropsApply (&p, 9, &set, 5, NULL, "t");
	FX_PropsDiffers (&p, &d);
	PT_CHECK ((p.differs & FXD_COLOR_HI) != 0, "a colour channel above 255 asks for the program");
	// a sprite model's .props: keys, no blocks
	e = PT_Parse ("size = 0.5\nblend = add\nalpha = blend 0.4\n", RMP_FILE_SPRITE, &set);
	FX_PropsDefaults (&p);
	d = p;
	FX_PropsApply (&p, -1, &set, 5, NULL, "x.props");
	FX_PropsDiffers (&p, &d);
	PT_CHECK (e == 0 && p.size[0] == 0.5f && p.blend == FXB_ADD && p.alpha == FXA_BLEND && p.alpha_value == 0.4f, "a sprite model's .props");

	// ---- fuzz: effect texts, every kept value inside its range after the apply
	{
		static const char *keys[] = { "blend", "color", "intensity", "alpha", "size", "lifetime", "fade near", "fade far", "fog", "soft",
			"texture", "frames", "flip", "ramp", "width", "texture wrap", "effect 9:", "effect particle:", "effect *:" };
		static const char *vals[] = { "add", "1, 2, 3", "mask 0.2", "blend", "4", "0.5", "16, 64", "off", "fade", "on", "sprites/a.tga", "2, 2",
			"1,2,3,4,5,6,7,8,9,0.5", "-1", "1e30", "nan", "", "../x", ", ,", "clamp" };
		static const char alphabet[] = " =,:#\n0123456789.abcdefghilmnoprstuvwxyz/_-*";
		int		bad_values = 0;

		for (it = 0; it < nfuzz; it++)
		{
			char	t[1024];
			int		len, j, r = PT_Rand () % 3;

			if (r == 0)
			{
				len = (int)(PT_Rand () % (sizeof(t) - 1));
				for (j = 0; j < len; j++)
					t[j] = (char)(PT_Rand () % 3 ? alphabet[PT_Rand () % (sizeof(alphabet) - 1)] : (PT_Rand () & 0xff));
				t[len] = 0;
			}
			else
			{
				t[0] = 0;
				for (j = 0; j < 4; j++)
				{
					char	l[160];
					int		k = PT_Rand () % 19;

					if (k >= 18)
						_snprintf (l, sizeof(l), "%s\n", keys[k]);
					else
						_snprintf (l, sizeof(l), "%s = %s\n", keys[k], vals[PT_Rand () % 20]);
					l[sizeof(l) - 1] = 0;
					strcat (t, l);
				}
			}
			PT_Parse (t, 1 + (it % 3), &set);
			for (id = 0; id < FXE_COUNT; id += 37)
			{
				FX_PropsDefaults (&p);
				FX_PropsDerive (&p, id, "sprites/x.tga", ramp51);
				d = p;
				FX_PropsApply (&p, id, &set, 5, NULL, "fuzz");
				FX_PropsDiffers (&p, &d);
				if (p.size[0] < 0 || p.size[0] > 8 || p.color[0] < 0 || p.color[2] > 1024 || p.intensity < 0 || p.intensity > 8 || p.lifetime < 0 || p.lifetime > 4
					|| p.frames[0] < 1 || p.frames[1] > 16 || p.width < 0 || p.width > 8 || p.alpha_value < 0 || p.alpha_value > 1
					|| (p.fade_near == FXN_RANGE && p.near_d[0] >= p.near_d[1]) || (p.fade_far == FXN_RANGE && p.far_d[0] >= p.far_d[1])
					|| (p.texture[0] && !RM_PropsCheckPath (p.texture)) || p.ramp[9] < 0 || p.ramp[9] >= 1 || p.blend < 0 || p.blend > FXB_MODULATE)
					bad_values++;
			}
		}
		PT_CHECK (bad_values == 0, "effects fuzz: %d resolved records break the rules", bad_values);
		printf ("  effects fuzz: %d texts parsed and applied, no crash\n", nfuzz);
	}
	return 0;
}

static int PropsTest (const char *gamedir, const char *game, const char *scratch, int nfuzz)
{
	static rm_propset_t	set, set2;
	rm_arena_t			am, a2;
	rmodel_t			*mdx, *md2;
	char				buf[4096];
	int					i, k, e;
	const char			*mdxname = getenv ("PT_MDX") ? getenv ("PT_MDX") : "models/weapons/v_tomgun/tomgun.mdx", *md2name = getenv ("PT_MD2") ? getenv ("PT_MD2") : "models/weapons/g_tomgun/tris.md2";

	Com_sprintf (g_gamedir, sizeof(g_gamedir), "%s/%s", gamedir, game);
	Com_sprintf (g_overlay, sizeof(g_overlay), "%s", scratch);
	g_overlay_rank = 0;
	g_base_rank = 0;
	ri.Con_Printf = Stub_Con_Printf;
	ri.Sys_Error = Stub_Sys_Error;
	ri.Cvar_Get = Stub_Cvar_Get;
	ri.FS_FreeFile = Stub_FreeFile;
	ri.FS_LoadFile = Stub_LoadFile;
	ri.FS_FileGamedir = Stub_FileGamedir;
	rmp_report = PT_Report;

	// ---- 1. the parser: every key, both block forms, comments, spacing, case
	e = PT_Parse (
		"# a comment\n"
		"Lighting = directional\n"
		"lighting   RGB = 12, 23,100   # colour 0..255\n"
		"lighting ambient = 0.1\n"
		"lighting min = 0.2\n"
		"lighting point scale = 0.5\n"
		"lighting lights = 6, 2\n"
		"lighting fullbright = 0.9\n"
		"lighting dim = 0.7\n"
		"lighting directional = vertex3\n"
		"glow = 0.05, 5, 0.3\n"
		"dlight response = origin linear 300\n"
		"normals = smooth\n"
		"shadow = none\n"
		"shell normals = own\n"
		"shell offset = 2.5\n"
		"reflection los = 100\n"
		"specular = 1\n"
		"material 0:\n"
		"  metallic = 0.75\n"
		"  roughness = 0.25\n"
		"  skin = models/x/gold.png\n"
		"  skin 1 = models/x/gold_p1.png\n"
		"  alpha = mask 0.4\n"
		"  reflection = textures/reflmap.tga, alpha\n"
		"  reflection strength = 0.5\n"
		"  specular floor = 0.5\n"
		"  env = textures/env.png\n"
		"  env strength = 0.6\n"
		"  env gain = 2\n"
		"  mr texture = models/x/mr.png\n"
		"material body:\n"
		"  alpha = blend 0.8\r\n"
		"\tenv = none\n", 0, &set);
	PT_CHECK (e == 0 && set.num == 31, "parse: %d errors, %d lines (want 0, 31):\n%s", e, set.num, pt_msgs);
	PT_CHECK (set.lines[1].f[0] == 12 && set.lines[1].f[1] == 23 && set.lines[1].f[2] == 100 && set.lines[1].n == 3, "lighting rgb numbers");
	PT_CHECK (set.lines[5].f[0] == 6 && set.lines[5].f[1] == 2, "lighting lights");
	PT_CHECK (set.lines[10].f[0] == 300, "dlight divisor");
	PT_CHECK (set.lines[17].block == 1 && set.lines[17].mat_num == 0, "material 0 block");
	PT_CHECK (set.lines[19].ival == RMP_SKIN_PATH && !strcmp (set.lines[19].path, "models/x/gold.png"), "skin path");
	PT_CHECK (set.lines[20].ival == 1 && !strcmp (set.lines[20].path, "models/x/gold_p1.png"), "skin 1");
	PT_CHECK (set.lines[21].ival == RMP_ALPHA_MASK && PT_NEAR (set.lines[21].f[0], 0.4), "alpha mask");
	PT_CHECK (set.lines[22].ival == 2 && !strcmp (set.lines[22].path, "textures/reflmap.tga"), "reflection PATH, alpha");
	PT_CHECK (set.lines[29].block == 1 && set.lines[29].mat_num == -1 && !strcmp (set.lines[29].mat_name, "body"), "material NAME block");
	PT_CHECK (set.lines[30].ival == 0, "env none");

	// ---- 2. malformed lines are rejected one by one, with a message each; the good lines are kept
	{
		static const char *bad[] = {
			"lighting = sideways", "lighting rgb = 1, 2", "lighting rgb = 1, 2, 3, 4", "lighting rgb = 10, x, 10", "lighting rgb = 2000, 0, 0",
			"lighting min = -0.5", "lighting lights = 13", "lighting lights = 4, 5", "lighting lights = 2.5", "specular = 2", "metallic = 1.5",
			"normals = bumpy", "shadow = soft", "shell normals = up", "dlight response = sideways", "dlight response = origin 0",
			"no equals sign here", "= 1", "foo = 1", "specular =", "skin = ../../autoexec.cfg", "skin = C:/windows/x.png", "skin = /abs.png",
			"skin = \\\\server\\x.png", "skin = models/a/b/c/d/e/f/g/h/i/j/k/l/m/n/o/p/q/r/s/t/u/v/w/x/y/z/aaaa.png", "skin 99 = x.png",
			"skin 3 = ../x.png", "alpha = mask 2", "alpha = opaque 0.5", "alpha = translucent", "reflection = x.png, beta",
			"env = c:x.png", "mr texture = ..", "texture scale = raw", "texture max size = 512", "material :", "material x", "roughness = 0.5 0.5",
		};
		int		n = (int)(sizeof(bad) / sizeof(bad[0]));

		buf[0] = 0;
		for (i = 0; i < n; i++)
		{
			strcat (buf, bad[i]);
			strcat (buf, "\n");
		}
		strcat (buf, "roughness = 0.5\n");
		e = PT_Parse (buf, 0, &set);
		PT_CHECK (e == n && pt_nmsg == n && set.num == 1 && set.lines[0].key != 0, "rejections: %d errors, %d messages, %d kept (want %d, %d, 1):\n%s", e, pt_nmsg, set.num, n, n, pt_msgs);
		PT_CHECK (strstr (pt_msgs, "t.props line 1:") && !strstr (pt_msgs, "line ignored"), "messages name the file and line:\n%s", pt_msgs);
		PT_CHECK (set.nerr == 32 && set.errors == n && set.err[0].line == 1 && set.err[0].msg[0], "the first 32 errors are kept for the validator (%d kept of %d)", set.nerr, set.errors);
		e = PT_Parse ("alpha = mask\n", 0, &set);
		PT_CHECK (e == 0 && set.num == 1 && PT_NEAR (set.lines[0].f[0], 0.5), "alpha = mask: cutoff 0.5 by default");
		e = PT_Parse ("material 0:\nlighting min = 0.3\n", 0, &set);
		PT_CHECK (e == 1 && set.num == 0, "model key in a block rejected");
		e = PT_Parse ("specular = 1\ntexture scale = raw\ntexture max size = 512\nlighting min = 0.3\nskin = x.png\nmaterial 0:\n", 1, &set);
		PT_CHECK (e == 3 && set.num == 3, "texture file: material + texture keys kept, model key / skin / block rejected (%d errors, %d kept)", e, set.num);
	}

	// ---- 3. path rules
	PT_CHECK (RM_PropsCheckPath ("models/x/y.png") && RM_PropsCheckPath ("a.tga"), "good paths");
	PT_CHECK (!RM_PropsCheckPath ("../x.png") && !RM_PropsCheckPath ("a/../b.png") && !RM_PropsCheckPath ("C:/x.png") && !RM_PropsCheckPath ("/x.png")
		&& !RM_PropsCheckPath ("\\x.png") && !RM_PropsCheckPath ("") && !RM_PropsCheckPath ("a\001b.png") && !RM_PropsCheckPath ("a*.png"), "bad paths");
	memset (buf, 'a', 70);
	buf[70] = 0;
	PT_CHECK (!RM_PropsCheckPath (buf), "64 characters or more rejected");

	// ---- 4. the resolver: derived defaults (layer 2) of an MDX and an MD2, and the engine defaults (layer 1)
	mdx = PT_LoadModel (mdxname, &am);
	md2 = PT_LoadModel (md2name, &a2);
	PT_CHECK (mdx && md2, "models load");
	if (!mdx || !md2)
		return 1;
	RM_PropsResolve (mdx, mdxname, RMP_RESOLVE_NOFILES);
	RM_PropsResolve (md2, md2name, RMP_RESOLVE_NOFILES);
	PT_CHECK (mdx->props.directional == RMP_DIR_LIGHTS && mdx->props.shadow == RMP_SHADOW_MDX && mdx->props.shell_normals == RMP_SHELL_RETAIL
		&& mdx->props.skin_scale == RMP_TEXSCALE_GAMMA && mdx->props.differs == 0, "MDX derived");
	PT_CHECK (md2->props.directional == RMP_DIR_VERTEX3 && md2->props.shadow == RMP_SHADOW_MD2 && md2->props.skin_scale == RMP_TEXSCALE_INTENSITY
		&& md2->num_mats == 1 && md2->mats[0].number == 0, "MD2 derived");
	PT_CHECK (mdx->props.ambient == 0.05f && mdx->props.minlight == 0.1f && mdx->props.point_scale == 0.4f && mdx->props.refl_los == 196.0f
		&& mdx->mats[0].env_gain == 1.4f && mdx->mats[0].spec_floor == 0.35f && mdx->mats[0].differs == 0, "engine defaults");

	// ---- 5. precedence: texture (layer 4) under the model (layer 5); retail spellings; a material number the model lacks
	PT_Parse ("roughness = 0.5\nmetallic = 0.25\nenv gain = 2\n", 1, &set);
	PT_Parse ("roughness = 0.2\nspecular = 1\nlighting directional = retail\nshadow = retail\nmaterial 7:\nmetallic = 1\n", 0, &set2);
	RM_PropsApply (mdx, &set, 4, 0, PT_Report, "tex.props");
	PT_Clear ();
	k = RM_PropsApply (mdx, &set2, 5, -1, PT_Report, "m.props");
	RM_PropsFinish (mdx);
	PT_CHECK (PT_NEAR (mdx->mats[0].roughness, 0.2) && PT_NEAR (mdx->mats[0].metallic, 0.25) && PT_NEAR (mdx->mats[0].env_gain, 2) && mdx->mats[0].spec == 1,
		"precedence: roughness %g (model 0.2 over texture 0.5), metallic %g (texture), env gain %g", mdx->mats[0].roughness, mdx->mats[0].metallic, mdx->mats[0].env_gain);
	PT_CHECK (mdx->props.directional == RMP_DIR_LIGHTS && mdx->props.shadow == RMP_SHADOW_MDX, "retail = the MDX rule");
	PT_CHECK (k == 1 && pt_nmsg == 1 && strstr (pt_msgs, "no material '7'"), "a material the model lacks is reported (%d):\n%s", k, pt_msgs);
	PT_CHECK (mdx->props.spec_any == 1 && (mdx->mats[0].differs & RMP_MD_ENVGAIN), "summaries after the layers");
	RM_PropsApply (md2, &set2, 5, -1, NULL, "m.props");
	RM_PropsFinish (md2);
	PT_CHECK (md2->props.directional == RMP_DIR_VERTEX3 && md2->props.shadow == RMP_SHADOW_MD2, "retail = the MD2 rule");
	// the texture layer applied after the model layer (the game: an actor's skin arrives after the model): the model's keys stay
	PT_Parse ("roughness = 0.7\nmetallic = 0.6\ntexture scale = raw\n", 1, &set);
	k = RM_PropsApplyTexture (md2, 0, &set);
	PT_CHECK (k == 1 && PT_NEAR (md2->mats[0].roughness, 0.2) && PT_NEAR (md2->mats[0].metallic, 0.6) && md2->mats[0].spec == 1 && md2->props.spec_any == 1,
		"texture after model: roughness %g (model's 0.2 kept), metallic %g (texture)", md2->mats[0].roughness, md2->mats[0].metallic);
	{
		int		sc, mx;

		PT_Parse ("texture scale = gamma\ntexture max size = 512\nspecular = 1\n", 1, &set);
		RM_ImagePropsUpload (&set, &sc, &mx);
		PT_CHECK (sc == RMP_TEXSCALE_GAMMA && mx == 512, "upload keys of a texture's .props");
	}

	// ---- 6. layer 3: a replacement's materials, then the model's X.props by material name and number
	{
		rm_material_t	mats[2];
		int				save_m = mdx->num_materials, save_g = mdx->gltf, j;
		rm_material_t	*save_p = mdx->materials;

		memset (mats, 0, sizeof(mats));
		strcpy (mats[0].name, "metal");
		mats[0].metallic = 0.9f; mats[0].roughness = 0.4f; mats[0].spec = 1; mats[0].mr_ofs = mats[0].image_ofs = -1;
		strcpy (mats[1].name, "glass");
		mats[1].roughness = 1; mats[1].alpha_mode = 2; mats[1].mr_ofs = mats[1].image_ofs = -1;
		mdx->materials = mats;
		mdx->num_materials = 2;
		mdx->gltf = 1;
		for (j = 0; j < mdx->num_meshes; j++)
			mdx->meshes[j].material = 1 + (j & 1);
		RM_PropsResolve (mdx, mdxname, RMP_RESOLVE_NOFILES);
		PT_CHECK (mdx->num_mats == 3 && mdx->mats[1].spec == 1 && PT_NEAR (mdx->mats[1].metallic, 0.9) && mdx->mats[2].alpha == RMP_ALPHA_BLEND
			&& mdx->props.shell_normals == RMP_SHELL_OWN, "glTF layer 3");
		PT_Parse ("material METAL:\nroughness = 0.1\nmaterial 1:\nalpha = opaque\n", 0, &set);
		RM_PropsApply (mdx, &set, 5, -1, PT_Report, "m.props");
		RM_PropsFinish (mdx);
		PT_CHECK (PT_NEAR (mdx->mats[1].roughness, 0.1) && PT_NEAR (mdx->mats[1].metallic, 0.9) && mdx->mats[2].alpha == RMP_ALPHA_OPAQUE,
			"layer 5 over layer 3 (by name, case-insensitive, and by number)");
		for (j = 0; j < mdx->num_meshes; j++)
			mdx->meshes[j].material = 0;
		mdx->materials = save_p;
		mdx->num_materials = save_m;
		mdx->gltf = save_g;
	}

	// ---- 7. files: the model's X.props through the file system, and the game-directory rule
	// the file is named after the FULL name of the model (design 18.2): X.mdx.props
	PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props", "lighting rgb = 255, 128, 0\nspecular = 1\n");
	PT_Clear ();
	k = RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (PT_NEAR (mdx->props.rgb[1], 128.0 / 255.0) && mdx->mats[0].spec == 1 && k == 0 && (mdx->props.differs & RMP_D_RGB) && !pt_nmsg, "X.mdx.props read from the file system (%d rejected)\n%s", k, pt_msgs);
	g_overlay_rank = 0;
	g_base_rank = 1;			// the model comes from a higher-priority directory than the overlay with the .props
	PT_Clear ();
	RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (mdx->props.rgb[1] == 1.0f && mdx->mats[0].spec == 0 && strstr (pt_msgs, "higher-priority"), "game-directory rule:\n%s", pt_msgs);
	g_base_rank = 0;
	// one error policy: a bad line rejects the whole file (nothing of it applies), and a block that names no material does too
	PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props", "lighting rgb = 255, 128, 0\nspecular = 1\nbad key = 1\n");
	PT_Clear ();
	k = RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (k == 1 && mdx->props.rgb[1] == 1.0f && mdx->mats[0].spec == 0 && strstr (pt_msgs, "unknown key") && strstr (pt_msgs, "rejected: 1 error(s)"), "a bad line rejects the file (%d)\n%s", k, pt_msgs);
	PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props", "specular = 1\nmaterial nosuch:\nroughness = 0.1\n");
	PT_Clear ();
	k = RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (k == 1 && mdx->mats[0].spec == 0 && strstr (pt_msgs, "no material 'nosuch'"), "a block that names no material rejects the file (%d)\n%s", k, pt_msgs);
	// the bare X.props: read when unambiguous, with a deprecation line; the full name wins when both exist; ambiguous with an image of the same base name: not read
	PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props");
	PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.props", "lighting rgb = 255, 64, 0\n");
	PT_Clear ();
	k = RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (k == 0 && PT_NEAR (mdx->props.rgb[1], 64.0 / 255.0) && pt_nmsg == 0, "the bare name is read when unambiguous (its deprecation line goes through RM_Diag, not the props report)");
	PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props", "lighting rgb = 255, 32, 0\n");
	k = RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (PT_NEAR (mdx->props.rgb[1], 32.0 / 255.0), "the full name wins over the bare one");
	PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props");
	PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.tga", "x");
	k = RM_PropsResolve (mdx, mdxname, 0);
	PT_CHECK (mdx->props.rgb[1] == 1.0f, "a bare name that a same-named image could claim is not read");
	{
		rm_propset_t	*ip;

		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx", "x");
		ip = RM_ImagePropsLoad ("models/weapons/v_tomgun/tomgun.tga");
		PT_CHECK (ip == NULL, "...and the image does not read it either");
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.mdx");
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.props");
		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.tga.props", "specular = 1\n");
		ip = RM_ImagePropsLoad ("models/weapons/v_tomgun/tomgun.tga");
		PT_CHECK (ip && ip->num == 1, "X.tga.props describes the image");
		free (ip);
		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.png.props", "specular = 1\n");
		ip = RM_ImagePropsLoad ("models/weapons/v_tomgun/tomgun.tga");
		PT_CHECK (ip == NULL, "X.tga.props and X.png.props together: neither is read");
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.tga.props");
		ip = RM_ImagePropsLoad ("models/weapons/v_tomgun/tomgun.tga");
		PT_CHECK (ip && ip->num == 1, "X.png.props describes a requested X.tga (the name of its replacement)");
		free (ip);
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.png.props");
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.tga");
	}

	// ---- 7b. the removed "skin own [PATH]" / "skin original" lines of X.frames are errors that name skin = ...; skin = ... in X.mdx.props is the way
	{
		char	amsg[200];

		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.frames", "state idle 30 11 loop\nskin own models/x/gold.png\n");
		k = RM_AnimAttach (mdx, mdxname, amsg, sizeof(amsg));
		PT_CHECK (k < 0 && strstr (amsg, "'skin' line was removed") && strstr (amsg, "skin = embedded") && !mdx->anim, "skin own in X.frames is rejected with the replacement named (%d: %s)", k, amsg);
		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.frames", "skin original\n");
		k = RM_AnimAttach (mdx, mdxname, amsg, sizeof(amsg));
		PT_CHECK (k < 0 && strstr (amsg, "removed"), "skin original in X.frames is rejected too (%d: %s)", k, amsg);
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.frames");
		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props", "skin = models/x/gold.png\n");
		RM_PropsResolve (mdx, mdxname, 0);
		PT_CHECK (mdx->mats[0].skin == RMP_SKIN_PATH && !strcmp (mdx->mats[0].skin_path, "models/x/gold.png"), "skin = PATH in X.mdx.props");
		PT_WriteFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props", "skin = embedded\n");
		RM_PropsResolve (mdx, mdxname, 0);
		PT_CHECK (mdx->mats[0].skin == RMP_SKIN_EMBEDDED && mdx->mats[0].skin_path[0] == 0, "skin = embedded in X.mdx.props");
		PT_RemoveFile (scratch, "models/weapons/v_tomgun/tomgun.mdx.props");
		RM_PropsResolve (mdx, mdxname, 0);
		PT_CHECK (mdx->mats[0].skin == RMP_SKIN_ENGINE, "no files: derived again");
	}

	// ---- 8. normals = smooth on Q8 models: unit normals oriented like the file's; RM_PropsFree puts fnorm back
	{
		rmodel_t	*ms[2];
		int			mi;

		ms[0] = mdx;
		ms[1] = md2;
		for (mi = 0; mi < 2; mi++)
		{
			rmodel_t	*rm = ms[mi];
			double		dsum = 0, worst = 0;
			int			n = 0, f, v;

			RM_PropsResolve (rm, "x", RMP_RESOLVE_NOFILES);
			PT_Parse ("normals = smooth\n", 0, &set);
			RM_PropsApply (rm, &set, 5, -1, NULL, "m.props");
			RM_PropsFinish (rm);
			PT_CHECK (rm->fnorm && rm->own_fnorm == rm->fnorm && rm->props.normals == RMP_NORMALS_SMOOTH, "smooth normals computed");
			if (!rm->fnorm)
				continue;
			for (f = 0; f < rm->num_frames; f += 7)
				for (v = 0; v < rm->num_poseverts; v++)
				{
					const float	*nv = rm->fnorm + ((size_t)f * rm->num_poseverts + v) * 3;
					int			idx = rm->vframes[(size_t)f * rm->num_poseverts + v].lightnormalindex;
					double		l = sqrt (nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]);

					if (fabs (l - 1) > worst)
						worst = fabs (l - 1);
					if (idx < 162)
					{
						dsum += nv[0] * r_avertexnormals[idx][0] + nv[1] * r_avertexnormals[idx][1] + nv[2] * r_avertexnormals[idx][2];
						n++;
					}
				}
			printf ("  smooth normals %s: %d frames, %d vertices, |n| - 1 at most %.2g, mean dot with the table normal %.3f\n", mi ? "MD2" : "MDX", rm->num_frames, rm->num_poseverts, worst, n ? dsum / n : 0);
			// oriented like the file's own normals (positive mean dot; the hard-edged view weapons and pickups have table normals far from the
			// averaged face normals: 0.25 .. 0.5; a smooth character body 0.94)
			PT_CHECK (worst < 1e-5 && n && dsum / n > 0.2, "smooth normals unit and oriented (mean dot %.3f)", n ? dsum / n : 0);
			RM_PropsFree (rm);
			PT_CHECK (rm->fnorm == NULL && rm->own_fnorm == NULL, "fnorm restored");
		}
	}

	// ---- 8b. world surfaces (P6): the values derived from the surface flags, then a texture's .props
	{
		rm_wmat_t	w;

		RM_WorldMatDerive (&w, 0);
		PT_CHECK (w.alpha == RMW_ALPHA_OPAQUE && w.alpha_value == 1.0f && w.refl_strength == 0 && !w.spec && w.flow == 0 && w.dlight == RMW_DLIGHT_AUTO
			&& w.rgb[0] == 1.0f && !w.refl_fake && w.env == 1 && w.env_strength == 0.4f && w.roughness == 1.0f, "world: plain surface");
		RM_WorldMatDerive (&w, SURF_ALPHA | SURF_TRANS33);
		PT_CHECK (w.alpha == RMW_ALPHA_MASK && w.alpha_value == 0.666f, "world: SURF_ALPHA (with the TRANS33 the loader adds) = mask, the engine's 0.666 test");
		RM_WorldMatDerive (&w, SURF_TRANS33);
		PT_CHECK (w.alpha == RMW_ALPHA_BLEND && w.alpha_value == 0.33f, "world: TRANS33 = blend 0.33");
		RM_WorldMatDerive (&w, SURF_TRANS66 | SURF_FLOWING | 0x400);
		PT_CHECK (w.alpha == RMW_ALPHA_BLEND && w.alpha_value == 0.66f && w.flow == 32.0f && w.spec == 1, "world: TRANS66, flowing (32 u/s), specular flag");
		RM_WorldMatDerive (&w, 0x4000 | 0x8000 | SURF_REFLECT_FAKE);
		PT_CHECK (w.refl_strength == 0.1f && w.refl_fake, "world: 0x4000 wins over 0x8000 (0.1), reflect fake");
		RM_WorldMatDerive (&w, 0x8000);
		PT_CHECK (w.refl_strength == 0.3f, "world: 0x8000 = 0.3");
		k = RM_WorldMat (&w, 0x400, NULL);
		PT_CHECK (k == 0 && w.differs == 0, "world: no .props, nothing differs");
		e = PT_Parse ("specular = 1\nroughness = 0.3\nenv strength = 0.7\nreflection strength = 0.5\nalpha = mask 0.4\nflow speed = 96\ndlight = on\nlighting rgb = 255, 200, 150\nmetallic = 1\n", 1, &set);
		PT_CHECK (e == 0 && set.num == 9, "world keys parse in a texture's .props (%d errors, %d lines):\n%s", e, set.num, pt_msgs);
		k = RM_WorldMat (&w, SURF_FLOWING, &set);
		PT_CHECK (k == 8 && w.spec == 1 && PT_NEAR (w.roughness, 0.3) && PT_NEAR (w.env_strength, 0.7) && PT_NEAR (w.refl_strength, 0.5) && w.alpha == RMW_ALPHA_MASK
			&& PT_NEAR (w.alpha_value, 0.4) && w.flow == 96.0f && w.dlight == RMW_DLIGHT_ON && PT_NEAR (w.rgb[1], 200.0 / 255.0)
			&& w.differs == (RMW_D_SPEC | RMW_D_ENV | RMW_D_RGB | RMW_D_ALPHA | RMW_D_REFL | RMW_D_FLOW | RMW_D_DLIGHT), "world: texture keys (%d applied, differs %x)", k, w.differs);
		e = PT_Parse ("flow speed = 32\nalpha = blend 0.33\n", 1, &set);
		RM_WorldMat (&w, SURF_FLOWING | SURF_TRANS33, &set);
		PT_CHECK (w.differs == 0, "world: a .props that repeats the derived values changes nothing (differs %x)", w.differs);
		e = PT_Parse ("flow speed = 10\ndlight = off\n", 0, &set);
		PT_CHECK (e == 2 && set.num == 0, "world-only keys rejected in a model's X.props");
		e = PT_Parse ("dlight = sometimes\nflow speed = -5\n", 1, &set);
		PT_CHECK (e == 2 && set.num == 0, "bad world values rejected");

		/* World texture normal-map & water-ripple keys */
		e = PT_Parse (
			"normal texture = textures/rama/hull_n.png\n"
			"normal scale = 1.4\n"
			"relief direct = 0.8\n"
			"relief specular = 1.2, 0.9, 0.7\n"
			"ripple tiling = 2.0, 3.5\n"
			"ripple scroll = 0.04, -0.02, -0.03, 0.05\n", 1, &set);
		PT_CHECK (e == 0 && set.num == 6, "world normal/ripple keys parse in texture .props (%d errors, %d lines):\n%s", e, set.num, pt_msgs);
		k = RM_WorldMat (&w, 0, &set);
		PT_CHECK (k == 6 && !strcmp (w.normal_path, "textures/rama/hull_n.png")
			&& PT_NEAR (w.normal_scale, 1.4) && PT_NEAR (w.relief_direct, 0.8)
			&& PT_NEAR (w.relief_spec[0], 1.2) && PT_NEAR (w.relief_spec[1], 0.9) && PT_NEAR (w.relief_spec[2], 0.7)
			&& w.relief_spec_set == 1 && w.roughness_set == 0
			&& PT_NEAR (w.ripple_tiling[0], 2.0) && PT_NEAR (w.ripple_tiling[1], 3.5)
			&& w.ripple_scroll_set == 1 && PT_NEAR (w.ripple_scroll[0][0], 0.04) && PT_NEAR (w.ripple_scroll[0][1], -0.02)
			&& PT_NEAR (w.ripple_scroll[1][0], -0.03) && PT_NEAR (w.ripple_scroll[1][1], 0.05)
			&& (w.differs & RMW_D_NORMAL) != 0 && (w.differs & RMW_D_SHADER) != 0,
			"world: normal/ripple keys applied (k=%d differs=%x)", k, w.differs);

		/* Single-value relief specular, 1-float ripple tiling, 2-float ripple scroll, auto-derived relief_spec */
		e = PT_Parse ("normal texture = textures/rama/sea_n.png\nripple tiling = 2.5\nripple scroll = 0.1, 0.0\n", 1, &set);
		PT_CHECK (e == 0 && set.num == 3, "world normal single-arg forms parse (%d errors)", e);
		RM_WorldMat (&w, SURF_WARP, &set);
		PT_CHECK (PT_NEAR (w.ripple_tiling[0], 2.5) && PT_NEAR (w.ripple_tiling[1], 2.5)
			&& PT_NEAR (w.ripple_scroll[0][0], 0.1) && PT_NEAR (w.ripple_scroll[1][0], 0.055)
			&& PT_NEAR (w.relief_spec[0], 1.0) && PT_NEAR (w.relief_spec[1], 1.0) && PT_NEAR (w.relief_spec[2], 1.0)
			&& (w.differs & RMW_D_NORMAL) != 0,
			"world: SURF_WARP auto-derives relief_spec=1 and 2-float ripple scroll derives layer 2");

		/* Matte wall without specular/SURF_WARP keeps relief_spec=0 unless set; specular=1 auto-derives relief_spec=1 */
		e = PT_Parse ("normal texture = textures/rama/wall_n.png\n", 1, &set);
		RM_WorldMat (&w, 0, &set);
		PT_CHECK (PT_NEAR (w.relief_spec[0], 0.0) && w.relief_spec_set == 0, "world: matte normal wall defaults relief_spec=0");
		e = PT_Parse ("normal texture = textures/rama/metal_n.png\nspecular = 1\n", 1, &set);
		RM_WorldMat (&w, 0, &set);
		PT_CHECK (PT_NEAR (w.relief_spec[0], 1.0) && w.spec == 1, "world: specular=1 normal wall auto-derives relief_spec=1");
		e = PT_Parse ("normal texture = textures/rama/metal_n.png\nspecular = 1\nrelief specular = 0\n", 1, &set);
		RM_WorldMat (&w, 0, &set);
		PT_CHECK (PT_NEAR (w.relief_spec[0], 0.0) && w.relief_spec_set == 1, "world: explicit relief specular=0 overrides auto-derive");

		/* normal texture = none disables normal map cleanly */
		e = PT_Parse ("normal texture = textures/rama/wall_n.png\nnormal texture = none\n", 1, &set);
		PT_CHECK (e == 0 && set.num == 2, "normal texture = none parses");
		RM_WorldMat (&w, 0, &set);
		PT_CHECK (w.normal_path[0] == 0 && (w.differs & RMW_D_NORMAL) == 0, "normal texture = none clears RMW_D_NORMAL");

		/* Rejected in model .props and bad values rejected in texture .props */
		e = PT_Parse ("normal texture = textures/a.png\nnormal scale = 1\nrelief direct = 1\nrelief specular = 1\nripple tiling = 1\nripple scroll = 0.1, 0.1\n", 0, &set);
		PT_CHECK (e == 6 && set.num == 0, "world normal/ripple keys rejected in model .props (%d errors)", e);
		e = PT_Parse ("normal texture = ../escape.png\nnormal scale = 12\nrelief direct = 5\nrelief specular = 1, 2\nripple tiling = 0\nripple scroll = 0.1\n", 1, &set);
		PT_CHECK (e == 6 && set.num == 0, "invalid world normal/ripple values rejected (%d errors)", e);
	}

	// ---- 9. fuzz: mutated and random texts, parsed and applied; every kept line must satisfy the value rules
	{
		static const char *seeds[] = {
			"lighting = directional\nlighting rgb = 12,23,100\nspecular = 1\nmaterial 0:\nskin = models/x/y.png\nskin 2 = a/b.tga\nalpha = mask 0.5\n",
			"material body:\nreflection = textures/r.tga, alpha\nenv = engine\nenv gain = 3\nmr texture = embedded\ndlight response = world\n",
		};
		static const char *keys[] = { "lighting", "lighting rgb", "lighting lights", "normals", "skin", "skin 3", "alpha", "reflection", "env", "dlight response", "material 2:", "glow" };
		static const char *vals[] = { "1", "0.5, 2", "mask 0.1", "../x", "a/b.png", "origin linear 4", "-3", "1e30", "nan", "table", "", ", , ,", "world", "embedded" };
		static const char alphabet[] = " =,:#\n0123456789.abcdefghilmnorstuvwxyz/_-";
		int		it, bad_lines = 0;

		for (it = 0; it < nfuzz; it++)
		{
			char	t[1024];
			int		len, r = PT_Rand () % 4, j;

			strcpy (t, seeds[it & 1]);
			len = (int)strlen (t);
			if (r == 0)
			{
				for (j = 0; j < 1 + (int)(PT_Rand () % 8); j++)
					t[PT_Rand () % len] = (char)(PT_Rand () & 0xff);
			}
			else if (r == 1)
				t[PT_Rand () % len] = 0;
			else if (r == 2)
			{
				len = (int)(PT_Rand () % (sizeof(t) - 1));
				for (j = 0; j < len; j++)
					t[j] = (char)(PT_Rand () % 3 ? alphabet[PT_Rand () % (sizeof(alphabet) - 1)] : (PT_Rand () & 0xff));
				t[len] = 0;
			}
			else
			{
				_snprintf (t, sizeof(t), "%s = %s\n%s = %s\n", keys[PT_Rand () % 12], vals[PT_Rand () % 14], keys[PT_Rand () % 12], vals[PT_Rand () % 14]);
				t[sizeof(t) - 1] = 0;
			}
			PT_Parse (t, it & 1, &set);
			for (j = 0; j < set.num; j++)
			{
				const rm_propline_t	*pl = &set.lines[j];

				if (pl->path[0] && !RM_PropsCheckPath (pl->path))
					bad_lines++;
				for (k = 0; k < pl->n; k++)
					if (!(pl->f[k] == pl->f[k]) || pl->f[k] > 65536 || pl->f[k] < 0)
						bad_lines++;
			}
			RM_PropsResolve (mdx, mdxname, RMP_RESOLVE_NOFILES);
			RM_PropsApply (mdx, &set, (it & 1) ? 4 : 5, (it & 1) ? 0 : -1, NULL, "fuzz");
			RM_PropsFinish (mdx);
			if (it & 1)
			{
				rm_wmat_t	w;

				RM_WorldMat (&w, (int)(PT_Rand () & 0x1000fffc), &set);
				if (w.alpha_value < 0 || w.alpha_value > 1 || w.flow < 0 || w.roughness < 0 || w.roughness > 1)
					bad_lines++;
			}
			for (j = 0; j < mdx->num_mats; j++)
				if (mdx->mats[j].num_skinvars > RMP_MAX_SKINVARS || mdx->mats[j].roughness < 0 || mdx->mats[j].roughness > 1)
					bad_lines++;
		}
		PT_CHECK (bad_lines == 0, "fuzz: %d kept values break the rules", bad_lines);
		printf ("  fuzz: %d texts parsed and applied, no crash\n", nfuzz);
	}
	FxPropsTest (nfuzz);
	RM_PropsFree (mdx);
	RM_PropsFree (md2);
	RM_ArenaFree (&am);
	RM_ArenaFree (&a2);
	printf ("props test: %d checks, %d failures\n", pt_checks, pt_fail);
	return pt_fail ? 1 : 0;
}
