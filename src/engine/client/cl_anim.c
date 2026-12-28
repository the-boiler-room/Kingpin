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
 * cl_anim.c: the client's half of the animation layer.
 *
 * The tracker (cl_animcore.c) watches the frame numbers the server sends, once per server frame, against the state table the model declares in its sidecar
 * (re.ModelAnimDef): the local player's view weapon (slot 0, stage A1) and every other entity whose first model declares one (stage A2: players, monsters,
 * multi-part characters). Each rendered frame the tracker's request goes to the renderer (re.SetEntityAnims) and the entity's parts refer to it by handle
 * (entity_t.anim). An entity whose model declares nothing never gets a tracker, a request or a handle: its pose is the (frame, oldframe, backlerp) it always was.
 */
#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_animcore.h"

cvar_t		*cl_animdebug;				// 1: the tracker's classification of every server frame of an animated entity; 2: also the raw frame stream of the view weapon
cvar_t		*cl_animlog;				// a file name: the debug lines go there (appended) instead of the console

typedef struct
{
	cla_t	a;
	int		lastseen;					// the server frame of the last observation (an entity that is missing from a frame loses its tracker)
} cl_anim_slot_t;

static cl_anim_slot_t	*cl_anim_slots = NULL;		// slot 0: the view weapon; slot n: entity n
static unsigned char	*cl_anim_on = NULL;			// 1: entity n has a live tracker (a compact copy of slots[n].a.init: the hot paths touch this, not the 1.5 KB slots)
static int				*cl_anim_list = NULL;		// the entity numbers with a live tracker
static int				cl_anim_max_edicts = 0;
static int				cl_anim_nlist;

void CL_AnimResize (int max_edicts)
{
	if (max_edicts <= 0)
	{
		free (cl_anim_slots);
		free (cl_anim_on);
		free (cl_anim_list);
		cl_anim_slots = NULL;
		cl_anim_on = NULL;
		cl_anim_list = NULL;
		cl_anim_max_edicts = 0;
		cl_anim_nlist = 0;
		return;
	}
	if (cl_anim_slots && cl_anim_max_edicts == max_edicts)
		return;
	free (cl_anim_slots);
	free (cl_anim_on);
	free (cl_anim_list);
	cl_anim_slots = (cl_anim_slot_t *)calloc ((size_t)max_edicts, sizeof(cl_anim_slot_t));
	cl_anim_on = (unsigned char *)calloc ((size_t)max_edicts, sizeof(unsigned char));
	cl_anim_list = (int *)calloc ((size_t)max_edicts, sizeof(int));
	if (!cl_anim_slots || !cl_anim_on || !cl_anim_list)
		Com_Error (ERR_FATAL, "CL_AnimResize: out of memory (%i)", max_edicts);
	cl_anim_max_edicts = max_edicts;
	cl_anim_nlist = 0;
}

static ranim_req_t	cl_anim_reqs[RANIM_MAX_REQS];	// this frame's requests (entity_t.anim = 1 + index); kept until V_ClearScene, because a paused re-render reuses the refdef
static unsigned		cl_anim_req_hash[RANIM_MAX_REQS];	// the table each request was made from: a part with another table does not take it
static int		cl_anim_numreqs;
static int		cl_anim_vw_model;		// the model index the view weapon's tracker was observed with
static int		cl_anim_warned;			// a part with another table was reported

static FILE		*cl_anim_file;
static char		cl_anim_filename[1024];			// not MAX_OSPATH (128): a long path was cut, never compared equal and so reopened (and failed) on every line, which sent it to the console

#define CL_ANIM_VW	(cl_anim_slots[0].a)

static void CL_AnimPrint (const char *fmt, ...)
{
	char		text[512];
	va_list		ap;

	va_start (ap, fmt);
	_vsnprintf (text, sizeof(text), fmt, ap);
	text[sizeof(text) - 1] = 0;
	va_end (ap);
	if (cl_animlog && cl_animlog->string[0])
	{
		if (!cl_anim_file || strcmp (cl_anim_filename, cl_animlog->string))
		{
			if (cl_anim_file)
				fclose (cl_anim_file);
			strncpy (cl_anim_filename, cl_animlog->string, sizeof(cl_anim_filename) - 1);
			cl_anim_filename[sizeof(cl_anim_filename) - 1] = 0;
			cl_anim_file = FS_fopen (cl_anim_filename, "a");
		}
		if (cl_anim_file)
		{
			fprintf (cl_anim_file, "%s\n", text);
			fflush (cl_anim_file);
			return;
		}
	}
	Com_Printf ("%s\n", text);
}

