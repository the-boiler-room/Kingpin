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
// cl_fx.c -- entity effects parsing and management

#include "client.h"
#include "cl_hudfx.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_engine_joy.h"
#endif

/* Data of this file */
cparticle2_t	*weather_particles = NULL;		// cl_numparticles2 entries (dynamically sized)
char	weather_particles2[4096];	/* unused */
cparticle2_t	*active_weather_particles;
cparticle2_t	*free_weather_particles;

void CL_LogoutEffect (vec3_t org, int type);
void CL_ItemRespawnParticles (vec3_t org);

static vec3_t avelocities [NUMVERTEXNORMALS];

extern	struct model_s	*cl_mod_smoke;
extern	struct model_s	*cl_mod_flash;

/*
==============================================================

LIGHT STYLE MANAGEMENT

==============================================================
*/

typedef struct
{
	int		length;
	float	value[3];
	float	map[MAX_QPATH];
} clightstyle_t;

clightstyle_t	cl_lightstyle[MAX_LIGHTSTYLES];
int			lastofs;

/*
================
CL_ClearLightStyles
================
*/
void CL_ClearLightStyles (void)
{
	memset (cl_lightstyle, 0, sizeof(cl_lightstyle));
	lastofs = -1;
}

/*
================
CL_RunLightStyles
================
*/
void CL_RunLightStyles (void)
{
	int		ofs;
	int		i;
	clightstyle_t	*ls;

	ofs = cl.time / 100;
	if (ofs == lastofs)
		return;
	lastofs = ofs;

	for (i=0,ls=cl_lightstyle ; i<MAX_LIGHTSTYLES ; i++, ls++)
	{
		if (!ls->length)
		{
			ls->value[0] = ls->value[1] = ls->value[2] = 1.0;
			continue;
		}
		if (ls->length == 1)
			ls->value[0] = ls->value[1] = ls->value[2] = ls->map[0];
		else
			ls->value[0] = ls->value[1] = ls->value[2] = ls->map[ofs%ls->length];
	}
}


void CL_SetLightstyle (int i)
{
	char	*s;
	int		j, k;

	s = cl.configstrings[i+CL_CS_LIGHTS()];

	j = strlen (s);
	if (j >= MAX_QPATH)
		Com_Error (ERR_DROP, "svc_lightstyle length=%i", j);

	cl_lightstyle[i].length = j;

	for (k=0 ; k<j ; k++)
		cl_lightstyle[i].map[k] = (float)(s[k]-'a')/(float)('m'-'a');
}

/*
================
CL_AddLightStyles
================
*/
void CL_AddLightStyles (void)
{
	int		i;
	clightstyle_t	*ls;

	for (i=0,ls=cl_lightstyle ; i<MAX_LIGHTSTYLES ; i++, ls++)
		V_AddLightStyle (i, ls->value[0], ls->value[1], ls->value[2]);
}

/*
==============================================================

DLIGHT MANAGEMENT

==============================================================
*/

cdlight_t		cl_dlights[MAX_DLIGHTS];
int				cl_hmg_flash_time = -10000;

int CL_HMGFlashActive (void)
{
	static cvar_t	*cv_hmg_muzzle;
	int				dt;

	if (!cv_hmg_muzzle)
		cv_hmg_muzzle = Cvar_Get ("cl_hmg_muzzle", "1", CVAR_ARCHIVE);
	if (!cv_hmg_muzzle || !cv_hmg_muzzle->value)
		return 0;
	dt = cl.time - cl_hmg_flash_time;
	return (dt >= 0 && dt <= 55) ? 1 : 0;
}

static qboolean CL_HasHmgSingleSfx (void)
{
	static cvar_t	*cv_ext_audio;

	if (FS_LoadFile ("sound/weapons/hmg/single.wav", NULL) >= 0)
		return true;
	if (FS_LoadFile ("sound/weapons/hmg/single.ogg", NULL) >= 0)
		return true;
	if (!cv_ext_audio)
		cv_ext_audio = Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
	if (cv_ext_audio && cv_ext_audio->value && FS_LoadFile ("sound/weapons/hmg/single.mp3", NULL) >= 0)
		return true;
	return false;
}

/*
================
CL_ClearDlights
================
*/
void CL_ClearDlights (void)
{
	memset (cl_dlights, 0, sizeof(cl_dlights));
	cl_hmg_flash_time = -10000;
}

/*
===============
CL_AllocDlight

===============
*/
cdlight_t *CL_AllocDlight (int key)
{
	int		i;
	cdlight_t	*dl;

// first look for an exact key match
	if (key)
	{
		dl = cl_dlights;
		for (i=0 ; i<MAX_DLIGHTS ; i++, dl++)
		{
			if (dl->key == key)
			{
				memset (dl, 0, sizeof(*dl));
				dl->key = key;
				return dl;
			}
		}
	}

// then look for anything else
	dl = cl_dlights;
	for (i=0 ; i<MAX_DLIGHTS ; i++, dl++)
	{
		if (dl->die < cl.time)
		{
			memset (dl, 0, sizeof(*dl));
			dl->key = key;
			return dl;
		}
	}

	dl = &cl_dlights[0];
	memset (dl, 0, sizeof(*dl));
	dl->key = key;
	return dl;
}

/*
===============
CL_RunDLights

===============
*/
void CL_RunDLights (void)
{
	int			i;
	cdlight_t	*dl;

	dl = cl_dlights;
	for (i=0 ; i<MAX_DLIGHTS ; i++, dl++)
	{
		if (!dl->radius)
			continue;
		
		if (dl->die < cl.time)
		{
			dl->radius = 0;
			continue;
		}
		dl->radius -= cls.frametime*dl->decay;
		if (dl->radius < 0)
			dl->radius = 0;
	}
}



/*
==============================================================

PARTICLE MANAGEMENT

==============================================================
*/

/*
// THIS HAS BEEN RELOCATED TO CLIENT.H
typedef struct particle_s
{
	struct particle_s	*next;

	float		time;

	vec3_t		org;
	vec3_t		vel;
	vec3_t		accel;
	float		color;
	float		colorvel;
	float		alpha;
	float		alphavel;
} cparticle_t;


#define	PARTICLE_GRAVITY	40
*/

cparticle_t	*active_particles, *free_particles;

cparticle_t	*particles = NULL;
int			cl_numparticles = 0;
int			cl_numparticles2 = 0;


/*
===============
CL_ClearParticles
===============
*/
void CL_ClearParticles (void);

