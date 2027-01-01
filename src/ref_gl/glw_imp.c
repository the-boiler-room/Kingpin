/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2026 The Community Kingpin contributors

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
/*
** GLW_IMP.C
**
** The window and GL context made with Win32 and wgl calls: the glimp_t table glimp_wgl (gl_local.h). It is the
** only one through GetRefAPI (the original kingpin.exe 1.21), and through GetRefAPIEx when the host does not
** offer SDL3 (glw_sdl.c).
*/
#define R_LOG_AREA	LA_VIDEO		// this file's prints are in this log area (R_Printf, gl_local.h)
#include <assert.h>
#include <windows.h>
#include "gl_local.h"
#include "gl_core.h"
#include "gl_glstate.h"
#include "glw_win.h"
#include "winquake.h"
#include "../engine/win32/resource.h"
#include "../engine/qcommon/kp_vidmode.h"

static qboolean s_modeChanged;	// a display mode change is in effect and must be undone
static qboolean s_cdsActive;	// CDS_FULLSCREEN is currently applied (false while Alt-Tabbed out)
static DEVMODE  s_savedDevMode;	// saved legacy fullscreen DEVMODE for Alt-Tab restore

glwstate_t glw_state;

// class name of the game window
#define	WINDOW_CLASS_NAME	"Kingpin"

// set-up and tear-down, defined below
static qboolean GLimp_InitGL (void);
static void GLimp_Shutdown_wgl( void );

static int GLW_WindowedStyle( void )
{
	int style = WINDOW_STYLE;
	if ( !ref_retail_host )		// window menu, close and minimize: kingpin.exe 1.21 does not run quit on close
		style |= WS_SYSMENU | WS_MINIMIZEBOX;
	if ( vid_nativefs->value )
		style |= WS_THICKFRAME | WS_MAXIMIZEBOX;	// resizable
	return style;
}

static int GLW_EnumDisplayModes( kp_vid_size_t *out, int max_out )
{
	DEVMODE dm;
	int i, j, count = 0;

	if ( !out || max_out <= 0 )
		return 0;

	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	for ( i = 0; EnumDisplaySettings( NULL, i, &dm ); i++ )
	{
		int w = (int)dm.dmPelsWidth;
		int h = (int)dm.dmPelsHeight;
		qboolean dup = false;

		if ( dm.dmBitsPerPel < 16 || w < 640 || h < 480 )
			continue;
		for ( j = 0; j < count; j++ )
		{
			if ( out[j].width == w && out[j].height == h )
			{
				dup = true;
				break;
			}
		}
		if ( !dup && count < max_out )
		{
			out[count].width = w;
			out[count].height = h;
			count++;
		}
	}
	return count;
}

static void GLW_GetPrimaryDesktopSize( int *out_w, int *out_h )
{
	DEVMODE dm;

	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	if ( EnumDisplaySettings( NULL, ENUM_REGISTRY_SETTINGS, &dm ) && dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480 )
	{
		*out_w = (int)dm.dmPelsWidth;
		*out_h = (int)dm.dmPelsHeight;
		return;
	}
	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	if ( EnumDisplaySettings( NULL, ENUM_CURRENT_SETTINGS, &dm ) && dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480 )
	{
		*out_w = (int)dm.dmPelsWidth;
		*out_h = (int)dm.dmPelsHeight;
		return;
	}
	*out_w = GetSystemMetrics( SM_CXSCREEN );
	*out_h = GetSystemMetrics( SM_CYSCREEN );
}

static void GLW_GetPrimaryMonitorRects( RECT *out_mon, RECT *out_work )
{
	POINT pt;
	HMONITOR hmon;
	MONITORINFO mi;

	pt.x = 0;
	pt.y = 0;
	hmon = MonitorFromPoint( pt, MONITOR_DEFAULTTOPRIMARY );
	memset( &mi, 0, sizeof( mi ) );
	mi.cbSize = sizeof( mi );
	if ( hmon && GetMonitorInfo( hmon, &mi )
		&& ( mi.rcMonitor.right - mi.rcMonitor.left ) >= 640
		&& ( mi.rcMonitor.bottom - mi.rcMonitor.top ) >= 480 )
	{
		*out_mon = mi.rcMonitor;
		*out_work = mi.rcWork;
		return;
	}

	out_mon->left = 0;
	out_mon->top = 0;
	out_mon->right = GetSystemMetrics( SM_CXSCREEN );
	out_mon->bottom = GetSystemMetrics( SM_CYSCREEN );
	if ( !SystemParametersInfo( SPI_GETWORKAREA, 0, out_work, 0 ) )
		*out_work = *out_mon;
}

static void GLW_GetMonitorRects( int hint_x, int hint_y, RECT *out_mon, RECT *out_work )
{
	POINT pt;
	HMONITOR hmon;
	MONITORINFO mi;

	pt.x = hint_x;
	pt.y = hint_y;
	hmon = MonitorFromPoint( pt, MONITOR_DEFAULTTONEAREST );
	memset( &mi, 0, sizeof( mi ) );
	mi.cbSize = sizeof( mi );
	if ( hmon && GetMonitorInfo( hmon, &mi )
		&& ( mi.rcMonitor.right - mi.rcMonitor.left ) >= 640
		&& ( mi.rcMonitor.bottom - mi.rcMonitor.top ) >= 480 )
	{
		*out_mon = mi.rcMonitor;
		*out_work = mi.rcWork;
		return;
	}

	GLW_GetPrimaryMonitorRects( out_mon, out_work );
}

