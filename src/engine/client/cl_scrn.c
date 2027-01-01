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
// cl_scrn.c -- master for refresh, status bar, console, chat, notify, etc

/*

  full screen console
  put up loading plaque
  blanked background with loading plaque
  blanked background with menu
  cinematics
  full screen image for quit and victory

  end of unit intermissions

  */

#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_hudfx.h"
#include "cl_vote.h"
#include "cl_kpxmenu.h"
#include "cl_kpx_fx.h"
#include "cl_vr.h"
#include "cl_sys.h"
void SCR_HudBegin (void);
void SCR_HudEnd (void);

static int	leader_anim_oldframe;		// the old frame
static int	leader_anim_frame;
int	leader_anim_time = 0;		// realtime of the last SCR_DrawClientModel call
int	scr_stoprender = 0;
int	leader_anim_first = 0;		// first frame of the running sequence
cvar_t	*scr_hud;

float		scr_con_current;	// aproaches scr_conlines at scr_conspeed
float		scr_conlines;		// 0.0 to 1.0 lines of console to display

qboolean	scr_initialized;		// ready to draw

int			scr_draw_loading;

vrect_t		scr_vrect;		// position of render window on screen


cvar_t		*scr_viewsize;
cvar_t		*scr_conspeed;
cvar_t		*scr_centertime;
cvar_t		*scr_showturtle;
cvar_t		*scr_showpause;
cvar_t		*scr_printspeed;

cvar_t		*scr_netgraph;
cvar_t		*scr_timegraph;
cvar_t		*scr_debuggraph;
cvar_t		*scr_graphheight;
cvar_t		*scr_graphscale;
cvar_t		*scr_graphshift;
cvar_t		*scr_graphalpha;
cvar_t		*net_noidle;
cvar_t		*scr_drawall;

typedef struct
{
	int		x1, y1, x2, y2;
} dirty_t;

dirty_t		scr_dirty, scr_old_dirty[2];

char		crosshair_pic[MAX_QPATH];
int			crosshair_width, crosshair_height;

void SCR_TimeRefresh_f (void);
void SCR_Loading_f (void);
float SCR_ConScale (void);
float SCR_GuiScale (void);


/*
===============================================================================

BAR GRAPHS

===============================================================================
*/

#define	GRAPH_SAMPLES	4096		// a power of 2: the index wraps with a mask

/*
==============
CL_AddNetgraph

A new packet was just parsed.  The ping is plotted in 15 ms steps.  While a demo plays nothing is timed, so it plots zero;
when the packet acknowledged a command with no movement (an idle command, as cl_async sends) it plots zero too, unless
net_noidle is set or this machine runs the server, so an idle client does not look laggy.
==============
*/
void CL_AddNetgraph (void)
{
	int		i;
	int		in;
	int		dropped;
	float	ping;

	// if using the debuggraph for something else, don't
	// add the net lines
	if (scr_debuggraph->value || scr_timegraph->value)
		return;

	// the graph keeps GRAPH_SAMPLES values: more marks than that are never seen, and the gap can be up to 2^31
	dropped = cls.netchan.dropped;
	if (dropped > GRAPH_SAMPLES)
		dropped = GRAPH_SAMPLES;
	for (i=0 ; i<dropped ; i++)
		SCR_DebugGraph (30, 0x40);

	for (i=0 ; i<cl.surpressCount ; i++)
		SCR_DebugGraph (30, 0xdf);

	// see what the latency was on this packet
	in = cls.netchan.incoming_acknowledged & (CMD_BACKUP-1);
	ping = (cls.realtime - cl.cmd_time[in]) * (1.0f/15);
	if (SV_DemoPlaying ())
		ping = 0;
	else if (!Com_ServerState () && !net_noidle->value
		&& !cl.cmds[in].forwardmove && !cl.cmds[in].sidemove && !cl.cmds[in].upmove)
		ping = 0;
	SCR_DebugGraph (ping, 0xd0);
}


typedef struct
{
	float	value;
	int		color;
} graphsamp_t;

static	int			current;
static	graphsamp_t	values[GRAPH_SAMPLES];

/*
==============
SCR_DebugGraph
==============
*/
void SCR_DebugGraph (float value, int color)
{
	values[current&(GRAPH_SAMPLES-1)].value = value;
	values[current&(GRAPH_SAMPLES-1)].color = color;
	current++;
}

/*
==============
SCR_DrawDebugGraph
==============
*/
void SCR_DrawDebugGraph (void)
{
	int		a, x, y, w, i, h, height;
	float	v, alpha;
	int		color;

	//
	// draw the graph, as wide as the screen, from its bottom edge
	//
	w = viddef.width;
	if (w > GRAPH_SAMPLES)
		w = GRAPH_SAMPLES;
	x = viddef.width - w;
	y = viddef.height;
	height = (int)scr_graphheight->value;
	if (height < 1)
		height = 1;
	if (height > viddef.height)
		height = viddef.height;
	alpha = scr_graphalpha ? scr_graphalpha->value : 0.5f;
	if (alpha < 0.0f) alpha = 0.0f;
	if (alpha > 1.0f) alpha = 1.0f;
	if (alpha > 0.0f)
		re.DrawFillRGBAlpha (0, y-height, viddef.width, height, 0, 0, 0, alpha);

	for (a=0 ; a<w ; a++)
	{
		i = (current-1-a) & (GRAPH_SAMPLES-1);
		v = values[i].value;
		color = values[i].color;
		h = (int)(v*scr_graphscale->value + scr_graphshift->value);
		if (h < 0)
			h = 0;
		else if (h > height)
			h = height;
		if (h)
			re.DrawFill (x+w-1-a, y - h, 1,	h, color);
	}
}

/*
===============================================================================

CENTER PRINTING

===============================================================================
*/

char		scr_centerstring[1024];
float		scr_centertime_start;	// for slow victory printing
float		scr_centertime_off;
int			scr_center_lines;
int			scr_erase_center;

/*
==============
SCR_CenterPrint

Called for important messages that should stay in the center of the screen
for a few moments
==============
*/
void SCR_CenterPrint (char *str)
{
	char	*s;

	strncpy (scr_centerstring, str, sizeof(scr_centerstring)-1);
	scr_centerstring[sizeof(scr_centerstring)-1] = 0;
	scr_centertime_off = scr_centertime->value;
	scr_centertime_start = cl.time;
	CL_KPX_OnCenterPrint (scr_centerstring);

	// count the number of lines for centering
	scr_center_lines = 1;
	s = str;
	while (*s)
	{
		if (*s == '\n')
			scr_center_lines++;
		s++;
	}
}

void SCR_ClearCenterString (void)
{
	scr_centertime_off = 0;
}


// as the community patch: the scoreboard font in grey, 10 pixels a character on lines of 18, ending a third of the way down
void SCR_DrawCenterString (void)
{
	static const float	col_cp_default[3] = { 0.95f, 0.95f, 0.95f };
	static const float	col_cp_shadow[3]  = { 0.05f, 0.05f, 0.05f };
	static const float	col_cp_red[3]     = { 1.00f, 0.46f, 0.40f };
	static const float	col_cp_blue[3]    = { 0.46f, 0.78f, 1.00f };
	static const float	col_cp_yellow[3]  = { 1.00f, 0.88f, 0.28f };
	char				formatted[1024];
	const char			*start;
	const float			*fg_col = col_cp_default;
	float				c_scale = 1.0f;
	int					team_col = KPX_TEAMCOLOR_NONE;
	int					step;
	int					vw, vh, lines = 1;
	int					l, x, y, remaining;

// the finale prints the characters one at a time
	remaining = 9999;

	scr_erase_center = 0;
	CL_KPX_FormatCenterPrint (scr_centerstring, formatted, sizeof(formatted), &team_col);
	start = formatted[0] ? formatted : scr_centerstring;

	{
		const char *p = start;
		while (*p)
		{
			if (*p == '\n')
				lines++;
			p++;
		}
	}

	if (team_col == KPX_TEAMCOLOR_RED)
		fg_col = col_cp_red;
	else if (team_col == KPX_TEAMCOLOR_BLUE)
		fg_col = col_cp_blue;
	else if (team_col == KPX_TEAMCOLOR_YELLOW)
		fg_col = col_cp_yellow;

	/* Variant C: exact same hi-res console font & tight letter spacing as system messages,
	 * driven by the active GUI scale (hudsize / menusize) so center-screen messages match
	 * chat & HUD proportions at every resolution, with automatic width/height fit clamping. */
	step = (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;
	if (re.Set2DScale)
	{
		float max_line_w = 0.0f;
		const char *scan = start;
		while (*scan)
		{
			int sl = 0;
			int lw;
			while (sl < 64 && scan[sl] && scan[sl] != '\n')
				sl++;
			if (sl > 0)
			{
				lw = CL_KPX_MeasureConText (scan, sl, step, false, true);
				if ((float)lw > max_line_w)
					max_line_w = (float)lw;
			}
			while (*scan && *scan != '\n')
				scan++;
			if (*scan == '\n')
				scan++;
		}

		c_scale = SCR_GuiScale () * 1.55f;
		if (max_line_w > 1.0f && max_line_w * c_scale > (float)viddef.width * 0.90f)
			c_scale = ((float)viddef.width * 0.90f) / max_line_w;
		if (lines > 0 && (float)(lines * 10) * c_scale > (float)viddef.height * 0.78f)
			c_scale = ((float)viddef.height * 0.78f) / (float)(lines * 10);
		if (c_scale < 1.0f)
			c_scale = 1.0f;
		re.Set2DScale (c_scale);
	}
	vw = (int)((float)viddef.width / c_scale);
	vh = (int)((float)viddef.height / c_scale);

	if (lines <= 4)
		y = (int)(vh * 0.34f);
	else
		y = (int)(vh * 0.10f);

	do
	{
	// scan the width of the line
		for (l=0 ; l<64 ; l++)
			if (start[l] == '\n' || !start[l])
				break;
		if (l > 0)
		{
			int	draw_len = l;
			int	line_w;

			if (draw_len > remaining)
				draw_len = remaining;
			line_w = CL_KPX_MeasureConText (start, l, step, false, true);
			x = (vw - line_w)/2;
			SCR_AddDirtyPoint ((int)(x * c_scale), (int)(y * c_scale));
			if (re.DrawCharColor)
			{
				CL_KPX_DrawConText (x + 1, y + 1, start, draw_len, step, 0, col_cp_shadow, 0.78f, false, true);
				x += CL_KPX_DrawConText (x, y, start, draw_len, step, 0, fg_col, 1.0f, false, true);
			}
			else
			{
				x += CL_KPX_DrawConText (x, y, start, draw_len, step, 0, NULL, 1.0f, false, true);
			}
			SCR_AddDirtyPoint ((int)((x + 2) * c_scale), (int)((y + 10) * c_scale));
			remaining -= draw_len;
			if (remaining <= 0)
				break;
		}

		y += 10;

		while (*start && *start != '\n')
			start++;

		if (!*start)
			break;
		start++;		// skip the \n
	} while (1);

	if (re.Set2DScale && c_scale > 1.0f)
		re.Set2DScale (1.0f);
}

void SCR_CheckDrawCenterString (void)
{
	scr_centertime_off -= cls.frametime;

	if (scr_centertime_off <= 0)
		return;

	SCR_DrawCenterString ();
}

//=============================================================================

/*
=================
SCR_CalcVrect

Sets scr_vrect, the coordinates of the rendered window
=================
*/
static void SCR_CalcVrect (void)
{
	int		size;

	// bound viewsize
	if (scr_viewsize->value < 40)
		Cvar_Set ("viewsize","40");
	if (scr_viewsize->value > 100)
		Cvar_Set ("viewsize","100");

	size = scr_viewsize->value;

	scr_vrect.width = viddef.width*size/100;
	scr_vrect.height = viddef.height*size/100;

	scr_vrect.x = (viddef.width - scr_vrect.width)/2;
	scr_vrect.y = (viddef.height - scr_vrect.height)/2;
}


/*
=================
SCR_SizeUp_f

Keybinding command
=================
*/
void SCR_SizeUp_f (void)
{
	Cvar_SetValue ("viewsize",scr_viewsize->value+10);
}


/*
=================
SCR_SizeDown_f

Keybinding command
=================
*/
void SCR_SizeDown_f (void)
{
	Cvar_SetValue ("viewsize",scr_viewsize->value-10);
}

/*
=================
SCR_Sky_f

Set a specific sky and rotation speed
=================
*/
void SCR_Sky_f (void)
{
	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Usage: sky <basename>\n");
		return;
	}

	re.SetSky (Cmd_Argv(1));
}

//============================================================================

/*
==================
SCR_Init
==================
*/
void SCR_Init (void)
{
	scr_viewsize = Cvar_Get ("viewsize", "100", CVAR_ARCHIVE);
	scr_conspeed = Cvar_Get ("scr_conspeed", "3", 0);
	scr_showturtle = Cvar_Get ("scr_showturtle", "0", 0);
	scr_showpause = Cvar_Get ("scr_showpause", "1", 0);
	scr_centertime = Cvar_Get ("scr_centertime", "2.5", 0);
	scr_printspeed = Cvar_Get ("scr_printspeed", "8", 0);
	scr_netgraph = Cvar_Get ("netgraph", "0", 0);
	scr_timegraph = Cvar_Get ("timegraph", "0", 0);
	scr_debuggraph = Cvar_Get ("debuggraph", "0", 0);
	scr_graphheight = Cvar_Get ("graphheight", "32", 0);
	scr_graphscale = Cvar_Get ("graphscale", "1", 0);
	scr_graphshift = Cvar_Get ("graphshift", "0", 0);
	scr_graphalpha = Cvar_Get ("graphalpha", "0.5", CVAR_ARCHIVE);
	net_noidle = Cvar_Get ("net_noidle", "0", 0);
	scr_drawall = Cvar_Get ("scr_drawall", "0", 0);
	scr_hud = Cvar_Get ("scr_hud", "2", 0);
	Cvar_Get ("crosshairnames", "2", CVAR_ARCHIVE);
	Cvar_Get ("crosshaircolor", "", CVAR_ARCHIVE);
	Cvar_Get ("crosshairsize", "1", CVAR_ARCHIVE);
	Cvar_Get ("crosshairalpha", "1", CVAR_ARCHIVE);
	Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
	Cvar_Get ("menusize", "0", CVAR_ARCHIVE);
	Cvar_Get ("showfps", "0", CVAR_ARCHIVE);

//
// register our commands
//
	Cmd_AddCommand ("timerefresh",SCR_TimeRefresh_f);
	Cmd_AddCommand ("loading",SCR_Loading_f);
	Cmd_AddCommand ("sizeup",SCR_SizeUp_f);
	Cmd_AddCommand ("sizedown",SCR_SizeDown_f);
	Cmd_AddCommand ("sky",SCR_Sky_f);

	scr_initialized = true;
}


/*
==============
SCR_DrawNet
==============
*/
int scr_shot_flags = 0;
static qboolean scr_shot_pending = false;

void SCR_ScreenShot_f (void)
{
	extern void CL_FL_AddStallMs (int ms);
	int i, flags = 0, t0;

	for (i = 1; i < Cmd_Argc (); i++)
	{
		const char *arg = Cmd_Argv (i);
		if (!Q_stricmp (arg, "nomsg"))
			flags |= 1;
		else if (!Q_stricmp (arg, "nohud"))
			flags |= 2;
		else if (!Q_stricmp (arg, "nogun"))
			flags |= 4;
	}
	if (!flags)
	{
		t0 = Sys_Milliseconds ();
		Cbuf_ExecuteText (EXEC_NOW, "gl_screenshot\n");
		CL_FL_AddStallMs (Sys_Milliseconds () - t0);
		return;
	}
	scr_shot_flags = flags;
	scr_shot_pending = true;
	t0 = Sys_Milliseconds ();
	SCR_UpdateScreen ();
	CL_FL_AddStallMs (Sys_Milliseconds () - t0);
	scr_shot_pending = false;
	scr_shot_flags = 0;
}

