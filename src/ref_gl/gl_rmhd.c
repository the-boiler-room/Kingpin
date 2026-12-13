/*
Copyright (C) 2026 The kp-refgl contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

/*
 * gl_rmhd.c: sub-unit vertex positions for MD2 / MDX models.
 *
 * An MD2 / MDX frame stores each vertex as three bytes on a 256-step grid of the frame's box, so a slowly moving vertex
 * jumps from step to step: the model "wobbles". Two remedies, both producing rm->fpos (positions in frame units, the
 * draw decodes them as fpos * scale + translate, like the bytes):
 *
 *   HD frames. A frame of an HD file is 40 + 7 * num_xyz bytes instead of 40 + 4 * num_xyz: after the usual
 *   num_xyz * 4 bytes (x, y, z, normal index) come num_xyz * 3 signed bytes, a fraction of a step per axis:
 *   position = byte + signed byte / 256. Read by RM_HdFrames.
 *
 *   De-wobble (r_dewobble 1). For a standard file with more than 20 frames the positions are smoothed in time inside
 *   each animation sequence, in model space, and kept within half a step of the byte (RM_Dewobble). On
 *   player-sized models (more than 380 frames) the normals of the vertices a seam duplicates are averaged too, so the
 *   seam does not show in the lighting (RM_SeamNormals).
 *
 * The de-wobble follows the smoothing hypov8 wrote for Kingpin's player models (with MH's sequence smoothing); this
 * version also: smooths in model space (every frame has its own box, so the bytes of two frames are not comparable), with a
 * filter that keeps real movement and a clamp to the byte's step instead of counting the frames above and below (which
 * moves vertices further from their true positions than the bytes are), keeps non-looping sequences from blending their
 * last frame into their first, groups seam vertices only when they coincide in every frame (not only the first), applies
 * the pair rules in every frame and when choosing the pair of a seam of three or more vertices (one pair per seam, as the
 * original: the others keep their normals), and picks the nearest table normal rather than the first one within about
 * 14 degrees.
 */
#define R_LOG_AREA	LA_MODEL
#include "gl_local.h"
#include "gl_rmodel.h"

#define NUMVERTEXNORMALS	162
extern float	r_avertexnormals[NUMVERTEXNORMALS][3];

cvar_t	*r_dewobble;

#define HD_RADIUS			2			// frames on each side the time smoothing looks at (5 in all)
#define DW_MIN_FRAMES		20			// models with this many frames or fewer are left as they are
#define SEAM_MIN_FRAMES		380			// the seam normals: player-sized models only

//=============================================================================
// HD frames

void RM_HdFrames (const byte *file, int len, int ofs_frames, int framesize, int num_frames, int num_xyz, const dtrivertx_t *vframes, float *fpos)
{
	int		f, v, k;

	for (f = 0; f < num_frames; f++)
	{
		__int64				hd = (__int64)ofs_frames + (__int64)f * framesize + 40 + (__int64)num_xyz * 4;
		const dtrivertx_t	*fv = vframes + (size_t)f * num_xyz;
		float				*o = fpos + (size_t)f * num_xyz * 3;

		for (v = 0; v < num_xyz; v++)
			for (k = 0; k < 3; k++)
			{
				__int64	at = hd + v * 3 + k;
				int		frac = (at >= 0 && at < len) ? (signed char)file[at] : 0;		// beyond the file: no fraction

				float	p = fv[v].v[k] + frac / 256.0f;

				o[v * 3 + k] = p < 0 ? 0 : (p > 255 ? 255 : p);		// inside the frame's box, which the cull uses
			}
	}
}

// a pose vertex as the file has it, in frame units (see gl_rmodel.h)
float RM_FileVert (const rmodel_t *rm, int f, int pv, int axis)
{
	const size_t	at = (size_t)f * rm->num_poseverts + pv;

	return rm->fpos && !rm->dewobbled ? rm->fpos[at * 3 + axis] : rm->vframes[at].v[axis];
}

int RM_FileNormal (const rmodel_t *rm, int f, int pv)
{
	const size_t	at = (size_t)f * rm->num_poseverts + pv;

	return rm->file_normals ? rm->file_normals[at] : rm->vframes[at].lightnormalindex;
}

//=============================================================================
// de-wobble: positions

