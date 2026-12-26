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
// Main windowed and fullscreen graphics interface module.
#define KPLOG_AREA	LA_VIDEO		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <assert.h>
#include <float.h>
#ifdef KP_OPTIONAL_RAGDOLL
#include "../client/rd_engine_joy.h"
#endif

#include "..\client\client.h"
#include "..\client\cl_vote.h"
#include "../client/cl_vr.h"
#include "../client/cl_sys.h"
#include "winquake.h"
#include "resource.h"
//#include "zmouse.h"

// Structure containing functions exported from refresh DLL
refexport_t	re;		// ref-ex: the extended table (ref_ex.h); a renderer with only the original interface fills only those slots, the rest stay NULL
qboolean	re_retail;	// the renderer was loaded through the original GetRefAPI (no GetRefAPIEx export)

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL (WM_MOUSELAST+1)  // message that will be supported by the OS 
#endif

static UINT MSH_MOUSEWHEEL;

// Console variables that we need to access from this module
cvar_t		*vid_gamma;
cvar_t		*vid_ref;			// Name of Refresh DLL loaded
cvar_t		*vid_xpos;			// X coordinate of window position
cvar_t		*vid_ypos;			// Y coordinate of window position
cvar_t		*vid_fullscreen;
cvar_t		*vid_size;			// "WxH": custom resolution; when valid it overrides gl_mode 
cvar_t		*vid_nativefs;		// 1: fullscreen always uses the desktop resolution, and the window is resizable 

// Global variables used internally by this module
viddef_t	viddef;				// global video state; used by other modules
HINSTANCE	reflib_library;		// Handle to refresh DLL 
qboolean	reflib_active = 0;

HWND        cl_hwnd;            // Main window handle for life of program

#define VID_NUM_MODES 7U	/* Kingpin's VID_GetModeInfo accepts modes 0-6 only, and vid_modes holds exactly those 7 entries */

LONG WINAPI MainWndProc( HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam );

/*
==========================================================================

DLL GLUE

==========================================================================
*/

#define	MAXPRINTMSG	4096

// a renderer print in a log area (kplog.h): VID_Printf is the render area, VID_PrintfArea (refimport slot 21)
// the area ref_gl's file gives (R_Printf: model, map, video)
static void VID_PrintArea (int area, int print_level, char *fmt, va_list argptr)
{
	char		msg[MAXPRINTMSG];

	if ((unsigned)area >= LA_NUM)
		area = LA_RENDER;
	if (print_level == PRINT_DEVELOPER && !KPLOG_ON (area, LL_DEBUG))
		return;		// nobody wants it, so don't format it

	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	msg[sizeof(msg) - 1] = 0;

	if (print_level == PRINT_ALL)
	{
		Com_PrintText (area, Com_PrintLevel (msg), 0, msg);
	}
	else if ( print_level == PRINT_DEVELOPER )
	{
		Com_PrintText (area, LL_DEBUG, 0, msg);
	}
	else if ( print_level == PRINT_ALERT )
	{
		Com_PrintText (area, LL_WARN, 0, msg);
		KPLog_Flush ();
		MessageBox( 0, msg, "PRINT_ALERT", MB_ICONWARNING );
		OutputDebugString( msg );
	}
}

void VID_Printf (int print_level, char *fmt, ...)
{
	va_list		argptr;

	va_start (argptr,fmt);
	VID_PrintArea (LA_RENDER, print_level, fmt, argptr);
	va_end (argptr);
}

// refimport slot 19: a renderer print at a log level, through Com_PrintText like every other print (redirect, the dedicated
// console, qconsole.log), not straight into the log
static void VID_LogPrintf (int area, int level, const char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	if ((unsigned)area >= LA_NUM)
		area = LA_RENDER;
	if (!KPLOG_ON (area, level))
		return;
	va_start (argptr, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;
	Com_PrintText (area, level, 0, msg);
}

void VID_PrintfArea (int area, int print_level, char *fmt, ...)
{
	va_list		argptr;

	va_start (argptr,fmt);
	VID_PrintArea (area, print_level, fmt, argptr);
	va_end (argptr);
}

void VID_Error (int err_level, char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];
	
	va_start (argptr,fmt);
	vsnprintf (msg, sizeof(msg), fmt, argptr);
	msg[sizeof(msg) - 1] = 0;
	va_end (argptr);

	Com_Error (err_level,"%s", msg);
}

//==========================================================================