static void SCR_DrawDemoStatus (void)
{
	extern int sv_demo_hud_until;
	extern int SV_DemoGetPos (void);
	extern int SV_DemoGetCount (void);
	extern qboolean SV_DemoIsEOF (void);
	extern int SV_DemoGetSegmentCount (void);
	extern int SV_DemoGetCurrentSegment (void);
	extern qboolean SV_DemoGetSegmentInfo (int idx, char *map_out, int map_sz, char *title_out, int title_sz, int *pkt_out);
	extern cvar_t *timescale;
	char buf[160];
	char segbuf[80];
	int seg_cnt = SV_DemoGetSegmentCount ();
	int seg_cur = SV_DemoGetCurrentSegment ();

	if (!cl.attractloop || cls.realtime > sv_demo_hud_until || (scr_shot_flags & 3))
		return;
	segbuf[0] = 0;
	if (seg_cnt > 0)
	{
		char mname[64];
		mname[0] = 0;
		SV_DemoGetSegmentInfo (seg_cur, mname, sizeof(mname), NULL, 0, NULL);
		if (seg_cnt > 1)
			Com_sprintf (segbuf, sizeof(segbuf), " [Map %d/%d: %s]", seg_cur + 1, seg_cnt, mname[0] ? mname : "?");
		else if (mname[0])
			Com_sprintf (segbuf, sizeof(segbuf), " [%s]", mname);
	}
	if (SV_DemoIsEOF ())
		Com_sprintf (buf, sizeof(buf), "DEMO EOF (%d pkts)%s", SV_DemoGetPos (), segbuf);
	else if (Cvar_VariableValue ("paused") != 0.0f)
		Com_sprintf (buf, sizeof(buf), "DEMO PAUSED (%d/%d)%s", SV_DemoGetPos (), SV_DemoGetCount (), segbuf);
	else
		Com_sprintf (buf, sizeof(buf), "DEMO %.2gx (%d/%d)%s", timescale ? timescale->value : 1.0f, SV_DemoGetPos (), SV_DemoGetCount (), segbuf);
	SCR_HudBegin ();
	DrawString ((viddef.width - (int)strlen (buf) * 8) / 2, viddef.height - 24, buf);
	SCR_HudEnd ();
}

void SCR_DrawNet (void)
{
	if (cls.netchan.outgoing_sequence - cls.netchan.incoming_acknowledged 
		< CMD_BACKUP-1)
		return;

	SCR_HudBegin ();
	{
		int vr_ix = 0, vr_iy = 0;
		CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix, &vr_iy);
		re.DrawPic ((int)(scr_vrect.x / SCR_Active2DScale ()) + 64 + vr_ix,
			(int)(scr_vrect.y / SCR_Active2DScale ()) + vr_iy, "/pics/net.tga");
	}
	SCR_HudEnd ();
}

/*
==============
SCR_DrawPause
==============
*/
void SCR_DrawPause (void)
{
	int		w, h;

	if (!scr_showpause->value)		// turn off for screenshots
		return;

	if (!cl_paused->value)
		return;

	SCR_HudBegin ();
	re.DrawGetPicSize (&w, &h, "/pics/pause.tga");
	re.DrawPic ((viddef.width-w)/2, viddef.height/2 + 8, "/pics/pause.tga");
	SCR_HudEnd ();
}

/*
==============
SCR_DrawLoading
==============
*/
void SCR_DrawLoading (void)
{
	int		w, h;
		
	if (!scr_draw_loading)
		return;

	scr_draw_loading = false;
	re.DrawStretchPic (0, 0, viddef.width, viddef.height, "/pics/conback.tga");
	SCR_HudBegin ();	// the plaque is drawn at the HUD scale, the background fills the real screen
	re.DrawGetPicSize (&w, &h, "/pics/processing.tga");
	re.DrawPic ((viddef.width-w)/2, (viddef.height-h)/2, "/pics/processing.tga");
	SCR_HudEnd ();
}

//=============================================================================

/*
==================
SCR_RunConsole

Scroll it up or down
==================
*/
void SCR_RunConsole (void)
{
// decide on the height of the console
	if (cls.key_dest == key_console)
		scr_conlines = 0.5;		// half screen
	else
		scr_conlines = 0;				// none visible
	
	if (scr_conlines < scr_con_current)
	{
		scr_con_current -= scr_conspeed->value*cls.frametime;
		if (scr_conlines > scr_con_current)
			scr_con_current = scr_conlines;

	}
	else if (scr_conlines > scr_con_current)
	{
		scr_con_current += scr_conspeed->value*cls.frametime;
		if (scr_conlines < scr_con_current)
			scr_con_current = scr_conlines;
	}

}

/*
==================
SCR_DrawConsole
==================
*/
void SCR_DrawConsole (void)
{
	Con_CheckResize ();
	
	if (cls.state == ca_disconnected || cls.state == ca_connecting || CL_DownloadActive ())
	{	// forced full screen console (keeps download progress visible on connect & map change)
		Con_DrawConsole (1.0);
		return;
	}

	if (cls.state != ca_active || !cl.refresh_prepped)
	{	// connected, but can't render
		Con_DrawConsole (0.5);
		re.DrawFill (0, viddef.height/2, viddef.width, viddef.height/2, 0);
		return;
	}

	Con_DrawNotify ();		// the notify and chat lines show under a partly open console too

	if (scr_con_current)
		Con_DrawConsole (scr_con_current);
}

//=============================================================================

/*
================
SCR_BeginLoadingPlaque
================
*/
void SCR_BeginLoadingPlaque (void)
{
	int		was_cin = cl.cinematictime > 0;

	S_StopAllSounds ();
	cl.sound_prepped = false;		// don't play ambients
	CDAudio_Stop ();
	SCR_StopCinematic ();
	if (cls.disable_screen)
		return;
	if (developer->value)
		return;
	if (cls.state == ca_disconnected)
		return;	// if at console, don't bring up the plaque
	if (cls.key_dest == key_console)
		return;
	if (was_cin)
		scr_draw_loading = 2;	// clear to balack first
	else
		scr_draw_loading = 1;
	SCR_UpdateScreen ();
	cls.disable_screen = Sys_Milliseconds ();
	cls.disable_servercount = cl.servercount;
}

/*
================
SCR_EndLoadingPlaque
================
*/
void SCR_EndLoadingPlaque (void)
{
	cls.disable_screen = 0;
	scr_stoprender = 0;
	scr_draw_loading = 0;
	Con_ClearNotifyKeepChat ();
}

/*
================
SCR_Loading_f
================
*/
void SCR_Loading_f (void)
{
	SCR_BeginLoadingPlaque ();
}

/*
================
SCR_TimeRefresh_f
================
*/
int entitycmpfnc( const entity_t *a, const entity_t *b )
{
	ptrdiff_t	d;

	/*
	** all other models are sorted by model then skin
	*/
	if ( a->model == b->model )
		d = ( char * ) a->skin - ( char * ) b->skin;
	else
		d = ( char * ) a->model - ( char * ) b->model;
	return d < 0 ? -1 : d > 0;
}

void SCR_TimeRefresh_f (void)
{
	int		i;
	int		start, stop;
	float	time;

	if ( cls.state != ca_active )
		return;

	start = Sys_Milliseconds ();

	if (Cmd_Argc() == 2)
	{	// run without page flipping
		re.BeginFrame( 0 );
		for (i=0 ; i<128 ; i++)
		{
			cl.refdef.viewangles[1] = i/128.0*360.0;
			re.RenderFrame (&cl.refdef);
		}
		re.EndFrame();
	}
	else
	{
		for (i=0 ; i<128 ; i++)
		{
			cl.refdef.viewangles[1] = i/128.0*360.0;

			re.BeginFrame( 0 );
			re.RenderFrame (&cl.refdef);
			re.EndFrame();
		}
	}

	stop = Sys_Milliseconds ();
	time = (stop-start)/1000.0;
	Com_Printf ("%f seconds (%f fps)\n", time, 128/time);
}

/*
=================
SCR_AddDirtyPoint
=================
*/
void SCR_AddDirtyPoint (int x, int y)
{
	if (x < scr_dirty.x1)
		scr_dirty.x1 = x;
	if (x > scr_dirty.x2)
		scr_dirty.x2 = x;
	if (y < scr_dirty.y1)
		scr_dirty.y1 = y;
	if (y > scr_dirty.y2)
		scr_dirty.y2 = y;
}

void SCR_DirtyScreen (void)
{
	SCR_AddDirtyPoint (0, 0);
	SCR_AddDirtyPoint (viddef.width-1, viddef.height-1);
}

/*
==============
SCR_TileClear

Clear any parts of the tiled background that were drawn on last frame
==============
*/
void SCR_TileClear (void)
{
	int		i;
	int		top, bottom, left, right;
	dirty_t	clear;

	if (scr_drawall->value)
		SCR_DirtyScreen ();	// for power vr or broken page flippers...

	if (scr_con_current == 1.0)
		return;		// full screen console
	if (scr_viewsize->value == 100)
		return;		// full screen rendering
	if (cl.cinematictime > 0)
		return;		// full screen cinematic

	// erase rect will be the union of the past three frames
	// so tripple buffering works properly
	clear = scr_dirty;
	for (i=0 ; i<2 ; i++)
	{
		if (scr_old_dirty[i].x1 < clear.x1)
			clear.x1 = scr_old_dirty[i].x1;
		if (scr_old_dirty[i].x2 > clear.x2)
			clear.x2 = scr_old_dirty[i].x2;
		if (scr_old_dirty[i].y1 < clear.y1)
			clear.y1 = scr_old_dirty[i].y1;
		if (scr_old_dirty[i].y2 > clear.y2)
			clear.y2 = scr_old_dirty[i].y2;
	}

	scr_old_dirty[1] = scr_old_dirty[0];
	scr_old_dirty[0] = scr_dirty;

	scr_dirty.x1 = 9999;
	scr_dirty.x2 = -9999;
	scr_dirty.y1 = 9999;
	scr_dirty.y2 = -9999;

	// don't bother with anything convered by the console)
	top = scr_con_current*viddef.height;
	if (top >= clear.y1)
		clear.y1 = top;

	if (clear.y2 <= clear.y1)
		return;		// nothing disturbed

	top = scr_vrect.y;
	bottom = top + scr_vrect.height-1;
	left = scr_vrect.x;
	right = left + scr_vrect.width-1;

	if (clear.y1 < top)
	{	// clear above view screen
		i = clear.y2 < top-1 ? clear.y2 : top-1;
		re.DrawTileClear (clear.x1 , clear.y1,
			clear.x2 - clear.x1 + 1, i - clear.y1+1, "/pics/backtile.tga");
		clear.y1 = top;
	}
	if (clear.y2 > bottom)
	{	// clear below view screen
		i = clear.y1 > bottom+1 ? clear.y1 : bottom+1;
		re.DrawTileClear (clear.x1, i,
			clear.x2-clear.x1+1, clear.y2-i+1, "/pics/backtile.tga");
		clear.y2 = bottom;
	}
	if (clear.x1 < left)
	{	// clear left of view screen
		i = clear.x2 < left-1 ? clear.x2 : left-1;
		re.DrawTileClear (clear.x1, clear.y1,
			i-clear.x1+1, clear.y2 - clear.y1 + 1, "/pics/backtile.tga");
		clear.x1 = left;
	}
	if (clear.x2 > right)
	{	// clear left of view screen
		i = clear.x1 > right+1 ? clear.x1 : right+1;
		re.DrawTileClear (i, clear.y1,
			clear.x2-i+1, clear.y2 - clear.y1 + 1, "/pics/backtile.tga");
		clear.x2 = right;
	}

}


//===============================================================


#define STAT_MINUS		10	// num frame for '-' stats digit
/* Five rows, the last one all NULL; the row stride (11 pointers) is what the code reads. */
char		*sb_nums[5][11] = 
{
	{"/pics/hud_0.tga", "/pics/hud_1.tga", "/pics/hud_2.tga", "/pics/hud_3.tga", "/pics/hud_4.tga", "/pics/hud_5.tga", "/pics/hud_6.tga", "/pics/hud_7.tga", "/pics/hud_8.tga", "/pics/hud_9.tga", "/pics/hud_-.tga"},
	{"/pics/ghud_0.tga", "/pics/ghud_1.tga", "/pics/ghud_2.tga", "/pics/ghud_3.tga", "/pics/ghud_4.tga", "/pics/ghud_5.tga", "/pics/ghud_6.tga", "/pics/ghud_7.tga", "/pics/ghud_8.tga", "/pics/ghud_9.tga", "/pics/ghud_-.tga"},
	{"/pics/rhud_0.tga", "/pics/rhud_1.tga", "/pics/rhud_2.tga", "/pics/rhud_3.tga", "/pics/rhud_4.tga", "/pics/rhud_5.tga", "/pics/rhud_6.tga", "/pics/rhud_7.tga", "/pics/rhud_8.tga", "/pics/rhud_9.tga", "/pics/rhud_-.tga"},
	{"/pics/rrhud_0.tga", "/pics/rrhud_1.tga", "/pics/rrhud_2.tga", "/pics/rrhud_3.tga", "/pics/rrhud_4.tga", "/pics/rrhud_5.tga", "/pics/rrhud_6.tga", "/pics/rrhud_7.tga", "/pics/rrhud_8.tga", "/pics/rrhud_9.tga", "/pics/rrhud_-.tga"}
};
int		leader_anim_last = 31;		// last frame of the running sequence
int		leader_anim_seqs[8] = {0, 31, 37, 46, 47, 62, 63, 77};	// the sequences as {first, last} frames: the idle one, then three others

#define	ICON_WIDTH	24
#define	ICON_HEIGHT	24
#define	CHAR_WIDTH	16
#define	ICON_SPACE	8


void DrawHUDString (char *string, int x, int y, int centerwidth, int xor)
{
	int		margin;
	char	line[1024];
	int		width;
	int		line_w;

	margin = x;

	while (*string)
	{
		// scan out one line of text from the string
		width = 0;
		while (*string && *string != '\n')
			line[width++] = *string++;
		line[width] = 0;

		line_w = CL_KPX_MeasureConText (line, width, 8, false, true);
		if (centerwidth)
			x = margin + (centerwidth - line_w)/2;
		else
			x = margin;
		x += CL_KPX_DrawConText (x, y, line, width, 8, xor, NULL, 1.0f, false, true);
		if (*string)
		{
			string++;	// skip the \n
			x = margin;
			y += 8;
		}
	}
}


/* draws a multi-line string, optionally centred in width, each character xor-ed with color (called by SCR_ExecuteLayoutString) */
void SCR_DrawStringLines (char *s, int x, int y, int width, int color)
{
	int		margin;
	int		n, i;
	char	line[1024];

	margin = x;
	while (*s)
	{
		n = 0;
		while (*s && *s != '\n')
			line[n++] = *s++;
		line[n] = 0;
		if (width)
			x = margin + (width - n*8) / 2;
		else
			x = margin;
		for (i=0 ; i<n ; i++)
		{
			re.DrawCharNote (x, y, line[i] ^ color);
			x += 8;
		}
		if (*s)
		{
			s++;
			y += 12;
		}
	}
}


