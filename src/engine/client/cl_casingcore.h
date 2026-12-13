/*
Copyright (C) 2026 The kp-engine contributors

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
 * cl_casingcore.h: the view-weapon casing ejector, the engine-independent part.
 *
 * A weapon model X may have a text file X.eject beside its X.frames: where the ejection port is, the normal distributions of the launch speed,
 * direction and spin, the physics constants and the impact sounds. This file is the parser of X.eject, the generator (a private xorshift32, never
 * the C library's rand (), which drives the particles and the 1999 sound picks), the mapping from the weapon's own projection to the world, the
 * fixed-step integrator (the world trace is a callback), the surface class and the impact gain. It has NO engine dependency (as snd_set.c and
 * cl_animcore.c): the engine (cl_casings.c) and the validator (kpvalidate, in kp-tools) link it,
 * so a rule exists once.
 */
#ifndef CL_CASINGCORE_H
#define CL_CASINGCORE_H

#define CAS_MAX_LINES		256
#define CAS_MAX_TEXT		65536
#define CAS_MAX_PATH		64			// a model or sound name, terminator included (the engine's MAX_QPATH)
#define CAS_MAX_MSGS		32
#define CAS_STEP_MS			8			// the fixed step of the integrator, in milliseconds of the game's display clock
#define CAS_MAX_STEPS		32			// steps one advance simulates; older ones are dropped (a long hitch)
#define CAS_MAX_IMPACTS		64			// impacts one advance can report

// surface classes: the key of the sound, in pmove.c's order of the material flags (footstep type 0..8; CAS_SURF_DEFAULT: no flag)
#define CAS_SURF_DEFAULT	0
#define CAS_SURF_CONCRETE	1
#define CAS_SURF_WOOD		2
#define CAS_SURF_METAL		3
#define CAS_SURF_TILE		4
#define CAS_SURF_GRAVEL		5
#define CAS_SURF_FABRIC		6
#define CAS_SURF_SNOW		7
#define CAS_SURF_WATER		8
#define CAS_NSURF			9

// the material flags of q_shared.h (the engine file checks them against its own headers)
#define CASF_WATER			0x80000
#define CASF_CONCRETE		0x100000
#define CASF_FABRIC			0x200000
#define CASF_GRAVEL			0x400000
#define CASF_METAL			0x800000
#define CASF_METAL_L		0x1000000
#define CASF_SNOW			0x2000000
#define CASF_TILE			0x4000000
#define CASF_WOOD			0x8000000

// the keys a file writes (cas_def_t.keys)
#define CASK_MODEL			0x00000001
#define CASK_PORT			0x00000002
#define CASK_SPEED			0x00000004
#define CASK_YAW			0x00000008
#define CASK_PITCH			0x00000010
#define CASK_SPINPITCH		0x00000020
#define CASK_SPINYAW		0x00000040
#define CASK_SPINROLL		0x00000080
#define CASK_INHERIT		0x00000100
#define CASK_GRAVITY		0x00000200
#define CASK_RESTITUTION	0x00000400
#define CASK_FRICTION		0x00000800
#define CASK_SCATTER		0x00001000
#define CASK_RADIUS			0x00002000
#define CASK_LIFE			0x00004000
#define CASK_FADE			0x00008000
#define CASK_MAX			0x00010000
#define CASK_SOUND0			0x00020000		// the key `sound`; `sound SURFACE` is CASK_SOUND0 << CAS_SURF_x (x = 1..8)
#define CASK_SOUNDSPEED		0x04000000
#define CASK_SOUNDVOLUME	0x08000000
#define CASK_SOUNDBOUNCES	0x10000000
#define CASK_HIDEMODEL		0x20000000

typedef struct { float mean, sd; } cas_dist_t;

