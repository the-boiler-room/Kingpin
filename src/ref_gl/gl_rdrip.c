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
 * gl_rdrip.c: drip emitters of a map overlay.
 *
 * A node of the overlay with extras.kingpin.drip (gl_rovl.c parses it: OVL_NodeKeys) is a point that drops water: a leaking pipe, a wet vault.
 * Client-side and visual only, like the rest of the overlay: no sound, no game entity, nothing for the server.
 *
 * Stateless: drop k of an emitter leaves it at t_k = (k + 0.5 + jitter (u_k - 0.5)) / rate (u_k a hash of the emitter and k), so what is in the
 * air at any time is a function of the refdef time alone. It follows the game clock (timescale, pause, demos) and costs no memory per drop.
 * A drop falls from rest under the emitter's gravity; at load (DRIP_Finish) a vertical trace finds what it lands on: the map's solid, the map's
 * water (leaf contents), or an overlay surface (OVL_DownHit; a water material counts as water); `fall` replaces the trace with a fixed height.
 * The overlay is what the player sees: where the map's hit is solid and an overlay surface lies at most DRIP_BEHIND units below it (geometry
 * placed behind a replaced plane, the 8-unit placement rule), the drop lands on the overlay surface (assumed: the map's face there is a
 * hidden one; the test does not look the face up).
 * Landing: a burst of `splash` droplets thrown up and out (ballistic, back down to the landing height) and, on water, two expanding rings.
 *
 * Drawn after the particles (R_RenderView): ADDITIVE quads of the particle texture (a drop only ever brightens what is behind it, as water
 * catching the light does; alpha-blended drops read as dark scratches in front of a lit wall), no depth writes, depth tested (so the water's
 * depth, which R_DrawAlphaSurfaces writes after the translucent group, hides what is under the surface). Lit (`lit`, default): the colour
 * times the light at the landing point, read from the lightmap the player sees there (the overlay surface's own samples, OVL_SurfaceLight, or
 * the map's, RecursiveLightPoint; both with the light styles and gl_modulate) times `brightness` (default 4: a drop is a small lens and
 * glints with the lamps, well above the diffuse light; measured on pv_h v8.1: 0.28 under L2, a drop at 1 x that added 0.09 and could not
 * be seen in a 4K still), so a drop in a lamp's pool is bright and one in the dark is not.
 * Culled by PVS and area (the emitter's leaf or the landing leaf) and by the frustum (the box from the emitter to the splash).
 * Budget: at most DRIP_MAXLIVE drops in the air or splashing over all emitters; the rest are not drawn (counted in r_dripstats).
 */
#define R_LOG_AREA	LA_MAP		// this file's prints are in the map log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_fx.h"

#define DRIP_RING_SPEED		14.0f		// units per second (about 33 cm/s, a capillary-gravity ripple)
#define DRIP_RING_LIFE		0.8f		// seconds
#define DRIP_RING_WIDTH		0.6f		// units (a soft profile across it: the dot texture)
#define DRIP_RING_SEGS		24
#define DRIP_SPLASH_UP		0.14f		// droplet speed up, as a fraction of the impact speed (x splash_speed, x 0.6..1)
#define DRIP_SPLASH_OUT		0.10f		// droplet speed out (x splash_speed, x 0.5..1)
#define DRIP_BEHIND			8.5f		// an overlay surface this far below a solid map hit is the visible one (the 8-unit rule, + 0.5)

typedef struct
{
	drip_def_t	d;
	float		landz;					// where a drop ends (the surface below, or org - fall)
	float		h, tfall, vimp;			// height, fall time, impact speed
	float		after;					// seconds a drop is drawn after landing (splash, rings)
	int			water;					// lands on water: rings
	int			surf;					// the overlay surface it lands on (its light), -1 the map
	char		what[96];				// what it lands on (the developer line)
	mleaf_t		*leaf0, *leaf1;			// the emitter's leaf, the landing point's leaf
	float		mins[3], maxs[3];
	unsigned	seed;
} drip_t;

static struct
{
	model_t		*model;					// the world model the emitters belong to (DRIP_Finish), NULL before
	drip_t		e[DRIP_MAXEMITTERS];
	int			n;
	int			frame_live, frame_culled, frame_over;
} drip;

static cvar_t	*r_dripstats;

void DRIP_Clear (void)
{
	memset (&drip, 0, sizeof(drip));
}

int DRIP_Add (const drip_def_t *d)
{
	if (drip.n >= DRIP_MAXEMITTERS)
		return 0;
	memset (&drip.e[drip.n], 0, sizeof(drip.e[0]));
	drip.e[drip.n].d = *d;
	drip.e[drip.n].seed = 0x9E3779B9u * (unsigned)(drip.n + 1);
	drip.n++;
	return 1;
}

int DRIP_Count (void)
{
	return drip.n;
}

static int DRIP_IsWater (int contents)
{
	return (contents & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) != 0;
}

/*
DRIP_Finish (OVL_Finish, the end of the map load): what each emitter's drops land on. Refusals (the whole overlay, one line): an emitter inside the
map's solid or water, nothing below it within DRIP_MAXFALL units (without `fall`), or less than 1 unit above what it lands on.
*/
const char *DRIP_Finish (model_t *mod, const char *file)
{
	static char	err[256];
	int			i;

	if (!drip.n)
		return NULL;
	for (i = 0; i < drip.n; i++)
	{
		drip_t		*e = &drip.e[i];
		float		p1[3], p2[3], z = -1e30f, oz, frac, lo, hi;
		int			k, water = 0, owater = 0, osurf = -1;
		mleaf_t		*l;
		char		owhat[64];

		VectorCopy (e->d.org, p1);
		l = Mod_PointInLeaf (p1, mod);
		if (l->contents & CONTENTS_SOLID)
		{
			Com_sprintf (err, sizeof(err), "drip '%s' at (%g %g %g) is inside the map's solid", e->d.name, p1[0], p1[1], p1[2]);
			return err;
		}
		if (DRIP_IsWater (l->contents))
		{
			Com_sprintf (err, sizeof(err), "drip '%s' at (%g %g %g) is under water", e->d.name, p1[0], p1[1], p1[2]);
			return err;
		}
		e->leaf0 = l;
		if (!(e->d.gravity > 0))
			e->d.gravity = 800;		// the parse gives sv_gravity when the key is absent
		// the map: first solid below, then the first water above that (sampled every unit, refined to 1/64)
		VectorCopy (p1, p2);
		p2[2] -= DRIP_MAXFALL;
		frac = OVL_SolidFrac (mod, p1, p2);
		if (frac <= 1.0f)
		{
			z = p1[2] - frac * DRIP_MAXFALL;
			Com_sprintf (e->what, sizeof(e->what), "the map");
		}
		lo = z > -1e29f ? z : p2[2];
		for (hi = p1[2] - 1.0f; hi > lo; hi -= 1.0f)
		{
			float	q[3];

			q[0] = p1[0];
			q[1] = p1[1];
			q[2] = hi;
			if (DRIP_IsWater (Mod_PointInLeaf (q, mod)->contents))
			{
				float	a = hi, b = hi + 1.0f;		// a in water, b above it

				for (k = 0; k < 6; k++)
				{
					q[2] = (a + b) * 0.5f;
					if (DRIP_IsWater (Mod_PointInLeaf (q, mod)->contents))
						a = q[2];
					else
						b = q[2];
				}
				z = b;
				water = 1;
				Com_sprintf (e->what, sizeof(e->what), "the map's water");
				break;
			}
		}
		// the overlay's own surfaces: the highest one below wins, and one up to DRIP_BEHIND below a solid map hit (behind a replaced plane)
		e->surf = -1;
		if (OVL_DownHit (p1, DRIP_MAXFALL, &oz, &owater, &osurf, owhat, sizeof(owhat)) && (oz > z || (!water && z - oz <= DRIP_BEHIND)))
		{
			z = oz;
			water = owater;
			e->surf = osurf;
			Com_sprintf (e->what, sizeof(e->what), "overlay piece '%s'%s", owhat, owater ? " (water)" : "");
		}
		if (e->d.has_fall)
		{
			// a fixed height: water when the landing point is in the map's water or within 1 unit of an overlay water surface or the map's water
			float	q[3];

			e->landz = p1[2] - e->d.fall;
			q[0] = p1[0];
			q[1] = p1[1];
			q[2] = e->landz - 0.5f;
			e->water = DRIP_IsWater (Mod_PointInLeaf (q, mod)->contents) || (water && fabs (z - e->landz) <= 1.0f);
			if (fabs (z - e->landz) > 1.0f)
				e->surf = -1;
			Com_sprintf (e->what, sizeof(e->what), "a fixed fall%s", e->water ? " onto water" : "");
		}
		else
		{
			if (z < -1e29f)
			{
				Com_sprintf (err, sizeof(err), "drip '%s' at (%g %g %g): nothing below it within %d units (give extras.kingpin.drip.fall)", e->d.name, p1[0],
					p1[1], p1[2], (int)DRIP_MAXFALL);
				return err;
			}
			e->landz = z;
			e->water = water;
		}
		e->h = p1[2] - e->landz;
		if (e->h < 1.0f)
		{
			Com_sprintf (err, sizeof(err), "drip '%s' at (%g %g %g) is %.2f units above what it lands on (at least 1)", e->d.name, p1[0], p1[1], p1[2], e->h);
			return err;
		}
		e->tfall = (float)sqrt (2.0 * e->h / e->d.gravity);
		e->vimp = e->d.gravity * e->tfall;
		{
			float	up = DRIP_SPLASH_UP * e->vimp * e->d.splash_speed, out = DRIP_SPLASH_OUT * e->vimp * e->d.splash_speed;
			float	air = e->d.splash ? 2.0f * up / e->d.gravity : 0, reach = out * air + e->d.size;
			float	ring = e->water && e->d.ring ? DRIP_RING_LIFE + 0.15f : 0;

			e->after = max (air, ring);
			if (e->water && e->d.ring)
				reach = max (reach, e->d.size * 0.5f + DRIP_RING_SPEED * DRIP_RING_LIFE + DRIP_RING_WIDTH);
			for (k = 0; k < 2; k++)
			{
				e->mins[k] = p1[k] - reach - 1;
				e->maxs[k] = p1[k] + reach + 1;
			}
			e->mins[2] = e->landz - 1;
			e->maxs[2] = p1[2] + e->d.size + 1;
			e->maxs[2] = max (e->maxs[2], e->landz + up * up / (2.0f * e->d.gravity) + e->d.size + 1);
		}
		{
			float	q[3];

			q[0] = p1[0];
			q[1] = p1[1];
			q[2] = e->landz + 0.5f;
			e->leaf1 = Mod_PointInLeaf (q, mod);
		}
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: drip '%s' at (%g %g %g): %.1f drops/s, falls %.1f units in %.2f s onto %s\n", file, e->d.name,
			p1[0], p1[1], p1[2], e->d.rate, e->h, e->tfall, e->what);
	}
	drip.model = mod;
	return NULL;
}

