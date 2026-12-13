/*
 * rmgltf_test_tan.c (included by rmgltf_test.c): design 22.3, the tangents of glTF replacements against the values tools/models/mktan_test.py
 * works out from its construction.
 *
 *   rmgltf_test tan DIR       (DIR: the output of mktan_test.py)
 *
 * Per model: every listed triangle (found by its centroid in the frame) must have the listed tangent at all three corners, as the vertex
 * shader would use it (skeletal: skinned by the pose's blended matrix like the normal; morph without tangent deltas: the base tangent
 * re-orthogonalised against the frame's normal); within 0.5 degrees, w equal. Also the generated / split counts, the number of tangent
 * frames, and that a file loaded twice gives the same bytes (vertices, indexes, tangents).
 */

typedef struct
{
	int		frame;
	float	c[3], t[3];
	int		w;
} tantri_t;

static rmodel_t *TanLoad (const char *dir, const char *name, int nf, rm_arena_t *a)
{
	char		path[1024];
	void		*gb = NULL;
	int			gl;
	rm_error_t	err;
	rmodel_t	*o, *g;

	Com_sprintf (path, sizeof(path), "%s/models/tan/%s.glb", dir, name);
	gl = LoadWhole (path, &gb);
	if (gl <= 0)
	{
		printf ("  %s: can't read %s\n", name, path);
		return NULL;
	}
	o = SynthOrig (nf, 0, NULL);
	RM_ArenaInit (a, 0);
	memset (&err, 0, sizeof(err));
	Com_sprintf (path, sizeof(path), "models/tan/%s.md2", name);
	g = RM_LoadGltf (a, path, o, (const byte *)gb, gl, 0, &err);
	free (gb);
	if (!g)
		printf ("  %s: rejected: %s\n", name, err.drop_msg);
	return g;
}

// the tangent a corner's vertex has in frame f, as the vertex shader uses it
static void TanOf (const rmodel_t *g, int v, int f, const float *mats, float *out, float *w)
{
	const float	*t;
	float		l;

	if (g->skel)
	{
		rm_skinvert_t	sv = g->skel->verts[v];
		float			p[3];

		t = g->ftan + (size_t)v * 4;
		sv.pos[0] = sv.pos[1] = sv.pos[2] = 0;
		VectorCopy (t, sv.nrm);
		RM_SkelSkinVert (&sv, mats, p, out);
	}
	else
	{
		int		tf = g->tan_frames > 1 ? f : 0;

		t = g->ftan + ((size_t)tf * g->num_poseverts + v) * 4;
		VectorCopy (t, out);
		if (g->tan_frames == 1 && g->num_frames > 1)
		{
			// the shader's Gram-Schmidt against the frame's normal
			const float	*n = g->fnorm + ((size_t)f * g->num_poseverts + v) * 3;
			float		d = DotProduct (out, n);

			out[0] -= n[0] * d; out[1] -= n[1] * d; out[2] -= n[2] * d;
		}
	}
	l = (float)sqrt (DotProduct (out, out));
	if (l > 0)
	{
		out[0] /= l; out[1] /= l; out[2] /= l;
	}
	*w = t[3];
}

static void TanPos (const rmodel_t *g, int v, int f, const float *mats, float *out)
{
	if (g->skel)
	{
		float	n[3];

		RM_SkelSkinVert (&g->skel->verts[v], mats, out, n);
	}
	else
		memcpy (out, g->fpos + ((size_t)f * g->num_poseverts + v) * 3, 3 * sizeof(float));
}