/*
==============
SCR_DrawFieldAlpha

SCR_DrawField with the digits drawn at the given alpha
==============
*/
static void SCR_DrawFieldAlpha (int x, int y, int color, int width, int value, int *offsets, float alpha)
{
	char	num[16], *ptr;
	int		i;
	int		l;
	int		frame;

	if (width < 1)
		return;

	// draw number string
	if (width > 5)
		width = 5;

	if (offsets)
	{
		SCR_AddDirtyPoint (x-10, y-10);
		SCR_AddDirtyPoint (x+width*CHAR_WIDTH+12, y+33);
	}
	else
	{
		SCR_AddDirtyPoint (x, y);
		SCR_AddDirtyPoint (x+width*CHAR_WIDTH+2, y+23);
	}

	Com_sprintf (num, sizeof(num), "%i", value);
	l = strlen(num);
	if (l > width)
		l = width;
	x += 2 + CHAR_WIDTH*(width - l);

	ptr = num;
	i = 0;
	while (*ptr && l)
	{
		if (*ptr == '-')
			frame = STAT_MINUS;
		else
			frame = *ptr -'0';

		// per-digit offsets come in x,y pairs
		if (offsets)
			re.DrawPicAlpha (x+offsets[i*2],offsets[i*2+1]+y,sb_nums[color][frame],alpha);
		else
			re.DrawPicAlpha (x,y,sb_nums[color][frame],alpha);
		x += CHAR_WIDTH;
		ptr++;
		l--;
		i++;
	}
}

void SCR_DrawField (int x, int y, int color, int width, int value, int *offsets)
{
	SCR_DrawFieldAlpha (x, y, color, width, value, offsets, 0.75f);
}

/* SCR_DrawFieldScaled -- SCR_DrawField with a float scale and DrawStretchPicAlpha */
void SCR_DrawFieldScaled (int x, int y, int color, int width, int value, float scale)
{
	char	num[16], *ptr;
	int		l;
	int		frame;
	int		w, h;

	if (width < 1)
		return;

	if (width > 5)
		width = 5;

	Com_sprintf (num, sizeof(num), "%i", value);
	l = strlen(num);
	if (l > width)
		l = width;
	x += (int)((2 + 16*(width - l)) * scale);

	ptr = num;
	while (*ptr && l)
	{
		if (*ptr == '-')
			frame = STAT_MINUS;
		else
			frame = *ptr -'0';

		re.DrawGetPicSize (&w, &h, sb_nums[color][frame]);
		re.DrawStretchPicAlpha (x, y, (int)(w*scale), (int)(h*scale), sb_nums[color][frame], 0.75);
		x += (int)(scale*16);
		ptr++;
		l--;
	}
}


/*
===============
SCR_CrosshairPicName

The crosshair picture: pics/ch<n>.pcx, or pics/ch<n>.tga with a Targa file
===============
*/
static void SCR_CrosshairPicName (char *name, int size, int n, qboolean tga)
{
	Com_sprintf (name, size, "/pics/ch%i.%s", n, tga ? "tga" : "pcx");
}

/*
===============
SCR_CrosshairCount

How many crosshairs there are (as in MonkeyHarris's community patch): the pictures pics/ch1, ch2, ... (.pcx or .tga),
counted up to the first one missing, at most MAX_CROSSHAIRS. The crosshair cvar picks one of them (0 = none).
===============
*/
int SCR_CrosshairCount (void)
{
	char	name[MAX_QPATH];
	int		n;

	for (n = 0 ; n < MAX_CROSSHAIRS ; n++)
	{
		SCR_CrosshairPicName (name, sizeof(name), n + 1, false);
		if (FS_LoadFile (name + 1, NULL) <= 0)
		{
			SCR_CrosshairPicName (name, sizeof(name), n + 1, true);
			if (FS_LoadFile (name + 1, NULL) <= 0)
				break;
		}
	}
	return n;
}

/*
===============
SCR_TouchPics

Allows rendering code to cache all needed sbar graphics
===============
*/
void SCR_TouchPics (void)
{
	static const char *const armor_pics[] = {
		"/pics/armor.tga",
		"/pics/armor_lt_l.tga", "/pics/armor_hv_l.tga",
		"/pics/armor_lg.tga",   "/pics/armor_ly.tga", "/pics/armor_lr.tga", "/pics/armor_lr2.tga",
		"/pics/armor_lt_b.tga", "/pics/armor_hv_b.tga",
		"/pics/armor_bg.tga",   "/pics/armor_by.tga", "/pics/armor_br.tga", "/pics/armor_br2.tga",
		"/pics/armor_lt_h.tga", "/pics/armor_hv_h.tga",
		"/pics/armor_hg.tga",   "/pics/armor_hy.tga", "/pics/armor_hr.tga", "/pics/armor_hr2.tga"
	};
	int		i, j;

	for (i=0 ; i<2 ; i++)
		for (j=0 ; j<11 ; j++)
			re.RegisterPic (sb_nums[i][j]);

	/* Precache HUD armor icons behind the loading screen so picking up armor
	 * mid-combat never triggers a multi-TGA hires decode hitch. */
	for (i = 0; i < (int)(sizeof(armor_pics) / sizeof(armor_pics[0])); i++)
		re.RegisterPic ((char *)armor_pics[i]);

	if (crosshair->value)
	{
		// the .pcx picture, else the .tga one; the crosshair is off when there is neither
		SCR_CrosshairPicName (crosshair_pic, sizeof(crosshair_pic), (int)crosshair->value, false);
		re.DrawGetPicSize (&crosshair_width, &crosshair_height, crosshair_pic);
		if (crosshair_width <= 0)
		{
			SCR_CrosshairPicName (crosshair_pic, sizeof(crosshair_pic), (int)crosshair->value, true);
			re.DrawGetPicSize (&crosshair_width, &crosshair_height, crosshair_pic);
			if (crosshair_width <= 0)
				crosshair_pic[0] = 0;
		}
	}
}

/* local declaration: SCR_DrawClientModel (below) draws the model of a client, sized to the screen;
   called by the "leader" layout command with (0, 0, clientinfo) */
void SCR_DrawClientModel (int x, int y, clientinfo_t *ci);

/* one of the three armor bars of "hnum": a base overlay (0x400 flag = heavy, else light), then a colour by amount
   (blinks when low); returns the amount with the heavy flag removed */
static inline int SCR_DrawArmorBar (int x, int y, int value, char *lt, char *hv, char *green, char *yellow, char *red, char *red2, float flagalpha)
{
	if (value > 0x400)
	{
		re.DrawPicAlpha (x, y, hv, flagalpha);
		value -= 0x400;
	}
	else if (value)
		re.DrawPicAlpha (x, y, lt, flagalpha);
	if (value >= 0x4b)
		re.DrawPicAlpha (x, y, green, 1.0f);
	else if (value >= 0x32)
		re.DrawPicAlpha (x, y, yellow, 1.0f);
	else if (value >= 0x19)
		re.DrawPicAlpha (x, y, red, 1.0f);
	else if (value)
	{
		if ((cl.time / 0xff) & 1)
			re.DrawPicAlpha (x, y, red2, 1.0f);
		else
			re.DrawPicAlpha (x, y, red, 1.0f);
	}
	return value;
}


/*
================
SCR_DrawLayout

================
*/
#define	STAT_LAYOUTS		13

//=======================================================

/* renders a model into a rectangle given in HUD pixels: RenderFrame takes real pixels, and leaves the 2D scale at 1 */
static void SCR_RenderHudModel (refdef_t *refdef)
{
	float	s = SCR_Active2DScale ();

	refdef->x = (int)(refdef->x * s);
	refdef->y = (int)(refdef->y * s);
	refdef->width = (int)(refdef->width * s);
	refdef->height = (int)(refdef->height * s);
	re.RenderFrame (refdef);
	if (s > 1.0f)
		re.Set2DScale (s);
}

/* draws a rotating model, half translucent (solid in the classic HUD), into a rectangle (layout "model"-style element, called by SCR_ExecuteLayoutString) */
void SCR_DrawLayoutModel (int x, int y, struct model_s *model, int width, int height)
{
	refdef_t	refdef;
	entity_t	ent;
	vec3_t		forward;
	float		y_off;

	y_off = SCR_HudClassic () ? 10.0f : 0.0f;
	memset (&refdef, 0, sizeof(refdef));
	refdef.x = x;
	refdef.y = y;
	refdef.width = width;
	refdef.height = height;
	refdef.fov_x = 40;
	refdef.fov_y = CalcFov (refdef.fov_x, (float)width, (float)height);

	memset (&ent, 0, sizeof(ent));
	refdef.time = cls.realtime*0.001;
	AngleVectors (cl.viewangles, forward, NULL, NULL);

	ent.model = model;
	ent.flags = RF_DIMLIGHT | RF_DEPTHHACK;
	ent.origin[0] = 61;
	ent.origin[1] = y_off;
	ent.origin[2] = 5;
	ent.oldorigin[0] = 61;
	ent.oldorigin[1] = y_off;
	ent.oldorigin[2] = 5;
	ent.renderfx2 |= RF2_PASSLIGHT | RF2_NOSHADOW | RF2_DIR_LIGHTS | RF2_FLAMESHOOTER | RF2_FLAMESHOOTER_MOD | RF2_MODULUS_FRAME | RF2_8 | RF2_16;
	if (!SCR_HudClassic ())
	{
		ent.flags |= RF_TRANSLUCENT;
		ent.alpha = 0.5f;
		ent.renderfx2 &= ~RF2_DIR_LIGHTS;
	}
	ent.angles[1] = (cls.realtime*0.001) * 22.5;
	ent.model_lighting.num_dir_lights = 2;
	ent.model_lighting.light_colors[0][0] = 1;
	ent.model_lighting.light_colors[0][1] = 1;
	ent.model_lighting.light_colors[0][2] = 1;
	ent.model_lighting.light_orgs[0][0] = 100;
	ent.model_lighting.light_orgs[0][1] = 100;
	ent.model_lighting.light_orgs[0][2] = 0;
	ent.model_lighting.light_intensities[0] = 512;
	ent.model_lighting.light_colors[1][0] = 0.2f;
	ent.model_lighting.light_colors[1][1] = 0.2f;
	ent.model_lighting.light_colors[1][2] = 0.2f;
	ent.model_lighting.light_orgs[1][0] = 0;
	ent.model_lighting.light_orgs[1][1] = 0;
	ent.model_lighting.light_orgs[1][2] = 0;
	ent.model_lighting.light_intensities[1] = 1024;

	refdef.areabits = 0;
	refdef.num_entities = 1;
	refdef.entities = &ent;
	refdef.lightstyles = 0;
	refdef.rdflags = RDF_NOWORLDMODELALPHA;
	SCR_RenderHudModel (&refdef);
}

/*
==================
SCR_DrawClientModel

Kingpin addition: draws the model of a clientinfo (all its MDX parts plus the first
weapon model) rotated into a rectangle, with a small idle animation sequencer (a 100 ms frame clock that now and then
switches to one of three alternative sequences).  Called by the "leader" layout command.
==================
*/
void SCR_DrawClientModel (int x, int y, clientinfo_t *ci)
{
	refdef_t	refdef;
	entity_t	ents[9];
	vec3_t		forward;
	float		backlerp;
	int			i, n;
	int pt0;
	int			idx;

	memset (&refdef, 0, sizeof(refdef));
	refdef.x = x;
	refdef.y = y;
	refdef.fov_x = 40;
	if (SCR_HudClassic ())
	{
		refdef.width = (viddef.width * 2) / 3;
		refdef.fov_y = CalcFov (refdef.fov_x, (float)refdef.width, (float)viddef.height);
		refdef.height = viddef.height + 4;
	}
	else
	{
		refdef.width = (int)(viddef.width * 0.5f + 40 + viddef.height * 0.16f);
		refdef.fov_y = 45;
		refdef.height = viddef.height;
		refdef.fov_x = CalcFov (refdef.fov_y, (float)refdef.height, (float)refdef.width);
	}
	n = 0;
	refdef.time = cls.realtime*0.001;

	memset (ents, 0, sizeof(ents));
	if (leader_anim_time == 0)
	{
		leader_anim_frame = leader_anim_first + 1;
		leader_anim_oldframe = leader_anim_first;
	}
	else if (cls.realtime / 200 != leader_anim_time / 200)
	{
		leader_anim_oldframe = leader_anim_frame;
		leader_anim_frame++;
		if (leader_anim_frame > leader_anim_last)
		{
			if (leader_anim_first == 0 && 20 > Q_rand() % 100)
			{
				idx = Q_rand() % 3;
				pt0 = 1 + idx;
				leader_anim_first = leader_anim_seqs[(pt0) * 2];
				leader_anim_last = leader_anim_seqs[(pt0) * 2 + 1];
			}
			else
			{
				leader_anim_first = leader_anim_seqs[0];
				leader_anim_last = leader_anim_seqs[1];
			}
			leader_anim_frame = leader_anim_first;
		}
	}
	leader_anim_time = cls.realtime;

	backlerp = 1.0 - (cls.realtime * 0.005 - (float)(cls.realtime / 200));
	AngleVectors (cl.viewangles, forward, NULL, NULL);

	for (i=0 ; i<MAX_MODEL_PARTS ; i++)	// the original game indexes model/skin by n, not i: same parts only while the filled parts are contiguous from 0
	{
		if (ci->model[i]) {
			ents[n].model = ci->model[n];
			ents[n].skinnum = 0;
			ents[n].skin = ci->skin[n];
			ents[n].flags = RF_DIMLIGHT | RF_DEPTHHACK;
			ents[n].origin[0] = 61;
			ents[n].origin[1] = 10;
			ents[n].origin[2] = -26;
			VectorCopy (ents[n].origin, ents[n].oldorigin);
			ents[n].frame = 32;
			ents[n].oldframe = 0;
			ents[n].backlerp = 0;
			ents[n].angles[1] = 200;
			ents[n].renderfx2 |= RF2_NOSHADOW | RF2_DIR_LIGHTS;
			ents[n].origin[0] = 120;
			ents[n].origin[1] = 8;
			ents[n].origin[2] = -10;
			VectorCopy (ents[n].origin, ents[n].oldorigin);
			ents[n].frame = leader_anim_frame;
			ents[n].oldframe = leader_anim_oldframe;
			ents[n].backlerp = backlerp;
			n++;
		}
	}

	/* the weapon */
	ents[n].model = ci->weaponmodel[0];
	ents[n].skinnum = 0;
	ents[n].flags = RF_DIMLIGHT | RF_DEPTHHACK;
	ents[n].origin[0] = 61;
	ents[n].origin[1] = 10;
	ents[n].origin[2] = -26;
	VectorCopy (ents[n].origin, ents[n].oldorigin);
	ents[n].frame = 32;
	ents[n].oldframe = 0;
	ents[n].backlerp = 0;
	ents[n].angles[1] = 200;
	ents[n].renderfx2 |= RF2_NOSHADOW | RF2_DIR_LIGHTS;
	ents[n].origin[0] = 120;
	ents[n].origin[1] = 8;
	ents[n].origin[2] = -10;
	VectorCopy (ents[n].origin, ents[n].oldorigin);
	ents[n].frame = leader_anim_frame;
	ents[n].oldframe = leader_anim_oldframe;
	ents[n].backlerp = backlerp;
	n++;

	for (i=0 ; i<n ; i++) {
		ents[i].renderfx2 |= RF2_DIR_LIGHTS;
		ents[i].model_lighting.num_dir_lights = 2;
		ents[i].model_lighting.light_colors[0][0] = 1;
		ents[i].model_lighting.light_colors[0][1] = 1;
		ents[i].model_lighting.light_colors[0][2] = 1;
		VectorScale (forward, 128, ents[i].model_lighting.light_orgs[0]);
		ents[i].model_lighting.light_intensities[0] = 384;
		ents[i].model_lighting.light_colors[1][0] = 0.15f;
		ents[i].model_lighting.light_colors[1][1] = 0.15f;
		ents[i].model_lighting.light_colors[1][2] = 0.15f;
		ents[i].model_lighting.light_orgs[1][0] = 0;
		ents[i].model_lighting.light_orgs[1][1] = 0;
		ents[i].model_lighting.light_orgs[1][2] = 0;
		ents[i].model_lighting.light_intensities[1] = 1024;
	}

	refdef.areabits = 0;
	refdef.num_entities = n;
	refdef.entities = ents;
	refdef.lightstyles = 0;
	refdef.rdflags = RDF_NOWORLDMODELALPHA;
	SCR_RenderHudModel (&refdef);
}

