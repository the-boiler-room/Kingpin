/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_kpxmenu.c: Wide, scrollable in-game Options -> KPX Features modal window.
 * Matches the smoked-charcoal / antique-brass Kingpin noir aesthetic of cl_vote.c,
 * renders real italic default labels via re.DrawCharColorItalic, and performs
 * immediate two-way synchronization with Windows & Linux launcher active.cfg profiles.
 */
#define KPLOG_AREA	LA_CLIENT
#include "client.h"
#include "../qcommon/kp_features.h"
#include "../qcommon/kp_svopts.h"
#include "../qcommon/cl_votecore.h"
#include "cl_vote.h"
#include "cl_kpxmenucore.h"
#include "cl_kpxmenu.h"

#include <ctype.h>
#include <math.h>
#include <sys/stat.h>

/* Extended pure-C search, navigation & status helpers implemented in cl_kpxmenucore.c */
extern int         KP_Menu_SearchHandleChar (char *buf, int buf_cap, int *io_len, int *io_focused, int ch);
extern int         KP_Menu_SearchBackspace (char *buf, int *io_len, int *io_focused);
extern int         KP_Menu_SearchClear (char *buf, int *io_len, int *io_focused);
extern int         KP_Menu_HandleEscape (char *buf, int *io_len, int *io_focused);
extern void        KP_Menu_NavMove (int *io_sel, int *io_scroll, int total_items, int visible_rows, int action);
extern int         KP_Menu_FeatureDiffersFromPreset (const kp_profile_t *prof, int fidx, kp_preset_t base_preset);
extern int         KP_Menu_CountModifiedEligible (const kp_profile_t *prof, kp_preset_t base_preset);
extern kp_preset_t KP_Menu_ClosestPreset (const kp_profile_t *prof);
extern void        KP_Menu_FormatMatchCount (int shown, int total, int is_filtering, char *out, int out_size);

enum {
	KPXM_NAV_UP    = 0,
	KPXM_NAV_DOWN  = 1,
	KPXM_NAV_PGUP  = 2,
	KPXM_NAV_PGDN  = 3,
	KPXM_NAV_HOME  = 4,
	KPXM_NAV_END   = 5,
	KPXM_NAV_CLAMP = 6
};

#define KPXMENU_CLICK_DEBOUNCE_MS	120
#define KPXMENU_TOAST_MS			3500

typedef struct
{
	int x, y, w, h;
} kpxrect_t;

typedef struct
{
	int			vw, vh;
	int			mx, my, mw, mh;
	int			header_h;
	kpxrect_t	close_btn;
	kpxrect_t	preset_btns[3];		/* 0=Full KPX, 1=Patched, 2=Vanilla */
	kpxrect_t	custom_badge;
	int			preset_label_x;
	int			show_preset_label;

	kpxrect_t	cat_tabs[KP_MENU_MAX_CATEGORIES];
	int			tabs_bottom;

	kpxrect_t	search_box;
	kpxrect_t	clear_btn;

	int			col_hdr_y;
	int			list_x, list_y, list_w, list_h;
	int			row_h;
	int			vis_rows;
	int			has_sb;
	int			list_inner_w;
	kpxrect_t	sb_track;
	kpxrect_t	sb_thumb;

	kpxrect_t	footer_box;
	kpxrect_t	restart_btn;
} kpxmenu_layout_t;

typedef struct
{
	qboolean			open;
	kp_profile_t		prof;
	kp_preset_t			base_preset;
	kp_menu_category_t	cats[KP_MENU_MAX_CATEGORIES];
	int					cat_count;
	int					cat_idx;
	char				search[64];
	int					search_len;
	qboolean			search_focused;

	int					filtered[KP_MAX_FEATURES];
	int					filtered_count;
	int					sel;
	int					scroll;

	qboolean			need_vid_restart;
	qboolean			need_snd_restart;
	qboolean			startup_toggled;
	qboolean			dirty_in_session;

	char				toast[160];
	int					toast_until_ms;

	int					last_click_ms;
	float				cursor_x;
	float				cursor_y;
	qboolean			cursor_valid;
	qboolean			cursor_draw_custom;
	qboolean			drag_sb;
	int					drag_sb_ofs;
} cl_kpxmenu_state_t;

static cl_kpxmenu_state_t	s_kpxm;

static const kp_preset_t s_preset_btn_values[3] = {
	KP_PRESET_EXT_FULL,
	KP_PRESET_MODERN_ONLINE,
	KP_PRESET_VANILLA
};

static const char *const s_preset_btn_labels[3] = {
	"Full KPX",
	"Patched",
	"Vanilla"
};

/* ---- Scale, geometry & drawing helpers ---- */

static float CL_KPXMenu_Scale (void)
{
	static cvar_t *cv_menusize = NULL;
	static cvar_t *cv_hudsize = NULL;

	if (!cv_menusize)
		cv_menusize = Cvar_Get ("menusize", "0", CVAR_ARCHIVE);
	if (!cv_hudsize)
		cv_hudsize = Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
	return KP_Vote_ComputeMenuScale (viddef.width, viddef.height,
		cv_menusize ? cv_menusize->value : 0.0f,
		cv_hudsize ? cv_hudsize->value : 5.0f,
		re.Set2DScale != NULL ? 1 : 0);
}