/*
==============
CL_ParseMuzzleFlash
==============
*/
void CL_ParseMuzzleFlash (void)
{
	vec3_t		fv, rv;
	cdlight_t	*dl;
	int			i, weapon;
	centity_t	*pl;
	int			silenced;
	float		volume;
	char		soundname[64];

	i = (unsigned short)MSG_ReadShort (&net_message);
	if (i < 1 || i >= CL_MAX_EDICTS())
		Com_Error (ERR_DROP, "CL_ParseMuzzleFlash: bad entity");

	weapon = MSG_ReadByte (&net_message);
	silenced = weapon & MZ_SILENCED;
	weapon &= ~MZ_SILENCED;

	pl = &cl_entities[i];

	dl = CL_AllocDlight (i);
	VectorCopy (pl->current.origin,  dl->origin);
	AngleVectors (pl->current.angles, fv, rv, NULL);
	VectorMA (dl->origin, 18, fv, dl->origin);
	VectorMA (dl->origin, 16, rv, dl->origin);
	if (silenced)
		dl->radius = 300 + (rand()&31);
	else
		dl->radius = 500 + (rand()&31);
	dl->minlight = 32;
	dl->die = cl.time;

	// Kingpin: a slightly random default colour (a flash with no colour of its own keeps it)
	dl->color[0] = 1.0 - rand() * (0.1 / 32767.0);
	dl->color[1] = 0.4 + rand() * (0.2 / 32767.0);
	dl->color[2] = 0;

	if (silenced)
		volume = 0.2;
	else
		volume = 1;

	CL_Reload_ObserveMuzzleFlash (i);
	if (i == cl.playernum + 1)
		CL_Hurt_RecordMuzzle (i, pl->current.origin, pl->current.angles, weapon, true);
	else
	{
		vec3_t hang;
		VectorCopy (pl->current.angles, hang);
		hang[0] *= 3.0f;
		CL_Hurt_RecordMuzzle (i, pl->current.origin, hang, weapon, false);
	}

#ifdef KP_OPTIONAL_RAGDOLL
	if (i == cl.playernum + 1)
	{
		vec3_t eye, ang;
		if (!cl.attractloop && cl_predict->value && cl.frame.valid)
		{
			VectorAdd (cl.predicted_origin, cl.frame.playerstate.viewoffset, eye);
			VectorCopy (cl.viewangles, ang);
		}
		else if (cl.frame.valid)
		{
			eye[0] = cl.frame.kpx_pm_origin[0] * 0.125f + cl.frame.playerstate.viewoffset[0];
			eye[1] = cl.frame.kpx_pm_origin[1] * 0.125f + cl.frame.playerstate.viewoffset[1];
			eye[2] = cl.frame.kpx_pm_origin[2] * 0.125f + cl.frame.playerstate.viewoffset[2];
			VectorCopy (cl.frame.playerstate.viewangles, ang);
		}
		else
		{
			VectorCopy (pl->current.origin, eye);
			eye[2] += 22.0f;
			VectorCopy (pl->current.angles, ang);
			ang[0] *= 3.0f;
		}
		rd_joy_muzzleflash (i, eye, ang, weapon, silenced, 1);
	}
	else
	{
		vec3_t ang;
		VectorCopy (pl->current.angles, ang);
		ang[0] *= 3.0f;
		rd_joy_muzzleflash (i, pl->current.origin, ang, weapon, silenced, 0);
	}
#endif

	switch (weapon)
	{
	case MZ_BLACKJACK_SWING:
		dl->radius = 1;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/melee/swing.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_CROWBAR_SWING:
		dl->radius = 1;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/melee/swing.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_BLACKJACK_HIT:
	case MZ_CROWBAR_HIT:
		dl->radius = 1;
		break;
	case MZ_SPISTOL:
		dl->color[0] = 1;dl->color[1] = 0.6;dl->color[2] = 0.23;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/pistol/silencer.wav"), volume, ATTN_STATIC, 0);
		break;
	case MZ_PISTOL:
		dl->color[0] = 1;dl->color[1] = 0.6;dl->color[2] = 0.23;
		Com_sprintf(soundname, sizeof(soundname), "weapons/pistol/pistola%i.wav", (rand() % 4) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0);
		break;
	case MZ_PISTOL_DAMAGE_MOD:
		dl->color[0] = 1;dl->color[1] = 0.6;dl->color[2] = 0.23;
		Com_sprintf(soundname, sizeof(soundname), "weapons/pistol/pistolf%i.wav", (rand() % 4) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0);
		break;
	case MZ_BLASTER:
		dl->color[0] = 1;dl->color[1] = 1;dl->color[2] = 0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/blastf1a.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_BLUEHYPERBLASTER:
		dl->color[0] = 0;dl->color[1] = 0;dl->color[2] = 1;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/hyprbf1a.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_HYPERBLASTER:
		dl->color[0] = 1;dl->color[1] = 1;dl->color[2] = 0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/hyprbf1a.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_MACHINEGUN:
		dl->color[0] = 1;dl->color[1] = 0.6;dl->color[2] = 0.23;
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0);
		break;
	case MZ_SHOTGUN:
		dl->color[0] = 1;dl->color[1] = 0.6;dl->color[2] = 0.23;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/shotgun/shotgf1b.wav"), volume, ATTN_NORM, 0);
		S_StartSound (NULL, i, CHAN_AUTO,   S_RegisterSound("weapons/shotgun/shotgr1b.wav"), volume, ATTN_NORM, 0.1);
		break;
	case MZ_SSHOTGUN:
		dl->color[0] = 1;dl->color[1] = 1;dl->color[2] = 0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/shotgun/sshotf1b.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_CHAINGUN1:
		dl->radius = 200 + (rand()&31);
		dl->color[0] = 1;dl->color[1] = 0.25;dl->color[2] = 0;
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0);
		break;
	case MZ_CHAINGUN2:
		dl->radius = 225 + (rand()&31);
		dl->color[0] = 1;dl->color[1] = 0.5;dl->color[2] = 0;
		dl->die = cl.time  + 0.1;	// long delay
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0);
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0.05);
		break;
	case MZ_CHAINGUN3:
		dl->radius = 250 + (rand()&31);
		dl->color[0] = 1;dl->color[1] = 1;dl->color[2] = 0;
		dl->die = cl.time  + 0.1;	// long delay
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0);
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0.033);
		Com_sprintf(soundname, sizeof(soundname), "weapons/machinegun/machgf%ib.wav", (rand() % 5) + 1);
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound(soundname), volume, ATTN_NORM, 0.066);
		break;
	case MZ_BARMACHINEGUN:
	case MZ_BARMACHINEGUN2:
		dl->color[0] = 1;dl->color[1] = 0.6;dl->color[2] = 0.23;
		{
			static cvar_t	*cv_hmg_muzzle;
			static cvar_t	*cv_hmg_sfx;

			if (!cv_hmg_muzzle)
				cv_hmg_muzzle = Cvar_Get ("cl_hmg_muzzle", "1", CVAR_ARCHIVE);
			if (!cv_hmg_sfx)
				cv_hmg_sfx = Cvar_Get ("cl_hmg_sfx", "1", CVAR_ARCHIVE);
			if (cv_hmg_muzzle && cv_hmg_muzzle->value)
				dl->die = cl.time + 55;
			if (i == cl.playernum + 1)
				cl_hmg_flash_time = cl.time;
			if (cv_hmg_sfx && cv_hmg_sfx->value && CL_HasHmgSingleSfx ())
				S_StartSound (NULL, i, CHAN_AUTO, S_RegisterSound("weapons/hmg/single.wav"), volume, ATTN_NORM, 0);
			else if (weapon == MZ_BARMACHINEGUN)
				S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/hmg/hmg.wav"), volume, ATTN_NORM, 0);
		}
		break;
	case MZ_RAILGUN:
		dl->color[0] = 0.5;dl->color[1] = 0.5;dl->color[2] = 1.0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/railgf1a.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_ROCKET:
		dl->color[0] = 1;dl->color[1] = 0.5;dl->color[2] = 0.2;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/rocket_launcher/rl_fire.wav"), volume, ATTN_NORM, 0);
		break;
	case MZ_GRENADE:
		dl->color[0] = 1;dl->color[1] = 0.5;dl->color[2] = 0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("weapons/grenade_launcher/gl_fire.wav"), volume, ATTN_NORM, 0);
		break;

	case MZ_LOGIN:
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("misc/tele1.wav"), 1, ATTN_NORM, 0);
		break;
	case MZ_LOGOUT:
		dl->color[0] = 1;dl->color[1] = 0; dl->color[2] = 0;
		dl->die = cl.time + 1.0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("misc/tele1.wav"), 1, ATTN_NORM, 0);
		CL_LogoutEffect (pl->current.origin, weapon);
		break;
	case MZ_RESPAWN:
		dl->color[0] = 1;dl->color[1] = 1; dl->color[2] = 0;
		dl->die = cl.time + 1.0;
		S_StartSound (NULL, i, CHAN_WEAPON, S_RegisterSound("misc/tele1.wav"), 1, ATTN_NORM, 0);
		CL_LogoutEffect (pl->current.origin, weapon);
		break;
	}

	if (!Com_ServerState ())
		dl->radius *= 0.3;
}


