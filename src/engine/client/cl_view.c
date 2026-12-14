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
// cl_view.c -- player rendering positioning

#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_kpx_fx.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_engine_joy.h"
#endif

qboolean PF_inPVS (vec3_t p1, vec3_t p2);		// sv_game.c (used by the flares below; declared here so the call is not an implicit int function)

/* Kingpin's view globals */
cvar_t	*cl_rearviewmirror;
dlight_t	lightflare_dl[64];
lightpaint_t	r_lightpaints[32];
int	num_lightflares;
particle_t	*r_weather_particles = NULL;		// dynamically sized
int			r_maxweatherparticles = 0;

//=============
//
// development tools for weapons
//
int			gun_frame;
struct model_s	*gun_model;

//=============

cvar_t		*crosshair;
cvar_t		*cl_testparticles;
cvar_t		*cl_testentities;
cvar_t		*cl_testlights;
cvar_t		*cl_testblend;

cvar_t		*cl_stats;


int			r_numdlights;
dlight_t	r_dlights[MAX_DLIGHTS];

int			r_numentities;
entity_t	*r_entities = NULL;
int			r_maxentities = 0;

int			r_numparticles;
particle_t	*r_particles = NULL;
int			r_maxparticles = 0;

int			r_numlightpaints;			/* V_AddLightPaint's count (cap 32, r_lightpaints) */
int			r_numweatherparticles;	/* V_AddParticle2's count (cap 6000, r_weather_particles) */

lightstyle_t	r_lightstyles[MAX_LIGHTSTYLES];

char cl_weaponmodels[MAX_CLIENTWEAPONMODELS][MAX_QPATH];
int num_cl_weaponmodels;

static void V_EnsurePools (void)
{
	int ext = (kp_extlimits_world && kp_extlimits_world->value != 0) ? 1 : 0;
#ifdef KP_OPTIONAL_RAGDOLL
	int want_ent = ext ? 16384 : 2048;
#else
	int want_ent = ext ? 16384 : MAX_ENTITIES;
#endif
	int want_part = ext ? 32768 : MAX_PARTICLES;
	int want_wpart = ext ? 32768 : 6000;

	if (!r_entities || r_maxentities != want_ent)
	{
		entity_t *p = (entity_t *)realloc (r_entities, (size_t)want_ent * sizeof(entity_t));
		if (!p)
			Com_Error (ERR_FATAL, "V_EnsurePools: out of memory (entities %i)", want_ent);
		r_entities = p;
		r_maxentities = want_ent;
	}
	if (!r_particles || r_maxparticles != want_part)
	{
		particle_t *p = (particle_t *)realloc (r_particles, (size_t)want_part * sizeof(particle_t));
		if (!p)
			Com_Error (ERR_FATAL, "V_EnsurePools: out of memory (particles %i)", want_part);
		r_particles = p;
		r_maxparticles = want_part;
	}
	if (!r_weather_particles || r_maxweatherparticles != want_wpart)
	{
		particle_t *p = (particle_t *)realloc (r_weather_particles, (size_t)want_wpart * sizeof(particle_t));
		if (!p)
			Com_Error (ERR_FATAL, "V_EnsurePools: out of memory (weather particles %i)", want_wpart);
		r_weather_particles = p;
		r_maxweatherparticles = want_wpart;
	}
}

void V_ShutdownPools (void)
{
	free (r_entities);
	r_entities = NULL;
	r_maxentities = 0;
	free (r_particles);
	r_particles = NULL;
	r_maxparticles = 0;
	free (r_weather_particles);
	r_weather_particles = NULL;
	r_maxweatherparticles = 0;
}

/*
====================
V_ClearScene

Specifies the model that will be used as the world
====================
*/
void V_ClearScene (void)
{
	extern void CL_AnimBeginScene (void);	/* cl_anim.c: the animation requests of the last scene go with its entities */

	V_EnsurePools ();
	CL_AnimBeginScene ();
	r_numdlights = 0;
	r_numentities = 0;
	r_numparticles = 0;
	r_numlightpaints = 0;
	r_numweatherparticles = 0;
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_scene_clear ();
#endif
}


/*
=====================
V_AddEntity

=====================
*/
void V_AddEntity (entity_t *ent)
{
	if (r_numentities >= r_maxentities)
		return;
	r_entities[r_numentities++] = *ent;
}


/*
=====================
V_AddParticle

=====================
*/
void V_AddParticle (vec3_t org, int color, float alpha, int type, int param5)
{
	particle_t	*p;

	if (r_numparticles >= r_maxparticles)
		return;
	p = &r_particles[r_numparticles++];
	VectorCopy (org, p->origin);
	p->color = color;
	p->alpha = alpha;
	p->kp_type = type;
	p->kp_extra = param5;
}

/*
=====================
V_AddParticle2

Kingpin: second (weather) particle list
=====================
*/
void V_AddParticle2 (vec3_t org, int color, float alpha, int type, int param5)
{
	particle_t	*p;

	if (r_numweatherparticles >= r_maxweatherparticles)
		return;
	p = &r_weather_particles[r_numweatherparticles++];
	VectorCopy (org, p->origin);
	p->color = color;
	p->alpha = alpha;
	p->kp_type = type;
	p->kp_extra = param5;
}

/*
=====================
V_AddLight

=====================
*/
/* declared in client.h (5 arguments in Kingpin) */
void V_AddLight (vec3_t org, float intensity, float r, float g, float b)
{
	dlight_t	*dl;

	if (r_numdlights >= MAX_DLIGHTS)
		return;
	dl = &r_dlights[r_numdlights++];
	VectorCopy (org, dl->origin);
	dl->intensity = intensity;
	dl->color[0] = r;
	dl->color[1] = g;
	dl->color[2] = b;
	dl->kp_ext[0] = 0;
}

/*
=====================
V_AddLightPaint

Kingpin: lightpaint sources for ref_gl
=====================
*/
extern lightpaint_t	r_lightpaints[32];	/* lightpaint list */

void V_AddLightPaint (vec3_t org, float radius, float p3, float p4, float p5, float p6)
{
	lightpaint_t	*lp;

	if (r_numlightpaints >= 32)
		return;
	lp = &r_lightpaints[r_numlightpaints++];
	VectorCopy (org, lp->origin);
	lp->kp_param[0] = p3;
	lp->radius = radius;
	lp->kp_param[1] = p4;
	lp->kp_param[2] = p5;
	lp->kp_param[3] = p6;
}


/*
=====================
V_AddLightStyle

=====================
*/
void V_AddLightStyle (int style, float r, float g, float b)
{
	lightstyle_t	*ls;

	if (style < 0 || style > MAX_LIGHTSTYLES)
		Com_Error (ERR_DROP, "Bad light style %i", style);
	ls = &r_lightstyles[style];

	ls->white = r+g+b;
	ls->rgb[0] = r;
	ls->rgb[1] = g;
	ls->rgb[2] = b;
}

