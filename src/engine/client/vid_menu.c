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
#include "client.h"
#include "qmenu.h"

static cvar_t *gl_mode;
static cvar_t *gl_shadows;
static cvar_t *gl_fog;
static cvar_t *r_painskins;

/*
====================================================================

MENU INTERACTION

The OpenGL menu's items and their order follow the community patch (v1.21p12.0.3). Fireworks, blood time and directional lighting came here from the options
menu, as in p12. Texture quality, 8-bit textures, sync every frame, menu size and console size are gone from the menu
(their cvars stay; console size is the options menu's "console font size"). Borderless fullscreen is gone:
fullscreen is "fullscreen" plus "fullscreen resolution" (vid_nativefs). The items change nothing until "accept changes" (or enter); then only the items that were
changed write their cvar, so opening the menu never rounds a value set from the console.

====================================================================
*/
static menuframework_s	s_opengl_menu;

static menulist_s		s_mode_list;
static menuslider_s		s_screensize_slider;
static menuslider_s		s_brightness_slider;
static menulist_s  		s_fs_box;
static menulist_s  		s_fsres_box;		/* vid_nativefs: fullscreen resolution same / desktop */
static menulist_s  		s_fovauto_box;		/* cl_adjustfov (was fov_auto) */
static menulist_s  		s_vsync_box;		/* gl_swapinterval */
static menulist_s  		s_maxfps_box;		/* r_maxfps */
static menulist_s  		s_showfps_box;		/* showfps (was cl_showfps) */
static menulist_s  		s_hudsize_box;		/* hudsize */
static menulist_s  		s_aniso_box;		/* gl_anisotropy */
static menulist_s  		s_msaa_box;			/* gl_multisample */
static menulist_s  		s_dirlight_box;		/* r_directional_lighting */
static menulist_s  		s_brightteam_box;	/* r_brightteam */
static menulist_s  		s_dynamic_box;		/* gl_dynamic */
static menulist_s  		s_flares_box;		/* r_lightflares */
static menulist_s  		s_gl_shadows_box;
static menulist_s  		s_gl_fog_box;
static menuslider_s		s_fireworks_slider;	/* cl_fireworks */
static menuslider_s		s_bloodtime_slider;	/* cl_bloodtime */
static menuslider_s		s_r_painskins_slider;
static menulist_s  		s_dewobble_box;		/* r_dewobble */
static menulist_s  		s_hires_box;		/* r_hires: shown only when a hires/ directory exists */
static qboolean			s_hires_shown;
static menuaction_s		s_vid_apply_changes_action;	/* Kingpin: "Accept changes" replaces Quake II's cancel */
static menuaction_s		s_defaults_action;			/* "revert to current": reads the cvars again */
static int				s_opengl_y;

static const float		s_hud_values[] = { -1, 0, 2, 4, 5, 6, 8, 10 };	/* hudsize: -1 classic, else the community patch's 0 to 10 */
static const float		s_aniso_values[] = { 1, 2, 4, 8, 16 };
static const float		s_msaa_values[] = { 0, 2, 4, 8 };
static const float		s_vsync_values[] = { 0, 1, -1 };	/* off, on, adaptive (WGL_EXT_swap_control_tear; the renderer uses on when the driver lacks it) */
static const float		s_maxfps_values[] = { 0, 30, 60, 75, 90, 100, 120, 144, 165, 200, 240, 300 };

/* the menu values when it was opened: an item writes its cvar only when it differs */
static struct
{
	int		fsres, fovauto, vsync, maxfps, showfps, hudsize, aniso, msaa, dirlight, brightteam, dynamic, flares, dewobble, hires;
	int		fullscreen, mode;
	float	brightness, fireworks, bloodtime;
} s_vid_init;

static int Vid_NearestValue (const float *v, int n, float x)
{
	int i, best = 0;

	for ( i = 1; i < n; i++ )
		if ( fabs( v[i] - x ) < fabs( v[best] - x ) )
			best = i;
	return best;
}
static char				s_mode_text[128][32];
static const char		*s_mode_items[129];	/* the video mode list: classic modes + the display's modes (VID_BuildModeList) */

