/*
Copyright (C) 2026 The Community Kingpin contributors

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
 * gl_logstats.c: the renderer's fields for the engine's wide log events. The renderer does not log its own steps at
 * info: it fills r_logstats where it computes the numbers, and the engine asks for them (refexport slot 37, LogFields)
 * when it writes the one event of a startup, a video restart or a map load.
 */
#include "gl_local.h"
#include "gl_core.h"

r_logstats_t	r_logstats;

// the map part starts again with each map (R_BeginRegistration)
void R_LogStatsNewMap (void)
{
	memset (&r_logstats.map, 0, sizeof(r_logstats.map));
}

static int Append (char *buf, int size, int n, const char *fmt, ...)
{
	va_list	args;
	int		k;

	if (n >= size - 1)
		return n;
	va_start (args, fmt);
	k = _vsnprintf (buf + n, size - 1 - n, fmt, args);
	va_end (args);
	if (k < 0)
		return size - 1;
	return n + k;
}

// the map's light grid: used, or ignored and why; nothing for a map without one
static int AppendLightGrid (char *buf, int size, int n, const r_logmap_t *m)
{
	if (m->lightgrid > 0)
		return Append (buf, size, n, " lightgrid=ok lightgrid_points=%d", m->lightgrid_points);
	if (m->lightgrid < 0)
		return Append (buf, size, n, " lightgrid=ignored lightgrid_reason=%s", KPLOG_RQ (m->lightgrid_reason));
	return n;
}

// the map's fine lightmaps: the faces that have one and those kept at 16 units, and why; nothing for a map without the lump
static int AppendFineLightmaps (char *buf, int size, int n, const r_logmap_t *m)
{
	if (!m->finelm)
		return n;
	n = Append (buf, size, n, " finelm_faces=%d finelm_kept16=%d", m->finelm_faces, m->finelm_kept16);
	if (m->finelm_reason[0])
		n = Append (buf, size, n, " finelm_reason=%s", KPLOG_RQ (m->finelm_reason));
	return n;
}

/*
 * what 0: the video/GL state (mode, GL strings, what the GPU path and PBR can use)
 * what 1: the last map load (world buffer, lighting path, light grid, fine lightmaps, overlay, model buffers)
 * what 2: the frame just drawn (the number of live sprites)
 * Writes logfmt fields (no leading space) into buf; returns their length.
 */
int R_LogFields (int what, char *buf, int size)
{
	r_logmap_t	*m = &r_logstats.map;
	int			n = 0;

	if (size < 1)
		return 0;
	buf[0] = 0;
	if (what == 0)
	{
		n = Append (buf, size, n, "mode=%dx%d fullscreen=%d msaa=%d gl_vendor=%s gl_renderer=%s gl_version=%s glsl=%d.%02d gpu_path=%d",
			r_logstats.mode_w, r_logstats.mode_h, r_logstats.fullscreen, r_logstats.msaa, KPLOG_RQ (gl_config.vendor_string),
			KPLOG_RQ (gl_config.renderer_string), KPLOG_RQ (gl_config.version_string), glcaps.glsl_major, glcaps.glsl_minor, glcaps.gpu_ok ? 1 : 0);
		if (glcaps.pbr_ok)
			n = Append (buf, size, n, " pbr=1");
		else
			n = Append (buf, size, n, " pbr=0 pbr_reason=%s", KPLOG_RQ (glcaps.pbr_reason));
		n = Append (buf, size, n, " aniso=%d", (int)glcaps.max_anisotropy);
	}
	else if (what == 1)
	{
		n = Append (buf, size, n, "world_surfs=%d world_verts=%d world_mb=%.2f", m->world_surfs, m->world_verts, m->world_verts * 28 / 1048576.0);
		if (m->lighting_cpu)
			n = Append (buf, size, n, " lighting=cpu lighting_reason=%s", KPLOG_RQ (m->lighting_reason));
		else if (m->lightmap_pages)
			n = Append (buf, size, n, " lighting=shader lightmap_pages=%d", m->lightmap_pages);
		n = AppendLightGrid (buf, size, n, m);
		n = AppendFineLightmaps (buf, size, n, m);
		if (m->overlay_file[0])
			n = Append (buf, size, n, " overlay=%s overlay_pieces=%d overlay_surfs=%d overlay_hidden_faces=%d overlay_pages=%d overlay_used=%d",
				KPLOG_RQ (m->overlay_file), m->overlay_pieces, m->overlay_surfs, m->overlay_hidden, m->overlay_pages, m->overlay_used);
		if (m->overlay_file[0] && m->overlay_lights_ignored)
			n = Append (buf, size, n, " overlay_lights_ignored=%d", m->overlay_lights_ignored);
		if (m->overlay_file[0] && m->overlay_drips)
			n = Append (buf, size, n, " overlay_drips=%d", m->overlay_drips);
		if (m->model_buffers)
			n = Append (buf, size, n, " model_buffers=%d model_mb=%.2f", m->model_buffers, m->model_bytes / 1048576.0);
	}
	else if (what == 2)
		n = Append (buf, size, n, "sprites=%d", SPR_Count ());
	return n;
}
