/*
Copyright (C) 2026 The kp-refgl contributors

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
 * ref_ex.h: the engine <-> renderer interface, retail and extended (not original Kingpin source).
 *
 * A renderer DLL exports up to two entry points:
 *
 *   GetRefAPI    the Kingpin 1.21 interface, frozen: refimport_retail_t (17 slots) passed by value, refexport_retail_t
 *                (api_version + 32 slots) returned by value, api_version REF_API_VERSION_RETAIL. Retail kingpin.exe
 *                only knows this one, so a renderer called through it is in a retail host and uses no extension.
 *   GetRefAPIEx  the extended interface: both tables by pointer, each starting with its own size. An engine that knows it
 *                calls it first and falls back to GetRefAPI (extensions off) when the DLL does not export it.
 *
 * Rules for the extended tables (both directions):
 *   - read a slot only when it lies inside the peer's size and is not NULL; NULL = feature absent;
 *   - slots are only ever appended: never removed, reordered or retyped (a withdrawn feature leaves a NULL slot);
 *   - the engine sets re->size to its own sizeof before the call; the renderer writes no byte at or past re->size;
 *   - the retail slots sit in the same order and with the same types in both families (the X lists below).
 *
 * Data passed by pointer keeps its retail layout and meaning: entity_t (0xEC stride), the first REFDEF_SIZE_RETAIL
 * bytes of refdef_t, dlight_t, particle_t, lightpaint_t. Engine-side extensions of that data are read by the renderer
 * only when the host declares them in refimport_t:
 *   - refdef_t fields past REFDEF_SIZE_RETAIL (gun_fov_y): only below refimport_t.refdef_size;
 *   - entity_t.anim (0x56, retail padding): only with REFEX_HOST_ENTITY_ANIM, and only as a handle into this frame's
 *     SetEntityAnims requests (a retail host never sends any, so the bytes are never used there).
 */
#ifndef REF_EX_H
#define REF_EX_H

#include <stddef.h>

#define REF_API_VERSION_RETAIL	3		// refexport_retail_t.api_version that retail kingpin.exe 1.21 accepts
#define REFEX_ABI				1		// bumped only by an incompatible change of the extended interface (ideally never)
#define REFDEF_SIZE_RETAIL		0x80	// the retail refdef_t ends after lightpaints (0x7C)

// refimport_t.caps: what the host promises beyond the retail interface
#define REFEX_HOST_ENTITY_ANIM	0x00000001	// entity_t.anim is a handle into this frame's SetEntityAnims requests (else ignore it)

// refexport_t.caps: renderer behaviours that are not a slot (none yet)