byte        scantokey[128] = 
					{ 
//  0           1       2       3       4       5       6       7 
//  8           9       A       B       C       D       E       F 
	0  ,    27,     '1',    '2',    '3',    '4',    '5',    '6', 
	'7',    '8',    '9',    '0',    '-',    '=',    K_BACKSPACE, 9, // 0 
	'q',    'w',    'e',    'r',    't',    'y',    'u',    'i', 
	'o',    'p',    '[',    ']',    13 ,    K_CTRL,'a',  's',      // 1 
	'd',    'f',    'g',    'h',    'j',    'k',    'l',    ';', 
	'\'' ,    '`',    K_SHIFT,'\\',  'z',    'x',    'c',    'v',      // 2 
	'b',    'n',    'm',    ',',    '.',    '/',    K_SHIFT,'*', 
	K_ALT,' ',   0  ,    K_F1, K_F2, K_F3, K_F4, K_F5,   // 3 
	K_F6, K_F7, K_F8, K_F9, K_F10,  K_PAUSE,    0  , K_HOME, 
	K_UPARROW,K_PGUP,K_KP_MINUS,K_LEFTARROW,K_KP_5,K_RIGHTARROW, K_KP_PLUS,K_END, //4 
	K_DOWNARROW,K_PGDN,K_INS,K_DEL,0,0,             0,              K_F11, 
	K_F12,0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0,        // 5
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0, 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0,        // 6 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0, 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0         // 7 
}; 

/*
=======
MapKey

Map from windows to quake keynums
=======
*/
int MapKey (int key)
{
	int result;
	int modified = ( key >> 16 ) & 255;
	qboolean is_extended = false;

	if ( modified > 127)
		return 0;

	if ( key & ( 1 << 24 ) )
		is_extended = true;

	result = scantokey[modified];

	if ( !is_extended )
	{
		switch ( result )
		{
		case K_HOME:
			return K_KP_HOME;
		case K_UPARROW:
			return K_KP_UPARROW;
		case K_PGUP:
			return K_KP_PGUP;
		case K_LEFTARROW:
			return K_KP_LEFTARROW;
		case K_RIGHTARROW:
			return K_KP_RIGHTARROW;
		case K_END:
			return K_KP_END;
		case K_DOWNARROW:
			return K_KP_DOWNARROW;
		case K_PGDN:
			return K_KP_PGDN;
		case K_INS:
			return K_KP_INS;
		case K_DEL:
			return K_KP_DEL;
		default:
			return result;
		}
	}
	else
	{
		switch ( result )
		{
		case 0x0D:
			return K_KP_ENTER;
		case 0x2F:
			return K_KP_SLASH;
		case 0xAF:
			return K_KP_PLUS;
		}
		return result;
	}
}

void AppActivate(BOOL fActive, BOOL minimize)
{
	Minimized = minimize;		// (the change itself is logged by WIN_FocusEvent, "win.focus")

	Key_ClearStates();

	// we don't want to act like we're active if we're minimized
	if (fActive && !Minimized)
		ActiveApp = true;
	else
		ActiveApp = false;

	// minimize/restore mouse-capture on demand
	if (!ActiveApp)
	{
		IN_Activate (false);
		IN_DeactivateMouse ();		// release the mouse now, not at the next frame (ClipCursor, capture, cursor)
		CDAudio_Activate (false);
		S_Activate (false);
	}
	else
	{
		IN_Activate (true);
		CDAudio_Activate (true);
		S_Activate (true);
	}
	WIN_FocusActivate (ActiveApp);
}