static void GLW_FitWindowedToDisplay( int *pwidth, int *pheight )
{
	RECT mon, work, frame, win_rect;
	HMONITOR hmon;
	MONITORINFO mi;
	cvar_t *xposCvar, *yposCvar;
	kp_vid_size_t modes[128];
	int mode_count, style, frame_w, frame_h;
	int mon_w, mon_h, work_w, work_h;
	int req_w = *pwidth, req_h = *pheight;
	int fit_w = req_w, fit_h = req_h;

	style = GLW_WindowedStyle();
	frame.left = 0;
	frame.top = 0;
	frame.right = 640;
	frame.bottom = 480;
	AdjustWindowRect( &frame, style, FALSE );
	frame_w = ( frame.right - frame.left ) - 640;
	frame_h = ( frame.bottom - frame.top ) - 480;

	xposCvar = ri.Cvar_Get( "vid_xpos", "0", 0 );
	yposCvar = ri.Cvar_Get( "vid_ypos", "0", 0 );
	win_rect.left = (int)xposCvar->value;
	win_rect.top = (int)yposCvar->value;
	win_rect.right = win_rect.left + req_w + frame_w;
	win_rect.bottom = win_rect.top + req_h + frame_h;
	hmon = MonitorFromRect( &win_rect, MONITOR_DEFAULTTONULL );
	memset( &mi, 0, sizeof( mi ) );
	mi.cbSize = sizeof( mi );
	if ( hmon && GetMonitorInfo( hmon, &mi )
		&& ( mi.rcMonitor.right - mi.rcMonitor.left ) >= 640
		&& ( mi.rcMonitor.bottom - mi.rcMonitor.top ) >= 480 )
	{
		mon = mi.rcMonitor;
		work = mi.rcWork;
	}
	else
	{
		GLW_GetPrimaryMonitorRects( &mon, &work );
	}

	mon_w = mon.right - mon.left;
	mon_h = mon.bottom - mon.top;
	work_w = work.right - work.left;
	work_h = work.bottom - work.top;
	if ( req_w <= mon_w && req_h <= mon_h )
		return;

	mode_count = GLW_EnumDisplayModes( modes, 128 );
	if ( KP_VidMode_FitWindowed( modes, mode_count, req_w, req_h,
		mon_w, mon_h, work_w, work_h, frame_w, frame_h, &fit_w, &fit_h ) )
	{
		R_Printf( PRINT_ALL, "...windowed size %dx%d exceeds display %dx%d; using largest fitting mode %dx%d\n",
			req_w, req_h, mon_w, mon_h, fit_w, fit_h );
		*pwidth = fit_w;
		*pheight = fit_h;
	}
}


/*
** VID_CreateWindow
*/