/* "1600 x 1200 - 4:3", as the community patch; the aspect is named when it is within 1% of a common one */
static void Vid_ModeText (char *out, int size, int w, int h)
{
	static const struct { int a, b; } aspects[] = { { 4, 3 }, { 5, 4 }, { 3, 2 }, { 16, 10 }, { 16, 9 }, { 21, 9 }, { 32, 9 } };
	int		i;

	for ( i = 0; h > 0 && i < (int)( sizeof( aspects ) / sizeof( aspects[0] ) ); i++ )
	{
		float r = (float)w / h, t = (float)aspects[i].a / aspects[i].b;

		if ( fabs( r - t ) < t * 0.01f )
		{
			Com_sprintf( out, size, "%d x %d - %d:%d", w, h, aspects[i].a, aspects[i].b );
			return;
		}
	}
	Com_sprintf( out, size, "%d x %d", w, h );
}

static void ScreenSizeCallback( void *s )
{
	menuslider_s *slider = ( menuslider_s * ) s;

	Cvar_SetValue( "viewsize", slider->curvalue * 10 );
}

static void ResetDefaults( void *unused )
{
	VID_MenuInit();
}

static void ApplyChanges( void *unused )
{
	float gamma;

	/*
	** invert sense so greater = brighter, and scale to a range of 0.5 to 1.3
	*/
	if ( fabs( s_brightness_slider.curvalue - s_vid_init.brightness ) > 0.01f )
	{
		gamma = ( 0.8 - ( s_brightness_slider.curvalue/10.0 - 0.5 ) ) + 0.5;
		Cvar_SetValue( "vid_gamma", gamma );
	}
	if ( s_fs_box.curvalue != s_vid_init.fullscreen )
		Cvar_SetValue( "vid_fullscreen", s_fs_box.curvalue );
	Cvar_SetValue( "gl_shadows", s_gl_shadows_box.curvalue );
	Cvar_SetValue( "gl_fog", s_gl_fog_box.curvalue );
	Cvar_SetValue( "r_painskins", s_r_painskins_slider.curvalue );
	if ( s_fsres_box.curvalue != s_vid_init.fsres )
		Cvar_SetValue( "vid_nativefs", s_fsres_box.curvalue );
	if ( s_fovauto_box.curvalue != s_vid_init.fovauto )
		Cvar_SetValue( "cl_adjustfov", s_fovauto_box.curvalue );
	if ( s_vsync_box.curvalue != s_vid_init.vsync )
		Cvar_SetValue( "gl_swapinterval", s_vsync_values[s_vsync_box.curvalue] );
	if ( s_maxfps_box.curvalue != s_vid_init.maxfps )
		Cvar_SetValue( "r_maxfps", s_maxfps_values[s_maxfps_box.curvalue] );
	if ( s_showfps_box.curvalue != s_vid_init.showfps )
		Cvar_SetValue( "showfps", s_showfps_box.curvalue );
	if ( s_hudsize_box.curvalue != s_vid_init.hudsize )
		Cvar_SetValue( "hudsize", s_hud_values[s_hudsize_box.curvalue] );
	if ( s_aniso_box.curvalue != s_vid_init.aniso )
		Cvar_SetValue( "gl_anisotropy", s_aniso_values[s_aniso_box.curvalue] );
	if ( s_msaa_box.curvalue != s_vid_init.msaa )
		Cvar_SetValue( "gl_multisample", s_msaa_values[s_msaa_box.curvalue] );
	if ( s_dirlight_box.curvalue != s_vid_init.dirlight )
		Cvar_SetValue( "r_directional_lighting", s_dirlight_box.curvalue );
	if ( s_brightteam_box.curvalue != s_vid_init.brightteam )
		Cvar_SetValue( "r_brightteam", s_brightteam_box.curvalue );
	if ( s_dynamic_box.curvalue != s_vid_init.dynamic )
	{
		/* MH Community Patch v12 mapping: menu {none, partial, full} -> gl_dynamic {0, 2, 1} */
		static const int dynamic_cvar_vals[3] = { 0, 2, 1 };
		int idx = s_dynamic_box.curvalue;
		if ( idx < 0 ) idx = 0;
		else if ( idx > 2 ) idx = 2;
		Cvar_SetValue( "gl_dynamic", dynamic_cvar_vals[idx] );
	}
	if ( s_flares_box.curvalue != s_vid_init.flares )
		Cvar_SetValue( "r_lightflares", s_flares_box.curvalue );
	if ( s_fireworks_slider.curvalue != s_vid_init.fireworks )
		Cvar_SetValue( "cl_fireworks", s_fireworks_slider.curvalue );
	if ( s_bloodtime_slider.curvalue != s_vid_init.bloodtime )
		Cvar_SetValue( "cl_bloodtime", s_bloodtime_slider.curvalue );
	if ( s_dewobble_box.curvalue != s_vid_init.dewobble )
	{
		Cvar_SetValue( "r_dewobble", s_dewobble_box.curvalue );
		vid_ref->modified = true;		// models are reloaded by the renderer restart
	}
	if ( s_hires_shown && s_hires_box.curvalue != s_vid_init.hires )
	{
		Cvar_SetValue( "r_hires", s_hires_box.curvalue );
		vid_ref->modified = true;		// images and models are reloaded by the renderer restart
	}
	if ( s_mode_list.curvalue != s_vid_init.mode )
	{
		// the chosen size, a classic mode's too, goes to vid_size
		const vidlistmode_t *m = VID_ListMode( (int) s_mode_list.curvalue );

		if ( m )
		{
			char size[32];

			Com_sprintf( size, sizeof( size ), "%dx%d", m->width, m->height );
			Cvar_Set( "vid_size", size );
		}
	}

	/*
	** update appropriate stuff if we're running OpenGL/KPX and gamma
	** has been modified (mode / fullscreen / size / nativefs / msaa
	** trigger their own restart in the renderer)
	*/
	if ( ( Q_stricmp( vid_ref->string, "gl" ) == 0 || Q_stricmp( vid_ref->string, "kpx" ) == 0 ) && vid_gamma->modified )
		vid_ref->modified = true;

	CL_WriteConfiguration();
	M_ForceMenuOff();
}