/*
================
V_TestParticles

If cl_testparticles is set, create 4096 particles in the view
================
*/
void V_TestParticles (void)
{
	particle_t	*p;
	int			i, j;
	float		d, r, u;

	V_EnsurePools ();
	r_numparticles = r_maxparticles;
	for (i=0 ; i<r_numparticles ; i++)
	{
		d = i*0.25;
		r = 4*((i&7)-3.5);
		u = 4*(((i>>3)&7)-3.5);
		p = &r_particles[i];

		for (j=0 ; j<3 ; j++)
			p->origin[j] = cl.refdef.vieworg[j] + cl.v_forward[j]*d +
			cl.v_right[j]*r + cl.v_up[j]*u;

		p->color = 8;
		p->alpha = cl_testparticles->value;
	}
}

/*
================
V_TestEntities

If cl_testentities is set, create 32 player models
================
*/
/* Kingpin gutted V_TestEntities: it does nothing */
void V_TestEntities (void)
{
}

/*
================
V_TestLights

If cl_testlights is set, create 32 lights models
================
*/
void V_TestLights (void)
{
	int			i, j;
	float		f, r;
	dlight_t	*dl;

	r_numdlights = 32;
	memset (r_dlights, 0, sizeof(r_dlights));

	for (i=0 ; i<r_numdlights ; i++)
	{
		dl = &r_dlights[i];

		r = 64 * ( (i%4) - 1.5 );
		f = 64 * (i/4) + 128;

		for (j=0 ; j<3 ; j++)
			dl->origin[j] = cl.refdef.vieworg[j] + cl.v_forward[j]*f +
			cl.v_right[j]*r;
		dl->color[0] = ((i%6)+1) & 1;
		dl->color[1] = (((i%6)+1) & 2)>>1;
		dl->color[2] = (((i%6)+1) & 4)>>2;
		dl->intensity = 200;
	}
}

//===================================================================

/*
=================
CL_PrefetchViewParts

A view weapon's parts besides the gun (Kingpin's hands, lhand.mdx and rhand.mdx) are named by the game only when the weapon is
first selected, so they were loaded at that moment, in the middle of play. That cost nothing for the 1999 models; a glTF
replacement with its 4096 x 4096 maps took over a second (the pickup of the Tommy). So for every view weapon folder of the map's
models (models/weapons/v_NAME/) that holds glTF replacements (X.glb) or MD3 ones (X.md3), the X.mdx of each is
registered here, at map load. Folders without a .glb or .md3 (stock content) are left alone.
=================
*/
static void CL_PrefetchViewParts (void)
{
	char	dirs[16][MAX_QPATH], findname[MAX_OSPATH], name[MAX_QPATH], *path, *slash, *base, **list;
	int		ndirs = 0, i, j, k, nfiles, e;
	static const char *const exts[2] = { "glb", "md3" };
	int		cs_models = CL_CS_MODELS ();
	int		max_models = CL_MAX_MODELS ();
	extern char **FS_ListFiles (char *findname, int *numfiles, unsigned musthave, unsigned canthave);

	for (i=1 ; i<max_models && cl.configstrings[cs_models+i][0] ; i++)
	{
		const char	*m = cl.configstrings[cs_models+i];

		if (Q_strncasecmp ((char *)m, "models/weapons/v_", 17) || strlen (m) >= MAX_QPATH)
			continue;
		strcpy (name, m);
		slash = strrchr (name, '/');
		*slash = 0;
		for (j = 0; j < ndirs; j++)
			if (!Q_strcasecmp (dirs[j], name))
				break;
		if (j == ndirs && ndirs < 16)
			strcpy (dirs[ndirs++], name);
	}

	for (j = 0; j < ndirs; j++)
	{
		path = NULL;
		while ((path = FS_NextPath (path)) != NULL)
		for (e = 0; e < 2; e++)
		{
			Com_sprintf (findname, sizeof(findname), "%s/%s/*.%s", path, dirs[j], exts[e]);
			list = FS_ListFiles (findname, &nfiles, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM);
			if (!list)
				continue;
			for (k = 0; k < nfiles - 1; k++)
			{
				if (!list[k])
					continue;
				base = strrchr (list[k], '/');
				base = base ? base + 1 : list[k];
				if (strlen (dirs[j]) + 1 + strlen (base) < MAX_QPATH)
				{
					Com_sprintf (name, sizeof(name), "%s/%s", dirs[j], base);
					strcpy (name + strlen (name) - 4, ".mdx");
					Com_DPrintf ("CL_PrefetchViewParts: %s\n", name);
					re.RegisterModel (name);
				}
				free (list[k]);
			}
			free (list);
		}
	}
}

/*
=================
CL_PrepRefresh

Call before entering a new level, or after changing dlls
=================
*/
#define LOAD_MS(since)	((int)((KPLog_Time () - (since)) * 1000.0 + 0.5))	// CL_PrepRefresh's phase times