static int KPXM_CharStep (void)
{
	return (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;
}

static qboolean KPXM_PtInRect (float px, float py, kpxrect_t r)
{
	return (r.w > 0 && r.h > 0
		&& px >= (float)r.x && px < (float)(r.x + r.w)
		&& py >= (float)r.y && py < (float)(r.y + r.h)) ? true : false;
}

static void KPXM_DrawBox (int x, int y, int w, int h,
	float r, float g, float b, float a,
	float br, float bg, float bb, float ba)
{
	re.DrawFillRGBAlpha (x, y, w, h, r, g, b, a);
	if (ba > 0.0f)
	{
		re.DrawFillRGBAlpha (x, y, w, 1, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x, y + h - 1, w, 1, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x, y + 1, 1, h - 2, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x + w - 1, y + 1, 1, h - 2, br, bg, bb, ba);
	}
}

static void KPXM_DrawText (int x, int y, const char *s, int max_chars, const float *rgb)
{
	int step = KPXM_CharStep ();
	int i = 0;

	if (!s)
		return;
	while (s[i] && (max_chars <= 0 || i < max_chars))
	{
		int ch = (unsigned char)s[i] & 0x7f;
		if (rgb && re.DrawCharColor)
			re.DrawCharColor (x + i * step, y, ch, rgb);
		else
			re.DrawChar (x + i * step, y, ch);
		i++;
	}
}

static void KPXM_DrawTextItalic (int x, int y, const char *s, int max_chars, const float *rgb)
{
	int step = KPXM_CharStep ();
	int i = 0;
	float r = rgb ? rgb[0] : 0.48f;
	float g = rgb ? rgb[1] : 0.44f;
	float b = rgb ? rgb[2] : 0.39f;

	if (!s)
		return;
	while (s[i] && (max_chars <= 0 || i < max_chars))
	{
		int ch = (unsigned char)s[i] & 0x7f;
		if (re.DrawCharColorItalic)
			re.DrawCharColorItalic (x + i * step, y, ch, r, g, b);
		else if (rgb && re.DrawCharColor)
			re.DrawCharColor (x + i * step, y, ch, rgb);
		else
			re.DrawChar (x + i * step, y, ch);
		i++;
	}
}

static void KPXM_DrawTextEllipsis (int x, int y, const char *s, int max_chars, const float *rgb)
{
	char buf[256];
	int len;

	if (!s || max_chars <= 0)
		return;
	len = (int)strlen (s);
	if (len <= max_chars)
	{
		KPXM_DrawText (x, y, s, max_chars, rgb);
		return;
	}
	if (max_chars >= (int)sizeof(buf))
		max_chars = (int)sizeof(buf) - 1;
	if (max_chars <= 3)
	{
		KPXM_DrawText (x, y, s, max_chars, rgb);
		return;
	}
	memcpy (buf, s, (size_t)(max_chars - 3));
	buf[max_chars - 3] = '.';
	buf[max_chars - 2] = '.';
	buf[max_chars - 1] = '.';
	buf[max_chars] = 0;
	KPXM_DrawText (x, y, buf, max_chars, rgb);
}

static void KPXM_DrawCursor (int cx, int cy)
{
	int i;
	for (i = 0; i < 10; i++)
	{
		int w = (i < 7) ? (i + 1) : (10 - i);
		re.DrawFillRGBAlpha (cx - 1, cy + i - 1, w + 2, 3, 0.0f, 0.0f, 0.0f, 0.92f);
	}
	for (i = 0; i < 9; i++)
	{
		int w = (i < 6) ? (i + 1) : (9 - i);
		re.DrawFillRGBAlpha (cx, cy + i, w, 1, 0.95f, 0.91f, 0.82f, 1.0f);
	}
}

static void KPXM_SetToast (const char *msg)
{
	if (!msg)
	{
		s_kpxm.toast[0] = 0;
		s_kpxm.toast_until_ms = 0;
		return;
	}
	strncpy (s_kpxm.toast, msg, sizeof(s_kpxm.toast) - 1);
	s_kpxm.toast[sizeof(s_kpxm.toast) - 1] = 0;
	s_kpxm.toast_until_ms = cls.realtime + KPXMENU_TOAST_MS;
}

/* ---- Profile path & engine cvar sync ---- */

static void KPXM_GetProfilePaths (char *main_path, int main_sz, char *mod_path, int mod_sz)
{
	const char *base_gd = FS_BaseGamedir ();
	const char *cur_gd = FS_Gamedir ();

	main_path[0] = 0;
	mod_path[0] = 0;

	if (base_gd && base_gd[0])
		Com_sprintf (main_path, main_sz, "%s/profiles/active.cfg", base_gd);
	else
		Com_sprintf (main_path, main_sz, "main/profiles/active.cfg");

	if (cur_gd && cur_gd[0] && (!base_gd || Q_stricmp ((char *)cur_gd, (char *)base_gd) != 0))
		Com_sprintf (mod_path, mod_sz, "%s/profiles/active.cfg", cur_gd);
}

static void KPXM_EnsureProfileDirs (const char *main_path, const char *mod_path)
{
	char tmp[MAX_OSPATH];

	if (main_path && main_path[0])
	{
		strncpy (tmp, main_path, sizeof(tmp) - 1);
		tmp[sizeof(tmp) - 1] = 0;
		FS_CreatePath (tmp);
	}
	if (mod_path && mod_path[0])
	{
		strncpy (tmp, mod_path, sizeof(tmp) - 1);
		tmp[sizeof(tmp) - 1] = 0;
		FS_CreatePath (tmp);
	}
}

static long long KPXM_FileMtime (const char *path)
{
	if (!path || !path[0])
		return 0;
#ifdef _WIN32
	{
		struct __stat64 st;
		if (_stat64 (path, &st) == 0 && st.st_size > 0)
			return (long long)st.st_mtime;
	}
#else
	{
		struct stat st;
		if (stat (path, &st) == 0 && st.st_size > 0)
			return (long long)st.st_mtime;
	}
#endif
	return 0;
}

static void KPXM_LoadAndReconcileProfile (void)
{
	char main_path[MAX_OSPATH], mod_path[MAX_OSPATH];
	const char *first_path = NULL, *second_path = NULL;
	qboolean loaded = false;
	int i, total;

	KPXM_GetProfilePaths (main_path, sizeof(main_path), mod_path, sizeof(mod_path));
	if (mod_path[0] && main_path[0])
	{
		/* Match Win32/Linux launcher precedence: load whichever active.cfg has newer mtime. */
		long long mt_mod = KPXM_FileMtime (mod_path);
		long long mt_main = KPXM_FileMtime (main_path);
		if (mt_main > mt_mod)
		{
			first_path = main_path;
			second_path = mod_path;
		}
		else
		{
			first_path = mod_path;
			second_path = main_path;
		}
	}
	else if (mod_path[0])
		first_path = mod_path;
	else if (main_path[0])
		first_path = main_path;

	if (first_path && KP_ProfileLoad (&s_kpxm.prof, first_path))
		loaded = true;
	else if (second_path && KP_ProfileLoad (&s_kpxm.prof, second_path))
		loaded = true;
	else
		KP_ProfileInitPreset (&s_kpxm.prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);

	if (loaded && KP_ProfileLastLoadRecoveredFromBak ())
	{
		Com_Printf ("KPX: recovered active.cfg from backup.\n");
		s_kpxm.dirty_in_session = true;
	}

	/* Reconcile live cvars for already-registered non-startup features so console tweaks stay accurate.
	 * Startup-only features (CVAR_NOSET) keep their active.cfg value if loaded, or fall back to live cvar. */
	total = KP_FeatureCount ();
	for (i = 0; i < total; i++)
	{
		const kp_feature_t *f = KP_FeatureGet (i);
		cvar_t *v;

		if (!f)
			continue;
		if (!KP_Menu_IsEligibleFeature (f) && f->scope != KP_SCOPE_MMOD)
			continue;
		v = Cvar_FindVar ((char *)f->cvar);
		if (!v || !v->string)
			continue;
		if (f->apply == KP_APPLY_STARTUP && loaded)
			continue;

		if (KP_FeatureIsNumeric (f))
		{
			KP_ProfileSetFloat (&s_kpxm.prof, i, v->value);
		}
		else
		{
			if (!Q_stricmp (v->string, (char *)f->val_on))
				s_kpxm.prof.enabled[i] = 1;
			else if (!Q_stricmp (v->string, (char *)f->val_off))
				s_kpxm.prof.enabled[i] = 0;
			else
				s_kpxm.prof.enabled[i] = (v->value != 0.0f) ? 1 : 0;
		}
	}
	s_kpxm.prof.preset = KP_ProfileDetectPreset (&s_kpxm.prof);
	s_kpxm.base_preset = KP_Menu_ClosestPreset (&s_kpxm.prof);
}

static qboolean KPXM_IsStartupPendingDiff (int fidx)
{
	const kp_feature_t *f = KP_FeatureGet (fidx);
	cvar_t *v;
	int live_on;

	if (!f || f->apply != KP_APPLY_STARTUP)
		return false;
	v = Cvar_FindVar ((char *)f->cvar);
	if (!v || !v->string)
		return false;
	live_on = (!Q_stricmp (v->string, (char *)f->val_on)) ? 1 : 0;
	return (live_on != (s_kpxm.prof.enabled[fidx] ? 1 : 0)) ? true : false;
}

static void KPXM_ApplyNonStartupCvarsFromProfile (const kp_profile_t *old_prof, const kp_profile_t *new_prof)
{
	int i, total = KP_FeatureCount ();
	const char *cur_game = (fs_gamedirvar && fs_gamedirvar->string) ? fs_gamedirvar->string : "";
	qboolean is_mmod = (!Q_stricmp ((char *)cur_game, "mmod")) ? true : false;

	for (i = 0; i < total; i++)
	{
		const kp_feature_t *f = KP_FeatureGet (i);
		char old_val[48], new_val[48];
		cvar_t *v;

		if (!f)
			continue;
		v = Cvar_FindVar ((char *)f->cvar);
		if (!KP_Menu_IsEligibleFeature (f))
		{
			if (f->scope != KP_SCOPE_MMOD || (!is_mmod && !v))
				continue;
		}

		KP_ProfileGetValue (old_prof, i, old_val, sizeof(old_val));
		KP_ProfileGetValue (new_prof, i, new_val, sizeof(new_val));
		if (Q_stricmp (old_val, new_val) == 0)
			continue;

		if (f->apply == KP_APPLY_STARTUP)
		{
			s_kpxm.startup_toggled = true;
			continue;
		}
		if (v && (v->flags & CVAR_NOSET))
			continue;

		if (!v)
			v = Cvar_Get ((char *)f->cvar, new_val, CVAR_ARCHIVE);
		else
			v->flags |= CVAR_ARCHIVE;
		Cvar_Set ((char *)f->cvar, new_val);

		if (f->apply == KP_APPLY_VID)
			s_kpxm.need_vid_restart = true;
		else if (f->apply == KP_APPLY_SND)
			s_kpxm.need_snd_restart = true;
	}
}

static void KPXM_RebuildFiltered (void)
{
	const char *cat = (s_kpxm.cat_idx >= 0 && s_kpxm.cat_idx < s_kpxm.cat_count)
		? s_kpxm.cats[s_kpxm.cat_idx].name : "All";

	s_kpxm.filtered_count = KP_Menu_FilterFeatures (cat, s_kpxm.search, s_kpxm.filtered, KP_MAX_FEATURES);
	if (s_kpxm.filtered_count <= 0)
	{
		s_kpxm.sel = 0;
		s_kpxm.scroll = 0;
	}
	else
	{
		if (s_kpxm.sel >= s_kpxm.filtered_count)
			s_kpxm.sel = s_kpxm.filtered_count - 1;
		if (s_kpxm.sel < 0)
			s_kpxm.sel = 0;
		if (s_kpxm.scroll > s_kpxm.sel)
			s_kpxm.scroll = s_kpxm.sel;
	}
}

static void KPXM_ToggleBoolFeature (int fidx)
{
	const kp_feature_t *f = KP_FeatureGet (fidx);
	kp_profile_t prev_prof;
	char main_path[MAX_OSPATH], mod_path[MAX_OSPATH];
	int want_on;
	const char *new_val;

	if (!f || KP_FeatureIsNumeric (f))
		return;

	prev_prof = s_kpxm.prof;
	want_on = s_kpxm.prof.enabled[fidx] ? 0 : 1;
	new_val = want_on ? f->val_on : f->val_off;

	KPXM_GetProfilePaths (main_path, sizeof(main_path), mod_path, sizeof(mod_path));
	KPXM_EnsureProfileDirs (main_path, mod_path);

	KP_Menu_ApplyFeatureToProfile (&s_kpxm.prof, f->cvar, new_val, want_on);
	KP_Menu_SyncActiveProfile (main_path, mod_path, &s_kpxm.prof);
	KPXM_ApplyNonStartupCvarsFromProfile (&prev_prof, &s_kpxm.prof);
	s_kpxm.dirty_in_session = true;
	CL_WriteConfiguration ();
	S_StartLocalSound ("misc/menu3.wav");

	if (f->apply == KP_APPLY_STARTUP)
	{
		s_kpxm.startup_toggled = true;
		KPXM_SetToast (va ("%s set %s (Takes effect on next launch)", f->cvar, want_on ? "ON" : "OFF"));
	}
	else
	{
		KPXM_SetToast (va ("%s = %s  (%s)", f->cvar, want_on ? "ON" : "OFF", KP_Menu_ApplyDisplayLabel (f->apply)));
	}
}

static void KPXM_StepNumericFeature (int fidx, int dir)
{
	const kp_feature_t *f = KP_FeatureGet (fidx);
	kp_profile_t prev_prof;
	char main_path[MAX_OSPATH], mod_path[MAX_OSPATH], val_buf[32];
	float cur, next;

	if (!f || !KP_FeatureIsNumeric (f))
		return;

	prev_prof = s_kpxm.prof;
	cur = KP_ProfileGetFloat (&s_kpxm.prof, fidx);
	next = KP_Menu_StepNumericValue (f, cur, dir);
	KP_FormatFloat (next, val_buf, sizeof(val_buf));

	KPXM_GetProfilePaths (main_path, sizeof(main_path), mod_path, sizeof(mod_path));
	KPXM_EnsureProfileDirs (main_path, mod_path);

	KP_Menu_ApplyFeatureToProfile (&s_kpxm.prof, f->cvar, val_buf, 1);
	KP_Menu_SyncActiveProfile (main_path, mod_path, &s_kpxm.prof);
	KPXM_ApplyNonStartupCvarsFromProfile (&prev_prof, &s_kpxm.prof);
	s_kpxm.dirty_in_session = true;
	CL_WriteConfiguration ();
	S_StartLocalSound ("misc/menu3.wav");

	KPXM_SetToast (va ("%s = %s  (%s)", f->cvar, val_buf, KP_Menu_ApplyDisplayLabel (f->apply)));
}

static void KPXM_ApplyPreset (kp_preset_t preset)
{
	kp_profile_t prev_prof;
	char main_path[MAX_OSPATH], mod_path[MAX_OSPATH];
	const char *pname = (preset == KP_PRESET_EXT_FULL) ? "Full KPX"
		: (preset == KP_PRESET_MODERN_ONLINE) ? "Patched" : "Vanilla";

	prev_prof = s_kpxm.prof;
	KPXM_GetProfilePaths (main_path, sizeof(main_path), mod_path, sizeof(mod_path));
	KPXM_EnsureProfileDirs (main_path, mod_path);

	KP_Menu_ApplyPresetToProfile (&s_kpxm.prof, preset);
	s_kpxm.base_preset = preset;
	KP_Menu_SyncActiveProfile (main_path, mod_path, &s_kpxm.prof);
	KPXM_ApplyNonStartupCvarsFromProfile (&prev_prof, &s_kpxm.prof);
	s_kpxm.dirty_in_session = true;
	CL_WriteConfiguration ();
	S_StartLocalSound ("misc/menu2.wav");

	if (s_kpxm.startup_toggled)
		KPXM_SetToast (va ("Applied %s preset & synced active.cfg (Startup changes take effect on next launch)", pname));
	else
		KPXM_SetToast (va ("Applied %s preset & synced active.cfg", pname));
}

static void KPXM_ExecutePendingRestarts (void)
{
	qboolean do_vid = s_kpxm.need_vid_restart;
	qboolean do_snd = s_kpxm.need_snd_restart;

	if (!do_vid && !do_snd)
		return;

	s_kpxm.need_vid_restart = false;
	s_kpxm.need_snd_restart = false;
	CL_WriteConfiguration ();

	if (do_vid)
	{
		CL_KPXMenu_Close ();
		Cbuf_AddText ("vid_restart\n");
		if (do_snd)
			Cbuf_AddText ("snd_restart\n");
	}
	else if (do_snd)
	{
		Cbuf_AddText ("snd_restart\n");
		KPXM_SetToast ("Audio subsystem restarted.");
	}
}

/* ---- Layout computation (shared by draw, hover, and click hit-testing) ---- */

static void KPXM_GetRowControlRects (const kpxmenu_layout_t *L, int ry, int is_numeric, int step,
	kpxrect_t *out_pill, kpxrect_t *out_minus, kpxrect_t *out_val, kpxrect_t *out_plus, int *out_ctrl_left)
{
	int rx_right = L->list_x + L->list_inner_w - 6;
	int ctrl_h = 14;
	int ctrl_y = ry + (L->row_h - ctrl_h) / 2;

	memset (out_pill, 0, sizeof(*out_pill));
	memset (out_minus, 0, sizeof(*out_minus));
	memset (out_val, 0, sizeof(*out_val));
	memset (out_plus, 0, sizeof(*out_plus));

	if (is_numeric)
	{
		int btn_w = (step > 5) ? 20 : 18;
		int val_w = (step > 5) ? 54 : 46;
		int gap = 2;

		out_plus->w = btn_w;
		out_plus->h = ctrl_h;
		out_plus->x = rx_right - btn_w;
		out_plus->y = ctrl_y;

		out_val->w = val_w;
		out_val->h = ctrl_h;
		out_val->x = out_plus->x - gap - val_w;
		out_val->y = ctrl_y;

		out_minus->w = btn_w;
		out_minus->h = ctrl_h;
		out_minus->x = out_val->x - gap - btn_w;
		out_minus->y = ctrl_y;

		if (out_ctrl_left)
			*out_ctrl_left = out_minus->x;
	}
	else
	{
		int pill_w = (step > 5) ? 58 : 48;

		out_pill->w = pill_w;
		out_pill->h = ctrl_h;
		out_pill->x = rx_right - pill_w;
		out_pill->y = ctrl_y;

		if (out_ctrl_left)
			*out_ctrl_left = out_pill->x;
	}
}

static const char *KPXM_RestartButtonLabel (void)
{
	if (s_kpxm.need_vid_restart && s_kpxm.need_snd_restart)
		return "Apply Video/Audio Restart";
	if (s_kpxm.need_vid_restart)
		return "Apply Video Restart";
	if (s_kpxm.need_snd_restart)
		return "Apply Audio Restart";
	return NULL;
}

static void CL_KPXMenu_GetLayout (kpxmenu_layout_t *L)
{
	float ui_s = CL_KPXMenu_Scale ();
	int step = KPXM_CharStep ();
	int i, cur_x, cur_y, tab_h, hgap, vgap, right_limit;
	const char *restart_lbl;

	if (ui_s < 1.0f)
		ui_s = 1.0f;

	memset (L, 0, sizeof(*L));
	L->vw = (int)(viddef.width / ui_s);
	L->vh = (int)(viddef.height / ui_s);

	/* Wide & tall modal adapting smoothly from 640x480 through 1080p and 4K */
	L->mw = (int)((float)L->vw * 0.90f);
	if (L->mw > 900)
		L->mw = 900;
	if (L->mw < 580 && L->vw >= 596)
		L->mw = 580;
	if (L->mw > L->vw - 16)
		L->mw = L->vw - 16;

	L->mh = (int)((float)L->vh * 0.88f);
	if (L->mh > 640)
		L->mh = 640;
	if (L->mh < 420 && L->vh >= 436)
		L->mh = 420;
	if (L->mh > L->vh - 16)
		L->mh = L->vh - 16;

	L->mx = (L->vw - L->mw) / 2;
	L->my = (L->vh - L->mh) / 2;
	L->header_h = 24;

	/* Header right: Close button */
	{
		const char *clbl = (L->mw >= 680) ? "Esc: Close" : "Close";
		int cw = (int)strlen (clbl) * step + 12;
		L->close_btn.w = cw;
		L->close_btn.h = 16;
		L->close_btn.x = L->mx + L->mw - cw - 8;
		L->close_btn.y = L->my + 4;
	}

	/* Header center-right: Compact Preset Bar ([Full KPX] [Patched] [Vanilla] [Custom]) */
	{
		kp_preset_t act_p = KP_ProfileDetectPreset (&s_kpxm.prof);
		int mod_cnt = (act_p == KP_PRESET_CUSTOM) ? KP_Menu_CountModifiedEligible (&s_kpxm.prof, s_kpxm.base_preset) : 0;
		char clbl[32];
		int custom_w;
		int px = L->close_btn.x - 10;
		int min_title_end = L->mx + 12 + 12 * step + 12;

		if (act_p == KP_PRESET_CUSTOM && mod_cnt > 0)
			Com_sprintf (clbl, sizeof(clbl), "Custom (%d)", mod_cnt);
		else
			Com_sprintf (clbl, sizeof(clbl), "Custom");

		custom_w = (int)strlen (clbl) * step + 10;
		L->custom_badge.w = custom_w;
		L->custom_badge.h = 16;
		L->custom_badge.x = px - custom_w;
		L->custom_badge.y = L->my + 4;
		px = L->custom_badge.x - 6;

		for (i = 2; i >= 0; i--)
		{
			int bw = (int)strlen (s_preset_btn_labels[i]) * step + 12;
			L->preset_btns[i].w = bw;
			L->preset_btns[i].h = 16;
			L->preset_btns[i].x = px - bw;
			L->preset_btns[i].y = L->my + 4;
			px = L->preset_btns[i].x - 4;
		}

		L->preset_label_x = px - 7 * step - 4;
		L->show_preset_label = (L->preset_label_x >= min_title_end) ? 1 : 0;
	}

	/* Dynamic wrapped category tabs */
	tab_h = 16;
	hgap = 4;
	vgap = 3;
	cur_x = L->mx + 12;
	cur_y = L->my + L->header_h + 6;
	right_limit = L->mx + L->mw - 12;

	for (i = 0; i < s_kpxm.cat_count && i < KP_MENU_MAX_CATEGORIES; i++)
	{
		char tbuf[64];
		int tw;

		Com_sprintf (tbuf, sizeof(tbuf), "%s (%d)", s_kpxm.cats[i].name, s_kpxm.cats[i].count);
		tw = (int)strlen (tbuf) * step + 10;
		if (cur_x > L->mx + 12 && cur_x + tw > right_limit)
		{
			cur_x = L->mx + 12;
			cur_y += tab_h + vgap;
		}
		L->cat_tabs[i].x = cur_x;
		L->cat_tabs[i].y = cur_y;
		L->cat_tabs[i].w = tw;
		L->cat_tabs[i].h = tab_h;
		cur_x += tw + hgap;
	}
	L->tabs_bottom = cur_y + tab_h;

	/* Live search bar */
	L->search_box.x = L->mx + 12;
	L->search_box.y = L->tabs_bottom + 6;
	L->search_box.w = L->mw - 24;
	L->search_box.h = 18;

	L->clear_btn.w = 5 * step + 10;
	L->clear_btn.h = 14;
	L->clear_btn.x = L->search_box.x + L->search_box.w - L->clear_btn.w - 3;
	L->clear_btn.y = L->search_box.y + 2;

	/* Footer panel at bottom */
	L->footer_box.x = L->mx + 12;
	L->footer_box.w = L->mw - 24;
	L->footer_box.h = 58;
	L->footer_box.y = L->my + L->mh - L->footer_box.h - 6;

	restart_lbl = KPXM_RestartButtonLabel ();
	if (restart_lbl)
	{
		int rw = (int)strlen (restart_lbl) * step + 14;
		L->restart_btn.w = rw;
		L->restart_btn.h = 15;
		L->restart_btn.x = L->footer_box.x + L->footer_box.w - rw - 6;
		L->restart_btn.y = L->footer_box.y + L->footer_box.h - L->restart_btn.h - 4;
	}

	/* Column header & scrollable list */
	L->col_hdr_y = L->search_box.y + L->search_box.h + 5;
	L->list_x = L->mx + 12;
	L->list_y = L->col_hdr_y + 12;
	L->list_w = L->mw - 24;
	L->row_h = 18;
	L->list_h = (L->footer_box.y - 6) - L->list_y;
	if (L->list_h < L->row_h)
		L->list_h = L->row_h;
	L->vis_rows = L->list_h / L->row_h;
	if (L->vis_rows < 1)
		L->vis_rows = 1;
	L->list_h = L->vis_rows * L->row_h;

	L->has_sb = (s_kpxm.filtered_count > L->vis_rows) ? 1 : 0;
	L->list_inner_w = L->has_sb ? (L->list_w - 11) : (L->list_w - 2);

	if (L->has_sb)
	{
		int max_scroll = s_kpxm.filtered_count - L->vis_rows;
		int track_h = L->list_h - 2;
		int thumb_h = (track_h * L->vis_rows) / s_kpxm.filtered_count;
		int thumb_y;

		if (thumb_h < 16)
			thumb_h = 16;
		if (thumb_h > track_h)
			thumb_h = track_h;

		s_kpxm.scroll = KP_Menu_ClampScroll (s_kpxm.scroll, s_kpxm.filtered_count, L->vis_rows);
		thumb_y = L->list_y + 1 + (max_scroll > 0 ? ((track_h - thumb_h) * s_kpxm.scroll) / max_scroll : 0);

		L->sb_track.x = L->list_x + L->list_w - 9;
		L->sb_track.y = L->list_y + 1;
		L->sb_track.w = 7;
		L->sb_track.h = track_h;

		L->sb_thumb.x = L->sb_track.x;
		L->sb_thumb.y = thumb_y;
		L->sb_thumb.w = L->sb_track.w;
		L->sb_thumb.h = thumb_h;
	}
}

/* ---- Hover, scrollbar drag & click handling ---- */

static void CL_KPXMenu_UpdateHover (void)
{
	kpxmenu_layout_t L;

	if (!s_kpxm.open)
		return;
	if (s_kpxm.drag_sb && !IN_IsPrimaryMouseDown ())
		s_kpxm.drag_sb = false;
	if (!s_kpxm.cursor_valid)
		return;

	CL_KPXMenu_GetLayout (&L);

	if (s_kpxm.drag_sb && L.has_sb)
	{
		int max_scroll = s_kpxm.filtered_count - L.vis_rows;
		int span = L.sb_track.h - L.sb_thumb.h;
		int rel_y = (int)s_kpxm.cursor_y - s_kpxm.drag_sb_ofs - L.sb_track.y;
		int sc = (span > 0) ? ((rel_y * max_scroll + span / 2) / span) : 0;
		s_kpxm.scroll = KP_Menu_ClampScroll (sc, s_kpxm.filtered_count, L.vis_rows);
		return;
	}

	if (s_kpxm.filtered_count > 0
		&& s_kpxm.cursor_x >= (float)L.list_x && s_kpxm.cursor_x < (float)(L.list_x + L.list_inner_w)
		&& s_kpxm.cursor_y >= (float)L.list_y && s_kpxm.cursor_y < (float)(L.list_y + L.list_h))
	{
		int row = (int)((s_kpxm.cursor_y - (float)L.list_y) / (float)L.row_h);
		int idx = s_kpxm.scroll + row;
		if (idx >= 0 && idx < s_kpxm.filtered_count)
			s_kpxm.sel = idx;
	}
}

static void CL_KPXMenu_HandleClick (void)
{
	kpxmenu_layout_t L;
	int i, step = KPXM_CharStep ();

	CL_KPXMenu_GetLayout (&L);

	/* Scrollbar thumb / track grab starts immediately without debounce */
	if (L.has_sb && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.sb_track))
	{
		s_kpxm.drag_sb = true;
		if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.sb_thumb))
		{
			s_kpxm.drag_sb_ofs = (int)s_kpxm.cursor_y - L.sb_thumb.y;
		}
		else
		{
			s_kpxm.drag_sb_ofs = L.sb_thumb.h / 2;
			CL_KPXMenu_UpdateHover ();
		}
		return;
	}

	if (KP_Vote_ShouldIgnoreClick (cls.realtime, s_kpxm.last_click_ms, KPXMENU_CLICK_DEBOUNCE_MS))
		return;
	s_kpxm.last_click_ms = cls.realtime;

	/* Clicking outside modal closes it */
	if (s_kpxm.cursor_x < (float)L.mx || s_kpxm.cursor_x >= (float)(L.mx + L.mw)
		|| s_kpxm.cursor_y < (float)L.my || s_kpxm.cursor_y >= (float)(L.my + L.mh))
	{
		CL_KPXMenu_Close ();
		return;
	}

	/* Close button */
	if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.close_btn))
	{
		CL_KPXMenu_Close ();
		return;
	}

	/* Preset buttons */
	for (i = 0; i < 3; i++)
	{
		if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.preset_btns[i]))
		{
			s_kpxm.search_focused = false;
			KPXM_ApplyPreset (s_preset_btn_values[i]);
			return;
		}
	}

	/* Category tabs */
	for (i = 0; i < s_kpxm.cat_count && i < KP_MENU_MAX_CATEGORIES; i++)
	{
		if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.cat_tabs[i]))
		{
			s_kpxm.search_focused = false;
			if (s_kpxm.cat_idx != i)
			{
				s_kpxm.cat_idx = i;
				s_kpxm.sel = 0;
				s_kpxm.scroll = 0;
				KPXM_RebuildFiltered ();
				S_StartLocalSound ("misc/menu1.wav");
			}
			return;
		}
	}

	/* Search box & Clear button */
	if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.search_box))
	{
		if (s_kpxm.search_len > 0 && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.clear_btn))
		{
			int focused = 1;
			KP_Menu_SearchClear (s_kpxm.search, &s_kpxm.search_len, &focused);
			s_kpxm.sel = 0;
			s_kpxm.scroll = 0;
			KPXM_RebuildFiltered ();
			S_StartLocalSound ("misc/menu1.wav");
		}
		s_kpxm.search_focused = true;
		return;
	}

	/* Footer Restart Apply button */
	if (L.restart_btn.w > 0 && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.restart_btn))
	{
		KPXM_ExecutePendingRestarts ();
		return;
	}

	/* Feature list rows */
	if (s_kpxm.filtered_count > 0
		&& s_kpxm.cursor_x >= (float)L.list_x && s_kpxm.cursor_x < (float)(L.list_x + L.list_inner_w)
		&& s_kpxm.cursor_y >= (float)L.list_y && s_kpxm.cursor_y < (float)(L.list_y + L.list_h))
	{
		int row = (int)((s_kpxm.cursor_y - (float)L.list_y) / (float)L.row_h);
		int idx = s_kpxm.scroll + row;
		s_kpxm.search_focused = false;
		if (idx >= 0 && idx < s_kpxm.filtered_count)
		{
			int fidx = s_kpxm.filtered[idx];
			const kp_feature_t *f = KP_FeatureGet (fidx);
			int ry = L.list_y + row * L.row_h;
			kpxrect_t r_pill, r_minus, r_val, r_plus;

			s_kpxm.sel = idx;
			if (!f)
				return;
			KPXM_GetRowControlRects (&L, ry, KP_FeatureIsNumeric (f), step,
				&r_pill, &r_minus, &r_val, &r_plus, NULL);

			if (KP_FeatureIsNumeric (f))
			{
				if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, r_minus))
					KPXM_StepNumericFeature (fidx, -1);
				else if (KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, r_plus))
					KPXM_StepNumericFeature (fidx, +1);
			}
			else
			{
				/* Clicking the ON/OFF pill or anywhere on the bool row toggles cleanly */
				KPXM_ToggleBoolFeature (fidx);
			}
		}
	}
}

