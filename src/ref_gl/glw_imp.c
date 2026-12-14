/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2026 The kp-refgl contributors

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
** This file contains ALL Win32 specific stuff having to do with the
** OpenGL refresh.  When a port is being made the following functions
** must be implemented by the port:
**
** GLimp_EndFrame
** GLimp_Init
** GLimp_Shutdown
** GLimp_SwitchFullscreen
**
*/
#define R_LOG_AREA	LA_VIDEO		// this file's prints are in this log area (R_Printf, gl_local.h)
#include <assert.h>
#include <windows.h>
#include "gl_local.h"
#include "glw_win.h"
#include "winquake.h"

static qboolean GLimp_SwitchFullscreen( int width, int height );
static qboolean s_modeChanged;	// a display mode change is in effect and must be undone
static DEVMODE  s_savedDevMode;	// saved legacy fullscreen DEVMODE for Alt-Tab restore
qboolean GLimp_InitGL (void);

glwstate_t glw_state;

extern cvar_t *vid_fullscreen;
extern cvar_t *vid_ref;

// class name of the game window
#define	WINDOW_CLASS_NAME	"Kingpin"

// set-up and tear-down, defined below
qboolean GLimp_InitGL (void);
void GLimp_Shutdown( void );
static qboolean VerifyDriver( void );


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
	windowClass.hIcon         = (HICON)LoadImage( glw_state.hInstance, MAKEINTRESOURCE( 101 ), IMAGE_ICON,
		GetSystemMetrics( SM_CXICON ), GetSystemMetrics( SM_CYICON ), LR_SHARED );
	windowClass.hIconSm       = (HICON)LoadImage( glw_state.hInstance, MAKEINTRESOURCE( 101 ), IMAGE_ICON,
		GetSystemMetrics( SM_CXSMICON ), GetSystemMetrics( SM_CYSMICON ), LR_SHARED );
	windowClass.hCursor       = LoadCursor( NULL, IDC_ARROW );
	windowClass.hbrBackground = (HBRUSH)COLOR_GRAYTEXT;
	windowClass.lpszClassName = WINDOW_CLASS_NAME;

	if ( !RegisterClassEx( &windowClass ) )
		ri.Sys_Error( ERR_FATAL, "Couldn't register window class" );

	if ( fullscreen )
	{
		exStyle = WS_EX_TOPMOST;
		style = WS_POPUP | WS_VISIBLE;
	}
	else
	{
		exStyle = 0;
		style = WINDOW_STYLE | WS_SYSMENU;
		if ( vid_nativefs->value )
			style |= WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU;	// resizable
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
		xposCvar = ri.Cvar_Get( "vid_xpos", "0", 0 );
		yposCvar = ri.Cvar_Get( "vid_ypos", "0", 0 );
		left = (int)xposCvar->value;
		top = (int)yposCvar->value;
	}

	glw_state.hWnd = CreateWindowEx( exStyle, WINDOW_CLASS_NAME, "Kingpin", style,
		left, top, outerWidth, outerHeight, NULL, NULL, glw_state.hInstance, NULL );

	if ( !glw_state.hWnd )
		ri.Sys_Error( ERR_FATAL, "Couldn't create window" );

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
** GLimp_SetMode
*/
static rserr_t GLimp_SetModeImpl( int *pwidth, int *pheight, int mode, qboolean fullscreen );

// the mode that took effect goes into r_logstats (gl_logstats.c). The engine's startup / video.init event
// carries the first one; a later change of mode (the video menu) is its own wide event, with all the video fields.
rserr_t GLimp_SetMode( int *pwidth, int *pheight, int mode, qboolean fullscreen )
{
	static int	sets;
	rserr_t		err;
	char		fields[1024];

	r_logstats.msaa = 0;
	err = GLimp_SetModeImpl( pwidth, pheight, mode, fullscreen );
	if ( err == rserr_ok )
	{
		r_logstats.mode_w = *pwidth;
		r_logstats.mode_h = *pheight;
		r_logstats.fullscreen = fullscreen ? 1 : 0;
		if ( sets++ && RLOG_ON (LA_VIDEO, LL_INFO) )
		{
			R_LogFields (0, fields, sizeof(fields));
			RLOG (LA_VIDEO, LL_INFO, "video.mode", "vid_mode=%d %s", mode, fields);
		}
	}
	else
		RLOG (LA_VIDEO, LL_WARN, "video.mode.failed", "mode=%d fullscreen=%d err=%d", mode, fullscreen ? 1 : 0, (int)err);
	return err;
}

