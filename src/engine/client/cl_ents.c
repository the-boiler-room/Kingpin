/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// cl_ents.c -- entity parsing and management

#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_sys.h"
#include <ctype.h>
#include "cl_hudcore.h"
#include "cl_hudfx.h"
#include "cl_kpx_fx.h"
#include "cl_movecore.h"
#include "cl_vr.h"
#include "../qcommon/kp_svopts.h"
#ifndef SFX_FLAG_VEL_IS_COLOR_MODULATION
#define SFX_FLAG_VEL_IS_COLOR_MODULATION	512
#endif
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_engine_joy.h"
extern int r_numentities;

/* Non-chasecam PM_DEAD mods (e.g. Crash) do not set PMF_CHASECAM on death.
 * When the ragdoll plugin is active and cl_ragdoll != 0, enable the 3rd-person
 * ragdoll death camera so local corpses ragdoll cleanly instead of tilting in 1P. */
static qboolean CL_RagdollDeathCamActive (const player_state_t *ps)
{
	if (!ps || !rd_joy_plugin_loaded ())
		return false;
	if (Cvar_VariableValue ("cl_ragdoll") == 0.0f)
		return false;
	if (ps->pmove.pm_type != PM_DEAD || ps->stats[STAT_HEALTH] > 0)
		return false;
	return true;
}
#endif

/* Data of this file */
vec3_t	flame2_muzzle_mins = {-2, -2, -4};
vec3_t	flame2_muzzle_maxs = {2, 2, 4};
vec3_t	flame2_junc_mins = {-2, -2, 0};
vec3_t	flame2_junc_maxs = {2, 2, 4};
vec3_t	flame_muzzle_mins = {-2, -2, -4};
vec3_t	flame_muzzle_maxs = {2, 2, 4};
vec3_t	flame_junc_mins = {-16, -16, -16};
vec3_t	flame_junc_maxs = {16, 16, 16};
// cl.lerpfrac for what moves: with cl_async it runs a little past the two snapshots, up to CL_CLOCK_EXTRAP ms either way
// (CL_AddEntities); otherwise it is cl.lerpfrac
#define CL_CLOCK_EXTRAP	25.0f
float	cl_lerp_move;
static double	cl_render_time_ms = 0.0;	// Wave 2 B1: clamped wall-clock render time for 4-slot entity interp ring
static int	cl_parsed_msec = 100;	// cls.frame_msec at the last frame parsed (CL_ParseFrame)

/* Wave 2 B1: evaluate 4-slot entity interpolation ring at render_ms.
 * Brackets [A, B] across matching reset_gen slots (never extrapolating backwards),
 * and performs <= 25 ms exponentially damped, wall-clipped dead-reckoning past newest. */
static qboolean CL_EvalEntityHistRing (int entnum, int solid, double render_ms, vec3_t out_org, vec3_t out_ang)
{
	const cent_hist_ring_t	*ring;
	const cent_hist_t		*ordered[CENT_HIST_SIZE];
	int						n = 0, i;
	const cent_hist_t		*newest;
	unsigned short			gen;

	if (!cl_ent_hist || entnum < 0 || entnum >= cl_max_entities)
		return false;
	ring = &cl_ent_hist[entnum];
	if (ring->count == 0)
		return false;

	newest = &ring->slots[ring->head];
	gen = newest->reset_gen;

	for (i = (int)ring->count - 1; i >= 0; i--)
	{
		int slot = ((int)ring->head - i) & (CENT_HIST_SIZE - 1);
		const cent_hist_t *s = &ring->slots[slot];
		if (s->reset_gen == gen)
			ordered[n++] = s;
	}
	if (n <= 0)
		return false;

	if (n == 1 || render_ms <= (double)ordered[0]->servertime)
	{
		VectorCopy (ordered[0]->origin, out_org);
		VectorCopy (ordered[0]->angles, out_ang);
		return true;
	}

	if (render_ms <= (double)ordered[n - 1]->servertime)
	{
		for (i = 0; i < n - 1; i++)
		{
			const cent_hist_t *a = ordered[i];
			const cent_hist_t *b = ordered[i + 1];
			if (render_ms >= (double)a->servertime && render_ms <= (double)b->servertime)
			{
				double span = (double)(b->servertime - a->servertime);
				float frac = (span > 0.0) ? (float)((render_ms - (double)a->servertime) / span) : 1.0f;
				int k;
				if (frac < 0.0f) frac = 0.0f;
				else if (frac > 1.0f) frac = 1.0f;
				for (k = 0; k < 3; k++)
				{
					out_org[k] = a->origin[k] + frac * (b->origin[k] - a->origin[k]);
					out_ang[k] = LerpAngle (a->angles[k], b->angles[k], frac);
				}
				return true;
			}
		}
		VectorCopy (ordered[n - 1]->origin, out_org);
		VectorCopy (ordered[n - 1]->angles, out_ang);
		return true;
	}

	{
		const cent_hist_t *a = ordered[n - 2];
		const cent_hist_t *b = ordered[n - 1];
		float dt_snap = (float)(b->servertime - a->servertime) * 0.001f;
		float dt_over = (float)(render_ms - (double)b->servertime);

		VectorCopy (b->origin, out_org);
		VectorCopy (b->angles, out_ang);

		if (dt_snap >= 0.005f && dt_snap <= 0.500f && dt_over > 0.0f)
		{
			vec3_t	vel, target, start_org;
			float	spd, eff_dt;

			if (dt_over > CL_CLOCK_EXTRAP)
				dt_over = CL_CLOCK_EXTRAP;
			VectorCopy (b->origin, start_org);
			VectorSubtract (b->origin, a->origin, vel);
			VectorScale (vel, 1.0f / dt_snap, vel);
			spd = VectorLength (vel);
			if (spd > 1500.0f)
			{
				float s = 1500.0f / spd;
				VectorScale (vel, s, vel);
			}
			eff_dt = 0.04f * (1.0f - expf (-(dt_over * 0.001f) / 0.04f));
			VectorMA (start_org, eff_dt, vel, target);

			if (solid != 31 && spd > 1.0f)
			{
				vec3_t	mins = { -4.0f, -4.0f, -4.0f };
				vec3_t	maxs = {  4.0f,  4.0f,  4.0f };
				trace_t	tr = CM_BoxTrace (start_org, target, mins, maxs, 0, MASK_SOLID);
				if (!tr.startsolid && !tr.allsolid)
					VectorCopy (tr.endpos, out_org);
			}
			else
			{
				VectorCopy (target, out_org);
			}
		}
		return true;
	}
}

/* High-sv_fps (>10 Hz) animation frame interpolator:
 * Kingpin / MonkeyMod advance model animations at 10 Hz (100 ms) even when sv_fps is 20/30/40+,
 * holding s.frame / ps.gunframe constant across intermediate snapshots. Track each entity's
 * frame transitions in servertime so backlerp interpolates smoothly over the full 100 ms span
 * instead of snapping in 25 ms and freezing for 75 ms. */
typedef struct
{
	int		valid;
	int		oldframe;
	int		frame;
	int		start_time;
	int		last_dt;
	float	period_ms;
	int		last_sframe;
} cl_anim_lerp_t;

static cl_anim_lerp_t	*cl_ent_anim_lerp = NULL;
static int				cl_ent_anim_lerp_cap = 0;
static cl_anim_lerp_t	cl_vwep_anim_lerp;
static int				cl_vwep_anim_gunindex = -1;

void CL_AnimLerpReset (void)
{
	if (cl_ent_anim_lerp && cl_ent_anim_lerp_cap > 0)
		memset (cl_ent_anim_lerp, 0, sizeof(cl_anim_lerp_t) * (size_t)cl_ent_anim_lerp_cap);
	memset (&cl_vwep_anim_lerp, 0, sizeof(cl_vwep_anim_lerp));
	cl_vwep_anim_gunindex = -1;
}

void CL_AnimLerpResize (int max_edicts)
{
	if (max_edicts <= 0)
	{
		free (cl_ent_anim_lerp);
		cl_ent_anim_lerp = NULL;
		cl_ent_anim_lerp_cap = 0;
		CL_AnimLerpReset ();
		return;
	}
	if (cl_ent_anim_lerp && cl_ent_anim_lerp_cap == max_edicts)
	{
		CL_AnimLerpReset ();
		return;
	}
	free (cl_ent_anim_lerp);
	cl_ent_anim_lerp = (cl_anim_lerp_t *)calloc ((size_t)max_edicts, sizeof(cl_anim_lerp_t));
	if (!cl_ent_anim_lerp)
		Com_Error (ERR_FATAL, "CL_AnimLerpResize: out of memory (%i)", max_edicts);
	cl_ent_anim_lerp_cap = max_edicts;
	memset (&cl_vwep_anim_lerp, 0, sizeof(cl_vwep_anim_lerp));
	cl_vwep_anim_gunindex = -1;
}

static void CL_AnimLerp_Update (cl_anim_lerp_t *st, int new_frame, int reset,
	int serverframe, int servertime, int frame_msec)
{
	if (!st)
		return;
	if (frame_msec < 1)
		frame_msec = 100;
	if (reset || !st->valid || st->last_sframe > serverframe || servertime < st->start_time)
	{
		st->valid = 1;
		st->oldframe = new_frame;
		st->frame = new_frame;
		st->start_time = servertime - 100;
		st->last_dt = 100;
		st->period_ms = 100.0f;
		st->last_sframe = serverframe;
		return;
	}
	if (st->last_sframe == serverframe)
		return;
	st->last_sframe = serverframe;

	if (new_frame != st->frame)
	{
		int	new_start = servertime - frame_msec;
		int	dt = new_start - st->start_time;

		if (frame_msec >= 100)
			st->period_ms = (float)frame_msec;
		else if (dt >= frame_msec && dt < 100 && st->last_dt >= frame_msec && st->last_dt < 100)
			st->period_ms = (float)dt;
		else
			st->period_ms = 100.0f;

		st->oldframe = st->frame;
		st->frame = new_frame;
		st->last_dt = (dt > 0) ? dt : 100;
		st->start_time = new_start;
	}
}

static void CL_AnimLerp_Eval (const cl_anim_lerp_t *st, int cur_frame, float now_ms,
	int *out_oldframe, float *out_backlerp)
{
	float	period, frac;

	if (!st || !st->valid || st->frame != cur_frame)
		return;
	if (st->oldframe == st->frame)
	{
		*out_oldframe = cur_frame;
		*out_backlerp = 0.0f;
		return;
	}
	period = (st->period_ms >= 1.0f) ? st->period_ms : 100.0f;
	frac = (now_ms - (float)st->start_time) / period;
	if (frac < 0.0f)
		frac = 0.0f;
	else if (frac > 1.0f)
		frac = 1.0f;
	*out_oldframe = st->oldframe;
	*out_backlerp = 1.0f - frac;
}

int		wobble_kick_time = -999;
int		bfg_lightramp[6] = {300, 400, 600, 300, 150, 75};
vec3_t	cam_hull_mins = {-8, -8, -8};
vec3_t	cam_hull_maxs = {8, 8, 8};
float	cam_last_dist = -1.0f;
int		cam_last_time = -1;
float	wobble_old_viewangles[3] = {0, 0, 0};
int		last_burnmark_time = 0;
float	cam_offset[3] = {0, 0, 0};
int		view_flame_active = 0;
int		pm_trace_mask_extra = 0;
float	wobble_angles[3] = {0, 0, 0};
float	wobble_velocity[3] = {0, 0, 0};
float	wobble_target[3] = {0, 0, 0};


//PGM
int	vidref_val;
entity_t	*cl_player_entity_ptr;
flamejunc_t	**flame_heads = NULL;		/* allocated in CL_AllocStatePools */
flamejunc_t	**flame_juncs2 = NULL;		/* allocated in CL_AllocStatePools */
static int	*flame_call_time = NULL;	// cl.time of the last flame call (either flame) per entity number
static int	flame_call_cap = 0;
char	cl_decals[4096];	/* unused */
byte	view_flame_was_broken_flag;
int	view_flame_last_time;
int	view_flame_prev_last_time;
entity_state_t	*view_flame_ent;
float	view_dir[3];
model_lighting_t	view_lighting;
static int			view_rf2 = RF2_DIR_LIGHTS;
float	view_weapon_angles[3];

//PGM

/* Releases a chain of flame junctions and empties its head. */
static void CL_FlameChainFree (flamejunc_t **head)
{
	flamejunc_t	*junc, *next;

	for (junc = *head ; junc ; junc = next)
	{
		next = junc->next;
		free (junc);
	}
	*head = NULL;
}

/* Releases the flame chains of one entity number, so a later entity with that number does not inherit them. */
static void CL_FlameFree (int num)
{
	if (num < 0 || num >= cl_max_entities)
		return;
	if (flame_heads)
		CL_FlameChainFree (&flame_heads[num]);
	if (flame_juncs2)
		CL_FlameChainFree (&flame_juncs2[num]);
}

#define FLAME_STALE_MSEC	500		// a weapon flame chain not advanced for this long is released

static int CL_FlameGetCallTime (int num)
{
	if (!flame_call_time || num < 0 || num >= flame_call_cap)
		return 0;
	return flame_call_time[num];
}

/* Records a flame call for the entity: its last_time becomes the time of the previous call for this entity number, so
   the flame advances by the time since then. */
static void CL_FlameStampCall (entity_state_t *s1)
{
	if (s1->number < 0 || s1->number >= cl_max_entities)
		return;
	if (cl_max_entities > flame_call_cap)
	{
		int *grown = (int *)realloc (flame_call_time, (size_t)cl_max_entities * sizeof(int));
		if (!grown)
			return;
		memset (grown + flame_call_cap, 0, (size_t)(cl_max_entities - flame_call_cap) * sizeof(int));
		flame_call_time = grown;
		flame_call_cap = cl_max_entities;
	}
	s1->last_time = flame_call_time[s1->number];
	flame_call_time[s1->number] = cl.time;
}

/* Releases every flame chain (a new level, a disconnect). */
void CL_FlamesClear (void)
{
	int		i;

	for (i = 0 ; i < cl_max_entities ; i++)
		CL_FlameFree (i);
	if (flame_call_time && flame_call_cap > 0)
		memset (flame_call_time, 0, (size_t)flame_call_cap * sizeof(int));
}

/*
=========================================================================

FRAME PARSING

=========================================================================
*/

#if 0

typedef struct
{
	int		modelindex;
	int		num; // entity number
	int		effects;
	vec3_t	origin;
	vec3_t	oldorigin;
	vec3_t	angles;
	qboolean present;
} projectile_t;

#define	MAX_PROJECTILES	64
projectile_t	cl_projectiles[MAX_PROJECTILES];

void CL_ClearProjectiles (void)
{
	int i;

	for (i = 0; i < MAX_PROJECTILES; i++) {
//		if (cl_projectiles[i].present)
//			Com_DPrintf("PROJ: %d CLEARED\n", cl_projectiles[i].num);
		cl_projectiles[i].present = false;
	}
}

/*
=====================
CL_ParseProjectiles

Flechettes are passed as efficient temporary entities
=====================
*/
void CL_ParseProjectiles (void)
{
	int		i, c, j;
	byte	bits[8];
	byte	b;
	projectile_t	pr;
	int lastempty = -1;
	qboolean old = false;

	c = MSG_ReadByte (&net_message);
	for (i=0 ; i<c ; i++)
	{
		bits[0] = MSG_ReadByte (&net_message);
		bits[1] = MSG_ReadByte (&net_message);
		bits[2] = MSG_ReadByte (&net_message);
		bits[3] = MSG_ReadByte (&net_message);
		bits[4] = MSG_ReadByte (&net_message);
		pr.origin[0] = ( ( bits[0] + ((bits[1]&15)<<8) ) <<1) - 4096;
		pr.origin[1] = ( ( (bits[1]>>4) + (bits[2]<<4) ) <<1) - 4096;
		pr.origin[2] = ( ( bits[3] + ((bits[4]&15)<<8) ) <<1) - 4096;
		VectorCopy(pr.origin, pr.oldorigin);

		if (bits[4] & 64)
			pr.effects = EF_BLASTER;
		else
			pr.effects = 0;

		if (bits[4] & 128) {
			old = true;
			bits[0] = MSG_ReadByte (&net_message);
			bits[1] = MSG_ReadByte (&net_message);
			bits[2] = MSG_ReadByte (&net_message);
			bits[3] = MSG_ReadByte (&net_message);
			bits[4] = MSG_ReadByte (&net_message);
			pr.oldorigin[0] = ( ( bits[0] + ((bits[1]&15)<<8) ) <<1) - 4096;
			pr.oldorigin[1] = ( ( (bits[1]>>4) + (bits[2]<<4) ) <<1) - 4096;
			pr.oldorigin[2] = ( ( bits[3] + ((bits[4]&15)<<8) ) <<1) - 4096;
		}

		bits[0] = MSG_ReadByte (&net_message);
		bits[1] = MSG_ReadByte (&net_message);
		bits[2] = MSG_ReadByte (&net_message);

		pr.angles[0] = 360*bits[0]/256;
		pr.angles[1] = 360*bits[1]/256;
		pr.modelindex = bits[2];

		b = MSG_ReadByte (&net_message);
		pr.num = (b & 0x7f);
		if (b & 128) // extra entity number byte
			pr.num |= (MSG_ReadByte (&net_message) << 7);

		pr.present = true;

		// find if this projectile already exists from previous frame 
		for (j = 0; j < MAX_PROJECTILES; j++) {
			if (cl_projectiles[j].modelindex) {
				if (cl_projectiles[j].num == pr.num) {
					// already present, set up oldorigin for interpolation
					if (!old)
						VectorCopy(cl_projectiles[j].origin, pr.oldorigin);
					cl_projectiles[j] = pr;
					break;
				}
			} else
				lastempty = j;
		}

		// not present previous frame, add it
		if (j == MAX_PROJECTILES) {
			if (lastempty != -1) {
				cl_projectiles[lastempty] = pr;
			}
		}
	}
}

/*
=============
CL_LinkProjectiles

=============
*/
void CL_AddProjectiles (void)
{
	int		i, j;
	projectile_t	*pr;
	entity_t		ent;

	memset (&ent, 0, sizeof(ent));

	for (i=0, pr=cl_projectiles ; i < MAX_PROJECTILES ; i++, pr++)
	{
		// grab an entity to fill in
		if (pr->modelindex < 1)
			continue;
		if (!pr->present) {
			pr->modelindex = 0;
			continue; // not present this frame (it was in the previous frame)
		}

		ent.model = cl.model_draw[pr->modelindex];

		// interpolate origin
		for (j=0 ; j<3 ; j++)
		{
			ent.origin[j] = ent.oldorigin[j] = pr->oldorigin[j] + cl.lerpfrac * 
				(pr->origin[j] - pr->oldorigin[j]);

		}

		if (pr->effects & EF_BLASTER)
			CL_BlasterTrail (pr->oldorigin, ent.origin);
		V_AddLight (pr->origin, 200, 1, 1, 0);

		VectorCopy (pr->angles, ent.angles);
		V_AddEntity (&ent);
	}
}
#endif

/*
=================
CL_ParseEntityBits

Returns the entity number and the header bits
=================
*/
int	bitcounts[32];	/// just for protocol profiling
int CL_ParseEntityBits (unsigned *bits)
{
	unsigned	b, total;
	int			i;
	int			number;

	total = MSG_ReadByte (&net_message);
	if (total & U_MOREBITS1)
	{
		b = MSG_ReadByte (&net_message);
		total |= b<<8;
	}
	if (total & U_MOREBITS2)
	{
		b = MSG_ReadByte (&net_message);
		total |= b<<16;
	}
	if (total & U_MOREBITS3)
	{
		b = MSG_ReadByte (&net_message);
		total |= b<<24;
	}

	// count the bits for net profiling
	for (i=0 ; i<32 ; i++)
		if (total&(1u<<i))
			bitcounts[i]++;

	if (total & U_NUMBER16)
		number = (unsigned short)MSG_ReadShort (&net_message);
	else
		number = MSG_ReadByte (&net_message);

	if (number < 0 || number >= CL_MAX_EDICTS())
		Com_Error (ERR_DROP,"CL_ParseEntityBits: bad number:%i", number);

	*bits = total;

	return number;
}

/*
==================
CL_ParseDelta

Can go from either a baseline or a previous packet_entity
==================
*/
void CL_ParseDelta (entity_state_t *from, entity_state_t *to, int number, int bits)
{
	int			i, j, shift, idx;
	unsigned	partmask, submask, skinmask, lightbits;
	qboolean	is_kpx = (cls.serverProtocol == PROTOCOL_KPX) ? true : false;

	// set everything to the state we are delta'ing from
	*to = *from;

	VectorCopy (from->origin, to->old_origin);
	to->number = number;

	if (bits & U_MODEL)
		to->modelindex = is_kpx ? (unsigned short)MSG_ReadShort (&net_message) : MSG_ReadByte (&net_message);
	if (bits & U_NUMPARTS)
		to->num_parts = MSG_ReadByte (&net_message);
	if (bits & U_MODELPARTS)
	{
		partmask = MSG_ReadByte (&net_message);
		for (i=0 ; i<MAX_MODEL_PARTS ; i++)
		{
			if (!(partmask & (1<<i)))
				continue;
			submask = MSG_ReadByte (&net_message);
			if (submask & 1)
				to->model_parts[i].modelindex = is_kpx ? (unsigned short)MSG_ReadShort (&net_message) : MSG_ReadByte (&net_message);
			if (submask & 2)
				to->model_parts[i].invisible_objects = MSG_ReadByte (&net_message);
			if (submask & 4)
			{
				skinmask = MSG_ReadByte (&net_message);
				for (j=0 ; j<MAX_MODELPART_OBJECTS ; j++)
				{
					if (skinmask & (1<<j))
						to->model_parts[i].skinnum[j] = MSG_ReadByte (&net_message);
				}
			}
		}
	}

	if (bits & U_MODEL3)
		to->model_parts[3].modelindex = is_kpx ? (unsigned short)MSG_ReadShort (&net_message) : MSG_ReadByte (&net_message);
		
	if (bits & U_FRAME8)
		to->frame = MSG_ReadByte (&net_message);
	if (bits & U_FRAME16)
		to->frame = MSG_ReadShort (&net_message);

	if ((bits & U_SKIN8) && (bits & U_SKIN16))		//used for laser colors
		to->skinnum = MSG_ReadLong(&net_message);
	else if (bits & U_SKIN8)
		to->skinnum = MSG_ReadByte(&net_message);
	else if (bits & U_SKIN16)
		to->skinnum = MSG_ReadShort(&net_message);

	if ( (bits & (U_EFFECTS8|U_EFFECTS16)) == (U_EFFECTS8|U_EFFECTS16) )
		to->effects = MSG_ReadLong(&net_message);
	else if (bits & U_EFFECTS8)
		to->effects = MSG_ReadByte(&net_message);
	else if (bits & U_EFFECTS16)
		to->effects = MSG_ReadShort(&net_message);

	if ( (bits & (U_RENDERFX8|U_RENDERFX16)) == (U_RENDERFX8|U_RENDERFX16) )
		to->renderfx = MSG_ReadLong(&net_message);
	else if (bits & U_RENDERFX8)
		to->renderfx = MSG_ReadByte(&net_message);
	else if (bits & U_RENDERFX16)
		to->renderfx = MSG_ReadShort(&net_message);

	// Kingpin: renderfx2 is read with the same bits as renderfx
	if ( (bits & (U_RENDERFX8|U_RENDERFX16)) == (U_RENDERFX8|U_RENDERFX16) )
		to->renderfx2 = MSG_ReadLong (&net_message);
	else if (bits & U_RENDERFX8)
		to->renderfx2 = MSG_ReadByte (&net_message);
	else if (bits & U_RENDERFX16)
		to->renderfx2 = MSG_ReadShort (&net_message);

	if (bits & U_ORIGIN_BYTE)
	{	// byte deltas against the old origin
		if (bits & U_ORIGIN1)
			to->origin[0] = from->origin[0] + ((MSG_ReadByte (&net_message) - 128) * 0.25);
		if (bits & U_ORIGIN2)
			to->origin[1] = from->origin[1] + ((MSG_ReadByte (&net_message) - 128) * 0.25);
		if (bits & U_ORIGIN3)
			to->origin[2] = from->origin[2] + ((MSG_ReadByte (&net_message) - 128) * 0.25);
	}
	else
	{
		if (bits & U_ORIGIN1)
		to->origin[0] = MSG_ReadCoord (&net_message);
	if (bits & U_ORIGIN2)
		to->origin[1] = MSG_ReadCoord (&net_message);
	if (bits & U_ORIGIN3)
		to->origin[2] = MSG_ReadCoord (&net_message);
	}

	if (bits & U_ANGLE1)
		to->angles[0] = MSG_ReadAngle(&net_message);
	if (bits & U_ANGLE2)
		to->angles[1] = MSG_ReadAngle(&net_message);
	if (bits & U_ANGLE3)
		to->angles[2] = MSG_ReadAngle(&net_message);

	if (bits & U_OLDORIGIN)
		MSG_ReadPos (&net_message, to->old_origin);

	if (bits & U_SOUND)
		to->sound = MSG_ReadByte (&net_message);

	if (bits & U_SOUND16)
		to->sound = (unsigned short)MSG_ReadShort (&net_message);
	if (to->sound < 0 || to->sound >= CL_MAX_SOUNDS ())
		to->sound = 0;		// no such sound: the entity plays none

	if (bits & U_EVENT)
		to->event = MSG_ReadByte (&net_message);
	else
		to->event = 0;

	if (bits & U_SOLID)
		to->solid = MSG_ReadShort (&net_message);

	if (bits & U_SCALE)
	{
		if (is_kpx)
			to->scale = MSG_ReadFloat (&net_message);
		else
			to->scale = MSG_ReadByte (&net_message) / 127.0f - 1.0f;
	}

	if (bits & U_MODELLIGHTING)
	{
		int max_juniors = CL_MAX_JUNIORS ();

		if (is_kpx)
		{
			int cnt = MSG_ReadByte (&net_message);
			if (cnt < 0)
				cnt = 0;
			else if (cnt > MAX_MODEL_DIR_LIGHTS)
				cnt = MAX_MODEL_DIR_LIGHTS;
			to->model_lighting.num_dir_lights = 0;
			for (i = 0; i < cnt; i++)
			{
				idx = (unsigned short)MSG_ReadShort (&net_message);
				if (idx < 0 || idx >= max_juniors || !cl_junior_pool)
					continue;
				to->model_lighting.light_indexes[to->model_lighting.num_dir_lights] = idx;
				VectorCopy (cl_junior_pool[idx].org, to->model_lighting.light_orgs[to->model_lighting.num_dir_lights]);
				VectorCopy (cl_junior_pool[idx].color, to->model_lighting.light_colors[to->model_lighting.num_dir_lights]);
				to->model_lighting.light_intensities[to->model_lighting.num_dir_lights] = cl_junior_pool[idx].intensity;
				to->model_lighting.light_styles[to->model_lighting.num_dir_lights] = cl_junior_pool[idx].style;
				to->model_lighting.num_dir_lights++;
			}
		}
		else
		{
			lightbits = MSG_ReadLong (&net_message);
			to->model_lighting.num_dir_lights = 0;
			for (i=0, shift=0 ; shift<30 ; i++, shift+=10)
			{
				idx = (int)((0x3ff << shift) & lightbits) >> shift;
				if (!idx)
					return;
				idx--;
				if (idx < 0 || idx >= max_juniors || !cl_junior_pool)
					return;		// no such light: the list ends here

				to->model_lighting.light_indexes[i] = idx;
				VectorCopy (cl_junior_pool[idx].org, to->model_lighting.light_orgs[i]);
				VectorCopy (cl_junior_pool[idx].color, to->model_lighting.light_colors[i]);
				to->model_lighting.light_intensities[i] = cl_junior_pool[idx].intensity;
				to->model_lighting.light_styles[i] = cl_junior_pool[idx].style;
				to->model_lighting.num_dir_lights++;
			}
		}
	}
}

/*
==================
CL_LiftGrenadeFromSolid

A grenade that moved and is now inside solid is raised half a unit
so that it is drawn above the floor
==================
*/
void CL_LiftGrenadeFromSolid (entity_state_t *from, entity_state_t *to)
{
	if ((to->effects & EF_GRENADE)
		&& !VectorCompare (to->origin, from->origin)
		&& (CM_PointContents (to->origin, 0) & CONTENTS_SOLID))
		to->origin[2] += 0.5f;
}

/*
==================
CL_ModelPartsDiffer

Compares the fields of the model parts that the server sends
==================
*/
static qboolean CL_ModelPartsDiffer (const model_part_t *a, const model_part_t *b)
{
	int		i;

	for (i=0 ; i<MAX_MODEL_PARTS ; i++)
	{
		if (MSG_ModelPartChanges (&a[i], &b[i]))
			return true;
	}
	return false;
}

/*
==================
CL_DeltaEntity

Parses deltas from the given base and adds the resulting entity
to the current frame
==================
*/
void CL_DeltaEntity (frame_t *frame, int newnum, entity_state_t *old, int bits)
{
	centity_t	*ent;
	entity_state_t	*state;
	qboolean	snap_discontinuity = false;

	ent = &cl_entities[newnum];

	state = &cl_parse_entities[cl.parse_entities & cl_parse_entities_mask];
	cl.parse_entities++;
	frame->num_entities++;

	CL_ParseDelta (old, state, newnum, bits);
	CL_LiftGrenadeFromSolid (old, state);

	// not delta'd from the baseline: lerp from the current state, even across dropped frames
	if (old != &ent->baseline)
		ent->serverframe = cl.frame.serverframe - 1;
	else if (cl.attractloop != 2 || ent->serverframe != cl.frame.serverframe - 1)
		snap_discontinuity = true;

	// some data changes will force no lerping
	if (state->modelindex != ent->current.modelindex
		|| (state->num_parts > 0 && CL_ModelPartsDiffer (state->model_parts, ent->current.model_parts))
		|| abs((int)(state->origin[0] - ent->current.origin[0])) > 512
		|| abs((int)(state->origin[1] - ent->current.origin[1])) > 512
		|| abs((int)(state->origin[2] - ent->current.origin[2])) > 512
		|| state->event == EV_PLAYER_TELEPORT
		|| state->event == EV_OTHER_TELEPORT
		)
	{
		ent->serverframe = -99;
		snap_discontinuity = true;
	}

	if (ent->serverframe != cl.frame.serverframe - 1)
	{	// wasn't in last update, or a packet was lost
		if (ent->serverframe > 0 && old != &cl_entities[newnum].baseline &&
			cl.frame.deltaframe > 0 && ent->serverframe == cl.frame.deltaframe)
		{	// lost packet between deltaframe and current frame: lerp from last received state instead of stale old_origin
			ent->prev = ent->current;
			if (cl.frame.valid && cl_ent_anim_lerp && newnum >= 0 && newnum < cl_ent_anim_lerp_cap)
				CL_AnimLerp_Update (&cl_ent_anim_lerp[newnum], state->frame, 0,
					cl.frame.serverframe, cl.frame.servertime, cls.frame_msec);
		}
		else
		{
			snap_discontinuity = true;
			ent->trailcount = 1024;		// for diminishing rocket / grenade trails
			// duplicate the current state so lerping doesn't hurt anything
			ent->prev = *state;
			if (state->event == EV_OTHER_TELEPORT
				|| (cl.attractloop == 2 && VectorCompare (state->old_origin, vec3_origin)
					&& !VectorCompare (state->origin, vec3_origin)))
			{
				VectorCopy (state->origin, ent->prev.origin);
				VectorCopy (state->origin, ent->lerp_origin);
			}
			else
			{
				VectorCopy (state->old_origin, ent->prev.origin);
				VectorCopy (state->old_origin, ent->lerp_origin);
			}
			if (cl.frame.valid && cl_ent_anim_lerp && newnum >= 0 && newnum < cl_ent_anim_lerp_cap)
				CL_AnimLerp_Update (&cl_ent_anim_lerp[newnum], state->frame, 1,
					cl.frame.serverframe, cl.frame.servertime, cls.frame_msec);
		}
	}
	else
	{	// shuffle the last state to previous
		ent->prev = ent->current;
		if (cl.frame.valid && cl_ent_anim_lerp && newnum >= 0 && newnum < cl_ent_anim_lerp_cap)
			CL_AnimLerp_Update (&cl_ent_anim_lerp[newnum], state->frame, 0,
				cl.frame.serverframe, cl.frame.servertime, cls.frame_msec);
	}

	ent->serverframe = cl.frame.serverframe;
	ent->current = *state;

	/* Wave 2 B1: append into 4-slot entity interpolation history ring (parallel to centity_t) */
	if (cl.frame.valid && cl_ent_hist && newnum >= 0 && newnum < cl_max_entities)
	{
		cent_hist_ring_t	*ring = &cl_ent_hist[newnum];
		int					idx;

		if (snap_discontinuity || ring->count == 0
			|| cl.frame.serverframe < ring->last_serverframe
			|| (cl.frame.serverframe - ring->last_serverframe) > 3)
		{
			ring->reset_gen++;
			if (ring->reset_gen == 0)
				ring->reset_gen = 1;
		}

		if (ring->count > 0 && ring->slots[ring->head].serverframe == cl.frame.serverframe)
		{
			idx = ring->head;
		}
		else
		{
			if (ring->count > 0)
				ring->head = (byte)((ring->head + 1) & (CENT_HIST_SIZE - 1));
			else
				ring->head = 0;
			if (ring->count < CENT_HIST_SIZE)
				ring->count++;
			idx = ring->head;
		}

		ring->slots[idx].serverframe = cl.frame.serverframe;
		ring->slots[idx].servertime = cl.frame.servertime;
		ring->slots[idx].reset_gen = ring->reset_gen;
		VectorCopy (state->origin, ring->slots[idx].origin);
		VectorCopy (state->angles, ring->slots[idx].angles);
		ring->slots[idx].frame = state->frame;
		ring->slots[idx].scale = state->scale;
		ring->last_serverframe = cl.frame.serverframe;
	}
}