typedef struct
{
	char		model[CAS_MAX_PATH];
	float		port[3];				// the ejection port in the weapon's model space (+x forward, +y left, +z up, units)
	cas_dist_t	speed;					// units/s
	cas_dist_t	yaw;					// degrees about the model's up axis: 0 = forward, positive = left
	cas_dist_t	pitch;					// degrees of elevation, positive = up
	cas_dist_t	spin[3];				// degrees/s of the entity angles PITCH (end over end), YAW (flat), ROLL (about the long axis)
	float		inherit;				// 0..1: how much of the player's velocity the casing starts with
	float		gravity_scale;			// times the game's gravity
	float		restitution;			// speed along the normal kept by a bounce
	float		friction;				// speed along the surface lost by a bounce
	float		scatter;				// sd of a random velocity along the surface, times the incoming normal speed
	float		radius;					// half size of the traced box, units
	float		life, fade;				// seconds from the ejection to the removal; the last `fade` seconds are drawn with falling alpha
	int			max;					// live casings of this weapon
	char		sound[CAS_NSURF][CAS_MAX_PATH];		// [0]: `sound`; [1..8]: `sound concrete` ... (empty: the `sound` key's)
	float		sound_min, sound_full;	// incoming normal speed: below MIN no sound; gain = speed / FULL, at most 1
	float		sound_volume;			// dB on top of that
	int			sound_bounces;			// only a casing's first N audible impacts make a sound
	char		hide_model[CAS_MAX_PATH];
	unsigned	keys;					// every CASK_* the file writes
	int			line[32];				// the line each key (by bit number) was written on, for the checks that need the files
	int			errors, warnings;
	int			nmsg;					// the first CAS_MAX_MSGS findings, for the validator and the tests
	struct { int line, warn; char text[240]; }	msg[CAS_MAX_MSGS];
} cas_def_t;

// every finding goes through this (warn: 1 = a warning, 0 = an error); file = the label given to the parser
typedef void (*cas_report_t) (void *ctx, int warn, const char *file, int line, const char *text);

// parse the text of FILE (label). Every rule that needs no other file is checked here. Returns the number of errors; the definition is usable only
// with 0. Nothing is clamped: an out-of-range value is an error and the whole file is rejected.
int			CAS_Parse (const char *text, int len, const char *label, cas_def_t *def, cas_report_t report, void *ctx);

// does the file `name` exist? kind 0: a model (a name the engine loads), 1: a sound below sound/ (a .wav name also counts when its .ogg exists)
typedef int (*cas_exists_t) (void *ctx, int kind, const char *name);
// the rules that need the files: the model and every sound exist. Returns the number of errors added.
int			CAS_CheckFiles (cas_def_t *def, const char *label, cas_exists_t exists, void *ectx, cas_report_t report, void *ctx);

void		CAS_Finding (cas_def_t *def, const char *label, int line, int warn, cas_report_t report, void *ctx, const char *fmt, ...);
int			CAS_CheckModelName (const char *s);		// the path rules (as SS_CheckPath) and a .mdx / .md2 / .glb / .gltf name: 1 = good
int			CAS_CheckAnyModelName (const char *s);	// the same rules, any extension of a model (.mdx .md2 .sp2 .glb .gltf), for `hide model`
const char	*CAS_KeyName (unsigned cask);

// the defaults of every key (what a file that writes only `model` and `port` means)
void		CAS_Defaults (cas_def_t *def);

//=============================================================================
// the generator: a private xorshift32 (never rand ())

typedef struct { unsigned s; } cas_rng_t;

unsigned	CAS_Seed (const char *name);			// a fixed seed from a file's name (FNV-1a over the lower-cased bytes; never 0)
unsigned	CAS_Rand (cas_rng_t *r);				// xorshift32 (13, 17, 5)
float		CAS_Rand01 (cas_rng_t *r);				// (word >> 8) / 2^24, [0, 1)
double		CAS_Normal (cas_rng_t *r);				// Box-Muller of two words, clamped to -3..3: sqrt (-2 ln u1) cos (2 pi u2), u1 = ((w1 >> 8) + 1) / 2^24, u2 = (w2 >> 8) / 2^24

// one ejection's draws, always in this order and always all of them: speed, yaw, pitch, spin pitch, spin yaw, spin roll (two words each), then one
// word that seeds the casing's own generator (the bounces use it): 13 words
typedef struct
{
	float		speed, yaw, pitch, spin[3];
	unsigned	seed;
} cas_draw_t;
void		CAS_Draw (cas_rng_t *r, const cas_def_t *def, cas_draw_t *out);

//=============================================================================
// the view mapping

typedef struct
{
	float	vieworg[3];
	float	fwd[3], left[3], up[3];			// the view basis the world is drawn with
	float	gun_origin[3], gun_angles[3];	// the weapon entity as the client submitted it (angles as entity_t: pitch positive looks down)
	int		has_rigid;
	float	rig_off[3], rig_ang[3];			// the animation request's rigid layers (model space), applied after the entity's own matrix
	float	k;								// tan (fov_y / 2) / tan (gun_fov_y / 2); 1 when the weapon has no projection of its own
	int		lefthand;						// r_lefthand 1: the weapon is drawn mirrored
	float	player_vel[3];
} cas_view_t;

