#include "client.h"
#include "rd_engine_joy.h"
#include "kpx_ragdoll_plugin.h"

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int r_numentities;

/* Compile-time ABI/protocol checks against rd_kp_constants.h inside ragdoll.dll. */
typedef char kpx_chk_max_qpath[(MAX_QPATH == 64) ? 1 : -1];
typedef char kpx_chk_max_clients[(MAX_CLIENTS == 256) ? 1 : -1];
typedef char kpx_chk_cvar_archive[(CVAR_ARCHIVE == 1) ? 1 : -1];
typedef char kpx_chk_contents_solid[(CONTENTS_SOLID == 1) ? 1 : -1];
typedef char kpx_chk_mask_solid[(MASK_SOLID == (CONTENTS_SOLID | CONTENTS_WINDOW)) ? 1 : -1];
typedef char kpx_chk_ev_player_tp[(EV_PLAYER_TELEPORT == 22) ? 1 : -1];
typedef char kpx_chk_ev_other_tp[(EV_OTHER_TELEPORT == 23) ? 1 : -1];
typedef char kpx_chk_lighting_sz[(sizeof(model_lighting_t) <= 512) ? 1 : -1];

static HMODULE g_dll = NULL;
static const kpx_ragdoll_plugin_t *g_plugin = NULL;
static void *g_pending_renderer = NULL;
static void *g_pending_game = NULL;

static void host_com_printf(const char *fmt, ...)
{
	char buf[4096];
	va_list ap;

	if (!fmt)
		return;
	va_start(ap, fmt);
	_vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	va_end(ap);
	buf[sizeof(buf) - 1] = 0;
	Com_Printf("%s", buf);
}

static void *host_cvar_get(const char *name, const char *val, int flags)
{
	return (void *)Cvar_Get((char *)name, (char *)val, flags);
}

static void host_cvar_set(const char *name, const char *val)
{
	Cvar_Set((char *)name, (char *)val);
}

static float host_cvar_float(void *handle)
{
	cvar_t *v = (cvar_t *)handle;
	return v ? v->value : 0.0f;
}

static const char *host_cvar_string(void *handle)
{
	cvar_t *v = (cvar_t *)handle;
	return (v && v->string) ? v->string : "";
}

static int host_cvar_modified(void *handle)
{
	cvar_t *v = (cvar_t *)handle;
	return (v && v->modified) ? 1 : 0;
}

static void host_cvar_clear_modified(void *handle)
{
	cvar_t *v = (cvar_t *)handle;
	if (v)
		v->modified = false;
}

static float host_cvar_var_value(const char *name)
{
	return Cvar_VariableValue((char *)name);
}

static char g_plugin_cmds[32][64];
static int g_plugin_cmd_count = 0;

static void host_cmd_add(const char *name, void (*fn)(void))
{
	if (name && name[0] && g_plugin_cmd_count < 32) {
		char *dst = g_plugin_cmds[g_plugin_cmd_count++];
		strncpy(dst, name, 63);
		dst[63] = 0;
		Cmd_AddCommand(dst, fn);
		return;
	}
	Cmd_AddCommand((char *)name, fn);
}

static int host_cmd_argc(void)
{
	return Cmd_Argc();
}

static const char *host_cmd_argv(int idx)
{
	return Cmd_Argv(idx);
}

static int host_fs_load_file(const char *path, void **buf)
{
	return FS_LoadFile((char *)path, buf);
}

static void host_fs_free_file(void *buf)
{
	FS_FreeFile(buf);
}

static const char *host_fs_gamedir(void)
{
	return FS_Gamedir();
}

static int host_client_is_active(void)
{
	return (cls.state == ca_active) ? 1 : 0;
}

static int host_server_is_game(void)
{
	return (Com_ServerState() == 2) ? 1 : 0;
}

static double host_client_time_sec(void)
{
	return cl.time * 0.001;
}

static int host_client_serverframe(void)
{
	return cl.frame.serverframe;
}

static float host_client_lerpfrac(void)
{
	return cl.lerpfrac;
}

static int host_client_playernum(void)
{
	return cl.playernum;
}

static int host_client_max_edicts(void)
{
	return CL_MAX_EDICTS();
}