qboolean VID_CreateWindow( int width, int height, qboolean fullscreen )
{
	WNDCLASSEX	windowClass;
	RECT		frame;
	cvar_t		*xposCvar, *yposCvar;
	int			style, exStyle;
	int			left, top, outerWidth, outerHeight;

	memset( &windowClass, 0, sizeof( windowClass ) );
	windowClass.cbSize        = sizeof( windowClass );
	windowClass.lpfnWndProc   = (WNDPROC)glw_state.wndproc;
	windowClass.hInstance     = glw_state.hInstance;
	windowClass.hIcon         = (HICON)LoadImage( glw_state.hInstance, MAKEINTRESOURCE( IDI_ICON1 ), IMAGE_ICON,
		GetSystemMetrics( SM_CXICON ), GetSystemMetrics( SM_CYICON ), LR_SHARED );
	windowClass.hIconSm       = (HICON)LoadImage( glw_state.hInstance, MAKEINTRESOURCE( IDI_ICON1 ), IMAGE_ICON,
		GetSystemMetrics( SM_CXSMICON ), GetSystemMetrics( SM_CYSMICON ), LR_SHARED );
	windowClass.hCursor       = LoadCursor( NULL, IDC_ARROW );
	windowClass.hbrBackground = (HBRUSH)GetStockObject( BLACK_BRUSH );
	windowClass.lpszClassName = WINDOW_CLASS_NAME;

	if ( !RegisterClassEx( &windowClass ) )
	{
		ri.Sys_Error( ERR_FATAL, "Couldn't register window class" );
		return false;
	}

	if ( fullscreen )
	{
		exStyle = 0;
		style = WS_POPUP | WS_VISIBLE;
	}
	else
	{
		exStyle = 0;
		style = GLW_WindowedStyle();
	}

	// outer size for the requested client area
	frame.left = 0;
	frame.top = 0;
	frame.right = width;
	frame.bottom = height;
	AdjustWindowRect( &frame, style, FALSE );
	outerWidth = frame.right - frame.left;
	outerHeight = frame.bottom - frame.top;

	if ( fullscreen )
	{
		left = 0;
		top = 0;
	}
	else
	{
		RECT mon, work, win_rect;
		HMONITOR hmon;
		MONITORINFO mi;
		int orig_left, orig_top;

		xposCvar = ri.Cvar_Get( "vid_xpos", "0", 0 );
		yposCvar = ri.Cvar_Get( "vid_ypos", "0", 0 );
		orig_left = left = (int)xposCvar->value;
		orig_top = top = (int)yposCvar->value;

		win_rect.left = left;
		win_rect.top = top;
		win_rect.right = left + outerWidth;
		win_rect.bottom = top + outerHeight;
		hmon = MonitorFromRect( &win_rect, MONITOR_DEFAULTTONULL );
		if ( !hmon )
		{
			/* CG2-02: saved vid_xpos/vid_ypos rect intersects zero active monitors
			   (e.g., unplugged secondary monitor or stale -32000 minimized position);
			   re-center cleanly onto the primary monitor's work area and heal cvars. */
			int work_w, work_h;

			GLW_GetPrimaryMonitorRects( &mon, &work );
			work_w = work.right - work.left;
			work_h = work.bottom - work.top;
			left = work.left + ( work_w - outerWidth ) / 2;
			top = work.top + ( work_h - outerHeight ) / 2;
			if ( left < work.left )
				left = work.left;
			if ( top < work.top )
				top = work.top;
			ri.Cvar_SetValue( "vid_xpos", (float)left );
			ri.Cvar_SetValue( "vid_ypos", (float)top );
			R_Printf( PRINT_ALL, "...saved window position (%d,%d) is off-screen; centering on primary monitor at (%d,%d)\n",
				orig_left, orig_top, left, top );
		}
		else
		{
			memset( &mi, 0, sizeof( mi ) );
			mi.cbSize = sizeof( mi );
			if ( GetMonitorInfo( hmon, &mi )
				&& ( mi.rcMonitor.right - mi.rcMonitor.left ) >= 640
				&& ( mi.rcMonitor.bottom - mi.rcMonitor.top ) >= 480 )
			{
				mon = mi.rcMonitor;
				work = mi.rcWork;
			}
			else
			{
				GLW_GetMonitorRects( left, top, &mon, &work );
			}
			KP_VidMode_ClampWindowPos( left, top, outerWidth, outerHeight,
				work.left, work.top, work.right, work.bottom, &left, &top );
		}
	}

	glw_state.hWnd = CreateWindowEx( exStyle, WINDOW_CLASS_NAME, "Kingpin", style,
		left, top, outerWidth, outerHeight, NULL, NULL, glw_state.hInstance, NULL );

	if ( !glw_state.hWnd )
	{
		ri.Sys_Error( ERR_FATAL, "Couldn't create window" );
		return false;
	}

	ShowWindow( glw_state.hWnd, SW_SHOW );
	UpdateWindow( glw_state.hWnd );

	if ( !GLimp_InitGL() )
	{
		R_Printf( PRINT_ALL, "VID_CreateWindow() - GLimp_InitGL failed\n" );
		return false;
	}

	SetForegroundWindow( glw_state.hWnd );
	SetFocus( glw_state.hWnd );

	// the sound and input systems need the new window
	ri.Vid_NewWindow( width, height );

	return true;
}