/*
==============
CL_ParseMuzzleFlash2
==============
*/
void CL_ParseMuzzleFlash2 (void) 
{
	int			ent;
	int			flash;
	vec3_t		origin;
	cdlight_t	*dl;
	vec3_t		forward, right;

	ent = (unsigned short)MSG_ReadShort (&net_message);
	if (ent < 1 || ent >= CL_MAX_EDICTS())
		Com_Error (ERR_DROP, "CL_ParseMuzzleFlash2: bad entity");

	flash = MSG_ReadByte (&net_message);

	// locate the origin
	AngleVectors (cl_entities[ent].current.angles, forward, right, NULL);
	VectorCopy (cl_entities[ent].current.origin, origin);

	CL_Hurt_RecordMuzzle (ent, cl_entities[ent].current.origin, cl_entities[ent].current.angles, -100 - flash, false);

#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_muzzleflash (ent, cl_entities[ent].current.origin, cl_entities[ent].current.angles, -100 - flash, 0, 0);
#endif

	dl = CL_AllocDlight (ent);
	VectorCopy (origin,  dl->origin);
	dl->radius = 200 + (rand()&31);
	dl->minlight = 32;
	dl->die = cl.time;

	dl->color[0] = 1.0 - rand() * 3.0518509475997192e-06;dl->color[1] = rand() * 6.1037018951994385e-06 + 0.4;dl->color[2] = 0;
}

void CL_ParseMuzzleFlash3 (void)
{
	int		i;
	char	name[128];

	i = (unsigned short)MSG_ReadShort (&net_message);
	if (i < 1 || i >= CL_MAX_EDICTS())
		Com_Error (ERR_DROP, "CL_ParseMuzzleFlash3: bad entity");

	switch (MSG_ReadByte (&net_message))
	{
	case 1:
		switch (rand() % 4)
		{
		case 0:
			S_StartSound (NULL, i, 0, S_RegisterSound ("weapons/bullethit_tin.wav"), 1, 1, 0.1f);
			break;
		case 1:
			S_StartSound (NULL, i, 0, S_RegisterSound ("weapons/bullethit_tin2.wav"), 1, 1, 0.1f);
			break;
		case 2:
			S_StartSound (NULL, i, 0, S_RegisterSound ("weapons/bullethit_tin3.wav"), 1, 1, 0.1f);
			break;
		case 3:
			Com_sprintf (name, sizeof(name), "weapons/ric%d.wav", rand() % 3 + 1);
			S_StartSound (NULL, i, 0, S_RegisterSound (name), 1, 1, 0.1f);
			break;
		}
		break;
	}
}


/*
===============
CL_AddDLights

===============
*/
void CL_AddDLights (void)
{
	int			i;
	cdlight_t	*dl;

	dl = cl_dlights;

	for (i=0 ; i<MAX_DLIGHTS ; i++, dl++)
		{
			if (!dl->radius)
				continue;
			V_AddLight (dl->origin, dl->radius,
				dl->color[0], dl->color[1], dl->color[2]);
		}
	}


void CL_FreeParticles (void)
{
	active_particles = NULL;
	free_particles = NULL;
	active_weather_particles = NULL;
	free_weather_particles = NULL;
	free (particles);
	particles = NULL;
	cl_numparticles = 0;
	free (weather_particles);
	weather_particles = NULL;
	cl_numparticles2 = 0;
}

/*
===============
CL_ClearParticles
===============
*/
void CL_ClearParticles (void)
{
	extern cspark_t cl_sparks[256];	/* 256 x 0x90 element pool (0x9000 bytes) cleared with the particle lists; filled by CL_SpawnSpark, walked by CL_UpdateSparks */
	extern cparticle2_t *weather_particles;	/* weather particle pool (snow/rain; stride 0x48) */
	extern int cl_numparticles2;		/* its size */
	extern cparticle2_t *free_weather_particles;	/* its free list head */
	int		i;
	int		ext = (kp_extlimits_world && kp_extlimits_world->value != 0) ? 1 : 0;
	int		want_p = ext ? 32768 : MAX_PARTICLES;
	int		want_p2 = ext ? 32768 : 6000;

	if (!particles || cl_numparticles != want_p)
	{
		cparticle_t *p = (cparticle_t *)realloc (particles, (size_t)want_p * sizeof(cparticle_t));
		if (!p)
			Com_Error (ERR_FATAL, "CL_ClearParticles: out of memory (%i particles)", want_p);
		particles = p;
		cl_numparticles = want_p;
	}
	if (!weather_particles || cl_numparticles2 != want_p2)
	{
		cparticle2_t *p2 = (cparticle2_t *)realloc (weather_particles, (size_t)want_p2 * sizeof(cparticle2_t));
		if (!p2)
			Com_Error (ERR_FATAL, "CL_ClearParticles: out of memory (%i weather particles)", want_p2);
		weather_particles = p2;
		cl_numparticles2 = want_p2;
	}

	memset (cl_sparks, 0, sizeof(cl_sparks));
	
	free_particles = &particles[0];
	active_particles = NULL;

	for (i=0 ; i<cl_numparticles ; i++)
	{
		particles[i].next = (i + 1 < cl_numparticles) ? &particles[i+1] : NULL;
		particles[i].type = 0;
	}

	active_weather_particles = NULL;
	free_weather_particles = &weather_particles[0];
	for (i=0 ; i<cl_numparticles2 ; i++)
	{
		weather_particles[i].next = (i + 1 < cl_numparticles2) ? &weather_particles[i+1] : NULL;
		weather_particles[i].type = 0;
	}
}


/*
===============
CL_ParticleEffect

Wall impact puffs
===============
*/
void CL_ParticleEffect (vec3_t org, vec3_t dir, int color, int count)
{
	int			i, j;
	cparticle_t	*p;
	float		d;

	for (i=0 ; i<count ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = color + (rand()&7);

		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j];
			p->vel[j] = crand()*10;
		}
		p->vel[2] *= 0.5;

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -1.0 / (0.5 + frand()*0.3);
	}
}


/*
===============
CL_ParticleEffect2
===============
*/
void CL_ParticleEffect2 (vec3_t org, vec3_t dir, int color, int count)
{
	int			i, j;
	cparticle_t	*p;
	float		d;

	for (i=0 ; i<count ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = color;

		d = rand()&7;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j] + ((rand()&7)-4) + d*dir[j];
			p->vel[j] = crand()*20;
		}

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -1.0 / (0.5 + frand()*0.3);
	}
}


// RAFAEL
/*
===============
CL_ParticleEffect3
===============
*/
void CL_ParticleEffect3 (vec3_t org, vec3_t dir, int color, int count)
{
	int			i, j;
	cparticle_t	*p;
	float		d;

	for (i=0 ; i<count ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = color;

		d = rand()&7;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j] + ((rand()&7)-4) + d*dir[j];
			p->vel[j] = crand()*20;
		}

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -1.0 / (0.5 + frand()*0.3);
	}
}

cspark_t *CL_SpawnSpark (vec3_t pos, vec3_t vel, float a, float b)
{
	extern cspark_t	cl_sparks[256];
	extern void MakeNormalVectors (vec3_t forward, vec3_t right, vec3_t up);
	cspark_t	*p;
	int			i;

	i=0;
	for (;;) {
		if (!(i<256)) break;
		if (cl_sparks[i].active == 0)
		{
		p = &cl_sparks[i];
		if (!p)
			return NULL;
		VectorCopy (vel, p->vel);
		VectorNormalize2 (p->vel, p->dir);
		p->org[0] = p->dir[0] + pos[0];
		p->org[1] = p->dir[1] + pos[1];
		p->org[2] = p->dir[2] + pos[2];
		VectorCopy (p->org, p->oldorg);
		p->life = a;
		p->fade = b;
		p->age = 0;
		p->time = cl.time;
		p->active = 1;
		p->alpha_start = 1;
		p->alpha_end = 0;
		MakeNormalVectors (p->dir, p->right, p->up);
		p->spin[0] = 0;
		p->spin[1] = 0;
		p->spin[2] = 0;
		p->spinspeed = 1;
		p->spinflags = 1;
		p->gravity = 400;
		p->ptype = 0x32;
		p->size = 1;
		p->bounce = 1.9;
		p->light = 0;
		p->spritegrow = 0;
		return p;
		}
	
		i++;
	
	}
	return NULL;
}