static int host_client_max_models(void)
{
	return CL_MAX_MODELS();
}

static int host_client_cs_models(void)
{
	return CL_CS_MODELS();
}

static void host_client_pmove_origin(float out[3])
{
	out[0] = (float)cl.frame.playerstate.pmove.origin[0] * 0.125f;
	out[1] = (float)cl.frame.playerstate.pmove.origin[1] * 0.125f;
	out[2] = (float)cl.frame.playerstate.pmove.origin[2] * 0.125f;
}

static int host_client_get_live_entity(int entnum, float out_origin[3], float out_angles[3])
{
	if (!cl_entities || entnum < 1 || entnum >= CL_MAX_EDICTS())
		return 0;
	if (cl_entities[entnum].serverframe != cl.frame.serverframe)
		return 0;
	VectorCopy(cl_entities[entnum].current.origin, out_origin);
	VectorCopy(cl_entities[entnum].current.angles, out_angles);
	return 1;
}

static const char *host_client_configstring(int index)
{
	if (!cl.configstrings || index < 0 || index >= CL_MAX_CONFIGSTRINGS())
		return "";
	return cl.configstrings[index];
}

static int host_client_is_team_game(void)
{
	if (!cl.configstrings)
		return 0;
	return strstr(cl.configstrings[CS_STATUSBAR], "teams ") ? 1 : 0;
}

static int host_cm_num_inline_models(void)
{
	return CM_NumInlineModels();
}

static int host_cm_point_contents(const float point[3], int headnode)
{
	vec3_t p;
	p[0] = point[0];
	p[1] = point[1];
	p[2] = point[2];
	return CM_PointContents(p, headnode);
}

static int host_cm_box_trace(const float start[3], const float end[3], const float mins[3], const float maxs[3],
	int headnode, int mask, float *out_fraction, float out_endpos[3])
{
	vec3_t s, e, mn, mx;
	trace_t tr;

	VectorCopy(start, s);
	VectorCopy(end, e);
	VectorCopy(mins, mn);
	VectorCopy(maxs, mx);
	tr = CM_BoxTrace(s, e, mn, mx, headnode, mask);
	if (out_fraction)
		*out_fraction = tr.fraction;
	if (out_endpos)
		VectorCopy(tr.endpos, out_endpos);
	return tr.startsolid ? 1 : 0;
}

static int host_cm_enum_model_brushes(unsigned int model, kpx_ragdoll_brush_cb_t cb, void *user)
{
	return CM_EnumRagdollModelBrushes(model, (cm_ragdoll_brush_cb_t)cb, user);
}

static void host_spawn_local_gibs(const float pos[3], const float dir[3], int count, int k, int r, float w)
{
	CL_SpawnLocalGibs(pos, dir, count, k, r, w);
}

static int host_add_synthetic_part(
	int ci_idx,
	int part_j,
	const float origin[3],
	const float angles[3],
	int frame,
	int oldframe,
	int use_lerp,
	float scale,
	const void *model_lighting,
	size_t lighting_bytes,
	int has_lighting,
	int renderfx2,
	int bright_team,
	uint32_t invisible_objects)
{
	clientinfo_t *ci;
	entity_t ent;
	int pre_add;
	float lf;

	if (part_j < 0 || part_j >= 3)
		return -1;
	ci = (ci_idx >= 0 && ci_idx < MAX_CLIENTS && cl.clientinfo && cl.clientinfo[ci_idx].model[0])
		? &cl.clientinfo[ci_idx] : &cl.baseclientinfo;
	memset(&ent, 0, sizeof(ent));
	ent.model = ci->model[part_j];
	ent.skin = ci->skin[part_j];
	if (!ent.model || !ent.skin) {
		ent.model = cl.baseclientinfo.model[part_j];
		ent.skin = cl.baseclientinfo.skin[part_j];
	}
	if (!ent.model)
		return -1;

	pre_add = r_numentities;
	VectorCopy(origin, ent.origin);
	VectorCopy(origin, ent.oldorigin);
	VectorCopy(angles, ent.angles);
	ent.frame = frame;
	ent.oldframe = oldframe;
	lf = cl.lerpfrac;
	if (lf < 0.0f) lf = 0.0f;
	if (lf > 1.0f) lf = 1.0f;
	ent.backlerp = use_lerp ? (1.0f - lf) : 0.0f;
	ent.scale = scale;
	if (has_lighting && model_lighting && lighting_bytes == sizeof(ent.model_lighting))
		memcpy(&ent.model_lighting, model_lighting, sizeof(ent.model_lighting));
	ent.flags = RF_MINLIGHT;
	ent.renderfx2 = (has_lighting && ent.model_lighting.num_dir_lights > 0 && (renderfx2 & RF2_DIR_LIGHTS))
		? RF2_DIR_LIGHTS : 0;
	if (bright_team > 0) {
		ent.flags |= RF_FULLBRIGHT | (bright_team >= 2 ? RF_OVERBRIGHT : 0);
		ent.renderfx2 &= ~RF2_DIR_LIGHTS;
	}
	ent.invisible_objects = invisible_objects;
	ent.has_parts = 1;
	V_AddEntity(&ent);
	return (r_numentities > pre_add) ? (r_numentities - 1) : -1;
}