/*
==================
CL_ParsePacketEntities

An svc_packetentities has just been parsed, deal with the
rest of the data stream.
==================
*/
void CL_ParsePacketEntities (frame_t *oldframe, frame_t *newframe)
{
	int			newnum;
	int			bits;
	entity_state_t	*oldstate = NULL;
	int			oldindex, oldnum;

	newframe->parse_entities = cl.parse_entities;
	newframe->num_entities = 0;

	// delta from the entities present in oldframe
	oldindex = 0;
	if (!oldframe)
		oldnum = 0x7FFFFFFF;
	else
	{
		if (oldindex >= oldframe->num_entities)
			oldnum = 0x7FFFFFFF;
		else
		{
			oldstate = &cl_parse_entities[(oldframe->parse_entities+oldindex) & cl_parse_entities_mask];
			oldnum = oldstate->number;
		}
	}

	while (1)
	{
		newnum = CL_ParseEntityBits ((unsigned *)&bits);

		if (net_message.readcount > net_message.cursize)
			Com_Error (ERR_DROP,"CL_ParsePacketEntities: end of message");

		if (!newnum)
			break;

		while (oldnum < newnum)
		{	// one or more entities from the old packet are unchanged
			if (cl_shownet->value == 3)
				Com_Printf ("   unchanged: %i\n", oldnum);
			CL_DeltaEntity (newframe, oldnum, oldstate, 0);
			
			oldindex++;

			if (oldindex >= oldframe->num_entities)
				oldnum = 0x7FFFFFFF;
			else
			{
				oldstate = &cl_parse_entities[(oldframe->parse_entities+oldindex) & cl_parse_entities_mask];
				oldnum = oldstate->number;
			}
		}

		if (bits & U_REMOVE)
		{	// the entity present in oldframe is not in the current frame
			if (cl_shownet->value == 3)
				Com_Printf ("   remove: %i\n", newnum);
			if (oldnum != newnum)
				Com_Printf ("U_REMOVE: oldnum != newnum\n");
			CL_FlameFree (newnum);
			if (cl_ent_hist && newnum >= 0 && newnum < cl_max_entities)
			{
				cl_ent_hist[newnum].count = 0;
				cl_ent_hist[newnum].reset_gen++;
				if (cl_ent_hist[newnum].reset_gen == 0)
					cl_ent_hist[newnum].reset_gen = 1;
			}

			oldindex++;

			if (!oldframe || oldindex >= oldframe->num_entities)
				oldnum = 0x7FFFFFFF;
			else
			{
				oldstate = &cl_parse_entities[(oldframe->parse_entities+oldindex) & cl_parse_entities_mask];
				oldnum = oldstate->number;
			}
			continue;
		}

		if (oldnum == newnum)
		{	// delta from previous state
			if (cl_shownet->value == 3)
				Com_Printf ("   delta: %i\n", newnum);
			CL_DeltaEntity (newframe, newnum, oldstate, bits);

			oldindex++;

			if (oldindex >= oldframe->num_entities)
				oldnum = 0x7FFFFFFF;
			else
			{
				oldstate = &cl_parse_entities[(oldframe->parse_entities+oldindex) & cl_parse_entities_mask];
				oldnum = oldstate->number;
			}
			continue;
		}

		if (oldnum > newnum)
		{	// delta from baseline
			if (cl_shownet->value == 3)
				Com_Printf ("   baseline: %i\n", newnum);
			CL_DeltaEntity (newframe, newnum, &cl_entities[newnum].baseline, bits);
			continue;
		}

	}

	// any remaining entities in the old frame are copied over
	while (oldnum != 0x7FFFFFFF)
	{	// one or more entities from the old packet are unchanged
		if (cl_shownet->value == 3)
			Com_Printf ("   unchanged: %i\n", oldnum);
		CL_DeltaEntity (newframe, oldnum, oldstate, 0);
		
		oldindex++;

		if (oldindex >= oldframe->num_entities)
			oldnum = 0x7FFFFFFF;
		else
		{
			oldstate = &cl_parse_entities[(oldframe->parse_entities+oldindex) & cl_parse_entities_mask];
			oldnum = oldstate->number;
		}
	}
}



/*
===================
CL_ParsePlayerstate
===================
*/
void CL_ParsePlayerstate (frame_t *oldframe, frame_t *newframe)
{
	int			flags;
	player_state_t	*state;
	int			i;
	int			statbits;
	qboolean	is_kpx = (cls.serverProtocol == PROTOCOL_KPX) ? true : false;

	state = &newframe->playerstate;

	// clear to old value before delta parsing
	if (oldframe)
	{
		*state = oldframe->playerstate;
		VectorCopy (oldframe->kpx_pm_origin, newframe->kpx_pm_origin);
		VectorCopy (oldframe->kpx_pm_velocity, newframe->kpx_pm_velocity);
	}
	else
	{
		memset (state, 0, sizeof(*state));
		VectorClear (newframe->kpx_pm_origin);
		VectorClear (newframe->kpx_pm_velocity);
	}

	flags = MSG_ReadShort (&net_message);

	//
	// parse the pmove_state_t
	//
	if (flags & PS_M_TYPE)
		state->pmove.pm_type = MSG_ReadByte (&net_message);

	if (flags & PS_M_ORIGIN)
	{
		if (is_kpx)
		{
			for (i = 0; i < 3; i++)
			{
				int v = MSG_ReadLong (&net_message);
				newframe->kpx_pm_origin[i] = v;
				state->pmove.origin[i] = (short)((v < -32768) ? -32768 : (v > 32767 ? 32767 : v));
			}
		}
		else
		{
			state->pmove.origin[0] = MSG_ReadShort (&net_message);
			state->pmove.origin[1] = MSG_ReadShort (&net_message);
			state->pmove.origin[2] = MSG_ReadShort (&net_message);
			VectorCopy (state->pmove.origin, newframe->kpx_pm_origin);
		}
	}

	if (flags & PS_M_VELOCITY)
	{
		if (is_kpx)
		{
			for (i = 0; i < 3; i++)
			{
				int v = MSG_ReadLong (&net_message);
				newframe->kpx_pm_velocity[i] = v;
				state->pmove.velocity[i] = (short)((v < -32768) ? -32768 : (v > 32767 ? 32767 : v));
			}
		}
		else
		{
			state->pmove.velocity[0] = MSG_ReadShort (&net_message);
			state->pmove.velocity[1] = MSG_ReadShort (&net_message);
			state->pmove.velocity[2] = MSG_ReadShort (&net_message);
			VectorCopy (state->pmove.velocity, newframe->kpx_pm_velocity);
		}
	}

	if (flags & PS_M_TIME)
		state->pmove.pm_time = MSG_ReadByte (&net_message);

	if (flags & PS_M_FLAGS)
		state->pmove.pm_flags = MSG_ReadByte (&net_message);

	if (flags & PS_M_GRAVITY)
		state->pmove.gravity = MSG_ReadShort (&net_message);

	if (flags & PS_M_DELTA_ANGLES)
	{
		state->pmove.delta_angles[0] = MSG_ReadShort (&net_message);
		state->pmove.delta_angles[1] = MSG_ReadShort (&net_message);
		state->pmove.delta_angles[2] = MSG_ReadShort (&net_message);
	}

	if (cl.attractloop)
		state->pmove.pm_flags |= PMF_NO_PREDICTION;		// demo playback

	//
	// parse the rest of the player_state_t
	//
	if (flags & PS_VIEWOFFSET)
	{
		state->viewoffset[0] = MSG_ReadChar (&net_message) * 0.25;
		state->viewoffset[1] = MSG_ReadChar (&net_message) * 0.25;
		state->viewoffset[2] = MSG_ReadAngle16 (&net_message);
	}

	if (flags & PS_VIEWANGLES)
	{
		state->viewangles[0] = MSG_ReadAngle16 (&net_message);
		state->viewangles[1] = MSG_ReadAngle16 (&net_message);
		state->viewangles[2] = MSG_ReadAngle16 (&net_message);
	}

	if (flags & PS_KICKANGLES)
	{
		state->kick_angles[0] = MSG_ReadChar (&net_message) * 0.25;
		state->kick_angles[1] = MSG_ReadChar (&net_message) * 0.25;
		state->kick_angles[2] = MSG_ReadChar (&net_message) * 0.25;
	}

	if (flags & PS_WEAPONINDEX)
	{
		int		partbits, subbits, objbits, j;

		state->gunindex = is_kpx ? (unsigned short)MSG_ReadShort (&net_message) : MSG_ReadByte (&net_message);

		// Kingpin: the weapon's model_part_t list follows
		partbits = MSG_ReadByte (&net_message);
		for (i=0 ; i<MAX_MODEL_PARTS ; i++)
		{
			if (!(partbits & (1<<i)))
				continue;
			subbits = MSG_ReadByte (&net_message);
			if (subbits & 1)
				state->model_parts[i].modelindex = is_kpx ? (unsigned short)MSG_ReadShort (&net_message) : MSG_ReadByte (&net_message);
			if (subbits & 2)
				state->model_parts[i].invisible_objects = MSG_ReadByte (&net_message);
			if (subbits & 4)
			{
				objbits = MSG_ReadByte (&net_message);
				for (j=0 ; j<MAX_MODELPART_OBJECTS ; j++)
					if (objbits & (1<<j))
						state->model_parts[i].skinnum[j] = MSG_ReadByte (&net_message);
			}
		}
	}

	if (flags & PS_WEAPONFRAME)
	{
		state->gunframe = is_kpx ? (unsigned short)MSG_ReadShort (&net_message) : MSG_ReadByte (&net_message);
		state->gunoffset[0] = MSG_ReadChar (&net_message)*0.25;
		state->gunoffset[1] = MSG_ReadChar (&net_message)*0.25;
		state->gunoffset[2] = MSG_ReadChar (&net_message)*0.25;
		state->gunangles[0] = MSG_ReadChar (&net_message)*0.25;
		state->gunangles[1] = MSG_ReadChar (&net_message)*0.25;
		state->gunangles[2] = MSG_ReadChar (&net_message)*0.25;
	}

	if (flags & PS_BLEND)
	{
		state->blend[0] = MSG_ReadByte (&net_message)/255.0;
		state->blend[1] = MSG_ReadByte (&net_message)/255.0;
		state->blend[2] = MSG_ReadByte (&net_message)/255.0;
		state->blend[3] = MSG_ReadByte (&net_message)/255.0;
	}

	if (flags & PS_FOV)
		state->fov = MSG_ReadByte (&net_message);

	if (flags & PS_RDFLAGS)
		state->rdflags = MSG_ReadByte (&net_message);

	// parse stats
	statbits = MSG_ReadLong (&net_message);
	for (i=0 ; i<MAX_STATS ; i++)
		if (statbits & (1u<<i) )
			state->stats[i] = MSG_ReadShort(&net_message);
}


/*
==================
CL_FireEntityEvents

==================
*/
void CL_FireEntityEvents (frame_t *frame)
{
	entity_state_t		*s1;
	int					pnum, num;

	for (pnum = 0 ; pnum<frame->num_entities ; pnum++)
	{
		num = (frame->parse_entities + pnum)&cl_parse_entities_mask;
		s1 = &cl_parse_entities[num];
		if (s1->event)
			CL_EntityEvent (s1);

		// EF_TELEPORTER acts like an event, but is not cleared each frame
		if (s1->effects & EF_TELEPORTER)
			CL_TeleporterParticles (s1);
	}
}


/*
================
CL_BuildServerDemoPlayerState

CC-01: Synthesizes a valid spectator/chase-cam player_state_t for Quake II / KPX
attractloop == 2 server demos (svauto_*.dm2) which omit svc_playerinfo.
================
*/
static void CL_BuildServerDemoPlayerState (frame_t *frame)
{
	static int		svdemo_servercount = -1;
	static int		svdemo_cam_ent = 0;
	static vec3_t	svdemo_last_org;
	static vec3_t	svdemo_last_ang;
	static qboolean	svdemo_have_pos = false;
	const entity_state_t *chosen = NULL;
	const entity_state_t *first_alive_player = NULL;
	const entity_state_t *first_player = NULL;
	const entity_state_t *first_any = NULL;
	int				max_cl = CL_MAX_CLIENTS ();
	int				pnum, i;
	int				prev_cam_ent = svdemo_cam_ent;
	qboolean		cam_switched = false;
	vec3_t			cam_org, cam_ang;
	player_state_t	*ps = &frame->playerstate;

	if (svdemo_servercount != cl.servercount)
	{
		svdemo_servercount = cl.servercount;
		svdemo_cam_ent = 0;
		prev_cam_ent = 0;
		VectorClear (svdemo_last_org);
		VectorClear (svdemo_last_ang);
		svdemo_have_pos = false;
	}

	for (pnum = 0; pnum < frame->num_entities; pnum++)
	{
		const entity_state_t *s1 = &cl_parse_entities[(frame->parse_entities + pnum) & cl_parse_entities_mask];
		qboolean is_player = (s1->number >= 1 && s1->number <= max_cl
			&& (s1->modelindex == 255 || s1->num_parts > 0)) ? true : false;
		qboolean alive_player = (is_player && s1->solid != 0 && !(s1->effects & EF_GIB)) ? true : false;

		if (is_player && s1->number == svdemo_cam_ent && alive_player)
		{
			chosen = s1;
			break;
		}
		if (alive_player && !first_alive_player)
			first_alive_player = s1;
		if (is_player && !first_player)
			first_player = s1;
		if (!first_any && !VectorCompare (s1->origin, vec3_origin))
			first_any = s1;
	}

	if (!chosen)
		chosen = first_alive_player ? first_alive_player : (first_player ? first_player : first_any);

	if (chosen)
	{
		qboolean is_player = (chosen->number >= 1 && chosen->number <= max_cl) ? true : false;
		if (is_player)
		{
			vec3_t	base, target, fwd;
			vec3_t	mins = { -6.0f, -6.0f, -6.0f }, maxs = { 6.0f, 6.0f, 6.0f };
			vec3_t	view_ang;

			svdemo_cam_ent = chosen->number;
			if (prev_cam_ent != 0 && prev_cam_ent != svdemo_cam_ent)
				cam_switched = true;
			view_ang[0] = 12.0f;
			view_ang[1] = chosen->angles[1];
			view_ang[2] = 0.0f;
			AngleVectors (view_ang, fwd, NULL, NULL);

			VectorCopy (chosen->origin, base);
			base[2] += 28.0f;
			VectorMA (base, -88.0f, fwd, target);
			target[2] += 24.0f;

			if (cl.refresh_prepped && CM_NumClusters () > 0)
			{
				trace_t tr = CM_BoxTrace (base, target, mins, maxs, 0, MASK_SOLID);
				VectorCopy (tr.endpos, cam_org);
			}
			else
			{
				VectorCopy (target, cam_org);
			}
			VectorCopy (view_ang, cam_ang);
		}
		else
		{
			VectorCopy (chosen->origin, cam_org);
			cam_org[2] += 48.0f;
			VectorCopy (chosen->angles, cam_ang);
		}
		VectorCopy (cam_org, svdemo_last_org);
		VectorCopy (cam_ang, svdemo_last_ang);
		svdemo_have_pos = true;
	}
	else if (svdemo_have_pos)
	{
		VectorCopy (svdemo_last_org, cam_org);
		VectorCopy (svdemo_last_ang, cam_ang);
	}
	else
	{
		VectorSet (cam_org, 0.0f, 0.0f, 64.0f);
		VectorClear (cam_ang);
	}

	ps->pmove.pm_type = PM_SPECTATOR;
	ps->pmove.pm_flags = PMF_NO_PREDICTION;
	ps->fov = 90.0f;
	if (cam_switched)
		ps->rdflags |= RDF_NOLERP;
	VectorClear (ps->viewoffset);
	VectorCopy (cam_ang, ps->viewangles);
	ps->stats[STAT_HEALTH] = 100;

	for (i = 0; i < 3; i++)
	{
		int q = (int)(cam_org[i] * 8.0f);
		frame->kpx_pm_origin[i] = q;
		ps->pmove.origin[i] = (short)(q < -32768 ? -32768 : (q > 32767 ? 32767 : q));
		frame->kpx_pm_velocity[i] = 0;
		ps->pmove.velocity[i] = 0;
	}
}

/*
================
CL_ParseFrame
================
*/
void CL_ParseFrame (void)
{
	int			cmd;
	int			len;
	frame_t		*old;

	memset (&cl.frame, 0, sizeof(cl.frame));

#if 0
	CL_ClearProjectiles(); // clear projectiles for new frame
#endif

	cl.frame.serverframe = MSG_ReadLong (&net_message);
	if (cl.attractloop == 2)
	{
		/* CC-01: Quake II / KPX serverrecord demo frame (svauto_*.dm2):
		 * wire format is svc_frame + serverframe(4B) + svc_packetentities + entities + 0x0000
		 * with no deltaframe, surpressCount, areabits, or svc_playerinfo. */
		cl.frame.deltaframe = -1;
		cl.frame.servertime = cl.frame.serverframe * cls.frame_msec;
		cl.surpressCount = 0;
		cl.frame.valid = true;
		old = NULL;
		cls.demowaiting = false;
	}
	else
	{
		cl.frame.deltaframe = MSG_ReadLong (&net_message);
		cl.frame.servertime = cl.frame.serverframe * cls.frame_msec;	// a kpded2 server counts this client's frames at its update rate

		// BIG HACK to let old demos continue to work
		if (cls.serverProtocol != 26)
			cl.surpressCount = MSG_ReadByte (&net_message);

		if (cl_shownet->value == 3)
			Com_Printf ("   frame:%i  delta:%i\n", cl.frame.serverframe,
			cl.frame.deltaframe);

		// If the frame is delta compressed from data that we
		// no longer have available, we must suck up the rest of
		// the frame, but not use it, then ask for a non-compressed
		// message 
		if (cl.frame.deltaframe <= 0)
		{
			cl.frame.valid = true;		// uncompressed frame
			old = NULL;
			cls.demowaiting = false;	// we can start recording now
		}
		else
		{
			old = &cl.frames[cl.frame.deltaframe & CL_UpdateMask ()];
			if (!old->valid)
			{	// should never happen
				Com_Printf ("Delta from invalid frame (not supposed to happen!).\n");
			}
			if (old->serverframe != cl.frame.deltaframe)
			{	// The frame that the server did the delta from
				// is too old, so we can't reconstruct it properly.
				Com_Printf ("Delta frame too old.\n");
			}
			else if (cl.parse_entities - old->parse_entities > cl_max_parse_entities-128)
			{
				Com_Printf ("Delta parse_entities too old.\n");
			}
			else
				cl.frame.valid = true;	// valid delta parse
		}
	}

	// clamp time 
	if (cl_parsed_msec != cls.frame_msec)
	{	// the update rate changed (kpded2's "\x7Fp upd"): frame numbers count on another scale from here
		cl_parsed_msec = cls.frame_msec;
		CL_InterpAuto_Reset ();
		cl.time = cl.frame.servertime - cls.frame_msec;
		cl_time_frac = 0;
		cl_clock_err = 0;
		cl_clock_new = 0;
		CL_AnimLerpReset ();
		if (cl_ent_hist && cl_max_entities > 0)
			memset (cl_ent_hist, 0, sizeof(cent_hist_ring_t) * (size_t)cl_max_entities);
	}
	else if (cl_clock_smooth && cls.state == ca_active)
	{	// cl_async: the clock is not set to the snapshot, the distance is measured and taken out slowly (cl_main.c). The
		// frame trace still says where the clock would have been clamped here
		float	interp_bias;
		if (cl.frame.valid)
			CL_InterpAuto_ObserveFrame (cl.frame.serverframe, cls.netchan.dropped);
		interp_bias = CL_InterpAuto_BiasMs ();
		cl_clock_err = (cl.time - (cl.frame.servertime - cls.frame_msec - interp_bias)) + cl_time_frac;
		cl_clock_new = 1;
		if (cl_clock_err > cls.frame_msec)
			cl_lag_clamp = 1;
		else if (cl_clock_err < 0)
			cl_lag_clamp = -1;
	}
	else if (cl.time > cl.frame.servertime)
	{
		cl.time = cl.frame.servertime;
		cl_time_frac = 0;
	}
	else if (cl.time < cl.frame.servertime - cls.frame_msec)
	{
		cl.time = cl.frame.servertime - cls.frame_msec;
		cl_time_frac = 0;
	}

	if (cl.attractloop == 2)
	{
		/* All areas visible for server-demo spectator camera */
		memset (cl.frame.areabits, 0xFF, sizeof(cl.frame.areabits));

		cmd = MSG_ReadByte (&net_message);
		if (cmd != svc_packetentities)
			Com_Error (ERR_DROP, "CL_ParseFrame: server demo not packetentities");
		SHOWNET(svc_strings[cmd]);
		CL_ParsePacketEntities (NULL, &cl.frame);
		CL_BuildServerDemoPlayerState (&cl.frame);
	}
	else
	{
		// read areabits (E-01: strict bounds check BEFORE MSG_ReadData to block remote buffer overflow)
		len = MSG_ReadByte (&net_message);
		{
			int max_len = (cls.serverProtocol == PROTOCOL_KPX) ? (int)sizeof(cl.frame.areabits) : (MAX_MAP_AREAS / 8);
			if (max_len > (int)sizeof(cl.frame.areabits))
				max_len = (int)sizeof(cl.frame.areabits);
			if (len < 0 || len > max_len || net_message.readcount + len > net_message.cursize)
				Com_Error (ERR_DROP, "CL_ParseFrame: bad areabits length %i (max %i)", len, max_len);
			MSG_ReadData (&net_message, &cl.frame.areabits, len);
		}

		// read playerinfo
		cmd = MSG_ReadByte (&net_message);
		if (cmd != svc_playerinfo)
			Com_Error (ERR_DROP, "CL_ParseFrame: not playerinfo");
		SHOWNET(svc_strings[cmd]);
		CL_ParsePlayerstate (old, &cl.frame);
		if (cl.frame.valid)
		{
			const player_state_t *ps = &cl.frame.playerstate;
			int vw_reset = (!cl_vwep_anim_lerp.valid
				|| ps->gunindex != cl_vwep_anim_gunindex
				|| ps->gunframe == 0
				|| (ps->rdflags & RDF_NOLERP) != 0) ? 1 : 0;
			cl_vwep_anim_gunindex = ps->gunindex;
			CL_AnimLerp_Update (&cl_vwep_anim_lerp, ps->gunframe, vw_reset,
				cl.frame.serverframe, cl.frame.servertime, cls.frame_msec);
		}

		// read packet entities
		cmd = MSG_ReadByte (&net_message);
		if (cmd != svc_packetentities)
			Com_Error (ERR_DROP, "CL_ParseFrame: not packetentities");
		SHOWNET(svc_strings[cmd]);
		CL_ParsePacketEntities (old, &cl.frame);
	}

#if 0
	if (cmd == svc_packetentities2)
		CL_ParseProjectiles();
#endif

	// save the frame off in the backup array for later delta comparisons
	cl.frames[cl.frame.serverframe & CL_UpdateMask ()] = cl.frame;

	if (cl.frame.valid)
	{
		// getting a valid frame message ends the connection process
		if (cls.state != ca_active)
		{
			cls.state = ca_active;
			cl_redl_auto_tried = false;
			cl_redl_saw_pak_kick = false;
			{
				extern void CL_AutoRecordMaybeStart (void);
				CL_AutoRecordMaybeStart ();
			}
			cl.force_refdef = true;
			cl.predicted_origin[0] = cl.frame.kpx_pm_origin[0]*0.125;
			cl.predicted_origin[1] = cl.frame.kpx_pm_origin[1]*0.125;
			cl.predicted_origin[2] = cl.frame.kpx_pm_origin[2]*0.125;
			VectorCopy (cl.frame.playerstate.viewangles, cl.predicted_angles);
			if (cls.disable_servercount != cl.servercount
				&& cl.refresh_prepped)
				SCR_EndLoadingPlaque ();	// get rid of loading plaque
		}
		cl.sound_prepped = true;	// can start mixing ambient sounds
	
		// fire entity events
		CL_FireEntityEvents (&cl.frame);
		CL_AnimObserveFrame ();
		CL_CheckPredictionError ();
		CL_Hurt_QueueFrame (old, &cl.frame);
		CL_NetStats_ServerFrame (cl.frame.serverframe);	// net.window ack delay (cl_netstats.c)
	}
}

/*
==========================================================================

INTERPOLATE BETWEEN FRAMES TO GET RENDERING PARMS

==========================================================================
*/

/* The flamethrower (client side): one flamejunc_t list per entity (the heads are in a table indexed by entity number
   rather than in entity_state_t.flamejunc_head), grown at the muzzle while the shooter flag is set, advanced and clipped
   against the world each frame, then drawn as SFX sprites along the chain.  Arguments: entity_t *, entity_state_t *,
   muzzle origin. */
extern int				pm_trace_clip_ents;		/* cl_pred.c */

/*
===============
S_RegisterSexedModel

Quake II 3.19's, unused (as in Quake II). Kingpin's version has no "weapon.md2" fallbacks: Quake II's body with only its
fallback calls dropped. The linker drops it as uncalled.
===============
*/
struct model_s *S_RegisterSexedModel (entity_state_t *ent, char *base)
{
	int				n;
	char			*p;
	struct model_s	*mdl;
	char			model[MAX_QPATH];
	char			buffer[MAX_QPATH];

	// determine what model the client is using
	model[0] = 0;
	if (cl.configstrings && ent && ent->number >= 1 && ent->number <= CL_MAX_CLIENTS())
	{
		n = CL_CS_PLAYERSKINS() + ent->number - 1;
		if (n >= 0 && n < CL_MAX_CONFIGSTRINGS() && cl.configstrings[n][0])
		{
			p = strchr(cl.configstrings[n], '\\');
			if (p)
			{
				p += 1;
				strncpy(model, p, sizeof(model) - 1);
				model[sizeof(model) - 1] = 0;
				p = strchr(model, '/');
				if (p)
					*p = 0;
			}
		}
	}

	// if we can't figure it out, they're male
	if (!model[0])
		strcpy(model, "male");

	Com_sprintf (buffer, sizeof(buffer), "players/%s/%s", model, base+1);
	mdl = re.RegisterModel(buffer);

	return mdl;
}

void CL_FreeFlameChains (void)
{
	CL_FlamesClear ();
	free (flame_call_time);
	flame_call_time = NULL;
	flame_call_cap = 0;
	view_flame_active = 0;
	view_flame_ent = NULL;
	view_flame_last_time = 0;
	view_flame_prev_last_time = 0;
	view_flame_was_broken_flag = 0;
}

#define FLAME_TRACE_MASK	(MASK_SOLID | MASK_WATER)	// the flame stops at solid, window and liquid; player clip and monsters do not stop it

/* The second flamethrower (flame_juncs2 table): the same chain of flame junctions as CL_FlameThrowerEffects below, but for the
   weapon itself: viewmodel == 0 is the third person model (muzzle from ent->origin, ent->angles), viewmodel != 0 the
   first person gun (muzzle from the refdef, local flame state in view_flame_last_time / view_flame_prev_last_time /
   view_flame_was_broken_flag, burn marks on the wall, a ring of fire sprites at the muzzle). Its traces leave the
   player out and stop at solid and liquid only (CL_TraceThroughAlpha). */

/* How far above its origin the third person flame's gun is: 15 units for a player who ducks, 25 otherwise. A ducked player's
   box is 24 units above its origin, which entity_state_t.solid holds as (24 + 32) / 8 from bit 10 up. */
static int CL_FlameGunHeight (int solid)
{
	if ((solid & ~0x3ff) == (((24 + 32) / 8) << 10))
		return 15;
	return 25;
}

/* A flame junction that hit a wall slides along it (bounce is the overbounce, less on a ceiling). The first hit slows it to
   half speed and caps its end size; in a liquid it ends half as big and nearly stops. */
static void CL_FlameJuncHitWall (flamejunc_t *junc, trace_t *trace, float bounce)
{
	float	backoff, change;
	int		i;

	if (trace->plane.normal[2] < -0.25)
		bounce = 1.0 - (trace->plane.normal[2] + 0.25);
	backoff = DotProduct (junc->vel, trace->plane.normal) * bounce;
	for (i=0 ; i<3 ; i++)
	{
		change = trace->plane.normal[i] * backoff;
		junc->vel[i] = junc->vel[i] - change;
		if (junc->vel[i] > -0.1 && junc->vel[i] < 0.1)
			junc->vel[i] = 0;
	}
	VectorCopy (trace->endpos, junc->org);
	VectorMA (junc->org, 4, trace->plane.normal, junc->org);
	VectorNormalize2 (junc->vel, junc->unitvel);

	if (!junc->hit_wall)
	{
		if (junc->width < junc->end_width)
			junc->end_width = junc->end_width * 0.75;
		else
			junc->end_width = junc->width;
		if (junc->height < junc->end_height)
			junc->end_height = junc->end_height * 0.75;
		else
			junc->end_height = junc->height;
		if (trace->contents & (CONTENTS_LAVA|CONTENTS_SLIME|CONTENTS_WATER))
		{
			junc->end_width = junc->end_width * 0.5;
			junc->end_height = junc->end_height * 0.5;
			VectorScale (junc->vel, 0.05, junc->vel);
		}
		else
			VectorScale (junc->vel, 0.5, junc->vel);
	}
	junc->hit_wall = 1;
}

