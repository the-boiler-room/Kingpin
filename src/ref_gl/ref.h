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

#include "qcommon.h"
#include "ranim.h"
#define KPLOG_REF
#include "../engine/qcommon/kplog.h"	// log levels and areas (the renderer logs through refimport_t slots 18-20)

#define	MAX_DLIGHTS		32
#define	MAX_ENTITIES	256		// retail 128 (kingpin.exe V_AddEntity cap 0x80); 256 as the community patch. The engine's r_entities; ref_gl loops num_entities and sorts up to this many translucent ones
#define	MAX_PARTICLES	4096
#define POWERSUIT_SCALE		4.0F
#define SHELL_RED_COLOR		0xF2
#define SHELL_GREEN_COLOR	0xD0
#define SHELL_BLUE_COLOR	0xF3
#define SHELL_RG_COLOR		0xDC
#define SHELL_RB_COLOR		0x68
#define SHELL_BG_COLOR		0x78

#define SHELL_WHITE_COLOR	0xD7
// API_VERSION is gone (ref_ex.h: REF_API_VERSION_RETAIL for GetRefAPI, sizes for GetRefAPIEx); it was 10:
//		// refexport_t.api_version: retail ref_gl.dll 1.21 stores 3; this branch adds refimport_t slot 17 (FS_FileGamedir), so 4; refexport slots 34, 35 (animation layer), so 5; ranim_def_t gains events and mutes, so 6; ranim_event_t gains a kind (the eject event), ranim_def_t the X.eject name, so 7; refexport slot 36 (DrawCharColor) and refimport slots 18-20 (the log, kplog.h), so 8; refexport slot 37 (LogFields), so 9; refimport slot 21 (Con_PrintfArea), so 10; refexport slot 38 (DrawPicColor), so 11
typedef struct entity_s
{
	struct model_s		*model;			// opaque type outside refresh
	float				angles[3];

	/*
	** most recent data
	*/
	float				origin[3];		// also used as RF_BEAM's "from"
	int					frame;			// also used as RF_BEAM's diameter

	/*
	** previous data for lerping
	*/
	float				oldorigin[3];	// also used as RF_BEAM's "to"
	int					oldframe;

	/*
	** misc
	*/
	float	backlerp;				// 0.0 = current, 1.0 = old
	int		skinnum;				// also used as RF_BEAM's palette index

	int		lightstyle;				// for flashing entities
	float	alpha;					// ignore if RF_TRANSLUCENT isn't set

	struct image_s	*skin;			// NULL for inline skin
	int		flags;					// RF_* (offset ENTITY_FLAGS)

	int		renderfx2;				// RF2_*
	byte	invisible_objects;		// bit per model part not drawn
	byte	skinnum_parts[MAX_MODELPART_OBJECTS];	// skin per model part
	byte	has_parts;				// the per-part data above is valid
	unsigned short	anim;			// animation request handle (ranim.h), 1-based; 0 = none

	model_lighting_t	model_lighting;
	float	scale;
	int		drawn;
} entity_t;

#define ENTITY_FLAGS  68
typedef struct
{
	vec3_t	origin;
	vec3_t	color;
	float	intensity;
	// kp_ext[0] is an integer flag stored in a float slot (read it as int):
	// non-zero makes this a line light from kp_ext[1..3] to origin
	float	kp_ext[4];
} dlight_t;

typedef struct
{
	vec3_t	origin;
	int		color;			// palette index
	float	alpha;
	int		kp_type;		// 0 plain, 1 - 49 textured sprite, 50 and up special colour ramps
	int		kp_extra;		// spawn time, milliseconds
} particle_t;

// paints light into the surfaces around a point
typedef struct
{
	int		kp_unused0;
	vec3_t	origin;
	float	radius;
	float	kp_param[4];	// intensity (negative darkens), then red, green, blue factors
} lightpaint_t;



typedef struct
{
	float		rgb[3];			// 0.0 - 2.0
	float		white;			// highest of rgb
} lightstyle_t;

typedef struct
{
	int			x, y, width, height;	// in virtual screen coordinates
	float		fov_x, fov_y;
	float		vieworg[3];
	float		viewangles[3];
	float		blend[4];			// rgba 0-1 full screen blend
	float		time;				// time is used to auto animate
	int			rdflags;			// RDF_UNDERWATER, etc

	byte		*areabits;			// if not NULL, only areas with set bits will be drawn

	lightstyle_t	*lightstyles;	// [MAX_LIGHTSTYLES]

	int			num_entities;
	entity_t	*entities;

	int			num_dlights;
	dlight_t	*dlights;

	int			num_particles;
	particle_t	*particles;

	int			num_weather_particles;	// rain / snow (caller's buffer: 6000)
	particle_t	*weather_particles;

	int			num_flare_dlights;		// light flares (caller's buffer: 64)
	dlight_t	*flare_dlights;

	int			num_lightpaints;		// (caller's buffer: 32)
	lightpaint_t	*lightpaints;

	float		gun_fov_y;			// vertical fov of the view weapon; 0 = fov_y
} refdef_t;

// The interface tables (retail GetRefAPI: refexport_retail_t / refimport_retail_t; extended GetRefAPIEx: refexport_t /
// refimport_t, size-prefixed, append-only) are in ref_ex.h.
#include "ref_ex.h"