static void CL_AnimStats_f (void)
{
	int		i, tracked = 0;

	tracked = cl_anim_nlist;
	Com_Printf ("animation tracker: %i observations (%i resets, %i server-frame gaps), %i triggers (%i catch-ups), %i requests\n",
		cla_stats.observed, cla_stats.resets, cla_stats.gaps, cla_stats.triggers, cla_stats.catchups, cla_stats.requests);
	Com_Printf ("  fades started %i, samples dropped for lack of room %i (a transition came before the fades before it had finished)\n", cla_stats.fades, cla_stats.drops);
	for (i = CLA_RESET; i <= CLA_TRANSITION; i++)
		Com_Printf ("  %-10s %i\n", CLA_ClassName (i), cla_stats.by_class[i]);
	Com_Printf ("view weapon: %s; %i other entities tracked\n", CL_ANIM_VW.init ? "tracked" : "not tracked (its model declares no states)", tracked);
}

// a new scene: the requests of the last one are dropped (V_ClearScene)
void CL_AnimBeginScene (void)
{
	cl_anim_numreqs = 0;
}

// before every re.RenderFrame, a re-render of the previous refdef included
void CL_AnimSend (void)
{
	if (re.SetEntityAnims)
		re.SetEntityAnims (cl_anim_reqs, cl_anim_numreqs);
}

// the display clock: the game time on screen, the server time of the newest frame minus what is left of its interval (100 ms; a
// kpded2 update rate above 10 makes it shorter, and the clock must not step back when a snapshot arrives)
static float CL_AnimClock (void)
{
	return cl.frame.servertime - (1.0f - cl.lerpfrac) * (float)cls.frame_msec;
}

static void CL_AnimDebugReq (int handle, const char *who, float T, const ranim_req_t *rq)
{
	char	s[256];
	int		i, n = 0;

	for (i = 0; i < rq->num_samples; i++)
		n += _snprintf (s + n, sizeof(s) - n, " s%i=%.6f/%.6f/%i+%i%s", i, rq->samples[i].pos, rq->samples[i].weight, rq->samples[i].first, rq->samples[i].count, (rq->samples[i].flags & RANIM_LOOP) ? "L" : "");
	CL_AnimPrint ("anim req h=%i %sT=%.3f u=%.4f n=%i%s off=%.6f,%.6f,%.6f ang=%.6f,%.6f,%.6f", handle, who, T, cl.lerpfrac, rq->num_samples, s,
		rq->offset[0], rq->offset[1], rq->offset[2], rq->angles[0], rq->angles[1], rq->angles[2]);
}

// the request of a tracker for the frame being built: 1-based handle, 0 = nothing to say
static int CL_AnimEvaluate (const cla_t *a, const char *who)
{
	ranim_req_t		*rq;
	float			T;

	if (cl_anim_numreqs >= RANIM_MAX_REQS)
		return 0;
	if (!RANIM_POSES (a->def))
		return 0;		// a declaration of events only leaves the pose alone
	T = CL_AnimClock ();
	rq = &cl_anim_reqs[cl_anim_numreqs];
	CLA_Evaluate (a, T, rq);
	if (rq->num_samples <= 0)
		return 0;
	cl_anim_req_hash[cl_anim_numreqs] = a->def->hash;
	cl_anim_numreqs++;
	if (cl_animdebug->value >= 3)
		CL_AnimDebugReq (cl_anim_numreqs, who, T, rq);
	return cl_anim_numreqs;
}