/*
================
SCR_ExecuteLayoutString 

================
*/
/*
==============
HUD layout

The status bar program positions items in a 640x480 reference. hudsize -1 (classic) draws it as kingpin.exe does:
positions stretched by width/640 and height/480, pictures and numbers at their own size. hudsize 0 to 10 (the
community patch's sizes) keep each item at its reference offset from the nearest edge (or from the centre), so the
layout is the same at every aspect ratio, and scale it all (the 2D projection of the renderer, see re.Set2DScale) at
resolutions above 600 pixels high.
==============
*/
cvar_t	*hudsize;
static viddef_t	hud_savedvid;
static int		hud_active;

/* The cap that keeps the 2D layers' virtual screen at least 640x480 (the smaller of width / 640 and height / 480),
   and never below 1. */
static float SCR_Clamp2DScale (float s)
{
	float	cap;

	cap = viddef.width * (1.0f/640);
	if (viddef.height * (1.0f/480) < cap)
		cap = viddef.height * (1.0f/480);
	if (s > cap)
		s = cap;
	if (s < 1)
		s = 1;
	return s;
}

/*
hudsize follows the community patch (p12): 0 = original size, 10 = largest; the HUD's virtual screen height goes in
equal steps from the screen height (0) down to 600 (10), so the largest HUD is height/600 times the original. Values
above 10 act as 10; fractions are allowed. Measured on p12 at 1600x1200 and 3840x2160 (0 to 20), not taken from its
code. Capped like the other 2D layers so the virtual screen stays >= 640x480. -1 = classic (see above), scale 1.
Default 5, the patch's default, so a player coming from the patch sees the same HUD.
*/
float SCR_HudScale (void)
{
	float	n, vh, s;
	int		in_vr = CL_VR_IsActive ();

	if (!hudsize)
		hudsize = Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
	if (!re.Set2DScale)		// ref-ex: the original renderer cannot scale 2D
		return 1;
	if (!in_vr && (hudsize->value < 0 || viddef.height <= 600))
		return 1;

	n = hudsize->value;
	if (n < 0)
		n = 0;
	if (n > 10)
		n = 10;
	if (viddef.height > 600)
	{
		vh = viddef.height - (viddef.height - 600) * n * 0.1f;
		s = viddef.height / vh;
	}
	else
	{
		s = 1.0f;
	}

	return SCR_Clamp2DScale (s);
}

/* menusize: 0 = automatic as the community patch (p12): screen height / 600, so the menu lines are 20 pixels apart at
   1600x1200 (measured on the patch's screenshots; the rule is fitted to that one size). A value of 1 or more (console
   only) is that factor. Either way never below 1, and capped like the other 2D layers so the virtual screen stays
   >= 640x480; 1 up to 600 pixels high. Uses the real screen size, so call it outside SCR_HudBegin. */
cvar_t	*menusize;
float SCR_MenuScale (void)
{
	float	s;

	if (!menusize)
		menusize = Cvar_Get ("menusize", "0", CVAR_ARCHIVE);
	if (!re.Set2DScale)		// ref-ex: the original renderer cannot scale 2D
		return 1;
	if (CL_VR_IsActive () && menusize->value < 1)
	{
		float	hs;

		if (!hudsize)
			hudsize = Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
		hs = hudsize->value;
		if (hs < 0)
			hs = 0;
		if (hs > 10)
			hs = 10;
		s = (viddef.height > 600 ? viddef.height * (1.0f / 600.0f) : 1.0f) * (0.76f + 0.048f * hs);
		return SCR_Clamp2DScale (s);
	}
	if (viddef.height <= 600)
		return 1;
	s = menusize->value >= 1 ? menusize->value : viddef.height * (1.0f/600);
	return SCR_Clamp2DScale (s);
}

/*
The console's character advance in pixels, as the community patch (p12): con_scale 0 is automatic, screen height / 111
(whole pixels, so 9 at 1080 and 12 at 1421), else 8 * con_scale; never below 8. Not capped by the 640x480 rule of the
menus and the HUD, but the advance shrinks until 78 columns fit across the screen (so con_scale 3 at 1280x720 draws at 16
pixels). con_scale may still be NULL: Con_Init sizes the console before it exists (viddef is empty then, so the advance
is 8).
*/
int SCR_ConAdvance (void)
{
	int		adv, avail;

	if (!re.Set2DScale)		// ref-ex: the original renderer cannot scale 2D
		return 8;
	if (con_scale && con_scale->value != 0)
		adv = (int)(con_scale->value * 8);
	else
		adv = viddef.height / 111;
	if (adv < 8)
		adv = 8;
	avail = viddef.width - 16;
	if (adv > 8 && avail / adv < 78)
	{
		adv = avail / 78;
		if (adv < 8)
			adv = 8;
	}
	return adv;
}

/* the console's scale: its advance over the original's 8 pixels (text is drawn in a virtual screen of that scale) */
float SCR_ConScale (void)
{
	return SCR_ConAdvance () * (1.0f/8);
}

/* Unified GUI scale driven by hudsize (0..10) or menusize (>= 1), falling back to SCR_ConScale() in classic hudsize -1 */
float SCR_GuiScale (void)
{
	float	s;

	if (!menusize)
		menusize = Cvar_Get ("menusize", "0", CVAR_ARCHIVE);
	if (!hudsize)
		hudsize = Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
	if (!re.Set2DScale)
		return 1.0f;
	if (menusize && menusize->value >= 1.0f)
		s = SCR_Clamp2DScale (menusize->value);
	else if (hudsize && hudsize->value >= 0.0f)
		s = SCR_HudScale ();
	else
		s = SCR_ConScale ();
	return (s < 1.0f) ? 1.0f : s;
}

/* the scale of the HUD layer being drawn (1 outside SCR_HudBegin/End) */
static float	hud_scale_active = 1;
float SCR_Active2DScale (void)
{
	return hud_scale_active;
}

void SCR_HudBegin (void)
{
	float	s = SCR_HudScale ();

	if (s <= 1.0f || hud_active)
		return;
	hud_active = 1;
	hud_scale_active = s;
	hud_savedvid = viddef;
	re.Set2DScale (s);
	viddef.width = (int)(hud_savedvid.width / s);
	viddef.height = (int)(hud_savedvid.height / s);
}

void SCR_HudEnd (void)
{
	if (!hud_active)
		return;
	hud_active = 0;
	hud_scale_active = 1;
	viddef = hud_savedvid;
	re.Set2DScale (1);
}

/* hudsize -1: the HUD is laid out as in kingpin.exe (also used by console.c for the chat lines) */
qboolean SCR_HudClassic (void)
{
	SCR_HudScale ();		// registers hudsize
	return hudsize->value < 0;
}

// reference position (640x480 space) to screen position: classic stretches it with the screen, otherwise it keeps
// its offset from the nearest edge or the centre (pulled inward in VR safe-area)
static int HudX (int v)
{
	int	vr_ix = 0;

	CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix, NULL);
	if (SCR_HudClassic ())
		return vr_ix + (int)((float)(viddef.width - 2 * vr_ix) * 0.0015625f * v);
	if (v <= 200)
		return v + vr_ix;
	if (v >= 440)
		return (viddef.width - vr_ix) - (640 - v);
	return v - 320 + viddef.width / 2;
}

static int HudY (int v)
{
	int	vr_iy = 0;

	CL_VR_GetHudInset (viddef.width, viddef.height, NULL, &vr_iy);
	if (SCR_HudClassic ())
		return vr_iy + (int)((float)(viddef.height - 2 * vr_iy) * 0.0020833334f * v);
	if (v <= 160)
		return v + vr_iy;
	if (v >= 320)
		return (viddef.height - vr_iy) - (480 - v);
	return v - 240 + viddef.height / 2;
}

/* The community patch (p12) moves some status bar items from kingpin.exe's places; hudsize 0 to 10 follow it, classic
   does not. HudPX/HudPY: a reference position plus the patch's move. The moves were measured from the patch's pictures
   at 640x480 (poison.dm2, 25 frames; not taken from its code). Items without a move are where kingpin.exe has them. */
/* Items the patch leaves where kingpin.exe puts them: stretched with the screen (in the scaled HUD's own pixels, so the
   picture grows with hudsize but its place does not). Measured for the face (168, 438) at 1600x1200, hudsize 0, 5, 10. */
static int HudSX (int v)
{
	int	vr_ix = 0;

	CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix, NULL);
	return vr_ix + (int)((float)(viddef.width - 2 * vr_ix) * 0.0015625f * v);
}

static int HudSY (int v)
{
	int	vr_iy = 0;

	CL_VR_GetHudInset (viddef.width, viddef.height, NULL, &vr_iy);
	return vr_iy + (int)((float)(viddef.height - 2 * vr_iy) * 0.0020833334f * v);
}

static int HudPX (int v, int move)
{
	return HudX (SCR_HudClassic () ? v : v + move);
}

static int HudPY (int v, int move)
{
	return HudY (SCR_HudClassic () ? v : v + move);
}

/*
Kingpin's layout interpreter (second argument is (int)scr_hud->value).
Quake II's command set minus pic/pnum/rnum/anum-as-icon, plus Kingpin's own HUD commands: xm/ym, leader, ds, dmstr, teampic,
teams, tscore, bagcash, client, ctf, picn, picnote, num, hnum, frags, cnum, hire, talk, anum, wanum, stat_string (reused as the
weapon icon + clip count), cstring/string/cstring2/string2, if/endif.  Positions are authored for 640x480 and scaled by
sx = width/640, sy = height/480.  A few coordinates are approximate (marked).
*/
static int	scr_layout_yv_shift = 0;

