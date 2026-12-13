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

#include "../qcommon/qcommon.h"
#include "../../ref_gl/ranim.h"

#define	MAX_DLIGHTS		32
#define	MAX_ENTITIES	256		// 128 in the original game; 256 as the community patch. Engine-side array only (r_entities); ref_gl loops num_entities
#define	MAX_PARTICLES	4096
#define	MAX_LIGHTSTYLES	256

// API_VERSION is gone (ref_ex.h: REF_API_VERSION_RETAIL for GetRefAPI, sizes for GetRefAPIEx); it was 10:
//		// refexport_t.api_version: the original ref_gl.dll stores 3; this engine adds refimport_t slot 17 (FS_FileGamedir), so 4; refexport slots 34, 35 (animation layer), so 5; ranim_def_t gains events and mutes, so 6; ranim_event_t gains a kind (the eject event), ranim_def_t the X.eject name, so 7; refexport slot 36 (DrawCharColor) and refimport slots 18-20 (the log, kplog.h), so 8; refexport slot 37 (LogFields), so 9; refimport slot 21 (Con_PrintfArea), so 10

#define POWERSUIT_SCALE		4.0F

#define SHELL_RED_COLOR		0xF2
#define SHELL_GREEN_COLOR	0xD0
#define SHELL_BLUE_COLOR	0xF3

#define SHELL_RG_COLOR		0xDC
//#define SHELL_RB_COLOR		0x86
#define SHELL_RB_COLOR		0x68
#define SHELL_BG_COLOR		0x78

//ROGUE
#define SHELL_DOUBLE_COLOR	0xDF // 223
#define	SHELL_HALF_DAM_COLOR	0x90
#define SHELL_CYAN_COLOR	0x72
//ROGUE

#define SHELL_WHITE_COLOR	0xD7

// Kingpin 1.21 entity_t is 0xEC (236) bytes; the renderer depends on it. Offsets 0x00..0x47 are Quake II's;
// the Kingpin extension 0x48..0xEB:
//   0x48 renderfx2          RF2_* flags (CL_AddPacketEntities, CL_AddViewWeapon ORs in RF2_DIR_LIGHTS); the renderer tests them
//   0x4C invisible_objects  model_part_t.invisible_objects: the MDX sub-object mask (a byte)
//   0x4D skinnum[8]         model_part_t.skinnum[0..7]
//   0x55 has_parts          1 when the entity is built from a model_part_t; the renderer tests it before the shadow test
//   0x58 model_lighting_t   entity_state_t.model_lighting (140 bytes, ends at 0xE4)
//   0xE4 scale              entity_state_t.scale (float, 0 = 1)
//   0xE8 drawn              renderer scratch: set when the entity was drawn in the first (opaque) pass; the second pass draws the rest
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
	int		flags;					// 0x44

	int				renderfx2;				// 0x48 RF2_* (game/q_shared.h)
	byte			invisible_objects;		// 0x4C bit flags of MDX sub-objects NOT to draw
	byte			skinnum_parts[8];		// 0x4D per-object skins of the model part
	byte			has_parts;				// 0x55 1 when built from a model_part_t
	unsigned short	anim;					// 0x56 1-based handle of this frame's animation request (ranim.h), 0 = none (was padding)
	model_lighting_t	model_lighting;		// 0x58 directional model lights (140 bytes)
	float			scale;					// 0xE4 0.0 .. 2.0 (entity_state_t.scale)
	int				drawn;					// 0xE8 renderer scratch: already drawn in the opaque pass
} entity_t;

#define ENTITY_FLAGS  68
// Kingpin 1.21 dlight_t is 0x2C (44) bytes: origin, color and intensity are Quake II's; the renderer reads only those.
// The trailing 16 bytes are Kingpin additions that nothing reads (V_AddLight stores 0 at +0x1C).
typedef struct
{
	vec3_t	origin;
	vec3_t	color;
	float	intensity;
	float	kp_ext[4];				// 0x1C..0x2B, unknown
} dlight_t;

// Kingpin 1.21 particle_t is 0x1C (28) bytes, not Quake II's 0x14: origin, color, alpha as Quake II, then two Kingpin
// fields: kp_type is tested == 0 before a particle is drawn; kp_extra is written but not read by the renderer.
typedef struct
{
	vec3_t	origin;
	int		color;			// 0x0C
	float	alpha;			// 0x10
	int		kp_type;		// 0x14 0 = draw as a normal particle
	int		kp_extra;		// 0x18 written by the client, not read by the renderer
} particle_t;

// Element of refdef_t's third list (lightpaint sources, 0x24 bytes): V_AddLightPaint never writes dword 0; the renderer
// (R_MarkLightpaintSurfaces) reads the origin at +4 and the radius at +0x10.
typedef struct
{
	int		kp_unused0;		// 0x00 never written by V_AddLightPaint
	vec3_t	origin;			// 0x04
	float	radius;			// 0x10 compared with the plane distance in R_MarkLightpaintSurfaces
	float	kp_param[4];	// 0x14..0x23 V_AddLightPaint args 3..6 (meaning unknown)
} lightpaint_t;

typedef struct
{
	float		rgb[3];			// 0.0 - 2.0
	float		white;			// highest of rgb
} lightstyle_t;

// Kingpin 1.21 refdef_t is 0x80 (128) bytes (the renderer copies it whole). Offsets 0x00..0x67 are Quake II's. Three extra
// (count, pointer) pairs follow; V_RenderView fills them from its static arrays:
//   0x68/0x6C: particle_t entries, cap 6000 (V_AddParticle2; drawn by the renderer's weather pass)
//   0x70/0x74: dlight_t-shaped entries, cap 64: V_RenderView creates them for visible light flares
//              (origin = trace hit, colour (1,1,1), intensity 64.0f); used for specular lighting
//   0x78/0x7C: lightpaint_t entries, cap 32 (V_AddLightPaint); the renderer's R_MarkLightpaintSurfaces
// gun_fov_y follows at 0x80, past what the original renderer copies.
typedef struct
{
	int			x, y, width, height;// in virtual screen coordinates
	float		fov_x, fov_y;
	float		vieworg[3];
	float		viewangles[3];
	float		blend[4];			// rgba 0-1 full screen blend
	float		time;				// time is uesed to auto animate
	int			rdflags;			// RDF_UNDERWATER, etc

	byte		*areabits;			// if not NULL, only areas with set bits will be drawn

	lightstyle_t	*lightstyles;	// [MAX_LIGHTSTYLES]

	int			num_entities;
	entity_t	*entities;

	int			num_dlights;
	dlight_t	*dlights;

	int			num_particles;
	particle_t	*particles;

	int			num_weather_particles;	// 0x68
	particle_t	*weather_particles;		// 0x6C [6000]
	int			num_flare_dlights;		// 0x70
	dlight_t	*flare_dlights;			// 0x74 [64]
	int			num_lightpaints;		// 0x78
	lightpaint_t	*lightpaints;		// 0x7C [32]
	float		gun_fov_y;			// vertical fov of the view weapon's own projection (0 = use fov_y)
} refdef_t;

// The interface tables (the original GetRefAPI: refexport_retail_t / refimport_retail_t; the extended GetRefAPIEx:
// refexport_t / refimport_t, size-prefixed, append-only) are in kp-refgl's ref_ex.h.
#include "../../ref_gl/ref_ex.h"