void CL_FlameThrowerEffects2 (entity_t *ent, entity_state_t *s1, int viewmodel)
{
	flamejunc_t	**head;
	flamejunc_t	*junc, *next;
	trace_t		tr;
	vec3_t		forward, right, vup;
	vec3_t		org, angles, start, end, dir, vec, tmp;
	int			*last_time, *prev_last_time;
	byte		*broken_flag;
	float		scale, fscale, h, dt, f, dot, dist, size, t, a, half;
	double		gw;
	float		frac, gun_height;
	double		range;
	int			i, first_person;

	if (!flame_juncs2 || s1->number < 0 || s1->number >= cl_max_entities)
		return;
	head = &flame_juncs2[s1->number];

	// a chain not advanced for more than half a second is a stale one (its entity was out of the frame)
	if ((unsigned)(cl.time - CL_FlameGetCallTime (s1->number)) > FLAME_STALE_MSEC && *head)
		CL_FlameChainFree (head);
	CL_FlameStampCall (s1);

	// the view is the player's own eyes, not the chase camera
	first_person = viewmodel && !(cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM);

	if (viewmodel)
	{
		AngleVectors (cl.refdef.viewangles, forward, right, vup);
		if ((int)hand->value == 1)
			VectorInverse (right);
	}
	else
		AngleVectors (ent->angles, forward, right, vup);

	if (viewmodel)
	{
		VectorCopy (cl.refdef.vieworg, org);
		org[2] -= 32;
		VectorCopy (cl.refdef.viewangles, angles);
		last_time = &view_flame_last_time;
		prev_last_time = &view_flame_prev_last_time;
		broken_flag = &view_flame_was_broken_flag;
	}
	else
	{
		VectorCopy (ent->origin, org);
		VectorCopy (ent->angles, angles);
		last_time = &s1->last_time;
		prev_last_time = &s1->prev_last_time;
		broken_flag = &s1->broken_flag;
	}

	VectorMA (org, 24, forward, org);
	VectorMA (org, 7, right, org);
	org[2] += 30.5;
	if (viewmodel)
		VectorMA (org, -5.5, vup, org);
	else
	{	// the third person gun rides lower when the player ducks, moving between the two frames' heights
		gun_height = CL_FlameGunHeight (cl_entities[s1->number].prev.solid);
		gun_height += (CL_FlameGunHeight (s1->solid) - gun_height) * cl.lerpfrac;
		org[2] -= 32.5;
		VectorMA (org, gun_height, vup, org);
	}
	VectorCopy (org, start);
	VectorMA (start, 8, vup, start);
	VectorMA (start, 500, forward, end);

	// the muzzle trace starts at the eye (first person) or over the player's origin, 7 units to the right, and leaves
	// the player out
	if (viewmodel)
	{
		VectorCopy (cl.refdef.vieworg, start);
		start[2] -= 2;
		end[2] -= 2;
	}
	else
	{
		start[0] = ent->origin[0];
		start[1] = ent->origin[1];
	}
	VectorMA (start, 7, right, start);
	tr = CL_TraceThroughAlpha (start, flame2_muzzle_mins, flame2_muzzle_maxs, end, FLAME_TRACE_MASK, s1->number);

	// the reach (range below: the ring of fire, and a muzzle at a liquid's surface) is full in the player's own view, a
	// little shorter in the other views
	if (first_person)
		tr.fraction = 1;
	else if (tr.fraction > 0.025f)
		tr.fraction -= 0.025f;
	else
		tr.fraction = 0;

	if (viewmodel)
	{
		VectorMA (org, -8, forward, org);
		if (tr.fraction > 0.2)
		{
			tr.fraction += 0.12;
			if (tr.fraction > 1.0)
				tr.fraction = 1;
		}
	}
	frac = tr.fraction;
	tr.fraction = 1;

	if (*last_time > cl.time)
	{
		*last_time = cl.time;
		*prev_last_time = cl.time - 100;
	}
	else if (*last_time != cl.time)
	{
		*prev_last_time = *last_time;
		*last_time = cl.time;
		if (*last_time - *prev_last_time > 200 || *last_time < *prev_last_time)
			*prev_last_time = *last_time - 100;
	}

	range = frac * 720.0;
	if (!(CM_PointContents (start, 0) & MASK_WATER) && (range > 48.0 || !(tr.contents & (CONTENTS_LAVA|CONTENTS_SLIME|CONTENTS_WATER))))
	{
		if (s1->renderfx2 & RF2_FLAMETHROWER)
		{
			vec3_t	ang, ang2;
			float	w;

			if (*broken_flag)
			{
				CL_FlameChainFree (head);
				*broken_flag = 0;
			}

			fscale = tr.fraction;
			next = *head;
			*head = malloc (sizeof(flamejunc_t));
			(*head)->next = next;

			VectorMA (org, 0, forward, tmp);
			VectorMA (tmp, 0, vup, tmp);
			VectorCopy (tmp, (*head)->org);
			VectorScale (forward, 900, (*head)->vel);
			VectorCopy (forward, (*head)->unitvel);

			scale = 1.3 - (Q_rand() * (1.0 / Q_RAND_MAX)) * 0.6;
			gw = (fscale + 1.0) * 0.5;
			w = gw * 8.0;
			(*head)->start_width = w;
			(*head)->start_width = (*head)->start_width * (scale + 1.0) * 0.5;
			(*head)->end_width = (fscale * 0.7 + 0.3) * 300;
			(*head)->end_width = scale * (*head)->end_width;
			(*head)->start_height = w;
			(*head)->start_height = (*head)->start_height * (scale + 1.0) * 0.5;
			(*head)->end_height = (fscale * 0.7 + 0.3) * 223;
			(*head)->end_height = scale * (*head)->end_height;
			(*head)->lifetime = gw * 0.8;
			(*head)->hit_wall = 0;
			(*head)->fadein_time = 0.11666667f;
			(*head)->start_alpha = 1.5f;
			(*head)->end_alpha = 0;
			(*head)->aged = 0;
			(*head)->alpha = 0;
			(*head)->width = (*head)->start_width;
			(*head)->height = (*head)->start_height;

			// a ring of fire sprites around the muzzle
			if ((*head)->next && (*head)->next->next && range > 96.0)
			{
				int	flags;

				flags = 0;
				if (first_person)
					flags = SFX_FLAG_DEPTHHACK;
				VectorCopy (angles, ang);
				ang[2] += 23 - Q_rand() % 6;
				fscale = fscale * 0.7 + 0.3;
				VectorMA (org, (*head)->fadein_time * 900 * 0.4, forward, tmp);
				tmp[2] -= -0.5;
				VectorMA (tmp, -0.5 - fscale * 3.0, vup, tmp);
				VectorMA (tmp, -1, right, tmp);
				w = (*head)->fadein_time * 900 * 0.75;
				h = (fscale * 14 + 4) * 1.25;
				for (i=0 ; i<8 ; i++)
				{
					a = -90 + i * 22.5f;
					VectorCopy (ang, ang2);
					ang2[2] += a;
					re.SFXSpritesNew (122, flags | SFX_FLAG_ADDITIVE_BLEND | SFX_FLAG_VEL_IS_ANGLES | SFX_FLAG_NO_FLIP | SFX_FLAG_SURFACE_EFFECT, tmp, ang2, 0, 0.01f, 0.25f, 0.25f, 0, w, w, h, h);
				}
			}
		}
		else
		{
			if (*head)
				*broken_flag = 1;
		}
	}
	else
		*broken_flag = 1;

	// advance every junction
	junc = *head;
	if (junc)
	{
		trace_t	trace;
		vec3_t	oldorg;
		for (next = junc->next ; junc ; junc = next, next = junc->next)
		{
			dt = (*last_time - *prev_last_time) * 0.001;
			VectorCopy (junc->org, oldorg);

			if (junc->aged < junc->fadein_time)
			{
				junc->aged = junc->fadein_time;
				if (!viewmodel)
					VectorMA (junc->org, junc->fadein_time * 0.5, junc->vel, junc->org);
				else
					VectorMA (junc->org, junc->fadein_time, junc->vel, junc->org);

				// the first stretch is traced from the eye (first person) or from over the player's origin, 7 units to the right
				if (viewmodel)
				{	// to a point on the way to where the muzzle trace ended, at most 70 units on and short of it, 8 units down
					VectorCopy (cl.refdef.vieworg, oldorg);
					VectorMA (oldorg, 7, right, oldorg);
					VectorSubtract (tr.endpos, oldorg, dir);
					dist = VectorNormalize (dir) - 1;
					if (dist > 70)
						dist = 70;
					VectorMA (oldorg, dist, dir, oldorg);
					VectorCopy (oldorg, tmp);
					tmp[2] -= 8;
				}
				else
				{	// to the junction, 2 units higher
					oldorg[0] = ent->origin[0];
					oldorg[1] = ent->origin[1];
					VectorMA (oldorg, 7, right, oldorg);
					junc->org[2] += 2;
					VectorCopy (junc->org, tmp);
				}
				trace = CL_TraceThroughAlpha (oldorg, flame2_junc_mins, flame2_junc_maxs, tmp, FLAME_TRACE_MASK, s1->number);
				VectorCopy (trace.endpos, junc->org);
				junc->alpha = 0;
			}
			else if (junc->alpha)
			{
				VectorMA (junc->org, dt, junc->vel, junc->org);
				junc->aged += dt;
				trace = CL_TraceThroughAlpha (oldorg, flame2_junc_mins, flame2_junc_maxs, junc->org, FLAME_TRACE_MASK, s1->number);

				if (trace.fraction < 1)
					CL_FlameJuncHitWall (junc, &trace, 1.2f);
			}
			// leave a burn mark where the first person flame hits the wall (only while the player's flame is on, or when
			// the clock has gone back)
			if (viewmodel && (((s1->renderfx2 & RF2_FLAMETHROWER) && last_burnmark_time < cl.time - 100) || last_burnmark_time > cl.time))
			{
				vec3_t	lp;

				VectorMA (tr.endpos, 8, tr.plane.normal, lp);
				if (strstr (tr.surface->name, "wood"))
					V_AddLightPaint (lp, 48, -0.2f, 1, 1, 1);
				else
					V_AddLightPaint (lp, 48, -0.05f, 1, 1, 1);
				last_burnmark_time = cl.time;
			}

			if (junc->aged < junc->lifetime)
				junc->alpha = (junc->end_alpha - junc->start_alpha) * (junc->aged / junc->lifetime) + junc->start_alpha;
			else
				junc->alpha = 0;

			if (junc->aged < junc->lifetime * 0.15)
			{
				junc->width = junc->start_width;
				junc->height = junc->start_height;
			}
			else if (junc->aged > junc->lifetime - junc->lifetime * 0.3)
			{
				half = junc->lifetime * 0.5f;
				// (aged - half) is multiplied as a double
				junc->height = junc->height - (junc->end_height - junc->start_height) * (double)(junc->aged - half) * (dt * 0.7) / half;
				junc->width = junc->width - (junc->end_width - junc->start_width) * (double)(junc->aged - half) * (dt * 0.7) / half;
				if (junc->width < 1.0)
					junc->width = 1;
			}
			else
			{
				f = (junc->aged - junc->lifetime * 0.15) / (junc->lifetime - junc->lifetime * 0.3);
				junc->width = (junc->end_width - junc->start_width) * f + junc->start_width;
				junc->height = (junc->end_height - junc->start_height) * f + junc->start_height;
			}

			if (next)
			{
				if (junc->aged < junc->lifetime || next->aged < next->lifetime)
					continue;

				// everything behind the first of two dead junctions is released
				CL_FlameChainFree (&junc->next);
				break;
			}
			else
			{
				// the last junction has burnt out: drop the whole (single) chain
				if (junc == *head && junc->aged >= junc->lifetime)
				{
					free (junc);
					*head = NULL;
					return;
				}
				break;
			}
		}
	}

	// draw the chain
	junc = *head;
	if (junc)
	{
		for (next = junc->next ; next ; next = next->next)
		{
			float	w, h;
			if (next->alpha > 0 && next->next)
			{
				vec3_t	pos;

				VectorSubtract (next->org, junc->org, dir);
				dist = VectorNormalize (dir);
				if (dist > 128 || DotProduct (next->unitvel, junc->unitvel) <= 0.2)
					dist = 1;

				VectorSubtract (junc->org, cl.refdef.vieworg, vec);
				VectorNormalize (vec);
				VectorAdd (vec, forward, vec);
				VectorNormalize (vec);
				dot = DotProduct (dir, vec);
				if (dot < 0)
					dot = -dot;

				size = (dot * dot * dot * 0.7f + 0.3f) * ((next->width - junc->width) * (junc->aged / junc->lifetime) + junc->width) * 1.2;
				if (viewmodel)
				{
					if (junc->width < 64)
						size = ((junc->width * 0.015625f + 1.0) * 0.5) * size;
				}
				else
					size = size * 0.5;
				if (size / junc->width < 0.1)
					size = junc->width * 0.1;
				if (dist / size > 20.0)
					size = dist * 0.05;

				for (t = 0 ; t < dist ; t += size)
				{
					VectorMA (junc->org, t, dir, pos);
					pos[2] = (junc->aged * 64) / junc->lifetime + pos[2];
					if (!viewmodel)
						pos[2] = pos[2] - 8;
					w = (next->width - junc->width) * (t / dist) + junc->width;
					h = ((next->height - junc->height) * (t / dist) + junc->height) * 1.4;
					re.SFXSpritesNew (110, SFX_FLAG_NO_FLIP | SFX_FLAG_ALPHA_IS_FRAME, pos, vec3_origin, 0, 0.01f, junc->aged / junc->lifetime, junc->aged / junc->lifetime, 0, w, w, h, h);
				}
			}
			junc = next;
		}
	}
}

void CL_FlameThrowerEffects (entity_t *ent, entity_state_t *s1, vec3_t origin)
{
	flamejunc_t	**head;
	flamejunc_t	*junc, *next;
	trace_t		trace;
	vec3_t		forward, right, vup;
	vec3_t		start, start2, end, oldorg, dir, vec, trailpos, pos;
	float		scale, dt, f, dot, fx, len, dist, size, t, a, w, h, half;

	if (!flame_heads || s1->number < 0 || s1->number >= cl_max_entities)
		return;
	head = &flame_heads[s1->number];
	CL_FlameStampCall (s1);
	if ((s1->renderfx2 & RF2_FLAMESHOOTER) && !(s1->renderfx2 & RF2_PASSLIGHT))
		ent->angles[0] += 10;
	AngleVectors (ent->angles, forward, right, vup);

	VectorCopy (origin, start2);
	VectorCopy (start2, start);

	VectorMA (start, 30, forward, end);
	pm_trace_clip_ents = 0;
	pm_trace_mask_extra = 1;
	trace = CL_PMTrace (start, flame_muzzle_mins, flame_muzzle_maxs, end);
	pm_trace_mask_extra = 0;
	pm_trace_clip_ents = 1;

	if (s1->last_time > cl.time)
	{
		s1->last_time = cl.time;
		s1->prev_last_time = cl.time - 100;
	}
	else if (s1->last_time != cl.time)
	{
		s1->prev_last_time = s1->last_time;
		s1->last_time = cl.time;
		if (s1->last_time - s1->prev_last_time > 200 || s1->last_time < s1->prev_last_time)
			s1->prev_last_time = s1->last_time - 100;
	}

	if (!(CM_PointContents (start, 0) & MASK_WATER) && (trace.fraction * 30.0 > 48.0 || !(trace.contents & (CONTENTS_LAVA|CONTENTS_SLIME|CONTENTS_WATER))))
	{
		if (!(s1->renderfx2 & RF2_FLAMESHOOTER) || (s1->renderfx2 & RF2_PASSLIGHT))
		{
			if (*head)
				s1->broken_flag = 1;
		}
		else
		{
			vec3_t	tmp;

			if (s1->broken_flag)
			{
				CL_FlameChainFree (head);
				s1->broken_flag = 0;
			}

			next = *head;
			*head = malloc (sizeof(flamejunc_t));
			(*head)->next = next;

			VectorMA (start2, 0, forward, tmp);
			VectorCopy (tmp, (*head)->org);
			VectorScale (forward, 900, (*head)->vel);
			VectorCopy (forward, (*head)->unitvel);

			scale = 1.3 - (Q_rand() * (1.0 / Q_RAND_MAX)) * 0.6;
			(*head)->start_width = 32;
			(*head)->start_width = (*head)->start_width * (scale + 1.0) * 0.5;
			(*head)->end_width = 150;
			(*head)->end_width = scale * (*head)->end_width;
			(*head)->start_height = 32;
			(*head)->start_height = (*head)->start_height * (scale + 1.0) * 0.5;
			(*head)->end_height = 111.5;
			(*head)->end_height = scale * (*head)->end_height;
			(*head)->lifetime = 0.3f;
			(*head)->hit_wall = 0;
			(*head)->fadein_time = 0;
			(*head)->start_alpha = 1.5f;
			(*head)->end_alpha = 0;
			(*head)->aged = 0;
			(*head)->alpha = 0;
			(*head)->width = (*head)->start_width;
			(*head)->height = (*head)->start_height;
		}
	}
	else
		s1->broken_flag = 1;

	// advance every junction
	junc = *head;
	if (junc)
	{
		for (next = junc->next ; junc ; junc = next, next = junc->next)
		{
			dt = (s1->last_time - s1->prev_last_time) * 0.001;
			VectorCopy (junc->org, oldorg);

			if (junc->aged < junc->fadein_time)
			{
				junc->aged = junc->fadein_time;
				VectorMA (junc->org, junc->fadein_time, junc->vel, junc->org);
				pm_trace_clip_ents = 0;
				pm_trace_mask_extra = 1;
				trace = CL_PMTrace (oldorg, flame_junc_mins, flame_junc_maxs, junc->org);
				pm_trace_mask_extra = 0;
				pm_trace_clip_ents = 1;
				VectorCopy (trace.endpos, junc->org);
				junc->alpha = 0;
			}
			else if (junc->alpha)
			{
				VectorMA (junc->org, dt, junc->vel, junc->org);
				junc->aged += dt;
				pm_trace_clip_ents = 0;
				pm_trace_mask_extra = 1;
				trace = CL_PMTrace (oldorg, flame_junc_mins, flame_junc_maxs, junc->org);
				pm_trace_mask_extra = 0;
				pm_trace_clip_ents = 1;

				if (trace.fraction < 1)
				{
					if (trace.contents & CONTENTS_ALPHA)
					{
						// passed through an alpha surface: step through it in 4 unit pieces
						if (trace.startsolid)
							fx = VectorLength (junc->vel) * dt;
						else
							fx = VectorLength (junc->vel) * (1 - trace.fraction) * dt;
						VectorCopy (trace.endpos, trailpos);
						f = 4;
						VectorMA (trailpos, 4, junc->unitvel, trailpos);
						trace.startsolid = 1;
						while (f < fx)
						{
							if (!trace.startsolid || !(trace.contents & CONTENTS_ALPHA))
								break;
							pm_trace_clip_ents = 0;
							trace = CL_PMTrace (trailpos, flame_junc_mins, flame_junc_maxs, junc->org);
							f += 4;
							pm_trace_clip_ents = 1;
							VectorMA (trailpos, 4, junc->unitvel, trailpos);
						}
						if (!(f < fx) || trace.fraction == 1)
						{
							trace.fraction = 1;
							goto aged;
						}
					}

					CL_FlameJuncHitWall (junc, &trace, 1);
				}
			}
aged:
			if (junc->aged < junc->lifetime)
				junc->alpha = (junc->end_alpha - junc->start_alpha) * (junc->aged / junc->lifetime) + junc->start_alpha;
			else
				junc->alpha = 0;

			if (junc->aged < junc->lifetime * 0.15)
			{
				junc->width = junc->start_width;
				junc->height = junc->start_height;
			}
			else if (junc->aged > junc->lifetime - junc->lifetime * 0.3)
			{
				half = junc->lifetime * 0.5f;
				junc->height = junc->height - (junc->end_height - junc->start_height) * (junc->aged - half) * (dt * 0.7) / half;
				junc->width = junc->width - (junc->end_width - junc->start_width) * (junc->aged - half) * (dt * 0.7) / half;
				if (junc->width < 1.0)
					junc->width = 1;
			}
			else
			{
				f = (junc->aged - junc->lifetime * 0.15) / (junc->lifetime - junc->lifetime * 0.3);
				junc->width = (junc->end_width - junc->start_width) * f + junc->start_width;
				junc->height = (junc->end_height - junc->start_height) * f + junc->start_height;
			}

			if (next)
			{
				if (junc->aged < junc->lifetime || next->aged < next->lifetime)
					continue;

				// everything behind the first of two dead junctions is released
				CL_FlameChainFree (&junc->next);
				break;
			}
			else
			{
				// the last junction has burnt out: drop the whole (single) chain
				if (junc == *head && junc->aged >= junc->lifetime)
				{
					free (junc);
					*head = NULL;
					return;
				}
				break;
			}
		}
	}

	// draw the chain
	junc = *head;
	if (junc)
	{
		for (next = junc->next ; next ; next = next->next)
		{
			if (next->alpha > 0 && next->next)
			{
				VectorSubtract (next->org, junc->org, dir);
				dist = len = VectorNormalize (dir);
				if (len > 128)
					dist = 1;
				else if (DotProduct (next->unitvel, junc->unitvel) <= 0.2)
					dist = 1;

				VectorSubtract (junc->org, cl.refdef.vieworg, vec);
				VectorNormalize (vec);
				VectorAdd (vec, forward, vec);
				VectorNormalize (vec);
				dot = DotProduct (dir, vec);
				if (dot < 0)
					dot = -dot;

				size = (dot * dot * dot * 0.7f + 0.3f) * ((next->width - junc->width) * (junc->aged / junc->lifetime) + junc->width) * 1.2 * 0.5;
				if (size / junc->width < 0.1)
					size = junc->width * 0.1;
				if (dist / size > 20.0)
					size = dist * 0.05;

				for (t = 0 ; t < dist ; t += size)
				{
					VectorMA (junc->org, t, dir, pos);
					pos[2] = (junc->aged * 64) / junc->lifetime + pos[2];
					w = (next->width - junc->width) * (t / dist) + junc->width;
					h = ((next->height - junc->height) * (t / dist) + junc->height) * 1.4;
					a = junc->aged / junc->lifetime;
					re.SFXSpritesNew (110, SFX_FLAG_NO_FLIP | SFX_FLAG_ALPHA_IS_FRAME, pos, vec3_origin, 0, 0.01f, a, a, 0, w, w, h, h);
				}
			}
			junc = next;
		}
	}
}

void CL_SetEntityModel (entity_t *ent, int modelindex)
{
	char	*s;
	int		n, i;
	char	buf[32];

	int		cs_models = CL_CS_MODELS ();
	int		cs_modelskins = CL_CS_MODELSKINS ();

	if (!cl.model_draw[modelindex] && !cl.model_missing[modelindex] && cl.configstrings[cs_models+modelindex][0])
	{
		cl.model_draw[modelindex] = re.RegisterModel (cl.configstrings[cs_models+modelindex]);
		cl.model_missing[modelindex] = (cl.model_draw[modelindex] == NULL);
		if (cl.model_draw[modelindex] && cl.configstrings[cs_modelskins+modelindex][0])
		{
			s = cl.configstrings[cs_modelskins+modelindex];
			n = (int)strlen (s) / 3;
			for (i=0 ; i<n ; i++)
			{
				strncpy (buf, s, 3);
				buf[3] = 0;
				re.RegisterModelSkin (cl.model_draw[modelindex], buf);
				strcat (buf, "p1");
				re.RegisterModelSkin (cl.model_draw[modelindex], buf);
				buf[3] = 0;
				strcat (buf, "p2");
				re.RegisterModelSkin (cl.model_draw[modelindex], buf);
				s += 3;
			}
		}
	}
	ent->model = cl.model_draw[modelindex];
}

#define WOBBLE_TURN_RATE	35.0	/* degrees a second: a slower turn does not tilt a vehicle */

/*
===============
CL_OldPlayerState

The player state the view is interpolated from: the previous frame's, or the current one when the previous frame was
dropped or the player was teleported. *teleported (if not NULL) tells the teleport (or camera switch) apart
===============
*/
static frame_t *CL_OldFrame (qboolean *teleported)
{
	player_state_t	*ps = &cl.frame.playerstate;
	frame_t			*oldframe;
	qboolean		jumped;

	oldframe = &cl.frames[(cl.frame.serverframe - 1) & CL_UpdateMask ()];
	if (oldframe->serverframe != cl.frame.serverframe-1 || !oldframe->valid)
		oldframe = &cl.frame;		// previous frame was dropped or invalid

	// see if the player entity was teleported this frame
	jumped = abs(oldframe->kpx_pm_origin[0] - cl.frame.kpx_pm_origin[0]) > 256*8
		|| abs(oldframe->kpx_pm_origin[1] - cl.frame.kpx_pm_origin[1]) > 256*8
		|| abs(oldframe->kpx_pm_origin[2] - cl.frame.kpx_pm_origin[2]) > 256*8
		|| ps->stats[STAT_SWITCH_CAMERA];
	if (jumped)
		oldframe = &cl.frame;		// don't interpolate
	if (teleported)
		*teleported = jumped;

	return oldframe;
}

static player_state_t *CL_OldPlayerState (qboolean *teleported)
{
	return &CL_OldFrame (teleported)->playerstate;
}

/* Brackets non-predicted spectator/chasecam/eyecam snapshots around cl_render_time_ms across
 * cl.frames[] so cl_interp_auto/cl_interp_ring render smoothly in lockstep with world entities
 * instead of clamping negative cl_lerp_move to 0.0 on oldframe -> cl.frame. */
static qboolean CL_BracketViewFrames (double render_ms, frame_t **out_from, frame_t **out_to,
	float *out_lerp, qboolean *out_teleported)
{
	enum { MAX_HIST = 8 };
	frame_t *rev[MAX_HIST];
	frame_t *ord[MAX_HIST];
	int times[MAX_HIST];
	int count = 0;
	int mask = CL_UpdateMask ();
	int sf = cl.frame.serverframe;
	int i, from_i = 0, to_i = 0;
	float lerp = 0.0f;
	qboolean jumped = false;

	if (!cl.frame.valid)
		return false;

	rev[count++] = &cl.frame;
	for (i = 1; i < MAX_HIST && sf - i >= 0; i++)
	{
		frame_t *prev = &cl.frames[(sf - i) & mask];
		frame_t *next = rev[count - 1];
		qboolean step_jump;

		if (!prev->valid || prev->serverframe != sf - i)
			break;
		if (prev->servertime >= next->servertime)
			break;
		step_jump = (abs (prev->kpx_pm_origin[0] - next->kpx_pm_origin[0]) > 256 * 8
			|| abs (prev->kpx_pm_origin[1] - next->kpx_pm_origin[1]) > 256 * 8
			|| abs (prev->kpx_pm_origin[2] - next->kpx_pm_origin[2]) > 256 * 8
			|| next->playerstate.stats[STAT_SWITCH_CAMERA]
			|| (next->playerstate.pmove.pm_type == PM_FREEZE
				&& (next->playerstate.pmove.pm_flags & PMF_NO_PREDICTION)
				&& prev->playerstate.pmove.pm_time != next->playerstate.pmove.pm_time)) ? true : false;
		if (step_jump)
		{
			if (i == 1)
				jumped = true;
			break;
		}
		rev[count++] = prev;
	}

	for (i = 0; i < count; i++)
	{
		ord[i] = rev[count - 1 - i];
		times[i] = ord[i]->servertime;
	}

	if (!CL_View_BracketTimes (times, count, render_ms, (float)CL_CLOCK_EXTRAP, &from_i, &to_i, &lerp))
		return false;

	*out_from = ord[from_i];
	*out_to = ord[to_i];
	*out_lerp = lerp;
	if (out_teleported)
		*out_teleported = jumped;
	return true;
}

/* a model of an animated entity: the entity's request, if the model's own table agrees (CL_AnimPartHandle), else the plain frames */
#define CL_ADD_ANIM_ENT()	do { ent.anim = anim_handle ? (unsigned short)CL_AnimPartHandle (anim_handle, ent.model) : 0; V_AddEntity (&ent); } while (0)

/*
===============
CL_AddPacketEntities

Kingpin: custom player models are lists of MDX model parts, the weapon is a model part, flamethrowers add chains of
flame junctions, hovercar / bike wobble of the local player, parental lock and the alpha-in-effects trick.
===============
*/

#define FL_MAX_SPOTS		64
#define FL_MAX_EXT_SLOTS	16
#define FL_HIST_MAX			32

typedef struct
{
	qboolean	active;
	qboolean	on;
	vec3_t		target_pos;
	vec3_t		smooth_pos;
	vec3_t		last_dir;
	vec3_t		last_owner_eye;
	vec3_t		last_owner_org;
	qboolean	have_owner_org;
	qboolean	owner_tagged;
	int			owner_entnum;
	int			missed;
	float		raise;
	float		bob_phase;
	float		bob_amp;
	int			last_seen_ms;
} cl_fl_ext_t;

typedef struct
{
	float		pos_x;		/* lateral hand sway (1P gun-space units) */
	float		pos_z;		/* vertical hand bounce (1P gun-space units) */
	float		yaw_rad;	/* barrel horizontal sway (radians, + = right) */
	float		pitch_rad;	/* barrel vertical bounce (radians, + = up) */
} cl_fl_bob_t;

static cvar_t		*cl_flashlight_smooth = NULL;
static cl_fl_pose_t	fl_pose_hist[FL_HIST_MAX];
static int			fl_pose_count = 0;
static int			fl_pose_head = 0;
static int			fl_pose_last_ms = -1000;
static vec3_t		fl_snap_spots[FL_MAX_SPOTS];
static int			fl_snap_owners[FL_MAX_SPOTS];
static int			fl_snap_count = 0;
static int			fl_snap_sframe = -1;
static int			fl_last_processed_sframe = -1;
static int			fl_local_active_until = 0;
static int			fl_local_last_seen_ms = 0;
static int			fl_local_missed = 0;
static int			fl_local_cmd_on_ms = -10000;
static int			fl_local_cmd_off_ms = -10000;
static int			fl_local_auth_known = 0;
static int			fl_local_auth_on = 0;
static int			fl_sky_grace_until = 0;
static qboolean		fl_local_was_alive = false;
static int			fl_map_load_rt = 0;
static cl_fl_ext_t	fl_ext_slots[FL_MAX_EXT_SLOTS];
static float		fl_smooth_viewz = 36.0f;
static qboolean		fl_smooth_viewz_valid = false;
static cvar_t		*cl_flashlight_model = NULL;
static float		fl_view_raise = 0.0f;
static int			fl_view_last_rt = 0;
static float		fl_view_bob_phase = 0.0f;
static float		fl_view_bob_amp = 0.0f;
static int			fl_pending_stall_ms = 0;
static qboolean		fl_was_paused = false;

void CL_FL_AddStallMs (int ms)
{
	if (ms <= 0)
		return;
	if (ms > 10000)
		ms = 10000;
	fl_pending_stall_ms += ms;
	if (fl_pending_stall_ms > 10000)
		fl_pending_stall_ms = 10000;
}

void CL_FL_NotifyLocalToggle (void)
{
	if (fl_local_active_until >= cls.realtime)
	{
		fl_local_cmd_off_ms = cls.realtime;
		fl_local_cmd_on_ms = -10000;
		fl_sky_grace_until = 0;
	}
	else
	{
		fl_local_cmd_on_ms = cls.realtime;
		fl_local_cmd_off_ms = -10000;
	}
}

void CL_FL_SetAuthoritativeLocal (int on)
{
	fl_local_auth_known = 1;
	fl_local_auth_on = on ? 1 : 0;
	if (on)
	{
		fl_local_active_until = cls.realtime + 2500;
		fl_local_last_seen_ms = cls.realtime;
		fl_local_missed = 0;
		fl_sky_grace_until = 0;
		fl_local_cmd_on_ms = cls.realtime;
		fl_local_cmd_off_ms = -10000;
	}
	else
	{
		fl_local_active_until = 0;
		fl_local_last_seen_ms = 0;
		fl_local_missed = 0;
		fl_sky_grace_until = 0;
		fl_local_cmd_off_ms = cls.realtime;
		fl_local_cmd_on_ms = -10000;
	}
}

void CL_ClearFlashlightSmooth (void)
{
	memset (fl_pose_hist, 0, sizeof(fl_pose_hist));
	fl_pose_count = 0;
	fl_pose_head = 0;
	fl_pose_last_ms = -1000;
	memset (fl_snap_owners, 0, sizeof(fl_snap_owners));
	fl_snap_count = 0;
	fl_snap_sframe = -1;
	fl_last_processed_sframe = -1;
	fl_local_active_until = 0;
	fl_local_last_seen_ms = 0;
	fl_local_missed = 0;
	fl_local_cmd_on_ms = -10000;
	fl_local_cmd_off_ms = -10000;
	fl_local_auth_known = 0;
	fl_local_auth_on = 0;
	fl_sky_grace_until = 0;
	fl_local_was_alive = false;
	fl_map_load_rt = cls.realtime;
	fl_smooth_viewz_valid = false;
	fl_view_raise = 0.0f;
	fl_view_last_rt = 0;
	fl_view_bob_phase = 0.0f;
	fl_view_bob_amp = 0.0f;
	fl_pending_stall_ms = 0;
	fl_was_paused = false;
	memset (fl_ext_slots, 0, sizeof(fl_ext_slots));
	if (re.SetFlashlights)
		re.SetFlashlights (NULL, 0);
}

/* ============================================================================
 * Third-person upper-body reload animation (legs stay on normal movement anim)
 *
 * Uses Kingpin's retail NPC actor reload sequences whose upper-body topology
 * matches the retail player models 1:1 (thug/punk for male_thug, runt/shorty
 * for male_runt, bitch for female_chick), aligned onto the player's current
 * moving/crouching legs via 3D waist-ring centroid matching. Custom player
 * models fall back to a smooth procedural upper-body tilt.
 * ============================================================================ */
typedef struct
{
	qboolean	active;
	qboolean	from_server;
	int			start_time;
	int			duration_ms;
	int			weapon_kind;		/* 0=pistol 1=tommy 2=shotgun 3=hmg 4=gl 5=rl 6=flame */
	int			last_weapon_idx;
} cl_reload_state_t;

typedef struct
{
	qboolean		active;
	qboolean		use_actor;
	struct model_s	*body;
	struct model_s	*head;
	struct model_s	*extra[4];
	struct image_s	*extra_skin[4];
	struct model_s	*weapon;
	int				frame;
	int				oldframe;
	float			backlerp;
	vec3_t			world_offset;
	float			proc_pitch;
	float			proc_roll;
} cl_reload_upper_t;

static cvar_t				*cl_reload_anim = NULL;
static cl_reload_state_t	cl_reload_states[KPX_DEFAULT_MAX_CLIENTS];