void SCR_ExecuteLayoutString (char *s, int hud)
{
	static int		hud_skip = 0;
	static cvar_t	*maxclients = 0;
	static int		zero_offsets[6] = {0};
	int		x, y;
	int		value;
	char	*token;
	int		index;
	clientinfo_t	*ci;
	float	sx, sy;
	char	*p;
	int		a, b, c, n, i;
	int		ix, iy, step;
	int		pw, ph, gx, gy;
	float	alpha, fy;
	int		idx;
	int		bits;
	int		yi;				// "yi": how far y moves down after each line of text
	float	picalpha;		// "pica": the alpha of "pic" and "picn" pictures
	int		vr_ix = 0, vr_iy = 0;

	CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix, &vr_iy);
	sx = (float)viddef.width * 0.0015625f;
	sy = (float)viddef.height * 0.0020833334f;

	if (cls.state != ca_active || !cl.refresh_prepped)
		return;

	if (!s[0])
		return;

	if (!maxclients && Com_ServerState ())
		maxclients = Cvar_Get ("maxclients", "0", 0);

	if (cl.frame.playerstate.stats[STAT_HIDE_HUD] && !cl.frame.playerstate.stats[STAT_ENDPIC])
	{
		hud_skip = 8;
		return;
	}
	if (hud_skip)
	{
		hud_skip--;
		return;
	}

	x = 0;
	y = 0;
	yi = 0;
	picalpha = 0.75f;

	if (cl.frame.playerstate.stats[STAT_FORCE_HUD])
		hud = 2;

	while (s)
	{
		token = COM_Parse (&s);
		if (!strcmp(token, "xl"))
		{
			token = COM_Parse (&s);
			x = atoi(token) + vr_ix;
			continue;
		}
		if (!strcmp(token, "xr"))
		{
			token = COM_Parse (&s);
			x = atoi(token) + (viddef.width - vr_ix);
			continue;
		}
		if (!strcmp(token, "xv"))
		{
			token = COM_Parse (&s);
			x = atoi (token) - 160 + viddef.width/2;
			continue;
		}

		if (!strcmp(token, "yt"))
		{
			token = COM_Parse (&s);
			y = atoi(token) + vr_iy;
			continue;
		}
		if (!strcmp(token, "yb"))
		{
			token = COM_Parse (&s);
			y = atoi(token) + (viddef.height - vr_iy);
			continue;
		}
		if (!strcmp(token, "yv"))
		{
			token = COM_Parse (&s);
			y = atoi (token) - 120 + viddef.height/2 + scr_layout_yv_shift;
			continue;
		}
		if (!strcmp (token, "xm"))
		{
			token = COM_Parse (&s);
			x = atoi(token) + viddef.width / 2;
			continue;
		}
		if (!strcmp (token, "ym"))
		{
			// the original game stores this into x (not y); kept as it is
			token = COM_Parse (&s);
			x = atoi (token) + viddef.height / 2;
			continue;
		}
		// Community patch tokens: "yi N" moves y down by N after every "ds", "dmstr" and "dt" line; "pica N" sets the alpha
		// of pictures to N percent; "pic N" draws the picture the stat N (8 to 31) holds; "dt" is "ds" with the text given
		if (!strcmp (token, "yi"))
		{
			token = COM_Parse (&s);
			yi = atoi (token);
			continue;
		}

		if (!strcmp (token, "pica"))
		{
			token = COM_Parse (&s);
			picalpha = atoi (token) * 0.01f;
			if (picalpha < 0.0f)
				picalpha = 0.0f;
			else if (picalpha > 1.0f)
				picalpha = 1.0f;
			continue;
		}

		if (!strcmp (token, "alpha"))
		{
			token = COM_Parse (&s);
			picalpha = (float)atof (token);
			if (picalpha < 0.0f)
				picalpha = 0.0f;
			else if (picalpha > 1.0f)
				picalpha = 1.0f;
			continue;
		}

		if (!strcmp (token, "pic"))
		{
			token = COM_Parse (&s);
			index = atoi (token);
			if (index >= 8 && index < MAX_STATS)
			{
				index = cl.frame.playerstate.stats[index];
				if (index >= 0 && index < CL_MAX_IMAGES () && cl.configstrings[CL_CS_IMAGES () + index][0])
				{
					SCR_AddDirtyPoint (x, y);
					SCR_AddDirtyPoint (x+23, y+23);
					re.DrawPicAlpha (x, y, cl.configstrings[CL_CS_IMAGES () + index], picalpha);
				}
			}
			continue;
		}

		if (!strcmp (token, "dt"))
		{	// text line: colour digits, client index (the name fills 13 columns), then the text
			float		col[3];
			char		name[MAX_QPATH];
			qboolean	is_bot = false;

			token = COM_Parse (&s);
			col[0] = col[1] = col[2] = 0;
			for (i=0 ; i<3 && token[i] ; i++)
				col[i] = (token[i] - '0') * 0.1f;
			token = COM_Parse (&s);
			index = atoi (token);
			strcpy (name, "(unknown)");
			if (index >= 0 && index < CL_MAX_CLIENTS ())
			{
				const char	*skinstr = cl.configstrings[CL_CS_PLAYERSKINS () + index];
				const char	*slash = strchr (skinstr, '\\');
				if (slash)
				{
					n = (int)(slash - skinstr);
					if (n >= (int)sizeof (name))
						n = (int)sizeof (name) - 1;
					memcpy (name, skinstr, (size_t)n);
					name[n] = 0;
				}
			}
			is_bot = CL_KPX_IsBotPlayerName (name);
			{
				int max_chars = (is_bot && CL_KPX_BotIconEnabled ()) ? 12 : 13;
				n = (int)strlen (name);
				if (n > max_chars)
					name[max_chars] = 0;
			}
			token = COM_Parse (&s);
			CL_KPX_DrawScoreText (x, y, name, col, 1.0f, 1.0f, is_bot, false, false);
			CL_KPX_DrawScoreText (x + 130, y, token, col, 1.0f, 1.0f, false, false, false);
			y += yi;
			continue;
		}

		if (!strcmp (token, "leader"))
		{
			float	col[3];
			char	buf[256];

			token = COM_Parse (&s);
			index = atoi (token);
			if (index >= CL_MAX_CLIENTS() || index < 0)
				Com_Error (ERR_DROP, "client >= MAX_CLIENTS");
			ci = &cl.clientinfo[index];
			if (!ci->model[0])
				ci = &cl.baseclientinfo;
			SCR_DrawClientModel (0, 0, ci);
			sprintf (buf, "Current Kingpin");
			col[0] = 0.4f;
			col[1] = 0.4f;
			col[2] = 0.2f;
			DrawStringScoreboard (viddef.width / 4 - (int)(strlen (buf) / 2) * 10, 30, buf, col);
			sprintf (buf, "%s", ci->name);
			col[0] = 1.0f;
			col[1] = 1.0f;
			col[2] = 1.0f;
			{
				qboolean	is_bot = CL_KPX_IsBotPlayerName (buf);
				int			name_w = CL_KPX_MeasureScoreText (buf, 1.0f, is_bot, false, false);
				CL_KPX_DrawScoreText (viddef.width / 4 - name_w / 2, viddef.height - 0x50,
					buf, col, 1.0f, 1.0f, is_bot, false, false);
			}
			continue;
		}

		if (!strcmp (token, "ds"))
		{	// scoreboard line: colour digits, client index, then three numbers
			float		col[3];
			char		name[64];
			char		tmp[64];
			qboolean	is_bot = false;

			token = COM_Parse (&s);
			p = token;
			col[0] = (p[0] - '0') * 0.1f;
			col[1] = (p[1] - '0') * 0.1f;
			col[2] = (p[2] - '0') * 0.1f;
			token = COM_Parse (&s);
			index = atoi (token);
			name[0] = 0;
			if (index != 999)
			{
				if (index >= 0 && index < CL_MAX_CLIENTS ())
				{
					const char *skinstr = cl.configstrings[CL_CS_PLAYERSKINS() + index];
					const char *slash = strchr (skinstr, '\\');
					if (slash)
					{
						n = (int)(slash - skinstr);
						if (n >= (int)sizeof (name))
							n = (int)sizeof (name) - 1;
						memcpy (name, skinstr, (size_t)n);
						name[n] = 0;
					}
					else
						strcpy (name, "(unknown)");
				}
				else
					strcpy (name, "(unknown)");

				is_bot = CL_KPX_IsBotPlayerName (name);
				{
					int max_chars = (is_bot && CL_KPX_BotIconEnabled ()) ? 12 : 13;
					n = (int)strlen (name);
					if (n > max_chars)
						name[max_chars] = 0;
				}
			}
			token = COM_Parse (&s);
			a = atoi (token);
			token = COM_Parse (&s);
			b = atoi (token);
			token = COM_Parse (&s);
			c = atoi (token);
			Com_sprintf (tmp, sizeof(tmp), "%4i %4i %5i", a, b, c);
			if (index != 999)
			{
				CL_KPX_DrawScoreText (x, y, name, col, 1.0f, 1.0f, is_bot, false, false);
				CL_KPX_DrawScoreText (x + 130, y, tmp, col, 1.0f, 1.0f, false, false, false);
			}
			else
			{
				CL_KPX_DrawScoreText (x, y, tmp, col, 1.0f, 1.0f, false, false, false);
			}
			y += yi;
			continue;
		}

		if (!strcmp (token, "dmstr"))
		{	// coloured string
			float	col[3];

			token = COM_Parse (&s);
			p = token;
			col[0] = (p[0] - '1') * 0.1;
			col[1] = (p[1] - '1') * 0.1;
			col[2] = (p[2] - '1') * 0.1;
			token = COM_Parse (&s);
			p = token;
			CL_KPX_MaybeDrawLegacyLastAliveGlow (x, y, p);
			DrawStringScoreboard (x, y, p, col);
			y += yi;
			continue;
		}

		if (!strcmp (token, "teampic"))
		{
			char	buf[256];

			token = COM_Parse (&s);
			n = atoi (token);
			sprintf (buf, "/pics/team%i_icon.tga", n);
			if (n == 1)
				re.DrawStretchPicAlpha (x, y + 20, 256, 512, buf, 0.2f);
			else
				re.DrawStretchPicAlpha (x, y + 20, 256, 256, buf, 0.2f);
		}

		if (!strcmp (token, "teams"))
		{
			int	t1_x, t2_x, score_x;

			if (!SCR_HudClassic ())
			{
				int	pw1 = 29, ph1 = 68, pw2 = 40, ph2 = 40;
				int	max_pw, logo_cx;

				re.DrawGetPicSize (&pw1, &ph1, "/pics/team1_icon.tga");
				re.DrawGetPicSize (&pw2, &ph2, "/pics/team2_icon.tga");
				if (pw1 <= 0) pw1 = 29;
				if (pw2 <= 0) pw2 = 40;
				max_pw = (pw1 > pw2) ? pw1 : pw2;
				/* Shift logos & scores cleanly left with 16px right margin (plus VR safe-area inset),
				 * aligned logo centers, and 8px breathing room between the 5-digit score field (82px) and logos. */
				logo_cx = (viddef.width - vr_ix) - 16 - max_pw / 2;
				t1_x = logo_cx - pw1 / 2;
				t2_x = logo_cx - pw2 / 2;
				score_x = ((viddef.width - vr_ix) - 16 - max_pw) - 8 - 82;
			}
			else
			{
				t1_x = t2_x = (viddef.width - vr_ix) - 0x25;
				score_x = (viddef.width - vr_ix) - 0x75;
			}
			fy = (float)HudY(260);
			fy = fy + (viddef.height - 480) * 0.25;
			re.DrawPicAlpha (t1_x, (int)fy, "/pics/team1_icon.tga", 0.75f);
			value = cl.frame.playerstate.stats[STAT_TEAM1_SCORE];
			n = 0;
			if (cl.frame.playerstate.stats[STAT_TEAM1_FLASH] == 2)
				n = (cl.time / 0xff) & 1;
			else if (cl.frame.playerstate.stats[STAT_TEAM1_FLASH] == 0)
				n = 1;
			if (!(cl.frame.playerstate.stats[STAT_TEAM1_FLASH] == 1 && ((cl.time / 0xff) & 1) == 0))
				SCR_DrawField (score_x, (int)(fy + 36.0f), cl.frame.playerstate.stats[STAT_TEAM1_FLASH] + n, 5, value, 0);
			fy = fy + 68.0f;
			re.DrawPicAlpha (t2_x, (int)fy, "/pics/team2_icon.tga", 0.75f);
			value = cl.frame.playerstate.stats[STAT_TEAM2_SCORE];
			n = 0;
			if (cl.frame.playerstate.stats[STAT_TEAM2_FLASH] == 2)
				n = (cl.time / 0xff) & 1;
			else if (cl.frame.playerstate.stats[STAT_TEAM2_FLASH] == 0)
				n = 1;
			if (!(cl.frame.playerstate.stats[STAT_TEAM2_FLASH] == 1 && ((cl.time / 0xff) & 1) == 0))
				SCR_DrawField (score_x, (int)(fy + 12.0f), cl.frame.playerstate.stats[STAT_TEAM2_FLASH] + n, 5, value, 0);
			continue;
		}

		if (!strcmp (token, "tscore"))
		{
			short	t;
			token = COM_Parse (&s);
			index = atoi (token);
			n = 0;
			t = cl.frame.playerstate.stats[index + 0x1b];
			if (t == 2)
				n = (cl.time / 0xff) & 1;
			else if (t == 0)
				n = 1;
			SCR_DrawField (x, y, t + n, 5, cl.frame.playerstate.stats[index + 0x19], 0);
			continue;
		}

		if (!strcmp (token, "bagcash"))
		{
			int	align_val;

			value = cl.frame.playerstate.stats[STAT_BAGCASH];
			iy = HudPY(32, 24);
			SCR_DrawField (HudPX(570, -14), iy, 1, 4, value, 0);
			align_val = value;
			if (!SCR_HudClassic ())
			{
				int	cash_val = cl.frame.playerstate.stats[STAT_CASH];
				if (cash_val > 9999 || cash_val < 0)
					align_val = 9999;
				else if (cash_val > align_val)
					align_val = cash_val;
			}
			x = 0x21c;
			if (align_val <= 9)
				x = 0x249;
			else if (align_val <= 99)
				x = 0x23a;
			else if (align_val <= 999)
				x = 0x22b;
			SCR_DrawLayoutModel (HudPX(x, -15), iy, cl_mod_money, 32, 32);
			continue;
		}

		if (!strcmp(token, "client"))
		{
			token = COM_Parse (&s);
			x = atoi (token) - 160 + viddef.width/2;
			token = COM_Parse (&s);
			y = atoi (token) - 120 + viddef.height/2;
			SCR_AddDirtyPoint (x, y);
			SCR_AddDirtyPoint (x+159, y+31);
			token = COM_Parse (&s);		// skin / unused
			token = COM_Parse (&s);
			index = atoi (token);
			if (index >= CL_MAX_CLIENTS() || index < 0)
				Com_Error (ERR_DROP, "client >= MAX_CLIENTS");
			ci = &cl.clientinfo[index];
			if (!ci->model[0])
				ci = &cl.baseclientinfo;
			token = COM_Parse (&s);
			a = atoi (token);	// score
			token = COM_Parse (&s);
			b = atoi (token);	// ping
			token = COM_Parse (&s);
			c = atoi (token);	// time
			DrawAltString (x+32, y, ci->name);
			DrawString (x+32, y+8,  "Score: ");
			DrawAltString (x+ 88, y+8,  va("%i", a));
			DrawString (x+32, y+16, va("Ping:  %i", b));
			DrawString (x+32, y+24, va("Time:  %i", c));
			continue;
		}

		if (!strcmp(token, "ctf"))
		{
			char	block[80];

			token = COM_Parse (&s);
			x = atoi (token) - 160 + viddef.width/2;
			token = COM_Parse (&s);
			y = atoi (token) - 120 + viddef.height/2;
			SCR_AddDirtyPoint (x, y);
			SCR_AddDirtyPoint (x+159, y+31);
			token = COM_Parse (&s);
			index = atoi (token);
			if (index >= CL_MAX_CLIENTS() || index < 0)
				Com_Error (ERR_DROP, "client >= MAX_CLIENTS");
			ci = &cl.clientinfo[index];
			token = COM_Parse (&s);
			a = atoi (token);	// score
			token = COM_Parse (&s);
			b = atoi (token);	// ping
			if (b > 999)
				b = 999;

			sprintf(block, "%3d %3d %-12.12s", a, b, ci->name);

			if (index == cl.playernum)
				DrawAltString (x, y, block);
			else
				DrawString (x, y, block);
			continue;
		}

		if (!strcmp(token, "picn"))
		{	// draw a pic from a name
			token = COM_Parse (&s);
			/* Skip legacy 4:3 Crash scope tiles (0a..5l) when our clean resolution-independent scope is active */
			if (CL_KPX_CrashScopeActive () && token[0] >= '0' && token[0] <= '5'
				&& token[1] >= 'a' && token[1] <= 'l' && token[2] == 0)
				continue;
			SCR_AddDirtyPoint (x, y);
			SCR_AddDirtyPoint (x+23, y+23);
			re.DrawPicAlpha (x, y, token, picalpha);
			continue;
		}

		if (!strcmp (token, "picnote"))
		{
			x = -0x78 - (-HudX(325));
			y = -0xa0 - (-HudY(300));
			re.DrawPicAlpha (x, y, "/pics/note.tga", 0.5f);
			token = COM_Parse (&s);
			SCR_DrawStringLines (token, x + 0x10, y + 0x1b, 0, 0x80);
			token = COM_Parse256 (&s);
			SCR_DrawStringLines (token, x + 0x10, y + 0x4b, 0, 0x80);
			continue;
		}

		if (!strcmp(token, "num"))
		{	// draw a number
			token = COM_Parse (&s);
			a = atoi (token);
			token = COM_Parse (&s);
			value = cl.frame.playerstate.stats[atoi (token)];
			SCR_DrawField (x, y, 0, a, value, 0);
			continue;
		}

		if (!strcmp(token, "hnum"))
		{	// health number
			int		offs[6] = {0, 0, 0, 3, 0, 6};

			value = cl.frame.playerstate.stats[STAT_ENDPIC];
			if (value == 100)
			{
				re.DrawStretchPicAlpha (0, 0, viddef.width, viddef.height, "/pics/end.tga", 0.0f);
				return;
			}
			if (value)
			{
				re.DrawStretchPicAlpha (0, 0, viddef.width, viddef.height, "/pics/end.tga", value * 0.1);
				return;
			}
			int		pw = 0, ph = 0, ax;

			re.DrawGetPicSize (&pw, &ph, "/pics/armor.tga");
			if (pw > 64)
			{
				ax = vr_ix + 3;
				gx = HudPX(20, 10) + (pw - 64) + 3;
				gy = HudY(384);
				if (ph > 0 && gy + ph > viddef.height - vr_iy)
					gy = (viddef.height - vr_iy) - ph;
				ix = gx + pw - 7;
				iy = (ph > 85) ? (gy + (ph * 37) / 100) : HudPY(448, -28);
			}
			else
			{
				ax = vr_ix + (SCR_HudClassic () ? (int)sx : 1);
				gx = HudPX(20, 10);		// patch: armour figure 10 right
				gy = HudY(384);
				ix = HudPX(63, 27);		// patch: health number 27 right, 28 up
				iy = HudPY(448, -28);
			}

			value = cl.frame.playerstate.stats[STAT_HEALTH];
			if (value > 25)
				SCR_DrawField (ix, iy, 0, 3, value, offs);	// green
			else if ((cl.time / 0xff) & 1)
				SCR_DrawField (ix, iy, 2, 3, value, offs);
			else
				SCR_DrawField (ix, iy, 3, 3, value, offs);

			value = cl.frame.playerstate.stats[STAT_ARMOR3];
			re.DrawPicAlpha (gx, gy, "/pics/armor.tga", 0.75f);
			if (value > 0x400)
			{
				re.DrawPicAlpha (gx, gy, "/pics/armor_hv_l.tga", 0.75f);
				value -= 0x400;
			}
			else if (value)
				re.DrawPicAlpha (gx, gy, "/pics/armor_lt_l.tga", 0.75f);
			if (value >= 0x4b)
				re.DrawPicAlpha (gx, gy, "/pics/armor_lg.tga", 1.0f);
			else if (value >= 0x32)
				re.DrawPicAlpha (gx, gy, "/pics/armor_ly.tga", 1.0f);
			else if (value >= 0x19)
				re.DrawPicAlpha (gx, gy, "/pics/armor_lr.tga", 1.0f);
			else if (value)
			{
				if ((cl.time / 0xff) & 1)
					re.DrawPicAlpha (gx, gy, "/pics/armor_lr2.tga", 1.0f);
				else
					re.DrawPicAlpha (gx, gy, "/pics/armor_lr.tga", 1.0f);
			}
			SCR_DrawFieldScaled (ax, gy + 0x37, 0, 3, value, 0.5f);
			value = SCR_DrawArmorBar (gx, gy, cl.frame.playerstate.stats[STAT_ARMOR2], "/pics/armor_lt_b.tga", "/pics/armor_hv_b.tga",
				"/pics/armor_bg.tga", "/pics/armor_by.tga", "/pics/armor_br.tga", "/pics/armor_br2.tga", 1.0f);
			SCR_DrawFieldScaled (ax, gy + 0x23, 0, 3, value, 0.5f);
			value = SCR_DrawArmorBar (gx, gy, cl.frame.playerstate.stats[STAT_ARMOR1], "/pics/armor_lt_h.tga", "/pics/armor_hv_h.tga",
				"/pics/armor_hg.tga", "/pics/armor_hy.tga", "/pics/armor_hr.tga", "/pics/armor_hr2.tga", 1.0f);
			x = ax;
			y = gy + 15;
			SCR_DrawFieldScaled (x, y, 0, 3, value, 0.5f);
			continue;
		}

		if (!strcmp (token, "frags"))
		{
			int		offs[8] = {0, 0, 0, 3, 0, 6, 0, 9};

			value = cl.frame.playerstate.stats[STAT_CASH];		// patch move as the cash of cnum (assumed: not seen in deathmatch)
			if (value >= 0)
				SCR_DrawField (HudPX(570, -14), HudPY(6, 8), 1, 4, value, offs);
			else if ((cl.time / 0xff) & 1)
				SCR_DrawField (HudPX(570, -14), HudPY(6, 8), 2, 4, value, offs);
			else
				SCR_DrawField (HudPX(570, -14), HudPY(6, 8), 3, 4, value, offs);
		}

		if (!strcmp (token, "cnum") && hud >= 2)
		{	// cash, notepad and inventory icons
			int		offs[8];

			step = HudY(35);
			offs[0] = 0; offs[1] = 0; offs[2] = 0; offs[3] = 3; offs[4] = 0; offs[5] = 6; offs[6] = 0; offs[7] = 9;

			if (cl.frame.playerstate.stats[0xb])
				re.DrawPicAlpha ((HudSX(630) - 40), HudSY(375), "/pics/h_notepad3.tga",	// patch: stays at kingpin.exe's stretched place, like the face
					cl.frame.playerstate.stats[0xb] * 0.0025);
			value = cl.frame.playerstate.stats[STAT_CASH];
			if (value <= 9999 && value >= 0)
			{
				int	align_val = value;
				if (!SCR_HudClassic () && strstr (cl.configstrings[CS_STATUSBAR], "bagcash"))
				{
					int	bag_val = cl.frame.playerstate.stats[STAT_BAGCASH];
					if (bag_val > align_val)
						align_val = bag_val;
				}
				SCR_DrawField (HudPX(570, -14), HudPY(6, 8), 1, 4, value, offs);		// patch: cash 14 left, 8 down
				x = 0x21c;
				if (align_val <= 9)
					x = 0x249;
				else if (align_val <= 99)
					x = 0x23a;
				else if (align_val <= 999)
					x = 0x22b;
				re.DrawPicAlpha (HudPX(x, -15), HudPY(3, 7), "/pics/h_money.tga", 0.25f);	// patch: 15 left, 7 down (seen with 3 digits)
			}
			else
			{
				// cash overflow: money pic with two flickering flames (flame y approximate)
				re.DrawPicAlpha (HudPX(540, -15), HudPY(3, 7), "/pics/h_money.tga", 1.0f);	// patch move derived from the cash pic
				for (i = 0; i < 2; i++)
				{
					int		jx, jy;

					jy = (Q_rand () & 15) - 64;
					jx = (Q_rand () & 7) - 4;
					if (SCR_HudClassic ())		// kingpin.exe scales the jitter, not the position
						re.DrawPicAlpha ((int)(jx * sx + 625.0f), (int)(jy * sy), "/sprites/fire.tga", 0.5f);
					else
						re.DrawPicAlpha (jx + HudPX(625, -15), jy, "/sprites/fire.tga", 0.5f);
				}
			}
			bits = cl.frame.playerstate.stats[STAT_HUD_INV];
			x = HudX(600);
			y = HudY(10);
			if (bits & 1)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_bat.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_bat.tga", 0.75f);
			}
			if (bits & 2)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_coil.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_coil.tga", 0.75f);
			}
			if (bits & 4)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_watch.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_watch.tga", 0.75f);
			}
			if (bits & 8)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_safedocs.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_safedocs.tga", 0.75f);
			}
			if (bits & 0x10)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_fuse.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_fuse.tga", 0.75f);
			}
			if (bits & 0x20)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_valve.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_valve.tga", 0.75f);
			}
			if (bits & 0x40)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_lizzyhead.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_lizzyhead.tga", 0.75f);
			}
			if (bits & 0x80)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_bottle.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_bottle.tga", 0.75f);
			}
			if (bits & 0x100)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_oilcan.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_oilcan.tga", 0.75f);
			}
			if (bits & 0x200)
			{
				y += step;
				re.DrawGetPicSize (&pw, &ph, "/pics/h_ticket.tga");
				re.DrawStretchPicAlpha (x, y, (int)(pw * 0.6), (int)(ph * 0.6), "/pics/h_ticket.tga", 0.75f);
			}
			continue;
		}

		if (!strcmp (token, "hire") && hudguys->value)
		{	// the two "hired guys" health pictures with their status overlays
			int		ix, iy;

			value = cl.frame.playerstate.stats[STAT_HUD_HIRE1];
			if (value)
			{
				if (value == 100)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man100.tga", 0.8f);
				}
				else if (value >= 90)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man90.tga", 0.8f);
				}
				else if (value >= 80)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man80.tga", 0.8f);
				}
				else if (value >= 70)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man70.tga", 0.8f);
				}
				else if (value >= 60)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man60.tga", 0.8f);
				}
				else if (value >= 50)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man50.tga", 0.8f);
				}
				else if (value >= 40)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man40.tga", 0.8f);
				}
				else if (value >= 30)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man30.tga", 0.8f);
				}
				else if (value >= 20)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man20.tga", 0.8f);
				}
				else if (value >= 10)
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man10.tga", 0.8f);
				}
				else
				{
					iy = HudY(417);
					ix = HudX(482);
					re.DrawPicAlpha (ix, iy, "/pics/h_man00.tga", 0.8f);
				}
				switch (cl.frame.playerstate.stats[STAT_HUD_HIRE1_CMD])
				{
				case 1:
					re.DrawPicAlpha (ix, iy, "/pics/h_man_at.tga", 0.8f);
					break;
				case 2:
					re.DrawPicAlpha (ix, iy, "/pics/h_man_hold.tga", 0.8f);
					break;
				case 3:
					if ((cl.frame.servertime / 100) & 2)
						re.DrawPicAlpha (ix, iy, "/pics/h_man_at.tga", 0.8f);
					break;
				}
			}
			x = 0x202;
			y = 0x1a1;
			value = cl.frame.playerstate.stats[STAT_HUD_HIRE2];
			if (value)
			{
				if (value == 100)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man100.tga", 0.8f);
				}
				else if (value >= 90)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man90.tga", 0.8f);
				}
				else if (value >= 80)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man80.tga", 0.8f);
				}
				else if (value >= 70)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man70.tga", 0.8f);
				}
				else if (value >= 60)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man60.tga", 0.8f);
				}
				else if (value >= 50)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man50.tga", 0.8f);
				}
				else if (value >= 40)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man40.tga", 0.8f);
				}
				else if (value >= 30)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man30.tga", 0.8f);
				}
				else if (value >= 20)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man20.tga", 0.8f);
				}
				else if (value >= 10)
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man10.tga", 0.8f);
				}
				else
				{
					iy = HudY(417);
					ix = HudX(514);
					re.DrawPicAlpha (ix, iy, "/pics/h_man00.tga", 0.8f);
				}
				switch (cl.frame.playerstate.stats[STAT_HUD_HIRE2_CMD])
				{
				case 1:
					re.DrawPicAlpha (ix, iy, "/pics/h_man_at.tga", 0.8f);
					break;
				case 2:
					re.DrawPicAlpha (ix, iy, "/pics/h_man_hold.tga", 0.8f);
					break;
				case 3:
					if ((cl.frame.servertime / 100) & 2)
						re.DrawPicAlpha (ix, iy, "/pics/h_man_at.tga", 0.8f);
					break;
				}
			}
		}

		if (!strcmp (token, "talk") && hudtalk->value && (!Com_ServerState () || (int)maxclients->value == 1))
		{	// talking heads (single player conversations)
			value = cl.frame.playerstate.stats[STAT_HUD_ENEMY_TALK];
			if (value)
				alpha = (cl.frame.playerstate.stats[STAT_HUD_ENEMY_TALK_TIME] * 0.00392156862745098) * 0.6;
			idx = ((cl.frame.servertime / 100) >> 1) % 6 + 1;	// servertime / 100: the 10 Hz frame count, at any update rate
			switch (value)
			{
			case 1:
				if (idx == 1)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_pos.tga", alpha);
				else if (idx == 2)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_pos1.tga", alpha);
				else if (idx == 3)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_pos2.tga", alpha);
				else if (idx == 4)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_pos3.tga", alpha);
				else if (idx == 5)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_pos2.tga", alpha);
				else
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_pos1.tga", alpha);
				break;
			case 2:
				if (idx == 1)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_negx.tga", alpha);
				else if (idx == 2)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_negx1.tga", alpha);
				else if (idx == 3)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_negx2.tga", alpha);
				else if (idx == 4)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_negx3.tga", alpha);
				else if (idx == 5)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_negx2.tga", alpha);
				else
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_negx1.tga", alpha);
				break;
			case 3:
				if (idx == 1)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_neg.tga", alpha);
				else if (idx == 2)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_neg1.tga", alpha);
				else if (idx == 3)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_neg2.tga", alpha);
				else if (idx == 4)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_neg3.tga", alpha);
				else if (idx == 5)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_neg2.tga", alpha);
				else
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_neg1.tga", alpha);
				break;
			case 4:
				if (idx == 1)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_posq.tga", alpha);
				else if (idx == 2)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_posq1.tga", alpha);
				else if (idx == 3)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_posq2.tga", alpha);
				else if (idx == 4)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_posq3.tga", alpha);
				else if (idx == 5)
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_posq2.tga", alpha);
				else
					re.DrawPicAlpha (HudSX(168), HudSY(438), "/pics/head_posq1.tga", alpha);
				break;
			}

			value = cl.frame.playerstate.stats[STAT_HUD_SELF_TALK];
			if (value)
				alpha = cl.frame.playerstate.stats[STAT_HUD_SELF_TALK_TIME] * 0.00392156862745098;
			x = 0x76;
			y = 0x1b6;
			switch (value)
			{
			case 1:
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/pos.tga", alpha);
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/head.tga", alpha * 0.5f);
				break;
			case 5:
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/neutral.tga", alpha);
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/head.tga", alpha * 0.5f);
				break;
			case 8:
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/pos.tga", alpha);
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/head.tga", alpha * 0.5f);
				break;
			case 3:
			case 7:
				re.DrawPicAlpha (HudX(118), HudY(436), "/pics/neg.tga", alpha);
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/head.tga", alpha * 0.5f);
				break;
			case 9:
				re.DrawPicAlpha (HudX(118), HudY(438), "/pics/head.tga", alpha * 0.5f);
				break;
			}
		}

		if (!strcmp(token, "anum"))
		{	// ammo count and its icon
			int		offs[6] = {0, 0, 0, -3, 0, -6};
			int		w, h;
			value = cl.frame.playerstate.stats[STAT_AMMO];
			if (value <= 5 && value < 0)	// the original game tests both
				continue;
			x = HudPX(562, -22);		// patch: ammo 22 left, 13 up
			y = HudPY(453, -13);
			if (value > 5)
				SCR_DrawField (x, y, 0, 3, value, offs);	// green
			else if ((cl.time / 0xff) & 1)
				SCR_DrawField (x, y, 2, 3, value, offs);
			else
				SCR_DrawField (x, y, 3, 3, value, offs);
			token = COM_Parse (&s);
			index = cl.frame.playerstate.stats[atoi (token)];
			if (index >= CL_MAX_IMAGES())
				Com_Error (ERR_DROP, "Pic >= MAX_IMAGES");
			if (cl.configstrings[CL_CS_IMAGES()+index][0])
			{
				re.DrawGetPicSize (&w, &h, cl.configstrings[CL_CS_IMAGES()+index]);		// patch: ammo icon 11 left, 8 up
				re.DrawStretchPicAlpha (HudPX(606, -11), HudPY(438, -8), (int)(w * 0.75), (int)(h * 0.75), cl.configstrings[CL_CS_IMAGES()+index], 0.75f);
			}
			continue;
		}

		if (!strcmp(token, "wanum"))
		{	// weapon clip count
			int		offs[4] = {0, 0, 0, -3};
			value = cl.frame.playerstate.stats[STAT_CLIP];
			if (value <= 5 && value < 0)	// the original game tests both
				continue;
			if (value > 1)
			{
				SCR_DrawField (HudPX(598, -10), HudPY(414, -19), 0, 2, value, offs);		// patch: clip count 10 left, 19 up
			continue;
			}
			else if ((cl.time / 0xff) & 1)
			{
				SCR_DrawField (HudPX(598, -10), HudPY(414, -19), 2, 2, value, offs);
				continue;
			}
			else
			{
				SCR_DrawField (HudPX(598, -10), HudPY(414, -19), 3, 2, value, offs);
				continue;
			}
		}


		if (!strcmp(token, "stat_string"))
		{	// the original game reuses it for the weapon icon (+ clip fade) and the stat 0 number
			int		w, h, str_index;
			token = COM_Parse (&s);
			index = atoi(token);
			if (index < 0 || index >= CL_MAX_CONFIGSTRINGS())
				Com_Error (ERR_DROP, "Bad stat_string index");
			str_index = cl.frame.playerstate.stats[index];
			if (str_index < 0 || str_index >= CL_MAX_CONFIGSTRINGS())
				Com_Error (ERR_DROP, "Bad stat_string index");
			token = COM_Parse (&s);
			index = cl.frame.playerstate.stats[atoi (token)];
			if (index >= CL_MAX_IMAGES())
				Com_Error (ERR_DROP, "Pic >= MAX_IMAGES");
			{
				const char *pic_name = (index > 0) ? cl.configstrings[CL_CS_IMAGES()+index] : "";
				const char *item_name = (str_index > 0) ? cl.configstrings[str_index] : "";
				w = h = -1;
				if (pic_name[0])
					re.DrawGetPicSize (&w, &h, (char *)pic_name);
				alpha = cl.frame.playerstate.stats[0x11] * 0.00392156862745098;
				value = cl.frame.playerstate.stats[STAT_CASH_PICKUP];
				if (w <= 0 || h <= 0)
				{
					/* Built-in fallback icon for Pipe ("h_pipe" has no TGA in stock Pak0.pak and
					 * kpded2 SV_ImageIndex returns 0 for non-"/pics/" names, so match STAT_PICKUP_STRING too). */
					if ((pic_name[0] && (Q_stricmp (pic_name, "h_pipe") == 0 || strstr (pic_name, "pipe")))
						|| (item_name[0] && Q_stricmp (item_name, "Pipe") == 0))
					{
						int bw = 72, bh = 30;
						ix = SCR_HudClassic () ? HudX(302) : ((viddef.width - bw) / 2);
						iy = HudY(438);
						if (!SCR_HudClassic () && iy > viddef.height - bh)
							iy = viddef.height - bh;
						if (re.DrawQuadRGBA)
						{
							/* Angled threaded iron lead pipe matching Kingpin's h_cbar/h_pistol silhouette */
							float x0 = (float)ix + 6.0f,  y0 = (float)iy + 8.0f;
							float x1 = (float)ix + 66.0f, y1 = (float)iy + 23.0f;
							float dx = x1 - x0, dy = y1 - y0;
							float inv = 1.0f / sqrtf (dx * dx + dy * dy);
							float ux = dx * inv, uy = dy * inv;
							float nx = -dy * inv, ny = dx * inv;
							float xy_rim[8] = {
								x0 - nx * 4.8f, y0 - ny * 4.8f,
								x1 - nx * 4.8f, y1 - ny * 4.8f,
								x1 + nx * 4.8f, y1 + ny * 4.8f,
								x0 + nx * 4.8f, y0 + ny * 4.8f
							};
							float rgba_rim[16] = {
								0.06f, 0.06f, 0.07f, 0.85f * alpha,
								0.06f, 0.06f, 0.07f, 0.85f * alpha,
								0.06f, 0.06f, 0.07f, 0.85f * alpha,
								0.06f, 0.06f, 0.07f, 0.85f * alpha
							};
							float xy_body[8] = {
								x0 - nx * 3.4f, y0 - ny * 3.4f,
								x1 - nx * 3.4f, y1 - ny * 3.4f,
								x1 + nx * 3.4f, y1 + ny * 3.4f,
								x0 + nx * 3.4f, y0 + ny * 3.4f
							};
							float rgba_body[16] = {
								0.84f, 0.85f, 0.86f, alpha,
								0.76f, 0.77f, 0.78f, alpha,
								0.28f, 0.29f, 0.30f, alpha,
								0.34f, 0.35f, 0.36f, alpha
							};
							/* Threaded end collar at top-left tip */
							float tx0 = x0, ty0 = y0;
							float tx1 = x0 + ux * 8.0f, ty1 = y0 + uy * 8.0f;
							float xy_thr[8] = {
								tx0 - nx * 3.6f, ty0 - ny * 3.6f,
								tx1 - nx * 3.6f, ty1 - ny * 3.6f,
								tx1 + nx * 3.6f, ty1 + ny * 3.6f,
								tx0 + nx * 3.6f, ty0 + ny * 3.6f
							};
							float rgba_thr[16] = {
								0.55f, 0.56f, 0.57f, alpha,
								0.48f, 0.49f, 0.50f, alpha,
								0.18f, 0.19f, 0.20f, alpha,
								0.22f, 0.23f, 0.24f, alpha
							};
							re.DrawQuadRGBA (xy_rim, rgba_rim);
							re.DrawQuadRGBA (xy_body, rgba_body);
							re.DrawQuadRGBA (xy_thr, rgba_thr);
						}
					}
					continue;
				}
				if (SCR_HudClassic ())
				{
					re.DrawStretchPicAlpha (HudX(302), HudY(438), (int)(w * 0.8), (int)(h * 0.8), (char *)pic_name, alpha);
					if (value)
						SCR_DrawFieldAlpha (HudX(335), HudY(445), 1, 3, value, zero_offsets, 0.75f * alpha);
					continue;
				}

				// at its own size, centred, 20 pixels to the right when the cash pickup number goes with it
				ix = (viddef.width - w) / 2;
				if (value)
					ix += 20;
				iy = HudY(438);
				if (iy > viddef.height - h)
					iy = viddef.height - h;
				re.DrawPicAlpha (ix, iy, (char *)pic_name, alpha);
				if (value)
					SCR_DrawFieldAlpha (ix - 52, iy + (h - 20) / 2, 1, 3, value, zero_offsets, alpha);
			}
			continue;
		}

		if (!strcmp(token, "cstring"))
		{
			token = COM_Parse (&s);
			DrawHUDString (token, x, y, 320, 0);
			continue;
		}

		if (!strcmp(token, "string"))
		{
			token = COM_Parse (&s);
			DrawString (x, y, token);
			continue;
		}

		if (!strcmp(token, "cstring2"))
		{
			token = COM_Parse (&s);
			DrawHUDString (token, x, y, 320,0x80);
			continue;
		}

		if (!strcmp(token, "string2"))
		{
			token = COM_Parse (&s);
			DrawAltString (x, y, token);
			continue;
		}

		if (!strcmp(token, "if"))
		{	// draw a string if the stat is non-zero; otherwise skip to endif
			token = COM_Parse (&s);
			if (!cl.frame.playerstate.stats[atoi(token)])
			{	// skip to endif
				while (s && strcmp(token, "endif") )
				{
					token = COM_Parse (&s);
				}
			}

			continue;
		}


	}
}