// a hash of the emitter, the drop and a channel, 0..1
static float DRIP_Rand (unsigned seed, int k, int ch)
{
	unsigned	h = seed ^ ((unsigned)k * 0x85EBCA77u) ^ ((unsigned)ch * 0xC2B2AE3Du);

	h ^= h >> 16;
	h *= 0x7FEB352Du;
	h ^= h >> 15;
	h *= 0x846CA68Bu;
	h ^= h >> 16;
	return (h >> 8) * (1.0f / 16777216.0f);
}

static void DRIP_Quad (const float *a, const float *b, const float *c, const float *d, const byte *col)
{
	// the particle texture's dot is in its texels 1..4 (gl_rmisc.c dottexture): 0.0625..0.6875 is the dot with half a texel of soft edge
	FX_Color4ubv (col);
	FX_TexCoord2f (0.0625f, 0.0625f);
	FX_Vertex3fv (a);
	FX_TexCoord2f (0.6875f, 0.0625f);
	FX_Vertex3fv (b);
	FX_TexCoord2f (0.6875f, 0.6875f);
	FX_Vertex3fv (c);
	FX_TexCoord2f (0.0625f, 0.6875f);
	FX_Vertex3fv (d);
}

// a camera-facing dot of radius r
static void DRIP_Dot (const float *p, float r, const byte *col)
{
	float	a[3], b[3], c[3], d[3];
	int		k;

	for (k = 0; k < 3; k++)
	{
		a[k] = p[k] - vright[k] * r - vup[k] * r;
		b[k] = p[k] + vright[k] * r - vup[k] * r;
		c[k] = p[k] + vright[k] * r + vup[k] * r;
		d[k] = p[k] - vright[k] * r + vup[k] * r;
	}
	DRIP_Quad (a, b, c, d, col);
}