static rserr_t GLimp_SetModeImpl( int *pwidth, int *pheight, int mode, qboolean fullscreen )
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
		GLimp_Shutdown ();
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
			*pwidth = width;
			*pheight = height;

			R_Printf ( PRINT_ALL, "failed\n" );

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
		R_Printf ( PRINT_ALL, "...setting windowed mode\n" );

		if ( s_modeChanged )
		{
			ChangeDisplaySettings( 0, 0 );
			s_modeChanged = false;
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
** GLimp_CheckResize
**
** Windowed mode with vid_nativefs: the window can be resized by dragging its edges; the render size follows
** the client area (no new context), and vid_size remembers it.
*/
void GLimp_CheckResize( void )
{
	RECT r;
	int w, h;
	char buf[32];

	if ( !glw_state.hWnd || gl_state.fullscreen || !vid_nativefs->value )
		return;
	if ( IsIconic( glw_state.hWnd ) )
		return;

	GetClientRect( glw_state.hWnd, &r );
	w = r.right - r.left;
	h = r.bottom - r.top;
	if ( w < 320 || h < 240 || ( w == vid.width && h == vid.height ) )
		return;

	vid.width = w;
	vid.height = h;
	ri.Vid_NewWindow( w, h );

	Com_sprintf( buf, sizeof( buf ), "%dx%d", w, h );
	ri.Cvar_Set( "vid_size", buf );
	vid_size->modified = false;
}

/*
** GLimp_Shutdown
**
** This routine does all OS specific shutdown procedures for the OpenGL
** subsystem.  Under OpenGL this means NULLing out the current DC and
** HGLRC, deleting the rendering context, and releasing the DC acquired
** for the window.  The state structure is also nulled out.
**
*/
void GLimp_Shutdown( void )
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
		ChangeDisplaySettings( 0, 0 );
		s_modeChanged = false;
	}
	gl_state.fullscreen = false;
}