/*
================
SCR_DrawStats

The status bar is a small layout program that
is based on the stats array
================
*/
/* Q2 SCR_DrawStats; Kingpin passes the status bar layout and scr_hud */
void SCR_DrawStats (void)
{
	if (scr_hud->value)
	{
		SCR_HudBegin ();
		SCR_ExecuteLayoutString (cl.configstrings[CS_STATUSBAR], (int)scr_hud->value);
		SCR_HudEnd ();
	}
}

/*
==============
SCR_DrawFPS

showfps 1 (the community patch's name; was cl_showfps): "FPS: n | m", the frames over the last second and the longest frame in it in ms, centred near
the bottom of the screen in characters a 96th of its height tall (at least 8 pixels), the words alternating in two colours.
A demo that does not play at its normal speed shows the speed, the time into the demo and how much of the file has played instead (also with showfps 0),
in the same characters.
==============
*/
static void SCR_DrawFPSText (const char *text)
{
	static const float	colors[2][3] = {{0.7f, 0.7f, 0.55f}, {0.9f, 0.9f, 0.7f}};
	int		size = viddef.height / 96;
	int		x, y, c = 0;
	const char	*s;

	if (size < 8)
		size = 8;
	{
		int vr_iy = 0;
		CL_VR_GetHudInset (viddef.width, viddef.height, NULL, &vr_iy);
		x = (viddef.width - (int)strlen (text) * size) / 2;
		y = (int)(viddef.height - vr_iy - size * 1.7f);
	}
	for (s = text ; *s ; s++, x += size)
	{
		if (*s == ' ')
			c ^= 1;
		re.DrawCharScoreboard (x, y, (unsigned char)*s, colors[c], size / 11.0f, 1.0f);
	}
}

