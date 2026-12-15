/*
Copyright (C) 2026 The Community Kingpin contributors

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
 * gl_rmskel.c: the pose of a skeletal glTF replacement.
 *
 * The game drives a model with (frame, oldframe, backlerp). A skeletal replacement maps every frame number to a clip time
 * (rm_skel_t.frame_range / frame_t, from the X.frames sidecar) and is posed at the *continuous* time between the two frames, so a
 * clip keyed at 30 or 60 Hz plays smoothly while the server only sends 10 Hz frame numbers. The result is one 3x4 matrix per joint in
 * Quake axes: bind position (x, y, z, 1) times its three rows is the posed position. The vertex shader blends four of them per vertex
 * (gl_rmgpu.c); RM_SkelSkinVert does the same on the CPU for the vertices the CPU needs (emitters, bounds, tests).
 *
 * Matrices are column-major 4x4 (m[col * 4 + row]) as in glTF. Quake axes are glTF axes turned by C: (x, y, z) -> (x, -z, y).
 */
#include "gl_local.h"
#include "gl_rmodel.h"

int		rm_palette_size_override;
int		rm_palette_size_gpu;

int RM_PaletteSize (void)
{
	int		n = rm_palette_size_override ? rm_palette_size_override : (rm_palette_size_gpu ? rm_palette_size_gpu : 64);

	if (n < 8)
		n = 8;
	if (n > 128)
		n = 128;
	return n;
}

//=============================================================================
// small matrix helpers (column-major 4x4)

void RM_Mat4Mul (const float *a, const float *b, float *out)
{
	float	r[16];
	int		i, j;

	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++)
			r[j * 4 + i] = a[i] * b[j * 4] + a[4 + i] * b[j * 4 + 1] + a[8 + i] * b[j * 4 + 2] + a[12 + i] * b[j * 4 + 3];
	memcpy (out, r, sizeof(r));
}

// local transform from translation, rotation (unit quaternion xyzw) and scale: T * R * S
static void M4FromTRS (const float *t, const float *q, const float *s, float *m)
{
	float	x = q[0], y = q[1], z = q[2], w = q[3];

	m[0] = (1 - 2 * (y * y + z * z)) * s[0];
	m[1] = (2 * (x * y + z * w)) * s[0];
	m[2] = (2 * (x * z - y * w)) * s[0];
	m[3] = 0;
	m[4] = (2 * (x * y - z * w)) * s[1];
	m[5] = (1 - 2 * (x * x + z * z)) * s[1];
	m[6] = (2 * (y * z + x * w)) * s[1];
	m[7] = 0;
	m[8] = (2 * (x * z + y * w)) * s[2];
	m[9] = (2 * (y * z - x * w)) * s[2];
	m[10] = (1 - 2 * (x * x + y * y)) * s[2];
	m[11] = 0;
	m[12] = t[0]; m[13] = t[1]; m[14] = t[2]; m[15] = 1;
}

// glTF axes -> Quake axes (x, y, z) -> (x, -z, y), column-major
static const float rm_c_axes[16] = { 1, 0, 0, 0,   0, 0, 1, 0,   0, -1, 0, 0,   0, 0, 0, 1 };

//=============================================================================
// sampling

// the key interval of time t: returns i with times[i] <= t <= times[i + 1] and *u in 0..1 (t beyond the ends: clamped)
static int Track_Find (const rm_track_t *tr, float t, float *u)
{
	int		lo = 0, hi = tr->count - 1;

	if (tr->count == 1 || t <= tr->times[0])
	{
		*u = 0;
		return 0;
	}
	if (t >= tr->times[hi])
	{
		*u = 0;
		return hi;
	}
	while (hi - lo > 1)
	{
		int		mid = (lo + hi) >> 1;

		if (tr->times[mid] <= t)
			lo = mid;
		else
			hi = mid;
	}
	{
		float	dt = tr->times[hi] - tr->times[lo];

		*u = dt > 1e-9f ? (t - tr->times[lo]) / dt : 0;
	}
	return lo;
}