void CL_UpdateSparks (void)
{
	/* Kingpin: walks the 256 cl_sparks elements (0x90 bytes each), moves them with a bounce trace,
	   adds a dlight for the bright ones and emits trail particles / sprites along the path (spinflags: 1 = spin
	   around right/up, 2 = spin the velocity too; ptype 0x34 = sprite trail). */
	extern cspark_t	cl_sparks[256];
	static float	lasttime;
	extern cparticle_t	*free_particles;
	extern cparticle_t	*active_particles;
	float			t, frametime;
	vec3_t			viewpos, pos;
	cspark_t		*s;
	trace_t			tr;
	float			speed, speed2, dot, v;
	float backoff, change;
	float			movedist, step, d, d2, scale, sz, frac, tt, f;
	cparticle_t		*p;
	int				j;
	int				ii;

	t = cl.time * 0.001;
	if (t < lasttime)
	{
		lasttime = t;
		return;
	}
	if (t == lasttime)
		return;

	VectorCopy (cl.refdef.vieworg, viewpos);
	if ((frametime = t - lasttime) > 0.05)
		frametime = 0.05f;
	lasttime = t;

	for (ii = 0 ; ii < 256 ; ii++)
	{
		s = &cl_sparks[ii];
		if (!s->active)
			continue;

		if (s->light > 0 && s->spin[0] == 0 && s->life > 0.2)
		{
			if (s->alpha_start * ((s->life - *(float *)&s->age) / s->life) * 32 > 8)
				V_AddLight (s->org, s->alpha_start * ((s->life - *(float *)&s->age) / s->life * s->light), 1.0f, 0.954f, 0.66f);
		}

		if (s->gravity != 0)
			s->vel[2] = s->vel[2] - frametime * s->gravity;	/* gravity = gravity */

		speed = VectorNormalize2 (s->vel, s->dir);
		VectorMA (s->org, frametime, s->vel, s->org);
		tr = CL_PMTrace (s->oldorg, vec3_origin, vec3_origin, s->org);

		if (s->bounce != 0 && tr.fraction < 1)
		{
			// bounce
			backoff = DotProduct (s->vel, tr.plane.normal) * s->bounce;
			for (j=0 ; j<3 ; j++)
			{
				change = tr.plane.normal[j]*backoff;
				s->vel[j] = s->vel[j] - change;
				if (s->vel[j] > -0.1 && s->vel[j] < 0.1)
					s->vel[j] = 0;
			}
			speed2 = VectorNormalize2 (s->vel, s->dir);
			if (speed2 < 1)
			{
				s->active = 0;
				continue;
			}
			if (speed2 > speed)
				VectorScale (s->dir, speed, s->vel);
			s->org[0] = tr.endpos[0] + tr.plane.normal[0];
			s->org[1] = tr.endpos[1] + tr.plane.normal[1];
			s->org[2] = tr.endpos[2] + tr.plane.normal[2];
		}
		else if (tr.startsolid || tr.allsolid || tr.fraction < 1)
		{
			s->active = 0;
			continue;
		}

		if (s->spin[1] != 0)
			s->spin[0] = frametime * s->spin[1] + s->spin[0];

		movedist = VectorDistance (s->org, s->oldorg);
		d = VectorDistance (viewpos, s->org);
		if (d > 128)
		{
			if (d > 1024)
				f = 4.5f;
			else
				f = (d - 128) * 0.00052083336f * 4.5 + 0.3;
		}
		else
			f = 0.3f;
		step = f * s->size;
		{
			double	tmp = movedist / (600.0 / (1.0 / frametime));
			if (tmp > step)
				step = tmp;
		}
		if (movedist * 0.05f > step)
			step = movedist * 0.05f;

		VectorCopy (s->oldorg, pos);
		d2 = VectorDistance (s->org, viewpos);
		if (d2 < 512)
			scale = 1.0f;
		else
		{
			scale = (d2 - 512) * 0.0009765625f + 1.0f;
			if (scale > 10)
				scale = 10;
		}

		if (step > movedist)
			step = movedist;
		if (step == 0)
			step = 1.0f;

		tt = step;
		while (tt <= movedist)
		{
			{
				VectorMA (pos, step, s->dir, pos);
				p = free_particles;
				if (!p)
				{
					tt = movedist;
					break;
				}

				if (s->ptype == 0x34)
				{
					// sprite trail
					frac = (s->life - (tt / movedist * frametime + *(float *)&s->age)) / s->life;
					sz = (s->size * 0.5f) * scale;
					if (sz < 0.5)
						sz = 0.5f;
					else if (sz > 2.0f)
						sz = 2.0f;
					if (d2 >= 128)
					{
						if (s->spritegrow == 0)
							re.SFXSpritesNew (0x6E, 0x400, pos, vec3_origin, 0, ((frand () + 1.0) * 0.5) * (frac * s->fade), 1.0f, 1.0f, 0, sz + sz, (frac * 20.0f + 2.0f) * sz, sz * 2.4, (frac * 24.0 + 2.4) * sz);
						else
							re.SFXSpritesNew (0x6E, 0x400, pos, vec3_origin, 0, ((frand () + 1.0) * 0.5) * (frac * s->fade), 1.0f, 1.0f, 0, sz, (frac * s->spritegrow * 2 + 1.0f) * sz, sz * 1.2, ((double)frac * s->spritegrow * 2.4 + 1.2) * sz);
					}
				}
				else
				{
					free_particles = p->next;
					p->next = active_particles;
					active_particles = p;
					p->type = s->ptype;
					p->time = (float)(s->time - (int)((tt / movedist * frametime + *(float *)&s->age) * -1000.0));
					p->color = 0;
					p->alpha = (s->life - (tt / movedist * frametime + *(float *)&s->age)) / s->life * (s->alpha_start - s->alpha_end) + s->alpha_end;
					p->accel[0] = p->accel[1] = 0;
					p->accel[2] = 0;
					p->alphavel = -1.0 / s->fade;
					VectorCopy (pos, p->org);
					VectorCopy (vec3_origin, p->vel);
					if (s->spin[0] != 0)
					{
						float	c, sn;

						s->spin[2] = s->spinspeed * s->size * 0.3 + s->spin[2];
						c = cos (s->spin[2]);
						sn = sin (s->spin[2]);
						if (s->spinflags & 1)
						{
							VectorMA (p->org, c * s->spin[0], s->right, p->org);
							VectorMA (p->org, sn * s->spin[0], s->up, p->org);
						}
						if (s->spinflags & 2)
						{
							VectorMA (p->vel, c * s->spin[0] * (1.0 / s->fade), s->right, p->vel);
							VectorMA (p->vel, sn * s->spin[0] * (1.0 / s->fade), s->up, p->vel);
						}
					}
					p->life = 0;
				}

				tt = tt + step;
			}
		}

		VectorMA (s->oldorg, tt - step, s->dir, s->org);
		*(float *)&s->age = frametime + *(float *)&s->age;
		VectorCopy (s->org, s->oldorg);
		if (s->life < *(float *)&s->age)
			s->active = 0;
	}
}

/* TE_METAL_SPARKS: 1..6 sparks along dir. */
void CL_MetalSparks (vec3_t org, vec3_t dir, int count)
{
	vec3_t	vel;
	vec3_t	pos;
	int		i, j;
	cspark_t	*p;

	for (i=0 ; i<count ; i++)
	{
		for (j=0 ; j<3 ; j++)
			vel[j] = (frand()*300 + 200) * dir[j] * 0.5;
		for (j=0 ; j<3 ; j++)
			pos[j] = org[j] + dir[j];

		p = CL_SpawnSpark (pos, vel, frand()*0.6400000000000001, 0.1f);
		if (p)
		{
			p->light = 32;
			CL_SpawnSpark (pos, vel, 0.2f, 0.05f);
			CL_SpawnSpark (pos, vel, 0.2f, 0.05f);
		}
	}
}