static void host_extract_entity_pose(
	const void *entity,
	float origin[3],
	float oldorigin[3],
	float angles[3],
	int *frame,
	int *oldframe,
	float *backlerp,
	float *scale)
{
	const entity_t *e = (const entity_t *)entity;
	VectorCopy(e->origin, origin);
	VectorCopy(e->oldorigin, oldorigin);
	VectorCopy(e->angles, angles);
	*frame = e->frame;
	*oldframe = e->oldframe;
	*backlerp = e->backlerp;
	*scale = e->scale;
}

static int host_client_enum_inline_entities(kpx_ragdoll_inline_ent_cb_t cb, void *user)
{
	int i;
	int num_cmodels;
	int max_edicts;
	int max_models;
	int cs_models;
	double frame_sec;
	double end_sec;
	double start_sec;

	if (!cb)
		return 0;
	if (!cl.frame.valid || cl.frame.serverframe < 0 || cl.frame.num_entities <= 0)
		return 1;
	if (!cl_entities || !cl_parse_entities || !cl.configstrings || !cl.model_clip)
		return 1;
	if (cl_model_clip_gen != CM_MapGeneration())
		return 1;
	num_cmodels = CM_NumInlineModels();
	if (num_cmodels < 2)
		return 1;

	max_edicts = CL_MAX_EDICTS();
	max_models = CL_MAX_MODELS();
	cs_models = CL_CS_MODELS();
	frame_sec = (cls.frame_msec > 0) ? ((double)cls.frame_msec * 0.001) : 0.1;
	end_sec = (double)cl.frame.servertime * 0.001;
	start_sec = end_sec - frame_sec;
	if (start_sec < 0.0)
		start_sec = 0.0;
	if (end_sec < start_sec)
		end_sec = start_sec;

	for (i = 0; i < cl.frame.num_entities; ++i) {
		const entity_state_t *s1;
		const centity_t *cent;
		const char *name;
		int model_num;
		int continuous = 0;
		const float *prev_org;
		const float *prev_ang;
		const float *cur_org;
		const float *cur_ang;

		s1 = &cl_parse_entities[(cl.frame.parse_entities + i) & cl_parse_entities_mask];
		if (s1->solid != 31)
			continue;
		if (s1->number <= 0 || s1->number >= max_edicts)
			continue;
		if (s1->modelindex <= 0 || s1->modelindex >= max_models)
			continue;
		if (!cl.model_clip[s1->modelindex])
			continue;
		name = cl.configstrings[cs_models + s1->modelindex];
		if (!name || name[0] != '*' || name[1] < '0' || name[1] > '9')
			continue;
		model_num = atoi(name + 1);
		if (model_num < 1 || model_num >= num_cmodels)
			continue;

		cent = &cl_entities[s1->number];
		cur_org = s1->origin;
		cur_ang = s1->angles;
		prev_org = s1->origin;
		prev_ang = s1->angles;

		if (cent->serverframe == cl.frame.serverframe &&
			cent->prev.solid == 31 &&
			cent->prev.modelindex == s1->modelindex &&
			s1->event != EV_OTHER_TELEPORT &&
			s1->event != EV_PLAYER_TELEPORT &&
			fabs((double)(cent->current.origin[0] - cent->prev.origin[0])) <= 512.0 &&
			fabs((double)(cent->current.origin[1] - cent->prev.origin[1])) <= 512.0 &&
			fabs((double)(cent->current.origin[2] - cent->prev.origin[2])) <= 512.0) {
			continuous = 1;
			prev_org = cent->prev.origin;
			prev_ang = cent->prev.angles;
			cur_org = cent->current.origin;
			cur_ang = cent->current.angles;
		}

		if (!cb((uint32_t)s1->number, (unsigned int)model_num, cl.frame.serverframe,
			start_sec, end_sec, prev_org, prev_ang, cur_org, cur_ang, continuous, user))
			return 0;
	}
	return 1;
}

