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
 * cl_casings.c: the view-weapon casing ejector, the engine part.
 *
 * The numbers, the generator, the integrator and the view mapping are in cl_casingcore.c (no engine dependency, unit-tested). This file connects them:
 *   - CL_CasingsLoad (CL_PrepRefresh): every model of the map whose declaration (X.frames) has eject events names an X.eject; each is read once, with the map,
 *     with its casing model and impact sounds (a rejected file prints its errors and one summary line, and its events then do nothing);
 *   - CL_CasingEvent (CL_AnimFireEvents): an eject event of the view weapon becomes a pending ejection at its display time;
 *   - CL_CasingsGun (CL_AddViewWeapon): what the weapon looked like this frame (the port is mapped from it);
 *   - CL_AddCasings (V_RenderView, after the field of view is known): the pending ejections become casings, every casing advances on its own fixed
 *     steps (the trace is the world and the frame's brush models), impacts make sounds, and the casings are drawn as ordinary entities, last in the list.
 * No casing exists without an X.eject: every hook is a test of a count.
 */
#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_casingcore.h"
#include "cl_animcore.h"

cvar_t	*cl_casings, *cl_casingmax, *cl_casingseed, *cl_casingdebug, *cl_casinglog, *cl_casinghandoff;

#define CASE_MAX_EJECTORS	8
#define CASE_MAX_LIVE		64
#define CASE_MAX_PENDING	32

typedef struct
{
	char			name[96];			// the X.eject (game-relative)
	int				state;				// 0 free, 1 loaded, 2 rejected
	cas_def_t		def;
	struct model_s	*model;
	struct sfx_s	*sfx[CAS_NSURF];
	cas_rng_t		rng;
	int				nej;				// ejections attempted (the n-th of the map)
	cas_t			live[CASE_MAX_LIVE];	// oldest first
	int				nlive;
	int				serial[CASE_MAX_LIVE];	// the number of each live casing's ejection
	int				hide_mi;			// the model index of `hide model` (0: not in the map's models)
} ejector_t;

typedef struct { int ej, t; } pending_t;

static ejector_t	ej[CASE_MAX_EJECTORS];
static int			ej_n;
static pending_t	pend[CASE_MAX_PENDING];
static int			npend;
static int			ej_loaded;			// loaded ejectors: every hook tests this
int					ej_hide_active;		// the model index the packet entities skip this frame (0: none)
static int			cas_scene_have;		// a scene was built since the last clear
static int			cas_scene_time, cas_scene_epoch, cas_scene_frame;	// that scene's time, epoch and framecount

// what CL_AddViewWeapon submitted this frame
static struct
{
	int		valid;
	vec3_t	origin, angles;
	int		has_rigid;
	vec3_t	rig_off, rig_ang;
	vec3_t	vel;
	int		lefthand;
} gun;

static struct
{
	int		events, ejected, drop_nogun, drop_solid, drop_full, impacts, sounds, rests, expired, evicted, hitch, hide_skips;
} st;

static FILE		*log_file;
static char		log_name[256];

static void CasPrint (const char *fmt, ...)
{
	char	text[512];
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (text, sizeof(text), fmt, ap);
	text[sizeof(text) - 1] = 0;
	va_end (ap);
	if (cl_casinglog && cl_casinglog->string[0])
	{
		if (!log_file || strcmp (log_name, cl_casinglog->string))
		{
			if (log_file)
				fclose (log_file);
			strncpy (log_name, cl_casinglog->string, sizeof(log_name) - 1);
			log_name[sizeof(log_name) - 1] = 0;
			log_file = FS_fopen (log_name, "a");
		}
		if (log_file)
		{
			fprintf (log_file, "%s\n", text);
			fflush (log_file);
		}
	}
	if (cl_casingdebug && cl_casingdebug->value >= 1)
		Com_Printf ("%s\n", text);
}

static int CasLogging (void)
{
	return (cl_casinglog && cl_casinglog->string[0]) || (cl_casingdebug && cl_casingdebug->value >= 1);
}

//=============================================================================
// loading

static void LoadReport (void *ctx, int warn, const char *file, int line, const char *text)
{
	(void)ctx;
	if (line > 0)
		Com_Printf ("%s line %i: %s%s\n", file, line, warn ? "warning: " : "", text);
	else
		Com_Printf ("%s: %s%s\n", file, warn ? "warning: " : "", text);
}

static int LoadExists (void *ctx, int kind, const char *name)
{
	char	p[200];
	int		n = (int)strlen (name);

	(void)ctx;
	if (kind == 1)
	{
		Com_sprintf (p, sizeof(p), "sound/%s", name);
		if (FS_FileGamedir (p) >= 0)
			return 1;
		n = (int)strlen (p);
		if (n > 4 && !Q_strcasecmp (p + n - 4, ".wav"))
		{
			strcpy (p + n - 4, ".ogg");
			return FS_FileGamedir (p) >= 0;
		}
		return 0;
	}
	if (FS_FileGamedir ((char *)name) >= 0)
		return 1;
	if (n > 4 && (!Q_strcasecmp ((char *)name + n - 4, ".mdx") || !Q_strcasecmp ((char *)name + n - 4, ".md2")))
	{
		Com_sprintf (p, sizeof(p), "%.*s.glb", n - 4, name);
		if (FS_FileGamedir (p) >= 0)
			return 1;
		Com_sprintf (p, sizeof(p), "%.*s.gltf", n - 4, name);
		if (FS_FileGamedir (p) >= 0)
			return 1;
		Com_sprintf (p, sizeof(p), "%.*s.md3", n - 4, name);		// an MD3-only casing model
		return FS_FileGamedir (p) >= 0;
	}
	return 0;
}

// the ejector of this X.eject, loading it when it is not yet (once: a rejected file stays rejected). NULL: none, or rejected.
static ejector_t *CasFind (const char *name, int load)
{
	int			i, len;
	void		*buf = NULL;
	ejector_t	*e;

	for (i = 0; i < ej_n; i++)
		if (!Q_strcasecmp (ej[i].name, (char *)name))
			return ej[i].state == 1 ? &ej[i] : NULL;
	if (!load || !cl_casings || !cl_casings->value || ej_n >= CASE_MAX_EJECTORS || strlen (name) >= sizeof(ej[0].name))
		return NULL;
	e = &ej[ej_n++];
	memset (e, 0, sizeof(*e));
	strcpy (e->name, name);
	e->state = 2;
	len = FS_LoadFile ((char *)name, &buf);
	if (len < 0 || !buf)
	{
		Com_Printf ("%s: cannot read the file\n", name);
		return NULL;
	}
	CAS_Parse ((const char *)buf, len, name, &e->def, LoadReport, NULL);
	FS_FreeFile (buf);
	if (!e->def.errors)
		CAS_CheckFiles (&e->def, name, LoadExists, NULL, LoadReport, NULL);
	if (e->def.errors)
	{
		Com_Printf ("%s rejected: %i error(s), none of the file is applied\n", name, e->def.errors);
		return NULL;
	}
	e->model = re.RegisterModel (e->def.model);
	for (i = 0; i < CAS_NSURF; i++)
		if (e->def.sound[i][0])
			e->sfx[i] = S_RegisterSound (e->def.sound[i]);
	e->rng.s = (cl_casingseed && cl_casingseed->value) ? (unsigned)cl_casingseed->value : CAS_Seed (name);
	if (!e->rng.s)
		e->rng.s = 1;
	e->state = 1;
	ej_loaded++;
	if (e->def.hide_model[0])
		for (i = 1; i < CL_MAX_MODELS() && cl.configstrings[CL_CS_MODELS() + i][0]; i++)
			if (!Q_strcasecmp (cl.configstrings[CL_CS_MODELS() + i], e->def.hide_model))
				e->hide_mi = i;
	return e;
}

void CL_CasingsClear (void)
{
	memset (ej, 0, sizeof(ej));
	ej_n = 0;
	ej_loaded = 0;
	npend = 0;
	ej_hide_active = 0;
	gun.valid = 0;
	memset (&st, 0, sizeof(st));
	cas_scene_have = 0;
}

// removes the casings in the air and the ejections still to come; the map's ejectors stay loaded
void CL_CasingsRemove (void)
{
	int		i;

	for (i = 0; i < ej_n; i++)
		ej[i].nlive = 0;
	npend = 0;
	gun.valid = 0;
	cas_scene_have = 0;
}

// CL_PrepRefresh, after the map's models are registered: every model declaration with eject events names its X.eject
void CL_CasingsLoad (void)
{
	int		i;

	CL_CasingsClear ();
	if (!cl_casings || !cl_casings->value || !re.ModelAnimDef)
		return;
	for (i = 1; i < CL_MAX_MODELS() && cl.configstrings[CL_CS_MODELS() + i][0]; i++)
	{
		const ranim_def_t	*def = cl.model_draw[i] ? re.ModelAnimDef (cl.model_draw[i]) : NULL;

		if (def && def->eject[0])
			CasFind (def->eject, 1);
	}
}

//=============================================================================
// events

void CL_CasingEvent (const char *eject_name, int t_ms)
{
	ejector_t	*e;

	if (!cl_casings || !cl_casings->value)
		return;
	e = CasFind (eject_name, 1);
	if (!e)
		return;
	st.events++;
	if (npend >= CASE_MAX_PENDING)
		return;
	pend[npend].ej = (int)(e - ej);
	pend[npend].t = t_ms;
	npend++;
}

// CL_AddViewWeapon: the weapon as submitted this frame
void CL_CasingsGun (const float *origin, const float *angles, int anim_handle, const player_state_t *ps, const player_state_t *ops)
{
	const ranim_req_t			*rq;
	int							i;

	if (!ej_loaded)
		return;
	if (Cvar_VariableValue ("hand") == 2)
		return;			// the weapon is not drawn
	gun.valid = 1;
	for (i = 0; i < 3; i++)
	{
		gun.origin[i] = origin[i];
		gun.angles[i] = angles[i];
		gun.vel[i] = (ops->pmove.velocity[i] + cl.lerpfrac * (ps->pmove.velocity[i] - ops->pmove.velocity[i])) * 0.125f;
	}
	rq = CL_AnimReqOf (anim_handle);
	gun.has_rigid = rq && rq->has_rigid;
	for (i = 0; i < 3; i++)
	{
		gun.rig_off[i] = gun.has_rigid ? rq->offset[i] : 0;
		gun.rig_ang[i] = gun.has_rigid ? rq->angles[i] : 0;
	}
	gun.lefthand = Cvar_VariableValue ("hand") == 1;
}

// time that passed while no scene was built (a pause) is not a hitch: the casings and the pending ejections move on by it
static void CasSkipPause (void)
{
	int		gap = 0, i, k;
	int		frame_ms = (int)(cls.frametime * 1000.0f + 0.5f);

	if (cas_scene_have && cl.servercount == cas_scene_epoch && cls.framecount - cas_scene_frame > 1)
		gap = cl.time - cas_scene_time - frame_ms;
	cas_scene_have = 1;
	cas_scene_time = cl.time;
	cas_scene_epoch = cl.servercount;
	cas_scene_frame = cls.framecount;
	if (gap <= 0)
		return;
	for (k = 0; k < ej_n; k++)
		for (i = 0; i < ej[k].nlive; i++)
		{
			ej[k].live[i].t0 += gap;
			ej[k].live[i].end_ms += gap;
		}
	for (i = 0; i < npend; i++)
		pend[i].t += gap;
}

// the model index the packet entities skip while the view weapon has an ejector with `hide model`
void CL_CasingsHideBegin (void)
{
	const ranim_def_t			*d;
	ejector_t					*e;

	CasSkipPause ();
	ej_hide_active = 0;
	if (!ej_loaded || !cl_casings->value)
		return;
	d = CL_AnimViewWeaponDef ();
	if (!d || !d->eject[0])
		return;
	e = CasFind (d->eject, 0);
	if (e)
		ej_hide_active = e->hide_mi;
}

int CL_CasingHidden (int modelindex)
{
	if (ej_hide_active && modelindex == ej_hide_active)
	{
		st.hide_skips++;
		return 1;
	}
	return 0;
}

//=============================================================================
// the world

static char	cas_last_solid[80];

static void CasTrace (void *ctx, const float *s, const float *e, float r, cas_trace_t *out)
{
	vec3_t		mins, maxs;
	trace_t		t;
	int			i, brush = 0;

	(void)ctx;
	mins[0] = mins[1] = mins[2] = -r;
	maxs[0] = maxs[1] = maxs[2] = r;
	t = CM_BoxTrace ((float *)s, (float *)e, mins, maxs, 0, MASK_SOLID);
	for (i = 0; i < cl.frame.num_entities; i++)
	{
		entity_state_t	*ent = &cl_parse_entities[(cl.frame.parse_entities + i) & cl_parse_entities_mask];
		cmodel_t		*cmodel;
		trace_t			tb;

		if (ent->solid != 31 || cl_model_clip_gen != CM_MapGeneration ())
			continue;
		cmodel = cl.model_clip[ent->modelindex];
		if (!cmodel)
			continue;
		if (t.allsolid)
			break;
		tb = CM_TransformedBoxTrace ((float *)s, (float *)e, mins, maxs, cmodel->headnode, MASK_SOLID, ent->origin, ent->angles);
		if (tb.allsolid || tb.startsolid || tb.fraction < t.fraction)
		{
			if (t.startsolid)
			{
				t = tb;
				t.startsolid = true;
			}
			else
				t = tb;
			brush = 1;
			if (tb.startsolid || tb.allsolid)
				Com_sprintf (cas_last_solid, sizeof(cas_last_solid), " [brush entity %i model %s]", ent->number, cl.configstrings[CL_CS_MODELS() + ent->modelindex]);
		}
		else if (tb.startsolid)
			t.startsolid = true;
	}
	out->fraction = t.fraction;
	VectorCopy (t.endpos, out->endpos);
	VectorCopy (t.plane.normal, out->normal);
	out->surfflags = t.surface ? t.surface->flags : 0;
	out->startsolid = t.startsolid || t.allsolid;
	out->brush = brush;
}

//=============================================================================
// per frame

static void CasRemove (ejector_t *e, int i)
{
	memmove (&e->live[i], &e->live[i + 1], (e->nlive - i - 1) * sizeof(e->live[0]));
	memmove (&e->serial[i], &e->serial[i + 1], (e->nlive - i - 1) * sizeof(e->serial[0]));
	e->nlive--;
}

static void CasSpawn (ejector_t *e, int t_ms, const cas_view_t *view)
{
	cas_draw_t	dr;
	vec3_t		vm, pos, vel, ang0, mins, maxs;
	trace_t		tr;
	cas_t		c;
	int			n, limit;

	CAS_Draw (&e->rng, &e->def, &dr);			// the draws are made for every ejection, dropped or not: the n-th casing of a map is the same
	n = ++e->nej;
	if (CasLogging ())
		CasPrint ("E %i t=%i seed=%u speed=%.4f yaw=%.4f pitch=%.4f spin=%.3f,%.3f,%.3f", n, t_ms, dr.seed, dr.speed, dr.yaw, dr.pitch, dr.spin[0], dr.spin[1], dr.spin[2]);
	if (!view)
	{
		st.drop_nogun++;
		if (CasLogging ())
			CasPrint ("X %i t=%i dropped: no view weapon this frame", n, t_ms);
		return;
	}
	CAS_LaunchDir (dr.speed, dr.yaw, dr.pitch, vm);
	if (cl_casinghandoff && cl_casinghandoff->value > 0)
	{
		// the casing lives in the weapon's space (the port as the weapon's model places it, k = 1); CL_AddCasings draws it in the
		// weapon's projection at first and hands it over to the world's (CasHandoff)
		cas_view_t	gv = *view;

		gv.k = 1;
		CAS_ToWorld (&gv, e->def.port, vm, e->def.inherit, pos, vel);
	}
	else
		CAS_ToWorld (view, e->def.port, vm, e->def.inherit, pos, vel);	// the port mapped into the world's projection, world-true from the start
	// the eye to the port: a wall in the way stops the casing at the wall; a start in solid drops the ejection
	mins[0] = mins[1] = mins[2] = -e->def.radius;
	maxs[0] = maxs[1] = maxs[2] = e->def.radius;
	tr = CM_BoxTrace ((float *)view->vieworg, pos, mins, maxs, 0, MASK_SOLID);
	if (tr.startsolid || tr.allsolid)
	{
		st.drop_solid++;
		if (CasLogging ())
			CasPrint ("X %i t=%i dropped: the port is in solid", n, t_ms);
		return;
	}
	if (tr.fraction < 1)
		VectorCopy (tr.endpos, pos);
	ang0[0] = 0;
	ang0[1] = view->gun_angles[1];
	ang0[2] = 0;
	CAS_Init (&c, &e->def, t_ms, pos, vel, ang0, &dr, view->lefthand);
	limit = e->def.max;
	if (cl_casingmax && (int)cl_casingmax->value < limit)
		limit = (int)cl_casingmax->value;
	if (limit < 1)
		limit = 1;
	while (e->nlive >= limit)
	{
		st.evicted++;
		if (CasLogging ())
			CasPrint ("X %i t=%i removed: the oldest of %i (max)", e->serial[0], t_ms, limit);
		CasRemove (e, 0);
	}
	e->live[e->nlive] = c;
	e->serial[e->nlive] = n;
	e->nlive++;
	st.ejected++;
	if (CasLogging ())
		CasPrint ("S %i t=%i pos=%.3f,%.3f,%.3f vel=%.3f,%.3f,%.3f k=%.5f hand=%i", n, t_ms, c.pos[0], c.pos[1], c.pos[2], c.vel[0], c.vel[1], c.vel[2], view->k, view->lefthand);
}

/*
CasHandoff: with its own projection (cl_gunfov) the weapon is drawn with a wider fov than the world, so an object of the world at the
weapon's eye-space position looks 1/k times too large (k = tan (fov_y / 2) / tan (gun_fov_y / 2): 0.767 at fov 75 and cl_gunfov 90) and its lateral
motion 1/k too fast. A casing is drawn in the WEAPON'S projection when it leaves the port and in the WORLD'S once it has flown clear: about the eye,
its lateral eye coordinates and its size are multiplied by s, which goes from k at the ejection to 1 after cl_casinghandoff milliseconds (smoothstep).
At s = k it is drawn exactly as the weapon's projection would draw it (the same screen position, size and motion as at fov = cl_gunfov); at s = 1 it is
the world object the physics moves (the depth is never changed, so the depth test against the world stays right). The physics is not touched.
The entity scale of Kingpin's renderer is s = scale + 1 with a model-space z offset of scale x 24 after the scale (gl_rmdraw.c, for 1999's
characters); that offset is taken back here along the casing's own z axis (the renderer's rotation: yaw about z, pitch about y, -roll about x).
*/
static void CasHandoff (entity_t *ent, int age_ms, float kk)
{
	float	b, sc, d[3], x, l, u, ax[3], cy, sy, cp, sp, cr, sr;
	int		i;

	if (!cl_casinghandoff || cl_casinghandoff->value <= 0 || kk == 1)
		return;
	b = age_ms / cl_casinghandoff->value;
	if (b >= 1)
		return;
	if (b < 0)
		b = 0;
	b = b * b * (3 - 2 * b);
	sc = kk + (1 - kk) * b;
	VectorSubtract (ent->origin, cl.refdef.vieworg, d);
	x = DotProduct (d, cl.v_forward);
	l = -DotProduct (d, cl.v_right);
	u = DotProduct (d, cl.v_up);
	for (i = 0; i < 3; i++)
		ent->origin[i] = cl.refdef.vieworg[i] + cl.v_forward[i] * x + (-cl.v_right[i] * l + cl.v_up[i] * u) * sc;
	cy = (float)cos (ent->angles[YAW] * M_PI / 180.0);
	sy = (float)sin (ent->angles[YAW] * M_PI / 180.0);
	cp = (float)cos (ent->angles[PITCH] * M_PI / 180.0);
	sp = (float)sin (ent->angles[PITCH] * M_PI / 180.0);
	cr = (float)cos (ent->angles[ROLL] * M_PI / 180.0);
	sr = (float)sin (ent->angles[ROLL] * M_PI / 180.0);
	// the model's +z after glRotatef (yaw, z) glRotatef (pitch, y) glRotatef (-roll, x)
	ax[0] = cr * sp;
	ax[1] = sr;
	ax[2] = cr * cp;
	{
		float	x0 = ax[0], y0 = ax[1];

		ax[0] = x0 * cy - y0 * sy;
		ax[1] = x0 * sy + y0 * cy;
	}
	for (i = 0; i < 3; i++)
		ent->origin[i] -= ax[i] * 24.0f * sc * (sc - 1);
	ent->scale = sc - 1;
	VectorCopy (ent->origin, ent->oldorigin);
}

// V_RenderView, after V_AdjustFov: the casings of this frame
void CL_AddCasings (void)
{
	cas_view_t	view;
	int			have_view = 0, i, k, gravity;
	float		kk = 1;

	if (!ej_loaded)
		return;
	if (cl.refdef.gun_fov_y > 0 && cl.refdef.gun_fov_y != cl.refdef.fov_y)
		kk = (float)(tan (cl.refdef.fov_y * M_PI / 360.0) / tan (cl.refdef.gun_fov_y * M_PI / 360.0));
	if (cl.frame.playerstate.pmove.gravity)
		gravity = cl.frame.playerstate.pmove.gravity;
	else
		gravity = 800;
	if (gun.valid)
	{
		memset (&view, 0, sizeof(view));
		VectorCopy (cl.refdef.vieworg, view.vieworg);
		VectorCopy (cl.v_forward, view.fwd);
		VectorScale (cl.v_right, -1, view.left);
		VectorCopy (cl.v_up, view.up);
		VectorCopy (gun.origin, view.gun_origin);
		VectorCopy (gun.angles, view.gun_angles);
		view.has_rigid = gun.has_rigid;
		VectorCopy (gun.rig_off, view.rig_off);
		VectorCopy (gun.rig_ang, view.rig_ang);
		VectorCopy (gun.vel, view.player_vel);
		view.lefthand = gun.lefthand;
		if (cl.refdef.gun_fov_y > 0 && cl.refdef.gun_fov_y != cl.refdef.fov_y)
			kk = (float)(tan (cl.refdef.fov_y * M_PI / 360.0) / tan (cl.refdef.gun_fov_y * M_PI / 360.0));
		view.k = kk;
		have_view = 1;
	}
	// the pending ejections that are due
	for (i = 0; i < npend; )
	{
		if (pend[i].t > cl.time)
		{
			i++;
			continue;
		}
		CasSpawn (&ej[pend[i].ej], pend[i].t, have_view ? &view : NULL);
		memmove (&pend[i], &pend[i + 1], (npend - i - 1) * sizeof(pend[0]));
		npend--;
	}
	// advance, sound, draw
	for (k = 0; k < ej_n; k++)
	{
		ejector_t	*e = &ej[k];

		if (e->state != 1)
			continue;
		for (i = 0; i < e->nlive; )
		{
			cas_t			*c = &e->live[i];
			cas_impact_t	imp[CAS_MAX_IMPACTS];
			int				nimp = 0, j, dropped0 = c->dropped;
			entity_t		ent;
			float			alpha;

			CAS_Advance (c, &e->def, cl.time, (float)gravity, CasTrace, NULL, imp, CAS_MAX_IMPACTS, &nimp);
			st.hitch += c->dropped - dropped0;
			for (j = 0; j < nimp; j++)
			{
				float	gain = imp[j].audible ? CAS_ImpactGain (&e->def, imp[j].speed) : 0;
				const char	*snd = CAS_SoundFor (&e->def, imp[j].surf);
				int		sfxi = (imp[j].surf > 0 && e->def.sound[imp[j].surf][0]) ? imp[j].surf : 0;

				st.impacts++;
				if (gain > 0 && snd[0] && e->sfx[sfxi])
				{
					S_StartWorldSound (imp[j].point, e->sfx[sfxi], gain);
					st.sounds++;
				}
				if (CasLogging ())
					CasPrint ("I %i t=%i surf=%s speed=%.3f gain=%.5f%s point=%.3f,%.3f,%.3f", e->serial[i], imp[j].t_ms, CAS_SurfaceName (imp[j].surf), imp[j].speed,
						gain, (gain > 0 && snd[0] && e->sfx[sfxi]) ? " sound" : "", imp[j].point[0], imp[j].point[1], imp[j].point[2]);
				if (imp[j].rest)
				{
					st.rests++;
					if (CasLogging ())
						CasPrint ("R %i t=%i pos=%.3f,%.3f,%.3f", e->serial[i], imp[j].t_ms, c->pos[0], c->pos[1], c->pos[2]);
				}
			}
			if (CAS_Done (c, cl.time))
			{
				if (c->state == CAS_DEAD)
					st.drop_solid++;
				else
					st.expired++;
				if (CasLogging ())
					CasPrint ("X %i t=%i %s pos=%.3f,%.3f,%.3f vel=%.3f,%.3f,%.3f%s", e->serial[i], cl.time, c->state == CAS_DEAD ? "removed: in solid" : "life over", c->pos[0], c->pos[1], c->pos[2], c->vel[0], c->vel[1], c->vel[2], c->state == CAS_DEAD ? cas_last_solid : "");
				CasRemove (e, i);
				continue;
			}
			memset (&ent, 0, sizeof(ent));
			ent.model = e->model;
			CAS_Sample (c, cl.time, ent.origin, ent.angles, &alpha);
			VectorCopy (ent.origin, ent.oldorigin);
			CasHandoff (&ent, cl.time - c->t0, kk);		// the weapon's projection first, the world's after
			ent.backlerp = 0;
			ent.renderfx2 = RF2_NOSHADOW;
			if (alpha < 1)
			{
				ent.flags |= RF_TRANSLUCENT;
				ent.alpha = alpha;
			}
			V_AddEntity (&ent);
			i++;
		}
	}
	gun.valid = 0;
}

//=============================================================================
// commands

static void CL_CasingList_f (void)
{
	int		i;

	Com_Printf ("casings: %s; %i loaded, %i pending\n", (cl_casings && cl_casings->value) ? "on" : "off (cl_casings 0)", ej_loaded, npend);
	for (i = 0; i < ej_n; i++)
	{
		const cas_def_t	*d = &ej[i].def;

		if (ej[i].state != 1)
		{
			Com_Printf ("%s: rejected\n", ej[i].name);
			continue;
		}
		Com_Printf ("%s: model %s, port %g %g %g, %i ejected, %i live\n", ej[i].name, d->model, d->port[0], d->port[1], d->port[2], ej[i].nej, ej[i].nlive);
		Com_Printf ("  speed %g, %g  yaw %g, %g  pitch %g, %g  spin %g, %g / %g, %g / %g, %g  inherit %g\n", d->speed.mean, d->speed.sd, d->yaw.mean, d->yaw.sd, d->pitch.mean, d->pitch.sd,
			d->spin[0].mean, d->spin[0].sd, d->spin[1].mean, d->spin[1].sd, d->spin[2].mean, d->spin[2].sd, d->inherit);
		Com_Printf ("  gravity scale %g  restitution %g  friction %g  scatter %g  radius %g  life %g  fade %g  max %i\n", d->gravity_scale, d->restitution, d->friction, d->scatter,
			d->radius, d->life, d->fade, d->max);
		Com_Printf ("  sound speed %g, %g  volume %g dB  bounces %i  hide model %s\n", d->sound_min, d->sound_full, d->sound_volume, d->sound_bounces, d->hide_model[0] ? d->hide_model : "-");
		{
			int		s;

			for (s = 0; s < CAS_NSURF; s++)
				if (d->sound[s][0])
					Com_Printf ("  sound %s = %s\n", s ? CAS_SurfaceName (s) : "(default)", d->sound[s]);
		}
	}
	Com_Printf ("events %i, ejected %i, dropped (no weapon) %i, dropped/removed in solid %i, evicted %i, expired %i, impacts %i, sounds %i, rests %i, hitch steps dropped %i, hidden shells %i\n",
		st.events, st.ejected, st.drop_nogun, st.drop_solid, st.evicted, st.expired, st.impacts, st.sounds, st.rests, st.hitch, st.hide_skips);
}

static void CL_CasingEject_f (void)
{
	const ranim_def_t			*d = CL_AnimViewWeaponDef ();
	int							n = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : 1, i;
	ejector_t					*e;

	if (n < 1 || n > 64)
	{
		Com_Printf ("usage: cl_casingeject [N]   (1 to 64 ejections now from the view weapon's ejector)\n");
		return;
	}
	if (!d || !d->eject[0] || !(e = CasFind (d->eject, 1)))
	{
		Com_Printf ("the view weapon has no ejector (no eject events in its .frames, or its .eject was rejected, or cl_casings is 0)\n");
		return;
	}
	for (i = 0; i < n && npend < CASE_MAX_PENDING; i++)
	{
		pend[npend].ej = (int)(e - ej);
		pend[npend].t = cl.time;
		npend++;
	}
}

void CL_CasingsInit (void)
{
	cl_casings = Cvar_Get ("cl_casings", "1", CVAR_ARCHIVE);
	cl_casingmax = Cvar_Get ("cl_casingmax", "64", CVAR_ARCHIVE);
	cl_casingseed = Cvar_Get ("cl_casingseed", "0", 0);
	cl_casingdebug = Cvar_Get ("cl_casingdebug", "0", 0);
	cl_casinglog = Cvar_Get ("cl_casinglog", "", 0);
	cl_casinghandoff = Cvar_Get ("cl_casinghandoff", "250", CVAR_ARCHIVE);	// ms from the weapon's projection to the world's; 0 = in the world's projection from the start
	Cmd_AddCommand ("cl_casingeject", CL_CasingEject_f);
	Cmd_AddCommand ("cl_casinglist", CL_CasingList_f);
}