/* ---- Public lifecycle & input hooks ---- */

qboolean CL_KPXMenu_IsOpen (void)
{
	return s_kpxm.open;
}

void CL_KPXMenu_Open (void)
{
	float ui_s;

	/* Never overlap with F4 vote modal */
	CL_Vote_CloseMenu ();

	/* Dismiss console if triggered via console command while active */
	if (cls.key_dest == key_console && cls.state == ca_active)
		cls.key_dest = key_game;

	s_kpxm.open = true;
	s_kpxm.cat_count = KP_Menu_CollectCategories (s_kpxm.cats, KP_MENU_MAX_CATEGORIES);
	s_kpxm.cat_idx = 0;
	s_kpxm.search[0] = 0;
	s_kpxm.search_len = 0;
	s_kpxm.search_focused = false;
	s_kpxm.sel = 0;
	s_kpxm.scroll = 0;
	s_kpxm.drag_sb = false;
	s_kpxm.dirty_in_session = false;
	s_kpxm.startup_toggled = false;
	s_kpxm.toast[0] = 0;
	s_kpxm.toast_until_ms = 0;
	s_kpxm.last_click_ms = cls.realtime;

	KPXM_LoadAndReconcileProfile ();
	KPXM_RebuildFiltered ();

	IN_Frame ();
	IN_ClearStates ();

	ui_s = CL_KPXMenu_Scale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	{
		float vw = (float)viddef.width / ui_s;
		float vh = (float)viddef.height / ui_s;
		if (!s_kpxm.cursor_valid)
		{
			s_kpxm.cursor_x = vw * 0.5f;
			s_kpxm.cursor_y = vh * 0.5f;
			s_kpxm.cursor_valid = true;
		}
		if (s_kpxm.cursor_x < 0.0f) s_kpxm.cursor_x = 0.0f;
		if (s_kpxm.cursor_y < 0.0f) s_kpxm.cursor_y = 0.0f;
		if (s_kpxm.cursor_x > vw - 1.0f) s_kpxm.cursor_x = vw - 1.0f;
		if (s_kpxm.cursor_y > vh - 1.0f) s_kpxm.cursor_y = vh - 1.0f;
	}
	s_kpxm.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();

	Key_ClearStates ();
	S_StartLocalSound ("misc/menu2.wav");
}