/*
** GLimp_SetMode_wgl
*/
static rserr_t GLimp_SetMode_wgl( int *pwidth, int *pheight, int mode, qboolean fullscreen )
{
	int width, height;
	const char *win_fs[] = { "W", "FS" };

	R_Printf ( PRINT_DEVELOPER, "Initializing OpenGL display\n");

	R_Printf (PRINT_ALL, "...setting mode %d:", mode );

	if ( !ri.Vid_GetModeInfo( &width, &height, mode ) )
	{
		R_Printf ( PRINT_ALL, " invalid mode\n" );
		return rserr_invalid_mode;
	}

	R_Printf ( PRINT_ALL, " %d %d %s\n", width, height, win_fs[fullscreen] );

	// destroy the existing window
	if (glw_state.hWnd)
	{
		GLimp_Shutdown_wgl ();
	}

	// vid_nativefs: fullscreen takes the desktop's own resolution and the display mode is never touched
	if ( fullscreen && vid_nativefs->value )
	{
		DEVMODE ddm;

		memset( &ddm, 0, sizeof( ddm ) );
		ddm.dmSize = sizeof( ddm );
		if ( EnumDisplaySettings( NULL, ENUM_CURRENT_SETTINGS, &ddm ) && ddm.dmPelsWidth && ddm.dmPelsHeight )
		{
			width = ddm.dmPelsWidth;
			height = ddm.dmPelsHeight;
		}
		else
		{
			width = GetSystemMetrics( SM_CXSCREEN );
			height = GetSystemMetrics( SM_CYSCREEN );
		}
		R_Printf ( PRINT_ALL, "...desktop fullscreen %d %d\n", width, height );

		*pwidth = width;
		*pheight = height;
		gl_state.fullscreen = true;
		if ( !VID_CreateWindow( width, height, true ) )
			return rserr_invalid_mode;
		return rserr_ok;
	}

	// do a CDS if needed
	if ( fullscreen )
	{
		DEVMODE dm;

		R_Printf ( PRINT_ALL, "...attempting fullscreen\n" );

		memset( &dm, 0, sizeof( dm ) );

		dm.dmSize = sizeof( dm );

		dm.dmPelsWidth  = width;
		dm.dmPelsHeight = height;
		dm.dmFields     = DM_PELSWIDTH | DM_PELSHEIGHT;

		if ( gl_bitdepth->value != 0 )
		{
			dm.dmBitsPerPel = gl_bitdepth->value;
			dm.dmFields |= DM_BITSPERPEL;
			R_Printf ( PRINT_ALL, "...using gl_bitdepth of %d\n", ( int ) gl_bitdepth->value );
		}
		else
		{
			HDC hdc = GetDC( NULL );
			int bitspixel = GetDeviceCaps( hdc, BITSPIXEL );

			R_Printf ( PRINT_ALL, "...using desktop display depth of %d\n", bitspixel );

			ReleaseDC( 0, hdc );
		}

		R_Printf ( PRINT_ALL, "...calling CDS: " );
		if ( ChangeDisplaySettings( &dm, CDS_FULLSCREEN ) == DISP_CHANGE_SUCCESSFUL )
		{
			s_modeChanged = true;
			s_cdsActive = true;
			s_savedDevMode = dm;
			*pwidth = width;
			*pheight = height;

			gl_state.fullscreen = true;

			R_Printf ( PRINT_ALL, "ok\n" );

			if ( !VID_CreateWindow (width, height, true) )
				return rserr_invalid_mode;

			return rserr_ok;
		}
		else
		{
			kp_vid_size_t modes[128];
			int mode_count, desk_w = 0, desk_h = 0, cap_w, cap_h, fit_w = 0, fit_h = 0;

			*pwidth = width;
			*pheight = height;

			R_Printf ( PRINT_ALL, "failed\n" );

			/* Step down to the largest monitor-supported fullscreen mode that fits before
			   dropping out of fullscreen (e.g. saved 2560x1440 launched on a 1920x1080 display). */
			GLW_GetPrimaryDesktopSize( &desk_w, &desk_h );
			mode_count = GLW_EnumDisplayModes( modes, 128 );
			cap_w = ( desk_w >= 640 && ( width > desk_w || height > desk_h ) ) ? desk_w : width;
			cap_h = ( desk_h >= 480 && ( width > desk_w || height > desk_h ) ) ? desk_h : height;
			if ( ( !KP_VidMode_PickLargestFitting( modes, mode_count, width, height, cap_w, cap_h, &fit_w, &fit_h )
				|| ( fit_w == width && fit_h == height ) ) && desk_w >= 640 && desk_h >= 480 )
			{
				KP_VidMode_PickLargestFitting( modes, mode_count, width, height, desk_w, desk_h, &fit_w, &fit_h );
			}
			if ( fit_w >= 640 && fit_h >= 480 && ( fit_w != width || fit_h != height ) )
			{
				dm.dmPelsWidth  = fit_w;
				dm.dmPelsHeight = fit_h;
				dm.dmFields     = DM_PELSWIDTH | DM_PELSHEIGHT;
				if ( gl_bitdepth->value != 0 )
				{
					dm.dmBitsPerPel = gl_bitdepth->value;
					dm.dmFields |= DM_BITSPERPEL;
				}
				R_Printf ( PRINT_ALL, "...mode %dx%d unsupported; trying largest fitting fullscreen %dx%d: ",
					width, height, fit_w, fit_h );
				if ( ChangeDisplaySettings( &dm, CDS_FULLSCREEN ) == DISP_CHANGE_SUCCESSFUL )
				{
					s_modeChanged = true;
					s_cdsActive = true;
					s_savedDevMode = dm;
					*pwidth = fit_w;
					*pheight = fit_h;
					gl_state.fullscreen = true;
					R_Printf ( PRINT_ALL, "ok\n" );
					if ( !VID_CreateWindow (fit_w, fit_h, true) )
						return rserr_invalid_mode;
					return rserr_ok;
				}
				R_Printf ( PRINT_ALL, "failed\n" );
			}

			R_Printf ( PRINT_ALL, "...calling CDS assuming dual monitors:" );

			dm.dmPelsWidth = width * 2;
			dm.dmPelsHeight = height;
			dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;

			if ( gl_bitdepth->value != 0 )
			{
				dm.dmBitsPerPel = gl_bitdepth->value;
				dm.dmFields |= DM_BITSPERPEL;
			}

			/*
			** our first CDS failed, so maybe we're running on some weird dual monitor
			** system 
			*/
			if ( ChangeDisplaySettings( &dm, CDS_FULLSCREEN ) != DISP_CHANGE_SUCCESSFUL )
			{
				R_Printf ( PRINT_ALL, " failed\n" );

				R_Printf ( PRINT_ALL, "...setting windowed mode\n" );

				ChangeDisplaySettings( 0, 0 );
				s_modeChanged = false;
				s_cdsActive = false;

				GLW_FitWindowedToDisplay( &width, &height );
				*pwidth = width;
				*pheight = height;
				gl_state.fullscreen = false;
				if ( !VID_CreateWindow (width, height, false) )
					return rserr_invalid_mode;
				return rserr_invalid_fullscreen;
			}
			else
			{
				s_modeChanged = true;
				s_cdsActive = true;
				s_savedDevMode = dm;
				R_Printf ( PRINT_ALL, " ok\n" );
				if ( !VID_CreateWindow (width, height, true) )
					return rserr_invalid_mode;

				gl_state.fullscreen = true;
				return rserr_ok;
			}
		}
	}
	else
	{
		cvar_t *cv_vr = ri.Cvar_Get( "vr_enable", "0", CVAR_ARCHIVE );
		cvar_t *cv_vr_fb = ri.Cvar_Get( "_vr_fallback", "0", 0 );
		qboolean vr_mirror_want = ( cv_vr && cv_vr->value != 0.0f && !( cv_vr_fb && cv_vr_fb->value != 0.0f ) );

		R_Printf ( PRINT_ALL, "...setting windowed mode\n" );

		if ( s_modeChanged )
		{
			if ( s_cdsActive )
				ChangeDisplaySettings( 0, 0 );
			s_modeChanged = false;
			s_cdsActive = false;
		}

		if ( vr_mirror_want )
		{
			/* Size the VR desktop mirror comfortably inside the monitor work area (preserving saved vid_size) */
			RECT mon, work, frame;
			cvar_t *xposCvar = ri.Cvar_Get( "vid_xpos", "0", 0 );
			cvar_t *yposCvar = ri.Cvar_Get( "vid_ypos", "0", 0 );
			int max_w, max_h, frame_w, frame_h;

			GLW_GetMonitorRects( (int)xposCvar->value, (int)yposCvar->value, &mon, &work );
			frame.left = 0; frame.top = 0; frame.right = 640; frame.bottom = 480;
			AdjustWindowRect( &frame, GLW_WindowedStyle(), FALSE );
			frame_w = ( frame.right - frame.left ) - 640;
			frame_h = ( frame.bottom - frame.top ) - 480;
			max_w = ( work.right - work.left ) - frame_w - 32;
			max_h = ( work.bottom - work.top ) - frame_h - 32;
			if ( max_w > 1600 ) max_w = 1600;
			if ( max_h > 900 )  max_h = 900;
			if ( width > max_w || height > max_h )
			{
				if ( max_w >= 1600 && max_h >= 900 )
				{
					width = 1600;
					height = 900;
				}
				else if ( max_w >= 1280 && max_h >= 720 )
				{
					width = 1280;
					height = 720;
				}
				else
				{
					GLW_FitWindowedToDisplay( &width, &height );
				}
				ri.Cvar_Set( "_vr_mode_applied", "1" );
				R_Printf( PRINT_ALL, "...VR mirror window sized to %dx%d\n", width, height );
			}
		}
		else
		{
			GLW_FitWindowedToDisplay( &width, &height );
		}
		*pwidth = width;
		*pheight = height;
		gl_state.fullscreen = false;
		if ( !VID_CreateWindow (width, height, false) )
			return rserr_invalid_mode;
	}

	return rserr_ok;
}