// the view weapon's request for the frame being built (CL_AddViewWeapon, after cl.lerpfrac is fixed): 1-based handle, 0 = the weapon is not animated
// by the layer.
int CL_AnimViewWeaponHandle (void)
{
	const ranim_def_t	*def = NULL;

	if (!CL_ANIM_VW.init || !CL_ANIM_VW.def || !cl_anim_vw_model)
		return 0;
	// the model may have been reloaded since the observation (vid_restart): its declaration is another block of memory then, and the tracker
	// waits for the next observation to start over
	if (cl.model_draw[cl_anim_vw_model] && re.ModelAnimDef)
		def = re.ModelAnimDef (cl.model_draw[cl_anim_vw_model]);
	if (def != CL_ANIM_VW.def)
		return 0;
	return CL_AnimEvaluate (&CL_ANIM_VW, "");
}

// the request a handle stands for (cl_casings.c reads the rigid layers of the view weapon's), or NULL
const ranim_req_t *CL_AnimReqOf (int handle)
{
	return handle >= 1 && handle <= cl_anim_numreqs ? &cl_anim_reqs[handle - 1] : NULL;
}

// the view weapon's declaration, or NULL when it declares nothing (cl_casings.c)
const ranim_def_t *CL_AnimViewWeaponDef (void)
{
	return CL_ANIM_VW.init ? CL_ANIM_VW.def : NULL;
}

// a part of an animated set (the gun, a hand, a head, a weapon) shares the request when its model declares the same table or none
int CL_AnimPartHandle (int handle, struct model_s *model)
{
	const ranim_def_t	*def;

	if (!handle)
		return 0;
	def = (model && re.ModelAnimDef) ? re.ModelAnimDef (model) : NULL;
	if (def && def->hash != cl_anim_req_hash[handle - 1])
	{
		if (!cl_anim_warned)
		{
			cl_anim_warned = 1;
			Com_DPrintf ("a part of an animated set declares another animation table than its first part: it is drawn from the plain frames\n");
		}
		return 0;
	}
	return handle;
}

void CL_AnimInit (void)
{
	cl_animdebug = Cvar_Get ("cl_animdebug", "0", 0);
	cl_animlog = Cvar_Get ("cl_animlog", "", 0);
	Cmd_AddCommand ("cl_animstats", CL_AnimStats_f);
}

/*
animation events of the view weapon. Their sounds are registered when the declaration is first observed; they are played once per
entity (not per part) as the listener's own sounds on CHAN_AUTO.
on time. Each event belongs to the client time T of its pose; it is started once T comes inside the horizon (the mixer's lead after
cl.time, plus two frames and 10 ms), from the tracker's prediction, and taken back if a later observation says it will not happen. Events nobody
could predict start when observed, as one batch moved as a whole to the first sample the mixer has not painted.
eject events ride the same observation but not the queue. A casing is a picture on the pose's own clock: the
observation that fires it comes before its pose is shown (T = display time of the new frame + delay; behind cl.time only by the part of one client
frame a late packet costs), so it is handed to cl_casings.c with that T and spawns on the shot's frame, with no prediction and nothing to
take back (an observed event is confirmed, 24.2).
Only sound events are predicted, queued, drift the start clock, or make the capture log's frame lines.
*/
static const ranim_def_t	*cl_ev_def;
static struct sfx_s			*cl_ev_sfx[RANIM_MAX_EVENTS];
static int					cl_ev_nsound;		// sound events of cl_ev_def (the rest are eject events)
static cla_evq_t			cl_evq;

static void CL_AnimEventsDrop (void);

static void CL_AnimEventSounds (const ranim_def_t *def)
{
	int		k;

	if (def != cl_ev_def)
	{
		cl_ev_def = def;
		cl_ev_nsound = 0;
		for (k = 0; k < def->num_events; k++)
		{
			cl_ev_sfx[k] = def->events[k].kind == RANIM_EV_SOUND ? S_RegisterSound ((char *)def->events[k].sound) : NULL;
			if (def->events[k].kind == RANIM_EV_SOUND)
				cl_ev_nsound++;
		}
	}
}

// the observation's eject events, each at T = display time of the new frame + its delay (clamped at 0: a late packet's casing
// leaves the port now rather than mid-flight); returns how many sound events the observation fires
static int CL_AnimFireEjects (const cla_t *a, const ranim_def_t *def)
{
	int			k, nsound = 0;

	for (k = 0; k < a->nfire; k++)
	{
		const ranim_event_t	*e = &def->events[a->fire[k].ev];

		if (e->kind != RANIM_EV_EJECT)
		{
			nsound++;
			continue;
		}
		if (cl_animdebug->value >= 1)
			CL_AnimPrint ("anim event obs sf=%i cl=%i eject T=%i delay=%.3f ms pos=%.3f", cl.frame.serverframe, cl.time,
				a->step_time + (int)floor (a->fire[k].delay + 0.5f), a->fire[k].delay, e->pos);
		CL_CasingEvent (def->eject, a->step_time + (int)floor (a->fire[k].delay + 0.5f));
	}
	return nsound;
}