void CL_RailSparks (vec3_t start, vec3_t end, vec3_t dir2)
{
	vec3_t	vel, dir, pos, v16, v32;
	int		i, j, n;
	cspark_t	*p;

	VectorSubtract (end, start, dir);
	VectorNormalize (dir);
	VectorScale (dir, 16, v16);
	VectorScale (dir, 32, v32);
	VectorCopy (start, pos);

	n = rand()%3 + 2;
	for (i=0 ; i<n ; i++)
	{
		VectorCopy (dir, vel);
		for (j=0 ; j<2 ; j++)
			vel[j] += ((rand()%20) - 10) * 0.03;
		VectorScale (vel, 200, vel);
		p = CL_SpawnSpark (pos, vel, frand() + 0.5, 0.5f);
		if (!p)
			return;
		p->spin[0] = 0.4f;
		p->gravity = 200;
		p->size = 1;
		p->ptype = 0x33;
		p->spinspeed = 0.5f;
		p->spinflags = 3;
		p->spin[1] = (1.0 / p->life) * -0.4;
	}

	n = rand()%4 + 3;
	for (i=0 ; i<n ; i++)
	{
		VectorCopy (dir2, vel);
		for (j=0 ; j<2 ; j++)
			vel[j] += ((rand()%20) - 10) * 0.03;
		VectorScale (vel, 300, vel);
		p = CL_SpawnSpark (end, vel, frand() + 0.5, 0.1f);
		if (!p)
			return;
		p->spin[0] = 0.4f;
		p->gravity = 200;
		p->size = 1;
		p->ptype = 0x33;
		p->spinspeed = 0.5f;
		p->spinflags = 3;
		p->spin[1] = (1.0 / p->life) * -0.4;
	}
}

/* Spark spray: count sparks from org, scattered around dir, each with a random life scale. */
void CL_ExplosionSparks (vec3_t org, vec3_t dir, int count, float speed, float lifea, float lifeb, float gravity, float spritegrow)
{
	vec3_t		vel;
	int			i, j;
	float		scale;
	cspark_t	*p;

	for (i=0 ; i<count ; i++)
	{
		scale = (frand() + 1.0) * 0.5;
		VectorCopy (dir, vel);
		for (j=0 ; j<3 ; j++)
			vel[j] += ((rand()%20) - 10) * 0.1;
		if (dir[2] == 1.0)
			vel[2] = (dir[2] - 0.5) + (rand()%20) * 0.05;
		VectorScale (vel, speed, vel);
		rand ();
		p = CL_SpawnSpark (org, vel, scale*lifea, scale*lifeb);
		if (!p)
			return;
		p->spin[0] = 0;
		p->gravity = gravity;
		p->size = 2;
		p->ptype = 0x34;
		p->spritegrow = spritegrow;
		p->bounce = 1.1f;
	}
}

/* TE_SNOW: takes a node from the weather pool; slow fall (-50), alpha 0.4. */
void CL_AddSnowParticle (vec3_t org, float top, float floorz)
{
	extern cparticle2_t *free_weather_particles;	/* free list head of the weather particle pool */
	cparticle2_t	*p;

	if (!free_weather_particles)
		return;
	p = free_weather_particles;
	free_weather_particles = p->next;
	p->next = active_weather_particles;
	active_weather_particles = p;

	p->time = cl.time;
	p->color = (rand()&7) + 10;
	VectorCopy (org, p->org);
	p->vel[0] = p->vel[1] = 0;
	p->vel[2] = -50;
	VectorClear (p->accel);
	p->alpha = 0.4f;
	p->alphavel = 0;
	p->top = top;
	p->floorz = floorz;
}

/* TE_RAIN: fast fall (-225, accel -20), alpha 0.25.  Callers pass a 4th argument (the TE_RAIN message's 5th short); it is ignored. */
void CL_AddRainParticle (vec3_t org, float top, float floorz, int unused)
{
	extern cparticle2_t *free_weather_particles;	/* free list head of the weather particle pool */
	cparticle2_t	*p;

	if (!free_weather_particles)
		return;
	p = free_weather_particles;
	free_weather_particles = p->next;
	p->next = active_weather_particles;
	active_weather_particles = p;

	p->time = cl.time;
	p->color = (rand()&7) + 10;
	VectorCopy (org, p->org);
	p->vel[0] = p->vel[1] = 0;
	p->vel[2] = -225;
	p->accel[0] = p->accel[1] = 0;
	p->accel[2] = -20;
	p->alpha = 0.25f;
	p->alphavel = 0;
	p->top = top;
	p->floorz = floorz;
	p->type = 0;
}

void CL_BloodImpact (vec3_t org, vec3_t dir, int type, int count)
{
	extern cvar_t	*cl_parental_lock;
	extern cvar_t	*cl_parental_override;
	int			i, j;
	int			color;
	cparticle_t	*p;
	float		d, scale, v;
	vec3_t		vel;

	if (cl_parental_lock->value && !cl_parental_override->value)
		return;

	if (type >= 5)
	{
		if (type > 7)
			goto spawn;
		color = 0x80;
	}

	if (type == 7)
	{
		scale = 1;
		d = VectorDistance (org, cl.refdef.vieworg);
		if (d > 128)
			scale = (d - 128.0) * (1.0/128) + 1.0;
		if (scale > 10.0)
			scale = 10;

		for (i=0 ; i<count ; i++)
		{
			d = (rand()%15) * 0.2 + 0.5;
			vel[0] = rand()%150 - 75;
			vel[1] = rand()%150 - 75;
			vel[2] = rand()%150 - 50;
			if (vel[2] > 100)
				vel[2] = 100;
			VectorScale (vel, 0.5, vel);
			if (count == 1)
			{
				VectorScale (vel, 0.02f, vel);
				vel[2] = -20;
			}
			re.SFXSpritesNew (rand()%9 + 0x47, count != 1, org, vel, 0, 1, 1, 0, -1, d*scale, d*scale, d*scale, d*scale);
		}
		return;
	}

spawn:
	for (i=0 ; i<count ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = (rand()&7) + color;
		p->type = type;

		d = rand()&9;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = (rand()&7) - 4 + d*dir[j] + org[j];
			v = crand()*20;
			p->vel[j] = v;
		}
		p->accel[2] = -40;
		p->accel[0] = p->accel[1] = 0;
		p->alpha = 1.0;
		p->vel[2] *= 0.5;

		p->alphavel = -1.0 / (0.5 + frand()*0.3);
	}

	if (type == 5)
	{
		VectorCopy (org, p->org);
		VectorClear (p->vel);
		VectorClear (p->accel);
		p->time = cl.time + 1000000;
	}
}

/* Puffs of SFX sprites (type 110) around org, at most one burst per entity frame unless the entity moved 12+ units. */
void CL_FlameThrowerTrail (centity_t *cent, vec3_t org)
{
	vec3_t	pos;
	int		i, size;
	float	a;

	if (VectorDistance (org, cent->kp_last_effect_pos) < 12.0f)
	{
		if (cent->kp_last_effect_frame == cent->serverframe)
			return;
		cent->kp_last_effect_frame = cent->serverframe;
	}
	VectorCopy (org, cent->kp_last_effect_pos);

	for (i=8 ; i>0 ; i--)
	{
		pos[0] = crand()*4 + org[0];
		pos[1] = crand()*4 + org[1];
		pos[2] = crand()*20 + org[2] + 16;
		size = rand()%10 + 20;
		a = size;
		re.SFXSpritesNew (110, 0, pos, vec3_origin, 0, 0.6f, 1.0f, 1.0f, 0.15f, a, (float)(rand()%20) + ((size>>2) + size), (float)(size>>1) + a, (float)(rand()%25) + size*2);
	}
}