void CL_KPXMenu_Close (void)
{
	if (!s_kpxm.open)
		return;

	if (s_kpxm.dirty_in_session)
	{
		char main_path[MAX_OSPATH], mod_path[MAX_OSPATH];
		KPXM_GetProfilePaths (main_path, sizeof(main_path), mod_path, sizeof(mod_path));
		KPXM_EnsureProfileDirs (main_path, mod_path);
		KP_Menu_SyncActiveProfile (main_path, mod_path, &s_kpxm.prof);
		CL_WriteConfiguration ();
		s_kpxm.dirty_in_session = false;
	}

	s_kpxm.open = false;
	s_kpxm.drag_sb = false;
	s_kpxm.cursor_draw_custom = false;
	IN_Frame ();
	IN_ClearStates ();
	Key_ClearStates ();
	S_StartLocalSound ("misc/menu3.wav");
}

void CL_KPXMenu_MousePos (int win_x, int win_y)
{
	float ui_s;

	if (!s_kpxm.open || IN_IsMouseCaptured ())
		return;
	ui_s = CL_KPXMenu_Scale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	s_kpxm.cursor_x = (float)win_x / ui_s;
	s_kpxm.cursor_y = (float)win_y / ui_s;
	s_kpxm.cursor_valid = true;
	s_kpxm.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();
	CL_KPXMenu_UpdateHover ();
}