/*
** GLimp_CheckResize_wgl
**
** Windowed mode with vid_nativefs: the window can be resized by dragging its edges; the render size follows
** the client area (no new context), and vid_size remembers it.
*/
static void GLimp_CheckResize_wgl( void )
{
	RECT r;

	if ( !glw_state.hWnd || gl_state.fullscreen || !vid_nativefs->value )
		return;
	if ( IsIconic( glw_state.hWnd ) )
		return;

	GetClientRect( glw_state.hWnd, &r );
	R_WindowResized( r.right - r.left, r.bottom - r.top );
}

/*
** GLimp_Shutdown_wgl
**
** This routine does all OS specific shutdown procedures for the OpenGL
** subsystem.  Under OpenGL this means NULLing out the current DC and
** HGLRC, deleting the rendering context, and releasing the DC acquired
** for the window.  The state structure is also nulled out.
**
*/
static void GLimp_Shutdown_wgl( void )
{
	if ( qwglMakeCurrent && !qwglMakeCurrent( NULL, NULL ) )
		R_Printf ( PRINT_ALL, "ref_gl::R_Shutdown() - wglMakeCurrent failed\n");
	if ( glw_state.hGLRC )
	{
		if (  qwglDeleteContext && !qwglDeleteContext( glw_state.hGLRC ) )
			R_Printf ( PRINT_ALL, "ref_gl::R_Shutdown() - wglDeleteContext failed\n");
		glw_state.hGLRC = NULL;
	}
	if (glw_state.hDC)
	{
		if ( !ReleaseDC( glw_state.hWnd, glw_state.hDC ) )
			R_Printf ( PRINT_ALL, "ref_gl::R_Shutdown() - ReleaseDC failed\n" );
		glw_state.hDC   = NULL;
	}
	if (glw_state.hWnd)
	{
		DestroyWindow (	glw_state.hWnd );
		glw_state.hWnd = NULL;
	}

	if ( glw_state.log_fp )
	{
		fclose( glw_state.log_fp );
		glw_state.log_fp = 0;
	}

	UnregisterClass (WINDOW_CLASS_NAME, glw_state.hInstance);

	if ( s_modeChanged )
	{
		if ( s_cdsActive )
			ChangeDisplaySettings( 0, 0 );
		s_modeChanged = false;
		s_cdsActive = false;
	}
	gl_state.fullscreen = false;
}


/*
** GLimp_Init_wgl
**
** This routine is responsible for initializing the OS specific portions
** of OpenGL.  Under Win32 this means dealing with the pixelformats and
** doing the wgl interface stuff.
*/
static qboolean GLimp_Init_wgl( void *hinstance, void *wndproc )
{
	glw_state.hInstance = ( HINSTANCE ) hinstance;
	glw_state.wndproc = wndproc;

	return true;
}