/* the 32 retail export slots (after api_version), retail order */
#define REF_EXPORTS_RETAIL \
	qboolean	(*Init) (void *hinstance, void *wndproc);			/*  1 */ \
	void	(*Shutdown) (void);										/*  2 */ \
	void	(*BeginRegistration) (char *map);						/*  3 */ \
	struct model_s *(*RegisterModel) (char *name);					/*  4 */ \
	struct image_s *(*RegisterSkin) (char *name);					/*  5 */ \
	struct image_s *(*RegisterPic) (char *name);					/*  6 */ \
	void	(*SetSky) (char *name);									/*  7 */ \
	void	(*SetEnvironmentMap) (float density, vec3_t fogval, float density2, vec3_t fogval2);	/*  8 the two fog colours and densities */ \
	void	(*RegisterModelSkin) (struct model_s *model, char *name);	/*  9 */ \
	void	(*EndRegistration) (void);								/* 10 */ \
	void	(*RenderFrame) (refdef_t *fd);							/* 11 */ \
	void	(*ClearDepthBuffer) (void);								/* 12 */ \
	void	(*DrawGetPicSize) (int *w, int *h, char *name);			/* 13 */ \
	void	(*DrawPic) (int x, int y, char *name);					/* 14 */ \
	void	(*DrawPicAlpha) (int x, int y, char *name, float alpha);	/* 15 */ \
	void	(*DrawStretchPic) (int x, int y, int w, int h, char *name);	/* 16 */ \
	void	(*DrawStretchPicAlpha) (int x, int y, int w, int h, char *name, float alpha);	/* 17 */ \
	void	(*DrawChar) (int x, int y, int c);						/* 18 */ \
	void	(*DrawNewChar) (int x, int y, int c);					/* 19 */ \
	void	(*DrawCharNote) (int x, int y, int c);					/* 20 */ \
	void	(*DrawCharScoreboard) (int x, int y, int c, int arg4, float arg5, float arg6);	/* 21 */ \
	void	(*DrawTileClear) (int x, int y, int w, int h, char *name);	/* 22 */ \
	void	(*DrawFill) (int x, int y, int w, int h, int c);		/* 23 */ \
	void	(*DrawFillRGBAlpha) (int x, int y, int w, int h, float r, float g, float b, float a);	/* 24 */ \
	void	(*DrawFadeScreen) (void);								/* 25 */ \
	void	(*DrawStretchRaw) (int x, int y, int w, int h, int cols, int rows, byte *data);	/* 26 */ \
	void	(*CinematicSetPalette) (const unsigned char *palette);	/* 27 NULL = game palette */ \
	void	(*BeginFrame) (float camera_separation);				/* 28 */ \
	void	(*EndFrame) (void);										/* 29 */ \
	void	(*AppActivate) (qboolean activate);						/* 30 */ \
	void	(*SFXSpritesNew) (int a1, int a2, vec3_t a3, vec3_t a4, int a5, float a6, float a7, float a8, float a9, float a10, float a11, float a12, float a13);	/* 31 */ \
	/* 32: retail ref_gl never sets it (stack garbage) but retail kingpin.exe calls it for TE_FOG_BRUSH. A renderer of  */ \
	/* this family always sets it (a no-op is fine); an engine treats a retail renderer's slot 32 as absent.            */ \
	void	(*AddFogBrush) (void *pos, float f);					/* 32 */

/* the 17 retail import slots, retail order */
#define REF_IMPORTS_RETAIL \
	void	(*Sys_Error) (int err_level, char *str, ...);			/*  0 */ \
	void	(*Cmd_AddCommand) (char *name, void (*cmd) (void));		/*  1 */ \
	void	(*Cmd_RemoveCommand) (char *name);						/*  2 */ \
	int		(*Cmd_Argc) (void);										/*  3 */ \
	char	*(*Cmd_Argv) (int i);									/*  4 */ \
	void	(*Cmd_ExecuteText) (int exec_when, char *text);			/*  5 */ \
	void	(*Con_Printf) (int print_level, char *str, ...);		/*  6 */ \
	int		(*FS_LoadFile) (char *name, void **buf);				/*  7 -1 = absent; buf NULL = existence test */ \
	void	(*FS_FreeFile) (void *buf);								/*  8 */ \
	char	*(*FS_Gamedir) (void);									/*  9 */ \
	cvar_t	*(*Cvar_Get) (char *name, char *value, int flags);		/* 10 */ \
	cvar_t	*(*Cvar_Set) (char *name, char *value);					/* 11 */ \
	void	(*Cvar_SetValue) (char *name, float value);				/* 12 */ \
	qboolean	(*Vid_GetModeInfo) (int *width, int *height, int mode);	/* 13 */ \
	void	(*Vid_MenuInit) (void);									/* 14 */ \
	void	(*Vid_NewWindow) (int width, int height);				/* 15 */ \
	int		(*Com_ServerState) (void);								/* 16 */

// ---- the retail interface (GetRefAPI), frozen ----

typedef struct
{
	int		api_version;			// REF_API_VERSION_RETAIL
	REF_EXPORTS_RETAIL
} refexport_retail_t;

typedef struct
{
	REF_IMPORTS_RETAIL
} refimport_retail_t;

typedef refexport_retail_t	(*GetRefAPI_t) (refimport_retail_t);