// the latest client time whose events must be started now (the next chance is the next frame)
static qboolean CL_AnimEventHorizon (float *horizon)
{
	float	lead, frame = cls.frametime * 1000.0f;

	if (!S_EventLead (&lead))
		return false;
	if (frame > 100)
		frame = 100;
	*horizon = (float)cl.time + lead + 2 * frame + 10;
	return true;
}

// starts a batch: each at its sample; those the mixer has already painted past move together to its first free sample
static void CL_AnimStartEvents (const ranim_def_t *def, const cla_due_t *d, int n, int confirmed, const char *kind)
{
	double	s[CLA_MAX_FIRE + CLA_MAX_QUEUE], lo = 0;
	int		k, late = 0, shift = 0, painted = S_EventPainted ();

	if (n <= 0)
		return;
	for (k = 0; k < n; k++)
	{
		s[k] = floor (S_EventSample (d[k].T) + 0.5);
		if (s[k] < painted && (!late || s[k] < lo))
		{
			lo = s[k];
			late = 1;
		}
	}
	if (late)
		shift = (int)(painted - lo);
	for (k = 0; k < n; k++)
	{
		const ranim_event_t	*e = &def->events[d[k].ev];
		int					sh = s[k] < painted ? shift : 0, tag;

		if (!confirmed && cl_evq.n >= CLA_MAX_QUEUE)
			continue;		// a predicted start that the queue could not take back is not made (it starts when observed)
		if (cl_animdebug->value >= 1)
			CL_AnimPrint ("anim event %s sf=%i cl=%i %s T=%.3f pos=%.3f shift=%i", kind, cl.frame.serverframe, cl.time, e->sound, d[k].T, e->pos, sh);
		tag = S_StartEventAt (cl_ev_sfx[d[k].ev], e->volume, (int)s[k] + sh, d[k].T, cl.frame.serverframe, kind, sh);
		if (tag)
			CLA_QueuePut (&cl_evq, d[k].ev, d[k].T, tag, confirmed);
	}
}

// an observation (after CLA_Observe): reconcile the queue with what the frame says
static void CL_AnimFireEvents (const cla_t *a, const ranim_def_t *def)
{
	int			cancel[CLA_MAX_QUEUE], nc, nobs, ns, k;
	cla_due_t	start[CLA_MAX_FIRE + CLA_MAX_QUEUE];
	float		horizon;

	if (!def || !def->num_events)
	{
		CL_AnimEventsDrop ();
		return;
	}
	CL_AnimEventSounds (def);
	if (CL_AnimFireEjects (a, def))
		S_EventDrift ();		// the start clock of the server's sounds moves as it does with the sound events (sound events only, as on the casings branch)
	if (!cl_ev_nsound)
	{
		CL_AnimEventsDrop ();	// eject events only: no sound queue
		return;
	}
	if (!CL_AnimEventHorizon (&horizon))
		horizon = (float)a->step_time;	// no sound clock yet: nothing ahead
	CLA_QueueObserve (&cl_evq, a, def, horizon, cancel, &nc, start, &nobs, &ns, CLA_MAX_FIRE + CLA_MAX_QUEUE);
	for (k = 0; k < nc; k++)
		S_CancelEvent (cancel[k]);
	CL_AnimStartEvents (def, start, nobs, 1, "obs");
	CL_AnimStartEvents (def, start + nobs, ns - nobs, 0, "pred");
}

// the view weapon has no declaration with events any more: what is queued and unconfirmed will not happen
static void CL_AnimEventsDrop (void)
{
	int		k;

	for (k = 0; k < cl_evq.n; k++)
		if (!cl_evq.e[k].confirmed)
			S_CancelEvent (cl_evq.e[k].tag);
	CLA_QueueClear (&cl_evq);
}