static int CL_Reload_StrContainsI (const char *hay, const char *needle)
{
	size_t nlen;
	const char *p;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (p = hay; *p; p++)
	{
		size_t k = 0;
		while (k < nlen && p[k] && tolower ((unsigned char)p[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int CL_Reload_WeaponKindFromName (const char *wname)
{
	if (!wname || !wname[0])
		return -1;
	if (CL_Reload_StrContainsI (wname, "pistol"))
		return 0;
	if (CL_Reload_StrContainsI (wname, "tommy") || CL_Reload_StrContainsI (wname, "mach"))
		return 1;
	if (CL_Reload_StrContainsI (wname, "shotgun"))
		return 2;
	if (CL_Reload_StrContainsI (wname, "heavy") || CL_Reload_StrContainsI (wname, "hmg") || CL_Reload_StrContainsI (wname, "bar"))
		return 3;
	if (CL_Reload_StrContainsI (wname, "grenade"))
		return 4;
	if (CL_Reload_StrContainsI (wname, "bazooka") || CL_Reload_StrContainsI (wname, "rocket"))
		return 5;
	if (CL_Reload_StrContainsI (wname, "flame"))
		return 6;
	return -1;
}

static int CL_Reload_DefaultDurationMs (int kind)
{
	switch (kind)
	{
	case 0: return 1800;	/* pistol / spistol: 18 frames */
	case 1: return 2400;	/* tommygun: 24 frames */
	case 2: return 800;		/* shotgun: per-shell cycle (~8 frames) */
	case 3: return 2300;	/* heavy machinegun: 23 frames */
	case 4: return 1600;	/* grenade launcher: 16 frames */
	case 5: return 1600;	/* bazooka: 16 frames */
	default: return 1800;
	}
}

typedef struct
{
	int			last_rt;
	float		smooth_vx;
	float		smooth_vy;
	float		phase;
} cl_taunt_leg_state_t;

typedef struct
{
	qboolean	active;
	int			frame;
	int			oldframe;
	float		backlerp;
} cl_taunt_legs_out_t;

static cl_taunt_leg_state_t	cl_taunt_legs[KPX_DEFAULT_MAX_CLIENTS];

void CL_Reload_Clear (void)
{
	memset (cl_reload_states, 0, sizeof(cl_reload_states));
	memset (cl_taunt_legs, 0, sizeof(cl_taunt_legs));
}

void CL_Reload_ObserveSound (int entnum, const char *soundname)
{
	int pslot, kind = -1, dur = 1800;
	qboolean mid_clip_in = false;
	cl_reload_state_t *st;

	if (!soundname || !soundname[0])
		return;
	if (entnum < 1 || entnum > CL_MAX_CLIENTS () || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return;

	if (CL_Reload_StrContainsI (soundname, "pistol/clip_out"))
	{
		kind = 0;
		dur = 1800;
	}
	else if (CL_Reload_StrContainsI (soundname, "pistol/clip_in"))
	{
		kind = 0;
		dur = 1800;
		mid_clip_in = true;
	}
	else if (CL_Reload_StrContainsI (soundname, "machinegun/machgcock"))
	{
		kind = 1;
		dur = 2400;
	}
	else if (CL_Reload_StrContainsI (soundname, "shotgun/shotgload"))
	{
		kind = 2;
		dur = 800;
	}
	else if (CL_Reload_StrContainsI (soundname, "hmg/hmgcock"))
	{
		kind = 3;
		dur = 2300;
	}
	else if (CL_Reload_StrContainsI (soundname, "grenade_launcher/reload"))
	{
		kind = 4;
		dur = 1600;
	}
	else if (CL_Reload_StrContainsI (soundname, "rocket_launcher/reload"))
	{
		kind = 5;
		dur = 1600;
	}
	else
	{
		return;
	}

	pslot = entnum - 1;
	st = &cl_reload_states[pslot];
	if (mid_clip_in && st->active)
		return;
	if (st->from_server && st->active)
	{
		/* Keep authoritative server start time, just refresh shotgun cycle if needed */
		if (kind == 2)
			st->start_time = cl.time;
		return;
	}

	st->active = true;
	st->from_server = false;
	st->weapon_kind = kind;
	st->duration_ms = dur;
	st->start_time = mid_clip_in ? (cl.time - 800) : cl.time;
	st->last_weapon_idx = -1;
}

void CL_Reload_ObserveMuzzleFlash (int entnum)
{
	int pslot;
	if (entnum < 1 || entnum > CL_MAX_CLIENTS () || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return;
	pslot = entnum - 1;
	if (cl_reload_states[pslot].active && !cl_reload_states[pslot].from_server)
		cl_reload_states[pslot].active = false;
}

static void CL_Reload_ParsePlayerInfo (int pslot, char *out_model, size_t model_sz,
	char *out_head_ch, char *out_variant, size_t var_sz)
{
	const char *cs, *slash, *p;
	char skin_buf[MAX_QPATH];
	size_t n;

	out_model[0] = 0;
	*out_head_ch = '0';
	memset (out_variant, 0, var_sz);

	if (!cl.configstrings || pslot < 0 || pslot >= CL_MAX_CLIENTS ())
		return;
	cs = cl.configstrings[CL_CS_PLAYERSKINS () + pslot];
	if (!cs || !cs[0])
		return;
	p = strchr (cs, '\\');
	if (!p)
		return;
	p++;
	slash = strchr (p, '/');
	if (!slash)
		slash = strchr (p, '\\');
	if (!slash || slash <= p)
		return;
	n = (size_t)(slash - p);
	if (n >= model_sz)
		n = model_sz - 1;
	memcpy (out_model, p, n);
	out_model[n] = 0;

	strncpy (skin_buf, slash + 1, sizeof(skin_buf) - 1);
	skin_buf[sizeof(skin_buf) - 1] = 0;
	if (skin_buf[0])
		*out_head_ch = skin_buf[0];
	if (strlen (skin_buf) > 12)
	{
		strncpy (out_variant, skin_buf + 12, var_sz - 1);
		out_variant[var_sz - 1] = 0;
	}
}

static qboolean CL_Reload_ComputeUpperBody (const entity_state_t *s1, const clientinfo_t *ci,
	const entity_t *base_ent, int pslot, int wpn_idx, cl_reload_upper_t *out)
{
	cl_reload_state_t *st;
	qboolean srv_reload;
	int kind;
	float t;
	char model_name[64], variant[32];
	char head_ch = '0';
	const char *actor_dir = NULL;
	const char *wpn_mdx = NULL;
	const char *head_mdx = "head.mdx";
	int f_start = 0, f_end = 0;
	char path[MAX_QPATH];
	int is_dead;

	memset (out, 0, sizeof(*out));
	if (!cl_reload_anim)
		cl_reload_anim = Cvar_Get ("cl_reload_anim", "1", CVAR_ARCHIVE);
	if (!cl_reload_anim || cl_reload_anim->value == 0.0f)
		return false;
	if (pslot < 0 || pslot >= CL_MAX_CLIENTS () || pslot >= KPX_DEFAULT_MAX_CLIENTS)
		return false;
	/* Only animate live player entities (never corpses in bodyque) */
	if (s1->number != pslot + 1)
		return false;

	st = &cl_reload_states[pslot];
	is_dead = ((s1->frame >= 231 && s1->frame <= 306) || s1->frame >= 374 || s1->model_parts[3].modelindex != 255);
#ifdef KP_OPTIONAL_RAGDOLL
	if (rd_joy_has_actor ((uint32_t)s1->number))
		is_dead = 1;
#endif
	if (is_dead)
	{
		st->active = false;
		st->from_server = false;
		return false;
	}

	kind = (wpn_idx >= 0 && wpn_idx < num_cl_weaponmodels)
		? CL_Reload_WeaponKindFromName (cl_weaponmodels[wpn_idx]) : -1;

	srv_reload = (s1->renderfx2 & RF2_RELOADING) != 0;
	if (srv_reload)
	{
		if (!st->active || !st->from_server)
		{
			if (!st->active || (cl.time - st->start_time) > 500)
				st->start_time = cl.time;
			st->active = true;
			st->from_server = true;
		}
		if (kind >= 0)
			st->weapon_kind = kind;
		st->duration_ms = CL_Reload_DefaultDurationMs (st->weapon_kind);
		st->last_weapon_idx = wpn_idx;
	}
	else
	{
		if (st->from_server)
		{
			st->active = false;
			st->from_server = false;
			return false;
		}
		if (!st->active)
			return false;
		if (st->last_weapon_idx < 0)
			st->last_weapon_idx = wpn_idx;
		else if (st->last_weapon_idx != wpn_idx)
		{
			st->active = false;
			return false;
		}
		if (cl.time < st->start_time || cl.time >= st->start_time + st->duration_ms)
		{
			st->active = false;
			return false;
		}
	}

	if (st->weapon_kind < 0 || st->duration_ms <= 0)
		return false;

	{
		int elapsed = cl.time - st->start_time;
		if (elapsed < 0)
			elapsed = 0;
		if (st->weapon_kind == 2)
			t = (float)(elapsed % st->duration_ms) / (float)st->duration_ms;
		else
		{
			t = (float)elapsed / (float)st->duration_ms;
			if (t > 1.0f)
				t = 1.0f;
		}
	}

	CL_Reload_ParsePlayerInfo (pslot, model_name, sizeof(model_name), &head_ch, variant, sizeof(variant));

	if (Q_stricmp (model_name, "male_thug") == 0)
	{
		if (st->weapon_kind == 0)
		{
			actor_dir = "models/actors/thug";
			f_start = 183;
			f_end = 195;
			wpn_mdx = "R_Pstl.mdx";
		}
		else
		{
			actor_dir = "models/actors/punk";
			f_start = 49;
			f_end = 64;
		}
		if (head_ch == '5')
			head_mdx = "bald_head.mdx";
		else if (head_ch == '7')
			head_mdx = "weld_head.mdx";
	}
	else if (Q_stricmp (model_name, "male_runt") == 0)
	{
		if (st->weapon_kind == 0)
		{
			actor_dir = "models/actors/runt";
			f_start = 224;
			f_end = 240;
			wpn_mdx = "R_Pstl.mdx";
		}
		else
		{
			actor_dir = "models/actors/shorty";
			f_start = 44;
			f_end = 52;
		}
	}
	else if (Q_stricmp (model_name, "female_chick") == 0)
	{
		actor_dir = "models/actors/bitch";
		f_start = 420;
		f_end = 439;
		if (st->weapon_kind == 0)
			wpn_mdx = "gun.mdx";
		if (head_ch == '6')
			head_mdx = "pony_head.mdx";
	}

	if (actor_dir && !wpn_mdx && Q_stricmp (model_name, "female_chick") != 0)
	{
		switch (st->weapon_kind)
		{
		case 1: wpn_mdx = "tommygun.mdx"; break;
		case 2: wpn_mdx = "shotgun.mdx"; break;
		case 3: wpn_mdx = "hmg.mdx"; break;
		case 4: wpn_mdx = "grenade_lnch.mdx"; break;
		case 5: wpn_mdx = "rocket_lnch.mdx"; break;
		case 6: wpn_mdx = "flamethrower.mdx"; break;
		default: wpn_mdx = "tommygun.mdx"; break;
		}
	}

	out->active = true;
	if (actor_dir)
	{
		struct model_s *rbody, *rhead;
		float fpos;
		int f0, f1;

		Com_sprintf (path, sizeof(path), "%s/body.mdx", actor_dir);
		rbody = re.RegisterModel (path);
		Com_sprintf (path, sizeof(path), "%s/%s", actor_dir, head_mdx);
		rhead = re.RegisterModel (path);
		if (!rhead)
		{
			Com_sprintf (path, sizeof(path), "%s/head.mdx", actor_dir);
			rhead = re.RegisterModel (path);
		}
		if (rbody && rhead)
		{
			fpos = (float)f_start + t * (float)(f_end - f_start);
			f0 = (int)fpos;
			if (f0 < f_start) f0 = f_start;
			if (f0 > f_end) f0 = f_end;
			f1 = (f0 < f_end) ? (f0 + 1) : f_end;

			out->use_actor = true;
			out->body = rbody;
			out->head = rhead;
			out->oldframe = f0;
			out->frame = f1;
			out->backlerp = 1.0f - (fpos - (float)f0);
			if (out->backlerp < 0.0f) out->backlerp = 0.0f;
			if (out->backlerp > 1.0f) out->backlerp = 1.0f;

			if (wpn_mdx)
			{
				Com_sprintf (path, sizeof(path), "%s/%s", actor_dir, wpn_mdx);
				out->weapon = re.RegisterModel (path);
			}

			/* Map hats / cigar extras into matching actor dir if worn.
			 * Index matches ci->model[3 + ei] / ci->extra_name[ei] directly so new accessories
			 * never misalign with actor reload extras.
			 * Note: retail models/actors/punk/{cap,fedora,stetson,cigar}.mdx embed
			 * nonexistent models/actors/punk/*.tga skin paths instead of
			 * models/props/<item>/<item>1.tga, so attach the valid prop skin explicitly. */
			{
				int ei;
				qboolean is_female = (Q_stricmp (model_name, "female_chick") == 0) ? true : false;
				for (ei = 0; ei < CL_EXTRAS_GROUPS; ei++)
				{
					const char *ename = ci->extra_name[ei];
					const char *amdx = NULL;
					const char *askin = NULL;
					if (!ename[0])
						continue;
					if (!Q_stricmp ((char *)ename, "cigar"))
					{
						amdx = "cigar.mdx";
						askin = "models/props/cigar/cigar1.tga";
					}
					else if (!is_female)
					{
						if (!Q_stricmp ((char *)ename, "cap"))
						{
							amdx = "cap.mdx";
							askin = "models/props/cap/cap1.tga";
						}
						else if (!Q_stricmp ((char *)ename, "fedora"))
						{
							amdx = "fedora.mdx";
							askin = "models/props/fedora/fedora1.tga";
						}
						else if (!Q_stricmp ((char *)ename, "stetson"))
						{
							amdx = "stetson.mdx";
							askin = "models/props/stetson/stetson1.tga";
						}
					}
					if (amdx)
					{
						Com_sprintf (path, sizeof(path), "%s/%s", actor_dir, amdx);
						out->extra[ei] = re.RegisterModel (path);
						out->extra_skin[ei] = re.RegisterSkin ((char *)askin);
					}
				}
			}

			/* Compute 3D waist-ring alignment so the reloading torso sits cleanly on the moving/crouching legs */
			if (re.ModelFrameBounds && ci->model[2])
			{
				vec3_t n_cur, n_old, n_w, r_cur, r_old, r_w, dlocal;
				vec3_t fwd, right, up;
				float sc = (base_ent->scale > 0.01f) ? base_ent->scale : 1.0f;
				int k;

				if (re.ModelFrameBounds (ci->model[2], base_ent->frame, n_cur, NULL) &&
					re.ModelFrameBounds (ci->model[2], base_ent->oldframe, n_old, NULL) &&
					re.ModelFrameBounds (rbody, out->frame, r_cur, NULL) &&
					re.ModelFrameBounds (rbody, out->oldframe, r_old, NULL))
				{
					for (k = 0; k < 3; k++)
					{
						n_w[k] = n_cur[k] * (1.0f - base_ent->backlerp) + n_old[k] * base_ent->backlerp;
						r_w[k] = r_cur[k] * (1.0f - out->backlerp) + r_old[k] * out->backlerp;
						dlocal[k] = (n_w[k] - r_w[k]) * sc;
					}
					AngleVectors ((float *)base_ent->angles, fwd, right, up);
					for (k = 0; k < 3; k++)
					{
						out->world_offset[k] = fwd[k] * dlocal[0] - right[k] * dlocal[1] + up[k] * dlocal[2];
					}
				}
			}
			return true;
		}
	}

	/* Fallback for custom player models: smooth procedural upper-body tilt while legs run normally */
	{
		float s = sinf (t * 3.14159265f);
		out->use_actor = false;
		out->proc_pitch = s * 14.0f;
		out->proc_roll = s * 9.0f;
	}
	return true;
}

static qboolean CL_Taunt_ComputeLegs (const entity_state_t *s1, const centity_t *cent,
	const entity_t *base_ent, int pslot, cl_taunt_legs_out_t *out)
{
	cl_taunt_leg_state_t	*st;
	float					vx, vy, hspeed, dt, blend;
	float					yaw_rad, cy, sy, fwd_v, right_v;
	float					rate, p, frac;
	int						dt_ms, f_start, count, i0, i1;
	qboolean				reverse = false;

	memset (out, 0, sizeof(*out));
	if (!KP_OptEnabled ("cl_taunt_anim_fix"))
		return false;
	if (!s1 || !cent || !base_ent)
		return false;
	if (pslot < 0 || pslot >= CL_MAX_CLIENTS () || pslot >= KPX_DEFAULT_MAX_CLIENTS)
		return false;
	if (s1->number != pslot + 1)
		return false;

	/* Taunt sequences: bird (37..46), crotch grab (47..62), chin flip (63..77) */
	if (s1->frame < 37 || s1->frame > 77)
		return false;
	if (s1->model_parts[3].modelindex != 255)
		return false;
#ifdef KP_OPTIONAL_RAGDOLL
	if (rd_joy_has_actor ((uint32_t)s1->number))
		return false;
#endif

	st = &cl_taunt_legs[pslot];
	if (st->last_rt == 0 || cl_paused->value)
		dt_ms = 0;
	else
		dt_ms = cls.realtime - st->last_rt;
	st->last_rt = cls.realtime;

	if (dt_ms < 0 || dt_ms > 300)
	{
		st->smooth_vx = 0.0f;
		st->smooth_vy = 0.0f;
		dt_ms = 0;
	}
	if (dt_ms > 50)
		dt_ms = 50;
	dt = dt_ms * 0.001f;

	if (s1->number == cl.playernum + 1)
	{
		vx = (float)cl.frame.kpx_pm_velocity[0] * 0.125f;
		vy = (float)cl.frame.kpx_pm_velocity[1] * 0.125f;
		if (vx == 0.0f && vy == 0.0f)
		{
			vx = (float)cl.frame.playerstate.pmove.velocity[0] * 0.125f;
			vy = (float)cl.frame.playerstate.pmove.velocity[1] * 0.125f;
		}
	}
	else
	{
		float	snap_sec = (cls.frame_msec > 0) ? (cls.frame_msec * 0.001f) : 0.1f;
		vx = (cent->current.origin[0] - cent->prev.origin[0]) / snap_sec;
		vy = (cent->current.origin[1] - cent->prev.origin[1]) / snap_sec;
		if (vx * vx + vy * vy > 1440000.0f)
		{
			vx = 0.0f;
			vy = 0.0f;
		}
	}

	if (dt > 0.0f)
	{
		blend = dt * 14.0f;
		if (blend > 1.0f)
			blend = 1.0f;
		st->smooth_vx += (vx - st->smooth_vx) * blend;
		st->smooth_vy += (vy - st->smooth_vy) * blend;
	}
	else if (st->smooth_vx == 0.0f && st->smooth_vy == 0.0f)
	{
		st->smooth_vx = vx;
		st->smooth_vy = vy;
	}

	hspeed = sqrtf (st->smooth_vx * st->smooth_vx + st->smooth_vy * st->smooth_vy);
	if (hspeed < 20.0f)
		return false;

	yaw_rad = base_ent->angles[YAW] * (3.14159265f / 180.0f);
	cy = cosf (yaw_rad);
	sy = sinf (yaw_rad);
	fwd_v = st->smooth_vx * cy + st->smooth_vy * sy;
	right_v = st->smooth_vx * sy - st->smooth_vy * cy;

	if (fabsf (right_v) > fabsf (fwd_v) * 1.15f)
	{
		if (right_v > 0.0f)
		{
			f_start = 131;	/* FRAME_rsd_tg_run_01..06 */
			count = 6;
		}
		else
		{
			f_start = 137;	/* FRAME_lsd_tg_run_01..06 */
			count = 6;
		}
	}
	else if (hspeed >= 180.0f)
	{
		f_start = 125;		/* FRAME_run_tg_sht_01..06 */
		count = 6;
		reverse = (fwd_v < -20.0f) ? true : false;
	}
	else
	{
		f_start = 115;		/* FRAME_walk_tg_sht_01..10 */
		count = 10;
		reverse = (fwd_v < -20.0f) ? true : false;
	}

	rate = hspeed / 28.0f;
	if (rate < 5.0f)
		rate = 5.0f;
	if (rate > 14.0f)
		rate = 14.0f;

	st->phase += dt * rate;
	if (st->phase > 1000.0f)
		st->phase = fmodf (st->phase, 1000.0f);

	p = fmodf (st->phase, (float)count);
	if (p < 0.0f)
		p += (float)count;
	if (reverse)
	{
		p = (float)count - p;
		if (p >= (float)count)
			p -= (float)count;
	}

	i0 = (int)p % count;
	i1 = (i0 + 1) % count;
	frac = p - floorf (p);

	out->active = true;
	out->oldframe = f_start + i0;
	out->frame = f_start + i1;
	out->backlerp = 1.0f - frac;
	return true;
}

static void CL_TraceFlashlight (const vec3_t start_in, const vec3_t forward, int ignore_entnum,
	vec3_t out_end, qboolean *out_cull_likely)
{
	vec3_t	start, end;
	vec3_t	mins = { -8.0f, -8.0f, -8.0f };
	vec3_t	maxs = {  8.0f,  8.0f,  8.0f };
	trace_t	tr;
	qboolean hit_alpha;
	qboolean cull_likely = false;

	VectorCopy (start_in, start);
	VectorMA (start, 8194.0f, forward, end);

	tr = CM_BoxTrace (start, end, mins, maxs, 0, MASK_SHOT);
	if (tr.fraction < 1.0f)
		tr.ent = (struct edict_s *)1;
	CL_ClipMoveToEntities (start, mins, maxs, end, &tr, MASK_SHOT, ignore_entnum);

	hit_alpha = false;
	if (tr.fraction < 1.0f)
	{
		if ((tr.contents & CONTENTS_ALPHA) || (tr.surface && (tr.surface->flags & (0x1000 | SURF_TRANS33 | SURF_TRANS66))))
			hit_alpha = true;
		else if (tr.ent && tr.ent != (struct edict_s *)1 && (((entity_state_t *)tr.ent)->renderfx2 & 512))
			hit_alpha = true;
	}
	if (hit_alpha)
	{
		cull_likely = true;
		VectorMA (tr.endpos, 8.0f, forward, start);
		tr = CM_BoxTrace (start, end, mins, maxs, 0, MASK_SHOT);
		if (tr.fraction < 1.0f)
			tr.ent = (struct edict_s *)1;
		CL_ClipMoveToEntities (start, mins, maxs, end, &tr, MASK_SHOT, ignore_entnum);
	}

	VectorCopy (tr.endpos, out_end);

	if (out_cull_likely)
	{
		if (tr.allsolid || tr.startsolid || tr.fraction >= 0.999f
			|| (tr.surface && (tr.surface->flags & SURF_SKY))
			|| VectorDistance (start_in, out_end) > 768.0f)
		{
			cull_likely = true;
		}
		else if (cl.model_clip[1])
		{
			vec3_t s_pos, e_pos;
			int s_leaf, e_leaf, s_area, e_area;
			VectorCopy (start_in, s_pos);
			VectorCopy (out_end, e_pos);
			s_leaf = CM_PointLeafnum (s_pos);
			e_leaf = CM_PointLeafnum (e_pos);
			s_area = CM_LeafArea (s_leaf);
			e_area = CM_LeafArea (e_leaf);
			if (CM_LeafCluster (e_leaf) < 0 || (s_area > 0 && (e_area <= 0 || !CM_AreasConnected (s_area, e_area))))
				cull_likely = true;
		}
		*out_cull_likely = cull_likely;
	}
}

static void CL_GetLocalFlashlightPose (vec3_t out_org, vec3_t out_fwd)
{
	const player_state_t *ps = &cl.frame.playerstate;
	frame_t *from_f, *to_f;
	float lerp = cl_lerp_move;
	int i;

	if (cl_predict->value && !(ps->pmove.pm_flags & (PMF_NO_PREDICTION | PMF_CHASECAM)) && !cl.attractloop)
	{
		for (i = 0; i < 3; i++)
			out_org[i] = cl.predicted_origin[i] - cl.prediction_error[i];
		AngleVectors (cl.predicted_angles, out_fwd, NULL, NULL);
		return;
	}

	from_f = &cl.frames[(cl.frame.serverframe - 1) & CL_UpdateMask ()];
	if (from_f->serverframe != cl.frame.serverframe - 1 || !from_f->valid)
		from_f = &cl.frame;
	to_f = &cl.frame;
	if (cl_clock_smooth && cl_interp_ring && cl_interp_ring->value
		&& CL_KPXClientOptsAllowed () && !cl_timedemo->value)
	{
		frame_t *bf, *bt;
		float bl;
		if (CL_BracketViewFrames (cl_render_time_ms, &bf, &bt, &bl, NULL))
		{
			from_f = bf;
			to_f = bt;
			lerp = bl;
		}
	}
	for (i = 0; i < 3; i++)
	{
		float o0 = from_f->kpx_pm_origin[i] * 0.125f;
		float o1 = to_f->kpx_pm_origin[i] * 0.125f;
		out_org[i] = o0 + lerp * (o1 - o0);
	}
	if (!cl.attractloop && !(ps->pmove.pm_flags & PMF_NO_PREDICTION))
		AngleVectors (cl.predicted_angles, out_fwd, NULL, NULL);
	else
		VectorCopy (cl.v_forward, out_fwd);
}

static int CL_FL_ActiveMaxClients (void)
{
	int max_clients = CL_MAX_CLIENTS ();
	if (cl.configstrings && cl.configstrings[CS_MAXCLIENTS][0])
	{
		int sv_mc = atoi (cl.configstrings[CS_MAXCLIENTS]);
		if (sv_mc > 0 && sv_mc < max_clients)
			max_clients = sv_mc;
	}
	return max_clients;
}

static qboolean CL_FL_IsOtherPlayer (const frame_t *frame, int num, int exclude_entnum)
{
	int			sv_mc = 0;
	int			engine_mc = CL_MAX_CLIENTS ();
	int			has_skin = 0;
	centity_t	*cent;

	if (!frame || num < 1 || num > engine_mc)
		return false;
	if (cl.configstrings && cl.configstrings[CS_MAXCLIENTS][0])
		sv_mc = atoi (cl.configstrings[CS_MAXCLIENTS]);
	if (cl.configstrings && cl.configstrings[CL_CS_PLAYERSKINS () + num - 1][0])
		has_skin = 1;
	cent = &cl_entities[num];
	return CL_FL_IsOtherPlayerCandidate (num, exclude_entnum, sv_mc, engine_mc,
		(cent->serverframe == frame->serverframe) ? 1 : 0,
		cent->current.modelindex, cent->current.solid,
		(unsigned int)cent->current.effects, (unsigned int)cent->current.renderfx,
		has_skin) ? true : false;
}

static qboolean CL_FL_IsActorNPC (const frame_t *frame, int num)
{
	int			max_clients;
	int			cs_models;
	int			max_models;
	int			p;
	centity_t	*cent;

	if (!frame || !cl.configstrings)
		return false;
	max_clients = CL_FL_ActiveMaxClients ();
	if (num <= max_clients || num >= CL_MAX_EDICTS ())
		return false;
	cent = &cl_entities[num];
	if (cent->serverframe != frame->serverframe)
		return false;
	if (cent->current.solid == 0 || cent->current.solid == 31)
		return false;
	/* Skip flat dead corpses / low props; standing & crouching humanoid NPCs have encoded maxs.z > 4 */
	if ((((cent->current.solid >> 10) & 63) - 32) <= 4)
		return false;
	if ((cent->current.effects & EF_FLASHLIGHT) || (cent->current.renderfx & RF_BEAM))
		return false;
	if (cent->current.num_parts <= 0)
		return false;

	cs_models = CL_CS_MODELS ();
	max_models = CL_MAX_MODELS ();
	for (p = 0; p < 3 && p < cent->current.num_parts; p++)
	{
		int midx = cent->current.model_parts[p].modelindex;
		if (midx > 0 && midx < max_models)
		{
			const char *mname = cl.configstrings[cs_models + midx];
			if (mname && mname[0] && Q_strncasecmp (mname, "models/actors/", 14) == 0)
				return true;
		}
	}
	return false;
}

static float CL_BestOtherPlayerRayInfo (const frame_t *frame, const vec3_t spot,
	int exclude_entnum, int *out_entnum, vec3_t out_org)
{
	int max_clients = CL_FL_ActiveMaxClients ();
	int num;
	int pnum;
	float best = 1e9f;

	if (out_entnum)
		*out_entnum = 0;

	for (num = 1; num <= max_clients; num++)
	{
		centity_t *cent;
		vec3_t ray_org, aim_ang, fwd;
		float along = 0.0f;
		float d;

		if (!CL_FL_IsOtherPlayer (frame, num, exclude_entnum))
			continue;
		cent = &cl_entities[num];
		/* Server Think_FlashLight traces from ent->s.origin (z + 0) using v_angle;
		 * player s.angles[PITCH] is encoded as v_angle[PITCH] / 3 on the wire. */
		VectorCopy (cent->lerp_origin, ray_org);
		aim_ang[PITCH] = cent->current.angles[PITCH] * 3.0f;
		if (aim_ang[PITCH] > 89.0f) aim_ang[PITCH] = 89.0f;
		else if (aim_ang[PITCH] < -89.0f) aim_ang[PITCH] = -89.0f;
		aim_ang[YAW] = cent->current.angles[YAW];
		aim_ang[ROLL] = 0.0f;
		AngleVectors (aim_ang, fwd, NULL, NULL);
		d = CL_FL_RayPointDist (ray_org, fwd, spot, &along);
		if (along >= -24.0f && d < best)
		{
			best = d;
			if (out_entnum)
				*out_entnum = num;
			if (out_org)
			{
				VectorCopy (cent->lerp_origin, out_org);
				out_org[2] += 22.0f;
			}
		}
	}

	/* Also check live SP humanoid NPCs (e.g. sr1 alley cop running ai_runFLASHLIGHT).
	 * Server ai_runFLASHLIGHT traces directly from self->s.origin along raw self->s.angles
	 * (no /3 pitch encoding, plus +/-1.5 deg random jitter). */
	if (frame)
	{
		for (pnum = 0; pnum < frame->num_entities; pnum++)
		{
			entity_state_t *s1 = &cl_parse_entities[(frame->parse_entities + pnum) & cl_parse_entities_mask];
			centity_t *cent;
			vec3_t ray_org, fwd;
			float along = 0.0f;
			float d;

			num = s1->number;
			if (!CL_FL_IsActorNPC (frame, num))
				continue;
			cent = &cl_entities[num];
			VectorCopy (cent->lerp_origin, ray_org);
			AngleVectors (cent->current.angles, fwd, NULL, NULL);
			d = CL_FL_RayPointDist (ray_org, fwd, spot, &along);
			if (along >= -24.0f && along <= 1600.0f && d < best)
			{
				best = d;
				if (out_entnum)
					*out_entnum = num;
				if (out_org)
				{
					VectorCopy (cent->lerp_origin, out_org);
					out_org[2] += 18.0f;
				}
			}
		}
	}
	return best;
}

static float CL_BestOtherPlayerRayDist (const frame_t *frame, const vec3_t spot, int exclude_entnum)
{
	return CL_BestOtherPlayerRayInfo (frame, spot, exclude_entnum, NULL, NULL);
}

static qboolean CL_FlashlightOverrideActive (void)
{
	if (cl_flashlight_smooth && cl_flashlight_smooth->value)
		return true;
	if (re.SetFlashlights && Cvar_VariableValue ("r_flashlight_projected") != 0.0f)
		return true;
	return false;
}

static void CL_FL_BasisToEntityAngles (const vec3_t col0, const vec3_t col1, const vec3_t col2, vec3_t out_angles)
{
	/* Extract (PITCH, YAW, ROLL) so RM_DrawEntity_ rotation Rz(yaw) * Ry(pitch) * Rx(-roll) has columns (col0, col1, col2).
	 * With col0 = beam_right (nearly horizontal), pitch stays near 0 across all look angles -> zero gimbal lock. */
	const float r2d = (float)(180.0 / M_PI);
	float sp = -col0[2];
	float pitch, yaw, roll;

	if (sp > 1.0f) sp = 1.0f;
	else if (sp < -1.0f) sp = -1.0f;
	pitch = asinf (sp);

	if (fabsf (cosf (pitch)) > 1e-4f)
	{
		yaw = atan2f (col0[1], col0[0]);
		roll = -atan2f (col1[2], col2[2]);
	}
	else
	{
		yaw = atan2f (-col1[0], col1[1]);
		roll = 0.0f;
	}
	out_angles[PITCH] = pitch * r2d;
	out_angles[YAW]   = yaw * r2d;
	out_angles[ROLL]  = roll * r2d;
}

static float CL_FL_Smoothstep (float t)
{
	if (t <= 0.0f) return 0.0f;
	if (t >= 1.0f) return 1.0f;
	return t * t * (3.0f - 2.0f * t);
}

static float CL_FL_RaiseIntensity (float raise)
{
	/* Click on near the bottom of the raise so the beam sweeps visibly up from the floor,
	 * and stay lit while rotating downward on turn-off before clicking off cleanly at pointed-down. */
	return CL_FL_Smoothstep ((raise - 0.05f) / 0.23f);
}

static void CL_FL_ApplyRaisePitch (const vec3_t base_fwd, const vec3_t ref_up, float down_frac,
	vec3_t out_fwd, vec3_t out_right, vec3_t out_up)
{
	vec3_t	fwd, r, u, world_up = { 0.0f, 0.0f, 1.0f };
	float	pitch_rad = down_frac * (62.0f * (float)(M_PI / 180.0));
	float	cp = cosf (pitch_rad);
	float	sp = sinf (pitch_rad);

	VectorCopy (base_fwd, fwd);
	if (VectorNormalize (fwd) < 0.01f)
		VectorSet (fwd, 1.0f, 0.0f, 0.0f);

	CrossProduct (fwd, ref_up, r);
	if (VectorNormalize (r) < 0.01f)
	{
		if (fabsf (fwd[2]) > 0.95f)
			VectorSet (world_up, 1.0f, 0.0f, 0.0f);
		CrossProduct (fwd, world_up, r);
		VectorNormalize (r);
	}
	CrossProduct (r, fwd, u);
	VectorNormalize (u);

	/* Rotate forward downward toward -u around right axis */
	out_fwd[0] = fwd[0] * cp - u[0] * sp;
	out_fwd[1] = fwd[1] * cp - u[1] * sp;
	out_fwd[2] = fwd[2] * cp - u[2] * sp;
	VectorNormalize (out_fwd);

	VectorCopy (r, out_right);
	CrossProduct (out_right, out_fwd, out_up);
	VectorNormalize (out_up);
}

static qboolean CL_GetPlayerEyeByEntnum (const frame_t *frame, int entnum, int exclude_entnum, vec3_t out_eye)
{
	centity_t	*cent;

	if (CL_FL_IsOtherPlayer (frame, entnum, exclude_entnum))
	{
		cent = &cl_entities[entnum];
		VectorCopy (cent->lerp_origin, out_eye);
		out_eye[2] += 22.0f;
		return true;
	}
	if (CL_FL_IsActorNPC (frame, entnum))
	{
		cent = &cl_entities[entnum];
		VectorCopy (cent->lerp_origin, out_eye);
		out_eye[2] += 18.0f;
		return true;
	}
	return false;
}

static void CL_FL_StepBob (float *phase, float *amp, float hspeed, qboolean on_ground,
	float dt, int time_ms, float idle_seed, cl_fl_bob_t *out)
{
	float target_amp = on_ground ? (hspeed / 280.0f) : 0.0f;
	float stride_z, stride_x, breath;

	if (target_amp > 1.0f)
		target_amp = 1.0f;

	if (dt > 0.0f)
	{
		float blend = dt * (on_ground ? 9.0f : 6.0f);
		if (blend > 1.0f)
			blend = 1.0f;
		*amp += (target_amp - *amp) * blend;
		*phase += dt * (4.4f + (*amp) * 5.6f);
		if (*phase > 628.3185f)
			*phase -= 628.3185f;
	}

	/* Synchronized figure-8 stride bounce shared identically by flashlight model, cone, and cookie:
	 * vertical bounce runs at 2x stride frequency (one dip per footstep), lateral sway at 1x. */
	stride_z = sinf ((*phase) * 2.0f + 0.6f) * (*amp);
	stride_x = cosf ((*phase) + 0.6f) * (*amp);
	breath   = sinf ((float)time_ms * 0.0023f + idle_seed);

	out->pos_z     = stride_z * 0.28f + breath * 0.04f;
	out->pos_x     = stride_x * 0.20f;
	out->pitch_rad = stride_z * 0.032f + breath * 0.0025f;
	out->yaw_rad   = stride_x * 0.022f;
}

static void CL_AddViewFlashlight (const player_state_t *ps, float raise,
	const cl_fl_bob_t *bob, float crouch_nudge, float crouch_pitch)
{
	extern int		scr_shot_flags;
	struct model_s	*mod;
	entity_t		fl_ent;
	float			ease, down, raise_drop, raise_back;
	vec3_t			tip_pos, base_fwd, beam_fwd, beam_right, beam_up, neg_fwd;
	const float		grow = 0.44f;
	const float		tip_dist = 14.94f * grow;	/* models/pu_icon/f_light/tris.md2 bezel front is at local Z = -14.94 */

	if (!cl_flashlight_model)
		cl_flashlight_model = Cvar_Get ("cl_flashlight_model", "1", CVAR_ARCHIVE);

	if (!ps || !bob || raise <= 0.001f || (scr_shot_flags & 4) || !cl_flashlight_model->value || cl.attractloop
		|| ps->pmove.pm_type >= PM_DEAD || ps->stats[STAT_HEALTH] <= 0
		|| (ps->pmove.pm_flags & PMF_CHASECAM)
		|| (int)Cvar_VariableValue ("hand") == 2)
	{
		return;
	}

	mod = re.RegisterModel ("models/pu_icon/f_light/tris.md2");
	if (!mod)
		return;

	ease = CL_FL_Smoothstep (raise);
	down = 1.0f - ease;
	raise_drop = -6.8f * down;
	raise_back = -3.4f * down;

	/* Position just the front bezel at ~7-o'clock (right of carried Bagman bags, left of weapon).
	 * In 6DOF VR motion-controller mode, attach the flashlight bezel directly to the tracked off-hand. */
	{
		vec3_t vf, vr, vu, aim_ang, oh_org;
		if (CL_VR_GetOffHandPose (oh_org, NULL, vf, vr, vu))
		{
			VectorCopy (oh_org, tip_pos);
			VectorMA (tip_pos, 1.6f + raise_back, vf, tip_pos);
			VectorMA (tip_pos, raise_drop * 0.4f, vu, tip_pos);

			VectorCopy (vf, base_fwd);
			CL_FL_ApplyRaisePitch (base_fwd, vu, down, beam_fwd, beam_right, beam_up);
			VectorNegate (beam_fwd, neg_fwd);
		}
		else
		{
			if (CL_VR_UsesWorldCrosshair () && CL_VR_GetAimPose (NULL, aim_ang))
			{
				AngleVectors (aim_ang, vf, vr, vu);
			}
			else
			{
				VectorCopy (cl.v_forward, vf);
				VectorCopy (cl.v_right, vr);
				VectorCopy (cl.v_up, vu);
			}

			VectorCopy (cl.refdef.vieworg, tip_pos);
			VectorMA (tip_pos, 14.5f + raise_back, vf, tip_pos);
			VectorMA (tip_pos, -3.7f + bob->pos_x, vr, tip_pos);
			VectorMA (tip_pos, -8.1f + raise_drop + crouch_nudge + bob->pos_z, vu, tip_pos);

			/* Aim barrel gently inward & slightly up toward the crosshair, synced to stride pitch/yaw & crouch lag */
			VectorCopy (vf, base_fwd);
			VectorMA (base_fwd, 0.14f + bob->yaw_rad, vr, base_fwd);
			VectorMA (base_fwd, 0.16f + bob->pitch_rad + crouch_pitch, vu, base_fwd);
			CL_FL_ApplyRaisePitch (base_fwd, vu, down, beam_fwd, beam_right, beam_up);
			VectorNegate (beam_fwd, neg_fwd);
		}
	}

	memset (&fl_ent, 0, sizeof(fl_ent));
	fl_ent.model = mod;
	fl_ent.flags = RF_WEAPONMODEL | RF_DEPTHHACK | RF_MINLIGHT;
	fl_ent.renderfx2 = RF2_SCALE_NO_ZOFF | RF2_NOSHADOW;
	fl_ent.scale = grow - 1.0f;
	fl_ent.frame = 0;
	fl_ent.oldframe = 0;
	fl_ent.backlerp = 0.0f;
	VectorMA (tip_pos, -tip_dist, beam_fwd, fl_ent.origin);
	VectorCopy (fl_ent.origin, fl_ent.oldorigin);
	CL_FL_BasisToEntityAngles (beam_right, beam_up, neg_fwd, fl_ent.angles);

	V_AddEntity (&fl_ent);
}

void CL_AddSmoothFlashlights (const frame_t *frame)
{
	const player_state_t *ps = &cl.frame.playerstate;
	const player_state_t *ops;
	const frame_t *oldframe;
	qboolean local_alive;
	qboolean local_on = false;
	vec3_t player_org, aim_fwd, live_hit;
	qboolean have_live_hit = false;
	float dt, interp_viewz, crouch_delta_z = 0.0f;
	int raw_dt_ms = 0, stall_shift_ms = 0;
	qboolean paused_now = (cl_paused && cl_paused->value != 0.0f) ? true : false;
	int i, s;

	if (!cl_flashlight_smooth)
		cl_flashlight_smooth = Cvar_Get ("cl_flashlight_smooth", "1", CVAR_ARCHIVE);

	dt = cls.frametime;
	if (dt < 0.0005f)
		dt = 0.0005f;
	else if (dt > 0.1f)
		dt = 0.1f;

	/* Compensate wall-clock flashlight timers across pauses, synchronous screenshot encodes
	 * (F9-F12), and one-frame hitches BEFORE checking fl_local_active_until / recent_on. */
	if (fl_view_last_rt > 0 && cls.realtime >= fl_view_last_rt)
	{
		raw_dt_ms = cls.realtime - fl_view_last_rt;
		stall_shift_ms = CL_FL_ComputeStallShift (raw_dt_ms, fl_pending_stall_ms,
			paused_now ? 1 : 0, fl_was_paused ? 1 : 0, fl_local_missed);
		if (raw_dt_ms > 0 && fl_pending_stall_ms > 0)
		{
			fl_pending_stall_ms -= stall_shift_ms;
			if (fl_pending_stall_ms < 0)
				fl_pending_stall_ms = 0;
		}
		if (stall_shift_ms > 0)
		{
			if (fl_local_active_until > 0)
				fl_local_active_until += stall_shift_ms;
			if (fl_local_last_seen_ms > 0)
				fl_local_last_seen_ms += stall_shift_ms;
			if (fl_local_cmd_on_ms > 0)
				fl_local_cmd_on_ms += stall_shift_ms;
			if (fl_local_cmd_off_ms > 0)
				fl_local_cmd_off_ms += stall_shift_ms;
			if (fl_map_load_rt > 0)
				fl_map_load_rt += stall_shift_ms;
			if (fl_sky_grace_until > 0)
				fl_sky_grace_until += stall_shift_ms;
			for (i = 0; i < fl_pose_count; i++)
				fl_pose_hist[i].time_ms += stall_shift_ms;
			if (fl_pose_last_ms > 0)
				fl_pose_last_ms += stall_shift_ms;
			for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
			{
				if (fl_ext_slots[i].active)
					fl_ext_slots[i].last_seen_ms += stall_shift_ms;
			}
		}
	}
	fl_was_paused = paused_now;

	oldframe = &cl.frames[(cl.frame.serverframe - 1) & CL_UpdateMask ()];
	if (oldframe->serverframe != cl.frame.serverframe - 1 || !oldframe->valid)
		oldframe = &cl.frame;
	ops = &oldframe->playerstate;
	{
		qboolean fl_teleported = false;
		if (abs (oldframe->kpx_pm_origin[0] - cl.frame.kpx_pm_origin[0]) > 256 * 8
			|| abs (oldframe->kpx_pm_origin[1] - cl.frame.kpx_pm_origin[1]) > 256 * 8
			|| abs (oldframe->kpx_pm_origin[2] - cl.frame.kpx_pm_origin[2]) > 256 * 8
			|| ps->stats[STAT_SWITCH_CAMERA])
		{
			ops = ps;
			fl_smooth_viewz_valid = false;
			fl_teleported = true;
		}
		interp_viewz = ops->viewoffset[2] + cl_lerp_move * (ps->viewoffset[2] - ops->viewoffset[2]);
		interp_viewz += CL_PredCrouchOffsetZ (ps, ops, cl_lerp_move, fl_teleported);
	}

	{
		qboolean is_eyecam_ps = (!cl.attractloop
			&& ps->pmove.pm_type == PM_FREEZE
			&& (ps->pmove.pm_flags & PMF_NO_PREDICTION)
			&& !(ps->pmove.pm_flags & PMF_CHASECAM)
			&& ps->stats[STAT_HEALTH] > 0
			&& ps->pmove.pm_time >= 1 && ps->pmove.pm_time <= CL_FL_ActiveMaxClients ()
			&& ps->pmove.pm_time != cl.playernum + 1
			&& (ps->viewoffset[2] > 1.0f || ps->gunindex != 0)) ? true : false;
		local_alive = (!cl.attractloop && ps->stats[STAT_HEALTH] > 0
			&& (ps->pmove.pm_type < PM_DEAD || is_eyecam_ps)) ? true : false;
	}
	if (local_alive)
	{
		if (!fl_local_was_alive)
		{
			/* Fresh respawn / transition from spectator or dead: clear stale legacy toggle timers */
			fl_sky_grace_until = 0;
			fl_local_missed = 0;
			if (!fl_local_auth_known)
			{
				fl_local_active_until = 0;
				fl_local_last_seen_ms = 0;
				fl_local_cmd_on_ms = -10000;
				fl_local_cmd_off_ms = -10000;
			}
			fl_local_was_alive = true;
		}
		if (!fl_smooth_viewz_valid || fabsf (interp_viewz - fl_smooth_viewz) > 48.0f)
		{
			fl_smooth_viewz = interp_viewz;
			fl_smooth_viewz_valid = true;
		}
		else
		{
			/* Smoothly glide crouch/stand viewheight transitions instead of snapping on 1 tick */
			float k = 1.0f - expf (-dt / 0.065f);
			fl_smooth_viewz += (interp_viewz - fl_smooth_viewz) * k;
		}
		crouch_delta_z = fl_smooth_viewz - interp_viewz;

		CL_GetLocalFlashlightPose (player_org, aim_fwd);
		if (cls.realtime - fl_pose_last_ms >= 15 || cls.realtime < fl_pose_last_ms)
		{
			fl_pose_hist[fl_pose_head].time_ms = cls.realtime;
			VectorCopy (player_org, fl_pose_hist[fl_pose_head].origin);
			VectorCopy (aim_fwd, fl_pose_hist[fl_pose_head].forward);
			fl_pose_head = (fl_pose_head + 1) % FL_HIST_MAX;
			if (fl_pose_count < FL_HIST_MAX)
				fl_pose_count++;
			fl_pose_last_ms = cls.realtime;
		}
	}
	else
	{
		fl_local_active_until = 0;
		fl_local_last_seen_ms = 0;
		fl_local_missed = 0;
		/* Keep fl_local_auth_on intact: edge-triggered reliable vrfl 1 can arrive 1 tick
		 * ahead of an unreliable svc_frame carrying STAT_HEALTH > 0 on respawn/eyecam. */
		fl_sky_grace_until = 0;
		fl_local_cmd_on_ms = -10000;
		fl_local_cmd_off_ms = -10000;
		fl_local_was_alive = false;
		fl_smooth_viewz_valid = false;
	}

	if (!CL_FlashlightOverrideActive ())
	{
		fl_view_raise = 0.0f;
		if (re.SetFlashlights)
			re.SetFlashlights (NULL, 0);
		return;
	}

	{
		int viewed_entnum = cl.playernum + 1;
		qboolean is_eyecam = false;
		vec3_t eye_org;

		VectorCopy (player_org, eye_org);
		eye_org[2] += interp_viewz;

		/* Detect 1P CHASE_EYECAM / EYECAM_CHASE (distinct from 3P CHASE_LOCKED / CHASE_FREE).
		 * In 1P eyecam, the chased target's entity slot (pm_time) is the local 1P owner so we
		 * claim their spot as 1P, avoid double-rendering a 3P cone, and ignore their bbox in traces. */
		if (local_alive
			&& ps->pmove.pm_type == PM_FREEZE
			&& (ps->pmove.pm_flags & PMF_NO_PREDICTION)
			&& !(ps->pmove.pm_flags & PMF_CHASECAM)
			&& (ps->viewoffset[2] > 1.0f || ps->gunindex != 0)
			&& ps->pmove.pm_time >= 1 && ps->pmove.pm_time <= CL_FL_ActiveMaxClients ()
			&& ps->pmove.pm_time != cl.playernum + 1)
		{
			int targ_num = ps->pmove.pm_time;
			centity_t *tcent = &cl_entities[targ_num];
			qboolean tcent_in_frame = (tcent->serverframe == frame->serverframe);
			if ((fl_local_auth_known && fl_local_auth_on)
				|| (!fl_local_auth_known && (!tcent_in_frame || VectorDistance (player_org, tcent->lerp_origin) < 64.0f)))
			{
				is_eyecam = true;
				viewed_entnum = targ_num;
			}
		}

		/* Clear any stale 3P external tracker owned by the 1P eyecam target so it never overlaps */
		if (is_eyecam)
		{
			for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
			{
				if (fl_ext_slots[i].active && fl_ext_slots[i].owner_entnum == viewed_entnum)
					fl_ext_slots[i].active = false;
			}
		}

	/* Process newly arrived snapshot flashlight spots once per serverframe */
	if (frame->serverframe != fl_last_processed_sframe)
	{
		int local_idx = -1;
		float local_best_dist = 1e9f;
		qboolean claimed[FL_MAX_EXT_SLOTS];
		qboolean spot_is_local[FL_MAX_SPOTS];
		int spot_count = (fl_snap_sframe == frame->serverframe) ? fl_snap_count : 0;
		vec3_t eye_hit;
		qboolean have_eye_hit = false;
		qboolean waist_cull_likely = false;
		qboolean eye_cull_likely = false;

		memset (claimed, 0, sizeof(claimed));
		memset (spot_is_local, 0, sizeof(spot_is_local));

		if (local_alive && (spot_count > 0 || fl_local_active_until >= cls.realtime))
		{
			/* Trace BOTH waist origin (matching legacy servers' Think_FlashLight from ent->s.origin)
			 * AND eye origin (matching updated KPX eye-height Think_FlashLight + 1P sightline),
			 * even when spot_count == 0 so PHS/sky/alpha/far culling never triggers false drops. */
			CL_TraceFlashlight (player_org, aim_fwd, viewed_entnum, live_hit, &waist_cull_likely);
			have_live_hit = true;
			CL_TraceFlashlight (eye_org, aim_fwd, viewed_entnum, eye_hit, &eye_cull_likely);
			have_eye_hit = true;
		}

		if (local_alive && spot_count > 0)
		{
			qboolean recent_on = (cls.realtime >= fl_local_cmd_on_ms && cls.realtime - fl_local_cmd_on_ms <= 2500);
			qboolean recent_off = (cls.realtime >= fl_local_cmd_off_ms && cls.realtime - fl_local_cmd_off_ms <= 900);
			qboolean in_sky_grace = (fl_sky_grace_until > 0 && cls.realtime <= fl_sky_grace_until);
			int auth_on = (fl_local_auth_known && fl_local_auth_on) ? 1 : 0;
			int was_on = (fl_local_active_until >= cls.realtime || auth_on) ? 1 : 0;
			int unowned_fallback_idx = -1;
			float unowned_fallback_dist = 1e9f;

			/* Pass 1: Deterministic owner-tagged spots from KPX servers (zero guesswork). */
			for (s = 0; s < spot_count; s++)
			{
				if (fl_snap_owners[s] == viewed_entnum)
				{
					spot_is_local[s] = true;
					if (!(fl_local_auth_known && !fl_local_auth_on))
					{
						local_idx = s;
						local_best_dist = 0.0f;
					}
				}
			}

			/* Pass 2: Hardened heuristic matching strictly for untagged legacy/3rd-party spots (owner == 0). */
			if (local_idx < 0 && !(fl_local_auth_known && !fl_local_auth_on))
			{
				for (s = 0; s < spot_count; s++)
				{
					float other_d;
					float along_waist = 0.0f, along_eye = 0.0f;
					float waist_ray_d, eye_ray_d, best_ray_d;
					float waist_hit_d, eye_hit_d, best_hit_d;
					float self_score;
					qboolean matched_hist;

					if (fl_snap_owners[s] > 0)
						continue;	/* Explicitly owned by another player/NPC; never claim as local! */

					other_d = CL_BestOtherPlayerRayDist (frame, fl_snap_spots[s], viewed_entnum);
					waist_ray_d = CL_FL_RayPointDist (player_org, aim_fwd, fl_snap_spots[s], &along_waist);
					eye_ray_d = CL_FL_RayPointDist (eye_org, aim_fwd, fl_snap_spots[s], &along_eye);
					best_ray_d = (eye_ray_d < waist_ray_d) ? eye_ray_d : waist_ray_d;
					waist_hit_d = VectorDistance (fl_snap_spots[s], live_hit);
					eye_hit_d = VectorDistance (fl_snap_spots[s], eye_hit);
					best_hit_d = (eye_hit_d < waist_hit_d) ? eye_hit_d : waist_hit_d;
					self_score = (best_hit_d < best_ray_d) ? best_hit_d : best_ray_d;

					/* Never passively hijack another player's/NPC's beam when our light is OFF.
					 * Allow passive claim ONLY during initial map/save load (2.5 s), 1P eyecam,
					 * or bounded sky-aim recovery grace (3 s after aiming up into sky). */
					if (!was_on && !recent_on)
					{
						if (ps->pmove.pm_type == PM_FREEZE && !is_eyecam)
							continue;
						if (!is_eyecam && !in_sky_grace && cls.realtime - fl_map_load_rt > 2500)
							continue;
						if (other_d < 72.0f)
							continue;
						if (best_hit_d > 36.0f
							&& !(along_waist >= 0.0f && waist_ray_d <= 24.0f)
							&& !(along_eye >= 0.0f && eye_ray_d <= 24.0f))
							continue;
					}
					if (recent_off && other_d < 72.0f)
						continue;

					matched_hist = CL_FL_MatchLocalSpot (fl_pose_hist, fl_pose_count, cls.realtime, 480,
						live_hit, 1, fl_snap_spots[s], other_d, was_on) ? true : false;
					if (!matched_hist && have_eye_hit)
					{
						/* Also accept eye-hit match (covers waist-crate vs eye-sightline mismatch on legacy servers) */
						if (eye_hit_d <= 96.0f || (along_eye >= -24.0f && eye_ray_d <= (was_on ? 88.0f : 48.0f)))
						{
							if (was_on || !(other_d < 1e8f && other_d + 20.0f < self_score))
								matched_hist = true;
						}
					}

					if (matched_hist)
					{
						if (best_hit_d < local_best_dist)
						{
							local_best_dist = best_hit_d;
							local_idx = s;
						}
					}
					else if ((was_on || auth_on) && !recent_off)
					{
						/* Relative ownership test: another player only outranks our active beam if they
						 * are strictly much closer than BOTH our waist and eye rays (stops sympathetic drops
						 * when another player merely aims within 96u of our beam!). */
						qboolean clearly_other = (!auth_on && other_d < 48.0f && other_d + 24.0f < self_score)
							|| (auth_on && spot_count > 1 && other_d < 36.0f && other_d + 48.0f < self_score);
						if (!clearly_other && best_hit_d < unowned_fallback_dist)
						{
							unowned_fallback_dist = best_hit_d;
							unowned_fallback_idx = s;
						}
					}
				}
				if (local_idx < 0 && unowned_fallback_idx >= 0)
					local_idx = unowned_fallback_idx;
			}

			if (local_idx >= 0)
				spot_is_local[local_idx] = true;

			/* On unpatched Crash servers that spawn 10-14 untagged EF_FLASHLIGHT edicts per player,
			 * exclude ALL duplicate untagged self-spots near our active beam so they never spill into
			 * fl_ext_slots[] as ghost external flashlights even when vrfl is ON! */
			if (local_idx >= 0 || auth_on)
			{
				for (s = 0; s < spot_count; s++)
				{
					float other_d, along_w = 0.0f, along_e = 0.0f;
					float w_ray_d, e_ray_d, w_hit_d, e_hit_d, best_hit_d, best_ray_d, self_score;
					if (spot_is_local[s] || fl_snap_owners[s] > 0)
						continue;
					w_ray_d = CL_FL_RayPointDist (player_org, aim_fwd, fl_snap_spots[s], &along_w);
					e_ray_d = CL_FL_RayPointDist (eye_org, aim_fwd, fl_snap_spots[s], &along_e);
					w_hit_d = VectorDistance (fl_snap_spots[s], live_hit);
					e_hit_d = VectorDistance (fl_snap_spots[s], eye_hit);
					best_hit_d = (e_hit_d < w_hit_d) ? e_hit_d : w_hit_d;
					best_ray_d = (e_ray_d < w_ray_d) ? e_ray_d : w_ray_d;
					self_score = (best_hit_d < best_ray_d) ? best_hit_d : best_ray_d;
					if (best_hit_d <= 36.0f
						|| (along_w >= 0.0f && w_ray_d <= 22.0f)
						|| (along_e >= 0.0f && e_ray_d <= 22.0f))
					{
						other_d = CL_BestOtherPlayerRayDist (frame, fl_snap_spots[s], viewed_entnum);
						if (!(other_d < 36.0f && other_d + 24.0f < self_score))
							spot_is_local[s] = true;
					}
				}
			}
		}

		if (local_idx >= 0)
		{
			fl_local_active_until = cls.realtime + 2500;
			fl_local_last_seen_ms = cls.realtime;
			fl_local_missed = 0;
			fl_sky_grace_until = 0;
		}
		else if (fl_local_auth_known && fl_local_auth_on && local_alive)
		{
			fl_local_active_until = cls.realtime + 2500;
			fl_local_last_seen_ms = cls.realtime;
			fl_local_missed = 0;
			fl_sky_grace_until = 0;
		}
		else if (fl_local_active_until >= cls.realtime)
		{
			/* Rate-independent slack on servers without vrfl sync (identical across 10 Hz .. 40+ Hz):
			 * fast drop (~120-200 ms) on explicit local off toggle; hold indefinitely when aiming at
			 * sky, alpha/grates, far PHS/unconnected areas, or upward; only drop without recent_off
			 * if staring at a close solid wall in our own area with no server spot for 1.8 s. */
			qboolean recent_off_now = (cls.realtime >= fl_local_cmd_off_ms && cls.realtime - fl_local_cmd_off_ms <= 900);
			qboolean cull_likely = (aim_fwd[2] > 0.20f || waist_cull_likely || eye_cull_likely
				|| (have_live_hit && VectorDistance (player_org, live_hit) > 768.0f)) ? true : false;
			int unseen_ms = (fl_local_last_seen_ms > 0 && cls.realtime >= fl_local_last_seen_ms)
				? (cls.realtime - fl_local_last_seen_ms) : 0;

			if (!recent_off_now && cull_likely)
			{
				fl_local_active_until = cls.realtime + 2500;
				fl_local_last_seen_ms = cls.realtime;
				fl_local_missed = 0;
			}
			else
			{
				fl_local_missed++;
				if (CL_FL_ShouldDropLocal (fl_local_missed, unseen_ms, recent_off_now ? 1 : 0, 0))
				{
					fl_local_active_until = 0;
					fl_local_last_seen_ms = 0;
					if (!recent_off_now)
						fl_sky_grace_until = cls.realtime + 15000;
				}
				else if (!recent_off_now)
				{
					fl_local_active_until = cls.realtime + 2500;
				}
			}
		}

		/* Associate non-local spots with external smoothed trackers */
		for (s = 0; s < spot_count; s++)
		{
			int best_slot = -1;
			float best_d = 384.0f;
			int free_slot = -1;
			int spot_owner = fl_snap_owners[s];

			if (spot_is_local[s])
				continue;

			/* Prefer exact owner-tag match first so crossing teammates never swap beam slots. */
			if (spot_owner > 0)
			{
				for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
				{
					if (fl_ext_slots[i].active && !claimed[i] && fl_ext_slots[i].owner_entnum == spot_owner)
					{
						best_slot = i;
						break;
					}
				}
			}

			if (best_slot < 0)
			{
				for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
				{
					if (!fl_ext_slots[i].active)
					{
						if (free_slot < 0)
							free_slot = i;
						continue;
					}
					if (claimed[i])
						continue;
					/* Do not let an untagged or differently-tagged spot steal a deterministically tagged slot */
					if (fl_ext_slots[i].owner_tagged && spot_owner != fl_ext_slots[i].owner_entnum)
						continue;
					{
						float d = VectorDistance (fl_ext_slots[i].target_pos, fl_snap_spots[s]);
						if (d < best_d)
						{
							best_d = d;
							best_slot = i;
						}
					}
				}
			}

			if (best_slot >= 0)
			{
				VectorCopy (fl_snap_spots[s], fl_ext_slots[best_slot].target_pos);
				if (spot_owner > 0)
				{
					if (fl_ext_slots[best_slot].owner_entnum != spot_owner)
						fl_ext_slots[best_slot].have_owner_org = false;
					fl_ext_slots[best_slot].owner_entnum = spot_owner;
					fl_ext_slots[best_slot].owner_tagged = true;
				}
				fl_ext_slots[best_slot].on = true;
				fl_ext_slots[best_slot].missed = 0;
				fl_ext_slots[best_slot].last_seen_ms = cls.realtime;
				claimed[best_slot] = true;
			}
			else if (free_slot >= 0)
			{
				memset (&fl_ext_slots[free_slot], 0, sizeof(fl_ext_slots[free_slot]));
				fl_ext_slots[free_slot].active = true;
				fl_ext_slots[free_slot].on = true;
				fl_ext_slots[free_slot].missed = 0;
				fl_ext_slots[free_slot].raise = 0.0f;
				if (spot_owner > 0)
				{
					fl_ext_slots[free_slot].owner_entnum = spot_owner;
					fl_ext_slots[free_slot].owner_tagged = true;
				}
				VectorCopy (fl_snap_spots[s], fl_ext_slots[free_slot].target_pos);
				VectorCopy (fl_snap_spots[s], fl_ext_slots[free_slot].smooth_pos);
				fl_ext_slots[free_slot].last_seen_ms = cls.realtime;
				claimed[free_slot] = true;
			}
		}

		for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
		{
			if (fl_ext_slots[i].active && fl_ext_slots[i].on && !claimed[i])
			{
				int ext_unseen = (cls.realtime >= fl_ext_slots[i].last_seen_ms)
					? (cls.realtime - fl_ext_slots[i].last_seen_ms) : 0;
				fl_ext_slots[i].missed++;
				if (CL_FL_ShouldDropExternal (fl_ext_slots[i].missed, ext_unseen))
					fl_ext_slots[i].on = false;
			}
		}

		fl_last_processed_sframe = frame->serverframe;
	}

	/* Build Doom 3-style projected shadow-mapped flashlights (falls back cleanly to smooth dlights when unavailable) */
	{
		rflashlight_t	proj_lights[KP_MAX_FLASHLIGHTS];
		int				proj_count = 0;
		qboolean		ext_projected[FL_MAX_EXT_SLOTS];
		int				projected_ok = 0;
		float			anim_dt;
		int				dt_ms;
		vec3_t			local_pitched_fwd;
		qboolean		have_local_pitched = false;
		float			local_lit = 0.0f;
		cl_fl_bob_t		local_bob;
		float			crouch_nudge, crouch_pitch;

		memset (ext_projected, 0, sizeof(ext_projected));
		memset (&local_bob, 0, sizeof(local_bob));

		if (fl_view_last_rt == 0 || cl_paused->value)
			dt_ms = (int)(dt * 1000.0f);
		else
			dt_ms = cls.realtime - fl_view_last_rt;
		fl_view_last_rt = cls.realtime;
		if (dt_ms < 0) dt_ms = 0;
		if (dt_ms > 50) dt_ms = 50;
		anim_dt = cl_paused->value ? 0.0f : (dt_ms * 0.001f);

		/* Step shared local stride bounce + crouch lag once per frame for model, cone, and cookie */
		crouch_nudge = crouch_delta_z * 0.12f;
		if (crouch_nudge > 1.5f) crouch_nudge = 1.5f;
		else if (crouch_nudge < -1.5f) crouch_nudge = -1.5f;
		crouch_pitch = crouch_delta_z * 0.003f;
		if (crouch_pitch > 0.055f) crouch_pitch = 0.055f;
		else if (crouch_pitch < -0.055f) crouch_pitch = -0.055f;

		if (local_alive)
		{
			float vx = (float)cl.frame.kpx_pm_velocity[0] * 0.125f;
			float vy = (float)cl.frame.kpx_pm_velocity[1] * 0.125f;
			float vz = (float)cl.frame.kpx_pm_velocity[2] * 0.125f;
			qboolean on_ground;
			if (vx == 0.0f && vy == 0.0f && vz == 0.0f)
			{
				vx = (float)ps->pmove.velocity[0] * 0.125f;
				vy = (float)ps->pmove.velocity[1] * 0.125f;
				vz = (float)ps->pmove.velocity[2] * 0.125f;
			}
			on_ground = ((ps->pmove.pm_flags & PMF_ON_GROUND) || fabsf (vz) < 24.0f) ? true : false;
			CL_FL_StepBob (&fl_view_bob_phase, &fl_view_bob_amp, sqrtf (vx * vx + vy * vy),
				on_ground, anim_dt, cl.time, 1.1f, &local_bob);
		}
		else
		{
			fl_view_bob_amp = 0.0f;
		}

		/* Step local flashlight raise/lower animation (0.0 = off/pointed down .. 1.0 = raised/aimed) */
		local_on = (local_alive && fl_local_active_until >= cls.realtime) ? true : false;
		if (!local_alive)
		{
			fl_view_raise = 0.0f;
		}
		else if (local_on)
		{
			if (anim_dt > 0.0f)
			{
				fl_view_raise += anim_dt / 0.28f;
				if (fl_view_raise > 1.0f)
					fl_view_raise = 1.0f;
			}
		}
		else if (fl_view_raise > 0.0f)
		{
			if (anim_dt > 0.0f)
			{
				fl_view_raise -= anim_dt / 0.25f;
				if (fl_view_raise < 0.0f)
					fl_view_raise = 0.0f;
			}
		}

		/* Slot 0: Local player's flashlight at full render FPS, sharing the exact same 3D frustum apex
		 * between the 7-o'clock bezel model, the projected cookie, and the 1st-person volumetric cone */
		local_lit = CL_FL_RaiseIntensity (fl_view_raise);
		if (local_alive && fl_view_raise > 0.005f && local_lit > 0.005f)
		{
			rflashlight_t *L = &proj_lights[proj_count++];
			vec3_t view_fwd, view_right, view_up, eye, bezel_tip, aim_end, aim_pt, base_fwd;
			qboolean in_chase = (ps->pmove.pm_flags & PMF_CHASECAM) ? true : false;
			qboolean left_handed = ((int)Cvar_VariableValue ("hand") == 1) ? true : false;
			float side_sign = left_handed ? 1.0f : -1.0f;
			float ease = CL_FL_Smoothstep (fl_view_raise);
			float down = 1.0f - ease;
			float raise_drop = (in_chase ? -6.0f : -6.8f) * down;
			float raise_back = (in_chase ? -2.5f : -3.4f) * down;
			float fov_ratio = 1.0f;
			float aim_dist;
			unsigned int raise_q;

			qboolean vr_offhand_fl = false;

			memset (L, 0, sizeof(*L));
			if (!in_chase)
			{
				vec3_t oh_org;
				if (CL_VR_GetOffHandPose (oh_org, NULL, view_fwd, view_right, view_up))
				{
					vr_offhand_fl = true;
					VectorCopy (cl.refdef.vieworg, eye);
					VectorCopy (oh_org, bezel_tip);
					VectorMA (bezel_tip, 1.6f + raise_back, view_fwd, bezel_tip);
					VectorMA (bezel_tip, raise_drop * 0.4f, view_up, bezel_tip);
				}
				else
				{
					vec3_t fl_aim_ang;
					if (CL_VR_UsesWorldCrosshair () && CL_VR_GetAimPose (NULL, fl_aim_ang))
					{
						AngleVectors (fl_aim_ang, view_fwd, view_right, view_up);
					}
					else
					{
						VectorCopy (cl.v_forward, view_fwd);
						VectorCopy (cl.v_right, view_right);
						VectorCopy (cl.v_up, view_up);
					}
					VectorCopy (cl.refdef.vieworg, eye);
					if (cl.refdef.gun_fov_y > 10.0f && cl.refdef.fov_y > 10.0f)
						fov_ratio = tanf (cl.refdef.fov_y * (float)(M_PI / 360.0))
							/ tanf (cl.refdef.gun_fov_y * (float)(M_PI / 360.0));
				}
			}
			else
			{
				AngleVectors (cl.refdef.viewangles, view_fwd, view_right, view_up);
				VectorCopy (player_org, eye);
				eye[0] += ops->viewoffset[0] + cl_lerp_move * (ps->viewoffset[0] - ops->viewoffset[0]);
				eye[1] += ops->viewoffset[1] + cl_lerp_move * (ps->viewoffset[1] - ops->viewoffset[1]);
				eye[2] += fl_smooth_viewz;
			}

			/* Exact world-space position matching the screen-projected 7-o'clock flashlight bezel lens
			 * (including identical stride bounce & crouch lag so model, cone, and cookie move as one) */
			if (vr_offhand_fl)
			{
				VectorCopy (view_fwd, base_fwd);
			}
			else
			{
				if (!in_chase)
				{
					VectorMA (eye, (3.7f - local_bob.pos_x) * side_sign * fov_ratio, view_right, bezel_tip);
					VectorMA (bezel_tip, (-8.1f + raise_drop + crouch_nudge + local_bob.pos_z) * fov_ratio, view_up, bezel_tip);
					VectorMA (bezel_tip, 14.5f + raise_back, view_fwd, bezel_tip);
				}
				else
				{
					VectorMA (eye, 5.2f * side_sign + (-side_sign) * local_bob.pos_x * 2.5f, view_right, bezel_tip);
					VectorMA (bezel_tip, -6.0f + raise_drop + local_bob.pos_z * 3.0f, view_up, bezel_tip);
					VectorMA (bezel_tip, 12.0f + raise_back, view_fwd, bezel_tip);
				}

				/* Aim from the bezel lens directly toward the crosshair hit surface, apply synced stride bounce
				 * & crouch pitch lag, then apply raise/lower pitch sweep */
				{
					vec3_t mins = { 0.0f, 0.0f, 0.0f };
					vec3_t maxs = { 0.0f, 0.0f, 0.0f };
					trace_t atr;
					VectorMA (eye, 600.0f, view_fwd, aim_end);
					atr = CM_BoxTrace (eye, aim_end, mins, maxs, 0, MASK_SHOT);
					if (atr.fraction < 1.0f)
						atr.ent = (struct edict_s *)1;
					CL_ClipMoveToEntities (eye, mins, maxs, aim_end, &atr, MASK_SHOT, viewed_entnum);
					aim_dist = atr.fraction * 600.0f;
					if (aim_dist < 40.0f)
						aim_dist = 40.0f;
					else if (aim_dist > 380.0f)
						aim_dist = 380.0f;
				}
				VectorMA (eye, aim_dist, view_fwd, aim_pt);
				VectorSubtract (aim_pt, bezel_tip, base_fwd);
				if (VectorNormalize (base_fwd) < 0.01f)
					VectorCopy (view_fwd, base_fwd);
				VectorMA (base_fwd, (-side_sign) * local_bob.yaw_rad, view_right, base_fwd);
				VectorMA (base_fwd, local_bob.pitch_rad + (in_chase ? 0.0f : crouch_pitch), view_up, base_fwd);
				if (VectorNormalize (base_fwd) < 0.01f)
					VectorCopy (view_fwd, base_fwd);
			}

			CL_FL_ApplyRaisePitch (base_fwd, view_up, down, L->forward, L->right, L->up);
			VectorCopy (L->forward, local_pitched_fwd);
			have_local_pitched = true;

			/* Place the frustum apex behind the bezel lens by d_apex = r_lens / (tan(fov/2) * 0.90)
			 * so the projected cookie AND the volumetric cone share the exact same 3D cone surface! */
			if (!in_chase)
			{
				float fl_fov = Cvar_VariableValue ("r_flashlight_fov");
				float tan_edge, d_apex;
				if (fl_fov < 20.0f) fl_fov = 60.0f;
				else if (fl_fov > 115.0f) fl_fov = 115.0f;
				tan_edge = tanf (fl_fov * (float)(M_PI / 360.0)) * 0.90f;
				d_apex = (tan_edge > 0.05f) ? ((1.55f * fov_ratio) / tan_edge) : 2.98f;
				VectorMA (bezel_tip, -d_apex, L->forward, L->origin);
			}
			else
			{
				VectorCopy (bezel_tip, L->origin);
			}
			/* Clamp apex against solid world geometry (and enemies/NPCs in 6DOF VR hand mode)
			 * so pressing up against a wall or an enemy's chest never pushes the light behind them */
			{
				vec3_t mins = { -2.0f, -2.0f, -2.0f };
				vec3_t maxs = {  2.0f,  2.0f,  2.0f };
				trace_t tr = CM_BoxTrace (eye, L->origin, mins, maxs, 0, MASK_SOLID);
				if (vr_offhand_fl)
				{
					if (tr.fraction < 1.0f)
						tr.ent = (struct edict_s *)1;
					CL_ClipMoveToEntities (eye, mins, maxs, L->origin, &tr, MASK_SHOT, viewed_entnum);
				}
				if (tr.fraction < 1.0f)
					VectorCopy (tr.endpos, L->origin);
			}

			VectorSet (L->color, 1.0f * local_lit, 0.96f * local_lit, 0.90f * local_lit);
			L->range = 0.0f;	/* use renderer cvar default */
			L->fov_deg = 0.0f;
			L->owner_entnum = viewed_entnum;
			raise_q = (unsigned int)(fl_view_raise * 255.0f + 0.5f);
			if (raise_q < 1u) raise_q = 1u;
			else if (raise_q > 255u) raise_q = 255u;
			L->flags = RFL_LOCAL | (int)(raise_q << RFL_RAISE_SHIFT);
			if (!in_chase)
			{
				L->flags |= RFL_FIRSTPERSON;
				if (left_handed)
					L->flags |= RFL_LEFTHAND;
				if (vr_offhand_fl)
					L->flags |= RFL_VR_HAND;
			}
		}

		/* Render the 1st-person 7-o'clock flashlight front model (synced to exact fl_view_raise & local_bob) */
		CL_AddViewFlashlight (ps, fl_view_raise, &local_bob, crouch_nudge, crouch_pitch);

		/* Step external flashlight trackers with smooth raise/lower and attach projected cones to owning players */
		for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
		{
			int owner_ent = 0;
			vec3_t owner_eye;
			float ray_d;
			float ext_lit, ext_ease, ext_down;

			if (!fl_ext_slots[i].active)
				continue;
			if (fl_ext_slots[i].on)
			{
				if (cls.realtime - fl_ext_slots[i].last_seen_ms > 450 || cls.realtime < fl_ext_slots[i].last_seen_ms - 1000)
					fl_ext_slots[i].on = false;
			}

			if (fl_ext_slots[i].on)
			{
				CL_FL_SmoothStep (fl_ext_slots[i].smooth_pos, fl_ext_slots[i].target_pos, dt, 0.045f, 512.0f);
				if (anim_dt > 0.0f)
				{
					fl_ext_slots[i].raise += anim_dt / 0.28f;
					if (fl_ext_slots[i].raise > 1.0f)
						fl_ext_slots[i].raise = 1.0f;
				}
			}
			else
			{
				if (anim_dt > 0.0f)
				{
					fl_ext_slots[i].raise -= anim_dt / 0.25f;
					if (fl_ext_slots[i].raise <= 0.0f)
					{
						fl_ext_slots[i].raise = 0.0f;
						fl_ext_slots[i].active = false;
						continue;
					}
				}
			}

			ext_lit = CL_FL_RaiseIntensity (fl_ext_slots[i].raise);
			ext_ease = CL_FL_Smoothstep (fl_ext_slots[i].raise);
			ext_down = 1.0f - ext_ease;

			if (proj_count < KP_MAX_FLASHLIGHTS && ext_lit > 0.005f)
			{
				vec3_t base_dir;
				qboolean have_pose = false;

				if (fl_ext_slots[i].on)
				{
					if (fl_ext_slots[i].owner_tagged && fl_ext_slots[i].owner_entnum > 0
						&& CL_GetPlayerEyeByEntnum (frame, fl_ext_slots[i].owner_entnum, viewed_entnum, owner_eye))
					{
						float len;
						owner_ent = fl_ext_slots[i].owner_entnum;
						VectorSubtract (fl_ext_slots[i].smooth_pos, owner_eye, base_dir);
						len = VectorNormalize (base_dir);
						if (len > 12.0f)
						{
							VectorCopy (owner_eye, fl_ext_slots[i].last_owner_eye);
							VectorCopy (base_dir, fl_ext_slots[i].last_dir);
							have_pose = true;
						}
					}
					else if (!fl_ext_slots[i].owner_tagged)
					{
						ray_d = CL_BestOtherPlayerRayInfo (frame, fl_ext_slots[i].smooth_pos, viewed_entnum, &owner_ent, owner_eye);
						if (owner_ent <= 0 || ray_d >= 96.0f)
							ray_d = CL_BestOtherPlayerRayInfo (frame, fl_ext_slots[i].target_pos, viewed_entnum, &owner_ent, owner_eye);
						if (owner_ent > 0 && ray_d < 96.0f)
						{
							float len;
							VectorSubtract (fl_ext_slots[i].smooth_pos, owner_eye, base_dir);
							len = VectorNormalize (base_dir);
							if (len > 12.0f)
							{
								if (fl_ext_slots[i].owner_entnum != owner_ent)
									fl_ext_slots[i].have_owner_org = false;
								fl_ext_slots[i].owner_entnum = owner_ent;
								VectorCopy (owner_eye, fl_ext_slots[i].last_owner_eye);
								VectorCopy (base_dir, fl_ext_slots[i].last_dir);
								have_pose = true;
							}
						}
					}
				}
				else if (fl_ext_slots[i].owner_entnum > 0 && VectorLength (fl_ext_slots[i].last_dir) > 0.1f)
				{
					owner_ent = fl_ext_slots[i].owner_entnum;
					if (CL_GetPlayerEyeByEntnum (frame, owner_ent, viewed_entnum, owner_eye))
						VectorCopy (owner_eye, fl_ext_slots[i].last_owner_eye);
					else
						VectorCopy (fl_ext_slots[i].last_owner_eye, owner_eye);
					VectorCopy (fl_ext_slots[i].last_dir, base_dir);
					have_pose = true;
				}

				if (have_pose)
				{
					rflashlight_t *L = &proj_lights[proj_count];
					vec3_t world_up = { 0.0f, 0.0f, 1.0f };
					vec3_t mins = { -2.0f, -2.0f, -2.0f };
					vec3_t maxs = {  2.0f,  2.0f,  2.0f };
					vec3_t ext_right;
					cl_fl_bob_t ext_bob;
					float ext_hspeed = 0.0f;
					qboolean ext_on_ground = true;
					trace_t tr;

					memset (&ext_bob, 0, sizeof(ext_bob));
					if (owner_ent >= 1 && owner_ent < CL_MAX_EDICTS ())
					{
						centity_t *ocent = &cl_entities[owner_ent];
						if (fl_ext_slots[i].have_owner_org && anim_dt > 0.0005f)
						{
							float dx = ocent->lerp_origin[0] - fl_ext_slots[i].last_owner_org[0];
							float dy = ocent->lerp_origin[1] - fl_ext_slots[i].last_owner_org[1];
							float dz = ocent->lerp_origin[2] - fl_ext_slots[i].last_owner_org[2];
							float d3 = sqrtf (dx * dx + dy * dy + dz * dz);
							if (d3 < 96.0f)
							{
								ext_hspeed = sqrtf (dx * dx + dy * dy) / anim_dt;
								ext_on_ground = (fabsf (dz) / anim_dt < 90.0f) ? true : false;
							}
						}
						VectorCopy (ocent->lerp_origin, fl_ext_slots[i].last_owner_org);
						fl_ext_slots[i].have_owner_org = true;
						CL_FL_StepBob (&fl_ext_slots[i].bob_phase, &fl_ext_slots[i].bob_amp,
							ext_hspeed, ext_on_ground, anim_dt, cl.time, (float)owner_ent * 1.7f, &ext_bob);
					}

					CrossProduct (base_dir, world_up, ext_right);
					if (VectorNormalize (ext_right) > 0.01f)
						VectorMA (base_dir, ext_bob.yaw_rad, ext_right, base_dir);
					VectorMA (base_dir, ext_bob.pitch_rad, world_up, base_dir);
					VectorNormalize (base_dir);

					memset (L, 0, sizeof(*L));
					CL_FL_ApplyRaisePitch (base_dir, world_up, ext_down, L->forward, L->right, L->up);

					VectorMA (owner_eye, 8.0f + ext_bob.pos_x * 2.5f, L->right, L->origin);
					VectorMA (L->origin, 10.0f - 3.0f * ext_down, L->forward, L->origin);
					VectorMA (L->origin, -6.0f * ext_down + ext_bob.pos_z * 3.0f, world_up, L->origin);
					tr = CM_BoxTrace (owner_eye, L->origin, mins, maxs, 0, MASK_SOLID);
					if (tr.fraction < 1.0f)
						VectorCopy (tr.endpos, L->origin);
					VectorSet (L->color, 1.0f * ext_lit, 0.96f * ext_lit, 0.90f * ext_lit);
					L->owner_entnum = owner_ent;
					L->flags = 0;
					proj_count++;
					ext_projected[i] = true;
				}
			}
		}

		if (re.SetFlashlights)
			projected_ok = re.SetFlashlights (proj_lights, proj_count);

		/* Fallback to smooth dlight blobs whenever projected path is off/unavailable, or for out-of-PVS external beams */
		if (local_alive && local_lit > 0.005f && !projected_ok)
		{
			vec3_t fallback_hit;
			CL_TraceFlashlight (eye_org, have_local_pitched ? local_pitched_fwd : aim_fwd, viewed_entnum, fallback_hit, NULL);
			V_AddLight (fallback_hit, 300.0f * local_lit, 0.8f * local_lit, 0.6f * local_lit, 0.6f * local_lit);
			V_AddLight (fallback_hit, 100.0f * local_lit, 1.0f * local_lit, 1.0f * local_lit, 1.0f * local_lit);
		}
		for (i = 0; i < FL_MAX_EXT_SLOTS; i++)
		{
			float ext_lit;
			if (!fl_ext_slots[i].active)
				continue;
			ext_lit = CL_FL_RaiseIntensity (fl_ext_slots[i].raise);
			if (ext_lit <= 0.005f)
				continue;
			if (!projected_ok || !ext_projected[i])
			{
				V_AddLight (fl_ext_slots[i].smooth_pos, 300.0f * ext_lit, 0.8f * ext_lit, 0.6f * ext_lit, 0.6f * ext_lit);
				V_AddLight (fl_ext_slots[i].smooth_pos, 100.0f * ext_lit, 1.0f * ext_lit, 1.0f * ext_lit, 1.0f * ext_lit);
			}
		}
	}
	}
}

void CL_AddPacketEntities (frame_t *frame)
{
	entity_t			ent;
	entity_state_t		*s1;
	float				autorotate;
	int					spin;
	int					i;
	int					pnum;
	centity_t			*cent;
	int					autoanim;
	clientinfo_t		*ci;
	unsigned int		effects, renderfx, renderfx2;
	int					j, pm_type, ramp;
	float				amp, sp, lim, acc, diff, nv, r;
	vec3_t				vel, tmp, f, u, rt, v;
	int pt1;
	int					anim_handle;

	if (!cl_flashlight_smooth)
		cl_flashlight_smooth = Cvar_Get ("cl_flashlight_smooth", "1", CVAR_ARCHIVE);
	if (fl_snap_sframe != frame->serverframe)
	{
		fl_snap_sframe = frame->serverframe;
		fl_snap_count = 0;
	}

	CL_CasingsHideBegin ();

	// bonus items rotate at a fixed rate
	spin = cl.time/10;
	autorotate = anglemod(spin);

	// brush models can auto animate their frames
	autoanim = 2*cl.time/1000;

	memset (&ent, 0, sizeof(ent));

	AngleVectors (cl.refdef.viewangles, view_dir, NULL, NULL);

#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_begin_snapshot ((uint32_t)frame->serverframe, cl.time * 0.001);
#endif

	view_flame_active = 0;		// set below when the local player's entity is in the frame, so view_flame_ent is not stale

	for (pnum = 0 ; pnum<frame->num_entities ; pnum++)
	{
		s1 = &cl_parse_entities[(frame->parse_entities+pnum)&cl_parse_entities_mask];

		cent = &cl_entities[s1->number];

		effects = s1->effects;
		renderfx = s1->renderfx;
		renderfx2 = s1->renderfx2;

		// entities that only parentally locked clients see
		if ((renderfx2 & RF2_ONLY_PARENTAL_LOCKED) && !(cl_parental_lock->value && !cl_parental_override->value))
			continue;

		// the game's own shell, while the view weapon's ejector says `hide model`
		if (ej_hide_active && CL_CasingHidden (s1->modelindex))
			continue;

		// alpha is carried in the effects word (RF2_PASSALPHA)
		if (renderfx2 & RF2_PASSALPHA)
		{
			if (effects)
			{
				pt1 = effects - 1;
				ent.alpha = 1.0 - (float)(pt1) * (1.0/254);
				s1->alpha = ent.alpha;
			}
			else
				ent.alpha = s1->alpha;
			effects = 0;
			s1->effects = 0;
		}
		else
			ent.alpha = 0;

		memset (ent.skinnum_parts, 0, 8);
		ent.has_parts = 0;
		ent.invisible_objects = 0;

		// set frame
		{
			qboolean	auto_frame = true;

			if (effects & EF_ANIM01)
				ent.frame = autoanim & 1;
			else if (effects & EF_ANIM23)
				ent.frame = 2 + (autoanim & 1);
			else if (effects & EF_ANIM_ALL)
				ent.frame = autoanim;
			else if ((EF_ANIM_ALLFAST|EF_ANIM_ALLFAST_NEW) & effects)
				ent.frame = cl.time / 100;
			else
			{
				ent.frame = s1->frame;
				auto_frame = false;
			}

		// quad and pent can do different things on client
		if (effects & EF_PENT)
		{
			effects &= ~EF_PENT;
			effects |= EF_COLOR_SHELL;
			renderfx |= RF_SHELL_RED;
		}

		if (effects & EF_QUAD)
		{
			effects &= ~EF_QUAD;
			effects |= EF_COLOR_SHELL;
			renderfx |= RF_SHELL_BLUE;
		}
// pmm
//======
		ent.oldframe = cent->prev.frame;
		ent.backlerp = 1.0 - cl.lerpfrac;
		if (!auto_frame && cls.frame_msec < 100 && cl_ent_anim_lerp
			&& s1->number >= 0 && s1->number < cl_ent_anim_lerp_cap)
		{
			float now_ms = (float)cl.frame.servertime - (1.0f - cl.lerpfrac) * (float)cls.frame_msec;
			CL_AnimLerp_Eval (&cl_ent_anim_lerp[s1->number], ent.frame, now_ms,
				&ent.oldframe, &ent.backlerp);
		}
		}
		ent.scale = CL_KPX_ResolveScale (s1->number, s1->scale);

		{
			qboolean	ring_used = false;
			vec3_t		ring_ang;

			VectorClear (ring_ang);
			if (renderfx & (RF_FRAMELERP|RF_BEAM))
			{	// step origin discretely, because the frames
				// do the animation properly
				VectorCopy (cent->current.origin, ent.origin);
				VectorCopy (cent->current.old_origin, ent.oldorigin);
			}
			else if (cl_interp_ring && cl_interp_ring->value && CL_KPXClientOptsAllowed ()
				&& CL_EvalEntityHistRing (s1->number, s1->solid, cl_render_time_ms, ent.origin, ring_ang))
			{
				VectorCopy (ent.origin, ent.oldorigin);
				ring_used = true;
			}
			else
			{	// interpolate origin
				for (i=0 ; i<3 ; i++)
				{
					ent.origin[i] = ent.oldorigin[i] = cent->prev.origin[i] + cl_lerp_move * 
						(cent->current.origin[i] - cent->prev.origin[i]);
				}
			}

		ent.model_lighting = s1->model_lighting;

		// only used for black hole model right now, FIXME: do better
		if (renderfx == RF_TRANSLUCENT)
			ent.alpha = 0.70;

		// render effects (fullbright, translucent, etc)
		if ((effects & EF_COLOR_SHELL))
			ent.flags = 0;	// renderfx go on color shell entity
		else
			ent.flags = renderfx;
		/* KPX: wire bits 28..30 carry RF2_CASH_TIER (which alias client-only RF2_KPX_OUTLINE_RED/BLUE);
		 * strip them from the render entity so cash carriers never leak glowing outlines.
		 * Also strip RF2_TRAIL_BEAM/RF2_TRAIL_FLARE (client-only rail trail flags, CL_AddRails).
		 * s1->renderfx2 remains untouched for CL_KPX_ObserveCashCarrier and teammate outline checks below. */
		ent.renderfx2 = (int)(renderfx2 & ~(RF2_CASH_TIER_MASK | RF2_KPX_OUTLINE_RED | RF2_KPX_OUTLINE_BLUE | RF2_KPX_EXACT_INVIS | RF2_TRAIL_BEAM | RF2_TRAIL_FLARE));

		// calculate angles
		if (effects & EF_ROTATE)
		{	// some bonus items auto-rotate
			ent.angles[0] = 0;
			ent.angles[1] = autorotate;
			ent.angles[2] = 0;
		}
		// RAFAEL
		else if (effects & EF_SPINNINGLIGHTS)
		{
			ent.angles[0] = 0;
			spin = cl.time/2;
			ent.angles[1] = anglemod(spin) + s1->angles[1];
			ent.angles[2] = 180;
			{
				vec3_t forward;
				vec3_t start;

				AngleVectors (ent.angles, forward, NULL, NULL);
				VectorMA (ent.origin, 64, forward, start);
				V_AddLight (start, 100, 1, 0, 0);
			}
		}
		else if (effects & EF_FLASHLIGHT)
		{
			if (CL_FlashlightOverrideActive ())
			{
				if (fl_snap_sframe == frame->serverframe)
				{
					int spot_owner = CL_FL_DecodeSpotOwner (s1->frame);
					CL_FL_MergeSpotCluster (fl_snap_spots, fl_snap_owners, &fl_snap_count,
						FL_MAX_SPOTS, s1->origin, spot_owner, 12.0f);
				}
			}
			else
			{
				V_AddLight (ent.origin, 300, 0.8, 0.6, 0.6);
				V_AddLight (ent.origin, 100, 1, 1, 1);
			}
		}
		else if (ring_used)
		{
			VectorCopy (ring_ang, ent.angles);
		}
		else
		{	// interpolate angles
			float	a1, a2;

			for (i=0 ; i<3 ; i++)
			{
				a1 = cent->current.angles[i];
				a2 = cent->prev.angles[i];
				ent.angles[i] = LerpAngle (a2, a1, cl_lerp_move);
			}
		}
		}

		if (s1->solid == 31)
		{
			if (CL_PredMovers_ApplyVisualPose (s1->number, s1->origin, s1->angles, ent.origin, ent.angles))
				VectorCopy (ent.origin, ent.oldorigin);
		}

		if (s1->modelindex == 255)
			CL_KPX_ObserveCashCarrier (s1, ent.origin);

		if (s1->number == cl.playernum+1)
		{
			if (!(s1->renderfx2 & RF2_FLAMETHROWER) && !flame_juncs2[s1->number])
				view_flame_active = 0;
			else
			{
				static entity_t	player_ent;		// ent is this function's local: CL_CalcViewValues reads the pointer later

				view_flame_ent = s1;
				player_ent = ent;
				cl_player_entity_ptr = &player_ent;
				view_flame_active = 1;
			}
			view_lighting = s1->model_lighting;
			view_rf2 = s1->renderfx2;

			pm_type = cl.frame.playerstate.pmove.pm_type;
			if (pm_type == PM_HOVERCAR || pm_type == PM_HOVERCAR_GROUND || pm_type == PM_BIKE)
			{
				// the vehicle wobbles the player model. The view angles and the bike's lean come from the
				// player's own input (the bike turns with the move left / right keys); in a demo they come from
				// the recorded view angles as the view shows them, and the bike leans while they turn
				float		*va = cl.viewangles;
				vec3_t		demo_angles;
				int			lean_left = in_moveleft_down, lean_right = in_moveright_down;

				if (cl.attractloop)
				{
					player_state_t	*ops = CL_OldPlayerState (NULL);

					for (i=0 ; i<3 ; i++)
						demo_angles[i] = LerpAngle (ops->viewangles[i], cl.frame.playerstate.viewangles[i], cl_lerp_move);
					va = demo_angles;
					diff = AngleDiff (va[1], wobble_old_viewangles[1]);
					lean_left = diff > cls.frametime * WOBBLE_TURN_RATE;
					lean_right = diff < -cls.frametime * WOBBLE_TURN_RATE;
				}
				ent.angles[0] = va[0];
				if (pm_type == PM_HOVERCAR_GROUND)
					amp = 3.5;
				else if (pm_type == PM_BIKE)
				{
					vel[0] = cl.frame.kpx_pm_velocity[0] * 0.125;
					vel[1] = cl.frame.kpx_pm_velocity[1] * 0.125;
					vel[2] = cl.frame.kpx_pm_velocity[2] * 0.125;
					r = VectorLength (vel) * (1.0/600.0);
					if (r > 1.0)
						r = 1.0f;
					amp = r * 56.0;
				}
				else
					amp = 7.0;

				if (wobble_kick_time > -999)
				{
					if (cl.frame.playerstate.pmove.pm_type == PM_BIKE)
					{
						if (!lean_left && !lean_right)
						{
							wobble_target[2] = 0;
							wobble_kick_time = 0;
						}
						else if (lean_left)
						{
							if (!lean_right)
							{
								wobble_kick_time = 0;
								wobble_target[2] = amp;
							}
							else
							{
								wobble_target[2] = 0;
								wobble_kick_time = 0;
							}
						}
						else
						{
							wobble_target[2] = -amp;
							wobble_kick_time = 0;
						}
					}
					else
					{
						// the turning rate: the turn since the last frame by the frame's time. A frame in which no
						// millisecond went by (over 1000 frames a second) has no rate; its turn is left for the next
						// one (wobble_old_viewangles below)
						diff = AngleDiff (va[1], wobble_old_viewangles[1]);
						if (cls.frametime > 0 && fabs (diff) > cls.frametime * WOBBLE_TURN_RATE)
						{
							if (diff > 0)
							{
								wobble_target[2] = -amp * (fabs (diff) / (cls.frametime * 90.0));
								wobble_kick_time = 0;
							}
							else
							{
								wobble_target[2] = fabs (diff) / (cls.frametime * 90.0) * amp;
								wobble_kick_time = 0;
							}
						}
						else if (wobble_kick_time < cl.time - 500)
						{
							if (cl.frame.playerstate.pmove.pm_type == PM_BIKE)
							{
								VectorClear (wobble_target);
							}
							else
							{
								for (i=0 ; i<3 ; i++)
								{
									j = Q_rand();
									wobble_target[i] = ((float)j * (1.0f / Q_RAND_MAX) * 2.0 - 1.0f) * 1.5;
								}
							}
							wobble_kick_time = cl.time;
						}
					}
				}
				else
					wobble_kick_time = cl.time;
				pm_type = cl.frame.playerstate.pmove.pm_type;
				ramp = wobble_kick_time;
				for (i=0 ; i<3 ; i++)
				{
					nv = wobble_target[i] + cl.kp_vehicle_vec[i];
					wobble_target[i] = nv;
					diff = nv - wobble_angles[i];
					if (pm_type == PM_BIKE)
					{
						sp = fabs (diff) * 0.5 + 1.0;
						sp = sp + sp;
						if (sp > 60.0f)
							sp = 60.0f;
						if (i == 0)
							sp = sp + sp;
					}
					else if (ramp == 0 && i == 2)
						sp = amp;
					else
					{
						sp = fabs (wobble_angles[i] - cl.kp_vehicle_vec[i]);
						if (amp * 0.25 < sp)
							sp = (sp / amp) * 5.0;
						else if (sp < 3.0 && fabs (wobble_angles[i]) < 1.5)
							sp = 0.3f;
						else
							sp = 1.0f;
					}
					acc = (double)((nv < 0) + 1) * cls.frametime * sp * 7.5;

					if (diff > 0)
					{
						if (wobble_velocity[i] + wobble_velocity[i] < diff)
						{
							lim = (sp == 1.0f) ? 1.0 : (sp - 1.0) * 0.5 + 1.0;
							if ((wobble_velocity[i] = acc + wobble_velocity[i]) > lim * 10.0)
								wobble_velocity[i] = ((sp == 1.0f) ? 1.0 : (sp - 1.0) * 0.5 + 1.0) * 10.0;
							if (wobble_velocity[i] + wobble_velocity[i] < diff)
								wobble_velocity[i] = diff + diff;
						}
						else
							wobble_velocity[i] = diff + diff;
					}
					else if (diff < 0)
					{
						if (wobble_velocity[i] + wobble_velocity[i] > diff)
						{
							lim = (sp == 1.0f) ? 1.0 : (sp - 1.0) * 0.5 + 1.0;
							if ((wobble_velocity[i] = wobble_velocity[i] - acc) < lim * -10.0)
								wobble_velocity[i] = ((sp == 1.0f) ? 1.0 : (sp - 1.0) * 0.5 + 1.0) * -10.0;
							if (wobble_velocity[i] + wobble_velocity[i] > diff)
								wobble_velocity[i] = diff + diff;
						}
						else
							wobble_velocity[i] = diff + diff;
					}
					else
					{
						lim = wobble_velocity[i];
						wobble_velocity[i] = acc = wobble_velocity[i] - cls.frametime * wobble_velocity[i];
						if (lim / fabs (lim) != acc / fabs (acc))
							wobble_velocity[i] = 0;
					}

					if (pm_type == PM_BIKE && fabs (cls.frametime * wobble_velocity[i]) > fabs (diff))
						wobble_angles[i] = nv;
					else
						wobble_angles[i] = cls.frametime * wobble_velocity[i] + wobble_angles[i];
					ent.angles[i] = wobble_angles[i] + ent.angles[i];
					wobble_target[i] = nv - cl.kp_vehicle_vec[i];
				}
				if (cls.frametime > 0)
					VectorCopy (va, wobble_old_viewangles);
				VectorCopy (ent.angles, view_weapon_angles);
			}

			if (!(cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM)
#ifdef KP_OPTIONAL_RAGDOLL
				&& !CL_RagdollDeathCamActive (&cl.frame.playerstate)
#endif
			   )
			{
				ent.flags |= RF_VIEWERMODEL;	// only draw from mirrors
				// FIXME: still pass to refresh

				if (effects & EF_FLAG1)
					V_AddLight (ent.origin, 225, 1.0, 0.1, 0.1);
				else if (effects & EF_FLAG2)
					V_AddLight (ent.origin, 225, 0.1, 0.1, 1.0);
#ifdef KP_OPTIONAL_RAGDOLL
				if (s1->modelindex == 255) {
					rd_joy_observe_alive_info ((uint32_t)s1->number, s1->skinnum, s1->origin, s1->angles, ent.scale);
					rd_joy_observe_lighting ((uint32_t)s1->number, &s1->model_lighting, sizeof(s1->model_lighting), ent.renderfx2, renderfx);
				}
#endif
				continue;
			}
			// chasecam proximity alpha: fade out local player model when camera is forced very close
			if ((cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM) &&
				cl.frame.playerstate.pmove.pm_type < PM_DEAD)
			{
				extern float cam_last_dist;
				if (cam_last_dist >= 0.0f && cam_last_dist < 36.0f)
				{
					float chase_alpha = (cam_last_dist - 12.0f) / 24.0f;
					if (chase_alpha <= 0.05f)
						continue;
					if (chase_alpha < 1.0f)
					{
						ent.flags |= RF_TRANSLUCENT;
						ent.alpha = chase_alpha;
					}
				}
			}
		}
		else
		{
			if ((s1->renderfx2 & RF2_FLAMETHROWER) || (flame_juncs2 && s1->number >= 0 && s1->number < cl_max_entities && flame_juncs2[s1->number]))
				CL_FlameThrowerEffects2 (&ent, s1, 0);
			if (((s1->renderfx2 & RF2_FLAMESHOOTER) && !(s1->renderfx2 & RF2_PASSLIGHT)) || (flame_heads && s1->number >= 0 && s1->number < cl_max_entities && flame_heads[s1->number]))
			{
				if (!(s1->renderfx2 & RF2_FLAMESHOOTER_MOD))
				{
					VectorCopy (ent.origin, tmp);
					tmp[2] += 20;
					CL_FlameThrowerEffects (&ent, s1, tmp);
				}
				else
					CL_FlameThrowerEffects (&ent, s1, ent.origin);
			}
			if (cl.frame.playerstate.pmove.pm_type == PM_SPECTATOR &&
				!(cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM) &&
				s1->number >= 1 && s1->number <= CL_MAX_CLIENTS() &&
				s1->modelindex == 255)
			{
				vec3_t	cam_delta;
				float	cam_dist_ent;
				cam_delta[0] = ent.origin[0] - cl.refdef.vieworg[0];
				cam_delta[1] = ent.origin[1] - cl.refdef.vieworg[1];
				cam_delta[2] = (ent.origin[2] + 16.0f) - cl.refdef.vieworg[2];
				cam_dist_ent = VectorLength (cam_delta);
				if (cl.frame.playerstate.gunindex && cam_dist_ent < 32.0f)
				{
					view_lighting = s1->model_lighting;
					view_rf2 = s1->renderfx2;
				}
				else if (!cl.frame.playerstate.gunindex && cam_dist_ent < 36.0f)
				{
					float chase_alpha = (cam_dist_ent - 12.0f) / 24.0f;
					if (chase_alpha <= 0.05f)
						continue;
					if (chase_alpha < 1.0f)
					{
						ent.flags |= RF_TRANSLUCENT;
						ent.alpha = chase_alpha;
					}
				}
			}
		}

		// the animation layer: this entity's request, if its first model declares a table; every model it submits below shares it
		ent.anim = 0;
		anim_handle = (!(renderfx & RF_BEAM) && re.SetEntityAnims) ? CL_AnimEntityHandle (s1) : 0;

		// create a new entity

		// tweak the color of beams
		if ( RF_BEAM & renderfx )
		{	// the four beam colors are encoded in 32 bits of skinnum (hack)
			ent.alpha = 0.30;
			ent.skinnum = (s1->skinnum >> ((Q_rand() % 4)*8)) & 0xff;
			ent.model = NULL;
		}
		else
		{
			// set skin
			if (s1->modelindex == 255)
			{	// use custom player skin
				static cvar_t *r_brightteam = NULL;
				int bright_team = 0;
				int saved_flags = ent.flags;
				int saved_rf2 = ent.renderfx2;

				if (!r_brightteam)
					r_brightteam = Cvar_Get ("r_brightteam", "0", CVAR_ARCHIVE);
				if (r_brightteam && r_brightteam->value > 0 && strstr (cl.configstrings[CS_STATUSBAR], "teams "))
					bright_team = (int)r_brightteam->value;

				ci = &cl.clientinfo[s1->skinnum & 0xff];
				{
					cl_reload_upper_t rel_upper;
					cl_taunt_legs_out_t taunt_legs;
					cl_kpx_kick3p_t kick3p;
					qboolean kick_active = false;
					vec3_t kick_vip_origin, kick_vip_angles;
					int saved_frame = ent.frame;
					int saved_oldframe = ent.oldframe;
					float saved_backlerp = ent.backlerp;
					float saved_scale = ent.scale;
					vec3_t saved_origin, saved_oldorigin, saved_angles;
					int rel_wpn_idx = s1->skinnum >> 8;

					memset (&kick3p, 0, sizeof(kick3p));
					VectorClear (kick_vip_origin);
					VectorClear (kick_vip_angles);

					if (!cl_vwep->value || rel_wpn_idx > 15)
						rel_wpn_idx = 0;
					VectorCopy (ent.origin, saved_origin);
					VectorCopy (ent.oldorigin, saved_oldorigin);
					VectorCopy (ent.angles, saved_angles);
#ifdef KP_OPTIONAL_RAGDOLL
				uint32_t rd_extra_inv[3] = {0, 0, 0};
				{
					uint32_t inv3[3];
					int sv_max_clients = atoi (cl.configstrings[CS_MAXCLIENTS]);
					if (sv_max_clients < 0)
						sv_max_clients = 0;
					inv3[0] = (uint32_t)s1->model_parts[0].invisible_objects;
					inv3[1] = (uint32_t)s1->model_parts[1].invisible_objects;
					inv3[2] = (uint32_t)s1->model_parts[2].invisible_objects;
					rd_joy_observe_entity (
						(uint32_t)s1->number,
						(s1->number == (s1->skinnum & 0xff) + 1) ? 1 : 0,
						sv_max_clients,
						s1->modelindex,
						s1->skinnum,
						s1->event,
						s1->frame,
						s1->origin,
						ent.origin[2],
						s1->angles,
						ent.scale,
						inv3,
						NULL);
					rd_joy_observe_lighting ((uint32_t)s1->number, &s1->model_lighting, sizeof(s1->model_lighting), ent.renderfx2, renderfx);
					rd_joy_get_invisible ((uint32_t)s1->number, rd_extra_inv);
				}
#endif
				CL_Reload_ComputeUpperBody (s1, ci, &ent, s1->skinnum & 0xff, rel_wpn_idx, &rel_upper);
				CL_Taunt_ComputeLegs (s1, cent, &ent, s1->skinnum & 0xff, &taunt_legs);
				if (s1->number >= 1 && s1->number <= CL_MAX_CLIENTS () && s1->solid != 0
					&& !((s1->frame >= 231 && s1->frame <= 306) || s1->frame >= 374)
					&& CL_KPX_EvalKick3P (s1->number, s1->skinnum & 0xff,
						taunt_legs.active ? taunt_legs.frame : saved_frame,
						taunt_legs.active ? taunt_legs.oldframe : saved_oldframe,
						taunt_legs.active ? taunt_legs.backlerp : saved_backlerp,
						saved_frame, saved_oldframe, saved_backlerp, &kick3p))
				{
					kick_active = true;
					if (kick3p.whole_body)
					{
						vec3_t	kf, ku, base_org;
						float	sc = 1.0f + ent.scale;
						if (sc < 0.01f)
							sc = 0.01f;
						AngleVectors (saved_angles, kf, NULL, ku);
						VectorCopy (saved_origin, base_org);
						VectorMA (base_org, kick3p.jump_fwd * sc, kf, base_org);
						VectorMA (base_org, kick3p.jump_lift_z * sc, ku, base_org);
						VectorCopy (saved_angles, kick_vip_angles);
						kick_vip_angles[PITCH] -= kick3p.jump_pitch;
						CL_KPX_SolveEntityOriginForPivot (
							kick3p.body_pivot, base_org, saved_angles, ent.scale, saved_rf2,
							kick3p.body_pivot, kick_vip_angles, ent.scale, saved_rf2,
							kick_vip_origin);
					}
				}

				j = 0;
				while (ci->model[j])
				{
#ifdef KP_OPTIONAL_RAGDOLL
					int pre_add = r_numentities;
#endif
					qboolean use_rel_actor = false;
					if (j >= 3 && (j - 3) < CL_EXTRAS_GROUPS && ci->extra_fit[j - 3].hide)
					{
						j++;
						continue;
					}
					ent.frame = saved_frame;
					ent.oldframe = saved_oldframe;
					ent.backlerp = saved_backlerp;
					ent.scale = saved_scale;
					VectorCopy (saved_origin, ent.origin);
					VectorCopy (saved_oldorigin, ent.oldorigin);
					VectorCopy (saved_angles, ent.angles);

					ent.skinnum = 0;
					ent.skin = ci->skin[j];
					ent.model = ci->model[j];
					if (((j <= 2) && !ent.skin) || !ent.model)
					{
						if (j >= 3)
							continue;
						ent.skin = cl.baseclientinfo.skin[j];
						ent.model = cl.baseclientinfo.model[j];
					}
					if (bright_team > 0 && j < 3)
					{
						ent.flags = saved_flags | RF_FULLBRIGHT | (bright_team >= 2 ? RF_OVERBRIGHT : 0);
						ent.renderfx2 = saved_rf2 & ~RF2_DIR_LIGHTS;
					}
					else
					{
						ent.flags = saved_flags;
						ent.renderfx2 = saved_rf2;
					}
					/* KPX through-wall team silhouette outline (Crash default ON, other team modes default OFF) */
					if (j < 3 && s1->number >= 1 && s1->number <= CL_MAX_CLIENTS ()
						&& s1->number != cl.playernum + 1 && s1->solid != 0)
					{
						int mate_team = s1->renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
						if (mate_team)
						{
							qboolean is_crash_mod = CL_KPX_IsCrashMode ();
							qboolean outline_enabled = is_crash_mod
								? KP_OptEnabled ("crash_team_outline")
								: KP_OptEnabled ("sv_team_outline");
							if (outline_enabled)
							{
								int my_team = 0;
								if (cl.playernum >= 0 && cl.playernum + 1 < CL_MAX_EDICTS ())
									my_team = cl_entities[cl.playernum + 1].current.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
								if (!my_team && is_crash_mod)
									my_team = CL_KPX_CrashLocalTeamBit ();
								if (my_team && mate_team == my_team)
								{
									/* Crash: Team 1 (Crash Squad) = blue, Team 2 (Crenshaw Mafia) = red.
									 * Other team modes (Bagman/TDM): Team 1 (Dragons) = red, Team 2 (Nikki's Boyz) = yellow. */
									if (is_crash_mod)
										ent.renderfx2 |= (my_team == RF2_TEAM1) ? RF2_KPX_OUTLINE_BLUE : RF2_KPX_OUTLINE_RED;
									else
										ent.renderfx2 |= (my_team == RF2_TEAM1) ? RF2_KPX_OUTLINE_RED : (RF2_KPX_OUTLINE_RED | RF2_KPX_OUTLINE_BLUE);
								}
							}
						}
					}
					if (!cl_parental_lock->value)
					{
#ifdef KP_OPTIONAL_RAGDOLL
						ent.invisible_objects = s1->model_parts[j].invisible_objects | (j < 3 ? rd_extra_inv[j] : 0u);
						if (j < 3)
						{
							memcpy (ent.skinnum_parts, s1->model_parts[j].skinnum, 8);
							ent.has_parts = 1;
						}
						else
						{
							memset (ent.skinnum_parts, 0, 8);
							ent.has_parts = 0;
						}
#else
						ent.invisible_objects = s1->model_parts[j].invisible_objects;
						memset (ent.skinnum_parts, 0, 8);
						ent.has_parts = 0;
#endif
					}
					else
					{
						ent.invisible_objects = 0;
						memset (ent.skinnum_parts, 0, 8);
						ent.has_parts = 0;
					}

					/* Taunt leg movement: keep upper body playing taunt while legs walk/run/strafe */
					if (taunt_legs.active && j == 1)
					{
						ent.frame = taunt_legs.frame;
						ent.oldframe = taunt_legs.oldframe;
						ent.backlerp = taunt_legs.backlerp;
						ent.anim = 0;
						use_rel_actor = true;
					}

					/* Upper body (head, torso, hats/cigar) plays reload animation while legs (j==1) stay untouched */
					if (rel_upper.active && j != 1)
					{
						if (rel_upper.use_actor)
						{
							struct model_s *rmod = NULL;
							if (j == 0)
								rmod = rel_upper.head;
							else if (j == 2)
								rmod = rel_upper.body;
							else if (j >= 3 && (j - 3) < 4)
							{
								rmod = rel_upper.extra[j - 3];
								if (rmod && !ent.skin && rel_upper.extra_skin[j - 3])
									ent.skin = rel_upper.extra_skin[j - 3];
							}
							if (rmod)
							{
								ent.model = rmod;
								ent.frame = rel_upper.frame;
								ent.oldframe = rel_upper.oldframe;
								ent.backlerp = rel_upper.backlerp;
								VectorAdd (saved_origin, rel_upper.world_offset, ent.origin);
								VectorCopy (ent.origin, ent.oldorigin);
								ent.anim = 0;
								use_rel_actor = true;
							}
						}
						else
						{
							ent.angles[PITCH] += rel_upper.proc_pitch;
							ent.angles[ROLL] += rel_upper.proc_roll;
						}
					}

					/* Crash kick (3rd-person): either pivot isolated right leg cleanly around exact live
					 * hip socket while keeping left leg + pelvis planted (and leaning upper body around
					 * waist), or perform a cohesive whole-body jumping drop-kick for 1-subobject models
					 * such as stock & G-Man male_vip. */
					if (kick_active)
					{
						if (kick3p.whole_body)
						{
							if (kick3p.use_jump_pose && !(rel_upper.active && rel_upper.use_actor && j != 1) && !(taunt_legs.active && j == 1))
							{
								ent.oldframe = saved_frame;
								ent.frame = kick3p.jump_frame;
								ent.backlerp = 1.0f - kick3p.jump_blend;
								ent.anim = 0;
								use_rel_actor = true;
							}
							VectorCopy (kick_vip_angles, ent.angles);
							VectorCopy (kick_vip_origin, ent.origin);
							VectorCopy (kick_vip_origin, ent.oldorigin);
						}
						else if (j == 1)
						{
							unsigned	base_inv = (unsigned)ent.invisible_objects;
							entity_t	kleg = ent;

							/* Hide kicking leg on planted legs entity */
							ent.invisible_objects = (int)(base_inv | kick3p.leg_mask);

							/* Emit kicking right leg anchored to exact live pelvis hip socket */
							kleg.frame = kick3p.pose_frame;
							kleg.oldframe = kick3p.pose_frame;
							kleg.backlerp = 0.0f;
							kleg.anim = 0;
							kleg.invisible_objects = (int)((0x7Fu & ~kick3p.leg_mask) | (base_inv & kick3p.leg_mask));
							kleg.renderfx2 |= RF2_KPX_EXACT_INVIS;
							kleg.angles[PITCH] -= kick3p.kick_deg;
							CL_KPX_SolveEntityOriginForPivot (
								kick3p.live_hip, saved_origin, saved_angles, ent.scale, ent.renderfx2,
								kick3p.pose_hip, kleg.angles, kleg.scale, kleg.renderfx2,
								kleg.origin);
							VectorCopy (kleg.origin, kleg.oldorigin);
							V_AddEntity (&kleg);
						}
						else
						{
							ent.angles[PITCH] -= kick3p.lean_deg;
							if (!(rel_upper.active && rel_upper.use_actor))
							{
								CL_KPX_SolveEntityOriginForPivot (
									kick3p.live_waist, saved_origin, saved_angles, ent.scale, ent.renderfx2,
									kick3p.live_waist, ent.angles, ent.scale, ent.renderfx2,
									ent.origin);
								VectorCopy (ent.origin, ent.oldorigin);
							}
						}
					}

					if (j >= 3 && (j - 3) < CL_EXTRAS_GROUPS)
					{
						int eslot = j - 3;
						if (ci->extra_is_bandana[eslot] && !CL_KPX_IsCrashMode ())
						{
							int team_bit = s1->renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
							if (team_bit == RF2_TEAM1 && ci->extra_team_skin[eslot][0])
								ent.skin = ci->extra_team_skin[eslot][0];
							else if (team_bit == RF2_TEAM2 && ci->extra_team_skin[eslot][1])
								ent.skin = ci->extra_team_skin[eslot][1];
						}
						if (ci->extra_fit[eslot].active && !ci->extra_fit[eslot].hide)
							CL_ApplyExtraFitTransform (&ent, &ci->extra_fit[eslot]);
					}

					if (use_rel_actor)
						V_AddEntity (&ent);
					else
						CL_ADD_ANIM_ENT ();
#ifdef KP_OPTIONAL_RAGDOLL
					if (j < 3 && r_numentities > pre_add)
						rd_joy_bind_entity (r_numentities - 1, (uint32_t)s1->number, (uint32_t)j);
#endif
					j++;
#ifdef KP_OPTIONAL_RAGDOLL
					if (j >= 3 && (rd_joy_has_actor ((uint32_t)s1->number) ||
						rd_extra_inv[0] ||
						(s1->model_parts[3].modelindex != 255 && s1->model_parts[0].invisible_objects)))
						break;
#else
					if (j >= 3 && s1->model_parts[3].modelindex != 255 && s1->model_parts[0].invisible_objects)
						break;
#endif
				}
				ent.flags = saved_flags;
				ent.renderfx2 = saved_rf2;
				ent.frame = saved_frame;
				ent.oldframe = saved_oldframe;
				ent.backlerp = saved_backlerp;
				ent.scale = saved_scale;
				VectorCopy (saved_origin, ent.origin);
				VectorCopy (saved_oldorigin, ent.oldorigin);
				VectorCopy (saved_angles, ent.angles);
				ent.skin = NULL;
				ent.invisible_objects = 0;
				memset (ent.skinnum_parts, 0, 8);
				ent.has_parts = 0;

				// the weapon is model part 3
				if (s1->model_parts[3].modelindex == 255)
				{
					qboolean use_rel_wpn = false;
					ci = &cl.clientinfo[s1->skinnum & 0xff];
					i = rel_wpn_idx;
					ent.model = ci->weaponmodel[i];
					if (!ent.model)
					{
						if (i)
							ent.model = ci->weaponmodel[0];
						if (!ent.model)
							ent.model = cl.baseclientinfo.weaponmodel[0];
					}
					if (rel_upper.active)
					{
						if (rel_upper.use_actor && rel_upper.weapon)
						{
							ent.model = rel_upper.weapon;
							ent.frame = rel_upper.frame;
							ent.oldframe = rel_upper.oldframe;
							ent.backlerp = rel_upper.backlerp;
							VectorAdd (saved_origin, rel_upper.world_offset, ent.origin);
							VectorCopy (ent.origin, ent.oldorigin);
							ent.anim = 0;
							use_rel_wpn = true;
						}
						else if (rel_upper.use_actor)
						{
							/* e.g. female_chick two-handed weapon: keep real gun model pitched down during reload */
							ent.angles[PITCH] += 18.0f;
							ent.angles[ROLL] += 10.0f;
						}
						else
						{
							ent.angles[PITCH] += rel_upper.proc_pitch;
							ent.angles[ROLL] += rel_upper.proc_roll;
						}
					}
					if (kick_active)
					{
						if (kick3p.whole_body)
						{
							if (kick3p.use_jump_pose && !use_rel_wpn)
							{
								ent.oldframe = saved_frame;
								ent.frame = kick3p.jump_frame;
								ent.backlerp = 1.0f - kick3p.jump_blend;
								ent.anim = 0;
								use_rel_wpn = true;
							}
							VectorCopy (kick_vip_angles, ent.angles);
							VectorCopy (kick_vip_origin, ent.origin);
							VectorCopy (kick_vip_origin, ent.oldorigin);
						}
						else
						{
							ent.angles[PITCH] -= kick3p.lean_deg;
							if (!use_rel_wpn)
							{
								CL_KPX_SolveEntityOriginForPivot (
									kick3p.live_waist, saved_origin, saved_angles, ent.scale, ent.renderfx2,
									kick3p.live_waist, ent.angles, ent.scale, ent.renderfx2,
									ent.origin);
								VectorCopy (ent.origin, ent.oldorigin);
							}
						}
					}
					if (use_rel_wpn)
						V_AddEntity (&ent);
					else
						CL_ADD_ANIM_ENT ();

					ent.frame = saved_frame;
					ent.oldframe = saved_oldframe;
					ent.backlerp = saved_backlerp;
					VectorCopy (saved_origin, ent.origin);
					VectorCopy (saved_oldorigin, ent.oldorigin);
					VectorCopy (saved_angles, ent.angles);
				}

#ifdef KPX_ENABLE_VISUAL_ARMOR
				/* Visual 3-zone player armor models (synced with reload tilt & ragdoll hide masks;
				 * ci->model[] at base_ent->frame is already in player crouching/standing space,
				 * so actor-reload waist-delta world_offset must not be double-applied to it) */
				CL_KPX_AddPlayerArmor (s1, ci, &ent,
					NULL,
					rel_upper.use_actor ? 0.0f : rel_upper.proc_pitch,
					rel_upper.use_actor ? 0.0f : rel_upper.proc_roll,
					(rel_upper.active && !rel_upper.use_actor) ? true : false);
#endif
				}

				// RAFAEL: the money bag some players carry on their back
				if (s1->renderfx2 & RF2_MONEYBAG)
				{
					entity_t bag = ent;
					bag.model = cl_mod_money ? cl_mod_money : re.RegisterModel ("models/pu_icon/money/money_lg.md2");
					bag.skin = NULL;
					bag.skinnum = 0;
					bag.frame = 0;
					bag.oldframe = 0;
					bag.backlerp = 0.0f;
					bag.anim = 0;
					bag.has_parts = 0;
					bag.invisible_objects = 0;
					bag.flags = saved_flags & ~(RF_SHELL_RED | RF_SHELL_GREEN | RF_SHELL_BLUE);
					bag.renderfx2 &= ~(RF2_DIR_LIGHTS | RF2_TEAM1 | RF2_TEAM2);
					AngleVectors (s1->angles, f, rt, u);
					VectorScale (f, -18, v);
					VectorMA (v, 14, u, v);
					VectorMA (v, -4, rt, v);
					VectorAdd (bag.origin, v, bag.origin);
					VectorAdd (bag.oldorigin, v, bag.oldorigin);
					bag.angles[0] += 30;
					V_AddEntity (&bag);
				}
			}
			else
			{
				ent.skin = NULL;
				ent.skinnum = s1->skinnum;
				CL_SetEntityModel (&ent, s1->modelindex);
			}
		}

		if (s1->modelindex || s1->num_parts)
		{
			// RAFAEL
			if (effects & EF_BFG)
		{
			ent.flags |= RF_TRANSLUCENT;
			ent.alpha = 0.30;
		}

		// RAFAEL
		if (effects & EF_PLASMA)
		{
			ent.flags |= RF_TRANSLUCENT;
			ent.alpha = 0.60;
		}

		// add to refresh list
		if (s1->modelindex && s1->modelindex != 255)
		{
//pmm
			CL_KPX_ApplyBombLowerWorld (s1, &ent);
			// add to refresh list
			CL_ADD_ANIM_ENT ();
		}
			if (s1->num_parts && s1->modelindex != 255)
			{
#ifdef KP_OPTIONAL_RAGDOLL
				int obs_actor = (s1->model_parts[0].modelindex && s1->model_parts[1].modelindex && s1->model_parts[2].modelindex);
				uint32_t rd_npc_extra_inv[3] = {0, 0, 0};
				if (obs_actor)
				{
					uint32_t inv3[3];
					const char *mnames[3];
					inv3[0] = (uint32_t)s1->model_parts[0].invisible_objects;
					inv3[1] = (uint32_t)s1->model_parts[1].invisible_objects;
					inv3[2] = (uint32_t)s1->model_parts[2].invisible_objects;
					mnames[0] = cl.configstrings[CL_CS_MODELS() + s1->model_parts[0].modelindex];
					mnames[1] = cl.configstrings[CL_CS_MODELS() + s1->model_parts[1].modelindex];
					mnames[2] = cl.configstrings[CL_CS_MODELS() + s1->model_parts[2].modelindex];
					rd_joy_observe_entity (
						(uint32_t)s1->number,
						0,
						0,
						s1->model_parts[0].modelindex,
						s1->skinnum,
						s1->event,
						s1->frame,
						s1->origin,
						ent.origin[2],
						s1->angles,
						ent.scale,
						inv3,
						mnames);
					rd_joy_get_invisible ((uint32_t)s1->number, rd_npc_extra_inv);
				}
#endif
				for (j=0 ; j<MAX_MODEL_PARTS ; j++)
				{
					if (s1->model_parts[j].modelindex)
					{
#ifdef KP_OPTIONAL_RAGDOLL
						int pre_add = r_numentities;
						ent.invisible_objects = s1->model_parts[j].invisible_objects | (j < 3 ? rd_npc_extra_inv[j] : 0u);
#else
						ent.invisible_objects = s1->model_parts[j].invisible_objects;
#endif
						CL_SetEntityModel (&ent, s1->model_parts[j].modelindex);
						memcpy (ent.skinnum_parts, s1->model_parts[j].skinnum, 8);
						ent.has_parts = 1;
						CL_ADD_ANIM_ENT ();
#ifdef KP_OPTIONAL_RAGDOLL
						if (obs_actor && j < 3 && r_numentities > pre_add)
							rd_joy_bind_entity (r_numentities - 1, (uint32_t)s1->number, (uint32_t)j);
#endif
					}
				}
				ent.invisible_objects = 0;
			}

			// color shells generate a seperate entity for the main model
			if (effects & EF_COLOR_SHELL)
		{
			ent.flags = renderfx | RF_TRANSLUCENT;
			ent.alpha = 0.30;
			V_AddEntity (&ent);
		}

		ent.skin = NULL;		// never use a custom skin on others
		ent.skinnum = 0;
		ent.flags = 0;
		ent.alpha = 0;

			// duplicate for linked models
			if ( effects & EF_POWERSCREEN )
		{
			ent.model = cl_mod_powerscreen;
			ent.oldframe = 0;
			ent.frame = 0;
			ent.flags |= (RF_TRANSLUCENT | RF_SHELL_GREEN);
			ent.alpha = 0.30;
			ent.anim = 0;
			V_AddEntity (&ent);
		}

		// add automatic particle trails
		if ( (effects&~EF_ROTATE) )
		{
			if (effects & EF_ROCKET)
			{
				CL_RocketTrail (cent->lerp_origin, ent.origin, cent);
				}
			// PGM - Do not reorder EF_BLASTER and EF_HYPERBLASTER. 
			// EF_BLASTER | EF_TRACKER is a special case for EF_BLASTER2... Cheese!
			else if (effects & EF_BLASTER)
				{
					CL_BlasterTrail (cent->lerp_origin, ent.origin);
					V_AddLight (ent.origin, 200, 1, 1, 0);
				}
				else if (effects & EF_FLAMETHROWER)
				{
					CL_FlameThrowerTrail (cent, ent.origin);
//PGM
			}
			else if (effects & EF_HYPERBLASTER)
			{
					V_AddLight (ent.origin, 200, 1, 1, 0);
			}
			else if (effects & EF_GIB)
			{
				CL_DiminishingTrail (cent->lerp_origin, ent.origin, cent, effects);
			}
			else if (effects & EF_GRENADE)
			{
				if (KP_OptEnabled ("bm_team_grenades") && !CL_KPX_IsCrashMode ()
					&& (s1->renderfx2 & (RF2_TEAM1 | RF2_TEAM2)))
				{
					vec3_t		gtint;
					if (s1->renderfx2 & RF2_TEAM1)
					{
						VectorSet (gtint, 1.0f, 0.22f, 0.16f);
						V_AddLight (ent.origin, 110.0f, 1.0f, 0.18f, 0.14f);
					}
					else
					{
						VectorSet (gtint, 1.0f, 0.85f, 0.15f);
						V_AddLight (ent.origin, 110.0f, 1.0f, 0.82f, 0.12f);
					}
					if (!(rand () & 1) && re.SFXSpritesNew)
						re.SFXSpritesNew (8, SFX_FLAG_VEL_IS_COLOR_MODULATION, ent.origin, gtint, 0, 0.38f, 0.48f, 0.0f, 0.18f, 2.0f, 56.0f, 2.0f, 56.0f);
				}
				else
				{
					CL_GrenadeTrailSprite (ent.origin);
					V_AddLight (ent.origin, 64, 0.9, 0.8, 0.8);
				}
			}
			else if (effects & EF_FLIES)
			{
				CL_FlyEffect (cent, ent.origin);
			}
			else if (effects & EF_BFG)
			{
				if (effects & EF_ANIM_ALLFAST)
				{
					CL_BfgParticles (&ent);
					V_AddLight (ent.origin, 200, 0, 1, 0);
				}
				else if (s1->frame >= 0 && s1->frame < 6)
					V_AddLight (ent.origin, bfg_lightramp[s1->frame], 0, 1, 0);
			}
			// RAFAEL
			else if (effects & EF_TRAP)
			{
				ent.origin[2] += 32;
				CL_TrapParticles (&ent);
				i = (Q_rand()%100) + 100;
				V_AddLight (ent.origin, i, 1, 0.8, 0.1);
			}
			else if (effects & EF_FLAG1)
			{
				CL_FlagTrail (cent->lerp_origin, ent.origin, 242);
				V_AddLight (ent.origin, 225, 1, 0.1, 0.1);
			}
			else if (effects & EF_FLAG2)
			{
				CL_FlagTrail (cent->lerp_origin, ent.origin, 115);
				V_AddLight (ent.origin, 225, 0.1, 0.1, 1);
			}
//======
//ROGUE
			else if (effects & EF_IONRIPPER)
			{
				CL_IonripperTrail (cent->lerp_origin, ent.origin);
				V_AddLight (ent.origin, 100, 1, 0.5, 0.5);
			}
			// RAFAEL
			else if (effects & EF_BLUEHYPERBLASTER)
			{
				V_AddLight (ent.origin, 255, 0.5, 0.5, 0.5f);
			}
			// RAFAEL
			else if (effects & EF_PLASMA)
			{
				if (effects & EF_ANIM_ALLFAST)
				{
					CL_BlasterTrail (cent->lerp_origin, ent.origin);
				}
				V_AddLight (ent.origin, 130, 1, 0.5, 0.5);
			}
		}

		VectorCopy (ent.origin, cent->lerp_origin);
	}
}
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_emit_synthetic_corpses ();
	rd_joy_end_snapshot ();
#endif
}



/*
==============
CL_AddViewWeapon
==============
*/
static void CL_AddViewWeaponEx (player_state_t *ps, player_state_t *ops, float gun_lerp, float gun_lerpfrac, int anim_servertime, int anim_frame_msec)
{
	extern int		scr_shot_flags;
	entity_t		gun;		// view model
	int				i, anim_handle;

	if (scr_shot_flags & 4)
		return;

	if (!cl_gunalpha)
		cl_gunalpha = Cvar_Get ("cl_gunalpha", "1", CVAR_ARCHIVE);

	// allow the gun to be completely removed (or hidden while looking through Crash sniper scope)
	if (!cl_gun->value || CL_KPX_CrashScopeActive ())
		return;

	// don't draw gun if in wide angle view (the gun has its own projection, cl_gunanyfov)
	if (ps->fov > 90 && !cl_gunanyfov->value)
		return;

	memset (&gun, 0, sizeof(gun));

	if (gun_model)
		gun.model = gun_model;	// development tool
	else
		CL_SetEntityModel (&gun, ps->gunindex);
	if (!gun.model)
		return;

	gun.model_lighting = view_lighting;

	// set up gun position
	{
		vec3_t hand_org, hand_ang, hand_fwd, hand_right, hand_up;
		qboolean vr_hand_melee = false;
		if (CL_VR_GetDomHandPose (hand_org, hand_ang, hand_fwd, hand_right, hand_up))
		{
			const char *wname = NULL;
			float vr_scale = 1.0f;
			vec3_t hand_left;
			int p;

			if (cl.configstrings && ps->gunindex > 0 && ps->gunindex < CL_MAX_MODELS ())
				wname = cl.configstrings[CL_CS_MODELS () + ps->gunindex];
			if ((!wname || !wname[0]) && cl.configstrings)
			{
				for (p = 0; p < MAX_MODEL_PARTS; p++)
				{
					int midx = ps->model_parts[p].modelindex;
					if (midx > 0 && midx < CL_MAX_MODELS () && cl.configstrings[CL_CS_MODELS () + midx][0])
					{
						wname = cl.configstrings[CL_CS_MODELS () + midx];
						break;
					}
				}
			}

			if (wname && (strstr (wname, "blakjak") || strstr (wname, "BLAKJAK")
				|| strstr (wname, "crowbar") || strstr (wname, "CROWBAR")))
			{
				vr_hand_melee = true;
			}

			/* 6DOF VR motion-controller mode: seat weapon grip directly into dominant tracked hand
			 * using exact R_RotateForEntity basis extraction (matching the flashlight) and 1:1 VR scale. */
			KP_VR_ComputeHandGunOriginForModel (wname, hand_org, hand_fwd, hand_right, hand_up,
				CL_VR_IsLeftHanded (), gun.origin, &vr_scale);
			VectorNegate (hand_right, hand_left);
			KP_VR_BasisToEntityAngles (hand_fwd, hand_left, hand_up, gun.angles);
			if (fabsf (vr_scale - 1.0f) > 0.001f)
			{
				gun.scale = vr_scale - 1.0f;
				gun.renderfx2 |= RF2_SCALE_NO_ZOFF;
			}
		}
		else
		{
			vec3_t gun_base_angles;
			if (CL_VR_UsesWorldCrosshair () && CL_VR_GetAimPose (NULL, gun_base_angles))
			{
				/* Decoupled VR KB+M mode: keep 1P gun aimed along mouse control while headset looks around freely */
			}
			else
			{
				VectorCopy (cl.refdef.viewangles, gun_base_angles);
			}
			for (i=0 ; i<3 ; i++)
			{
				gun.origin[i] = cl.refdef.vieworg[i] + ops->gunoffset[i]
					+ gun_lerp * (ps->gunoffset[i] - ops->gunoffset[i]);
				gun.angles[i] = gun_base_angles[i] + LerpAngle (ops->gunangles[i],
					ps->gunangles[i], gun_lerp);
			}
		}

		if (gun_frame)
		{
			gun.frame = gun_frame;	// development tool
			gun.oldframe = gun_frame;	// development tool
		}
		else
		{
			gun.frame = ps->gunframe;
			if (gun.frame == 0)
				gun.oldframe = 0;	// just changed weapons, don't lerp from old
			else
				gun.oldframe = ops->gunframe;
		}

		gun.flags = RF_MINLIGHT | RF_DEPTHHACK | RF_WEAPONMODEL;
		if (cl_gunalpha->value > 0.0f && cl_gunalpha->value < 1.0f)
		{
			gun.flags |= RF_TRANSLUCENT;
			gun.alpha = cl_gunalpha->value;
		}
		if (view_rf2 & RF2_DIR_LIGHTS)
			gun.renderfx2 |= RF2_DIR_LIGHTS;
		if (ps->rdflags & RDF_NOLERP)
			gun.renderfx2 |= RF2_8;
		gun.backlerp = 1.0 - gun_lerpfrac;
		if (vr_hand_melee && !gun_frame)
		{
			/* Suppress canned Pipe/Crowbar swing animation frames (5..13) in 6DOF VR motion mode
			 * so the weapon stays locked 1:1 in the player's physical swinging hand. */
			if (gun.frame >= 5 && gun.frame <= 13)
			{
				gun.frame = 14;
				gun.oldframe = 14;
				gun.backlerp = 0.0f;
			}
			else if (gun.oldframe >= 5 && gun.oldframe <= 13)
			{
				gun.oldframe = 14;
				gun.backlerp = 0.0f;
			}
			else if (!(ps->rdflags & RDF_NOLERP) && anim_frame_msec > 0 && anim_frame_msec < 100)
			{
				float now_ms = (float)anim_servertime - (1.0f - gun_lerpfrac) * (float)anim_frame_msec;
				CL_AnimLerp_Eval (&cl_vwep_anim_lerp, gun.frame, now_ms, &gun.oldframe, &gun.backlerp);
			}
		}
		else if (!gun_frame && !(ps->rdflags & RDF_NOLERP) && anim_frame_msec > 0 && anim_frame_msec < 100)
		{
			float now_ms = (float)anim_servertime - (1.0f - gun_lerpfrac) * (float)anim_frame_msec;
			CL_AnimLerp_Eval (&cl_vwep_anim_lerp, gun.frame, now_ms, &gun.oldframe, &gun.backlerp);
		}
	}
	VectorCopy (gun.origin, gun.oldorigin);	// don't lerp at all
	CL_KPX_ApplyBombLowerView (&gun, ps);
	CL_KPX_ApplyKickViewWeapon (&gun);

	anim_handle = gun_frame ? 0 : CL_AnimViewWeaponHandle ();

	CL_CasingsGun (gun.origin, gun.angles, anim_handle, ps, ops);

	{
		static cvar_t		*cl_mp_hands = NULL;
		struct image_s		*mp_hand_skin = NULL;
		qboolean			is_sp;

		if (!cl_mp_hands)
			cl_mp_hands = Cvar_Get ("cl_mp_hands", "1", CVAR_ARCHIVE);

		/* Strictly locked to stock hands in Singleplayer; match player model & body skin in Coop / MP */
		is_sp = (Com_ServerState () != 0
			&& Cvar_VariableValue ("deathmatch") == 0.0f
			&& Cvar_VariableValue ("coop") == 0.0f
			&& Cvar_VariableValue ("maxclients") <= 1.0f);

		if (!is_sp && !FS_CrashTeamArmsActive () && cl_mp_hands->value != 0.0f && re.BuildHandSkin
			&& cl.clientinfo && cl.playernum >= 0 && cl.playernum < CL_MAX_CLIENTS ())
		{
			const clientinfo_t *lci = &cl.clientinfo[cl.playernum];
			if (lci->skin[2])
			{
				char mdir[64];
				const char *pinfo = (cl.configstrings) ? cl.configstrings[CL_CS_PLAYERSKINS () + cl.playernum] : "";
				const char *bs = strchr (pinfo, '\\');
				mdir[0] = 0;
				if (bs)
				{
					const char *sl = strchr (bs + 1, '/');
					size_t len = sl ? (size_t)(sl - (bs + 1)) : strlen (bs + 1);
					if (len >= sizeof(mdir))
						len = sizeof(mdir) - 1;
					memcpy (mdir, bs + 1, len);
					mdir[len] = 0;
				}
				mp_hand_skin = re.BuildHandSkin (lci->model[2], lci->skin[2], mdir);
			}
		}

		for (i=0 ; i<MAX_MODEL_PARTS ; i++)
		{
			if (ps->model_parts[i].modelindex)
			{
				const char *mname = (cl.configstrings && ps->model_parts[i].modelindex > 0
					&& ps->model_parts[i].modelindex < CL_MAX_MODELS ())
					? cl.configstrings[CL_CS_MODELS () + ps->model_parts[i].modelindex] : "";
				const char *base = strrchr (mname, '/');
				const char *base_bs = strrchr (mname, '\\');
				qboolean is_hand_part = false;

				if (base_bs && (!base || base_bs > base))
					base = base_bs;
				base = base ? (base + 1) : mname;
				if (Q_strncasecmp (base, "hand", 4) == 0
					|| Q_strncasecmp (base, "lhand", 5) == 0
					|| Q_strncasecmp (base, "rhand", 5) == 0)
					is_hand_part = true;

				gun.invisible_objects = ps->model_parts[i].invisible_objects;
				gun.skin = (is_hand_part && mp_hand_skin) ? mp_hand_skin : NULL;
				CL_SetEntityModel (&gun, ps->model_parts[i].modelindex);
				gun.anim = (unsigned short)CL_AnimPartHandle (anim_handle, gun.model);
				memcpy (gun.skinnum_parts, ps->model_parts[i].skinnum, MAX_MODELPART_OBJECTS);
				gun.has_parts = 1;

				/* Crash team & model view arms: only apply multi-subobject Thug/Bitch/Runt arm
				 * selection to weapons actually loaded from kpx_crash_stock_arms.pak. For custom
				 * weapon packs (e.g. hypov8's pack) that bypass kpx_crash_stock_arms.pak, strip
				 * any server-sent ctrm subobject-hiding mask/skinnum so single-subobject custom
				 * hands never vanish on female_chick / male_runt and custom glove skins stay intact. */
				if (CL_KPX_IsCrashMode ())
				{
					int arm_grp = FS_CrashWeaponArmsGroup (mname);
					if (arm_grp)
					{
						if (!FS_CrashWeaponUsesTeamArms (mname))
						{
							gun.invisible_objects = 0;
							memset (gun.skinnum_parts, 0, MAX_MODELPART_OBJECTS);
							if (FS_CrashWeaponIsCustom (mname))
								gun.skin = NULL;
						}
						else
						{
							gun.skin = NULL;
							if (gun.invisible_objects == 0
								&& gun.skinnum_parts[0] == 0 && gun.skinnum_parts[1] == 0
								&& gun.skinnum_parts[2] == 0 && gun.skinnum_parts[3] == 0
								&& cl.configstrings && cl.playernum >= 0 && cl.playernum < CL_MAX_CLIENTS ())
							{
								const char *pinfo = cl.configstrings[CL_CS_PLAYERSKINS () + cl.playernum];
								const char *bs = pinfo ? strchr (pinfo, '\\') : NULL;
								const char *sval = bs ? (bs + 1) : "";
								int btype = 0, askin = 1;

								if (!Q_strncasecmp (sval, "male_vip", 8))
								{
									btype = 0;
									askin = (FS_CrashGmanActive () || strstr (sval, "gm1") || strstr (sval, "GM1")) ? 8 : 7;
								}
								else
								{
									const char *sp = strchr (sval, ' ');
									qboolean is_mafia = (sp && (strncmp (sp + 1, "031", 3) == 0 || Q_strncasecmp (sp + 1, "cmf", 3) == 0)) ? true : false;
									if (!Q_strncasecmp (sval, "female_chick", 12))
										btype = 1;
									else if (!Q_strncasecmp (sval, "male_runt", 9))
										btype = 2;
									askin = is_mafia
										? (btype == 1 ? 4 : (btype == 2 ? 6 : 2))
										: (btype == 1 ? 3 : (btype == 2 ? 5 : 1));
								}

								if (arm_grp == 1)
								{
									gun.invisible_objects = (byte)((0x07) & ~(1 << btype));
									gun.skinnum_parts[btype] = (byte)askin;
								}
								else
								{
									int sub = 1 + btype;
									gun.invisible_objects = (byte)((0x0E) & ~(1 << sub));
									gun.skinnum_parts[0] = 0;
									gun.skinnum_parts[sub] = (byte)askin;
								}
							}
						}
					}
				}

				if (cl_gunalpha->value > 0)		// 0 and below: the weapon is not drawn
					V_AddEntity (&gun);
			}
		}
	}
}

void CL_AddViewWeapon (player_state_t *ps, player_state_t *ops)
{
	CL_AddViewWeaponEx (ps, ops, cl_lerp_move, cl.lerpfrac, cl.frame.servertime, cls.frame_msec);
}


/*
===============
CL_ViewEase

As the community patch, the view's kick angles and field of view do not follow the snapshots in straight lines:
when a snapshot brings a new value, the view eases from the old one to it in VIEW_EASE_MS, by the client's clock.
Render frames in the same server frame see the same curve, so a frame rate above the server's shows no steps. A
snapshot within VIEW_EASE_HOLD ms of the last change is not taken (servers that send faster than the easing runs),
unless retarget is above 0 and the value has grown past the target by that much (a new kick on top of one that is
still running). snap (the player was teleported or the camera switched) and the first value are taken at once
===============
*/
#define VIEW_EASE_MS	100		/* the easing of a change takes this long */
#define VIEW_EASE_HOLD	96		/* a snapshot this soon after a change is not taken as a new one */
#define VIEW_EASE_KICK	1.0f	/* degrees a kick angle must grow past its target to start again at once */

typedef struct
{
	int		time;		// cl.frame.servertime of the last change, 0 = none yet
	float	from, to;
} view_ease_t;

static view_ease_t	view_ease_kick[3];
static view_ease_t	view_ease_fov;
static int			cl_np_step_sframe = -1;
static int			cl_np_step_servercount = -1;
static float		cl_np_step_amount = 0.0f;
static double		cl_np_step_start_ms = 0.0;
static float		cl_np_step_span_dz = 0.0f;

void CL_ViewEaseClear (void)
{
	memset (view_ease_kick, 0, sizeof(view_ease_kick));
	memset (&view_ease_fov, 0, sizeof(view_ease_fov));
	cl_np_step_sframe = -1;
	cl_np_step_servercount = -1;
	cl_np_step_amount = 0.0f;
	cl_np_step_start_ms = 0.0;
	cl_np_step_span_dz = 0.0f;
}

static float CL_ViewEase (view_ease_t *e, float value, qboolean snap, float retarget)
{
	int		delta;
	float	age;

	delta = (e->time && !snap) ? cl.frame.servertime - e->time : -1;
	if (delta < 0)
	{
		e->from = e->to = value;
		e->time = cl.frame.servertime;
	}
	else if (delta > 0 && value != e->to)
	{
		qboolean	take = true;

		if (delta >= VIEW_EASE_HOLD)
			e->from = e->to;
		else if (retarget > 0 && fabs (value) >= fabs (e->to) + retarget)
			e->from += (e->to - e->from) * delta / VIEW_EASE_MS;		// from where the view is now
		else
			take = false;
		if (take)
		{
			e->to = value;
			e->time = cl.frame.servertime;
		}
	}

	age = cl.time - e->time + cls.frame_msec + cl_time_frac;
	if (age >= VIEW_EASE_MS)
		return e->to;
	if (age < 0)
		age = 0;
	return e->from + (e->to - e->from) * age / VIEW_EASE_MS;
}

/*
===============
CL_ViewDrag

As the community patch, while a demo plays the view can be turned by hand: pressing the left mouse button starts
it from the view that is on screen, and until the button is let go the view shows the angles the mouse turns
(cl.viewangles, pitch held to +-89) instead of the recorded ones, and the view weapon and the view's flame are not
drawn. Demos only, and only while the demo is stopped (cl_demoplay.c): Key_Event tells of the left button (K_MOUSE1) on every platform
===============
*/
static qboolean	view_drag;

void CL_ViewDrag (qboolean down)
{
	if (!down)
	{
		view_drag = false;
		return;
	}
	if (!cl.attractloop || cls.state != ca_active || SV_DemoSpeed () != 0)
		return;
	view_drag = true;
	cl.viewangles[PITCH] = cl.refdef.viewangles[PITCH];
	cl.viewangles[YAW] = cl.refdef.viewangles[YAW];
	cl.viewangles[ROLL] = 0;
}

qboolean CL_ViewDragging (void)
{
	return view_drag && cl.attractloop && SV_DemoSpeed () == 0;
}

// the view looks where the hand-turned angles say
static void CL_ViewDragAngles (void)
{
	cl.viewangles[PITCH] = PM_ClampPitch (cl.viewangles[PITCH]);
	VectorCopy (cl.viewangles, cl.refdef.viewangles);
}

/*
===============
CL_CalcViewValues

Sets cl.refdef view values
===============
*/
void CL_CalcViewValues (void)
{
	int			i;
	float		lerp;
	frame_t		*oldframe;
	frame_t		*view_from, *view_to;
	player_state_t	*ps, *ops, *v_ps, *v_ops;
	qboolean	teleported, view_teleported;
	qboolean	using_view_bracket = false;
	float		view_lerp, view_lerpfrac;
	int			dt;
	vec3_t		fwd, up, angs, dir, diff, tmp, endpt, target;
	trace_t		trace;

	/* Step 5a 1.3 + Ablation 6b: exponential per-render-frame prediction-error decay (once per frame, VR/stereo safe).
	 * Use sub-ms sys_frame_exact_ms when cl_phys_smooth is active so 144/240+ Hz error decay never quantizes to integer ms. */
	{
		static int	last_pred_decay_frame = -1;
		if (!cl_paused->value && last_pred_decay_frame != cls.framecount)
		{
			float decay_dt = cls.frametime;
			if (CL_PhysSmoothActive () && sys_frame_exact_ms > 0.0 && sys_frame_exact_ms < 250.0)
				decay_dt = (float)(sys_frame_exact_ms * 0.001);
			last_pred_decay_frame = cls.framecount;
			CL_DecayPredictionError (cl.prediction_error, decay_dt);
		}
	}

	ps = &cl.frame.playerstate;
	oldframe = CL_OldFrame (&teleported);
	ops = &oldframe->playerstate;

	lerp = cl_lerp_move;		// the view's movement between the snapshots (and a little past them, see CL_AddEntities)
	view_from = oldframe;
	view_to = &cl.frame;
	v_ps = ps;
	v_ops = ops;
	view_lerp = lerp;
	view_lerpfrac = cl.lerpfrac;
	view_teleported = teleported;

	// calculate the origin
	if ((cl_predict->value) && !(ps->pmove.pm_flags & (PMF_NO_PREDICTION|PMF_CHASECAM)))
	{	// use predicted values
		for (i=0 ; i<3 ; i++)
		{
			cl.refdef.vieworg[i] = cl.predicted_origin[i] + ops->viewoffset[i] 
				+ lerp * (ps->viewoffset[i] - ops->viewoffset[i])
				- cl.prediction_error[i];
		}
		cl.refdef.vieworg[2] += CL_PredCrouchOffsetZ (ps, ops, lerp, teleported);

		// smooth out stair climbing (sub-ms exact clock when cl_phys_smooth is active)
		if (CL_PhysSmoothActive () && cl_predicted_step_exact_ms > 0.0)
		{
			double now_ms = (cl_predicted_step_now_ms > 0.0) ? cl_predicted_step_now_ms : (Sys_MicroSeconds () * 0.001);
			double delta_ms = now_ms - cl_predicted_step_exact_ms;
			if (delta_ms >= 0.0 && delta_ms < 100.0)
				cl.refdef.vieworg[2] -= (float)(cl.predicted_step * (100.0 - delta_ms) * 0.01);
		}
		else
		{
			unsigned delta = cls.realtime - cl.predicted_step_time;
			if (delta < 100)
				cl.refdef.vieworg[2] -= cl.predicted_step * (100 - delta) * 0.01f;
		}
	}
	else
	{	// just use interpolated values (demo playback, 1P CHASE_EYECAM, 3P chasecam, PMF_NO_PREDICTION)
		qboolean np_step_smooth = (CL_KPXClientOptsAllowed () && !cl_timedemo->value
			&& cls.frame_msec > 0 && cls.frame_msec < 90
			&& cl_clock_smooth && cl_phys_smooth && cl_phys_smooth->value != 0.0f) ? true : false;

		if (cl_clock_smooth && cl_interp_ring && cl_interp_ring->value
			&& CL_KPXClientOptsAllowed () && !cl_timedemo->value
			&& CL_BracketViewFrames (cl_render_time_ms, &view_from, &view_to, &view_lerp, &view_teleported))
		{
			using_view_bracket = true;
			v_ops = &view_from->playerstate;
			v_ps = &view_to->playerstate;
			view_lerpfrac = (view_lerp < 0.0f) ? 0.0f : (view_lerp > 1.0f ? 1.0f : view_lerp);
		}

		if (!np_step_smooth || view_teleported || cl_np_step_servercount != cl.servercount
			|| (cl_np_step_sframe >= 0 && view_to->serverframe < cl_np_step_sframe))
		{
			cl_np_step_servercount = cl.servercount;
			cl_np_step_sframe = view_to->serverframe;
			cl_np_step_amount = 0.0f;
			cl_np_step_start_ms = 0.0;
			cl_np_step_span_dz = 0.0f;
		}
		else if (view_to->serverframe != cl_np_step_sframe)
		{
			double span_start_ms = using_view_bracket ? (double)view_from->servertime
				: (double)(view_to->servertime - cls.frame_msec);
			cl_np_step_span_dz = 0.0f;
			if (cl_render_time_ms >= span_start_ms)
			{
				if (view_from->serverframe == view_to->serverframe - 1
					&& !(v_ps->pmove.pm_flags & PMF_CHASECAM)
					&& (v_ps->pmove.pm_type == PM_NORMAL
						|| (v_ps->pmove.pm_type == PM_FREEZE && v_ps->viewoffset[2] > 1.0f)))
				{
					int step_dz = view_to->kpx_pm_origin[2] - view_from->kpx_pm_origin[2];
					if (step_dz > 63 && step_dz < 160 && (v_ps->pmove.pm_flags & PMF_ON_GROUND))
					{
						float rem = 0.0f;
						if (cl_np_step_amount > 0.0f && cl_np_step_start_ms > 0.0)
						{
							double prev_dt = span_start_ms - cl_np_step_start_ms;
							if (prev_dt >= 0.0 && prev_dt < 100.0)
								rem = (float)(cl_np_step_amount * (100.0 - prev_dt) * 0.01);
						}
						cl_np_step_span_dz = step_dz * 0.125f;
						rem += cl_np_step_span_dz;
						if (rem > 64.0f)
							rem = 64.0f;
						cl_np_step_amount = rem;
						cl_np_step_start_ms = span_start_ms;
					}
				}
				cl_np_step_sframe = view_to->serverframe;
			}
		}

		for (i=0 ; i<2 ; i++)
			cl.refdef.vieworg[i] = view_from->kpx_pm_origin[i]*0.125 + v_ops->viewoffset[i] 
				+ view_lerp * (view_to->kpx_pm_origin[i]*0.125 + v_ps->viewoffset[i] 
				- (view_from->kpx_pm_origin[i]*0.125 + v_ops->viewoffset[i]) );

		if (np_step_smooth && cl_np_step_span_dz > 0.0f)
		{
			/* Pin the ground stair Z jump to post-step origin while lerping viewoffset smoothly;
			 * the 100 ms render-clock offset below owns the entire vertical stair glide. */
			cl.refdef.vieworg[2] = view_to->kpx_pm_origin[2]*0.125 + v_ops->viewoffset[2]
				+ view_lerp * (v_ps->viewoffset[2] - v_ops->viewoffset[2]);
		}
		else
		{
			cl.refdef.vieworg[2] = view_from->kpx_pm_origin[2]*0.125 + v_ops->viewoffset[2]
				+ view_lerp * (view_to->kpx_pm_origin[2]*0.125 + v_ps->viewoffset[2]
				- (view_from->kpx_pm_origin[2]*0.125 + v_ops->viewoffset[2]) );
		}

		if (np_step_smooth && cl_np_step_amount > 0.0f && cl_np_step_start_ms > 0.0)
		{
			double delta_ms = cl_render_time_ms - cl_np_step_start_ms;
			if (delta_ms < 0.0)
				delta_ms = 0.0;
			if (delta_ms < 100.0)
				cl.refdef.vieworg[2] -= (float)(cl_np_step_amount * (100.0 - delta_ms) * 0.01);
			else
			{
				cl_np_step_amount = 0.0f;
				cl_np_step_start_ms = 0.0;
			}
		}
	}

	// if not running a demo or on a locked frame, add the local angle movement
	if ( ps->pmove.pm_type < PM_DEAD && !cl.attractloop )
	{	// use predicted values
		for (i=0 ; i<3 ; i++)
			cl.refdef.viewangles[i] = cl.predicted_angles[i];
	}
	else
	{	// just use interpolated values
		for (i=0 ; i<3 ; i++)
			cl.refdef.viewangles[i] = LerpAngle (v_ops->viewangles[i], v_ps->viewangles[i], view_lerp);
	}

	// cl_async: the kick angles ease from one snapshot's to the next (CL_ViewEase)
	if (!cl_clock_smooth)
		CL_ViewEaseClear ();
	if (!CL_VR_SuppressKick ())
	{
		for (i=0 ; i<3 ; i++)
		{
			if (cl_clock_smooth)
				cl.refdef.viewangles[i] += CL_ViewEase (&view_ease_kick[i], ps->kick_angles[i], teleported, VIEW_EASE_KICK);
			else
				cl.refdef.viewangles[i] += LerpAngle (ops->kick_angles[i], ps->kick_angles[i], lerp);
		}
	}

	if (CL_ViewDragging ())
		CL_ViewDragAngles ();
	else if (cl.attractloop)
	{
		extern float cl_demo_look_angles[2];
		cl.refdef.viewangles[0] += cl_demo_look_angles[0];
		cl.refdef.viewangles[1] += cl_demo_look_angles[1];
		if (cl.refdef.viewangles[0] > 89.0f) cl.refdef.viewangles[0] = 89.0f;
		if (cl.refdef.viewangles[0] < -89.0f) cl.refdef.viewangles[0] = -89.0f;
	}

	AngleVectors (cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);

	// Kingpin: first person flamethrower effects for the local player (a dying player's flame goes on)
	if (view_flame_active && cl_player_entity_ptr && view_flame_ent)
	{
		if (CL_ViewDragging ())
		{	// the view is turned by hand: no new flame comes from it, and the chain is not marked broken for that, so
			// it carries on (is not started again) when the button is let go
			int		renderfx2 = view_flame_ent->renderfx2;

			view_flame_ent->renderfx2 &= ~RF2_FLAMETHROWER;
			CL_FlameThrowerEffects2 (cl_player_entity_ptr, view_flame_ent, 1);
			view_flame_ent->renderfx2 = renderfx2;
			view_flame_was_broken_flag = 0;
		}
		else
			CL_FlameThrowerEffects2 (cl_player_entity_ptr, view_flame_ent, 1);
	}

#ifdef KP_OPTIONAL_RAGDOLL
	{
		qboolean rd_death_cam = (!(ps->pmove.pm_flags & PMF_CHASECAM) && CL_RagdollDeathCamActive (ps)) ? true : false;
		if ((ps->pmove.pm_flags & PMF_CHASECAM) || rd_death_cam)
#else
	if (ps->pmove.pm_flags & PMF_CHASECAM)
#endif
	{	// Kingpin: third person chase camera
		float	dist = cam_dist->value;

		pm_trace_clip_ents = 0;

		if (ps->pmove.pm_type == PM_HOVERCAR_GROUND
			|| ps->pmove.pm_type == PM_BIKE)
		{
			VectorCopy (view_weapon_angles, angs);
			AngleVectors (angs, fwd, NULL, up);
		}
#ifdef KP_OPTIONAL_RAGDOLL
		else if (rd_death_cam)
		{
			/* Clear 1P death roll/ceiling-pitch (e.g. Crash) and frame the ragdoll from slightly above */
			angs[PITCH] = 20.0f;
			angs[YAW] = cl.refdef.viewangles[YAW];
			angs[ROLL] = 0.0f;
			AngleVectors (angs, fwd, NULL, up);
		}
#endif
		else
		{
			VectorCopy (cl.v_forward, fwd);
			VectorCopy (cl.v_up, up);
		}

		if (cam_last_time == -1)
		{
			cam_last_time = cl.time;
			cam_offset[0] = -(fwd[0] * dist);
			cam_offset[1] = -(fwd[1] * dist);
			cam_offset[2] = -(fwd[2] * dist);
			VectorScale (fwd, -1, dir);
		}
		else
		{
			if (dist > 0)
				VectorScale (fwd, -dist, tmp);
			else
				VectorScale (fwd, dist, tmp);
			VectorSubtract (tmp, cam_offset, diff);
			if (cam_last_time > cl.time || (dt = cl.time - cam_last_time) > 1000)
			{
				cam_offset[0] = -(fwd[0] * dist);
				cam_offset[1] = -(fwd[1] * dist);
				cam_offset[2] = -(fwd[2] * dist);
				VectorScale (fwd, -1, dir);
			}
			else
			{
				float cam_step = (dt * 0.001f) * cam_speed->value;
				if (cam_step < 0.0f)
					cam_step = 0.0f;
				else if (cam_step > 1.0f)
					cam_step = 1.0f;
				VectorMA (cam_offset, cam_step, diff, cam_offset);
				VectorNormalize2 (cam_offset, dir);
			}
		}

		if (ps->pmove.pm_type == PM_BIKE)
			cl.refdef.vieworg[2] += 8;

#ifdef KP_OPTIONAL_RAGDOLL
		{
			vec3_t rd_body, rd_anchor;
			if ((ps->pmove.pm_type == PM_DEAD || ps->stats[STAT_HEALTH] <= 0) &&
				rd_joy_actor_position ((uint32_t)(cl.playernum + 1), rd_body))
			{
				float rd_dist = dist;
				if (rd_dist > 0.0f)
				{
					rd_dist = rd_dist * 1.35f + 24.0f;
					if (rd_dist < 105.0f)
						rd_dist = 105.0f;
					if (rd_dist > 180.0f)
						rd_dist = 180.0f;
				}
				VectorCopy (rd_body, rd_anchor);
				rd_anchor[2] += 10.0f;
				if (CM_PointContents (rd_anchor, 0) & CONTENTS_SOLID)
					VectorCopy (rd_body, rd_anchor);
				if (CM_PointContents (rd_anchor, 0) & CONTENTS_SOLID)
					VectorCopy (cl.refdef.vieworg, rd_anchor);

				VectorMA (rd_anchor, rd_dist, dir, endpt);
				endpt[2] += cam_zofs->value + 4.0f;

				pm_trace_clip_ents = 0;
				trace = CL_PMTrace (rd_anchor, cam_hull_mins, cam_hull_maxs, endpt);
				pm_trace_clip_ents = 1;

				VectorSubtract (rd_body, trace.endpos, diff);
				if (VectorNormalize (diff) > 1e-4f)
					vectoangles (diff, cl.refdef.viewangles);
				if (cl.refdef.viewangles[PITCH] < -180)
					cl.refdef.viewangles[PITCH] += 360;
				if (CL_ViewDragging ())
					CL_ViewDragAngles ();
				AngleVectors (cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);

				cam_last_dist = trace.fraction * rd_dist;
				VectorCopy (trace.endpos, cl.refdef.vieworg);
				cam_last_time = cl.time;
			}
			else
			{
				VectorMA (cl.refdef.vieworg, dist, dir, endpt);
				endpt[2] += cam_zofs->value + (rd_death_cam ? 4.0f : -12.0f);

				pm_trace_clip_ents = 0;
				trace = CL_PMTrace (cl.refdef.vieworg, cam_hull_mins, cam_hull_maxs, endpt);
				pm_trace_clip_ents = 1;

				if (rd_death_cam)
				{
					VectorSubtract (cl.refdef.vieworg, trace.endpos, diff);
				}
				else
				{
					VectorMA (cl.refdef.vieworg, 64, fwd, target);
					VectorMA (target, -12, up, target);
					VectorSubtract (target, trace.endpos, diff);
				}
				if (VectorNormalize (diff) > 1e-4f)
					vectoangles (diff, cl.refdef.viewangles);
				if (cl.refdef.viewangles[PITCH] < -180)
					cl.refdef.viewangles[PITCH] += 360;
				if (CL_ViewDragging ())
					CL_ViewDragAngles ();
				AngleVectors (cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);

				cam_last_dist = trace.fraction * dist;
				VectorCopy (trace.endpos, cl.refdef.vieworg);
				cam_last_time = cl.time;
			}
		}
#else
		VectorMA (cl.refdef.vieworg, dist, dir, endpt);
		endpt[2] += cam_zofs->value + -12.0;

		pm_trace_clip_ents = 0;
		trace = CL_PMTrace (cl.refdef.vieworg, cam_hull_mins, cam_hull_maxs, endpt);
		pm_trace_clip_ents = 1;

		VectorMA (cl.refdef.vieworg, 64, fwd, target);
		VectorMA (target, -12, up, target);
		VectorSubtract (target, trace.endpos, diff);
		VectorNormalize (diff);
		vectoangles (diff, cl.refdef.viewangles);
		if (cl.refdef.viewangles[PITCH] < -180)
			cl.refdef.viewangles[PITCH] += 360;
		if (CL_ViewDragging ())
			CL_ViewDragAngles ();
		AngleVectors (cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);

		cam_last_dist = trace.fraction * dist;
		VectorCopy (trace.endpos, cl.refdef.vieworg);
		cam_last_time = cl.time;
#endif
	}
	else
	{
		cam_last_time = -1;
		cam_last_dist = -1.0f;
		if (ps->pmove.pm_type == PM_HOVERCAR_GROUND
			|| ps->pmove.pm_type == PM_BIKE)
		{	// vehicles tilt with the ground
			VectorCopy (view_weapon_angles, cl.refdef.viewangles);
			cl.refdef.viewangles[2] = -cl.refdef.viewangles[2];
			VectorAdd (ps->kick_angles, cl.refdef.viewangles, cl.refdef.viewangles);
			AngleVectors (cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
			cl.refdef.vieworg[2] -= ps->viewoffset[2];
			VectorMA (cl.refdef.vieworg, ps->viewoffset[2], cl.v_up, cl.refdef.vieworg);
		}
	}
#ifdef KP_OPTIONAL_RAGDOLL
	}
#endif

	// interpolate field of view
	{
		const player_state_t *vis_ps = using_view_bracket ? v_ps : ps;
		const player_state_t *vis_ops = using_view_bracket ? v_ops : ops;
		if (cl_clock_smooth)
			cl.refdef.fov_x = CL_ViewEase (&view_ease_fov, vis_ps->fov, view_teleported, 0);
		else
			cl.refdef.fov_x = vis_ops->fov + view_lerpfrac * (vis_ps->fov - vis_ops->fov);
		cl.refdef.fov_x = V_DemoFov (cl.refdef.fov_x);	// cl_demofov (demo playback only)

		// don't interpolate blend color
		for (i=0 ; i<4 ; i++)
			cl.refdef.blend[i] = vis_ps->blend[i];
	}

	if (CL_VR_IsActive ())
	{
		qboolean is_cutscene = (ps->pmove.pm_type == PM_FREEZE) ? true : false;
		qboolean force_cut_rc = (ps->stats[STAT_SWITCH_CAMERA] != 0 || (ps->rdflags & RDF_NOLERP) != 0 || teleported) ? true : false;
		qboolean allow_lean = (!is_cutscene && !(ps->pmove.pm_flags & PMF_CHASECAM) && ps->pmove.pm_type < PM_DEAD && !cl.attractloop
#ifdef KP_OPTIONAL_RAGDOLL
			&& !CL_RagdollDeathCamActive (ps)
#endif
		) ? true : false;
		CL_VR_ApplyCalcViewValues (allow_lean, is_cutscene, force_cut_rc);
	}

	// add the weapon
	if (!(ps->pmove.pm_flags & PMF_CHASECAM) && !CL_ViewDragging ()
#ifdef KP_OPTIONAL_RAGDOLL
		&& !CL_RagdollDeathCamActive (ps)
#endif
	   )
	{
		if (using_view_bracket)
		{
			int view_span_msec = view_to->servertime - view_from->servertime;
			if (view_span_msec <= 0)
				view_span_msec = cls.frame_msec;
			CL_AddViewWeaponEx (v_ps, v_ops, view_lerp, view_lerpfrac, view_to->servertime, view_span_msec);
			CL_KPX_AddViewBag (v_ps, v_ops);
			CL_KPX_AddViewKickLeg (v_ps, v_ops);
		}
		else
		{
			CL_AddViewWeapon (ps, ops);
			CL_KPX_AddViewBag (ps, ops);
			CL_KPX_AddViewKickLeg (ps, ops);
		}
	}
}

/*
===============
CL_AddEntities

Emits all entities, particles, and lights to the refresh
===============
*/
void CL_AddEntities (void)
{
	if (cls.state != ca_active)
		return;

	if (cl_clock_smooth)
	{
		// cl_async + Wave 2 B1: wall-clock [0, 75 ms] interp bias and 25 ms damped dead-reckoning regardless of tickrate.
		int		fm = cls.frame_msec;
		float	extrap = (float)CL_CLOCK_EXTRAP;
		float	interp_bias = CL_InterpAuto_BiasMs ();
		float	low_limit = -(extrap + interp_bias);
		float	ms = (cl.time - (cl.frame.servertime - fm)) + cl_time_frac;

		if (cl_interp_ring && cl_interp_ring->value && CL_KPXClientOptsAllowed ())
		{
			float ring_floor = -(interp_bias > 75.0f ? interp_bias : 75.0f);
			if (low_limit < ring_floor)
				low_limit = ring_floor;
		}
		else if (low_limit < -(float)fm)
		{
			low_limit = -(float)fm;
		}

		if (ms > fm)
		{
			if (cl_showclamp->value)
				Com_Printf ("past snapshot %.1f\n", ms - fm);
			cl_lag_clamp = 1;
		}
		else if (ms < -interp_bias)
		{
			if (cl_showclamp->value)
				Com_Printf ("before snapshot %.1f\n", -ms);
			cl_lag_clamp = -1;
		}
		if (ms > fm + extrap)
			ms = fm + extrap;
		else if (ms < low_limit)
			ms = low_limit;
		cl_render_time_ms = (double)(cl.frame.servertime - fm) + (double)ms;
		cl_lerp_move = ms * CL_FRAME_SCALE;
		if (cl_interp_ring && cl_interp_ring->value && CL_KPXClientOptsAllowed () && cl_lerp_move < 0.0f)
			cl_lerp_move = 0.0f;
		cl.lerpfrac = cl_lerp_move > 1 ? 1 : cl_lerp_move < 0 ? 0 : cl_lerp_move;
	}
	else if (cl.time > cl.frame.servertime)
	{
		if (cl_showclamp->value)
			Com_Printf ("high clamp %i\n", cl.time - cl.frame.servertime);
		cl.time = cl.frame.servertime;
		cl.lerpfrac = 1.0;
		cl_time_frac = 0;
		cl_lag_clamp = 1;
		cl_render_time_ms = (double)cl.frame.servertime;
	}
	else if (cl.time < cl.frame.servertime - cls.frame_msec)
	{
		if (cl_showclamp->value)
			Com_Printf ("low clamp %i\n", cl.frame.servertime-cls.frame_msec - cl.time);
		cl.time = cl.frame.servertime - cls.frame_msec;
		cl.lerpfrac = 0;
		cl_time_frac = 0;
		cl_lag_clamp = -1;
		cl_render_time_ms = (double)(cl.frame.servertime - cls.frame_msec);
	}
	else if (cl_time_frac)
	{	// the exact time of the frame (cl_main.c)
		cl.lerpfrac = 1.0 - (cl.frame.servertime - cl.time - cl_time_frac) * CL_FRAME_SCALE;
		if (cl.lerpfrac > 1)
			cl.lerpfrac = 1;
		else if (cl.lerpfrac < 0)
			cl.lerpfrac = 0;
		cl_render_time_ms = (double)cl.frame.servertime - (double)(1.0f - cl.lerpfrac) * (double)cls.frame_msec;
	}
	else
	{
		cl.lerpfrac = 1.0 - (cl.frame.servertime - cl.time) * CL_FRAME_SCALE;
		cl_render_time_ms = (double)cl.frame.servertime - (double)(1.0f - cl.lerpfrac) * (double)cls.frame_msec;
	}

	if (cl_timedemo->value)
		cl.lerpfrac = 1.0;
	if (!cl_clock_smooth)
		cl_lerp_move = cl.lerpfrac;

//	CL_AddPacketEntities (&cl.frame);
//	CL_AddTEnts ();
//	CL_AddParticles ();
//	CL_AddDLights ();
//	CL_AddLightStyles ();

	CL_AddPacketEntities (&cl.frame);
	CL_AddTEnts ();
	CL_AddParticles ();
	CL_AddParticles2 ();	/* second particle list */
	CL_AddDLights ();
	CL_AddLightStyles ();
	CL_CalcViewValues ();
}



/*
===============
CL_GetEntitySoundOrigin

Called to get the sound spatialization origin
===============
*/
void CL_GetEntitySoundOrigin (int ent, vec3_t org)
{
	centity_t	*old;
	cmodel_t	*cmodel;
	int			i;

	if (ent < 0 || ent >= CL_MAX_EDICTS())
		Com_Error (ERR_DROP, "CL_GetEntitySoundOrigin: bad ent");
	old = &cl_entities[ent];

	if (old->current.number == cl.playernum+1)
	{	// the listener's own sounds are heard at the listener
		VectorCopy (listener_origin, org);
		return;
	}

	VectorCopy (old->lerp_origin, org);

	if (old->current.solid == 31 && old->current.modelindex > 0 && old->current.modelindex < CL_MAX_MODELS())
	{	// bmodel: the point of its box nearest the listener
		cmodel = cl.model_clip[old->current.modelindex];
		if (!cmodel)
			return;
		for (i=0 ; i<3 ; i++)
		{
			if (listener_origin[i] < org[i] + cmodel->mins[i])
				org[i] += cmodel->mins[i];
			else if (listener_origin[i] > org[i] + cmodel->maxs[i])
				org[i] += cmodel->maxs[i];
			else
				org[i] = listener_origin[i];
		}
	}
}