void CL_KPXMenu_VRMousePos (int win_x, int win_y)
{
	float ui_s;

	if (!s_kpxm.open)
		return;
	ui_s = CL_KPXMenu_Scale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	s_kpxm.cursor_x = (float)win_x / ui_s;
	s_kpxm.cursor_y = (float)win_y / ui_s;
	s_kpxm.cursor_valid = true;
	s_kpxm.cursor_draw_custom = true;
	CL_KPXMenu_UpdateHover ();
}

qboolean CL_KPXMenu_KeyEvent (int key, qboolean down)
{
	kpxmenu_layout_t L;
	extern qboolean keydown[256];

	if (!s_kpxm.open)
		return false;

	if (!down)
	{
		if (key == K_MOUSE1)
			s_kpxm.drag_sb = false;
		return false;
	}

	/* Allow screenshot key (F11) to pass through */
	if (key == K_F11)
		return false;

	/* Escape clears active search filter first before exiting the menu */
	if (key == K_ESCAPE)
	{
		int focused = s_kpxm.search_focused ? 1 : 0;
		if (KP_Menu_HandleEscape (s_kpxm.search, &s_kpxm.search_len, &focused))
		{
			s_kpxm.search_focused = focused ? true : false;
			s_kpxm.sel = 0;
			s_kpxm.scroll = 0;
			KPXM_RebuildFiltered ();
			S_StartLocalSound ("misc/menu1.wav");
			return true;
		}
		CL_KPXMenu_Close ();
		return true;
	}

	if (key == K_MOUSE2)
	{
		CL_KPXMenu_Close ();
		return true;
	}

	if (keydown[K_CTRL])
	{
		if (key == 'f' || key == 'F')
		{
			s_kpxm.search_focused = true;
			return true;
		}
		if (key == 'u' || key == 'U')
		{
			int focused = s_kpxm.search_focused ? 1 : 0;
			if (KP_Menu_SearchClear (s_kpxm.search, &s_kpxm.search_len, &focused))
			{
				s_kpxm.search_focused = true;
				s_kpxm.sel = 0;
				s_kpxm.scroll = 0;
				KPXM_RebuildFiltered ();
			}
			return true;
		}
	}

	CL_KPXMenu_GetLayout (&L);

	switch (key)
	{
	case K_UPARROW:
	case K_KP_UPARROW:
		s_kpxm.search_focused = false;
		KP_Menu_NavMove (&s_kpxm.sel, &s_kpxm.scroll, s_kpxm.filtered_count, L.vis_rows, KPXM_NAV_UP);
		return true;

	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		s_kpxm.search_focused = false;
		KP_Menu_NavMove (&s_kpxm.sel, &s_kpxm.scroll, s_kpxm.filtered_count, L.vis_rows, KPXM_NAV_DOWN);
		return true;

	case K_PGUP:
	case K_KP_PGUP:
		s_kpxm.search_focused = false;
		KP_Menu_NavMove (&s_kpxm.sel, &s_kpxm.scroll, s_kpxm.filtered_count, L.vis_rows, KPXM_NAV_PGUP);
		return true;

	case K_PGDN:
	case K_KP_PGDN:
		s_kpxm.search_focused = false;
		KP_Menu_NavMove (&s_kpxm.sel, &s_kpxm.scroll, s_kpxm.filtered_count, L.vis_rows, KPXM_NAV_PGDN);
		return true;

	case K_HOME:
	case K_KP_HOME:
		s_kpxm.search_focused = false;
		KP_Menu_NavMove (&s_kpxm.sel, &s_kpxm.scroll, s_kpxm.filtered_count, L.vis_rows, KPXM_NAV_HOME);
		return true;

	case K_END:
	case K_KP_END:
		s_kpxm.search_focused = false;
		KP_Menu_NavMove (&s_kpxm.sel, &s_kpxm.scroll, s_kpxm.filtered_count, L.vis_rows, KPXM_NAV_END);
		return true;

	case K_LEFTARROW:
	case K_KP_LEFTARROW:
		s_kpxm.search_focused = false;
		if (s_kpxm.filtered_count > 0 && s_kpxm.sel >= 0 && s_kpxm.sel < s_kpxm.filtered_count)
		{
			int fidx = s_kpxm.filtered[s_kpxm.sel];
			const kp_feature_t *f = KP_FeatureGet (fidx);
			if (f)
			{
				if (KP_FeatureIsNumeric (f))
					KPXM_StepNumericFeature (fidx, -1);
				else
					KPXM_ToggleBoolFeature (fidx);
			}
		}
		return true;

	case K_RIGHTARROW:
	case K_KP_RIGHTARROW:
		s_kpxm.search_focused = false;
		if (s_kpxm.filtered_count > 0 && s_kpxm.sel >= 0 && s_kpxm.sel < s_kpxm.filtered_count)
		{
			int fidx = s_kpxm.filtered[s_kpxm.sel];
			const kp_feature_t *f = KP_FeatureGet (fidx);
			if (f)
			{
				if (KP_FeatureIsNumeric (f))
					KPXM_StepNumericFeature (fidx, +1);
				else
					KPXM_ToggleBoolFeature (fidx);
			}
		}
		return true;

	case K_ENTER:
	case K_KP_ENTER:
		if (s_kpxm.filtered_count > 0 && s_kpxm.sel >= 0 && s_kpxm.sel < s_kpxm.filtered_count)
		{
			int fidx = s_kpxm.filtered[s_kpxm.sel];
			const kp_feature_t *f = KP_FeatureGet (fidx);
			if (f)
			{
				if (KP_FeatureIsNumeric (f))
					KPXM_StepNumericFeature (fidx, +1);
				else
					KPXM_ToggleBoolFeature (fidx);
			}
		}
		return true;

	case K_SPACE:
		if (s_kpxm.search_focused && s_kpxm.search_len > 0)
			return true;	/* space character will arrive via CL_KPXMenu_CharEvent */
		if (s_kpxm.filtered_count > 0 && s_kpxm.sel >= 0 && s_kpxm.sel < s_kpxm.filtered_count)
		{
			int fidx = s_kpxm.filtered[s_kpxm.sel];
			const kp_feature_t *f = KP_FeatureGet (fidx);
			if (f)
			{
				if (KP_FeatureIsNumeric (f))
					KPXM_StepNumericFeature (fidx, +1);
				else
					KPXM_ToggleBoolFeature (fidx);
			}
		}
		return true;

	case K_TAB:
		s_kpxm.search_focused = false;
		if (s_kpxm.cat_count > 1)
		{
			if (keydown[K_SHIFT])
				s_kpxm.cat_idx = (s_kpxm.cat_idx - 1 + s_kpxm.cat_count) % s_kpxm.cat_count;
			else
				s_kpxm.cat_idx = (s_kpxm.cat_idx + 1) % s_kpxm.cat_count;
			s_kpxm.sel = 0;
			s_kpxm.scroll = 0;
			KPXM_RebuildFiltered ();
			S_StartLocalSound ("misc/menu1.wav");
		}
		return true;

	case K_MWHEELUP:
		if (s_kpxm.filtered_count > L.vis_rows)
		{
			s_kpxm.scroll = KP_Menu_ClampScroll (s_kpxm.scroll - 3, s_kpxm.filtered_count, L.vis_rows);
			CL_KPXMenu_UpdateHover ();
		}
		return true;

	case K_MWHEELDOWN:
		if (s_kpxm.filtered_count > L.vis_rows)
		{
			s_kpxm.scroll = KP_Menu_ClampScroll (s_kpxm.scroll + 3, s_kpxm.filtered_count, L.vis_rows);
			CL_KPXMenu_UpdateHover ();
		}
		return true;

	case K_MOUSE1:
		CL_KPXMenu_HandleClick ();
		return true;

	case K_BACKSPACE:
	{
		int focused = s_kpxm.search_focused ? 1 : 0;
		if (KP_Menu_SearchBackspace (s_kpxm.search, &s_kpxm.search_len, &focused))
		{
			s_kpxm.search_focused = focused ? true : false;
			s_kpxm.sel = 0;
			s_kpxm.scroll = 0;
			KPXM_RebuildFiltered ();
		}
		return true;
	}

	case K_DEL:
	case K_KP_DEL:
	{
		int focused = s_kpxm.search_focused ? 1 : 0;
		if (KP_Menu_SearchClear (s_kpxm.search, &s_kpxm.search_len, &focused))
		{
			s_kpxm.search_focused = focused ? true : false;
			s_kpxm.sel = 0;
			s_kpxm.scroll = 0;
			KPXM_RebuildFiltered ();
		}
		return true;
	}
	}

	/* Swallow all other keys so gameplay binds do not fire while typing in search */
	return true;
}