static void Q_Norm (float *q)
{
	float	l = (float)sqrt ((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);

	if (l > 1e-12f)
	{
		q[0] /= l; q[1] /= l; q[2] /= l; q[3] /= l;
	}
	else
	{
		q[0] = q[1] = q[2] = 0; q[3] = 1;
	}
}

static void Q_Slerp (const float *a, const float *b, float u, float *out)
{
	float	d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3], bb[4];
	float	wa, wb;
	int		k;

	for (k = 0; k < 4; k++)
		bb[k] = d < 0 ? -b[k] : b[k];
	if (d < 0)
		d = -d;
	if (d > 0.9995f)
	{
		wa = 1 - u;
		wb = u;
	}
	else
	{
		float	th = (float)acos ((double)d), sn = (float)sin ((double)th);

		wa = (float)sin ((double)((1 - u) * th)) / sn;
		wb = (float)sin ((double)(u * th)) / sn;
	}
	for (k = 0; k < 4; k++)
		out[k] = wa * a[k] + wb * bb[k];
	Q_Norm (out);
}

// value of a track at time t (n = 3 or 4 components); rest where the track has no keys
static void Track_Eval (const rm_track_t *tr, float t, const float *rest, int n, int is_quat, float *out)
{
	float	u;
	int		i, k;

	if (!tr || tr->count <= 0)
	{
		for (k = 0; k < n; k++)
			out[k] = rest[k];
		return;
	}
	i = Track_Find (tr, t, &u);
	if (tr->interp == 2)
	{
		// cubic spline: per key (in tangent, value, out tangent), tangents scaled by the key interval
		const float	*v0 = tr->vals + (size_t)(i * 3 + 1) * n;

		if (i >= tr->count - 1 || u == 0)
		{
			for (k = 0; k < n; k++)
				out[k] = v0[k];
		}
		else
		{
			const float	*b = tr->vals + (size_t)((i + 1) * 3) * n;			// in tangent of the next key, then its value
			const float	*m0 = tr->vals + (size_t)(i * 3 + 2) * n, *m1 = b, *v1 = b + n;
			float		dt = tr->times[i + 1] - tr->times[i];
			float		u2 = u * u, u3 = u2 * u;
			float		h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;

			for (k = 0; k < n; k++)
				out[k] = h00 * v0[k] + h10 * dt * m0[k] + h01 * v1[k] + h11 * dt * m1[k];
		}
		if (is_quat)
			Q_Norm (out);
		return;
	}
	if (tr->interp == 1 || i >= tr->count - 1 || u == 0)
	{
		for (k = 0; k < n; k++)
			out[k] = tr->vals[(size_t)i * n + k];
		return;
	}
	{
		const float	*a = tr->vals + (size_t)i * n, *b = tr->vals + (size_t)(i + 1) * n;

		if (is_quat)
			Q_Slerp (a, b, u, out);
		else
			for (k = 0; k < n; k++)
				out[k] = a[k] + (b[k] - a[k]) * u;
	}
}

// the local transform of every joint at time t of a clip: out[j * 10 ..] = translation (3), rotation quaternion xyzw (4), scale (3); rest where the clip has no track
void RM_SkelLocalClip (const rm_skel_t *s, int clip, float t, float *out)
{
	int		j, nj = s->num_joints;
	const rm_clip_t	*c = (clip >= 0 && clip < s->num_clips) ? &s->clips[clip] : NULL;

	if (c)
	{
		if (!(t >= 0))
			t = 0;
		if (t > c->duration)
			t = c->duration;
	}
	for (j = 0; j < nj; j++)
	{
		const float	*rest = s->rest + j * 10;
		float		*o = out + j * 10;

		Track_Eval (c ? &c->tracks[j * 3] : NULL, t, rest, 3, 0, o);
		Track_Eval (c ? &c->tracks[j * 3 + 1] : NULL, t, rest + 3, 4, 1, o + 3);
		Track_Eval (c ? &c->tracks[j * 3 + 2] : NULL, t, rest + 7, 3, 0, o + 7);
	}
}

// the joint matrices (3 rows of 4 per joint, Quake axes) of a set of local transforms (RM_SkelLocalClip's layout, or a blend of several)
void RM_SkelConcat (const rm_skel_t *s, const float *local, float *out)
{
	float	G[RM_MAX_JOINTS][16];
	int		oi, nj = s->num_joints;

	for (oi = 0; oi < nj; oi++)
	{
		int			j = s->order[oi];
		const float	*l = local + j * 10;
		float		L[16], P[16];
		int			p = s->parent[j];

		M4FromTRS (l, l + 3, l + 7, L);
		RM_Mat4Mul (s->pre + j * 16, L, L);
		if (p >= 0)
			RM_Mat4Mul (G[p], L, G[j]);
		else
			RM_Mat4Mul (rm_c_axes, L, G[j]);
		RM_Mat4Mul (G[j], s->k + j * 16, P);
		{
			float	*o = out + j * 12;
			int		r, cc;

			for (r = 0; r < 3; r++)
				for (cc = 0; cc < 4; cc++)
					o[r * 4 + cc] = P[cc * 4 + r];
		}
	}
}