// the view weapon's declaration has events (the capture log's frame lines)
qboolean CL_AnimEventsActive (void)
{
	return cl_ev_def && cl_ev_nsound && CL_ANIM_VW.init && CL_ANIM_VW.def == cl_ev_def;
}

// once per client frame, before S_Update: predicted events that came inside the horizon; the capture log's frame line
void CL_AnimEventsFrame (void)
{
	cla_due_t	start[CLA_MAX_QUEUE];
	float		horizon;
	int			n;

	if (!cl_ev_def || !cl_ev_nsound || !CL_ANIM_VW.init || CL_ANIM_VW.def != cl_ev_def)
		return;
	CLA_QueuePrune (&cl_evq, (float)cl.time - 2000);
	if (CL_AnimEventHorizon (&horizon))
	{
		n = CLA_QueueExtend (&cl_evq, &CL_ANIM_VW, cl_ev_def, horizon, start, CLA_MAX_QUEUE);
		CL_AnimStartEvents (cl_ev_def, start, n, 0, "pred");
	}
}

// S_StartSound, for a sound from the listener's entity: is it muted by the current view weapon's declaration (`mute sound`, with at least one event)?
qboolean CL_AnimMuted (const char *sound)
{
	const ranim_def_t	*def;
	int					mi, k;

	if (!cl.refresh_prepped || !re.ModelAnimDef || !cl.model_draw)
		return false;
	mi = 0;
	for (k = 0; k < MAX_MODEL_PARTS; k++)
		if (cl.frame.playerstate.model_parts[k].modelindex > 0 && cl.frame.playerstate.model_parts[k].modelindex < CL_MAX_MODELS())
		{
			mi = cl.frame.playerstate.model_parts[k].modelindex;
			break;
		}
	if (!mi)
		return false;
	def = cl.model_draw[mi] ? re.ModelAnimDef (cl.model_draw[mi]) : NULL;		// no lazy registration from inside S_StartSound
	if (!def || !def->num_events || !def->num_mutes)
		return false;
	for (k = 0; k < def->num_mutes; k++)
		if (!Q_strcasecmp ((char *)def->mutes[k].sound, (char *)sound))
			return true;
	return false;
}

// a new map, a disconnect: the trackers start over
void CL_AnimClear (void)
{
	int		i;

	cl_ev_def = NULL;
	cl_ev_nsound = 0;
	CLA_QueueClear (&cl_evq);		// a new map: the sound system has stopped everything

	if (!cl_anim_slots || cl_anim_max_edicts <= 0)
		CL_AnimResize (CL_MAX_EDICTS());
	for (i = 0; i < cl_anim_max_edicts; i++)
		CLA_Clear (&cl_anim_slots[i].a);
	memset (cl_anim_on, 0, (size_t)cl_anim_max_edicts);
	cl_anim_nlist = 0;
	cl_anim_numreqs = 0;
	cl_anim_vw_model = 0;
	cl_anim_warned = 0;
	if (cl_anim_file)
	{
		fclose (cl_anim_file);
		cl_anim_file = NULL;
		cl_anim_filename[0] = 0;
	}
}

// the first model of the view weapon's parts (the one that drives the tracker), 0 if none
static int CL_AnimViewWeaponModel (const player_state_t *ps)
{
	int		i;

	for (i = 0; i < MAX_MODEL_PARTS; i++)
		if (ps->model_parts[i].modelindex > 0 && ps->model_parts[i].modelindex < CL_MAX_MODELS())
			return ps->model_parts[i].modelindex;
	return 0;
}

// the model that drives an entity's tracker: the first one CL_AddPacketEntities submits for it (a custom player: its first part; else the entity's own model;
// else its first model part), or NULL
static struct model_s *CL_AnimEntityDriver (const entity_state_t *s1)
{
	int		j;

	if (s1->modelindex == 255)
	{
		const clientinfo_t	*ci = &cl.clientinfo[s1->skinnum & 0xff];
		struct model_s		*m = ci->model[0];

		if (!ci->skin[0] || !m)
			m = cl.baseclientinfo.model[0];
		return m;
	}
	if (s1->modelindex > 0 && s1->modelindex < CL_MAX_MODELS())
		return cl.model_draw[s1->modelindex];
	if (s1->num_parts)
		for (j = 0; j < MAX_MODEL_PARTS; j++)
			if (s1->model_parts[j].modelindex > 0 && s1->model_parts[j].modelindex < CL_MAX_MODELS())
				return cl.model_draw[s1->model_parts[j].modelindex];
	return NULL;
}