void CL_PrepRefresh (void)
{
	char		mapname[32];
	int			i;
	char		name[MAX_QPATH];
	char		skin[32];
	int			n, j;
	vec3_t		fogval, fogval2;
	float		density, density2;
	double		t0, tp;
	int			world_ms, models_ms, images_ms, clients_ms, finish_ms;
	unsigned	warn0, err0;
	int			nmodels, nimages, nclients;
	int			cs_models = CL_CS_MODELS ();
	int			cs_images = CL_CS_IMAGES ();
	int			cs_playerskins = CL_CS_PLAYERSKINS ();
	int			cs_modelskins = CL_CS_MODELSKINS ();
	int			max_models = CL_MAX_MODELS ();
	int			max_images = CL_MAX_IMAGES ();
	int			max_clients = CL_MAX_CLIENTS ();

	if (!cl.configstrings[cs_models+1][0])
		return;		// no map loaded

	SCR_AddDirtyPoint (0, 0);
	SCR_AddDirtyPoint (viddef.width-1, viddef.height-1);

	// let the render dll load the map
	strcpy (mapname, cl.configstrings[cs_models+1] + 5);	// skip "maps/"
	mapname[strlen(mapname)-4] = 0;		// cut off ".bsp"

	// register models, pics, and skins
	// the progress is a console status line (it was printed with \r over the last console line, which
	// made a log of it one long line); one record at the end says what was loaded
	t0 = tp = KPLog_Time ();
	warn0 = KPLog_Count (LL_WARN);
	err0 = KPLog_Count (LL_ERROR);
	nmodels = nimages = nclients = 0;
	Con_SetStatus (va ("Map: %s", mapname));
	SCR_UpdateScreen ();
	re.BeginRegistration (mapname);
	// the load is one wide info event at its end (map.load, below). Each phase is a debug progress marker
	// when it ends: the ring (and so a crash report) shows how far a load that hung or crashed got
	world_ms = LOAD_MS (tp);
	KPLOG (LA_MAP, LL_DEBUG, "map.world", "map=%s ms=%d", mapname, world_ms);
	tp = KPLog_Time ();

	// precache status bar pics
	Con_SetStatus ("pics");
	SCR_UpdateScreen ();
	SCR_TouchPics ();

	CL_ClearTEnts ();
	CL_RegisterTEntModels ();

	memset (cl.model_draw, 0, (size_t)max_models * sizeof(*cl.model_draw));
	memset (cl.image_precache, 0, (size_t)max_images * sizeof(*cl.image_precache));
	memset (&cl.baseclientinfo, 0, sizeof(cl.baseclientinfo));

	num_cl_weaponmodels = 1;
	strcpy(cl_weaponmodels[0], "w_tommygun.mdx");

	for (i=1 ; i<max_models && cl.configstrings[cs_models+i][0] ; i++)
	{
		if (i == KPX_RESERVED_PLAYER_MODEL_INDEX && strcmp (cl.configstrings[cs_models+i], KPX_RESERVED_PLAYER_MODEL_NAME) == 0)
			continue;
		strcpy (name, cl.configstrings[cs_models+i]);
		name[37] = 0;	// never go beyond one line
		if (name[0] != '*')
		{
			Con_SetStatus (name);
			nmodels++;
		}
		if (developer->value)
			SCR_UpdateScreen ();
		Sys_SendKeyEvents ();	// pump message loop
		if (name[0] == '#')
		{
			// special player weapon model
			if (num_cl_weaponmodels < MAX_CLIENTWEAPONMODELS)
			{
				strncpy(cl_weaponmodels[num_cl_weaponmodels], cl.configstrings[cs_models+i]+1,
					sizeof(cl_weaponmodels[num_cl_weaponmodels]) - 1);
				num_cl_weaponmodels++;
			}
		} 
		else
		{
			cl.model_draw[i] = re.RegisterModel (cl.configstrings[cs_models+i]);
			if (name[0] == '*')
				cl.model_clip[i] = CM_InlineModel (cl.configstrings[cs_models+i]);
			else
				cl.model_clip[i] = NULL;
		}
	}
	cl_model_clip_gen = CM_MapGeneration ();

	CL_PrefetchViewParts ();		// the parts of the view weapons, now rather than at their first use
	models_ms = LOAD_MS (tp);
	KPLOG (LA_MAP, LL_DEBUG, "map.models", "count=%d ms=%d", nmodels, models_ms);
	tp = KPLog_Time ();

	Con_SetStatus ("images");
	SCR_UpdateScreen ();
	for (i=1 ; i<max_images && cl.configstrings[cs_images+i][0] ; i++)
	{
		if (cl.configstrings[cs_images+i][0] != '@')
			cl.image_precache[i] = re.RegisterPic (cl.configstrings[cs_images+i]);
		Sys_SendKeyEvents ();	// pump message loop
		nimages++;
	}
	images_ms = LOAD_MS (tp);
	KPLOG (LA_MAP, LL_DEBUG, "map.images", "count=%d ms=%d", nimages, images_ms);
	tp = KPLog_Time ();

	for (i=0 ; i<max_clients ; i++)
	{
		if (!cl.configstrings[cs_playerskins+i][0])
		{
			memset (&cl.clientinfo[i], 0, sizeof(cl.clientinfo[i]));
			continue;
		}
		Con_SetStatus (va ("client %i", i));
		SCR_UpdateScreen ();
		Sys_SendKeyEvents ();	// pump message loop
		CL_ParseClientinfo (i);
		nclients++;
	}

	for (i=1 ; i<max_models && cl.configstrings[cs_models+i][0] ; i++)
	{
		if (!cl.configstrings[cs_modelskins+i][0])
			continue;
		if (i == KPX_RESERVED_PLAYER_MODEL_INDEX && strcmp (cl.configstrings[cs_models+i], KPX_RESERVED_PLAYER_MODEL_NAME) == 0)
			continue;
		n = strlen (cl.configstrings[cs_modelskins+i]);
		if (!cl.model_draw[i])
			cl.model_draw[i] = re.RegisterModel (cl.configstrings[cs_models+i]);
		for (j=0 ; j<n/3 ; j++)
		{
			strncpy (skin, &cl.configstrings[cs_modelskins+i][j*3], 3);
			skin[3] = 0;
			re.RegisterModelSkin (cl.model_draw[i], skin);
			strcat (skin, "p1");
			re.RegisterModelSkin (cl.model_draw[i], skin);
			skin[3] = 0;
			strcat (skin, "p2");
			re.RegisterModelSkin (cl.model_draw[i], skin);
		}
	}

	clients_ms = LOAD_MS (tp);		// players and their skins
	KPLOG (LA_MAP, LL_DEBUG, "map.clients", "count=%d ms=%d", nclients, clients_ms);
	tp = KPLog_Time ();

	CL_LoadClientinfo (&cl.baseclientinfo, "unnamed\\male_thug/001 001 001");

	// set sky textures and speed
	Con_SetStatus ("sky");
	SCR_UpdateScreen ();
	re.SetSky (cl.configstrings[CS_SKY]);

	sscanf (cl.configstrings[CS_FOGVAL], "%f %f %f",
		&fogval[0], &fogval[1], &fogval[2]);
	density = atof (cl.configstrings[CS_DENSITY]);
	sscanf (cl.configstrings[CS_FOGVAL2], "%f %f %f",
		&fogval2[0], &fogval2[1], &fogval2[2]);
	density2 = atof (cl.configstrings[CS_DENSITY2]);
	re.SetEnvironmentMap (density, fogval, density2, fogval2);

	{
		extern void CL_CasingsLoad (void);		/* cl_casings.c: the X.eject files of the map's weapons, with the map */

		CL_CasingsLoad ();
	}

	// the renderer can now free unneeded stuff
	re.EndRegistration ();

	Con_SetStatus (NULL);
	finish_ms = LOAD_MS (tp);		// sky, fog, casing files, freeing what the map does not use
	if (KPLOG_ON (LA_MAP, LL_INFO))
	{
		char		server[256], sounds[128], render[1024];
		qboolean	spawned = sv_loadinfo.valid && Com_ServerState () && !Q_stricmp (sv_loadinfo.map, mapname);
		qboolean	snd = cl_soundload.valid && cl_soundload.t0 <= t0;
		qboolean	hs = snd && cl_soundload.t_serverdata > 0 && cl_soundload.t_serverdata <= cl_soundload.t0;
		double		start = spawned ? sv_loadinfo.t_begin : hs ? cl_soundload.t_serverdata : snd ? cl_soundload.t0 : t0;

		// the server half, when this process's server spawned this map for this load (not a vid_restart's reload);
		// connect_ms: from the server being ready to its server data reaching the client (to the sound registration when the
		// handshake was not seen)
		server[0] = 0;
		if (spawned)
		{
			Com_sprintf (server, sizeof(server), " kind=%s%s server_ms=%d collision_ms=%d entities_ms=%d brush_models=%d edicts=%d connect_ms=%d",
				sv_loadinfo.kind, sv_loadinfo.savegame ? " savegame=1" : "", (int)((sv_loadinfo.t_end - sv_loadinfo.t_begin) * 1000.0 + 0.5),
				sv_loadinfo.collision_ms, sv_loadinfo.entities_ms, sv_loadinfo.brush_models, sv_loadinfo.edicts,
				(int)(((hs ? cl_soundload.t_serverdata : snd ? cl_soundload.t0 : t0) - sv_loadinfo.t_end) * 1000.0 + 0.5));
			warn0 = sv_loadinfo.warn0;
			err0 = sv_loadinfo.err0;
		}
		// the handshake (server data, then the configstrings and baselines: one round trip of a server frame per batch) and the
		// client's sound registration just before this load
		sounds[0] = 0;
		if (hs)
			Com_sprintf (sounds, sizeof(sounds), " handshake_ms=%d handshake_trips=%d sounds=%d sounds_ms=%d",
				(int)((cl_soundload.t0 - cl_soundload.t_serverdata) * 1000.0 + 0.5), cl_soundload.trips, cl_soundload.count, cl_soundload.ms);
		else if (snd)
			Com_sprintf (sounds, sizeof(sounds), " sounds=%d sounds_ms=%d", cl_soundload.count, cl_soundload.ms);
		// the renderer's own numbers (refexport slot 37)
		render[0] = 0;
		if (re.LogFields)
		{
			render[0] = ' ';
			re.LogFields (1, render + 1, sizeof(render) - 1);
		}
		KPLOG (LA_MAP, LL_INFO, "map.load", "map=%s spawned=%d ms=%d%s%s client_ms=%d world_ms=%d models=%d models_ms=%d images=%d images_ms=%d"
			" clients=%d clients_ms=%d finish_ms=%d warnings=%u errors=%u%s",
			mapname, spawned ? 1 : 0, LOAD_MS (start), server, sounds, LOAD_MS (t0), world_ms, nmodels, models_ms, nimages, images_ms,
			nclients, clients_ms, finish_ms, KPLog_Count (LL_WARN) - warn0, KPLog_Count (LL_ERROR) - err0, render);
	}
	sv_loadinfo.valid = 0;		// each half is used by one load only (a vid_restart reloads without a server spawn)
	cl_soundload.valid = 0;
	cl_soundload.t_serverdata = 0;
	Perf_Reset ();
	CL_NetStats_Reset ();		// net.window starts after the load too (cl_netstats.c)		// the perf window starts after the load (its frames would be one long hitch; kpperf.c)

	// clear any lines of console text
	Con_ClearNotifyNonChat ();

	SCR_UpdateScreen ();
	cl.refresh_prepped = true;
	cl.force_refdef = true;	// make sure we have a valid refdef

	// start the cd track / worldspawn music
	S_MusicPlayString (cl.configstrings[CS_CDTRACK], true);
}