// a falling drop: width w, from p (the drop's lower end) up by len, facing the eye about the vertical axis
static void DRIP_Streak (const float *p, float w, float len, const byte *col)
{
	float	side[3], v[3], l, a[3], b[3], c[3], d[3];
	int		k;

	VectorSubtract (p, r_origin, v);
	side[0] = -v[1];		// (0, 0, 1) x v
	side[1] = v[0];
	side[2] = 0;
	l = (float)sqrt (side[0] * side[0] + side[1] * side[1]);
	if (l < 0.001f)
		VectorCopy (vright, side);
	else
		VectorScale (side, 1.0f / l, side);
	for (k = 0; k < 3; k++)
	{
		a[k] = p[k] - side[k] * w * 0.5f;
		b[k] = p[k] + side[k] * w * 0.5f;
	}
	VectorCopy (b, c);
	VectorCopy (a, d);
	c[2] += len;
	d[2] += len;
	DRIP_Quad (a, b, c, d, col);
}

// a ring on the water: radius r, width w, at height z; across the width the dot texture's profile (soft edges), along it the dot's middle
static void DRIP_Ring (const float *o, float z, float r, float w, const byte *col)
{
	int		i;
	float	ri = max (0.0f, r - w * 0.5f), ro = r + w * 0.5f;

	FX_Color4ubv (col);
	for (i = 0; i < DRIP_RING_SEGS; i++)
	{
		float	a0 = i * (2.0f * (float)M_PI / DRIP_RING_SEGS), a1 = (i + 1) * (2.0f * (float)M_PI / DRIP_RING_SEGS);
		float	c0 = (float)cos (a0), s0 = (float)sin (a0), c1 = (float)cos (a1), s1 = (float)sin (a1);

		FX_TexCoord2f (0.375f, 0.0625f);
		FX_Vertex3f (o[0] + c0 * ri, o[1] + s0 * ri, z);
		FX_TexCoord2f (0.375f, 0.0625f);
		FX_Vertex3f (o[0] + c1 * ri, o[1] + s1 * ri, z);
		FX_TexCoord2f (0.375f, 0.6875f);
		FX_Vertex3f (o[0] + c1 * ro, o[1] + s1 * ro, z);
		FX_TexCoord2f (0.375f, 0.6875f);
		FX_Vertex3f (o[0] + c0 * ro, o[1] + s0 * ro, z);
	}
}