/*
===============
CL_TeleporterParticles
===============
*/
void CL_TeleporterParticles (entity_state_t *ent)
{
	int			i, j;
	cparticle_t	*p;

	for (i=0 ; i<8 ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = 0xdb;

		for (j=0 ; j<2 ; j++)
		{
			p->org[j] = ent->origin[j] - 16 + (rand()&31);
			p->vel[j] = crand()*14;
		}

		p->org[2] = ent->origin[2] - 8 + (rand()&7);
		p->vel[2] = 80 + (rand()&7);

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -0.5;
	}
}


/*
===============
CL_LogoutEffect

===============
*/
void CL_LogoutEffect (vec3_t org, int type)
{
	int			i, j;
	cparticle_t	*p;

	for (i=0 ; i<500 ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;

		if (type == MZ_LOGIN)
			p->color = 0xd0 + (rand()&7);	// green
		else if (type == MZ_LOGOUT)
			p->color = 0x40 + (rand()&7);	// red
		else
			p->color = 0xe0 + (rand()&7);	// yellow

		p->org[0] = org[0] - 16 + frand()*32;
		p->org[1] = org[1] - 16 + frand()*32;
		p->org[2] = org[2] - 24 + frand()*56;

		for (j=0 ; j<3 ; j++)
			p->vel[j] = crand()*20;

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -1.0 / (1.0 + frand()*0.3);
	}
}


/*
===============
CL_ExplosionParticles
===============
*/
void CL_ExplosionParticles (vec3_t org)
{
	int			i, j;
	cparticle_t	*p;

	for (i=0 ; i<256 ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = 0xe0 + (rand()&7);

		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j] + ((rand()%32)-16);
			p->vel[j] = (rand()%384)-192;
		}

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -0.8 / (0.5 + frand()*0.3);
	}
}


/*
===============
CL_BigTeleportParticles
===============
*/
void CL_BigTeleportParticles (vec3_t org)
{
	int			i;
	cparticle_t	*p;
	float		angle, dist;
	static int colortable[4] = {2*8,13*8,21*8,18*8};

	for (i=0 ; i<4096 ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;

		p->color = colortable[rand()&3];

		angle = M_PI*2*(rand()&1023)/1023.0;
		dist = rand()&31;
		p->org[0] = org[0] + cos(angle)*dist;
		p->vel[0] = cos(angle)*(70+(rand()&63));
		p->accel[0] = -cos(angle)*100;

		p->org[1] = org[1] + sin(angle)*dist;
		p->vel[1] = sin(angle)*(70+(rand()&63));
		p->accel[1] = -sin(angle)*100;

		p->org[2] = org[2] + 8 + (rand()%90);
		p->vel[2] = -100 + (rand()&31);
		p->accel[2] = PARTICLE_GRAVITY*4;
		p->alpha = 1.0;

		p->alphavel = -0.3 / (0.5 + frand()*0.3);
	}
}


/*
===============
CL_BlasterParticles

Wall impact puffs
===============
*/
void CL_BlasterParticles (vec3_t org, vec3_t dir)
{
	int			i, j;
	cparticle_t	*p;
	float		d;
	int			count;

	count = 40;
	for (i=0 ; i<count ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = 0xe0 + (rand()&7);

		d = rand()&15;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j] + ((rand()&7)-4) + d*dir[j];
			p->vel[j] = dir[j] * 30 + crand()*40;
		}

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -1.0 / (0.5 + frand()*0.3);
	}
}


/*
===============
CL_BlasterTrail

===============
*/
void CL_BlasterTrail (vec3_t start, vec3_t end)
{
	vec3_t		move;
	vec3_t		vec;
	float		len;
	int			j;
	cparticle_t	*p;
	int			dec;

	VectorCopy (start, move);
	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);

	dec = 5;
	VectorScale (vec, 5, vec);

	// FIXME: this is a really silly way to have a loop
	while (len > 0)
	{
		len -= dec;

		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;
		VectorClear (p->accel);
		
		p->time = cl.time;

		p->alpha = 1.0;
		p->alphavel = -1.0 / (0.3+frand()*0.2);
		p->color = 0xe0;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = move[j] + crand();
			p->vel[j] = crand()*5;
			p->accel[j] = 0;
		}

		VectorAdd (move, vec, move);
	}
}

/*
===============
CL_FlagTrail

===============
*/
void CL_FlagTrail (vec3_t start, vec3_t end, float color)
{
	vec3_t		move;
	vec3_t		vec;
	float		len;
	int			j;
	cparticle_t	*p;
	int			dec;

	VectorCopy (start, move);
	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);

	dec = 5;
	VectorScale (vec, 5, vec);

	while (len > 0)
	{
		len -= dec;

		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;
		VectorClear (p->accel);
		
		p->time = cl.time;

		p->alpha = 1.0;
		p->alphavel = -1.0 / (0.8+frand()*0.2);
		p->color = color;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = move[j] + crand()*16;
			p->vel[j] = crand()*5;
			p->accel[j] = 0;
		}

		VectorAdd (move, vec, move);
	}
}


/* The EF_GRENADE (0x20) branch of CL_AddPacketEntities calls it (then V_AddLight): half the frames one SFX sprite (type 8) at the entity origin. */
void CL_GrenadeTrailSprite (vec3_t org)
{
	if (rand() & 1)
		return;
	re.SFXSpritesNew (8, 0, org, vec3_origin, 0, 0.4f, 0.5f, 0.0f, 0.2f, 1.0f, 96.0f, 1.0f, 96.0f);
}

/*
===============
CL_DiminishingTrail

===============
*/
void CL_DiminishingTrail (vec3_t start, vec3_t end, centity_t *old, int flags)
{
	vec3_t		move;
	vec3_t		vec;
	float		len;
	extern void CL_BloodImpact (vec3_t org, vec3_t dir, int type, int count);

	VectorCopy (start, move);
	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);

	VectorScale (vec, 16, vec);

	while (len > 0)
	{
		len -= 16;

		CL_BloodImpact (move, vec3_origin, 7, 1);

		/* a Kingpin field at +0x9F4 of the third argument (not a Quake II centity_t member) is raised to 100 */
		if (*(int *)((char *)old + 0x9F4) < 100)
			*(int *)((char *)old + 0x9F4) = 100;
		VectorAdd (move, vec, move);
	}
}

void MakeNormalVectors (vec3_t forward, vec3_t right, vec3_t up)
{
	float		d;

	// this rotate and negat guarantees a vector
	// not colinear with the original
	right[1] = -forward[0];
	right[2] = forward[1];
	right[0] = forward[2];

	d = DotProduct (right, forward);
	VectorMA (right, -d, forward, right);
	VectorNormalize (right);
	CrossProduct (right, forward, up);
}

/*
===============
CL_RocketTrail

===============
*/
/* The EF_ROCKET (0x10) trail of CL_AddPacketEntities: spawns SFX sprites (re.SFXSpritesNew) along the line prev origin -> current origin and a
   final one if the view has a clear line.  Takes the place of Quake II's CL_RocketTrail; the body is Kingpin's.  Third argument unused. */