/*
====================
CalcFov
====================
*/
float CalcFov (float fov_x, float width, float height)
{
	float	a;
	float	x;

	if (fov_x < 1 || fov_x > 179)
		Com_Error (ERR_DROP, "Bad fov: %f", fov_x);

	x = width/tan(fov_x/360*M_PI);

	a = atan (height/x);

	a = a*360/M_PI;

	return a;
}

/*
====================
V_AdjustFov

"fov" is the horizontal fov of a 4:3 screen. At any other aspect ratio the vertical fov
stays what it is at 4:3 and the horizontal fov follows (Hor+), so a widescreen shows more to the sides instead
of less above and below. With cl_gunanyfov the view weapon gets its own fixed projection: the vertical fov of
cl_gunfov (default 90) at 4:3, whatever the player's fov, so it looks as approved at fov 90 (73.74 deg vertical)
at any fov and aspect (the viewmodel_fov idea). cl_gunanyfov 0 draws it with the world's projection as in 1999.
====================
*/
static cvar_t	*fov_auto;
cvar_t			*cl_gunanyfov;
static cvar_t	*cl_gunfov;
static cvar_t	*cl_demofov;
static cvar_t	*cl_demofov_base;

static void V_CheckFovCvar (cvar_t *var, qboolean zero_ok, float *good)
{
	char	*end;
	double	v;
	char	buf[32];

	if (!var->modified)
		return;
	var->modified = false;
	v = strtod (var->string, &end);
	if (end == var->string || *end || !((zero_ok && v == 0) || (v >= 1 && v <= 179)))
	{
		Com_Printf ("%s \"%s\" rejected: %s; keeping %g\n", var->name, var->string,
			zero_ok ? "0 (play demos at the recorded fov) or a fov from 1 to 179" : "a fov from 1 to 179", *good);
		Com_sprintf (buf, sizeof(buf), "%g", *good);
		Cvar_Set (var->name, buf);
		var->modified = false;
		return;
	}
	*good = (float)v;
}


static void V_AdjustFov (void)
{
	float	aspect, fov43, fovy43;
	qboolean is43;

	cl.refdef.gun_fov_y = 0;
	if (cl.refdef.width < 1 || cl.refdef.height < 1)
		return;

	aspect = (float)cl.refdef.width / cl.refdef.height;
	is43 = fabs (aspect - 4.0f/3.0f) < 0.002f;
	fov43 = cl.refdef.fov_x;

	if (fov_auto->value && !is43)
	{
		// vertical fov of fov_x at 4:3, then the horizontal fov that gives it at this aspect
		fovy43 = CalcFov (fov43, 4, 3);
		cl.refdef.fov_y = fovy43;
		cl.refdef.fov_x = 2 * atan (tan (fovy43 * M_PI / 360) * aspect) * 180 / M_PI;
	}

	if (cl_gunanyfov->value)
	{
		static float	gunfov = 90;

		V_CheckFovCvar (cl_gunfov, false, &gunfov);
		cl.refdef.gun_fov_y = CalcFov (gunfov, 4, 3);	// the weapon's own projection, whatever the player's fov (cl_gunfov)
	}
}

/*
====================
V_DemoFov

cl_demofov renders demo playback at another fov. A demo carries the recorded player's fov in
every player state (cl_ents.c CL_CalcViewValues), so a recording made at fov 90 always plays at 90. With
cl_demofov > 0 the recorded fov is mapped in tangent space: a recorded fov equal to cl_demofov_base (the
recording player's own fov, 90 by default as in 1999) becomes cl_demofov, and any other recorded fov (zoom,
vehicle, cut-scene camera) keeps its ratio to it:  tan (out/2) = tan (rec/2) * tan (demofov/2) / tan (base/2).
The result is still the 4:3 angle, so Hor+ (V_AdjustFov) applies after it. Live play and the server never see it.
Values outside 0 and 1..179 (cl_demofov) or 1..179 (cl_demofov_base) are refused with a console line, and the
last accepted value is kept.
====================
*/
float V_DemoFov (float recorded)
{
	static float	demofov = 0, base = 90;
	double			t;

	V_CheckFovCvar (cl_demofov, true, &demofov);
	V_CheckFovCvar (cl_demofov_base, false, &base);
	if (!cl.attractloop || demofov <= 0 || recorded < 1 || recorded > 179)
		return recorded;
	t = tan (recorded * M_PI / 360) * tan (demofov * M_PI / 360) / tan (base * M_PI / 360);
	return (float)(atan (t) * 360 / M_PI);
}

//============================================================================

// gun frame debugging functions
void V_Gun_Next_f (void)
{
	gun_frame++;
	Com_Printf ("frame %i\n", gun_frame);
}

void V_Gun_Prev_f (void)
{
	gun_frame--;
	if (gun_frame < 0)
		gun_frame = 0;
	Com_Printf ("frame %i\n", gun_frame);
}

void V_Gun_Model_f (void)
{
	char	name[MAX_QPATH];

	if (Cmd_Argc() != 2)
	{
		gun_model = NULL;
		return;
	}
	Com_sprintf (name, sizeof(name), "models/%s/tris.md2", Cmd_Argv(1));
	gun_model = re.RegisterModel (name);
}

//============================================================================