/*
** GLimp_Init
**
** This routine is responsible for initializing the OS specific portions
** of OpenGL.  Under Win32 this means dealing with the pixelformats and
** doing the wgl interface stuff.
*/
qboolean GLimp_Init( void *hinstance, void *wndproc )
{
#define OSR2_BUILD_NUMBER 1111

	OSVERSIONINFO	vinfo;

	vinfo.dwOSVersionInfoSize = sizeof(vinfo);

	glw_state.allowdisplaydepthchange = false;

	if ( GetVersionEx( &vinfo) )
	{
		if ( vinfo.dwMajorVersion > 4 )
		{
			glw_state.allowdisplaydepthchange = true;
		}
		else if ( vinfo.dwMajorVersion == 4 )
		{
			if ( vinfo.dwPlatformId == VER_PLATFORM_WIN32_NT )
			{
				glw_state.allowdisplaydepthchange = true;
			}
			else if ( vinfo.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS )
			{
				if ( LOWORD( vinfo.dwBuildNumber ) >= OSR2_BUILD_NUMBER )
				{
					glw_state.allowdisplaydepthchange = true;
				}
			}
		}
	}
	else
	{
		R_Printf ( PRINT_ALL, "GLimp_Init() - GetVersionEx failed\n" );
		return false;
	}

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
	HGLRC oldrc = NULL;
	HDC olddc = NULL;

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

			if ( pChoose && ext && strstr( ext, "WGL_ARB_multisample" ) )
			{
				int s;

				for ( s = samples; s >= 2 && !result; s /= 2 )
				{
					int attribs[] =
					{
						WGL_DRAW_TO_WINDOW_ARB, 1, WGL_SUPPORT_OPENGL_ARB, 1, WGL_DOUBLE_BUFFER_ARB, 1,
						WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB, WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
						WGL_COLOR_BITS_ARB, 24, WGL_DEPTH_BITS_ARB, 24,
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
			qwglMakeCurrent( NULL, NULL );
		}
		qwglDeleteContext( rc );
	}

	ReleaseDC( hwnd, hdc );
	DestroyWindow( hwnd );
	UnregisterClass( wc.lpszClassName, glw_state.hInstance );
	(void) oldrc; (void) olddc;
	return result;
}

qboolean GLimp_InitGL (void)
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
		32,								// 32-bit z-buffer	
		0,								// no stencil buffer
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

		if ( gl_multisample->value >= 2 )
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

		if ( !( pfd.dwFlags & PFD_GENERIC_ACCELERATED ) )
		{
			extern cvar_t *gl_allow_software;

			if ( gl_allow_software->value )
				glw_state.mcd_accelerated = true;
			else
				glw_state.mcd_accelerated = false;
		}
		else
		{
			glw_state.mcd_accelerated = true;
		}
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

	if ( !VerifyDriver() )
	{
		R_Printf ( PRINT_ALL, "GLimp_Init() - no hardware acceleration detected\n" );
		goto fail;
	}

	/*
	** print out PFD specifics 
	*/
	R_Printf ( PRINT_DEVELOPER, "GL PFD: color(%d-bits) Z(%d-bit)\n", ( int ) pfd.cColorBits, ( int ) pfd.cDepthBits );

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
static qboolean VerifyDriver( void )
{
	char buffer[1024];

	strcpy( buffer, qglGetString( GL_RENDERER ) );
	strlwr( buffer );
	if ( strcmp( buffer, "gdi generic" ) == 0 )
		if ( !glw_state.mcd_accelerated )
			return false;
	return true;
}

/*
** GLimp_BeginFrame
*/
void GLimp_BeginFrame( float camera_separation )
{
	if ( gl_bitdepth->modified )
	{
		if ( gl_bitdepth->value != 0 && !glw_state.allowdisplaydepthchange )
		{
			ri.Cvar_SetValue( "gl_bitdepth", 0 );
			R_Printf ( PRINT_ALL, "gl_bitdepth requires Win95 OSR2.x or WinNT 4.x\n" );
		}
		gl_bitdepth->modified = false;
	}

	if ( camera_separation < 0 && gl_state.stereo_enabled )
	{
		qglDrawBuffer( GL_BACK_LEFT );
	}
	else if ( camera_separation > 0 && gl_state.stereo_enabled )
	{
		qglDrawBuffer( GL_BACK_RIGHT );
	}
	else
	{
		qglDrawBuffer( GL_BACK );
	}
}

/*
** GLimp_EndFrame
** 
** Responsible for doing a swapbuffers and possibly for other stuff
** as yet to be determined.  Probably better not to make this a GLimp
** function and instead do a call to GLimp_SwapBuffers.
*/
void GLimp_EndFrame (void)
{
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
** GLimp_AppActivate
*/
void GLimp_AppActivate( qboolean active )
{
	if ( !glw_state.hWnd )
		return;

	if ( active )
	{
		if ( s_modeChanged && vid_fullscreen->value )
			ChangeDisplaySettings( &s_savedDevMode, CDS_FULLSCREEN );
		if ( IsIconic( glw_state.hWnd ) )
			ShowWindow( glw_state.hWnd, SW_RESTORE );
		SetForegroundWindow( glw_state.hWnd );
		if ( vid_fullscreen->value )
			SetWindowPos( glw_state.hWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE );
	}
	else
	{
		// a fullscreen window minimises itself and restores desktop mode when legacy CDS is active
		if ( vid_fullscreen->value )
		{
			if ( s_modeChanged )
				ChangeDisplaySettings( 0, 0 );
			ShowWindow( glw_state.hWnd, SW_MINIMIZE );
		}
	}
}