#define KP_MAX_FLASHLIGHTS	4
#define RFL_LOCAL			0x00000001	// local player's flashlight (skip RF_VIEWERMODEL in shadow pass)
#define RFL_FIRSTPERSON		0x00000002	// local flashlight viewed in 1st-person (subtle 7-o'clock cone from bezel)
#define RFL_LEFTHAND		0x00000004	// viewmodel mirrored for r_lefthand 1 (5-o'clock mount)

typedef struct rflashlight_s
{
	vec3_t	origin;			// world-space light origin (shoulder/weapon offset)
	vec3_t	forward;		// unit forward direction
	vec3_t	right;			// unit right vector
	vec3_t	up;				// unit up vector
	vec3_t	color;			// linear-ish RGB strength
	float	range;			// max reach in world units (0 = renderer default)
	float	fov_deg;		// full cone FOV in degrees (0 = renderer default)
	int		owner_entnum;	// 1-based entity index to skip self-shadowing (0 = none)
	int		flags;			// RFL_*
} rflashlight_t;

#define KP_MAX_WORLD_WHEELS	64
#define KP_SPR_DOLLAR		0x1A	// KPX: fluttering dollar bill / 1s fading ground decal
#define KP_SPR_ARMOR_PUFF	0x1B	// KPX: lit brown/white armor impact puff

typedef struct rworldwheel_s
{
	vec3_t	origin;			// world-space center of the radial cooldown wheel
	float	radius;			// billboard wheel radius in world units (0 = default ~6.8)
	float	progress;		// 0.0 (just collected) .. 1.0 (ready to respawn)
	vec3_t	color;			// RGB 0..1 ring/spinner tint
	float	alpha;			// overall opacity 0..1
	int		category;		// 0=armor, 1=health, 2=mods, 3=weapons, 4=ammo, 5=powerups
	char	icon[32];		// optional retail pics/<icon>.tga basename (e.g. "h_bazooka")
	float	icon_extent;	// optional ghost icon max world extent in units (0 = auto 50%-of-3D)
} rworldwheel_t;

// ---- the extended interface (GetRefAPIEx) ----

typedef struct refexport_s
{
	int			size;				// set by the engine before the call (its sizeof); the renderer fills no byte past it
	int			abi;				// REFEX_ABI, set by the renderer
	unsigned	caps;				// renderer behaviours (none yet)

	REF_EXPORTS_RETAIL

	// --- extensions (append only) ---
	// 2D drawing (all Draw* calls) in a virtual screen of width/s x height/s until the next BeginFrame/RenderFrame; s=1 resets
	void	(*Set2DScale) (float s);
	// the animation layer (ranim.h): a model's declaration from its X.frames sidecar (NULL = none; valid until the model is freed)
	const ranim_def_t	*(*ModelAnimDef) (struct model_s *model);
	// this frame's animation requests (copied); entity_t.anim = 1 + index. Call before every RenderFrame
	void	(*SetEntityAnims) (const ranim_req_t *reqs, int count);
	// DrawChar in a colour (rgb, 0..1)
	void	(*DrawCharColor) (int x, int y, int num, const float *rgb);
	// the renderer's logfmt fields for the engine's wide log events: what 0 = video/GL, 1 = the last map load
	int		(*LogFields) (int what, char *buf, int size);
	// DrawPicAlpha recoloured by brightness: each texel draws as its largest channel (max of r, g, b) times rgba[0..2] (0..1),
	// so a red or a white picture both draw in the colour at full strength; rgba[3] multiplies the texel's alpha
	void	(*DrawPicColor) (int x, int y, char *name, const float *rgba);
	// Smooth per-vertex RGBA gradient quad in current 2D coords (xy[8] = x0,y0..x3,y3; rgba[16] = r0,g0,b0,a0..r3,g3,b3,a3)
	void	(*DrawQuadRGBA) (const float *xy, const float *rgba);
	// Projected shadow-mapped flashlights for the current frame (call before RenderFrame; returns 1 if GPU projected path is active)
	int		(*SetFlashlights) (const rflashlight_t *lights, int count);
	// Synthesise and cache a first-person weapon handskin image matching a player's body model + skin (returns NULL on fallback)
	struct image_s	*(*BuildHandSkin) (struct model_s *body_model, struct image_s *body_skin, const char *model_dir);
	// Query local-space 3D waist-ring anchor (subobject 0 lowest band) & Z max of a model frame (returns 1 on success)
	int		(*ModelFrameBounds) (struct model_s *model, int frame, float *out_anchor3, float *out_zmax);
	// World-space radial cooldown wheels for the current frame (call before RenderFrame)
	void	(*SetWorldWheels) (const rworldwheel_t *wheels, int count);
	// Query local-space 3D axis-aligned bounding box of a model frame (returns 1 on success)
	int		(*ModelPartBBox) (struct model_s *model, int frame, float *out_mins3, float *out_maxs3);
	// Synthesise and cache a worn/damaged armor skin image from base_skin (wear_state: 0=intact, 1=mid wear, 2=heavy wear)
	struct image_s	*(*BuildArmorWearSkin) (struct image_s *base_skin, int wear_state);
	// Per-frame KPX renderer visual state (synced server/client flags & local HMG flash time in ms; 0=inactive)
	void	(*SetKPXVisuals) (int blood_lighting, int team_grenades, int hmg_muzzle, int hmg_flash_ms);
} refexport_t;