/*
=================
SCR_DrawCrosshair
=================
*/
void SCR_DrawCrosshair (void)
{
	extern int scr_shot_flags;
	if (!crosshair->value || cl.frame.playerstate.stats[STAT_HIDE_HUD] || (scr_shot_flags & 4))
		return;

	// hide crosshair in free spectator mode (keep when chasing/eyecam or viewing a gun)
	if (cl.frame.playerstate.pmove.pm_type == PM_SPECTATOR &&
		!(cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM) &&
		!cl.frame.playerstate.gunindex)
		return;

	if (crosshair->modified)
	{
		crosshair->modified = false;
		SCR_TouchPics ();
	}

	if (!crosshair_pic[0])
		return;

	{
		float	s = SCR_CrosshairSize ();
		int		w, h;
		const float	*tint = SCR_CrosshairColor ();

		if (tint && re.DrawPicColor && (s == 1.0f || (s > 1.0f && re.Set2DScale)))
		{
			if (s == 1.0f)
				re.DrawPicColor (scr_vrect.x + ((scr_vrect.width - crosshair_width)>>1)
				, scr_vrect.y + ((scr_vrect.height - crosshair_height)>>1), crosshair_pic, tint);
			else
			{
				re.Set2DScale (s);
				re.DrawPicColor ((int)((scr_vrect.x + scr_vrect.width * 0.5f) / s - crosshair_width * 0.5f)
					, (int)((scr_vrect.y + scr_vrect.height * 0.5f) / s - crosshair_height * 0.5f), crosshair_pic, tint);
				re.Set2DScale (1);
			}
			return;
		}

		{
			float alpha = tint ? tint[3] : 1.0f;
			if (s == 1.0f)
			{
				if (alpha < 1.0f)
					re.DrawPicAlpha (scr_vrect.x + ((scr_vrect.width - crosshair_width)>>1)
					, scr_vrect.y + ((scr_vrect.height - crosshair_height)>>1), crosshair_pic, alpha);
				else
					re.DrawPic (scr_vrect.x + ((scr_vrect.width - crosshair_width)>>1)
					, scr_vrect.y + ((scr_vrect.height - crosshair_height)>>1), crosshair_pic);
				return;
			}
			w = (int)(crosshair_width * s);
			h = (int)(crosshair_height * s);
			if (alpha < 1.0f)
				re.DrawStretchPicAlpha (scr_vrect.x + ((scr_vrect.width - w)>>1), scr_vrect.y + ((scr_vrect.height - h)>>1), w, h, crosshair_pic, alpha);
			else
				re.DrawStretchPic (scr_vrect.x + ((scr_vrect.width - w)>>1), scr_vrect.y + ((scr_vrect.height - h)>>1), w, h, crosshair_pic);
		}
	}
}