/*
** GLimp_ChooseMSAAFormat
**
** Multisampling needs a pixel format chosen with wglChoosePixelFormatARB, which only exists once some OpenGL
** context is current. So: a throw-away window with an ordinary pixel format and context, ask it for
** WGL_ARB_multisample and the format, destroy it again. Returns 0 when unsupported (the caller then
** uses the ordinary format).
*/
#define WGL_DRAW_TO_WINDOW_ARB		0x2001
#define WGL_ACCELERATION_ARB		0x2003
#define WGL_SUPPORT_OPENGL_ARB		0x2010
#define WGL_DOUBLE_BUFFER_ARB		0x2011
#define WGL_PIXEL_TYPE_ARB			0x2013
#define WGL_COLOR_BITS_ARB			0x2014
#define WGL_DEPTH_BITS_ARB			0x2022
#define WGL_STENCIL_BITS_ARB		0x2023
#define WGL_FULL_ACCELERATION_ARB	0x2027
#define WGL_TYPE_RGBA_ARB			0x202B
#define WGL_SAMPLE_BUFFERS_ARB		0x2041
#define WGL_SAMPLES_ARB				0x2042

static int GLimp_ChooseMSAAFormat( int samples, int *got )
{
	WNDCLASS wc;
	HWND hwnd;
	HDC hdc;
	HGLRC rc;
	PIXELFORMATDESCRIPTOR pfd;
	int pf, result = 0;
	BOOL (WINAPI *pChoose)( HDC, const int *, const FLOAT *, UINT, int *, UINT * ) = NULL;
	const char *(WINAPI *pExt)( HDC ) = NULL;
	const char *ext;

	*got = 0;
	if ( !qwglGetProcAddress || !qwglCreateContext || !qwglMakeCurrent || !qwglDeleteContext )
		return 0;

	memset( &wc, 0, sizeof( wc ) );
	wc.lpfnWndProc = DefWindowProc;
	wc.hInstance = glw_state.hInstance;
	wc.lpszClassName = "KingpinMSAAProbe";
	if ( !RegisterClass( &wc ) )
		return 0;

	hwnd = CreateWindowEx( 0, wc.lpszClassName, "", WS_POPUP, 0, 0, 16, 16, NULL, NULL, glw_state.hInstance, NULL );
	if ( !hwnd )
	{
		UnregisterClass( wc.lpszClassName, glw_state.hInstance );
		return 0;
	}
	hdc = GetDC( hwnd );

	memset( &pfd, 0, sizeof( pfd ) );
	pfd.nSize = sizeof( pfd );
	pfd.nVersion = 1;
	pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
	pfd.iPixelType = PFD_TYPE_RGBA;
	pfd.cColorBits = 24;
	pfd.cDepthBits = 24;
	pfd.iLayerType = PFD_MAIN_PLANE;

	pf = ChoosePixelFormat( hdc, &pfd );
	if ( pf && SetPixelFormat( hdc, pf, &pfd ) && ( rc = qwglCreateContext( hdc ) ) != NULL )
	{
		if ( qwglMakeCurrent( hdc, rc ) )
		{
			pExt = ( const char *(WINAPI *)( HDC ) ) qwglGetProcAddress( "wglGetExtensionsStringARB" );
			pChoose = ( BOOL (WINAPI *)( HDC, const int *, const FLOAT *, UINT, int *, UINT * ) ) qwglGetProcAddress( "wglChoosePixelFormatARB" );
			ext = pExt ? pExt( hdc ) : NULL;

			if ( pChoose && ext && GLC_NameInList( ext, "WGL_ARB_multisample" ) )
			{
				int s;

				for ( s = samples; s >= 2 && !result; s /= 2 )
				{
					int stencil;

					for ( stencil = 8; stencil >= 0 && !result; stencil -= 8 )
					{
						const int attribs[] =
						{
							WGL_DRAW_TO_WINDOW_ARB, 1, WGL_SUPPORT_OPENGL_ARB, 1, WGL_DOUBLE_BUFFER_ARB, 1,
							WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB, WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
							WGL_COLOR_BITS_ARB, 24, WGL_DEPTH_BITS_ARB, 24, WGL_STENCIL_BITS_ARB, stencil,
							WGL_SAMPLE_BUFFERS_ARB, 1, WGL_SAMPLES_ARB, s, 0, 0
						};
						int fmt = 0;
						UINT n = 0;

						if ( pChoose( hdc, attribs, NULL, 1, &fmt, &n ) && n > 0 && fmt > 0 )
						{
							result = fmt;
							*got = s;
						}
					}
				}
			}
			qwglMakeCurrent( NULL, NULL );
		}
		qwglDeleteContext( rc );
	}

	ReleaseDC( hwnd, hdc );
	DestroyWindow( hwnd );
	UnregisterClass( wc.lpszClassName, glw_state.hInstance );
	return result;
}