static void SCR_DrawFPS (void)
{
	static cvar_t	*cl_showfps;
	static double	t0, last;
	static int		frames;
	static float	maxms;
	static char		text[64];
	char			speed[64];
	double			now;
	int				seconds;

	if (!cl_showfps)
		cl_showfps = Cvar_Get ("showfps", "0", CVAR_ARCHIVE);	// community-patch name (was cl_showfps)
	if (SV_DemoSpeed () != 1)
	{
		seconds = SV_DemoFrames () * SV_DemoFrameMsec () / 1000;
		Com_sprintf (speed, sizeof(speed), "SPEED: %gx | %d:%02d | %d%%", SV_DemoSpeed (), seconds / 60, seconds % 60, SV_DemoPercent ());
		SCR_DrawFPSText (speed);
		t0 = 0;
		return;
	}
	if (!cl_showfps->value)
	{
		t0 = 0;
		return;
	}

	now = Sys_MicroSeconds ();
	if (!t0)
	{
		t0 = last = now;
		frames = 0;
		maxms = 0;
		text[0] = 0;
	}
	frames++;
	if ((now - last) / 1000 > maxms)
		maxms = (float)((now - last) / 1000);
	last = now;
	if (now - t0 >= 1000000.0)
	{
		Com_sprintf (text, sizeof(text), "FPS: %d | %d", (int)(frames * 1000000.0 / (now - t0) + 0.5), (int)maxms);
		t0 = now;
		frames = 0;
		maxms = 0;
	}
	if (text[0])
		SCR_DrawFPSText (text);
}

/* Prescan an intermission layout string to find the topmost `yv` coordinate (in active
 * virtual HUD space) while skipping opcode arguments cleanly so string literals can't match. */
static int SCR_LayoutMinYV (const char *layout)
{
	char	*s = (char *)layout;
	char	*token;
	int		min_y = 0x7fffffff;

	if (!s || !s[0])
		return min_y;

	while (s)
	{
		int	skip = 0;
		token = COM_Parse (&s);
		if (!token[0])
			break;
		if (!strcmp (token, "yv"))
		{
			int	yy;
			token = COM_Parse (&s);
			yy = atoi (token) - 120 + viddef.height / 2;
			if (yy < min_y)
				min_y = yy;
			continue;
		}
		if (!strcmp (token, "xl") || !strcmp (token, "xr") || !strcmp (token, "xv")
			|| !strcmp (token, "yt") || !strcmp (token, "yb")
			|| !strcmp (token, "xm") || !strcmp (token, "ym") || !strcmp (token, "yi")
			|| !strcmp (token, "pica") || !strcmp (token, "alpha")
			|| !strcmp (token, "leader") || !strcmp (token, "teampic") || !strcmp (token, "tscore")
			|| !strcmp (token, "picn") || !strcmp (token, "anum")
			|| !strcmp (token, "cstring") || !strcmp (token, "string")
			|| !strcmp (token, "cstring2") || !strcmp (token, "string2")
			|| !strcmp (token, "if"))
			skip = 1;
		else if (!strcmp (token, "dmstr") || !strcmp (token, "num") || !strcmp (token, "stat_string"))
			skip = 2;
		else if (!strcmp (token, "picnote"))
		{
			COM_Parse (&s);
			COM_Parse256 (&s);
			continue;
		}
		else if (!strcmp (token, "dt"))
			skip = 3;
		else if (!strcmp (token, "ds") || !strcmp (token, "ctf"))
			skip = 5;
		else if (!strcmp (token, "client"))
			skip = 7;

		while (skip-- > 0 && s)
			COM_Parse (&s);
	}
	return min_y;
}

void SCR_DrawLayout (void)
{
	int	banner_bot_px;

	if (!cl.frame.playerstate.stats[STAT_LAYOUTS])
		return;
	banner_bot_px = CL_KPX_BagmanBannerBottomPx ();
	SCR_HudBegin ();
	scr_layout_yv_shift = 0;
	if (banner_bot_px > 0)
	{
		float	s = SCR_Active2DScale ();
		int		banner_bot_v = (s > 1.0f) ? (int)ceilf ((float)banner_bot_px / s) : banner_bot_px;
		int		min_yv = SCR_LayoutMinYV (cl.layout);

		if (min_yv < 0x7fffffff && min_yv < banner_bot_v)
		{
			int	shift = banner_bot_v - min_yv;
			if (shift > viddef.height / 2)
				shift = viddef.height / 2;
			scr_layout_yv_shift = shift;
		}
	}
	SCR_ExecuteLayoutString (cl.layout, (int)scr_hud->value);
	scr_layout_yv_shift = 0;
	SCR_HudEnd ();
}

/*
==================
SCR_DrawCrosshairName

Kingpin addition: finds the player entity nearest the crosshair
(within 2048 units, in the view cone, not hidden behind a wall) and prints its
name as "( name )" at the bottom centre, in red for an enemy, green for a team
mate (team compared by the skin string), grey when teams are not in use.
==================
*/
void SCR_DrawCrosshairName (void)
{
	static cvar_t	*crosshairnames;
	char		buf[128];
	trace_t		tr;
	vec3_t		fwd;
	vec3_t		dir;
	entity_state_t	*ent;
	entity_state_t	*best_ent = NULL;
	double		d;
	float		dist;
	float		best_dist;
	float		dot;
	int			best;
	int			i;
	char		*p, *mine, *other;

	// crosshairnames (MH Community Patch v12 semantics): 0 = off, 1 = bottom, 2 = below (default), 3 = above
	if (!crosshairnames)
		crosshairnames = Cvar_Get ("crosshairnames", "2", CVAR_ARCHIVE);
	if ((int)crosshairnames->value <= 0)
		return;

	if (CL_VR_UsesWorldCrosshair ())
	{
		vec3_t ch_aim_ang;
		if (CL_VR_GetAimPose (NULL, ch_aim_ang))
			AngleVectors (ch_aim_ang, fwd, NULL, NULL);
		else
			VectorCopy (cl.v_forward, fwd);
	}
	else
	{
		fwd[0] = cl.v_forward[0];
		fwd[1] = cl.v_forward[1];
		fwd[2] = cl.v_forward[2];
	}
	best = -1;
	best_dist = 2048;

	if (!cl.configstrings)
		return;

	for (i = 0; i < cl.frame.num_entities; i++)
	{
		float fog_d = (float)atof (cl.configstrings[CS_DENSITY]);
		ent = &cl_parse_entities[(cl.frame.parse_entities + i) & cl_parse_entities_mask];

		if (ent->number < 1 || ent->number > CL_MAX_CLIENTS() || !ent->solid)
			continue;
		if (ent->number == cl.playernum + 1)
			continue;
		if (!cl.configstrings[CL_CS_PLAYERSKINS() + ent->number - 1][0])
			continue;

		VectorSubtract (ent->origin, cl.refdef.vieworg, dir);
		dist = VectorNormalize (dir);
		if (dist > best_dist)
			continue;
		if (fog_d > 0.0f && exp (-fog_d * dist) < 0.05)
			continue;

		if (dist > 512.0)
			d = 512.0;
		else
			d = dist;
		dot = DotProduct (dir, fwd);
		if (!(dot > d * 0.0001171875 + 0.9))
			continue;

		{
			extern int pm_trace_clip_ents;
			extern trace_t CL_PMTraceMask (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int mask);
			vec3_t start;
			int k;

			VectorCopy (cl.refdef.vieworg, start);
			pm_trace_clip_ents = 1;
			for (k = 0; k < 8; k++)
			{
				tr = CL_PMTrace (start, vec3_origin, vec3_origin, ent->origin);
				if (tr.fraction < 1.0f && (tr.contents & (CONTENTS_ALPHA | CONTENTS_WINDOW)) && tr.fraction > 0.001f)
				{
					VectorMA (tr.endpos, 2.0f, dir, start);
					if (VectorDistance (start, cl.refdef.vieworg) >= dist)
					{
						tr.fraction = 1.0f;
						break;
					}
					continue;
				}
				break;
			}
			if (tr.fraction * dist < dist - 20.0f)
				continue;
		}

		best_dist = dist;
		best = ent->number;
		best_ent = ent;
	}

	if (best <= 0)
		return;

	{
		const char	*skin = cl.configstrings[CL_CS_PLAYERSKINS() + best - 1];
		const char	*slash = strchr (skin, '\\');
		int			nlen;

		if (!slash)
			return;
		nlen = (int)(slash - skin);
		if (nlen >= (int)sizeof (buf))
			nlen = (int)sizeof (buf) - 1;
		memcpy (buf, skin, (size_t)nlen);
		buf[nlen] = 0;
	}

	if (!strstr (cl.configstrings[CS_STATUSBAR], "teams "))
	{
		dir[0] = 0.5f; dir[1] = 0.5f; dir[2] = 0.5f;
	}
	else
	{
		int			my_team = 0;
		int			other_team = 0;
		int			best_rf2 = best_ent ? (best_ent->renderfx2 & (RF2_TEAM1 | RF2_TEAM2)) : 0;
		const char	*my_cs = (cl.playernum >= 0 && cl.playernum < CL_MAX_CLIENTS())
			? cl.configstrings[CL_CS_PLAYERSKINS() + cl.playernum]
			: NULL;
		const char	*other_cs = cl.configstrings[CL_CS_PLAYERSKINS() + best - 1];

		if (best_rf2 == RF2_TEAM1)
			other_team = 1;
		else if (best_rf2 == RF2_TEAM2)
			other_team = 2;
		else
			other_team = CL_KPX_TeamFromSkinString (other_cs);

		if (cl_entities && cl.playernum >= 0 && (cl.playernum + 1) < CL_MAX_EDICTS()
			&& cl_entities[cl.playernum + 1].serverframe == cl.frame.serverframe)
		{
			int my_rf2 = cl_entities[cl.playernum + 1].current.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
			if (my_rf2 == RF2_TEAM1)
				my_team = 1;
			else if (my_rf2 == RF2_TEAM2)
				my_team = 2;
		}
		if (!my_team)
			my_team = CL_KPX_LocalPlayerTeam (false);
		if (!my_team && my_cs)
			my_team = CL_KPX_TeamFromSkinString (my_cs);

		if (my_team && other_team)
		{
			if (other_team != my_team)
			{
				dir[0] = 0.8f;
				dir[1] = 0.3f;
			}
			else
			{
				dir[0] = 0.3f;
				dir[1] = 0.8f;
			}
			dir[2] = 0.3f;
		}
		else
		{
			p = my_cs ? strstr (my_cs, "\\") : NULL;
			mine = p ? strstr (p + 1, "/") : NULL;
			if (!mine || strlen (mine) <= 10)
			{
				dir[0] = 0.5f; dir[1] = 0.5f; dir[2] = 0.5f;
			}
			else
			{
				p = strstr (other_cs, "\\");
				other = p ? strstr (p + 1, "/") : NULL;
				if (!other || strlen (other) <= 10)
				{
					dir[0] = 0.5f; dir[1] = 0.5f; dir[2] = 0.5f;
				}
				else
				{
					if (other[10] != mine[10])
					{
						dir[0] = 0.8f;
						dir[1] = 0.3f;
					}
					else
					{
						dir[0] = 0.3f;
						dir[1] = 0.8f;
					}
					dir[2] = 0.3f;
				}
			}
		}
	}

	// crosshairnames (MH Community Patch v12 exact parity): 0 = off, 1 = bottom, 2 = below (default), 3 = above.
	// Scaled by SCR_GuiScale() so player target labels follow the player's GUI size multiplier.
	{
		qboolean		is_bot = CL_KPX_IsBotPlayerName (buf);
		int				w_name = CL_KPX_MeasureScoreText (buf, 1.0f, is_bot, false, false);
		int				total_w = 20 + w_name + 20;
		float			n_scale = re.Set2DScale ? SCR_GuiScale () : 1.0f;
		int				vw, vh, where, half, sx_draw, sy_draw;

		where = (int)crosshairnames->value;
		if (where <= 0)
			return;
		if (total_w > 0 && (float)total_w * n_scale > (float)viddef.width * 0.90f)
			n_scale = ((float)viddef.width * 0.90f) / (float)total_w;
		if (n_scale < 1.0f)
			n_scale = 1.0f;
		if (re.Set2DScale && n_scale > 1.0f)
			re.Set2DScale (n_scale);
		vw = (int)((float)viddef.width / n_scale);
		vh = (int)((float)viddef.height / n_scale);
		if (where == 1)
		{
			sx_draw = vw / 2 - total_w / 2;
			sy_draw = vh - 32;
		}
		else
		{
			half = (int)(((float)(crosshair_height * SCR_CrosshairSize ()) * 0.5f) / n_scale);
			if (half < 4)
				half = 4;
			sx_draw = (int)((float)(scr_vrect.x + scr_vrect.width * 0.5f) / n_scale) - total_w / 2;
			sy_draw = (int)((float)(scr_vrect.y + scr_vrect.height * 0.5f) / n_scale) + (where == 3 ? -half - 8 - 12 : half + 8);
		}
		CL_KPX_DrawScoreText (sx_draw, sy_draw, "( ", dir, 1.0f, 1.0f, false, false, false);
		CL_KPX_DrawScoreText (sx_draw + 20, sy_draw, buf, dir, 1.0f, 1.0f, is_bot, false, false);
		CL_KPX_DrawScoreText (sx_draw + 20 + w_name, sy_draw, " )", dir, 1.0f, 1.0f, false, false, false);
		if (re.Set2DScale && n_scale > 1.0f)
			re.Set2DScale (1.0f);
	}
}