/*
====================
MainWndProc

main window procedure
====================
*/
LONG WINAPI MainWndProc (
    HWND    hWnd,
    UINT    uMsg,
    WPARAM  wParam,
    LPARAM  lParam)
{
	static qboolean	s_in_ref_activate;
	LONG			lRet = 0;

	// the messages by kind, for the frame trace and the perf window
	if (uMsg == WM_INPUT)
		perf_msgs_raw++;
	else if (uMsg == WM_MOUSEMOVE)
		perf_msgs_move++;
	else if (uMsg >= WM_KEYFIRST && uMsg <= WM_KEYLAST)
		perf_msgs_key++;

	if ( uMsg == MSH_MOUSEWHEEL )
	{
		if ( ( ( int ) wParam ) > 0 )
		{
			Key_Event( K_MWHEELUP, true, sys_msg_time );
			Key_Event( K_MWHEELUP, false, sys_msg_time );
		}
		else
		{
			Key_Event( K_MWHEELDOWN, true, sys_msg_time );
			Key_Event( K_MWHEELDOWN, false, sys_msg_time );
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);
	}

	switch (uMsg)
	{
	case WM_MOUSEWHEEL:
		/*
		** this chunk of code theoretically only works under NT4 and Win98
		** since this message doesn't exist under Win95
		*/
		if ( ( short ) HIWORD( wParam ) > 0 )
		{
			Key_Event( K_MWHEELUP, true, sys_msg_time );
			Key_Event( K_MWHEELUP, false, sys_msg_time );
		}
		else
		{
			Key_Event( K_MWHEELDOWN, true, sys_msg_time );
			Key_Event( K_MWHEELDOWN, false, sys_msg_time );
		}
		break;

	case 0x020E:	// WM_MOUSEHWHEEL (Vista): MWHEEL_R / MWHEEL_L as the community patch
		if ( ( short ) HIWORD( wParam ) > 0 )
		{
			Key_Event( K_MWHEELRIGHT, true, sys_msg_time );
			Key_Event( K_MWHEELRIGHT, false, sys_msg_time );
		}
		else
		{
			Key_Event( K_MWHEELLEFT, true, sys_msg_time );
			Key_Event( K_MWHEELLEFT, false, sys_msg_time );
		}
		return 0;

	case WM_HOTKEY:
		return 0;

	case WM_INPUT:
		// raw mouse movement (only registered while the game has the mouse); the system needs DefWindowProc to clean up
		IN_RawInput ((HRAWINPUT)lParam);
		return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_CREATE:
		cl_hwnd = hWnd;

		{
			HICON hIconBig = (HICON)LoadImage( global_hInstance, MAKEINTRESOURCE( IDI_ICON1 ), IMAGE_ICON,
				GetSystemMetrics( SM_CXICON ), GetSystemMetrics( SM_CYICON ), LR_SHARED );
			HICON hIconSmall = (HICON)LoadImage( global_hInstance, MAKEINTRESOURCE( IDI_ICON1 ), IMAGE_ICON,
				GetSystemMetrics( SM_CXSMICON ), GetSystemMetrics( SM_CYSMICON ), LR_SHARED );
			if ( hIconBig )
				SendMessage( hWnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig );
			if ( hIconSmall )
				SendMessage( hWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall );
		}

		MSH_MOUSEWHEEL = RegisterWindowMessage("MSWHEEL_ROLLMSG"); 
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_PAINT:
		SCR_DirtyScreen ();	// force entire screen to update next frame
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_DESTROY:
		// let sound and input know about this?
		IN_RawShutdown ();		// the raw mouse registration belongs to this window
		cl_hwnd = NULL;
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_ACTIVATE:
		{
			int		fActive, fMinimized;
			qboolean active_now;
			DWORD	now = GetTickCount();

			// KJB: Watch this for problems in fullscreen modes with Alt-tabbing.
			fActive = LOWORD(wParam);
			fMinimized = (BOOL) HIWORD(wParam);

			AppActivate( fActive != WA_INACTIVE, fMinimized);
			active_now = ( fActive != WA_INACTIVE && !fMinimized && !IsIconic( hWnd ) );

			if ( reflib_active && !s_in_ref_activate )
			{
				s_in_ref_activate = true;
				re.AppActivate( active_now );
				s_in_ref_activate = false;
			}

			WIN_FocusEvent( fActive, (HWND)lParam, now );	// after: the event shows the state the change led to
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_SIZE:
		{
			qboolean was_minimized = Minimized;

			if ( wParam == SIZE_MINIMIZED )
			{
				if ( !Minimized || ActiveApp )
					AppActivate( FALSE, TRUE );
				else
				{
					Minimized = true;
					ActiveApp = false;
				}
			}
			else
			{
				Minimized = false;
				if ( was_minimized && GetForegroundWindow() == hWnd && !ActiveApp )
				{
					AppActivate( TRUE, FALSE );
					if ( reflib_active && !s_in_ref_activate )
					{
						s_in_ref_activate = true;
						re.AppActivate( true );
						s_in_ref_activate = false;
					}
				}
			}
			// the renderer follows the window's client size itself (GLimp_CheckResize); the mouse clip needs to follow too
			if ( wParam != SIZE_MINIMIZED && !vid_fullscreen->value && ActiveApp )
				IN_Activate (true);
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_DISPLAYCHANGE:
		{
			int new_w = LOWORD( lParam );
			int new_h = HIWORD( lParam );

			SCR_DirtyScreen ();
			cl.force_refdef = true;
			if ( reflib_active && !Minimized && !IsIconic( hWnd ) )
			{
				if ( vid_fullscreen && vid_fullscreen->value && vid_nativefs && vid_nativefs->value
					&& new_w >= 640 && new_h >= 480
					&& ( new_w != viddef.width || new_h != viddef.height ) )
				{
					vid_ref->modified = true;
				}
				else if ( ActiveApp && !s_in_ref_activate )
				{
					s_in_ref_activate = true;
					re.AppActivate( true );
					s_in_ref_activate = false;
				}
			}
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_MOVE:
		{
			int		xPos, yPos;
			RECT r;
			int		style;

			if (!vid_fullscreen->value && !Minimized && !IsIconic(hWnd))
			{
				xPos = (short) LOWORD(lParam);    // horizontal position 
				yPos = (short) HIWORD(lParam);    // vertical position 

				if (xPos > -30000 && yPos > -30000)
				{
					r.left   = 0;
					r.top    = 0;
					r.right  = 1;
					r.bottom = 1;

					style = GetWindowLong( hWnd, GWL_STYLE );
					AdjustWindowRect( &r, style, FALSE );

					Cvar_SetValue( "vid_xpos", xPos + r.left);
					Cvar_SetValue( "vid_ypos", yPos + r.top);
					vid_xpos->modified = false;
					vid_ypos->modified = false;
					if (ActiveApp)
						IN_Activate (true);
				}
			}
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

// this is complicated because Win32 seems to pack multiple mouse events into
// one update sometimes, so we always check all states and look for events
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case 0x020B:	// WM_XBUTTONDOWN
	case 0x020C:	// WM_XBUTTONUP
	case WM_MOUSEMOVE:
		{
			int	temp;

			temp = 0;

			if (wParam & MK_LBUTTON)
				temp |= 1;

			if (wParam & MK_RBUTTON)
				temp |= 2;

			if (wParam & MK_MBUTTON)
				temp |= 4;

			if (wParam & 0x0020)	// MK_XBUTTON1
				temp |= 8;

			if (wParam & 0x0040)	// MK_XBUTTON2
				temp |= 16;

			if (CL_Vote_IsMenuOpen () && !IN_IsMouseCaptured ())
			{
				RECT cr;
				int mx = (short)LOWORD (lParam);
				int my = (short)HIWORD (lParam);
				if (GetClientRect (hWnd, &cr) && cr.right > 0 && cr.bottom > 0)
				{
					mx = (int)((float)mx * (float)viddef.width / (float)cr.right);
					my = (int)((float)my * (float)viddef.height / (float)cr.bottom);
				}
				CL_Vote_MousePos (mx, my);
			}

			IN_MouseEvent (temp);
		}
		if (uMsg == 0x020B || uMsg == 0x020C)
			return TRUE;		// WM_XBUTTON*: an application that handles them returns TRUE
		break;

	case WM_CLOSE:		// asked from outside the game (taskkill, End task): quit like the close button, keep the window
		CL_Quit_f ();
		return 0;

	case WM_ENDSESSION:		// logoff or shutdown: Windows ends the process once this returns, so quit now
		if (wParam)
			CL_Quit_f ();
		return 0;
	case WM_SYSCOMMAND:
		if ( wParam == SC_SCREENSAVE )
			return 0;
		if ( ( wParam & 0xFFF0 ) == SC_CLOSE )		// the close button, Alt+F4
		{
			CL_Quit_f ();
			return 0;
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);
	case WM_SYSKEYDOWN:
		if ( wParam == VK_F4 && (lParam & (1 << 29)) )
		{
			CL_Quit_f ();
			return 0;
		}
		if ( wParam == 13 )
		{
			if ( vid_fullscreen )
			{
				Cvar_SetValue( "vid_fullscreen", !vid_fullscreen->value );
			}
			return 0;
		}
		// fall through
	case WM_KEYDOWN:
		Key_Event( MapKey( lParam ), true, sys_msg_time);
		return 0;

	case WM_SYSKEYUP:
	case WM_KEYUP:
		Key_Event( MapKey( lParam ), false, sys_msg_time);
		return 0;

	case WM_KILLFOCUS:
		Key_ClearStates ();
		return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_CHAR:
		// typed text, from the keyboard layout (Alt+key comes as WM_SYSCHAR and is not typed)
		Key_Char( (int)wParam );
		break;

	case MM_MCINOTIFY:
		lRet = CDAudio_MessageHandler (hWnd, uMsg, wParam, lParam);
		break;

	default:	// pass all unhandled messages to DefWindowProc
        return DefWindowProc (hWnd, uMsg, wParam, lParam);
    }

    /* return 0 if handled message, 1 if not */
    return DefWindowProc( hWnd, uMsg, wParam, lParam );
}

/*
================
VID_TranslateMessage

Makes the character messages of a key press, except for the console key: it opens and closes the console, so it is
not translated and types nothing (not even a dead key) whatever the keyboard layout puts on it
================
*/
static void VID_TranslateMessage (const MSG *msg)
{
	if (msg->message == WM_KEYDOWN && MapKey (msg->lParam) == '`')
		return;
	TranslateMessage (msg);
}

/*
================
VID_PumpEvents

Every pending window message, for the main loop
================
*/
void VID_PumpEvents (void)
{
	MSG		msg;

	while (PeekMessage (&msg, NULL, 0, 0, PM_NOREMOVE))
	{
		if (!GetMessage (&msg, NULL, 0, 0))
			Com_Quit ();
		sys_msg_time = msg.time;
		VID_TranslateMessage (&msg);
		DispatchMessage (&msg);
		perf_msgs++;
	}
}

/*
================
Sys_SendKeyEvents

Send Key_Event calls
================
*/
void Sys_SendKeyEvents (void)
{
    MSG        msg;
	int			timed = cl_lag_on || perf_on;		// the pump's time is wanted (the counter is read only then)
	double		t0 = 0;

	if (timed)
		t0 = Sys_MicroSeconds ();

	while (PeekMessage (&msg, NULL, 0, 0, PM_NOREMOVE))
	{
		if (!GetMessage (&msg, NULL, 0, 0))
			Com_Quit ();
		sys_msg_time = msg.time;
		VID_TranslateMessage (&msg);
		DispatchMessage (&msg);
		perf_msgs++;
	}
	if (timed)
		perf_pump2_us += Sys_MicroSeconds () - t0;

	// grab frame time 
	sys_frame_time = timeGetTime();	// FIXME: should this be at start?
}



/*
================
Sys_NumLockOn
================
*/
int Sys_NumLockOn( void )
{
	return ( GetKeyState( VK_NUMLOCK ) & 1 ) != 0;
}

/*
================
Sys_GetClipboardData

================
*/
char *Sys_GetClipboardData( void )
{
	char *data = NULL;
	char *cliptext;

	if ( OpenClipboard( NULL ) != 0 )
	{
		HANDLE hClipboardData;

		if ( ( hClipboardData = GetClipboardData( CF_TEXT ) ) != 0 )
		{
			if ( ( cliptext = GlobalLock( hClipboardData ) ) != 0 ) 
			{
				data = malloc( GlobalSize( hClipboardData ) + 1 );
				strcpy( data, cliptext );
				GlobalUnlock( hClipboardData );
			}
		}
		CloseClipboard();
	}
	return data;
}

/*
=================
Sys_AppActivate
=================
*/
void Sys_AppActivate (void)
{
	ShowWindow ( cl_hwnd, SW_RESTORE);
	SetForegroundWindow ( cl_hwnd );
}

qboolean Sys_IsMinimized (void)
{
	if ( Minimized )
		return true;
	if ( cl_hwnd && IsIconic (cl_hwnd) )
		return true;
	return false;
}

/*
============
VID_Restart_f

Console command to re-start the video mode and refresh DLL. We do this
simply by setting the modified flag for the vid_ref variable, which will
cause the entire video mode and refresh DLL to be reset on the next frame.
============
*/
void VID_Restart_f (void)
{
	vid_ref->modified = true;
}

/*
** VID_GetModeInfo
*/
typedef struct vidmode_s
{
	const char *description;
	int         width, height;
	int         mode;
} vidmode_t;

vidmode_t vid_modes[] =
{
	{ "Mode 3: 640x480",   640,  480,  3 },
	{ "Mode 4: 800x600",   800,  600,  4 },
	{ "Mode 5: 960x720",   960,  720,  5 },
	{ "Mode 6: 1024x768",  1024, 768,  6 },
	{ "Mode 7: 1152x864",  1152, 864,  7 },
	{ "Mode 8: 1280x960",  1280, 960,  8 },
	{ "Mode 9: 1600x1200", 1600, 1200, 9 }
};	/* 7 entries: the table starts at 640x480 and the mode field reads 3..9 */

/*
** VID_ParseSize
**
** "WxH" (also "W H" or "WxH" with spaces) to a size; false if it is not a usable one.
*/
qboolean VID_ParseSize( const char *s, int *width, int *height )
{
	int w = 0, h = 0;

	if ( !s || !*s )
		return false;
	if ( sscanf( s, "%d%*[xX ]%d", &w, &h ) != 2 )
		return false;
	if ( w < 320 || h < 240 || w > 16384 || h > 16384 )
		return false;

	*width = w;
	*height = h;
	return true;
}

/*
** VID_GetModeInfo
**
** vid_size, when it holds a valid size, overrides the mode number. The classic modes 0-6 keep their meaning.
*/
qboolean VID_GetModeInfo( int *width, int *height, int mode )
{
	if ( vid_size && VID_ParseSize( vid_size->string, width, height ) )
		return true;

	if ( mode < 0 || mode >= VID_NUM_MODES )
		return false;

	*width  = vid_modes[mode].width;
	*height = vid_modes[mode].height;

	return true;
}

/*
** The list of sizes the video menu offers: the classic modes plus every size the display
** supports (EnumDisplaySettings) from 640x480 up, plus the size currently in use. Ascending.
*/
#define VID_MAX_LIST 128

static vidlistmode_t vid_list[VID_MAX_LIST];
static int vid_list_count;

static void VID_ListAdd( int w, int h, int classic )
{
	int i, j;

	for ( i = 0; i < vid_list_count; i++ )
	{
		if ( vid_list[i].width == w && vid_list[i].height == h )
		{
			if ( classic >= 0 )
				vid_list[i].classic = classic;
			return;
		}
	}
	if ( vid_list_count >= VID_MAX_LIST )
		return;

	// keep the list sorted by width, then height
	for ( i = 0; i < vid_list_count; i++ )
	{
		if ( vid_list[i].width > w || ( vid_list[i].width == w && vid_list[i].height > h ) )
			break;
	}
	for ( j = vid_list_count; j > i; j-- )
		vid_list[j] = vid_list[j - 1];
	vid_list[i].width = w;
	vid_list[i].height = h;
	vid_list[i].classic = classic;
	vid_list_count++;
}

int VID_BuildModeList( void )
{
	DEVMODE dm;
	int i, w, h;

	vid_list_count = 0;

	for ( i = 0; i < VID_NUM_MODES; i++ )
		VID_ListAdd( vid_modes[i].width, vid_modes[i].height, i );

	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	for ( i = 0; EnumDisplaySettings( NULL, i, &dm ); i++ )
	{
		if ( dm.dmBitsPerPel < 16 )
			continue;
		if ( dm.dmPelsWidth < 640 || dm.dmPelsHeight < 480 )
			continue;
		VID_ListAdd( dm.dmPelsWidth, dm.dmPelsHeight, -1 );
	}

	if ( vid_size && VID_ParseSize( vid_size->string, &w, &h ) )
		VID_ListAdd( w, h, -1 );

	return vid_list_count;
}

const vidlistmode_t *VID_ListMode( int i )
{
	if ( i < 0 || i >= vid_list_count )
		return NULL;
	return &vid_list[i];
}

/*
** VID_DesktopSize: the desktop's own resolution (the registry setting, not a temporary fullscreen mode).
*/
qboolean VID_DesktopSize( int *width, int *height )
{
	DEVMODE dm;

	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	if ( !EnumDisplaySettings( NULL, ENUM_REGISTRY_SETTINGS, &dm ) || dm.dmPelsWidth == 0 )
		return false;
	*width = dm.dmPelsWidth;
	*height = dm.dmPelsHeight;
	return true;
}

/*
** VID_UpdateWindowPosAndSize
*/
void VID_UpdateWindowPosAndSize( int x, int y )
{
	RECT r;
	int		style;
	int		w, h;

	r.left   = 0;
	r.top    = 0;
	r.right  = viddef.width;
	r.bottom = viddef.height;

	style = GetWindowLong( cl_hwnd, GWL_STYLE );
	AdjustWindowRect( &r, style, FALSE );

	w = r.right - r.left;
	h = r.bottom - r.top;

	MoveWindow( cl_hwnd, vid_xpos->value, vid_ypos->value, w, h, TRUE );
}

/*
** VID_NewWindow
*/
void VID_NewWindow ( int width, int height)
{
	if (viddef.width != width || viddef.height != height)
		userinfo_modified = true;
	viddef.width  = width;
	viddef.height = height;

	cl.force_refdef = true;		// can't use a paused refdef
}

void VID_FreeReflib (void)
{
	extern void CL_Vote_InvalidateTextures (void);
	CL_Vote_InvalidateTextures ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_detach_renderer ();
#endif
	if ( !FreeLibrary( reflib_library ) )
		Com_Error( ERR_FATAL, "Reflib FreeLibrary failed" );
	memset (&re, 0, sizeof(re));
	reflib_library = NULL;
	reflib_active  = false;
}

/*
==============
VID_LoadRefresh
==============
*/
qboolean VID_LoadRefresh( char *name )
{
	refimport_t		ri;
	GetRefAPI_t		GetRefAPI;
	GetRefAPIEx_t	GetRefAPIEx;
	double		vid_t0 = KPLog_Time ();		// the video.init event's ms
	char		loaded_name[MAX_PATH];
	char		exe_dir[MAX_PATH];
	char		*slash;

	if ( reflib_active )
	{
		reflib_active = false;	// avoid re-entrant re.AppActivate during DestroyWindow
		re.Shutdown();
		VID_FreeReflib ();
	}

	Com_Printf( "------- Loading %s -------\n", name );

	Com_sprintf( loaded_name, sizeof(loaded_name), "%s", name );
	reflib_library = NULL;
	if ( GetModuleFileNameA( NULL, exe_dir, sizeof(exe_dir) ) )
	{
		slash = strrchr( exe_dir, '\\' );
		if ( slash )
		{
			*slash = 0;
			if ( stricmp( name, "ref_gl.dll" ) == 0 )
			{
				Com_sprintf( loaded_name, sizeof(loaded_name), "%s\\ref_kpx.dll", exe_dir );
				reflib_library = LoadLibraryA( loaded_name );
			}
			if ( !reflib_library )
			{
				Com_sprintf( loaded_name, sizeof(loaded_name), "%s\\%s", exe_dir, name );
				reflib_library = LoadLibraryA( loaded_name );
			}
		}
	}
	if ( !reflib_library )
	{
		Com_sprintf( loaded_name, sizeof(loaded_name), "%s", name );
		reflib_library = LoadLibraryA( loaded_name );
	}
	if ( !reflib_library )
	{
		Com_Printf( "LoadLibrary(\"%s\") failed\n", name );

		return false;
	}
	Com_Printf( "Loaded renderer: %s\n", loaded_name );

	memset (&ri, 0, sizeof(ri));
	ri.size = sizeof(ri);					// ref-ex: the extended import table (ref_ex.h)
	ri.abi = REFEX_ABI;
	ri.caps = REFEX_HOST_ENTITY_ANIM | REFEX_HOST_TRAIL_FX;
	ri.refdef_size = sizeof(refdef_t);
	ri.Cmd_AddCommand = Cmd_AddCommand;
	ri.Cmd_RemoveCommand = Cmd_RemoveCommand;
	ri.Cmd_Argc = Cmd_Argc;
	ri.Cmd_Argv = Cmd_Argv;
	ri.Cmd_ExecuteText = Cbuf_ExecuteText;
	ri.Con_Printf = VID_Printf;
	ri.Sys_Error = VID_Error;
	ri.FS_LoadFile = FS_LoadFile;
	ri.FS_FreeFile = FS_FreeFile;
	ri.FS_Gamedir = FS_Gamedir;
	ri.Cvar_Get = Cvar_Get;
	ri.Cvar_Set = Cvar_Set;
	ri.Cvar_SetValue = Cvar_SetValue;
	ri.Vid_GetModeInfo = VID_GetModeInfo;
	ri.Vid_MenuInit = VID_MenuInit;
	ri.Vid_NewWindow = VID_NewWindow;
	ri.Com_ServerState = Com_ServerState;
	ri.FS_FileGamedir = FS_FileGamedir;
	ri.Log_Event = KPLog_Event;			// slots 18-20: the log (kplog.h)
	ri.Log_Printf = VID_LogPrintf;
	ri.log_max = kplog_max;
	ri.Con_PrintfArea = VID_PrintfArea;	// slot 21

	KPLog_Module (loaded_name, reflib_library);	// which renderer this is (path, SHA-256)

	// ref-ex: the extended interface when the renderer has it, else the original one with every extension off
	memset (&re, 0, sizeof(re));
	re_retail = false;
	GetRefAPIEx = (GetRefAPIEx_t)GetProcAddress (reflib_library, "GetRefAPIEx");
	if (GetRefAPIEx)
	{
		re.size = sizeof(re);
		if (GetRefAPIEx (&ri, &re) != REFEX_ABI || (size_t)re.size < REFEXPORT_SIZE_RETAIL || (size_t)re.size > sizeof(re))
		{
			Com_Printf ("%s declined the extended interface (abi %d, size %d); using the retail one\n", loaded_name, re.abi, re.size);
			memset (&re, 0, sizeof(re));
			GetRefAPIEx = NULL;
		}
		else
			RefEx_Clip (&re, (size_t)re.size);
	}
	if (!GetRefAPIEx)
	{
		refimport_retail_t	ri3;
		refexport_retail_t	re3;

		if ( ( GetRefAPI = (GetRefAPI_t) GetProcAddress( reflib_library, "GetRefAPI" ) ) == 0 )
			Com_Error( ERR_FATAL, "GetProcAddress failed on %s", loaded_name );

		memcpy (&ri3, &ri.Sys_Error, sizeof(ri3));		// the original slots, same order (REF_IMPORTS_RETAIL)
		re3 = GetRefAPI (ri3);

		if (re3.api_version != REF_API_VERSION_RETAIL)
		{
			VID_FreeReflib ();
			Com_Error (ERR_FATAL, "%s has incompatible api_version", name);
		}
		memcpy (&re.Init, &re3.Init, sizeof(re3) - offsetof (refexport_retail_t, Init));
		re.AddFogBrush = NULL;			// slot 32: the original ref_gl leaves it uninitialised
		re.size = (int)REFEXPORT_SIZE_RETAIL;
		re_retail = true;
	}
	Com_Printf ("%s: %s interface (%d-byte export table)\n", name, re_retail ? "retail" : "extended", re.size);

	if ( re.Init( global_hInstance, MainWndProc ) == -1 )
	{
		re.Shutdown();
		VID_FreeReflib ();
		return false;
	}

	/* MH: override renderer screenshot with clean nomsg/nohud/nogun version */
	{
		extern void SCR_ScreenShot_f (void);
		Cmd_RemoveCommand ("screenshot");
		Cmd_AddCommand ("screenshot", SCR_ScreenShot_f);
	}

	Sys_SetCrashUnlockHook (WIN_EnableAltTab);
	Sys_InstallCrashHandler ();		// again, in case the GL driver installed its own filter (sys_crash.c)
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_attach_renderer (reflib_library);
#endif

	Com_Printf( "------------------------------------\n");
	reflib_active = true;
	CL_VR_OnRendererReload ();
//PGM
//======

	// a renderer loaded again (vid_restart, a driver change) is one wide event; the first load is part of
	// the startup event (common.c)
	{
		static int	loads;
		char		fields[1024];

		if (loads++ && re.LogFields && KPLOG_ON (LA_VIDEO, LL_INFO))
		{
			re.LogFields (0, fields, sizeof(fields));
			KPLOG (LA_VIDEO, LL_INFO, "video.init", "ref=%s ms=%d %s", KPLog_Q (name), (int)((KPLog_Time () - vid_t0) * 1000.0 + 0.5), fields);
		}
	}
	// the compatibility fix may start its Alt+Tab thread once there is a window (once is enough: it is not restarted)
	{
		static qboolean	window_checked;

		if (!window_checked)
		{
			window_checked = true;
			Sys_StopCompatThreads ("window");
		}
	}
	if (KPLOG_ON (LA_VIDEO, LL_DEBUG))
		VID_WinState (LL_DEBUG);		// the new window: styles, fullscreen, the monitor it covers

	return true;
}

#include "../qcommon/kp_vidmode.h"

/*
============
VID_CheckChanges

This function gets called once just before drawing each frame, and it's sole purpose in life
is to check to see if any of the video mode parameters have changed, and if they have to 
update the rendering DLL and/or video mode to match.
============
*/
void VID_CheckChanges (void)
{
	char name[100];
	qboolean triedogl = false;

	WIN_FocusFrame();

	/*
	** a changed valid classic gl_mode (with vid_size left alone) selects that classic mode again
	** (ignore invalid sentinels like -1 so stray CLI flags never wipe a saved vid_size)
	*/
	{
		cvar_t *glm = Cvar_FindVar( "gl_mode" );

		if ( glm && glm->modified && vid_size && !vid_size->modified && vid_size->string[0]
			&& KP_VidMode_ShouldClearVidSizeOnGlMode( (int)glm->value, VID_NUM_MODES ) )
			Cvar_Set( "vid_size", "" );
	}

	if ( vid_ref->modified )
	{
		cl.force_refdef = true;		// can't use a paused refdef
		S_ClearBuffer();
	}
	while (vid_ref->modified)
	{
		/*
		** refresh has changed
		*/
		vid_ref->modified = false;
		vid_fullscreen->modified = true;
		cl.refresh_prepped = false;
		cls.disable_screen = true;

		Cvar_Set( "vid_ref", "gl" );
		Com_sprintf( name, sizeof(name), "ref_%s.dll", vid_ref->string );

		/* vid_gamma -1 (no saved value yet): set the default before loading, so the renderer loads once.
		   The original loaded, then set the default and loaded the whole renderer again. */
		if ( vid_gamma->value < 0 )
			Cvar_Set( "vid_gamma", "0.5" );	/* the 1.2 community patch's default (the original game: 0.6; see retail.cfg) */

		if ( !VID_LoadRefresh( name ) )
		{
			if ( triedogl )
			{
				Com_Error (ERR_FATAL, "Hardware Device not found.\n\nAn OpenGL supported video card is required\nto run Kingpin.\n\nPlease make sure you have an OpenGL\nsupported card installed, and the latest\ndrivers from the manufacturer.\n");
				return;
			}
			Cvar_Set( "gl_mode", "0" );
			Cvar_Set( "gl_driver", "opengl32" );
			triedogl = true;
			vid_ref->modified = true;

			/*
			** drop the console if we fail to load a refresh
			*/
			if ( cls.state == ca_active && cls.key_dest != key_console )
			{
				Con_ToggleConsole_f();
			}
		}
		cls.disable_screen = false;
	}

	/*
	** update our window position
	*/
	if ( vid_xpos->modified || vid_ypos->modified )
	{
		if (!vid_fullscreen->value)
			VID_UpdateWindowPosAndSize( vid_xpos->value, vid_ypos->value );

		vid_xpos->modified = false;
		vid_ypos->modified = false;
	}
}

/*
============
VID_Init
============
*/
void VID_Init (void)
{
	/* Create the video variables so we know how to start the graphics drivers */
	vid_ref = Cvar_Get ("vid_ref", "gl", CVAR_ARCHIVE);
	vid_xpos = Cvar_Get ("vid_xpos", "3", CVAR_ARCHIVE);
	vid_ypos = Cvar_Get ("vid_ypos", "22", CVAR_ARCHIVE);
	vid_fullscreen = Cvar_Get ("vid_fullscreen", "0", CVAR_ARCHIVE);
	vid_size = Cvar_Get ("vid_size", "", CVAR_ARCHIVE);
	vid_nativefs = Cvar_Get ("vid_nativefs", "1", CVAR_ARCHIVE);	/* 1 as the community patch: fullscreen at the desktop resolution (no display mode change) */
	vid_gamma = Cvar_Get( "vid_gamma", "-1", CVAR_ARCHIVE );

	/* Add some console commands that we want to handle */
	Cmd_AddCommand ("vid_restart", VID_Restart_f);
	WIN_FocusInit ();		/* win_allowalttab, vid_front, vid_winstate, minimize; the keyboard hook */

	/* real pixels on scaled displays (the window and the desktop mode are then the same size) */
	{
		typedef BOOL (WINAPI *setdpiaware_t)( void );
		setdpiaware_t pSetProcessDPIAware = (setdpiaware_t) GetProcAddress( GetModuleHandle( "user32.dll" ), "SetProcessDPIAware" );

		if ( pSetProcessDPIAware )
			pSetProcessDPIAware();
	}

	/* Start the graphics mode and load refresh DLL */
	VID_CheckChanges();
}

/*
============
VID_Shutdown
============
*/
void VID_Shutdown (void)
{
	WIN_FocusShutdown ();
	if ( reflib_active )
	{
		reflib_active = false;
		re.Shutdown ();
		VID_FreeReflib ();
	}
}