static qboolean GLimp_InitGL (void)
{
    PIXELFORMATDESCRIPTOR pfd = 
	{
		sizeof(PIXELFORMATDESCRIPTOR),	// size of this pfd
		1,								// version number
		PFD_DRAW_TO_WINDOW |			// support window
		PFD_SUPPORT_OPENGL |			// support OpenGL
		PFD_DOUBLEBUFFER,				// double buffered
		PFD_TYPE_RGBA,					// RGBA type
		24,								// 24-bit color depth
		0, 0, 0, 0, 0, 0,				// color bits ignored
		0,								// no alpha buffer
		0,								// shift bit ignored
		0,								// no accumulation buffer
		0, 0, 0, 0, 					// accum bits ignored
		24,								// 24-bit z-buffer
		8,								// 8-bit stencil buffer (the model shadows draw once per pixel; none is no failure)
		0,								// no auxiliary buffer
		PFD_MAIN_PLANE,					// main layer
		0,								// reserved
		0, 0, 0							// layer masks ignored
    };
    int  pixelformat;
	cvar_t *stereo;
	
	stereo = ri.Cvar_Get( "cl_stereo", "0", 0 );

	/*
	** set PFD_STEREO if necessary
	*/
	if ( stereo->value != 0 )
	{
		R_Printf ( PRINT_ALL, "...attempting to use stereo\n" );
		pfd.dwFlags |= PFD_STEREO;
		gl_state.stereo_enabled = true;
	}
	else
	{
		gl_state.stereo_enabled = false;
	}

	/*
	** figure out if we're running on a minidriver or not
	*/
	if ( strstr( gl_driver->string, "opengl32" ) != 0 )
		glw_state.minidriver = false;
	else
		glw_state.minidriver = true;

	/*
	** Get a DC for the specified window
	*/
	if ( glw_state.hDC != NULL )
		R_Printf ( PRINT_ALL, "GLimp_Init() - non-NULL DC exists\n" );

    if ( ( glw_state.hDC = GetDC( glw_state.hWnd ) ) == NULL )
	{
		R_Printf ( PRINT_ALL, "GLimp_Init() - GetDC failed\n" );
		return false;
	}

	if ( glw_state.minidriver )
	{
		if ( (pixelformat = qwglChoosePixelFormat( glw_state.hDC, &pfd)) == 0 )
		{
			R_Printf (PRINT_ALL, "GLimp_Init() - qwglChoosePixelFormat failed\n");
			return false;
		}
		if ( qwglSetPixelFormat( glw_state.hDC, pixelformat, &pfd) == FALSE )
		{
			R_Printf (PRINT_ALL, "GLimp_Init() - qwglSetPixelFormat failed\n");
			return false;
		}
		qwglDescribePixelFormat( glw_state.hDC, pixelformat, sizeof( pfd ), &pfd );
	}
	else
	{
		int msaa_samples = 0, msaa_got = 0, msaa_format = 0;
		cvar_t *cv_vr = ri.Cvar_Get( "vr_enable", "0", CVAR_ARCHIVE );
		cvar_t *cv_vr_fb = ri.Cvar_Get( "_vr_fallback", "0", 0 );
		qboolean vr_mirror_want = ( cv_vr && cv_vr->value != 0.0f && !( cv_vr_fb && cv_vr_fb->value != 0.0f ) );

		/* In VR mode, 3D renders to OpenXR swapchain FBOs and the desktop window is only a 2D mirror blit;
		   skip creating a probe WGL context + MSAA default backbuffer on the mirror window. */
		if ( gl_multisample->value >= 2 && vr_mirror_want )
		{
			ri.Cvar_Set( "_vr_mode_applied", "1" );
		}
		if ( gl_multisample->value >= 2 && !vr_mirror_want )
		{
			msaa_samples = (int) gl_multisample->value;
			if ( msaa_samples > 16 )
				msaa_samples = 16;
			msaa_format = GLimp_ChooseMSAAFormat( msaa_samples, &msaa_got );
			if ( msaa_format )
			{
				R_Printf ( PRINT_ALL, "...using %dx multisampling (pixel format %d)\n", msaa_got, msaa_format );
				r_logstats.msaa = msaa_got;	// gl_logstats.c
			}
			else
				RLOGF (LA_VIDEO, LL_WARN, "WARNING: multisampling not available, using the ordinary pixel format\n" );	// was a "..." line (debug)
		}

		if ( msaa_format )
			pixelformat = msaa_format;
		else if ( ( pixelformat = ChoosePixelFormat( glw_state.hDC, &pfd)) == 0 )
		{
			R_Printf (PRINT_ALL, "GLimp_Init() - ChoosePixelFormat failed\n");
			return false;
		}
		if ( SetPixelFormat( glw_state.hDC, pixelformat, &pfd) == FALSE )
		{
			R_Printf (PRINT_ALL, "GLimp_Init() - SetPixelFormat failed\n");
			return false;
		}
		DescribePixelFormat( glw_state.hDC, pixelformat, sizeof( pfd ), &pfd );
	}

	/*
	** report if stereo is desired but unavailable
	*/
	if ( !( pfd.dwFlags & PFD_STEREO ) && ( stereo->value != 0 ) ) 
	{
		RLOGF (LA_VIDEO, LL_WARN, "WARNING: failed to select stereo pixel format\n" );	// was a "..." line (debug)
		ri.Cvar_SetValue( "cl_stereo", 0 );
		gl_state.stereo_enabled = false;
	}

	/*
	** startup the OpenGL subsystem by creating a context and making
	** it current
	*/
	if ( ( glw_state.hGLRC = qwglCreateContext( glw_state.hDC ) ) == 0 )
	{
		R_Printf (PRINT_ALL, "GLimp_Init() - qwglCreateContext failed\n");

		goto fail;
	}

    if ( !qwglMakeCurrent( glw_state.hDC, glw_state.hGLRC ) )
	{
		R_Printf (PRINT_ALL, "GLimp_Init() - qwglMakeCurrent failed\n");

		goto fail;
	}

	/*
	** print out PFD specifics 
	*/
	R_Printf ( PRINT_DEVELOPER, "GL PFD: color(%d-bits) Z(%d-bit) stencil(%d-bit)\n", ( int ) pfd.cColorBits, ( int ) pfd.cDepthBits, ( int ) pfd.cStencilBits );
	RLOG (LA_VIDEO, LL_DEBUG, "video.pixelformat", "colour=%d depth=%d stencil=%d samples=%d stereo=%d",
		( int ) pfd.cColorBits, ( int ) pfd.cDepthBits, ( int ) pfd.cStencilBits, r_logstats.msaa, gl_state.stereo_enabled ? 1 : 0 );

	return true;

fail:
	if ( glw_state.hGLRC )
	{
		qwglDeleteContext( glw_state.hGLRC );
		glw_state.hGLRC = NULL;
	}

	if ( glw_state.hDC )
	{
		ReleaseDC( glw_state.hWnd, glw_state.hDC );
		glw_state.hDC = NULL;
	}
	return false;
}