static int host_client_sv_fps(void)
{
	return cls.sv_fps;
}

static kpx_ragdoll_host_t g_host = {
	KPX_RAGDOLL_PLUGIN_ABI,
	(uint32_t)sizeof(kpx_ragdoll_host_t),
	sizeof(entity_t),

	host_com_printf,

	host_cvar_get,
	host_cvar_set,
	host_cvar_float,
	host_cvar_string,
	host_cvar_modified,
	host_cvar_clear_modified,
	host_cvar_var_value,

	host_cmd_add,
	host_cmd_argc,
	host_cmd_argv,

	host_fs_load_file,
	host_fs_free_file,
	host_fs_gamedir,

	host_client_is_active,
	host_server_is_game,
	host_client_time_sec,
	host_client_serverframe,
	host_client_lerpfrac,
	host_client_playernum,
	host_client_max_edicts,
	host_client_max_models,
	host_client_cs_models,
	host_client_pmove_origin,
	host_client_get_live_entity,
	host_client_configstring,
	host_client_is_team_game,

	host_cm_num_inline_models,
	host_cm_point_contents,
	host_cm_box_trace,
	host_cm_enum_model_brushes,

	host_spawn_local_gibs,
	host_add_synthetic_part,
	host_extract_entity_pose,
	host_client_enum_inline_entities,
	host_client_sv_fps
};

int rd_joy_plugin_loaded(void)
{
	return (g_plugin != NULL) ? 1 : 0;
}

void rd_joy_init(void)
{
	char dll_path[MAX_PATH];
	DWORD len;
	kpx_ragdoll_get_api_fn get_api;
	const kpx_ragdoll_plugin_t *api;

	if (g_plugin)
		return;

	len = GetModuleFileNameA(NULL, dll_path, sizeof(dll_path));
	if (len > 0 && len < sizeof(dll_path)) {
		char *slash = strrchr(dll_path, '\\');
		if (!slash)
			slash = strrchr(dll_path, '/');
		if (slash && (size_t)(slash - dll_path) + 14 < sizeof(dll_path)) {
			strcpy(slash + 1, "ragdoll.dll");
			g_dll = LoadLibraryA(dll_path);
		}
	}
	if (!g_dll)
		g_dll = LoadLibraryA("ragdoll.dll");

	if (!g_dll) {
		Cvar_Get("cl_ragdoll", "0", CVAR_ARCHIVE);
		Com_Printf("KPX: ragdoll.dll not found; running without ragdoll plugin.\n");
		return;
	}

	get_api = (kpx_ragdoll_get_api_fn)GetProcAddress(g_dll, "KPX_GetRagdollPluginAPI");
	api = get_api ? get_api(&g_host) : NULL;
	if (!api || api->abi_version != KPX_RAGDOLL_PLUGIN_ABI ||
		api->struct_bytes < sizeof(kpx_ragdoll_plugin_t)) {
		Com_Printf("KPX: ragdoll.dll ABI mismatch; running without ragdoll plugin.\n");
		FreeLibrary(g_dll);
		g_dll = NULL;
		Cvar_Get("cl_ragdoll", "0", CVAR_ARCHIVE);
		return;
	}

	g_plugin = api;
	Com_Printf("KPX: loaded ragdoll.dll (%s)\n",
		api->plugin_version ? api->plugin_version : "unknown");

	if (g_plugin->init)
		g_plugin->init();
	{
		cvar_t *cv_rd = Cvar_FindVar("cl_ragdoll");
		if (cv_rd)
			cv_rd->flags |= CVAR_ARCHIVE;
	}
	if (g_pending_renderer && g_plugin->attach_renderer)
		g_plugin->attach_renderer(g_pending_renderer);
	if (g_pending_game && g_plugin->attach_game)
		g_plugin->attach_game(g_pending_game);
}