// the rotation the renderer builds for entity angles (yaw about z, pitch about y, minus roll about x), row-major
void		CAS_EntityMatrix (const float *angles, float *r9);
// a point and a velocity of the weapon's model space to the world: the point is where the same screen position is in the world's projection (the
// lateral eye coordinates times k, the depth kept, mirrored for lefthand); the velocity is rotated by the weapon and the view without k, with
// `inherit` times the player's velocity added
void		CAS_ToWorld (const cas_view_t *v, const float *port, const float *vmodel, float inherit, float *pos, float *vel);
// the launch of a draw in the model's space: speed, yaw (0 forward, positive left), pitch (positive up) -> a velocity
void		CAS_LaunchDir (float speed, float yaw, float pitch, float *vmodel);

//=============================================================================
// the integrator

typedef struct
{
	float	fraction;
	float	endpos[3];
	float	normal[3];
	int		surfflags;				// the surface's material flags
	int		startsolid;
	int		brush;					// the hit is a brush model (a door, a lift), not the world
} cas_trace_t;
// a box of half size `radius` from start to end against the world and the frame's brush models
typedef void (*cas_trace_fn) (void *ctx, const float *start, const float *end, float radius, cas_trace_t *out);

#define CAS_FLYING		1
#define CAS_REST		2
#define CAS_DEAD		3

typedef struct
{
	int			state;				// CAS_FLYING | CAS_REST | CAS_DEAD
	int			t0;					// ms of the display clock: the ejection
	int			nstep;				// whole steps done since t0
	int			end_ms;				// the removal: t0 + life, or earlier (a rest on a brush model)
	int			fade_ms;			// the fade lasts this long up to end_ms
	float		pos[3], oldpos[3];	// the state after step nstep and nstep - 1
	float		vel[3];
	float		ang[3], oldang[3], avel[3];
	int			impacts, audible;	// all impacts; the ones that made (or could make) a sound
	cas_rng_t	rng;				// the casing's own generator
	int			dropped;			// steps dropped by the hitch cap
	int			on_brush;
	int			grounded;			// in contact with a surface that can carry it (n.z >= 0.7): the gravity does not push it in, a ground check each step
	float		gn[3];				// that surface's normal
} cas_t;

typedef struct
{
	int		t_ms;					// the display clock at the impact
	float	point[3], normal[3];
	float	speed;					// incoming normal speed
	int		surf;					// CAS_SURF_*
	int		audible;				// this is one of the first sound_bounces impacts at or above sound_min
	int		rest;					// the casing came to rest here
} cas_impact_t;

// a new casing from a view mapping and a draw. angles0: the entity angles it starts with. Returns the state at t0 (nstep 0).
void		CAS_Init (cas_t *c, const cas_def_t *def, int t0_ms, const float *pos, const float *vel, const float *ang0, const cas_draw_t *draw, int lefthand);
// advance to `now_ms`: whole steps of CAS_STEP_MS since t0 (at most CAS_MAX_STEPS, the older ones dropped). world_gravity: the game's gravity (800).
// Impacts are appended to out (at most maxout) and counted in *nout. Returns the steps simulated. A step backwards advances nothing.
int			CAS_Advance (cas_t *c, const cas_def_t *def, int now_ms, float world_gravity, cas_trace_fn trace, void *tctx, cas_impact_t *out, int maxout, int *nout);
// the state at `now_ms`, interpolated between the last two states (a resting casing: its state); alpha 1 until the fade
void		CAS_Sample (const cas_t *c, int now_ms, float *pos, float *ang, float *alpha);
// removed? (state dead, or the life is over)
int			CAS_Done (const cas_t *c, int now_ms);

int			CAS_SurfaceClass (int surfflags);				// the first material flag in pmove.c's order, else CAS_SURF_DEFAULT
const char	*CAS_SurfaceName (int surf);					// "default", "concrete", ...
const char	*CAS_SoundFor (const cas_def_t *def, int surf);	// the file's sound for this surface (the `sound` key's when it has none), or ""
float		CAS_ImpactGain (const cas_def_t *def, float speed);	// 0: no sound; else min (1, speed / FULL) * 10^(volume / 20)

#endif