typedef struct refimport_s
{
	int			size;				// sizeof as the engine compiled it
	int			abi;				// REFEX_ABI
	unsigned	caps;				// REFEX_HOST_*
	int			refdef_size;		// sizeof the engine's refdef_t (>= REFDEF_SIZE_RETAIL)

	REF_IMPORTS_RETAIL

	// --- extensions (append only) ---
	// rank of the game directory FS_LoadFile would read the file from (higher = higher priority), -1 if absent
	int		(*FS_FileGamedir) (char *name);
	// the log (kplog.h). log_max[area] is the most verbose level any sink wants; test it before formatting
	void	(*Log_Event) (int area, int level, const char *event, const char *fmt, ...);
	void	(*Log_Printf) (int area, int level, const char *fmt, ...);
	const unsigned char	*log_max;	// [LA_NUM]
	// Con_Printf in a log area
	void	(*Con_PrintfArea) (int area, int print_level, char *str, ...);
} refimport_t;

// returns REFEX_ABI when it filled re, 0 when it declines (the engine then falls back to GetRefAPI)
typedef int	(*GetRefAPIEx_t) (const refimport_t *ri, refexport_t *re);

// the end offset of a field: a peer table of size n has the field when n >= REFEX_END (type, field). Both sides clear
// every slot past the peer's size right after the handshake (RefEx_Clip), so code after it only tests for NULL.
#define REFEX_END(type, field)	(offsetof (type, field) + sizeof (((type *)0)->field))

// clears the bytes of a table past the peer's size n (the slots the peer does not know) and stores the clipped size
#define RefEx_Clip(table, n)	do { if ((size_t)(n) < sizeof (*(table))) memset ((char *)(table) + (n), 0, sizeof (*(table)) - (n)); \
									 (table)->size = (int)((size_t)(n) < sizeof (*(table)) ? (size_t)(n) : sizeof (*(table))); } while (0)

// the size an extended table has when it carries only the retail slots
#define REFEXPORT_SIZE_RETAIL	REFEX_END (refexport_t, AddFogBrush)
#define REFIMPORT_SIZE_RETAIL	REFEX_END (refimport_t, Com_ServerState)

/*
 * GetRefVersion (export of this renderer family; absent from the retail ref_gl.dll): returns
 * (major << 16) | (minor << 8) | patch, and when text is not NULL sets *text to a static string ("kp-refgl 1.1.2").
 * Detect it with GetProcAddress (dll, "GetRefVersion").
 */
typedef int	(*GetRefVersion_t) (const char **text);

// the retail layouts are part of the ABI: 33 and 17 dwords on x86
typedef char	refex_assert_retail_exports[(sizeof (refexport_retail_t) == 33 * sizeof (void *)) ? 1 : -1];
typedef char	refex_assert_retail_imports[(sizeof (refimport_retail_t) == 17 * sizeof (void *)) ? 1 : -1];

#endif	// REF_EX_H