void rd_joy_shutdown(void)
{
	int i;

	if (g_plugin && g_plugin->shutdown)
		g_plugin->shutdown();
	for (i = 0; i < g_plugin_cmd_count; ++i)
		Cmd_RemoveCommand(g_plugin_cmds[i]);
	g_plugin_cmd_count = 0;
	g_plugin = NULL;
	g_pending_renderer = NULL;
	g_pending_game = NULL;
	if (g_dll) {
		FreeLibrary(g_dll);
		g_dll = NULL;
	}
}

void rd_joy_disconnect(void)
{
	if (g_plugin && g_plugin->disconnect)
		g_plugin->disconnect();
}

void rd_joy_attach_renderer(void *reflib_hinstance)
{
	g_pending_renderer = reflib_hinstance;
	if (g_plugin && g_plugin->attach_renderer)
		g_plugin->attach_renderer(reflib_hinstance);
}

void rd_joy_detach_renderer(void)
{
	g_pending_renderer = NULL;
	if (g_plugin && g_plugin->detach_renderer)
		g_plugin->detach_renderer();
}

void rd_joy_attach_game(void *game_hinstance)
{
	g_pending_game = game_hinstance;
	if (g_plugin && g_plugin->attach_game)
		g_plugin->attach_game(game_hinstance);
}

void rd_joy_detach_game(void)
{
	g_pending_game = NULL;
	if (g_plugin && g_plugin->detach_game)
		g_plugin->detach_game();
}

void rd_joy_server_spawn(const char *mapname)
{
	if (g_plugin && g_plugin->server_spawn)
		g_plugin->server_spawn(mapname);
}

void rd_joy_server_boundary(int server_frame)
{
	if (g_plugin && g_plugin->server_boundary)
		g_plugin->server_boundary(server_frame);
}

void rd_joy_server_frame_begin(int server_frame)
{
	if (g_plugin && g_plugin->server_frame_begin)
		g_plugin->server_frame_begin(server_frame);
}

void rd_joy_server_packets_done(void)
{
	if (g_plugin && g_plugin->server_packets_done)
		g_plugin->server_packets_done();
}

void rd_joy_server_frame_end(void)
{
	if (g_plugin && g_plugin->server_frame_end)
		g_plugin->server_frame_end();
}

void rd_joy_server_shutdown(void)
{
	if (g_plugin && g_plugin->server_shutdown)
		g_plugin->server_shutdown();
}

void rd_joy_client_map(const char *mapname)
{
	if (g_plugin && g_plugin->client_map)
		g_plugin->client_map(mapname);
}

void rd_joy_apply_server_rgt(const char *vfs_path)
{
	if (g_plugin && g_plugin->apply_server_rgt)
		g_plugin->apply_server_rgt(vfs_path);
}

void rd_joy_set_clientinfo_models(int client_idx, const char *dir, const char *head_override)
{
	if (g_plugin && g_plugin->set_clientinfo_models)
		g_plugin->set_clientinfo_models(client_idx, dir, head_override);
}

void rd_joy_scene_clear(void)
{
	if (g_plugin && g_plugin->scene_clear)
		g_plugin->scene_clear();
}

void rd_joy_begin_snapshot(uint32_t server_frame, double cl_time_sec)
{
	if (g_plugin && g_plugin->begin_snapshot)
		g_plugin->begin_snapshot(server_frame, cl_time_sec);
}

void rd_joy_observe_alive(uint32_t entnum, const float origin[3], const float angles[3])
{
	if (g_plugin && g_plugin->observe_alive)
		g_plugin->observe_alive(entnum, origin, angles);
}

void rd_joy_observe_alive_info(uint32_t entnum, int skinnum, const float origin[3], const float angles[3], float scale)
{
	if (g_plugin && g_plugin->observe_alive_info)
		g_plugin->observe_alive_info(entnum, skinnum, origin, angles, scale);
}