qboolean CL_KPXMenu_CharEvent (int ch)
{
	int focused, rc;

	if (!s_kpxm.open)
		return false;

	focused = s_kpxm.search_focused ? 1 : 0;
	rc = KP_Menu_SearchHandleChar (s_kpxm.search, (int)sizeof(s_kpxm.search),
		&s_kpxm.search_len, &focused, ch);
	s_kpxm.search_focused = focused ? true : false;
	if (rc == 2)
	{
		s_kpxm.sel = 0;
		s_kpxm.scroll = 0;
		KPXM_RebuildFiltered ();
	}
	return true;
}

/* ---- Rendering ---- */

void CL_KPXMenu_Draw (void)
{
	/* Smoked charcoal & antique brass Kingpin noir palette (matching cl_vote.c) */
	static const float col_white[3]    = { 0.94f, 0.90f, 0.82f };
	static const float col_gold[3]     = { 0.96f, 0.76f, 0.30f };
	static const float col_amber[3]    = { 0.88f, 0.64f, 0.30f };
	static const float col_muted[3]    = { 0.66f, 0.60f, 0.52f };
	static const float col_dim[3]      = { 0.44f, 0.39f, 0.34f };
	static const float col_def_norm[3] = { 0.42f, 0.38f, 0.33f };
	static const float col_def_sel[3]  = { 0.56f, 0.48f, 0.36f };
	static const float col_green[3]    = { 0.42f, 0.84f, 0.38f };
	static const float col_red[3]      = { 0.92f, 0.34f, 0.26f };

	kpxmenu_layout_t L;
	float ui_s;
	int step, i;
	kp_preset_t active_preset, disp_preset;
	int mod_count, total_elig;
	qboolean remote_kpx;
	qboolean remote_non_kpx;

	if (!s_kpxm.open || viddef.width <= 0 || viddef.height <= 0)
		return;

	if (s_kpxm.drag_sb && !IN_IsPrimaryMouseDown ())
		s_kpxm.drag_sb = false;

	s_kpxm.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();

	ui_s = CL_KPXMenu_Scale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	if (ui_s > 1.0f && re.Set2DScale)
		re.Set2DScale (ui_s);

	CL_KPXMenu_GetLayout (&L);
	step = KPXM_CharStep ();
	active_preset = KP_ProfileDetectPreset (&s_kpxm.prof);
	disp_preset = (active_preset == KP_PRESET_CUSTOM) ? s_kpxm.base_preset : active_preset;
	mod_count = (active_preset == KP_PRESET_CUSTOM) ? KP_Menu_CountModifiedEligible (&s_kpxm.prof, disp_preset) : 0;
	total_elig = (s_kpxm.cat_count > 0) ? s_kpxm.cats[0].count : s_kpxm.filtered_count;
	remote_kpx = KP_OptIsRemoteKPX () ? true : false;
	remote_non_kpx = (!remote_kpx && cls.state > ca_disconnected && !Com_ServerState ()) ? true : false;

	/* Full-screen noir backdrop dim */
	re.DrawFillRGBAlpha (0, 0, L.vw, L.vh, 0.0f, 0.0f, 0.0f, 0.56f);

	/* Main modal shell: smoked obsidian weathered cardstock + antique-brass Art Deco frame (matches F4 Vote UI) */
	{
		int pw = 0, ph = 0, hw = 0, hh = 0;

		re.DrawFillRGBAlpha (L.mx + 3, L.my + 4, L.mw, L.mh, 0.0f, 0.0f, 0.0f, 0.34f);
		re.DrawFillRGBAlpha (L.mx + 5, L.my + 7, L.mw, L.mh, 0.0f, 0.0f, 0.0f, 0.20f);

		if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
		{
			re.DrawGetPicSize (&pw, &ph, "/pics/kpx_vote_paper.tga");
			re.DrawGetPicSize (&hw, &hh, "/pics/kpx_vote_hdrbg.tga");
		}
		if (pw > 0 && ph > 0)
			re.DrawStretchPicAlpha (L.mx, L.my, L.mw, L.mh, "/pics/kpx_vote_paper.tga", 0.98f);
		else
			re.DrawFillRGBAlpha (L.mx, L.my, L.mw, L.mh, 0.075f, 0.062f, 0.050f, 0.96f);

		/* Weathered oxblood header strip matching Option 7 vote marquee */
		if (hw > 0 && hh > 0)
			re.DrawStretchPicAlpha (L.mx + 2, L.my + 2, L.mw - 4, L.header_h - 2, "/pics/kpx_vote_hdrbg.tga", 0.96f);
		else
			re.DrawFillRGBAlpha (L.mx + 2, L.my + 2, L.mw - 4, L.header_h - 2, 0.34f, 0.078f, 0.056f, 0.96f);

		/* Outer dark rim + double-line antique-brass border */
		KPXM_DrawBox (L.mx, L.my, L.mw, L.mh, 0.0f, 0.0f, 0.0f, 0.0f, 0.055f, 0.035f, 0.024f, 0.98f);
		KPXM_DrawBox (L.mx + 1, L.my + 1, L.mw - 2, L.mh - 2, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f, 0.67f, 0.29f, 0.96f);
		re.DrawFillRGBAlpha (L.mx + 2, L.my + L.header_h, L.mw - 4, 1, 0.91f, 0.71f, 0.32f, 0.96f);
		re.DrawFillRGBAlpha (L.mx + 2, L.my + L.header_h + 1, L.mw - 4, 1, 0.07f, 0.043f, 0.027f, 0.85f);
	}
	KPXM_DrawText (L.mx + 12, L.my + 8, "KPX FEATURES", 0, col_gold);

	/* Preset bar inside header */
	if (L.show_preset_label)
		KPXM_DrawText (L.preset_label_x, L.my + 8, "Preset:", 0, col_muted);

	for (i = 0; i < 3; i++)
	{
		kpxrect_t b = L.preset_btns[i];
		qboolean is_cur = (active_preset == s_preset_btn_values[i]);
		qboolean is_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, b);
		int tx = b.x + (b.w - (int)strlen (s_preset_btn_labels[i]) * step) / 2;

		if (is_cur)
			KPXM_DrawBox (b.x, b.y, b.w, b.h, 0.34f, 0.24f, 0.095f, 0.96f, 0.94f, 0.72f, 0.28f, 0.98f);
		else if (is_hov)
			KPXM_DrawBox (b.x, b.y, b.w, b.h, 0.22f, 0.16f, 0.085f, 0.94f, 0.78f, 0.58f, 0.25f, 0.94f);
		else
			KPXM_DrawBox (b.x, b.y, b.w, b.h, 0.105f, 0.088f, 0.072f, 0.88f, 0.36f, 0.28f, 0.18f, 0.80f);

		KPXM_DrawText (tx, b.y + 4, s_preset_btn_labels[i], 0,
			is_cur ? col_gold : (is_hov ? col_white : col_muted));
	}

	/* Custom preset indicator badge (with concise modified count when customized) */
	{
		kpxrect_t cb = L.custom_badge;
		qboolean is_custom = (active_preset == KP_PRESET_CUSTOM);
		char clbl[32];
		int tx;

		if (is_custom && mod_count > 0)
			Com_sprintf (clbl, sizeof(clbl), "Custom (%d)", mod_count);
		else
			Com_sprintf (clbl, sizeof(clbl), "Custom");
		tx = cb.x + (cb.w - (int)strlen (clbl) * step) / 2;

		if (is_custom)
			KPXM_DrawBox (cb.x, cb.y, cb.w, cb.h, 0.30f, 0.17f, 0.07f, 0.95f, 0.92f, 0.64f, 0.24f, 0.96f);
		else
			KPXM_DrawBox (cb.x, cb.y, cb.w, cb.h, 0.085f, 0.072f, 0.060f, 0.72f, 0.26f, 0.21f, 0.14f, 0.65f);

		KPXM_DrawText (tx, cb.y + 4, clbl, 0, is_custom ? col_gold : col_dim);
	}

	/* Close button */
	{
		kpxrect_t cl = L.close_btn;
		const char *clbl = (L.mw >= 680) ? "Esc: Close" : "Close";
		qboolean cl_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, cl);
		int tx = cl.x + (cl.w - (int)strlen (clbl) * step) / 2;

		if (cl_hov)
			KPXM_DrawBox (cl.x, cl.y, cl.w, cl.h, 0.34f, 0.12f, 0.10f, 0.94f, 0.88f, 0.34f, 0.24f, 0.96f);
		else
			KPXM_DrawBox (cl.x, cl.y, cl.w, cl.h, 0.16f, 0.12f, 0.085f, 0.90f, 0.56f, 0.42f, 0.20f, 0.86f);
		KPXM_DrawText (tx, cl.y + 4, clbl, 0, cl_hov ? col_white : col_muted);
	}

	/* Category tabs (dynamically wrapped) */
	for (i = 0; i < s_kpxm.cat_count && i < KP_MENU_MAX_CATEGORIES; i++)
	{
		kpxrect_t tb = L.cat_tabs[i];
		char tbuf[64];
		qboolean is_act = (i == s_kpxm.cat_idx);
		qboolean is_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, tb);

		Com_sprintf (tbuf, sizeof(tbuf), "%s (%d)", s_kpxm.cats[i].name, s_kpxm.cats[i].count);
		if (is_act)
			KPXM_DrawBox (tb.x, tb.y, tb.w, tb.h, 0.32f, 0.22f, 0.09f, 0.96f, 0.92f, 0.70f, 0.26f, 0.98f);
		else if (is_hov)
			KPXM_DrawBox (tb.x, tb.y, tb.w, tb.h, 0.20f, 0.145f, 0.082f, 0.92f, 0.74f, 0.54f, 0.24f, 0.90f);
		else
			KPXM_DrawBox (tb.x, tb.y, tb.w, tb.h, 0.11f, 0.090f, 0.072f, 0.86f, 0.32f, 0.25f, 0.16f, 0.78f);

		KPXM_DrawText (tb.x + 5, tb.y + 4, tbuf, 0,
			is_act ? col_gold : (is_hov ? col_white : col_muted));
	}

	/* Live Search / Filter box */
	{
		qboolean blink = s_kpxm.search_focused && (((cls.realtime / 450) & 1) != 0);
		int fx = L.search_box.x + 8 + 8 * step;
		int right_lim = L.search_box.x + L.search_box.w - 8;
		int avail;

		KPXM_DrawBox (L.search_box.x, L.search_box.y, L.search_box.w, L.search_box.h,
			0.042f, 0.035f, 0.028f, 0.96f,
			s_kpxm.search_focused ? 0.95f : 0.68f,
			s_kpxm.search_focused ? 0.74f : 0.50f,
			s_kpxm.search_focused ? 0.28f : 0.22f, 0.94f);
		KPXM_DrawText (L.search_box.x + 6, L.search_box.y + 5, "Search:", 0, col_amber);

		if (s_kpxm.search_len > 0)
		{
			char shown[80], mcnt[32];
			int mcnt_w, mcnt_x;
			qboolean clr_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.clear_btn);

			KP_Menu_FormatMatchCount (s_kpxm.filtered_count, total_elig, 1, mcnt, sizeof(mcnt));
			mcnt_w = (int)strlen (mcnt) * step;
			mcnt_x = L.clear_btn.x - mcnt_w - 8;
			right_lim = mcnt_x - 8;
			avail = (right_lim - fx) / step;
			if (avail < 4)
				avail = 4;

			Com_sprintf (shown, sizeof(shown), "%s%s", s_kpxm.search, blink ? "_" : "");
			KPXM_DrawTextEllipsis (fx, L.search_box.y + 5, shown, avail, col_white);

			KPXM_DrawText (mcnt_x, L.search_box.y + 5, mcnt, 0,
				s_kpxm.filtered_count > 0 ? col_gold : col_red);

			KPXM_DrawBox (L.clear_btn.x, L.clear_btn.y, L.clear_btn.w, L.clear_btn.h,
				clr_hov ? 0.40f : 0.28f, clr_hov ? 0.14f : 0.11f, clr_hov ? 0.12f : 0.10f, 0.94f,
				clr_hov ? 0.94f : 0.78f, clr_hov ? 0.40f : 0.30f, clr_hov ? 0.30f : 0.24f, 0.92f);
			KPXM_DrawText (L.clear_btn.x + 5, L.clear_btn.y + 3, "Clear", 0, col_white);
		}
		else
		{
			avail = (right_lim - fx) / step;
			if (s_kpxm.search_focused)
				KPXM_DrawTextEllipsis (fx, L.search_box.y + 5,
					blink ? "_ Type to filter by name, cvar, or description..."
						  : "  Type to filter by name, cvar, or description...",
					avail, col_muted);
			else
				KPXM_DrawTextEllipsis (fx, L.search_box.y + 5,
					"Type or press / to filter by name, cvar, or description...",
					avail, col_dim);
		}
	}

	/* Column headers & match count */
	{
		char cnt_str[64];
		int ctrl_col_x = L.list_x + L.list_inner_w - ((step > 5) ? 58 : 48) - 6;
		int def_hdr_x = ctrl_col_x - 11 - 7 * step;
		int cnt_x = L.list_x + 11 + 8 * step;
		int after_cnt_x;

		KPXM_DrawText (L.list_x + 11, L.col_hdr_y, "FEATURE", 0, col_muted);
		KP_Menu_FormatMatchCount (s_kpxm.filtered_count, total_elig,
			(s_kpxm.search_len > 0 || s_kpxm.cat_idx > 0) ? 1 : 0, cnt_str, sizeof(cnt_str));
		KPXM_DrawText (cnt_x, L.col_hdr_y, cnt_str, 0, s_kpxm.filtered_count > 0 ? col_gold : col_red);
		after_cnt_x = cnt_x + (int)strlen (cnt_str) * step + 12;

		if (mod_count > 0 && after_cnt_x + 12 * step < def_hdr_x)
		{
			char mod_str[32];
			Com_sprintf (mod_str, sizeof(mod_str), "%d modified", mod_count);
			KPXM_DrawText (after_cnt_x, L.col_hdr_y, mod_str, 0, col_amber);
		}

		KPXM_DrawText (def_hdr_x, L.col_hdr_y, "DEFAULT", 0, col_dim);
		KPXM_DrawText (ctrl_col_x + 4, L.col_hdr_y, "STATE", 0, col_muted);
	}

	/* Feature list container */
	KPXM_DrawBox (L.list_x, L.list_y, L.list_w, L.list_h,
		0.045f, 0.038f, 0.031f, 0.90f,
		0.36f, 0.28f, 0.17f, 0.86f);

	if (s_kpxm.filtered_count <= 0)
	{
		KPXM_DrawText (L.list_x + 12, L.list_y + 12,
			"No KPX features match your current category/search filter.", 0, col_muted);
	}
	else
	{
		for (i = 0; i < L.vis_rows; i++)
		{
			int idx = s_kpxm.scroll + i;
			int ry = L.list_y + i * L.row_h;
			int fidx;
			const kp_feature_t *f;
			qboolean selected;
			kpxrect_t r_pill, r_minus, r_val, r_plus;
			int ctrl_left = 0;
			char def_lbl[40];
			char srv_badge[48];
			int def_w, def_x, badge_w = 0, badge_x = 0;
			int label_x = L.list_x + 11;
			int max_lbl_chars;
			int text_y = ry + (L.row_h - 8) / 2;
			qboolean row_mod;

			if (idx >= s_kpxm.filtered_count)
				break;

			fidx = s_kpxm.filtered[idx];
			f = KP_FeatureGet (fidx);
			if (!f)
				continue;

			selected = (idx == s_kpxm.sel);

			/* Row background + marquee left & right antique-gold accent bars on selected row */
			if (selected)
			{
				re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, L.list_inner_w, L.row_h - 1,
					0.44f, 0.13f, 0.09f, 0.93f);
				re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, L.list_inner_w, 1,
					0.88f, 0.67f, 0.27f, 0.92f);
				re.DrawFillRGBAlpha (L.list_x + 1, ry + L.row_h - 1, L.list_inner_w, 1,
					0.72f, 0.52f, 0.20f, 0.85f);
				re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, 3, L.row_h - 1,
					0.96f, 0.76f, 0.30f, 0.98f);
				if (L.list_inner_w >= 16)
					re.DrawFillRGBAlpha (L.list_x + 1 + L.list_inner_w - 3, ry + 1, 3, L.row_h - 1,
						0.96f, 0.76f, 0.30f, 0.98f);
			}
			else if (i & 1)
			{
				re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, L.list_inner_w, L.row_h - 1,
					0.095f, 0.080f, 0.065f, 0.62f);
			}

			/* Compute right-aligned control rects */
			KPXM_GetRowControlRects (&L, ry, KP_FeatureIsNumeric (f), step,
				&r_pill, &r_minus, &r_val, &r_plus, &ctrl_left);

			row_mod = (active_preset == KP_PRESET_CUSTOM
				&& KP_Menu_FeatureDiffersFromPreset (&s_kpxm.prof, fidx, disp_preset)) ? true : false;

			/* Crisp brass pip in left gutter when this feature differs from the base preset */
			if (row_mod)
				re.DrawFillRGBAlpha (L.list_x + 5, text_y + 2, 3, 3, 0.96f, 0.76f, 0.30f, 0.96f);

			/* Italic default indicator right beside the control (with 3px extra right slant clearance) */
			KP_Menu_FormatDefaultLabel (f, disp_preset, def_lbl, sizeof(def_lbl));
			def_w = (int)strlen (def_lbl) * step;
			def_x = ctrl_left - def_w - 11;

			/* Optional [srv:<val>] or [next launch] badge left of the default indicator */
			srv_badge[0] = 0;
			if (KP_FeatureIsServerOpt (f))
			{
				char rem[32];
				if (remote_kpx && KP_OptGetRemote (f->cvar, rem, sizeof(rem)) && rem[0])
					Com_sprintf (srv_badge, sizeof(srv_badge), "[srv:%s]", rem);
				else if (remote_non_kpx)
					Com_sprintf (srv_badge, sizeof(srv_badge), "%s",
						KP_FeatureIsNumeric (f) ? "[srv:def]" : "[srv:off]");
			}
			else if (KPXM_IsStartupPendingDiff (fidx))
			{
				Com_sprintf (srv_badge, sizeof(srv_badge), "[next launch]");
			}

			if (srv_badge[0])
			{
				badge_w = (int)strlen (srv_badge) * step + 6;
				badge_x = def_x - badge_w - 8;
				KPXM_DrawBox (badge_x, ry + 2, badge_w, L.row_h - 4,
					0.22f, 0.145f, 0.065f, 0.88f, 0.70f, 0.48f, 0.20f, 0.82f);
				KPXM_DrawText (badge_x + 3, text_y, srv_badge, 0, col_amber);
			}

			/* Feature label ellipsized cleanly so it NEVER overlaps badge or default indicator */
			{
				int lbl_right = (badge_w > 0 ? badge_x : def_x) - 8;
				max_lbl_chars = (lbl_right - label_x) / step;
				if (max_lbl_chars < 6)
					max_lbl_chars = 6;
				KPXM_DrawTextEllipsis (label_x, text_y, f->label, max_lbl_chars,
					selected ? col_gold : col_white);
			}

			/* Draw real italic darker muted default label (warm amber tint if modified from preset) */
			KPXM_DrawTextItalic (def_x, text_y, def_lbl, 0,
				row_mod ? col_amber : (selected ? col_def_sel : col_def_norm));

			/* Draw right-aligned control: numeric stepper or bool ON/OFF pill */
			if (KP_FeatureIsNumeric (f))
			{
				char vbuf[32];
				float cur_v = KP_ProfileGetFloat (&s_kpxm.prof, fidx);
				qboolean m_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, r_minus);
				qboolean p_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, r_plus);
				int vtx;

				if (!Q_stricmp ((char *)f->cvar, "cl_autorecord") || !Q_stricmp ((char *)f->cvar, "sv_autorecord"))
				{
					int cap_v = (int)cur_v;
					if (cap_v == 0)
						Com_sprintf (vbuf, sizeof(vbuf), "OFF");
					else if (cap_v < 0)
						Com_sprintf (vbuf, sizeof(vbuf), "NO CAP");
					else
						Com_sprintf (vbuf, sizeof(vbuf), "%d", cap_v);
				}
				else
					KP_FormatFloat (cur_v, vbuf, sizeof(vbuf));

				KPXM_DrawBox (r_minus.x, r_minus.y, r_minus.w, r_minus.h,
					m_hov ? 0.34f : 0.16f, m_hov ? 0.23f : 0.12f, m_hov ? 0.095f : 0.085f, 0.94f,
					m_hov ? 0.94f : 0.58f, m_hov ? 0.72f : 0.43f, m_hov ? 0.28f : 0.21f, 0.92f);
				KPXM_DrawText (r_minus.x + (r_minus.w - step) / 2, r_minus.y + 3, "-", 1,
					m_hov ? col_gold : col_white);

				KPXM_DrawBox (r_val.x, r_val.y, r_val.w, r_val.h,
					0.045f, 0.038f, 0.030f, 0.96f,
					s_kpxm.prof.has_custom[fidx] ? 0.76f : 0.38f,
					s_kpxm.prof.has_custom[fidx] ? 0.56f : 0.30f,
					0.19f, 0.88f);
				vtx = r_val.x + (r_val.w - (int)strlen (vbuf) * step) / 2;
				if (vtx < r_val.x + 2) vtx = r_val.x + 2;
				KPXM_DrawTextEllipsis (vtx, r_val.y + 3, vbuf, (r_val.w - 4) / step,
					s_kpxm.prof.has_custom[fidx] ? col_gold : col_white);

				KPXM_DrawBox (r_plus.x, r_plus.y, r_plus.w, r_plus.h,
					p_hov ? 0.34f : 0.16f, p_hov ? 0.23f : 0.12f, p_hov ? 0.095f : 0.085f, 0.94f,
					p_hov ? 0.94f : 0.58f, p_hov ? 0.72f : 0.43f, p_hov ? 0.28f : 0.21f, 0.92f);
				KPXM_DrawText (r_plus.x + (r_plus.w - step) / 2, r_plus.y + 3, "+", 1,
					p_hov ? col_gold : col_white);
			}
			else
			{
				qboolean is_on = s_kpxm.prof.enabled[fidx] ? true : false;
				qboolean p_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, r_pill);
				const char *plbl = is_on ? "ON" : "OFF";
				int ptx = r_pill.x + (r_pill.w - (int)strlen (plbl) * step) / 2;

				if (is_on)
				{
					KPXM_DrawBox (r_pill.x, r_pill.y, r_pill.w, r_pill.h,
						p_hov ? 0.18f : 0.12f, p_hov ? 0.36f : 0.28f, p_hov ? 0.18f : 0.13f, 0.95f,
						p_hov ? 0.52f : 0.38f, p_hov ? 0.92f : 0.80f, p_hov ? 0.48f : 0.36f, 0.96f);
					KPXM_DrawText (ptx, r_pill.y + 3, plbl, 0, col_green);
				}
				else
				{
					KPXM_DrawBox (r_pill.x, r_pill.y, r_pill.w, r_pill.h,
						p_hov ? 0.20f : 0.11f, p_hov ? 0.15f : 0.095f, p_hov ? 0.10f : 0.080f, 0.92f,
						p_hov ? 0.78f : 0.36f, p_hov ? 0.58f : 0.30f, p_hov ? 0.25f : 0.22f, 0.86f);
					KPXM_DrawText (ptx, r_pill.y + 3, plbl, 0, p_hov ? col_white : col_muted);
				}
			}
		}

		/* Draggable / clickable proportional scrollbar */
		if (L.has_sb)
		{
			qboolean sb_hov = s_kpxm.drag_sb
				|| (s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, L.sb_track));

			re.DrawFillRGBAlpha (L.sb_track.x, L.sb_track.y, L.sb_track.w, L.sb_track.h,
				0.12f, 0.098f, 0.078f, 0.90f);
			re.DrawFillRGBAlpha (L.sb_thumb.x, L.sb_thumb.y, L.sb_thumb.w, L.sb_thumb.h,
				sb_hov ? 0.92f : 0.76f, sb_hov ? 0.70f : 0.56f, sb_hov ? 0.30f : 0.24f, 0.96f);
		}
	}

	/* Footer info panel */
	KPXM_DrawBox (L.footer_box.x, L.footer_box.y, L.footer_box.w, L.footer_box.h,
		0.105f, 0.085f, 0.065f, 0.95f,
		0.52f, 0.39f, 0.20f, 0.88f);

	{
		const kp_feature_t *sel_f = (s_kpxm.filtered_count > 0 && s_kpxm.sel >= 0 && s_kpxm.sel < s_kpxm.filtered_count)
			? KP_FeatureGet (s_kpxm.filtered[s_kpxm.sel]) : NULL;
		int fx = L.footer_box.x + 8;
		int desc_chars = (L.footer_box.w - 16) / step;
		int fy = L.footer_box.y;

		if (sel_f)
		{
			char lines[2][KP_MENU_WRAP_LINE_LEN];
			int nlines = KP_Menu_WrapText (sel_f->description, desc_chars, lines, 2);
			char meta[256];
			const char *apply_lbl = KP_Menu_ApplyDisplayLabel (sel_f->apply);
			const float *apply_col = (sel_f->apply == KP_APPLY_LIVE) ? col_green
				: (sel_f->apply == KP_APPLY_STARTUP) ? col_red : col_amber;
			int mx_cur = fx;
			int meta_max_x = L.footer_box.x + L.footer_box.w - 8;

			if (nlines >= 1)
				KPXM_DrawText (fx, fy + 4, lines[0], desc_chars, col_white);
			if (nlines >= 2)
				KPXM_DrawText (fx, fy + 15, lines[1], desc_chars, col_white);

			/* Metadata line: cvar + author credit + apply behavior + next-launch notice */
			Com_sprintf (meta, sizeof(meta), "%s", sel_f->cvar);
			KPXM_DrawText (mx_cur, fy + 29, meta, (meta_max_x - mx_cur) / step, col_gold);
			mx_cur += (int)strlen (meta) * step + 10;

			if (sel_f->contributor && sel_f->contributor[0] && mx_cur < meta_max_x - 30)
			{
				Com_sprintf (meta, sizeof(meta), "by %s", sel_f->contributor);
				KPXM_DrawTextEllipsis (mx_cur, fy + 29, meta, (meta_max_x - mx_cur) / step, col_muted);
				mx_cur += (int)strlen (meta) * step + 10;
			}

			if (mx_cur < meta_max_x - 30)
			{
				Com_sprintf (meta, sizeof(meta), "Apply: %s", apply_lbl);
				KPXM_DrawTextEllipsis (mx_cur, fy + 29, meta, (meta_max_x - mx_cur) / step, apply_col);
				mx_cur += (int)strlen (meta) * step + 10;
			}

			if ((sel_f->apply == KP_APPLY_STARTUP || s_kpxm.startup_toggled) && mx_cur < meta_max_x - 40)
			{
				KPXM_DrawTextEllipsis (mx_cur, fy + 29, "(Takes effect on next launch)",
					(meta_max_x - mx_cur) / step, col_amber);
			}
		}
		else
		{
			KPXM_DrawText (fx, fy + 10, "Select a feature to view its description, author credit, cvar, and apply behavior.",
				desc_chars, col_muted);
		}

		/* Bottom strip: toast or navigation hint + optional Apply Video/Audio Restart button */
		{
			const char *rlbl = KPXM_RestartButtonLabel ();
			int hint_right = rlbl ? (L.restart_btn.x - 10) : (L.footer_box.x + L.footer_box.w - 8);
			int hint_chars = (hint_right - fx) / step;

			if (hint_chars > 4)
			{
				if (s_kpxm.toast[0] && cls.realtime < s_kpxm.toast_until_ms)
					KPXM_DrawTextEllipsis (fx, fy + 44, s_kpxm.toast, hint_chars, col_gold);
				else if (s_kpxm.search_len > 0)
					KPXM_DrawTextEllipsis (fx, fy + 44,
						"Up/Down: Navigate   Enter: Toggle   Backspace: Edit   Esc: Clear Filter",
						hint_chars, col_dim);
				else
					KPXM_DrawTextEllipsis (fx, fy + 44,
						"/: Search   Up/Down: Scroll   Enter/Space: Toggle   Tab: Category   Esc: Close",
						hint_chars, col_dim);
			}

			if (rlbl && L.restart_btn.w > 0)
			{
				kpxrect_t rb = L.restart_btn;
				qboolean rb_hov = s_kpxm.cursor_valid && KPXM_PtInRect (s_kpxm.cursor_x, s_kpxm.cursor_y, rb);
				int rtx = rb.x + (rb.w - (int)strlen (rlbl) * step) / 2;

				KPXM_DrawBox (rb.x, rb.y, rb.w, rb.h,
					rb_hov ? 0.36f : 0.24f, rb_hov ? 0.22f : 0.14f, rb_hov ? 0.08f : 0.06f, 0.96f,
					rb_hov ? 0.98f : 0.90f, rb_hov ? 0.78f : 0.64f, rb_hov ? 0.30f : 0.22f, 0.98f);
				KPXM_DrawText (rtx, rb.y + 3, rlbl, 0, rb_hov ? col_white : col_gold);
			}
		}
	}

	/* Custom noir cursor when OS cursor is hidden (fullscreen) */
	if (s_kpxm.cursor_draw_custom && s_kpxm.cursor_valid)
		KPXM_DrawCursor ((int)s_kpxm.cursor_x, (int)s_kpxm.cursor_y);

	if (ui_s > 1.0f && re.Set2DScale)
		re.Set2DScale (1.0f);
}