//=======================================================

static void SCR_DrawAutoReconnectBanner (void)
{
	static const float	col_fg[3] = { 1.00f, 0.90f, 0.35f };
	static const float	col_shadow[3] = { 0.05f, 0.05f, 0.05f };
	char				msg[256];
	int					secs, step, text_w, vw, vh, x, y, box_x, box_y, box_w, box_h;
	float				scale = 1.0f;

	if (!CL_AutoReconnect_BannerVisible ())
		return;

	secs = (cls.autoreconnect_next_ms - cls.realtime + 999) / 1000;
	if (secs < 0)
		secs = 0;

	if (cls.autoreconnect_attempt <= cls.autoreconnect_max)
		Com_sprintf (msg, sizeof(msg),
			"Server restarting - reconnecting in %ds (attempt %d/%d, press ESC to cancel)...",
			secs, cls.autoreconnect_attempt, cls.autoreconnect_max);
	else
		Com_sprintf (msg, sizeof(msg),
			"Server restarting - waiting for reply (attempt %d/%d, press ESC to cancel)...",
			cls.autoreconnect_max, cls.autoreconnect_max);

	step = (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;
	text_w = CL_KPX_MeasureConText (msg, (int)strlen (msg), step, false, true);
	if (re.Set2DScale)
	{
		scale = SCR_GuiScale () * 1.35f;
		if (text_w > 0 && (float)(text_w + 32) * scale > (float)viddef.width * 0.92f)
			scale = ((float)viddef.width * 0.92f) / (float)(text_w + 32);
		if (scale < 1.0f)
			scale = 1.0f;
		re.Set2DScale (scale);
	}
	vw = (int)((float)viddef.width / scale);
	vh = (int)((float)viddef.height / scale);
	x = (vw - text_w) / 2;
	y = (vh - 10) / 2;
	box_w = text_w + 24;
	box_h = 26;
	box_x = x - 12;
	box_y = y - 8;

	if (re.DrawFillRGBAlpha)
		re.DrawFillRGBAlpha (box_x, box_y, box_w, box_h, 10, 12, 16, 0.85f);
	if (re.DrawCharColor)
	{
		CL_KPX_DrawConText (x + 1, y + 1, msg, (int)strlen (msg), step, 0, col_shadow, 0.85f, false, true);
		CL_KPX_DrawConText (x, y, msg, (int)strlen (msg), step, 0, col_fg, 1.0f, false, true);
	}
	else
	{
		CL_KPX_DrawConText (x, y, msg, (int)strlen (msg), step, 0, NULL, 1.0f, false, true);
	}

	if (re.Set2DScale && scale > 1.0f)
		re.Set2DScale (1.0f);
}

static void SCR_DrawGameOverlays (qboolean draw_crosshair)
{
	if (draw_crosshair && cls.state == ca_active && cl.refresh_prepped && !m_mainmenu_active)
	{
		SCR_DrawCrosshair ();
		CL_KPX_DrawHitConfirm ();
	}

	if (!(scr_shot_flags & 2))
	{
		CL_KPX_DrawCrashScope ();
		CL_Hurt_Draw ();
		SCR_DrawStats ();
		if (cl.frame.playerstate.stats[STAT_LAYOUTS] & 1)
			SCR_DrawLayout ();
		CL_KPX_DrawBagmanBanner ();
		if (cl.frame.playerstate.stats[STAT_LAYOUTS] & 2)
		{
			SCR_HudBegin ();
			CL_DrawInventory ();
			SCR_HudEnd ();
		}

		SCR_DrawNet ();
	}
	if (!(scr_shot_flags & 1))
		SCR_CheckDrawCenterString ();

	if (!(scr_shot_flags & 2) && (!Com_ServerState() || deathmatch->value || (cl.attractloop && SV_DemoSpeed () == 0)))
		SCR_DrawCrosshairName ();

	if (!(scr_shot_flags & 2))
	{
		if (scr_timegraph->value)
			SCR_DebugGraph (cls.frametime*300, 0xe7);

		if (scr_debuggraph->value || scr_timegraph->value || scr_netgraph->value)
			SCR_DrawDebugGraph ();

		SCR_DrawPause ();
	}

	if (!(scr_shot_flags & 1))
	{
		SCR_DrawFPS ();

		SCR_DrawConsole ();
		CL_Vote_DrawHud ();
	}

	SCR_DrawDemoStatus ();

	if (!scr_shot_flags)
	{
		M_Draw ();
		CL_Vote_DrawMenu ();
		CL_KPXMenu_Draw ();
		SCR_DrawAutoReconnectBanner ();

		SCR_DrawLoading ();
	}
}

static void SCR_DrawVRUICommon (qboolean draw_crosshair)
{
	if (scr_draw_loading == 2)
	{
		int w, h;
		re.CinematicSetPalette (NULL);
		scr_draw_loading = 1;
		re.DrawStretchPic (0, 0, viddef.width, viddef.height, "/pics/conback.tga");
		SCR_HudBegin ();
		re.DrawGetPicSize (&w, &h, "/pics/processing.tga");
		re.DrawPic ((viddef.width - w) / 2, (viddef.height - h) / 2, "/pics/processing.tga");
		SCR_HudEnd ();
	}
	else if (cl.cinematictime > 0)
	{
		if (cls.key_dest == key_menu || CL_KPXMenu_IsOpen ())
		{
			if (cl.cinematicpalette_active)
			{
				re.CinematicSetPalette (NULL);
				cl.cinematicpalette_active = false;
			}
			if (cls.key_dest == key_menu)
				M_Draw ();
			CL_KPXMenu_Draw ();
		}
		else if (cls.key_dest == key_console)
		{
			if (cl.cinematicpalette_active)
			{
				re.CinematicSetPalette (NULL);
				cl.cinematicpalette_active = false;
			}
			SCR_DrawConsole ();
		}
		else if (cin_video_playing)
		{
			SCR_DrawCinematic ();
		}
		else
		{
			SCR_DrawCinematicImage ();
		}
	}
	else
	{
		SCR_DrawGameOverlays (draw_crosshair);
	}
}

static void SCR_UpdateScreenVR (void)
{
	kp_vr_frame_t	vr_frame;

	re.BeginFrame (0.0f);
	if (!CL_VR_BeginFrame (&vr_frame))
		return;

	if (vr_frame.should_render)
	{
		int menu_open = (cls.key_dest == key_menu || cls.key_dest == key_console
			|| CL_Vote_IsMenuOpen () || CL_KPXMenu_IsOpen () || m_mainmenu_active
			|| scr_draw_loading == 2 || cl.cinematictime > 0) ? 1 : 0;
		int stationary_ui = CL_VR_WantsStationaryUI (menu_open);

		if (stationary_ui)
		{
			qboolean have_scene = false;

			if (scr_draw_loading != 2 && cl.cinematictime <= 0)
			{
				if (cl.cinematicpalette_active)
				{
					re.CinematicSetPalette (NULL);
					cl.cinematicpalette_active = false;
				}
				SCR_CalcVrect ();
				have_scene = V_PrepareSceneVR ();
			}

			/* Render menu UI into offscreen RGBA texture first, then composite it as a
			 * true 3D gravity-upright stereo quad inside both eyes (zero head-tilt!). */
			if (CL_VR_BeginUI (1))
			{
				SCR_DrawVRUICommon (false);
				CL_VR_EndUI (menu_open);
			}

			V_RenderEyesVR (have_scene);
		}
		else
		{
			if (scr_draw_loading != 2 && cl.cinematictime <= 0)
			{
				if (cl.cinematicpalette_active)
				{
					re.CinematicSetPalette (NULL);
					cl.cinematicpalette_active = false;
				}
				SCR_CalcVrect ();
				V_RenderViewVR ();
			}

			if (CL_VR_BeginUI (0))
			{
				SCR_DrawVRUICommon (true);
				CL_VR_EndUI (menu_open);
			}
		}
	}

	if (scr_shot_pending)
	{
		Cbuf_ExecuteText (EXEC_NOW, "gl_screenshot\n");
		scr_shot_pending = false;
	}

	{
		double t0 = CL_LagMs ();
		CL_VR_EndFrame ();
		CL_LagPresent (t0);
	}
}

/*
==================
SCR_UpdateScreen

This is called every frame, and can also be called explicitly to flush
text to the screen.
==================
*/
/* Quake II 3.19 code, kept as it is. */
void SCR_UpdateScreen (void)
{
	int numframes;
	int i;
	float separation[2] = { 0, 0 };

	// if the screen is disabled (loading plaque is up, or vid mode changing)
	// do nothing at all — except when actively downloading files so the console stays visible
	if (cls.disable_screen)
	{
		if (CL_DownloadActive () || CL_AutoReconnect_BannerVisible ())
		{
			SCR_EndLoadingPlaque ();
		}
		else
		{
			if (Sys_Milliseconds() - cls.disable_screen > 120000)
			{
				cls.disable_screen = 0;
				Com_Printf ("Loading plaque timed out.\n");
			}
			return;
		}
	}

	if (scr_stoprender)
		scr_draw_loading = 2;

	if (!scr_initialized || !con.initialized)
		return;				// not initialized yet

	if (CL_VR_IsActive ())
	{
		SCR_UpdateScreenVR ();
		return;
	}

	if (Sys_IsMinimized ())
		return;				// never render/swap onto a minimized window

	/* E-04: While unfocused (!ActiveApp), skip heavy 3D rendering so the desktop/GPU stays
	 * responsive; allow throttled 2D progress redraws (4 Hz) for downloads/console/menus,
	 * and never block timedemos, screenshots, or automated bench_quit runs. */
	if (!IN_IsAppActive () && !(cl_timedemo && cl_timedemo->value) && !(scr_shot_flags & 3))
	{
		static int s_last_bg_draw_ms = 0;
		cvar_t *bq = Cvar_FindVar ("cl_bench_quit");
		if (!bq || bq->value <= 0.0f)
		{
			if (!CL_DownloadActive () && ((cls.state == ca_active && cls.key_dest == key_game) || (vid_fullscreen && vid_fullscreen->value)))
				return;
			if (cls.realtime >= s_last_bg_draw_ms && (cls.realtime - s_last_bg_draw_ms) < 250)
				return;
			s_last_bg_draw_ms = cls.realtime;
		}
	}

	/*
	** range check cl_camera_separation so we don't inadvertently fry someone's
	** brain
	*/
	if ( cl_stereo_separation->value > 1.0 )
		Cvar_SetValue( "cl_stereo_separation", 1.0 );
	else if ( cl_stereo_separation->value < 0 )
		Cvar_SetValue( "cl_stereo_separation", 0.0 );

	if ( cl_stereo->value )
	{
		numframes = 2;
		separation[0] = -cl_stereo_separation->value / 2;
		separation[1] =  cl_stereo_separation->value / 2;
	}		
	else
	{
		separation[0] = 0;
		separation[1] = 0;
		numframes = 1;
	}

	for ( i = 0; i < numframes; i++ )
	{
		re.BeginFrame( separation[i] );

		if (scr_draw_loading == 2)
		{	//  loading plaque over black screen
			int		w, h;

			re.CinematicSetPalette(NULL);
			scr_draw_loading = 1;
			re.DrawStretchPic (0, 0, viddef.width, viddef.height, "/pics/conback.tga");
			SCR_HudBegin ();
			re.DrawGetPicSize (&w, &h, "/pics/processing.tga");
			re.DrawPic ((viddef.width-w)/2, (viddef.height-h)/2, "/pics/processing.tga");
			SCR_HudEnd ();
//			re.EndFrame();
//			return;
		} 
		// if a cinematic is supposed to be running, handle menus
		// and console specially
		else if (cl.cinematictime > 0)
		{
			if (cls.key_dest == key_menu || CL_KPXMenu_IsOpen ())
			{
				if (cl.cinematicpalette_active)
				{
					re.CinematicSetPalette(NULL);
					cl.cinematicpalette_active = false;
				}
				if (cls.key_dest == key_menu)
					M_Draw ();
				CL_KPXMenu_Draw ();
//				re.EndFrame();
//				return;
			}
			else if (cls.key_dest == key_console)
			{
				if (cl.cinematicpalette_active)
				{
					re.CinematicSetPalette(NULL);
					cl.cinematicpalette_active = false;
				}
				SCR_DrawConsole ();
//				re.EndFrame();
//				return;
			}
			else if (cin_video_playing)
			{
				SCR_DrawCinematic();
			}
			else
			{
				SCR_DrawCinematicImage ();
//				re.EndFrame();
//				return;
			}
		}
		else 
		{

			// make sure the game palette is active
			if (cl.cinematicpalette_active)
			{
				re.CinematicSetPalette(NULL);
				cl.cinematicpalette_active = false;
			}

			// do 3D refresh drawing, and then update the screen
			SCR_CalcVrect ();

			// clear any dirty part of the background
			SCR_TileClear ();

			V_RenderView ( separation[i] );

			SCR_DrawGameOverlays (false);
		}
	}
	if (scr_shot_pending)
	{
		Cbuf_ExecuteText (EXEC_NOW, "gl_screenshot\n");
		scr_shot_pending = false;
	}
	{
		// the buffer swap, timed for the frame trace and the perf window (cl_main.c)
		double			t0 = CL_LagMs ();

		re.EndFrame();
		CL_LagPresent (t0);
	}
}