void CL_RocketTrail (vec3_t start, vec3_t end, centity_t *old)
{
	double pt0;
	double pt1;
	double pt2;

	vec3_t		pos;
	vec3_t		dir;
	float		len;
	float		a, b, f, x;
	trace_t		trace;

	if (CM_PointContents (end, 0) & MASK_WATER)
	{
		CL_BubbleTrail (start, end);
		return;
	}

	if (VectorDistance (end, cl.refdef.vieworg) < 64)
		return;

	VectorCopy (end, pos);
	VectorSubtract (start, end, dir);
	len = VectorNormalize (dir);
	a = 8.0;
	b = 1.0;
	VectorScale (dir, a, dir);
			for (; len > 0; VectorAdd (pos, dir, pos)) {
		vec3_t		vel;
		pt2 = b - a * 0.0013333333333333333;
		pt0 = pt2;
		b = pt0;
		if (b < 0)
			break;

		f = (frand()*0.3 - 0.15 + 1.0) * b;
		pt1 = 8.0 + (1.0 - f) * 24.0;
		a = (pt1);
		vel[0] = frand()*10 - 5;
		vel[1] = frand()*10 - 5;
		vel[2] = frand()*10 - 5;
		VectorScale (vel, 1.0, vel);
		x = ((f + 0.5)) * 32.0;
		re.SFXSpritesNew (110, 0x500, pos, vel, 0, f, 1.0 - f, 1.0, 0, (1.0 - f) * 24.0 + 8.0, x, (1.0 - f) * 24.0 + 8.0, x);
		len = len - a;
	}

	trace = CL_PMTrace (cl.refdef.vieworg, vec3_origin, vec3_origin, end);
	if (trace.startsolid || trace.allsolid || trace.fraction != 1.0f)
		return;
	re.SFXSpritesNew (20, 0x8c, end, vec3_origin, 0, 0.01f, 1.0, 1.0, 0, 50.0, 50.0, 50.0, 50.0);
}

// RAFAEL
/*
===============
CL_IonripperTrail
===============
*/
void CL_IonripperTrail (vec3_t start, vec3_t ent)
{
	vec3_t	move;
	vec3_t	vec;
	float	len;
	int		j;
	cparticle_t *p;
	int		dec;
	int     left = 0;

	VectorCopy (start, move);
	VectorSubtract (ent, start, vec);
	len = VectorNormalize (vec);

	dec = 5;
	VectorScale (vec, 5, vec);

	while (len > 0)
	{
		len -= dec;

		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;
		VectorClear (p->accel);

		p->time = cl.time;
		p->alpha = 0.5;
		p->alphavel = -1.0 / (0.3 + frand() * 0.2);
		p->color = 0xe4 + (rand()&3);

		for (j=0; j<3; j++)
		{
			p->org[j] = move[j];
			p->accel[j] = 0;
		}
		if (left)
		{
			left = 0;
			p->vel[0] = 10;
		}
		else 
		{
			left = 1;
			p->vel[0] = -10;
		}

		p->vel[1] = 0;
		p->vel[2] = 0;

		VectorAdd (move, vec, move);
	}
}


/*
===============
CL_BubbleTrail

===============
*/
void CL_BubbleTrail (vec3_t start, vec3_t end)
{
	vec3_t		move;
	vec3_t		vec;
	float		len;
	int			i, j;
	cparticle_t	*p;
	float		dec;

	VectorCopy (start, move);
	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);

	dec = 32;
	VectorScale (vec, dec, vec);

	for (i=0 ; i<len ; i+=dec)
	{
		if (!free_particles)
			return;

		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		VectorClear (p->accel);
		p->time = cl.time;

		p->alpha = 1.0;
		p->alphavel = -1.0 / (1+frand()*0.2);
		p->color = 4 + (rand()&7);
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = move[j] + crand()*2;
			p->vel[j] = crand()*5;
		}
		p->vel[2] += 6;

		VectorAdd (move, vec, move);
	}
}


/*
===============
CL_FlyParticles
===============
*/

#define	BEAMLENGTH			16
void CL_FlyParticles (vec3_t origin, int count)
{
	int			i;
	cparticle_t	*p;
	float		angle;
	float		sr, sp, sy, cr, cp, cy;
	vec3_t		forward;
	float		dist = 64;
	float		ltime;


	if (count > NUMVERTEXNORMALS)
		count = NUMVERTEXNORMALS;

	if (!avelocities[0][0])
	{
		for (i=0 ; i<NUMVERTEXNORMALS*3 ; i++)
			avelocities[0][i] = (rand()&255) * 0.01;
	}


	ltime = (float)cl.time / 1000.0;
	for (i=0 ; i<count ; i+=2)
	{
		angle = ltime * avelocities[i][0];
		sy = sin(angle);
		cy = cos(angle);
		angle = ltime * avelocities[i][1];
		sp = sin(angle);
		cp = cos(angle);
		angle = ltime * avelocities[i][2];
		sr = sin(angle);
		cr = cos(angle);
	
		forward[0] = cp*cy;
		forward[1] = cp*sy;
		forward[2] = -sp;

		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;

		dist = sin(ltime + i)*64;
		p->org[0] = origin[0] + bytedirs[i][0]*dist + forward[0]*BEAMLENGTH;
		p->org[1] = origin[1] + bytedirs[i][1]*dist + forward[1]*BEAMLENGTH;
		p->org[2] = origin[2] + bytedirs[i][2]*dist + forward[2]*BEAMLENGTH;

		VectorClear (p->vel);
		VectorClear (p->accel);

		p->color = 0;
		p->colorvel = 0;

		p->alpha = 1;
		p->alphavel = -100;
	}
}

void CL_FlyEffect (centity_t *ent, vec3_t origin)
{
	int		n;
	int		count;
	int		starttime;

	if (ent->fly_stoptime < cl.time)
	{
		starttime = cl.time;
		ent->fly_stoptime = cl.time + 60000;
	}
	else
	{
		starttime = ent->fly_stoptime - 60000;
	}

	n = cl.time - starttime;
	if (n < 20000)
		count = n * 162 / 20000.0;
	else
	{
		n = ent->fly_stoptime - cl.time;
		if (n < 20000)
			count = n * 162 / 20000.0;
		else
			count = 162;
	}

	CL_FlyParticles (origin, count);
}


/*
===============
CL_BfgParticles
===============
*/

#define	BEAMLENGTH			16
void CL_BfgParticles (entity_t *ent)
{
	int			i;
	cparticle_t	*p;
	float		angle;
	float		sr, sp, sy, cr, cp, cy;
	vec3_t		forward;
	float		dist = 64;
	vec3_t		v;
	float		ltime;
	
	if (!avelocities[0][0])
	{
		for (i=0 ; i<NUMVERTEXNORMALS*3 ; i++)
			avelocities[0][i] = (rand()&255) * 0.01;
	}


	ltime = (float)cl.time / 1000.0;
	for (i=0 ; i<NUMVERTEXNORMALS ; i++)
	{
		angle = ltime * avelocities[i][0];
		sy = sin(angle);
		cy = cos(angle);
		angle = ltime * avelocities[i][1];
		sp = sin(angle);
		cp = cos(angle);
		angle = ltime * avelocities[i][2];
		sr = sin(angle);
		cr = cos(angle);
	
		forward[0] = cp*cy;
		forward[1] = cp*sy;
		forward[2] = -sp;

		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;

		dist = sin(ltime + i)*64;
		p->org[0] = ent->origin[0] + bytedirs[i][0]*dist + forward[0]*BEAMLENGTH;
		p->org[1] = ent->origin[1] + bytedirs[i][1]*dist + forward[1]*BEAMLENGTH;
		p->org[2] = ent->origin[2] + bytedirs[i][2]*dist + forward[2]*BEAMLENGTH;

		VectorClear (p->vel);
		VectorClear (p->accel);

		VectorSubtract (p->org, ent->origin, v);
		dist = VectorLength(v) / 90.0;
		p->color = floor (0xd0 + dist * 7);
		p->colorvel = 0;

		p->alpha = 1.0 - dist;
		p->alphavel = -100;
	}
}