void rd_joy_observe_lighting(uint32_t entnum, const void *model_lighting, size_t lighting_bytes, int renderfx2, int flags)
{
	if (g_plugin && g_plugin->observe_lighting)
		g_plugin->observe_lighting(entnum, model_lighting, lighting_bytes, renderfx2, flags);
}

void rd_joy_observe_entity(
	uint32_t entnum,
	int is_player,
	int max_clients,
	int modelindex,
	int skinnum,
	int event_id,
	int frame,
	const float origin[3],
	float render_z,
	const float angles[3],
	float scale,
	const uint32_t invisible_objects[3],
	const char *const model_names[3])
{
	if (g_plugin && g_plugin->observe_entity)
		g_plugin->observe_entity(
			entnum, is_player, max_clients, modelindex, skinnum,
			event_id, frame, origin, render_z, angles, scale,
			invisible_objects, model_names);
}

void rd_joy_get_invisible(uint32_t entnum, uint32_t out_inv[3])
{
	if (g_plugin && g_plugin->get_invisible) {
		g_plugin->get_invisible(entnum, out_inv);
	} else if (out_inv) {
		out_inv[0] = 0u;
		out_inv[1] = 0u;
		out_inv[2] = 0u;
	}
}

int rd_joy_has_actor(uint32_t entnum)
{
	if (g_plugin && g_plugin->has_actor)
		return g_plugin->has_actor(entnum);
	return 0;
}

void rd_joy_bind_entity(int render_ent_index, uint32_t slot, uint32_t part)
{
	if (g_plugin && g_plugin->bind_entity)
		g_plugin->bind_entity(render_ent_index, slot, part);
}

void rd_joy_emit_synthetic_corpses(void)
{
	if (g_plugin && g_plugin->emit_synthetic_corpses)
		g_plugin->emit_synthetic_corpses();
}

void rd_joy_end_snapshot(void)
{
	if (g_plugin && g_plugin->end_snapshot)
		g_plugin->end_snapshot();
}

void rd_joy_scene_sort(void *entities, size_t count, size_t stride,
	int (*compare)(const void *, const void *))
{
	if (!entities || !count || !compare)
		return;
	if (g_plugin && g_plugin->scene_sort) {
		g_plugin->scene_sort(entities, count, stride, compare);
		return;
	}
	qsort(entities, count, stride, compare);
}

void rd_joy_before_render(double cl_time_sec, const void *entities, int count)
{
	if (g_plugin && g_plugin->before_render)
		g_plugin->before_render(cl_time_sec, entities, count);
}

void rd_joy_muzzleflash(int entnum, const float origin[3], const float angles[3], int weapon, int silenced, int origin_is_eye)
{
	if (g_plugin && g_plugin->muzzleflash)
		g_plugin->muzzleflash(entnum, origin, angles, weapon, silenced, origin_is_eye);
}

void rd_joy_bullet_impact(int te_type, const float pos[3], const float dir[3], int has_dir)
{
	if (g_plugin && g_plugin->bullet_impact)
		g_plugin->bullet_impact(te_type, pos, dir, has_dir);
}

void rd_joy_flush_impacts(void)
{
	if (g_plugin && g_plugin->flush_impacts)
		g_plugin->flush_impacts();
}

void rd_joy_explosion(int te_type, const float pos[3], int raw_cnt)
{
	if (g_plugin && g_plugin->explosion)
		g_plugin->explosion(te_type, pos, raw_cnt);
}

int rd_joy_should_defer_gibs(void)
{
	if (g_plugin && g_plugin->should_defer_gibs)
		return g_plugin->should_defer_gibs();
	return 0;
}

void rd_joy_queue_gib(const float pos[3], const float dir[3], int cnt, int k, int r, float w)
{
	if (g_plugin && g_plugin->queue_gib)
		g_plugin->queue_gib(pos, dir, cnt, k, r, w);
}

int rd_joy_actor_position(uint32_t entnum, float out_pos[3])
{
	if (g_plugin && g_plugin->actor_position)
		return g_plugin->actor_position(entnum, out_pos);
	return 0;
}