// frame names of one sequence share the name up to the trailing digits ("run01", "run02"; "1pstl_rdy_01"). Names that do not
// tell the animations apart ("frame000".."frame197", digits only) make one sequence of several: the smoothing then runs across
// their boundaries, still within half a step of each byte
static int DW_BaseLen (const char *name)
{
	int		n = 0;

	while (n < 16 && name[n])
		n++;
	while (n > 1 && name[n - 1] >= '0' && name[n - 1] <= '9')
		n--;
	return n;
}

static int DW_SameSequence (const rm_frame_t *a, const rm_frame_t *b)
{
	int		la = DW_BaseLen (a->name), lb = DW_BaseLen (b->name);

	return la == lb && !memcmp (a->name, b->name, la);
}

// a sequence loops when its last frame is about as close to its first as its frames are to each other.
// model: [num_frames][np][3] the model-space positions (byte * scale + translate)
static int DW_Loops (const rm_frame_t *frames, const float *model, int np, int first, int count)
{
	double	step = 0, wrap = 0, cell = 0;
	int		f, i, k;
	const int	n3 = np * 3;

	if (count < 3)
		return 0;
	for (f = first; f < first + count - 1; f++)
	{
		const float	*a = model + (size_t)f * n3, *b = a + n3;

		for (i = 0; i < n3; i++)
			step += fabs (b[i] - a[i]);
	}
	step /= count - 1;
	{
		const float	*a = model + (size_t)first * n3, *b = model + (size_t)(first + count - 1) * n3;

		for (i = 0; i < n3; i++)
			wrap += fabs (b[i] - a[i]);
	}
	for (k = 0; k < 3; k++)
		cell += frames[first].scale[k] * np;
	return wrap <= step * 1.5 + cell * 0.5;
}

/*
Every frame has its own box (scale, translate), so the bytes of two frames are not comparable: the smoothing is done in
model space, over the frames within HD_RADIUS. Where the vertex is nearly still (its positions in the window span less than
DW_STILL steps) it takes the weighted mean (1 2 3 2 1), which removes the most step noise; where it moves, a quadratic
Savitzky-Golay fit (-3 12 17 12 -3) / 35, which keeps steady movement, peaks and turns instead of flattening them as a mean
does. Then the result goes back to the frame's own units, clamped to half a step either side of the byte: the byte was the
nearest step, so the true position is within that half step. A loop wraps around; a sequence that does not loop repeats its
end frames instead. Sequences of fewer than four frames use the mean (1 2 1).

Against quantised synthetic motion with a known true position, the RMS error in steps (bytes alone: 0.29 in every case):
slow drift 0.15, real movement of several steps a frame 0.23, a one-frame bob 0.19. The mean alone: 0.14 / 0.50 / 0.19
(worse than the bytes on movement); the Savitzky-Golay fit alone: 0.20 / 0.23 / 0.23.
*/
#define DW_STILL	2.5f

static void DW_Sequence (const rm_frame_t *frames, const dtrivertx_t *vframes, const float *model, float *fpos, int np, int first, int count)
{
	static const float	mean5[5] = { 1, 2, 3, 2, 1 }, sg5[5] = { -3, 12, 17, 12, -3 }, mean3[3] = { 1, 2, 1 };
	int		loops = DW_Loops (frames, model, np, first, count);
	int		radius = count / 2 < HD_RADIUS ? count / 2 : HD_RADIUS;
	int		f, v, k, d;
	const int	n3 = np * 3;

	if (radius < 1)
		return;
	for (f = 0; f < count; f++)
	{
		const rm_frame_t	*cf = &frames[first + f];
		const float			*tap[2 * HD_RADIUS + 1];		// the window's frames, in model space

		for (d = -radius; d <= radius; d++)
		{
			int		j = f + d;

			if (loops)
				j = (j + count) % count;
			else
				j = j < 0 ? 0 : (j >= count ? count - 1 : j);
			tap[d + radius] = model + (size_t)(first + j) * n3;
		}
		for (v = 0; v < np; v++)
			for (k = 0; k < 3; k++)
			{
				float				c = vframes[(size_t)(first + f) * np + v].v[k], sum = 0, wsum = 0, t, lo, hi;
				float				win[2 * HD_RADIUS + 1], wmin = 1e30f, wmax = -1e30f;
				const float			*w;

				if (!(cf->scale[k] > 1e-9f))
					continue;		// a flat axis: the byte is all there is
				for (d = 0; d <= 2 * radius; d++)
				{
					win[d] = tap[d][v * 3 + k];
					if (win[d] < wmin)
						wmin = win[d];
					if (win[d] > wmax)
						wmax = win[d];
				}
				if (radius < 2)
					w = mean3;
				else
					w = wmax - wmin < DW_STILL * cf->scale[k] ? mean5 : sg5;
				for (d = 0; d <= 2 * radius; d++)
				{
					sum += w[d] * win[d];
					wsum += w[d];
				}
				t = (sum / wsum - cf->translate[k]) / cf->scale[k];
				lo = c - 0.5f < 0 ? 0 : c - 0.5f;
				hi = c + 0.5f > 255 ? 255 : c + 0.5f;
				fpos[((size_t)(first + f) * np + v) * 3 + k] = t < lo ? lo : (t > hi ? hi : t);
			}
	}
}