static void CancelChanges( void *unused );	/* defined after VID_MenuKey */

/* places the next OpenGL menu item below the previous one (gap: an empty line first) and adds it */
static void Vid_Add( void *item, qboolean gap )
{
	menucommon_s *c = ( menucommon_s * ) item;

	if ( gap && s_opengl_menu.nitems )
		s_opengl_y += 10;
	c->x = 0;
	c->y = s_opengl_y;
	s_opengl_y += 10;
	Menu_AddItem( &s_opengl_menu, item );
}

static void Vid_List( menulist_s *l, const char *name, const char **names, int cur )
{
	l->generic.type = MTYPE_SPINCONTROL;
	l->generic.x = 0;
	l->generic.name = name;
	l->itemnames = names;
	l->curvalue = cur;
}

static void Vid_Slider( menuslider_s *s, const char *name, float min, float max, float cur )
{
	s->generic.type = MTYPE_SLIDER;
	s->generic.x = 0;
	s->generic.name = name;
	s->minvalue = min;
	s->maxvalue = max;
	s->curvalue = cur;
}

/*
** VID_MenuInit
*/
void VID_MenuInit( void )
{
	static const char *fsres_names[] = { "same", "desktop", 0 };
	static const char *fov_names[] = { "vert-", "hor+", 0 };
	static const char *vsync_names[] = { "off", "on", "adaptive", 0 };
	static const char *maxfps_names[] = { "no limit", "30", "60", "75", "90", "100", "120", "144", "165", "200", "240", "300", 0 };
	static const char *hud_names[] = { "classic", "0 (smallest)", "2", "4", "5 (default)", "6", "8", "10 (largest)", 0 };
	static const char *aniso_names[] = { "off", "2x", "4x", "8x", "16x", 0 };
	static const char *msaa_names[] = { "off", "2x", "4x", "8x", 0 };
	static const char *dirlight_names[] = { "off", "on", "hybrid", 0 };
	static const char *brightteam_names[] = { "off", "100%", "150%", 0 };
	static const char *dynamic_names[] = { "none", "partial", "full", 0 };
	static const char *yesno_names[] =
	{
		"no",
		"yes",
		0
	};
	static const char *shadow_names[] =
	{
		"no",
		"yes",
		"auto",
		0
	};
	int i;
	float v;
	char *hires;

	if ( !gl_mode )
		gl_mode = Cvar_Get( "gl_mode", "3", 0 );	// not userinfo: no server or game library reads the video mode
	if ( !gl_shadows )
	{
		gl_shadows = Cvar_Get( "gl_shadows", "2", CVAR_ARCHIVE );
		if ( gl_shadows->value > 2 )
			Cvar_Set( "gl_shadows", "2" );
	}
	if ( !gl_fog )
		gl_fog = Cvar_Get( "gl_fog", "1", CVAR_ARCHIVE );
	if ( !r_painskins )
		r_painskins = Cvar_Get( "r_painskins", "1", CVAR_ARCHIVE );

	{
		// build the video mode list and find the entry in use (vid_size wins over gl_mode, as in VID_GetModeInfo)
		int n = VID_BuildModeList(), cur = 0, w, h;
		cvar_t *vs = Cvar_Get( "vid_size", "", CVAR_ARCHIVE );

		if ( n > 128 )
			n = 128;
		for ( i = 0; i < n; i++ )
		{
			const vidlistmode_t *m = VID_ListMode( i );

			Vid_ModeText( s_mode_text[i], sizeof( s_mode_text[i] ), m->width, m->height );
			s_mode_items[i] = s_mode_text[i];
			if ( VID_ParseSize( vs->string, &w, &h ) )
			{
				if ( m->width == w && m->height == h )
					cur = i;
			}
			else if ( m->classic >= 0 && m->classic == (int) gl_mode->value )
				cur = i;
		}
		s_mode_items[n] = 0;
		s_mode_list.curvalue = cur;
	}

	if ( !scr_viewsize )
		scr_viewsize = Cvar_Get ("viewsize", "110", CVAR_ARCHIVE);

	s_opengl_menu.x = M_VW() * 0.50;
	s_opengl_menu.nitems = 0;
	s_opengl_menu.xoffset = 30;
	s_opengl_menu.yoffset = -10;
	s_opengl_y = 0;

	Vid_List( &s_mode_list, "windowed resolution", s_mode_items, s_mode_list.curvalue );
	Vid_List( &s_fs_box, "fullscreen", yesno_names, (int)vid_fullscreen->value );
	Vid_Slider( &s_screensize_slider, "screen size", 3, 12, scr_viewsize->value*0.1f );
	s_screensize_slider.generic.callback = ScreenSizeCallback;
	Vid_Slider( &s_brightness_slider, "brightness", 5, 13, ( 1.3 - vid_gamma->value + 0.5 ) * 10 );

	s_defaults_action.generic.type = MTYPE_ACTION;
	s_defaults_action.generic.name = "revert to current";
	s_defaults_action.generic.callback = ResetDefaults;

	s_vid_apply_changes_action.generic.type = MTYPE_ACTION;
	s_vid_apply_changes_action.generic.name = "accept changes";
	s_vid_apply_changes_action.generic.callback = ApplyChanges;

	// the current values; the defaults are those the engine registers (vid_dll.c, cl_main.c, cl_view.c, the renderer)
	s_vid_init.brightness = s_brightness_slider.curvalue;
	s_vid_init.fullscreen = s_fs_box.curvalue;
	s_vid_init.mode = s_mode_list.curvalue;
	s_vid_init.fsres = Cvar_Get( "vid_nativefs", "1", CVAR_ARCHIVE )->value != 0;
	s_vid_init.fovauto = Cvar_Get( "cl_adjustfov", "1", CVAR_ARCHIVE )->value != 0;
	v = Cvar_Get( "gl_swapinterval", "0", CVAR_ARCHIVE )->value;
	s_vid_init.vsync = v < 0 ? 2 : v != 0;
	s_vid_init.maxfps = Vid_NearestValue( s_maxfps_values, sizeof( s_maxfps_values ) / sizeof( s_maxfps_values[0] ), Cvar_Get( "r_maxfps", "120", CVAR_ARCHIVE )->value );
	s_vid_init.showfps = Cvar_Get( "showfps", "0", CVAR_ARCHIVE )->value != 0;
	s_vid_init.hudsize = Vid_NearestValue( s_hud_values, 8, Cvar_Get( "hudsize", "5", CVAR_ARCHIVE )->value );
	s_vid_init.aniso = Vid_NearestValue( s_aniso_values, 5, Cvar_Get( "gl_anisotropy", "16", CVAR_ARCHIVE )->value );
	s_vid_init.msaa = Vid_NearestValue( s_msaa_values, 4, Cvar_Get( "gl_multisample", "0", CVAR_ARCHIVE )->value );
	v = Cvar_Get( "r_directional_lighting", "2", CVAR_ARCHIVE )->value;
	s_vid_init.dirlight = v <= 0 ? 0 : v >= 2 ? 2 : (int)( v + 0.5f );		// 0 off, 1 on (the original game), 2 hybrid (the community patch's)
	v = Cvar_Get( "r_brightteam", "0", CVAR_ARCHIVE )->value;
	s_vid_init.brightteam = v <= 0 ? 0 : v >= 2 ? 2 : 1;
	/* MH Community Patch v12 mapping: gl_dynamic 0=none, 1=full (default), 2=partial -> menu {0, 2, 1} */
	v = Cvar_Get( "gl_dynamic", "1", CVAR_ARCHIVE )->value;
	s_vid_init.dynamic = v <= 0 ? 0 : v >= 2 ? 1 : 2;	// archived from here on: a menu setting persists
	s_vid_init.flares = Cvar_Get( "r_lightflares", "1", CVAR_ARCHIVE )->value != 0;
	s_vid_init.fireworks = Cvar_Get( "cl_fireworks", "1", CVAR_ARCHIVE )->value;
	if ( s_vid_init.fireworks > 3 )
		s_vid_init.fireworks = 3;
	s_vid_init.bloodtime = Cvar_Get( "cl_bloodtime", "1", CVAR_ARCHIVE )->value;
	s_vid_init.dewobble = Cvar_Get( "r_dewobble", "1", CVAR_ARCHIVE )->value != 0;
	s_vid_init.hires = Cvar_Get( "r_hires", "1", CVAR_ARCHIVE )->value != 0;

	Vid_List( &s_fsres_box, "fullscreen resolution", fsres_names, s_vid_init.fsres );
	Vid_List( &s_fovauto_box, "fov scaling", fov_names, s_vid_init.fovauto );
	Vid_List( &s_vsync_box, "vertical sync", vsync_names, s_vid_init.vsync );
	Vid_List( &s_maxfps_box, "fps limit", maxfps_names, s_vid_init.maxfps );
	Vid_List( &s_showfps_box, "show fps", yesno_names, s_vid_init.showfps );
	Vid_List( &s_hudsize_box, "hud size", hud_names, s_vid_init.hudsize );
	Vid_List( &s_aniso_box, "anisotropic filter", aniso_names, s_vid_init.aniso );
	Vid_List( &s_msaa_box, "anti-aliasing", msaa_names, s_vid_init.msaa );
	Vid_List( &s_dirlight_box, "directional lighting", dirlight_names, s_vid_init.dirlight );
	Vid_List( &s_brightteam_box, "bright team skins", brightteam_names, s_vid_init.brightteam );
	Vid_List( &s_dynamic_box, "dynamic lighting", dynamic_names, s_vid_init.dynamic );
	Vid_List( &s_flares_box, "flares", yesno_names, s_vid_init.flares );
	Vid_List( &s_gl_shadows_box, "shadows", shadow_names, (int)gl_shadows->value );
	Vid_List( &s_gl_fog_box, "fog", yesno_names, (int)gl_fog->value );
	Vid_Slider( &s_fireworks_slider, "fireworks", 0, 3, s_vid_init.fireworks );
	Vid_Slider( &s_bloodtime_slider, "blood time", 0, 10, s_vid_init.bloodtime );
	Vid_Slider( &s_r_painskins_slider, "pain skins", 0, 2, r_painskins->value );
	Vid_List( &s_dewobble_box, "dewobble models", yesno_names, s_vid_init.dewobble );
	Vid_List( &s_hires_box, "hires files", yesno_names, s_vid_init.hires );

	// "hires files", as the community patch, only when main/hires or the game directory's hires exists
	s_hires_shown = false;
	hires = va( "%s/main/hires", Cvar_VariableString( "basedir" ) );
	FS_CasePath( hires );
	if ( Sys_FindFirst( hires, SFF_SUBDIR, 0 ) )
		s_hires_shown = true;
	Sys_FindClose();
	hires = va( "%s/hires", FS_Gamedir() );
	FS_CasePath( hires );
	if ( Sys_FindFirst( hires, SFF_SUBDIR, 0 ) )
		s_hires_shown = true;
	Sys_FindClose();

	Vid_Add( &s_mode_list, false );
	Vid_Add( &s_fsres_box, false );
	Vid_Add( &s_fs_box, false );
	Vid_Add( &s_fovauto_box, false );
	Vid_Add( &s_vsync_box, false );
	Vid_Add( &s_maxfps_box, false );
	Vid_Add( &s_showfps_box, false );

	Vid_Add( &s_screensize_slider, true );
	Vid_Add( &s_hudsize_box, false );
	Vid_Add( &s_brightness_slider, false );
	Vid_Add( &s_aniso_box, false );
	Vid_Add( &s_msaa_box, false );

	Vid_Add( &s_dirlight_box, true );
	Vid_Add( &s_brightteam_box, false );
	Vid_Add( &s_dynamic_box, false );
	Vid_Add( &s_flares_box, false );
	Vid_Add( &s_gl_shadows_box, false );
	Vid_Add( &s_gl_fog_box, false );
	Vid_Add( &s_fireworks_slider, false );
	Vid_Add( &s_bloodtime_slider, false );
	Vid_Add( &s_r_painskins_slider, false );
	Vid_Add( &s_dewobble_box, false );
	if ( s_hires_shown )
		Vid_Add( &s_hires_box, false );

	Vid_Add( &s_defaults_action, true );
	Vid_Add( &s_vid_apply_changes_action, false );

	// the footer, as the community patch
	Menu_SetStatusBar( &s_opengl_menu, "press enter to accept changes, esc to cancel" );

	Menu_Center( &s_opengl_menu );
	s_opengl_menu.x -= 8;
}

