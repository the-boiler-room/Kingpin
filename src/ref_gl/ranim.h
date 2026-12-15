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
 * ranim.h: the animation layer's types.
 *
 * Plain data only, no engine types, so that the renderer (ref_gl.dll), the client (kingpin.exe) and the offline test (tools/models/anim_test.c)
 * all include this one file (src/ref_gl/ranim.h; the engine's ref.h includes it by relative path).
 *
 * A model declares states, fade times and layers in its sidecar X.frames (parsed by the renderer at model load, gl_rmanim.c, handed to the
 * client as a ranim_def_t by refexport_t.ModelAnimDef). The client tracks the frame numbers the server sends (cl_anim.c) and hands the renderer
 * one ranim_req_t per animated entity per rendered frame (refexport_t.SetEntityAnims); the entity refers to its request by a 1-based handle
 * (entity_t.anim). A model that declares nothing never gets a request: its pose is the (frame, oldframe, backlerp) of the entity as before.
 */
#ifndef RANIM_H
#define RANIM_H

#define RANIM_MAX_STATES	128
#define RANIM_MAX_BLENDS	128
#define RANIM_MAX_LAYERS	16
#define RANIM_MAX_FRAMES	1024
#define RANIM_MAX_INST		8			// layer instances alive at once (the sidecar's "max N" is at most this)
#define RANIM_MAX_SAMPLES	4
#define RANIM_MAX_ACTIVE	8
#define RANIM_MAX_REQS		256			// requests per rendered frame (the view weapon and every animated entity)

// ranim_state_t.flags
#define RANIM_LOOP			1			// the step from the last frame to the first is a neighbour step: time runs on through the loop point
#define RANIM_FREE			2			// while the frame stays in the state the pose runs on its own clock (ranim_state_t.period seconds per cycle)

#define RANIM_ANY			(-1)		// ranim_blend_t.from / to: any state

// curves
#define RANIM_LINEAR		0
#define RANIM_SMOOTH		1			// smoothstep

// ranim_layer_t.payload
#define RANIM_RIGID			1			// a rigid offset / rotation of the whole model
#define RANIM_ADDCLIP		2			// an additive clip (skeletal models; not in this build)

// ranim_layer_t.control
#define RANIM_HOLD			1			// the weight eases to 1 while the current state is in statemask, and back to 0 when it is not
#define RANIM_SHOT			2			// every trigger starts an instance that lives in + out seconds

// ranim_layer_t.trigger (RANIM_SHOT)
#define RANIM_ON_ENTER		1			// the tracker enters state enter_state
#define RANIM_ON_FRAME		2			// the frame becomes one of frames[] (changed, or the state was just entered; a gap catch-up counts)
#define RANIM_ON_MUZZLEFLASH 4			// not in this build

// ranim_def_t.blendmode, ranim_req_t.blendmode
#define RANIM_BLEND_LOCAL	0
#define RANIM_BLEND_LINEAR	1

typedef struct
{
	char	name[32];
	short	first, count;				// frames [first, first + count)
	int		flags;						// RANIM_LOOP | RANIM_FREE
	float	period;						// RANIM_FREE: seconds per cycle
} ranim_state_t;

typedef struct
{
	short	from, to;					// state numbers or RANIM_ANY
	float	seconds;
	int		curve;
} ranim_blend_t;

typedef struct
{
	char			name[32];
	int				payload;			// RANIM_RIGID
	float			offset[3], angles[3];	// rigid: model axes (+x forward, +y left, +z up), units and degrees (pitch yaw roll, as entity angles), at weight 1
	int				control;			// RANIM_HOLD | RANIM_SHOT
	unsigned		statemask[RANIM_MAX_STATES / 32];		// hold: the states it is active in; shot: the states in which a trigger counts (all when no "while")
	int				trigger;			// shot: RANIM_ON_*
	int				enter_state;		// RANIM_ON_ENTER: the state
	short			frames[8];			// RANIM_ON_FRAME: the frame numbers
	int				num_frames;
	int				mz_id;				// RANIM_ON_MUZZLEFLASH (unused)
	float			in, out, jitter;	// seconds up, seconds down, seeded variation (0..1)
	int				curve;
	int				max_instances;		// shot: 1..RANIM_MAX_INST
} ranim_layer_t;

// animation events: a sound at a position on the frame line. `event clip CLIP SECONDS` is converted to a position at load through the
// range lines; `mute sound NAME`: while this model is the view weapon, the server's own sound NAME from the listener's entity is not played
#define RANIM_MAX_EVENTS	64
#define RANIM_MAX_MUTES		8
#define RANIM_MAX_SOUND		64			// a sound name below sound/, terminator included
// ranim_event_t.kind (API_VERSION 7)
#define RANIM_EV_SOUND		0			// a sound at a position of the frame line
#define RANIM_EV_EJECT		1			// a casing leaves the ejection port of the view weapon (X.eject): no sound, no volume
typedef struct
{
	float	pos;						// the position on the frame line (frames, decimals allowed)
	float	volume;						// linear (from the line's dB; 1 without)
	char	sound[RANIM_MAX_SOUND];
	char	clip[32];					// `event clip`: the clip it was written against ("" for `event frame`)
	float	seconds;					// `event clip`: the time in that clip
	int		line;
	int		kind;						// RANIM_EV_SOUND | RANIM_EV_EJECT
	char	file[RANIM_MAX_SOUND];		// RANIM_EV_EJECT: the file the line was written in, as `use` named it ("" for the declaration's own X.frames); the parser's
} ranim_event_t;
typedef struct
{
	char	sound[RANIM_MAX_SOUND];
} ranim_mute_t;

typedef struct
{
	int					num_states;		const ranim_state_t	*states;
	int					num_blends;		const ranim_blend_t	*blends;
	int					num_layers;		const ranim_layer_t	*layers;
	int					blendmode;		// RANIM_BLEND_LOCAL | RANIM_BLEND_LINEAR
	int					max_samples;	// how many weighted poses this model kind can blend: 3 for vertex models (three frame streams), 4 for skeletal ones
	unsigned			hash;			// of the parsed state / blend / layer lines: the parts of one entity must agree (events and mutes are not in it)
	int					num_events;		const ranim_event_t	*events;		// API_VERSION 6
	int					num_mutes;		const ranim_mute_t	*mutes;
	char				eject[RANIM_MAX_SOUND + 40];	// API_VERSION 7: the game-relative name of the X.eject the eject events refer to ("" without eject events); set by RM_AnimAttach
} ranim_def_t;

// a def that declares only events and mutes leaves the pose alone (the client makes no request for it)
#define RANIM_POSES(def)	((def)->num_states || (def)->num_blends || (def)->num_layers || (def)->blendmode)

// one weighted pose: a fractional position on the game's own frame line
typedef struct
{
	float	pos;						// frame floor (pos) and its successor, the fraction between
	short	first, count;				// the state's frames, for the successor rule: with RANIM_LOOP the successor of the last frame is the first
	int		flags;						// RANIM_LOOP
	float	weight;						// the weights of a request sum to 1
} ranim_sample_t;

typedef struct
{
	short	layer;
	float	weight, time;
} ranim_active_t;

typedef struct ranim_req_s
{
	int				num_samples;		ranim_sample_t	samples[RANIM_MAX_SAMPLES];
	int				num_active;			ranim_active_t	active[RANIM_MAX_ACTIVE];		// additive clips (not in this build)
	float			offset[3], angles[3];		// the sum of all rigid layers at this instant, already evaluated by the client
	int				blendmode;
	int				has_rigid;			// offset / angles are not both zero
} ranim_req_t;

// the same hash for the parser and the tests (FNV-1a over bytes)
#define RANIM_HASH_INIT		2166136261u

#endif