/*
** GLimp_EndFrame_wgl
**
** Swaps the buffers.
*/
static void GLimp_EndFrame_wgl (void)
{
	GLS_FlushPending ();
#ifndef NDEBUG
	int		err;

	// only in debug builds. The result only fed this assert, and glGetError can make the
	// driver's worker thread synchronise every frame.
	err = qglGetError();
	assert( err == GL_NO_ERROR );
#endif

	if ( stricmp( gl_drawbuffer->string, "GL_BACK" ) == 0 )
	{
		if ( !qwglSwapBuffers( glw_state.hDC ) )
			ri.Sys_Error( ERR_FATAL, "GLimp_EndFrame() - SwapBuffers() failed!\n" );
	}
}

/*
** GLimp_AppActivate_wgl
*/
static void GLimp_AppActivate_wgl( qboolean active )
{
	if ( !glw_state.hWnd )
		return;

	if ( active )
	{
		if ( gl_state.fullscreen && s_modeChanged && !s_cdsActive )
		{
			DEVMODE cur;
			qboolean need_cds = true;

			memset( &cur, 0, sizeof( cur ) );
			cur.dmSize = sizeof( cur );
			if ( EnumDisplaySettings( NULL, ENUM_CURRENT_SETTINGS, &cur )
				&& cur.dmPelsWidth == s_savedDevMode.dmPelsWidth
				&& cur.dmPelsHeight == s_savedDevMode.dmPelsHeight
				&& ( !( s_savedDevMode.dmFields & DM_BITSPERPEL ) || cur.dmBitsPerPel == s_savedDevMode.dmBitsPerPel ) )
			{
				need_cds = false;
			}
			if ( !need_cds || ChangeDisplaySettings( &s_savedDevMode, CDS_FULLSCREEN ) == DISP_CHANGE_SUCCESSFUL )
				s_cdsActive = true;
		}
		if ( IsIconic( glw_state.hWnd ) )
			ShowWindow( glw_state.hWnd, SW_RESTORE );
		if ( IsIconic( glw_state.hWnd ) )
			return;
		if ( gl_state.fullscreen && s_modeChanged )
			SetWindowPos( glw_state.hWnd, HWND_TOP, 0, 0,
				(int)s_savedDevMode.dmPelsWidth, (int)s_savedDevMode.dmPelsHeight,
				SWP_NOACTIVATE | SWP_SHOWWINDOW );

		if ( glw_state.hDC && glw_state.hGLRC && qwglMakeCurrent )
		{
			if ( !qwglMakeCurrent( glw_state.hDC, glw_state.hGLRC ) )
				R_Printf( PRINT_ALL, "GLimp_AppActivate: wglMakeCurrent failed\n" );
		}
		R_OnContextRestore ();
	}
	else
	{
		// always drop WS_EX_TOPMOST so desktop windows are never trapped behind KPX on Alt-Tab
		if ( GetWindowLong( glw_state.hWnd, GWL_EXSTYLE ) & WS_EX_TOPMOST )
			SetWindowPos( glw_state.hWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE );

		// only restore desktop display mode and minimize when legacy CDS changed the monitor mode;
		// borderless desktop fullscreen (vid_nativefs 1) stays non-topmost so Alt-Tab is instant and blink-free
		if ( gl_state.fullscreen && s_modeChanged )
		{
			if ( s_cdsActive )
			{
				ChangeDisplaySettings( 0, 0 );
				s_cdsActive = false;
			}
			if ( !IsIconic( glw_state.hWnd ) )
				ShowWindow( glw_state.hWnd, SW_MINIMIZE );
		}
	}
}

const glimp_t glimp_wgl =
{
	GLimp_Init_wgl, GLimp_Shutdown_wgl, GLimp_SetMode_wgl, GLimp_CheckResize_wgl,
	GLimp_EndFrame_wgl, GLimp_AppActivate_wgl
};