void RM_SkelPoseClip (const rm_skel_t *s, int clip, float t, float *out)
{
	float	local[RM_MAX_JOINTS * 10];

	RM_SkelLocalClip (s, clip, t, local);
	RM_SkelConcat (s, local, out);
}

// 1 when frames a and b are neighbours inside one range of the mapping: the pose between them is one stretch of one clip
static int Skel_Neighbours (const rm_skel_t *s, int a, int b)
{
	return s->frame_range[a] >= 0 && s->frame_range[a] == s->frame_range[b] && (a - b == 1 || b - a == 1);
}

static int Skel_FrameClip (const rm_skel_t *s, int f)
{
	if (s->frame_range[f] >= 0)
		return s->ranges[s->frame_range[f]].clip;
	return s->num_clips > 0 ? 0 : -1;
}

void RM_SkelPose (const rm_skel_t *s, int frame, int oldframe, float backlerp, int same, float *out)
{
	if (same || frame == oldframe || backlerp <= 0)
	{
		RM_SkelPoseClip (s, Skel_FrameClip (s, frame), s->frame_t[frame], out);
		return;
	}
	if (backlerp >= 1)
	{
		RM_SkelPoseClip (s, Skel_FrameClip (s, oldframe), s->frame_t[oldframe], out);
		return;
	}
	if (Skel_Neighbours (s, frame, oldframe))
	{
		float	t = s->frame_t[frame] * (1 - backlerp) + s->frame_t[oldframe] * backlerp;

		RM_SkelPoseClip (s, Skel_FrameClip (s, frame), t, out);
		return;
	}
	{
		float	b[RM_MAX_JOINTS * 12];
		int		i, n = s->num_joints * 12;
		float	front = 1.0f - backlerp;

		RM_SkelPoseClip (s, Skel_FrameClip (s, frame), s->frame_t[frame], out);
		RM_SkelPoseClip (s, Skel_FrameClip (s, oldframe), s->frame_t[oldframe], b);
		for (i = 0; i < n; i++)
			out[i] = out[i] * front + b[i] * backlerp;
	}
}

// the pose of one sample of an animation request: the sample's position is a fractional frame number. Inside one range of the mapping the
// pose is the clip at the continuous time (a loop state runs on through the loop point: the range's frame step past its last frame); across
// ranges (a joined state, a frame in no range) the two poses of the neighbouring frames are blended, as RM_SkelPose does for a jump.
typedef struct
{
	int		clip;
	float	t, w;
} skel_piece_t;

static int Skel_SamplePieces (const rm_skel_t *s, int nframes, const ranim_sample_t *sm, skel_piece_t *out)
{
	float	pos = sm->pos, fr;
	int		f0, f1;

	if (!(pos >= 0))
		pos = 0;
	else if (pos > nframes)
		pos = (float)nframes;
	f0 = (int)floor ((double)pos);
	if (f0 > nframes - 1)
		f0 = nframes - 1;
	fr = pos - f0;
	if (fr < 1e-6f)
	{
		out[0].clip = Skel_FrameClip (s, f0);
		out[0].t = s->frame_t[f0];
		out[0].w = sm->weight;
		return 1;
	}
	f1 = f0 + 1;
	if (sm->flags & RANIM_LOOP)
	{
		int		i = f0 - sm->first;

		if (i >= 0 && i < sm->count)
			f1 = sm->first + (i + 1) % sm->count;
	}
	if (f1 > nframes - 1)
		f1 = nframes - 1;
	if (s->frame_range[f0] >= 0 && s->frame_range[f0] == s->frame_range[f1])
	{
		const rm_range_t	*r = &s->ranges[s->frame_range[f0]];
		float				step = r->count > 1 ? (r->t1 - r->t0) / (r->count - 1) : 0.1f;

		// the frames are in one range: one stretch of one clip (a loop's last frame to its first: the time runs on through the loop point)
		out[0].clip = r->clip;
		out[0].t = s->frame_t[f0] + step * fr;
		out[0].w = sm->weight;
		return 1;
	}
	out[0].clip = Skel_FrameClip (s, f0);
	out[0].t = s->frame_t[f0];
	out[0].w = sm->weight * (1 - fr);
	out[1].clip = Skel_FrameClip (s, f1);
	out[1].t = s->frame_t[f1];
	out[1].w = sm->weight * fr;
	return 2;
}