static byte DRIP_Byte (float x)
{
	return (byte)(x <= 0 ? 0 : x >= 1 ? 255 : (int)(x * 255.0f + 0.5f));
}

void DRIP_Draw (void)
{
	const byte	*areabits = r_newrefdef.areabits;
	float		t = r_newrefdef.time;
	int			i, begun = 0, cull = 0;

	drip.frame_live = drip.frame_culled = drip.frame_over = 0;
	if (!drip.n || !drip.model || drip.model != r_worldmodel || (r_newrefdef.rdflags & RDF_NOWORLDMODEL) || !OVL_DripsOn ())
		return;
	if (!r_dripstats)
		r_dripstats = ri.Cvar_Get ("r_dripstats", "0", 0);
	for (i = 0; i < drip.n; i++)
	{
		drip_t		*e = &drip.e[i];
		float		col[3], life = e->tfall + e->after;
		int			k, k0, k1, vis = 0;
		byte		c[4];

		// PVS and area: the emitter's leaf or the landing point's leaf
		if ((e->leaf0->visframe == r_visframecount && (!areabits || (areabits[e->leaf0->area >> 3] & (1 << (e->leaf0->area & 7)))))
			|| (e->leaf1->visframe == r_visframecount && (!areabits || (areabits[e->leaf1->area >> 3] & (1 << (e->leaf1->area & 7))))))
			vis = 1;
		if (!vis || R_CullBox (e->mins, e->maxs))
		{
			drip.frame_culled++;
			continue;
		}
		VectorCopy (e->d.color, col);
		if (e->d.lit)
		{
			float	p[3], q[3];

			p[0] = q[0] = e->d.org[0];
			p[1] = q[1] = e->d.org[1];
			p[2] = e->landz + 1.0f;
			q[2] = p[2] - 2048;
			if (e->surf >= 0 && OVL_SurfaceLight (e->surf, p, col))
				VectorCopy (col, p);
			else
			{
				int		found;

				r_lp_paint = 1;		// the lightmap the player sees, light paint included
				found = r_worldmodel->lightdata && RecursiveLightPoint (r_worldmodel->nodes, p, q) != -1;
				r_lp_paint = 0;
				if (found)
					VectorCopy (pointcolor, p);		// RecursiveLightPoint applies gl_modulate
				else
					VectorClear (p);
			}
			VectorCopy (e->d.color, col);
			for (k = 0; k < 3; k++)
				col[k] *= p[k] * e->d.brightness;
		}
		c[0] = DRIP_Byte (col[0]);
		c[1] = DRIP_Byte (col[1]);
		c[2] = DRIP_Byte (col[2]);
		if (r_dripstats->value == 2)
			ri.Con_Printf (PRINT_ALL, "drip '%s': colour %.3f %.3f %.3f\n", e->d.name, col[0], col[1], col[2]);
		k0 = (int)floor ((t - life) * e->d.rate) - 1;
		k1 = (int)floor (t * e->d.rate) + 1;
		for (k = k0; k <= k1; k++)
		{
			float	tk = (k + 0.5f + e->d.jitter * (DRIP_Rand (e->seed, k, 0) - 0.5f)) / e->d.rate;
			float	age = t - tk, p[3];

			if (age < 0 || age >= life)
				continue;
			if (drip.frame_live >= DRIP_MAXLIVE)
			{
				drip.frame_over++;
				continue;
			}
			drip.frame_live++;
			if (!begun)
			{
				FX_Begin ("drip");
				cull = qglIsEnabled (GL_CULL_FACE);
				FX_Bind (r_particletexture->texnum);
				FX_DepthMask (GL_FALSE);
				FX_Disable (GL_CULL_FACE);		// the quads are not all wound the same way (streaks face the eye about the vertical)
				FX_Enable (GL_BLEND);
				FX_BlendFunc (GL_SRC_ALPHA, GL_ONE);		// additive: a drop brightens what is behind it
				FX_TexEnv (GL_MODULATE);
				FX_BeginPrim (FXP_QUADS, FXV_B);
				begun = 1;
			}
			p[0] = e->d.org[0];
			p[1] = e->d.org[1];
			if (age < e->tfall)
			{
				// falling: from rest; the streak grows with the speed (streak = its length at impact) and trails above the drop
				float	v = e->d.gravity * age;

				p[2] = e->d.org[2] - 0.5f * e->d.gravity * age * age - e->d.size * 0.5f;
				c[3] = DRIP_Byte (e->d.alpha);
				DRIP_Streak (p, e->d.size, e->d.size + e->d.streak * (v / e->vimp), c);
			}
			else
			{
				float	tau = age - e->tfall;
				int		j;

				// the splash: droplets thrown up and out, back down to the landing height
				for (j = 0; j < e->d.splash; j++)
				{
					float	up = DRIP_SPLASH_UP * e->vimp * e->d.splash_speed * (0.6f + 0.4f * DRIP_Rand (e->seed, k, 3 * j + 1));
					float	out = DRIP_SPLASH_OUT * e->vimp * e->d.splash_speed * (0.5f + 0.5f * DRIP_Rand (e->seed, k, 3 * j + 2));
					float	ang = 2.0f * (float)M_PI * DRIP_Rand (e->seed, k, 3 * j + 3), air = 2.0f * up / e->d.gravity, z;

					if (tau >= air)
						continue;
					z = up * tau - 0.5f * e->d.gravity * tau * tau;
					p[0] = e->d.org[0] + (float)cos (ang) * out * tau;
					p[1] = e->d.org[1] + (float)sin (ang) * out * tau;
					p[2] = e->landz + z + 0.2f;
					c[3] = DRIP_Byte (e->d.alpha * (1.0f - 0.5f * tau / air));
					DRIP_Dot (p, e->d.size * 0.45f, c);
				}
				// on water: two rings, the second later and slower
				if (e->water && e->d.ring)
				{
					byte	rc[4];
					int		r;

					rc[0] = DRIP_Byte (col[0] * 1.3f);
					rc[1] = DRIP_Byte (col[1] * 1.3f);
					rc[2] = DRIP_Byte (col[2] * 1.3f);
					for (r = 0; r < 2; r++)
					{
						float	tr = tau - 0.15f * r, f;

						if (tr < 0 || tr >= DRIP_RING_LIFE)
							continue;
						f = 1.0f - tr / DRIP_RING_LIFE;
						rc[3] = DRIP_Byte (e->d.alpha * (r ? 0.35f : 0.6f) * f * f);
						DRIP_Ring (e->d.org, e->landz + 0.15f, e->d.size * 0.5f + DRIP_RING_SPEED * (r ? 0.7f : 1.0f) * tr, DRIP_RING_WIDTH, rc);
					}
				}
			}
		}
	}
	if (begun)
	{
		FX_EndPrim ();
		FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		FX_Disable (GL_BLEND);
		FX_Color4f (1, 1, 1, 1);
		FX_DepthMask (1);
		FX_TexEnv (GL_REPLACE);
		if (cull)
			FX_Enable (GL_CULL_FACE);
		FX_End ();
	}
	if (r_dripstats->value)
		ri.Con_Printf (PRINT_ALL, "drips: %d emitters, %d culled, %d drops drawn, %d over the cap of %d\n", drip.n, drip.frame_culled, drip.frame_live,
			drip.frame_over, DRIP_MAXLIVE);
}