static int TanCheck (const char *dir, const char *name, int nf, const tantri_t *tri, int ntri, int gen, int split, int frames, const char *same)
{
	rm_arena_t	a, b;
	rmodel_t	*g = TanLoad (dir, name, nf, &a);
	int			fails = 0, i, k;
	double		worst = 0;
	static float	mats[RM_MAX_JOINTS * 12];

	if (!g)
		return 1;
	if (!g->ftan)
	{
		printf ("  %s: no tangents\n", name);
		RM_ArenaFree (&a);
		return 1;
	}
	for (i = 0; i < ntri; i++)
	{
		const tantri_t	*e = &tri[i];
		int				hit = 0, m;

		if (g->skel)
			RM_SkelPose (g->skel, e->frame, e->frame, 0, 1, mats);
		for (m = 0; m < g->num_indexes; m += 3)
		{
			float	p[3][3], c[3];
			int		j;

			for (j = 0; j < 3; j++)
				TanPos (g, g->indexes[m + j], e->frame, mats, p[j]);
			for (j = 0; j < 3; j++)
				c[j] = (p[0][j] + p[1][j] + p[2][j]) / 3;
			if (fabs (c[0] - e->c[0]) > 1e-3 || fabs (c[1] - e->c[1]) > 1e-3 || fabs (c[2] - e->c[2]) > 1e-3)
				continue;
			hit = 1;
			for (j = 0; j < 3; j++)
			{
				float	t[3], w;
				double	ang;

				TanOf (g, g->indexes[m + j], e->frame, mats, t, &w);
				ang = acos (fmin (1.0, fmax (-1.0, (double)DotProduct (t, e->t)))) * 180 / M_PI;
				if (ang > worst)
					worst = ang;
				if (ang > 0.5 || (int)w != e->w)
				{
					printf ("  %s: frame %d triangle at (%g %g %g) corner %d (vertex %d): tangent (%.4f %.4f %.4f) w %g, expected (%.4f %.4f %.4f) w %d\n", name, e->frame,
						e->c[0], e->c[1], e->c[2], j, g->indexes[m + j], t[0], t[1], t[2], w, e->t[0], e->t[1], e->t[2], e->w);
					fails++;
				}
			}
		}
		if (!hit)
		{
			printf ("  %s: frame %d: no triangle at (%g %g %g)\n", name, e->frame, e->c[0], e->c[1], e->c[2]);
			fails++;
		}
	}
	if (gen >= 0 && g->tan_generated != gen)
	{
		printf ("  %s: generated %d, expected %d\n", name, g->tan_generated, gen);
		fails++;
	}
	if (split >= 0 && g->tan_split != split)
	{
		printf ("  %s: %d vertices split, expected %d\n", name, g->tan_split, split);
		fails++;
	}
	if (frames >= 0 && g->tan_frames != frames)
	{
		printf ("  %s: %d tangent frames, expected %d\n", name, g->tan_frames, frames);
		fails++;
	}
	if (same)
	{
		// determinism: the same file again gives the same bytes
		rmodel_t	*h = TanLoad (dir, same, nf, &b);

		if (!h || h->num_poseverts != g->num_poseverts || h->num_indexes != g->num_indexes || h->tan_frames != g->tan_frames
			|| memcmp (h->indexes, g->indexes, g->num_indexes * sizeof(unsigned short))
			|| memcmp (h->ftan, g->ftan, (size_t)g->tan_frames * g->num_poseverts * 4 * sizeof(float)))
		{
			printf ("  %s: a second load differs\n", name);
			fails++;
		}
		else
			printf ("  %s: a second load is byte-identical (vertices, indexes, tangents)\n", name);
		if (h)
			RM_ArenaFree (&b);
	}
	printf ("  %-3s %-20s %d triangles checked, %d vertices, %d tangent frame(s), %d split, generated %d, worst angle %.4f degrees\n", fails ? "BAD" : "ok", name, ntri,
		g->num_poseverts, g->tan_frames, g->tan_split, g->tan_generated, worst);
	RM_ArenaFree (&a);
	(void)k;
	return fails;
}

static int TanTest (const char *dir)
{
	char		path[1024], line[512], name[128] = "", same[128] = "", kind[16];
	FILE		*f;
	tantri_t	tri[64];
	int			ntri = 0, nf = 1, gen = -1, split = -1, frames = -1, fails = 0, models = 0;

	SkelStubs (dir);
	Com_sprintf (path, sizeof(path), "%s/tan.txt", dir);
	f = fopen (path, "rb");
	if (!f)
	{
		printf ("can't read %s\n", path);
		return 2;
	}
	while (fgets (line, sizeof(line), f))
	{
		tantri_t	*e = &tri[ntri];

		if (sscanf (line, "model %127s %d %15s", name, &nf, kind) == 3)
		{
			ntri = 0;
			gen = split = frames = -1;
			same[0] = 0;
		}
		else if (ntri < 64 && sscanf (line, "tri %d %f %f %f %f %f %f %d", &e->frame, &e->c[0], &e->c[1], &e->c[2], &e->t[0], &e->t[1], &e->t[2], &e->w) == 8)
			ntri++;
		else if (sscanf (line, "gen %d", &gen) == 1 || sscanf (line, "split %d", &split) == 1 || sscanf (line, "frames %d", &frames) == 1
			|| sscanf (line, "same %127s", same) == 1)
			;
		else if (!strncmp (line, "end", 3))
		{
			fails += TanCheck (dir, name, nf, tri, ntri, gen, split, frames, same[0] ? same : NULL);
			models++;
		}
	}
	fclose (f);
	printf ("tangent test: %d models, %d failures\n", models, fails);
	return fails ? 1 : 0;
}