/*
===============
CL_TrapParticles
===============
*/
// RAFAEL
void CL_TrapParticles (entity_t *ent)
{
	vec3_t		move;
	vec3_t		vec;
	vec3_t		start, end;
	float		len;
	int			j;
	cparticle_t	*p;
	int			dec;

	ent->origin[2]-=14;
	VectorCopy (ent->origin, start);
	VectorCopy (ent->origin, end);
	end[2]+=64;

	VectorCopy (start, move);
	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);

	dec = 5;
	VectorScale (vec, 5, vec);

	// FIXME: this is a really silly way to have a loop
	while (len > 0)
	{
		len -= dec;

		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;
		VectorClear (p->accel);
		
		p->time = cl.time;

		p->alpha = 1.0;
		p->alphavel = -1.0 / (0.3+frand()*0.2);
		p->color = 0xe0;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = move[j] + crand();
			p->vel[j] = crand()*15;
			p->accel[j] = 0;
		}
		p->accel[2] = PARTICLE_GRAVITY;

		VectorAdd (move, vec, move);
	}

	{

	
	int			i, j, k;
	cparticle_t	*p;
	float		vel;
	vec3_t		dir;
	vec3_t		org;

	
	ent->origin[2]+=14;
	VectorCopy (ent->origin, org);


	for (i=-2 ; i<=2 ; i+=4)
		for (j=-2 ; j<=2 ; j+=4)
			for (k=-2 ; k<=4 ; k+=4)
			{
				if (!free_particles)
					return;
				p = free_particles;
				free_particles = p->next;
				p->next = active_particles;
				active_particles = p;

				p->time = cl.time;
				p->color = 0xe0 + (rand()&3);

				p->alpha = 1.0;
				p->alphavel = -1.0 / (0.3 + (rand()&7) * 0.02);
				
				p->org[0] = org[0] + i + ((rand()&23) * crand());
				p->org[1] = org[1] + j + ((rand()&23) * crand());
				p->org[2] = org[2] + k + ((rand()&23) * crand());
	
				dir[0] = j * 8;
				dir[1] = i * 8;
				dir[2] = k * 8;
	
				VectorNormalize (dir);						
				vel = 50 + rand()&63;
				VectorScale (dir, vel, p->vel);

				p->accel[0] = p->accel[1] = 0;
				p->accel[2] = -PARTICLE_GRAVITY;
			}
	}
}


/*
===============
CL_BFGExplosionParticles
===============
*/
//FIXME combined with CL_ExplosionParticles
void CL_BFGExplosionParticles (vec3_t org)
{
	int			i, j;
	cparticle_t	*p;

	for (i=0 ; i<256 ; i++)
	{
		if (!free_particles)
			return;
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		p->time = cl.time;
		p->color = 0xd0 + (rand()&7);

		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j] + ((rand()%32)-16);
			p->vel[j] = (rand()%384)-192;
		}

		p->accel[0] = p->accel[1] = 0;
		p->accel[2] = -PARTICLE_GRAVITY;
		p->alpha = 1.0;

		p->alphavel = -0.8 / (0.5 + frand()*0.3);
	}
}


/*
==============
CL_EntityEvent

An entity has just been parsed that has an event value

the female events are there for backwards compatability
==============
*/
// (cl_sfx_footsteps is the [9][4] array below)
extern struct sfx_s	*cl_sfx_falls[9];
extern struct sfx_s	*cl_sfx_footsteps[9][4];


/*
===============
CL_AddParticles
===============
*/
void CL_AddParticles (void)
{
	cparticle_t		*p, *next;
	float			alpha;
	float			time, time2;
	vec3_t			org;
	int				color;
	int				skip;
	cparticle_t		*active, *tail;

	CL_UpdateSparks ();

	active = NULL;
	tail = NULL;

	for (p=active_particles ; p ; p=next)
	{
		next = p->next;

		skip = 0;
		time = (cl.time - p->time)*0.001;
		if (p->type >= 50 && p->life)
		{
			if (time < p->life)
			{
				skip = 1;
				p->life -= time;
				p->time = cl.time;
			}
			else
				time -= p->life;
		}
		alpha = p->alpha + time*p->alphavel;
			if (alpha <= 0)
			{	// faded out
				p->next = free_particles;
				free_particles = p;
			p->type = 0;
			continue;
		}

		p->next = NULL;
		if (!tail)
			active = tail = p;
		else
		{
			tail->next = p;
			tail = p;
		}

		if (skip)
			continue;

		if (alpha > 1.0)
			alpha = 1;
		color = (int)p->color;

		time2 = time*time;

		org[0] = p->org[0] + p->vel[0]*time + p->accel[0]*time2;
		org[1] = p->org[1] + p->vel[1]*time + p->accel[1]*time2;
		org[2] = p->org[2] + p->vel[2]*time + p->accel[2]*time2;

		V_AddParticle (org, color, alpha, p->type, (int)(p->time - 1000000.0f));
	}

	active_particles = active;
}

void CL_AddParticles2 (void)
{
	cparticle2_t	*p, *next;
	float			alpha;
	float			time, time2;
	vec3_t			org;
	int				color;
	int				r;
	cparticle2_t	*active, *tail;

	active = NULL;
	tail = NULL;

	for (p=active_weather_particles ; p ; p=next)
	{
		next = p->next;

		time = (cl.time - p->time)*0.001;
		if (time > 2.0)
		{
			p->time = cl.time;
			time = 0;
			r = abs ((int)(p->floorz - p->top));
			if (!r)
				r = 1;
			p->org[2] = p->top - (rand() % r + 1) + 1.0f;
		}
		alpha = p->alpha;

		p->next = NULL;
		if (!tail)
			active = tail = p;
		else
		{
			tail->next = p;
			tail = p;
		}

		color = (int)p->color;

		time2 = time*time;

		org[0] = p->org[0] + p->vel[0]*time + p->accel[0]*time2;
		org[1] = p->org[1] + p->vel[1]*time + p->accel[1]*time2;
		org[2] = p->org[2] + p->vel[2]*time + p->accel[2]*time2;

		if (org[2] < p->floorz)
		{
			p->time = cl.time;
			if (p->type == 0)
				p->org[2] = p->top - abs ((int)(p->floorz - org[2]));
			else
			{
				int		a = abs ((int)(p->floorz - p->top));
				r = 1;
				if (a)
					r = a;
				p->org[2] = p->top - (rand() % r) + 1.0f;
			}
		}

		V_AddParticle2 (org, color, alpha, p->type, (int)(p->time - 1000000.0f));
	}

	active_weather_particles = active;
}

void CL_EntityEvent (entity_state_t *ent)
{
	switch (ent->event)
	{
	case EV_PLAYER_TELEPORT:
		S_StartSound (NULL, ent->number, CHAN_WEAPON, S_RegisterSound("misc/tele1.wav"), 1, ATTN_IDLE, 0);
		break;
	case EV_FOOTSTEP0:
	case EV_FOOTSTEP1:
	case EV_FOOTSTEP2:
	case EV_FOOTSTEP3:
	case EV_FOOTSTEP4:
	case EV_FOOTSTEP5:
	case EV_FOOTSTEP6:
	case EV_FOOTSTEP7:
	case EV_FOOTSTEP8:
		if (cl_footsteps->value)
			S_StartSound (NULL, ent->number, CHAN_BODY, cl_sfx_footsteps[ent->event - EV_FOOTSTEP0][rand()&3], 1, ATTN_IDLE, 0);
		break;
	case EV_FALLSHORT0:
	case EV_FALLSHORT1:
	case EV_FALLSHORT2:
	case EV_FALLSHORT3:
	case EV_FALLSHORT4:
	case EV_FALLSHORT5:
	case EV_FALLSHORT6:
	case EV_FALLSHORT7:
	case EV_FALLSHORT8:
		S_StartSound (NULL, ent->number, CHAN_BODY, cl_sfx_falls[ent->event - EV_FALLSHORT0], 1, ATTN_NORM, 0);
		break;
	case EV_FALL:
		S_StartSound (NULL, ent->number, CHAN_AUTO, S_RegisterSound ("*fall2.wav"), 1, ATTN_NORM, 0);
		break;
	case EV_FALLFAR:
		S_StartSound (NULL, ent->number, CHAN_AUTO, S_RegisterSound ("*fall1.wav"), 1, ATTN_NORM, 0);
		break;
	}
}


/*
==============
CL_ClearEffects

==============
*/
void CL_ClearEffects (void)
{
	CL_ClearParticles ();
	CL_ClearDlights ();
	CL_ClearLightStyles ();
}