// RANIM_BLEND_LOCAL: the pieces (clip, time, weight) are blended in local joint space, one hierarchy concatenation at the end: translations and scales
// by weighted sum, rotations by the normalised weighted sum of quaternions with their signs aligned to the newest piece's (nlerp). A single piece is the
// clip's own pose. weights are renormalised to sum 1.
static void Skel_BlendLocal (const rm_skel_t *s, const skel_piece_t *pieces, int np, float *out)
{
	float	acc[RM_MAX_JOINTS * 10], tmp[RM_MAX_JOINTS * 10], ref[RM_MAX_JOINTS * 10];
	float	sum = 0;
	int		j, k, nj = s->num_joints;

	for (k = 0; k < np; k++)
		sum += pieces[k].w;
	if (np == 1 || !(sum > 0))
	{
		RM_SkelPoseClip (s, pieces[0].clip, pieces[0].t, out);
		return;
	}
	RM_SkelLocalClip (s, pieces[np - 1].clip, pieces[np - 1].t, ref);		// the newest piece: the sign reference of the quaternions
	memset (acc, 0, nj * 10 * sizeof(float));
	for (k = 0; k < np; k++)
	{
		float	w = pieces[k].w / sum;
		const float	*l = tmp;

		if (k == np - 1)
			l = ref;
		else
			RM_SkelLocalClip (s, pieces[k].clip, pieces[k].t, tmp);
		for (j = 0; j < nj; j++)
		{
			const float	*lj = l + j * 10, *rj = ref + j * 10;
			float		*a = acc + j * 10, sg = (lj[3] * rj[3] + lj[4] * rj[4] + lj[5] * rj[5] + lj[6] * rj[6]) < 0 ? -1.0f : 1.0f;
			int			c;

			for (c = 0; c < 3; c++)
			{
				a[c] += w * lj[c];
				a[7 + c] += w * lj[7 + c];
			}
			for (c = 0; c < 4; c++)
				a[3 + c] += w * sg * lj[3 + c];
		}
	}
	for (j = 0; j < nj; j++)
		Q_Norm (acc + j * 10 + 3);
	RM_SkelConcat (s, acc, out);
}

void RM_SkelPoseReq (const rm_skel_t *s, int nframes, const struct ranim_req_s *rqv, float *out)
{
	const ranim_req_t	*rq = (const ranim_req_t *)rqv;
	float				acc[RM_MAX_JOINTS * 12], tmp[RM_MAX_JOINTS * 12];
	skel_piece_t		pieces[2 * RANIM_MAX_SAMPLES];
	int					np = 0, i, k, n = s->num_joints * 12;

	for (i = 0; i < rq->num_samples && i < RANIM_MAX_SAMPLES; i++)
	{
		if (!(rq->samples[i].weight > 1e-6f))
			continue;
		np += Skel_SamplePieces (s, nframes, &rq->samples[i], pieces + np);
	}
	if (np == 0)
	{
		RM_SkelPoseClip (s, Skel_FrameClip (s, 0), s->frame_t[0], out);
		return;
	}
	if (rq->blendmode != RANIM_BLEND_LINEAR)
	{
		Skel_BlendLocal (s, pieces, np, out);
		return;
	}
	memset (acc, 0, n * sizeof(float));
	for (k = 0; k < np; k++)
	{
		RM_SkelPoseClip (s, pieces[k].clip, pieces[k].t, tmp);
		for (i = 0; i < n; i++)
			acc[i] += tmp[i] * pieces[k].w;
	}
	memcpy (out, acc, n * sizeof(float));
}

void RM_SkelSkinVert (const rm_skinvert_t *v, const float *mats, float *pos, float *nrm)
{
	float	m[12];
	int		i, k;

	memset (m, 0, sizeof(m));
	for (i = 0; i < RM_MAX_INFLUENCE; i++)
	{
		const float	*j = mats + v->gj[i] * 12;
		float		w = v->w[i] * (1.0f / 255.0f);

		if (!v->w[i])
			continue;
		for (k = 0; k < 12; k++)
			m[k] += j[k] * w;
	}
	for (k = 0; k < 3; k++)
		pos[k] = m[k * 4] * v->pos[0] + m[k * 4 + 1] * v->pos[1] + m[k * 4 + 2] * v->pos[2] + m[k * 4 + 3];
	if (nrm)
		for (k = 0; k < 3; k++)
			nrm[k] = m[k * 4] * v->nrm[0] + m[k * 4 + 1] * v->nrm[1] + m[k * 4 + 2] * v->nrm[2];
}