int RM_DewobbleWanted (int num_frames)
{
	return r_dewobble && r_dewobble->value && num_frames > DW_MIN_FRAMES;
}

void RM_Dewobble (const rm_frame_t *frames, const dtrivertx_t *vframes, float *fpos, int num_frames, int np)
{
	int		first = 0, f, v, k;
	float	*model = (float *)malloc ((size_t)num_frames * np * 3 * sizeof(float));

	// the bytes as they are, and every position in model space once (the smoothing reads each one five times)
	for (f = 0; f < num_frames; f++)
		for (v = 0; v < np; v++)
			for (k = 0; k < 3; k++)
			{
				float	b = vframes[(size_t)f * np + v].v[k];

				fpos[((size_t)f * np + v) * 3 + k] = b;
				if (model)
					model[((size_t)f * np + v) * 3 + k] = b * frames[f].scale[k] + frames[f].translate[k];
			}
	if (!model)
		return;		// out of memory: the bytes as they are
	for (f = 1; f <= num_frames; f++)
		if (f == num_frames || !DW_SameSequence (&frames[first], &frames[f]))
		{
			DW_Sequence (frames, vframes, model, fpos, np, first, f - first);
			first = f;
		}
	free (model);
}

//=============================================================================
// de-wobble: seam normals

enum { PART_OTHER, PART_HEAD, PART_BODY, PART_LEGS };

// VectorNormalize's arithmetic (q_shared.c), here so the loader and its offline tests need nothing more
static float SN_Normalize (float *v)
{
	float	length = v[0] * v[0] + v[1] * v[1] + v[2] * v[2], ilength;

	length = (float)sqrt (length);
	if (length)
	{
		ilength = 1 / length;
		v[0] *= ilength;
		v[1] *= ilength;
		v[2] *= ilength;
	}
	return length;
}

static byte SN_Nearest (const float *n)
{
	float	best = -2;
	int		i, idx = 0;

	for (i = 0; i < NUMVERTEXNORMALS; i++)
	{
		float	d = DotProduct (n, r_avertexnormals[i]);

		if (d > best)
		{
			best = d;
			idx = i;
		}
	}
	return (byte)idx;
}

// whether the normals of a and b in frame fr may be averaged
static int SN_PairOk (const dtrivertx_t *fr, int a, int b, int part, int np)
{
	int		ia = fr[a].lightnormalindex, ib = fr[b].lightnormalindex;

	if (ia >= NUMVERTEXNORMALS || ib >= NUMVERTEXNORMALS)
		return 0;
	if (DotProduct (r_avertexnormals[ia], r_avertexnormals[ib]) < -0.2f)
		return 0;		// facing opposite ways: an inner cap, not a seam
	if (part == PART_BODY && np == 277 && (a == 139 || a == 140 || b == 139 || b == 140))
		return 0;		// the female body's chest: a crease, not a seam
	if (part == PART_BODY || part == PART_LEGS)
	{
		// the neck cap in body.mdx, the soles in legs.mdx: a hard edge on purpose
		float	up = part == PART_LEGS ? -1.0f : 1.0f;

		if (r_avertexnormals[ia][2] * up > 0.7f || r_avertexnormals[ib][2] * up > 0.7f)
			return 0;
	}
	return 1;
}