/*
================
VID_MenuDraw
================
*/
void VID_MenuDraw (void)
{
	/*
	** move cursor to a reasonable starting position
	*/
	Menu_AdjustCursor( &s_opengl_menu, 1 );

	/*
	** draw the menu
	*/
	Menu_Draw( &s_opengl_menu );
}

/*
================
VID_MenuKey
================
*/
const char *VID_MenuKey( int key )
{
	menuframework_s *m = &s_opengl_menu;
	static const char *sound = "misc/menu1.wav";

	switch ( key )
	{
	case K_ESCAPE:
		CancelChanges( 0 );
		return NULL;
	case K_KP_UPARROW:
	case K_UPARROW:
		m->cursor--;
		Menu_AdjustCursor( m, -1 );
		break;
	case K_KP_DOWNARROW:
	case K_DOWNARROW:
		m->cursor++;
		Menu_AdjustCursor( m, 1 );
		break;
	case K_KP_LEFTARROW:
	case K_LEFTARROW:
		Menu_SlideItem( m, -1 );
		break;
	case K_KP_RIGHTARROW:
	case K_RIGHTARROW:
		Menu_SlideItem( m, 1 );
		break;
	case K_KP_ENTER:
	case K_ENTER:
		// enter on a setting accepts the changes, as the footer says (the original closed the menu without them)
		if ( !Menu_SelectItem( m ) )
			ApplyChanges( NULL );
		break;
	}

	return sound;
}

static void CancelChanges( void *unused )
{
	M_PopMenu();
}