// the request of an entity (not the view weapon) for the frame being built: 1-based handle, 0 = it is not animated by the layer. Call once per entity, from
// CL_AddPacketEntities, then give the handle to every model that entity submits (CL_AnimPartHandle).
int CL_AnimEntityHandle (const entity_state_t *s1)
{
	cl_anim_slot_t		*sl;
	const ranim_def_t	*def;
	struct model_s		*m;

	if (!cl_anim_slots || !cl_anim_on || s1->number <= 0 || s1->number >= cl_anim_max_edicts)
		return 0;
	if (!cl_anim_on[s1->number] || cl_anim_numreqs >= RANIM_MAX_REQS - 4)
		return 0;
	sl = &cl_anim_slots[s1->number];
	if (!sl->a.init || !sl->a.def)
		return 0;
	m = CL_AnimEntityDriver (s1);
	def = (m && re.ModelAnimDef) ? re.ModelAnimDef (m) : NULL;
	if (def != sl->a.def)
		return 0;
	return CL_AnimEvaluate (&sl->a, "e ");
}

// once per valid server frame (CL_ParseFrame, after the entity events): what the frame says about the view weapon and every entity with a declaration
void CL_AnimObserveFrame (void)
{
	const player_state_t	*ps = &cl.frame.playerstate;
	const ranim_def_t		*def = NULL;
	cla_obs_t				o;
	int						mi, pnum, drops0;
	entity_t				tmp;

	if (!cl.refresh_prepped || !cl_anim_slots)
		return;
	mi = CL_AnimViewWeaponModel (ps);
	if (mi)
	{
		memset (&tmp, 0, sizeof(tmp));
		CL_SetEntityModel (&tmp, mi);
		if (tmp.model && re.ModelAnimDef)
			def = re.ModelAnimDef (tmp.model);
	}

	if (cl_animdebug->value >= 2)
		CL_AnimPrint ("anim vw sf=%i t=%i gi=%i model=%s frame=%i rf8=%i prev=%i", cl.frame.serverframe, cl.frame.servertime, ps->gunindex,
			mi ? cl.configstrings[CL_CS_MODELS() + mi] : "-", ps->gunframe, (ps->rdflags & RDF_NOLERP) != 0, CL_ANIM_VW.init ? CL_ANIM_VW.frame : -1);

	if (!def)
	{
		CL_ANIM_VW.init = 0;			// the next model with a declaration starts with a reset
		if (cl_evq.n)
			CL_AnimEventsDrop ();
	}
	else
	{
		o.serverframe = cl.frame.serverframe;
		o.servertime = cl.frame.servertime;
		o.frame_msec = cls.frame_msec;
		o.frame = ps->gunframe;
		o.snap = (ps->rdflags & RDF_NOLERP) != 0;
		o.identity = mi * 256 + ps->gunindex;
		o.force_reset = ps->gunframe == 0;
		drops0 = cla_stats.drops;
		CLA_Observe (&CL_ANIM_VW, def, &o);
		cl_anim_vw_model = mi;
		CL_AnimFireEvents (&CL_ANIM_VW, def);

		if (cl_animdebug->value >= 1)
		{
			char	desc[256];

			CLA_Describe (&CL_ANIM_VW, desc, sizeof(desc));
			CL_AnimPrint ("anim vw sf=%i t=%i %s%s", cl.frame.serverframe, cl.frame.servertime, desc, cla_stats.drops != drops0 ? " DROP" : "");
		}
	}

	// every other entity of this frame whose first model declares a table
	for (pnum = 0; pnum < cl.frame.num_entities; pnum++)
	{
		const entity_state_t	*s1 = &cl_parse_entities[(cl.frame.parse_entities + pnum) & cl_parse_entities_mask];
		cl_anim_slot_t			*sl;
		struct model_s			*m;

		if (s1->number <= 0 || s1->number >= cl_anim_max_edicts)
			continue;
		m = CL_AnimEntityDriver (s1);
		def = (m && re.ModelAnimDef) ? re.ModelAnimDef (m) : NULL;
		if (cl_animdebug->value >= 4)		// every entity of every frame: what a sidecar could be attached to (model, parts, frame)
			CL_AnimPrint ("anim ent sf=%i e%i mi=%i %s parts=%i,%i,%i,%i:%s,%s,%s,%s frame=%i fx=%x rf2=%x", cl.frame.serverframe, s1->number, s1->modelindex,
				(s1->modelindex > 0 && s1->modelindex < CL_MAX_MODELS()) ? cl.configstrings[CL_CS_MODELS() + s1->modelindex] : "-", s1->model_parts[0].modelindex, s1->model_parts[1].modelindex,
				s1->model_parts[2].modelindex, s1->model_parts[3].modelindex,
				(s1->model_parts[0].modelindex > 0 && s1->model_parts[0].modelindex < CL_MAX_MODELS()) ? cl.configstrings[CL_CS_MODELS() + s1->model_parts[0].modelindex] : "-",
				(s1->model_parts[1].modelindex > 0 && s1->model_parts[1].modelindex < CL_MAX_MODELS()) ? cl.configstrings[CL_CS_MODELS() + s1->model_parts[1].modelindex] : "-",
				(s1->model_parts[2].modelindex > 0 && s1->model_parts[2].modelindex < CL_MAX_MODELS()) ? cl.configstrings[CL_CS_MODELS() + s1->model_parts[2].modelindex] : "-",
				(s1->model_parts[3].modelindex > 0 && s1->model_parts[3].modelindex < CL_MAX_MODELS()) ? cl.configstrings[CL_CS_MODELS() + s1->model_parts[3].modelindex] : "-",
				s1->frame, s1->effects, s1->renderfx2);
		if (!def || (s1->effects & (EF_ANIM01 | EF_ANIM23 | EF_ANIM_ALL | EF_ANIM_ALLFAST | EF_ANIM_ALLFAST_NEW)))
		{
			if (cl_anim_on[s1->number])
				cl_anim_slots[s1->number].a.init = 0;			// the next time it has a declaration it starts with a reset (the sweep below drops it from the list)
			continue;
		}
		sl = &cl_anim_slots[s1->number];
		if (!cl_anim_on[s1->number])
		{
			cl_anim_on[s1->number] = 1;
			cl_anim_list[cl_anim_nlist++] = s1->number;
			sl->a.init = 0;
		}
		o.serverframe = cl.frame.serverframe;
		o.servertime = cl.frame.servertime;
		o.frame_msec = cls.frame_msec;
		o.frame = s1->frame;
		o.snap = (s1->renderfx2 & RF2_8) != 0;						// "same frame": the entity draws without a lerp
		o.identity = s1->modelindex + 256 * s1->model_parts[0].modelindex + (s1->modelindex == 255 ? 65536 * ((s1->skinnum & 0xff) + 1) : 0);
		o.force_reset = s1->event == EV_PLAYER_TELEPORT || s1->event == EV_OTHER_TELEPORT;
		drops0 = cla_stats.drops;
		CLA_Observe (&sl->a, def, &o);
		sl->lastseen = cl.frame.serverframe;
		if (cl_animdebug->value >= 1)
		{
			char	desc[256];

			CLA_Describe (&sl->a, desc, sizeof(desc));
			CL_AnimPrint ("anim e%i sf=%i t=%i %s%s", s1->number, cl.frame.serverframe, cl.frame.servertime, desc, cla_stats.drops != drops0 ? " DROP" : "");
		}
	}
	// an entity that is not in this frame has left (out of the PVS, removed): its tracker goes, and starts with a reset if it comes back
	for (pnum = 0; pnum < cl_anim_nlist; )
	{
		int		n = cl_anim_list[pnum];

		if (cl_anim_slots[n].lastseen != cl.frame.serverframe || !cl_anim_slots[n].a.init)
		{
			cl_anim_slots[n].a.init = 0;
			cl_anim_on[n] = 0;
			cl_anim_list[pnum] = cl_anim_list[--cl_anim_nlist];
			continue;
		}
		pnum++;
	}
}