static int SN_Coincide (const dtrivertx_t *vframes, int np, int nf, int a, int b)
{
	int		f;

	for (f = 0; f < nf; f++)
	{
		const dtrivertx_t	*fa = &vframes[(size_t)f * np + a], *fb = &vframes[(size_t)f * np + b];

		if (fa->v[0] != fb->v[0] || fa->v[1] != fb->v[1] || fa->v[2] != fb->v[2])
			return 0;
	}
	return 1;
}

static int SN_Part (const char *name)
{
	int		n = (int)strlen (name);

	if (n >= 8 && !Q_stricmp ((char *)name + n - 8, "head.mdx"))
		return PART_HEAD;
	if (n >= 8 && !Q_stricmp ((char *)name + n - 8, "body.mdx"))
		return PART_BODY;
	if (n >= 8 && !Q_stricmp ((char *)name + n - 8, "legs.mdx"))
		return PART_LEGS;
	return PART_OTHER;
}

void RM_SeamNormals (const char *name, dtrivertx_t *vframes, int num_frames, int np)
{
	int		part = SN_Part (name), a, b, f, pairs = 0;
	int		*pair_a, *pair_b, *used;
	static byte	nearest[NUMVERTEXNORMALS][NUMVERTEXNORMALS];		// 0xff: not worked out yet, 0xfe: the two cancel

	if (num_frames <= SEAM_MIN_FRAMES || np < 2)
		return;
	memset (nearest, 0xff, sizeof(nearest));
	pair_a = (int *)malloc ((size_t)np * sizeof(int));
	pair_b = (int *)malloc ((size_t)np * sizeof(int));
	used = (int *)calloc ((size_t)np, sizeof(int));
	if (!pair_a || !pair_b || !used)
	{
		free (pair_a); free (pair_b); free (used);
		return;
	}

	// the vertices at one place in every frame; of each group the two with the closest normals that may be averaged
	for (a = 0; a < np; a++)
	{
		int		group[8], count = 1, best_a = -1, best_b = -1, i, j;
		float	best = -2;

		if (used[a])
			continue;
		group[0] = a;
		for (b = a + 1; b < np && count < 8; b++)
			if (!used[b] && SN_Coincide (vframes, np, num_frames, a, b))
			{
				group[count++] = b;
				used[b] = 1;
			}
		if (count < 2)
			continue;
		for (i = 0; i < count; i++)
			for (j = i + 1; j < count; j++)
			{
				int		ia = vframes[group[i]].lightnormalindex, ib = vframes[group[j]].lightnormalindex;
				float	d;

				if (!SN_PairOk (vframes, group[i], group[j], part, np))
					continue;
				d = DotProduct (r_avertexnormals[ia], r_avertexnormals[ib]);
				if (d > best)
				{
					best = d;
					best_a = group[i];
					best_b = group[j];
				}
			}
		if (best_a >= 0)
		{
			pair_a[pairs] = best_a;
			pair_b[pairs] = best_b;
			pairs++;
		}
	}

	// both take the table normal nearest their average, in every frame where the pair rules hold
	for (f = 0; f < num_frames; f++)
	{
		dtrivertx_t	*fr = vframes + (size_t)f * np;
		int			p;

		for (p = 0; p < pairs; p++)
		{
			int		ia = fr[pair_a[p]].lightnormalindex, ib = fr[pair_b[p]].lightnormalindex;
			float	n[3];

			// the pair rules again in this frame: a crease that only lines up in frame 0 (an armpit, a fold) keeps its own
			// normals where its two sides turn apart
			if (!SN_PairOk (fr, pair_a[p], pair_b[p], part, np))
				continue;
			{
				byte	*m = &nearest[ia][ib];

				if (*m == 0xff)
				{
					VectorAdd (r_avertexnormals[ia], r_avertexnormals[ib], n);
					*m = SN_Normalize (n) < 1e-6f ? 0xfe : SN_Nearest (n);
				}
				if (*m == 0xfe)
					continue;		// the two cancel: no average
				fr[pair_a[p]].lightnormalindex = fr[pair_b[p]].lightnormalindex = *m;
			}
		}
	}
	R_Printf (PRINT_DEVELOPER, "%s: seam normals averaged on %i vertex pairs\n", name, pairs);
	free (pair_a);
	free (pair_b);
	free (used);
}