/*
=================
SCR_CrosshairColor

MH Community Patch v12 parity + legacy KPX support:
  "" or "0"        = original
  "000".."999"     = MH 3-digit RGB ("999" white, "900" red, "090" green, "009" blue, "990" yellow, "909" magenta, "099" cyan)
  "090-900"        = MH health (green -> yellow -> red)
  "999-900"        = MH health2 (white -> red)
  "ddd-ddd"        = general MH health gradient (high-HP RGB -> low-HP RGB)
  "r g b"          = custom RGB (0..1 or 0..255)
  "health" / "1".."8" = legacy KPX indices (1 white, 2 green, 3 blue, 4 yellow, 5 magenta, 6 cyan, 7 red, 8 health)
Alpha comes from crosshairalpha.
=================
*/
static cvar_t	*crosshaircolor;
static cvar_t	*crosshairalpha;
const float *SCR_CrosshairColor (void)
{
	static const float	colors[8][3] =
	{
		{ 1, 1, 1 },		// original
		{ 1, 1, 1 },		// legacy 1: white
		{ 0, 1, 0 },		// legacy 2: green
		{ 0, 0, 1 },		// legacy 3: blue
		{ 1, 1, 0 },		// legacy 4: yellow
		{ 1, 0, 1 },		// legacy 5: magenta
		{ 0, 1, 1 },		// legacy 6: cyan
		{ 1, 0, 0 },		// legacy 7: red
	};
	static float out[4];
	const char *s;
	float alpha;
	int i;

	if (!crosshaircolor)
		crosshaircolor = Cvar_Get ("crosshaircolor", "", CVAR_ARCHIVE);
	if (!crosshairalpha)
		crosshairalpha = Cvar_Get ("crosshairalpha", "1", CVAR_ARCHIVE);

	alpha = crosshairalpha->value;
	if (alpha < 0.0f) alpha = 0.0f;
	if (alpha > 1.0f) alpha = 1.0f;
	out[3] = alpha;

	s = crosshaircolor->string;
	if (!s[0] || !strcmp (s, "0"))
	{
		if (alpha >= 1.0f)
			return NULL;
		out[0] = out[1] = out[2] = 1.0f;
		return out;
	}
	if (!Q_stricmp ((char *)s, "health") || !strcmp (s, "090-900"))
		i = 8;
	else if (strlen (s) == 7 && s[3] == '-'
		&& s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' && s[2] >= '0' && s[2] <= '9'
		&& s[4] >= '0' && s[4] <= '9' && s[5] >= '0' && s[5] <= '9' && s[6] >= '0' && s[6] <= '9')
	{
		int hp = cl.frame.playerstate.stats[STAT_HEALTH];
		float t = hp / 100.0f;
		float r1 = (s[0] - '0') / 9.0f, g1 = (s[1] - '0') / 9.0f, b1 = (s[2] - '0') / 9.0f;
		float r2 = (s[4] - '0') / 9.0f, g2 = (s[5] - '0') / 9.0f, b2 = (s[6] - '0') / 9.0f;

		if (t < 0.0f) t = 0.0f;
		if (t > 1.0f) t = 1.0f;
		out[0] = r2 + (r1 - r2) * t;
		out[1] = g2 + (g1 - g2) * t;
		out[2] = b2 + (b1 - b2) * t;
		return out;
	}
	else if (strlen (s) == 3 && s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' && s[2] >= '0' && s[2] <= '9')
	{
		out[0] = (s[0] - '0') / 9.0f;
		out[1] = (s[1] - '0') / 9.0f;
		out[2] = (s[2] - '0') / 9.0f;
		return out;
	}
	else if (strchr (s, ' '))
	{
		float r = 1.0f, g = 1.0f, b = 1.0f;
		if (sscanf (s, "%f %f %f", &r, &g, &b) == 3)
		{
			if (r > 1.0f || g > 1.0f || b > 1.0f)
			{
				r /= 255.0f;
				g /= 255.0f;
				b /= 255.0f;
			}
			out[0] = r < 0.0f ? 0.0f : (r > 1.0f ? 1.0f : r);
			out[1] = g < 0.0f ? 0.0f : (g > 1.0f ? 1.0f : g);
			out[2] = b < 0.0f ? 0.0f : (b > 1.0f ? 1.0f : b);
			return out;
		}
		i = 0;
	}
	else
		i = (int)crosshaircolor->value;

	if (i == 8)
	{
		int hp = cl.frame.playerstate.stats[STAT_HEALTH];
		if (hp >= 100)
		{
			out[0] = 0.0f; out[1] = 1.0f; out[2] = 0.0f;
		}
		else if (hp >= 50)
		{
			out[0] = (100 - hp) / 50.0f;
			out[1] = 1.0f;
			out[2] = 0.0f;
		}
		else if (hp > 0)
		{
			out[0] = 1.0f;
			out[1] = hp / 50.0f;
			out[2] = 0.0f;
		}
		else
		{
			out[0] = 1.0f; out[1] = 0.0f; out[2] = 0.0f;
		}
		return out;
	}

	if (i <= 0 || i > 7)
	{
		if (alpha >= 1.0f)
			return NULL;
		out[0] = out[1] = out[2] = 1.0f;
		return out;
	}
	out[0] = colors[i][0];
	out[1] = colors[i][1];
	out[2] = colors[i][2];
	return out;
}

/*
=================
SCR_CrosshairSize

crosshairsize (as the community patch's "crosshair size"): the crosshair picture is drawn at this many times its own size
(1 = the original game, the default; 0.5 to 8)
=================
*/
static cvar_t	*crosshairsize;
float SCR_CrosshairSize (void)
{
	float	s;

	if (!crosshairsize)
		crosshairsize = Cvar_Get ("crosshairsize", "1", CVAR_ARCHIVE);
	s = crosshairsize->value;
	if (s < 0.5f)
		s = 0.5f;
	if (s > 8)
		s = 8;
	return s;
}

/* Kingpin light flares: 0x14-byte entries (lightflare_t: lightstyle byte, type byte, pos, size).
   Byte 0 is used by V_RenderView as visibility state (bit 0 = occluded last frame, bit 1 = fixed size). */
typedef struct
{
	byte	flags;
	char	type;		// signed
	vec3_t	pos;
	float	size;
} kp_lightflare_t;

#define	FLARE_NORMAL	0
#define	FLARE_SUN		1		// pos is actually the direction vector
#define	FLARE_AMBER		2
#define	FLARE_RED		3
#define	FLARE_BLUE		4
#define	FLARE_GREEN		5

extern kp_lightflare_t	*cl_lightflare_pool;		/* cl_cin.c */
extern dlight_t			lightflare_dl[64];	/* refdef flare_dlights */
extern int				num_lightflares;
extern cvar_t			*r_sfx_pause;			/* cl_main.c */
extern cvar_t			*r_lightflares;			/* cl_main.c */
static vec3_t			flare_mins = {-8, -8, -8};
static vec3_t			flare_maxs = {8, 8, 8};

/*
==================
V_RenderView

==================
*/
void V_RenderView( float stereo_separation )
{
	extern int entitycmpfnc( const entity_t *, const entity_t * );
	int			i;
	kp_lightflare_t	*fl;
	vec3_t p;

	if (cls.state != ca_active)
		return;

	if (!cl.refresh_prepped)
		return;			// still loading

	if (m_mainmenu_active)	// Kingpin: no refdef while the main menu covers the screen
		return;			// still loading

	if (cl_timedemo->value)
	{
		if (!cl.timedemo_start)
			cl.timedemo_start = Sys_Milliseconds ();
		cl.timedemo_frames++;
	}

	// Kingpin: light flares.  Visible ones become flare dlights (specular lighting in ref_gl) and
	// get glare sprites through re.SFXSpritesNew.
	num_lightflares = 0;

	if (!r_sfx_pause->value && !cl_paused->value && r_lightflares->value)
	{
		for (i=0, fl=cl_lightflare_pool ; i < cl_num_lightflares ; i++, fl++)
		{
			vec3_t		dir, dir2, org, fwd;
			float		dist, dot, alpha, size;
			int			occluded;
			int			spritetype;
			trace_t		tr;

			occluded = 0;

			if (fl->type == FLARE_SUN)
			{
				// pos is the direction vector
				VectorCopy (fl->pos, dir);
				dist = 9999;
				VectorMA (cl.refdef.vieworg, 9999, fl->pos, org);
			}
			else
			{
				VectorCopy (fl->pos, org);
				VectorSubtract (org, cl.refdef.vieworg, dir);
				dist = VectorNormalize (dir);
				if (dist < 0.1)
					dist = 0.1;
				else if (dist > 2000)
				{
					fl->flags = 1;
					continue;
				}

				// add a flare dlight for the renderer
				if (num_lightflares < 64)
				{
					if (PF_inPVS (cl.refdef.vieworg, org))
					{
						VectorCopy (org, lightflare_dl[num_lightflares].origin);
						lightflare_dl[num_lightflares].color[0] = 1;
						lightflare_dl[num_lightflares].color[1] = 1;
						lightflare_dl[num_lightflares].color[2] = 1;
						lightflare_dl[num_lightflares].intensity = 64;
						num_lightflares++;
					}
				}
			}

			AngleVectors (cl.refdef.viewangles, fwd, NULL, NULL);
			dot = DotProduct (fwd, dir);	// the x87 DotProduct of game/q_shared.h

			if (fl->type == FLARE_SUN)
			{
				if (dot < -0.2)
					continue;
			}
			else
			{
				if (dot < 0.1)
				{
					fl->flags = 1;
					continue;
				}
				if (!PF_inPVS (cl.refdef.vieworg, org))
				{
					fl->flags = 1;
					continue;
				}
			}

			VectorSubtract (org, cl.refdef.vieworg, dir2);
			VectorNormalize (dir2);

			if (fl->type == FLARE_SUN)
			{
				int		total = 0, hits = 0;
				vec3_t	c, d, right, up, tmp;
				vec3_t	fwd2;
				float	len;
				float	a, b;

				// is the sun behind glass / sky?
				tr = CL_PMTrace (cl.refdef.vieworg, flare_mins, flare_maxs, org);
				while (tr.contents & 0x80)
				{
					VectorMA (tr.endpos, 12, dir2, tmp);
					tr = CL_PMTrace (tmp, flare_mins, flare_maxs, org);
				}

				AngleVectors (cl.refdef.viewangles, fwd2, right, up);

				if (tr.fraction < 1 && !(tr.surface->flags & SURF_SKY))
				{
					// partially covered: sample a grid across the sun
					for (a = -8 ; a <= 8.0 ; a += 4.0)
					{
						for (b = -8 ; b <= 8.0 ; b += 4.0)
						{
							vec3_t	s, e;

							VectorMA (cl.refdef.vieworg, a, right, s);
							VectorMA (org, b, up, e);
							tr = CL_PMTrace (s, vec3_origin, vec3_origin, e);
							if (tr.fraction != 1 && (tr.surface->flags & SURF_SKY))
								hits++;
							total++;
						}
					}
				}

				alpha = ((0.7 - dot) - 0.5) + 1.0;
				if (alpha > 1.0f)
					alpha = 1.0;
				if (total)
					alpha = (float)hits / ((float)total * 1.0) * alpha;

				size = (float)((((1.0 - dot) + 1.0) * 0.5) * fl->size) * 10;

				VectorMA (cl.refdef.vieworg, 640, fl->pos, org);
				VectorMA (cl.refdef.vieworg, 320, fwd2, c);
				VectorSubtract (org, c, d);
				len = VectorNormalize (d);

				{
					float	s1;
					float	col[3];
					float	al;

					// the lens flare chain along the line from screen centre to the sun
					VectorMA (c, len * 0.5, d, p);
					col[0] = 0.3; col[1] = 1; col[2] = 0.6;
					s1 = size * 0.2;
					al = alpha * 0.3;
					re.SFXSpritesNew (15, 12, p, col, 0, 0.01, al, al, 0, s1, s1, s1, s1);

					VectorMA (c, len * 0.25, d, p);
					s1 = size * 0.2;
					col[0] = 0.6; col[1] = 0.8; col[2] = 1;
					al = alpha * 0.2;
					re.SFXSpritesNew (14, 12, p, col, 0, 0.01, al, al, 0, s1, s1, s1, s1);

					VectorMA (c, len * -0.25, d, p);
					col[0] = 0.8; col[1] = 1; col[2] = 0.5;
					s1 = size * 0.4;
					al = alpha * 0.1;
					re.SFXSpritesNew (13, 12, p, col, 0, 0.01, al, al, 0, s1, s1, s1, s1);

					VectorMA (c, len * -0.75, d, p);
					col[0] = 1; col[1] = 1; col[2] = 1;
					al = alpha + alpha;
					re.SFXSpritesNew (11, 12, p, col, 0, 0.01, al, al, 0, size, size, size, size);
				}

				if (dot < 0.3)
				{
					float	t = (0.3 - dot) * 3.3333333333333335;

					size = (t * t * alpha * 5.0 + 1.0) * size;
				}
			}
			else
			{
				vec3_t	tmp;

				// ordinary flare: hidden behind world / windows / solid entities?
				tr = CL_PMTrace (cl.refdef.vieworg, vec3_origin, vec3_origin, org);
				do
				{
					if (!(tr.contents & CONTENTS_ALPHA) && !(tr.contents & (CONTENTS_LADDER | CONTENTS_PLAYERCLIP)))
						break;
					VectorMA (tr.endpos, 6, dir2, tmp);
					tr = CL_PMTrace (tmp, vec3_origin, vec3_origin, org);
				} while (!(tr.contents & CONTENTS_SOLID));

				if (tr.fraction < 1 || tr.startsolid)
				{
					occluded = 1;
					if (fl->flags & 1)
						continue;
					fl->flags |= 1;
				}
				else
					fl->flags &= 0xfe;

				if (dist > 256.0)
					alpha = 1;
				else
					alpha = dist * (1.0/256);
				if (alpha > 0.0)
					alpha = alpha * alpha;
				if (alpha < 0)
					alpha = 0;
				else if (alpha > 0.8f)
					alpha = 0.8f;

				if (fl->flags & 2)
					size = fl->size;
				else
				{
					size = (((1.0 - dot) + 1.0) * 0.5) * fl->size;
					if (dist > 64.0)
						size = (dist * (1.0/384)) * size;
				}
			}

			switch (fl->type)
			{
			case FLARE_NORMAL:
			case FLARE_SUN:
				spritetype = 10;
				break;
			case FLARE_AMBER:
				spritetype = 0x11;
				break;
			case FLARE_RED:
				spritetype = 0x12;
				break;
			case FLARE_BLUE:
				spritetype = 0x14;
				break;
			case FLARE_GREEN:
				spritetype = 0x13;
				break;
			}

			if (occluded)
			{
				fl->flags |= 1;
				re.SFXSpritesNew (spritetype, 12, org, vec3_origin, 0, 0.1, alpha, 0, 0, size, size, size, size);
			}
			else
			{
				fl->flags &= 0xfe;
				re.SFXSpritesNew (spritetype, 12, org, vec3_origin, 0, 0.01, alpha, alpha, 0, size, size, size, size);
			}
		}
	}

	// an invalid frame will just use the exact previous refdef
	// we can't use the old frame if the video mode has changed, though...
	if ( cl.frame.valid && (cl.force_refdef || !cl_paused->value) )
	{
		cl.force_refdef = false;

		V_ClearScene ();

		// build a refresh entity list and calc cl.sim*
		// this also calls CL_CalcViewValues which loads
		// v_forward, etc.
		CL_AddEntities ();

		if (cl_testparticles->value)
			V_TestParticles ();
		if (cl_testentities->value)
			V_TestEntities ();
		if (cl_testlights->value)
			V_TestLights ();
		if (cl_testblend->value)
		{
			cl.refdef.blend[0] = 1;
			cl.refdef.blend[1] = 0.5;
			cl.refdef.blend[2] = 0.25;
			cl.refdef.blend[3] = 0.5;
		}

		// offset vieworg appropriately if we're doing stereo separation
		if ( stereo_separation != 0 )
		{
			VectorScale( cl.v_right, stereo_separation, p );
			VectorAdd( cl.refdef.vieworg, p, cl.refdef.vieworg );
		}

		// never let it sit exactly on a node line, because a water plane can
		// dissapear when viewed with the eye exactly on it.
		// the server protocol only specifies to 1/8 pixel, so add 1/16 in each axis
		cl.refdef.vieworg[0] += 1.0/16;
		cl.refdef.vieworg[1] += 1.0/16;
		cl.refdef.vieworg[2] += 1.0/16;

		cl.refdef.x = scr_vrect.x;
		cl.refdef.y = scr_vrect.y;
		cl.refdef.width = scr_vrect.width;
		cl.refdef.height = scr_vrect.height;
		cl.refdef.fov_y = CalcFov (cl.refdef.fov_x, cl.refdef.width, cl.refdef.height);
		V_AdjustFov ();
		{
			extern void CL_AddCasings (void);		/* cl_casings.c: after the fovs are known, last in the entity list */

			CL_AddCasings ();
		}
		cl.refdef.areabits = cl.frame.areabits;
		cl.refdef.time = cl.time*0.001;
		{
			extern float	cl_time_frac;	/* cl_main.c: the exact time of the frame */

			if (cl_time_frac)
				cl.refdef.time = (cl.time + (double)cl_time_frac) * 0.001;
		}

		if (!cl_add_entities->value)
			r_numentities = 0;
		if (!cl_add_particles->value)
			r_numparticles = 0;
		if (!cl_add_lights->value)
			r_numdlights = 0;
		if (!cl_add_blend->value)
		{
			VectorClear (cl.refdef.blend);
		}

		cl.refdef.num_weather_particles = r_numweatherparticles;
		cl.refdef.num_particles = r_numparticles;
		cl.refdef.num_dlights = r_numdlights;
		cl.refdef.num_flare_dlights = num_lightflares;
		cl.refdef.num_lightpaints = r_numlightpaints;
		cl.refdef.num_entities = r_numentities;
		cl.refdef.entities = r_entities;
		cl.refdef.weather_particles = r_weather_particles;
		cl.refdef.particles = r_particles;
		cl.refdef.dlights = r_dlights;
		cl.refdef.lightstyles = r_lightstyles;

		cl.refdef.flare_dlights = lightflare_dl;
		cl.refdef.lightpaints = r_lightpaints;

		cl.refdef.rdflags = cl.frame.playerstate.rdflags;
		if (cl_paused->value)
			cl.refdef.rdflags |= 4;	// paused-frame flag (Q2 RDF_IRGOGGLES value)

		// sort entities for better cache locality
#ifdef KP_OPTIONAL_RAGDOLL
        rd_joy_scene_sort (cl.refdef.entities, cl.refdef.num_entities, sizeof( cl.refdef.entities[0] ), (int (*)(const void *, const void *))entitycmpfnc);
#else
        qsort( cl.refdef.entities, cl.refdef.num_entities, sizeof( cl.refdef.entities[0] ), (int (*)(const void *, const void *))entitycmpfnc );
#endif
	}

	{
		extern void CL_AnimSend (void);		/* cl_anim.c: the animation requests that go with the entities (also when the last refdef is re-rendered) */

		CL_AnimSend ();
	}
	CL_KPX_UpdateCashParticles ();
	CL_KPX_SubmitWorldWheels ();
	CL_KPX_SubmitRendererVisuals ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_before_render (cl.time * 0.001, cl.refdef.entities, cl.refdef.num_entities);
#endif
	if (Com_ServerState () && Cvar_VariableValue ("maxclients") <= 1)
	{
		static cvar_t *bench_cam, *bench_fly, *bench_quit;
		static byte bench_areabits[MAX_MAP_AREAS / 8];
		static int fly_step, quit_frames, quit_sent;
		float x0, y0, z0, p0, ya0, r0, x1, y1, z1, p1, ya1;
		int nframes = 0;

		if (!bench_cam)
			bench_cam = Cvar_Get ("cl_bench_cam", "", 0);
		if (!bench_fly)
			bench_fly = Cvar_Get ("cl_bench_fly", "", 0);
		if (!bench_quit)
			bench_quit = Cvar_Get ("cl_bench_quit", "0", 0);
		if (bench_quit->modified)
		{
			bench_quit->modified = false;
			quit_frames = 0;
			quit_sent = 0;
		}
		if (bench_quit->value > 0 && !(cl.refdef.rdflags & RDF_NOWORLDMODEL))
		{
			quit_frames++;
			if (quit_frames >= (int)bench_quit->value && !quit_sent)
			{
				quit_sent = 1;
				Cbuf_AddText ("quit\n");
			}
		}
		if (bench_fly->modified)
		{
			bench_fly->modified = false;
			fly_step = 0;
		}
		if (bench_fly->string[0] &&
			sscanf (bench_fly->string, "%f %f %f %f %f %f %f %f %f %f %d",
				&x0, &y0, &z0, &p0, &ya0, &x1, &y1, &z1, &p1, &ya1, &nframes) == 11 && nframes > 0)
		{
			float frac = nframes > 1 ? (float)(fly_step % nframes) / (float)(nframes - 1) : 0.0f;
			fly_step++;
			cl.refdef.vieworg[0] = x0 + (x1 - x0) * frac;
			cl.refdef.vieworg[1] = y0 + (y1 - y0) * frac;
			cl.refdef.vieworg[2] = z0 + (z1 - z0) * frac;
			cl.refdef.viewangles[0] = p0 + (p1 - p0) * frac;
			cl.refdef.viewangles[1] = ya0 + (ya1 - ya0) * frac;
			cl.refdef.viewangles[2] = 0.0f;
			memset (bench_areabits, 255, sizeof (bench_areabits));
			cl.refdef.areabits = bench_areabits;
		}
		else if (bench_cam->string[0] &&
			sscanf (bench_cam->string, "%f %f %f %f %f %f",
				&x0, &y0, &z0, &p0, &ya0, &r0) == 6)
		{
			cl.refdef.vieworg[0] = x0;
			cl.refdef.vieworg[1] = y0;
			cl.refdef.vieworg[2] = z0;
			cl.refdef.viewangles[0] = p0;
			cl.refdef.viewangles[1] = ya0;
			cl.refdef.viewangles[2] = r0;
			memset (bench_areabits, 255, sizeof (bench_areabits));
			cl.refdef.areabits = bench_areabits;
		}
	}
	re.RenderFrame (&cl.refdef);
	if (cl_stats->value)
	{
		static char last_stats[128];
		char stats_buf[128];
		Com_sprintf (stats_buf, sizeof(stats_buf),
			"ent:%i  frame:%i  lt:%i  part:%i  wpart:%i",
			r_numentities, cl.frame.num_entities, r_numdlights, r_numparticles, r_numweatherparticles);
		if (strcmp (stats_buf, last_stats) != 0)
		{
			strcpy (last_stats, stats_buf);
			Com_Printf ("%s\n", stats_buf);
		}
	}
	if ( log_stats->value && ( log_stats_file != 0 ) )
		fprintf( log_stats_file, "%i,%i,%i,",r_numentities, r_numdlights, r_numparticles);


	SCR_AddDirtyPoint (scr_vrect.x, scr_vrect.y);
	SCR_AddDirtyPoint (scr_vrect.x+scr_vrect.width-1,
		scr_vrect.y+scr_vrect.height-1);

	SCR_DrawCrosshair ();
}


/*
=============
V_Viewpos_f
=============
*/
void V_Viewpos_f (void)
{
	Com_Printf ("(%i %i %i) : %i\n", (int)cl.refdef.vieworg[0],
		(int)cl.refdef.vieworg[1], (int)cl.refdef.vieworg[2], 
		(int)cl.refdef.viewangles[YAW]);
}

void cam_pos_f (void)
{
	Com_Printf ("pos : (%i %i %i) : ang : (%i %i %i)\n", (int)cl.refdef.vieworg[0],
		(int)cl.refdef.vieworg[1], (int)cl.refdef.vieworg[2],
		(int)cl.refdef.viewangles[0], (int)cl.refdef.viewangles[1],
		(int)cl.refdef.viewangles[2]);
}

/*
=============
V_Init
=============
*/
void V_Init (void)
{
	V_EnsurePools ();

	Cmd_AddCommand ("gun_next", V_Gun_Next_f);
	Cmd_AddCommand ("gun_prev", V_Gun_Prev_f);
	Cmd_AddCommand ("gun_model", V_Gun_Model_f);

	Cmd_AddCommand ("viewpos", V_Viewpos_f);
	Cmd_AddCommand ("cam_pos", cam_pos_f);

	crosshair = Cvar_Get ("crosshair", "0", CVAR_ARCHIVE);
	SCR_CrosshairSize ();		// registers crosshairsize
	SCR_CrosshairColor ();		// registers crosshaircolor
	fov_auto = Cvar_Get ("cl_adjustfov", "1", CVAR_ARCHIVE);	// Hor+; community-patch name (was fov_auto; the patch's default is not published, ours stays 1)
	cl_gunanyfov = Cvar_Get ("cl_gunanyfov", "1", CVAR_ARCHIVE);
	cl_gunfov = Cvar_Get ("cl_gunfov", "90", CVAR_ARCHIVE);				// the view weapon's own fov (4:3 basis) with cl_gunanyfov
	cl_demofov = Cvar_Get ("cl_demofov", "0", CVAR_ARCHIVE);			// demo playback fov, 0 = as recorded (V_DemoFov)
	cl_demofov_base = Cvar_Get ("cl_demofov_base", "90", 0);		// the recording player's own fov

	cl_testblend = Cvar_Get ("cl_testblend", "0", 0);
	cl_testparticles = Cvar_Get ("cl_testparticles", "0", 0);
	cl_testentities = Cvar_Get ("cl_testentities", "0", 0);
	cl_testlights = Cvar_Get ("cl_testlights", "0", 0);

	cl_stats = Cvar_Get ("cl_stats", "0", 0);
	cl_rearviewmirror = Cvar_Get ("cl_rearviewmirror", "0", 0);
	Cvar_Get ("cl_bench_cam", "", 0);
	Cvar_Get ("cl_bench_fly", "", 0);
	Cvar_Get ("cl_bench_quit", "0", 0);
}
