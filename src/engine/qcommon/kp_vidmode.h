/*
 * kp_vidmode.h: Pure, OS-independent display-mode fallback and window-fit helpers.
 *
 * Shared by ref_gl (glw_imp.c), engine (vid_dll.c), and offline unit tests (hudvote_test.c).
 * Keeps saved high-resolution configs intact when moving temporarily to a smaller monitor
 * by stepping down cleanly to the largest allowed fitting resolution.
 */
#ifndef KP_VIDMODE_H
#define KP_VIDMODE_H

#include <math.h>

typedef struct kp_vid_size_s
{
	int width;
	int height;
} kp_vid_size_t;

/*
 * Returns 1 if gl_mode holds a valid classic mode index (0..num_classic_modes-1) that
 * should clear vid_size when changed from the console. Rejects invalid sentinels like -1
 * so stray/legacy CLI flags never wipe the user's saved vid_size.
 */
static int KP_VidMode_ShouldClearVidSizeOnGlMode (int gl_mode_val, int num_classic_modes)
{
	return (gl_mode_val >= 0 && gl_mode_val < num_classic_modes) ? 1 : 0;
}

/*
 * Selects the largest allowed resolution from modes[0..count-1] that fits within
 * (max_w x max_h) and is at least 640x480.
 *
 * Ranking:
 *   1. Largest pixel area (w * h)
 *   2. On equal area, closest aspect ratio to req_w / req_h
 *   3. On equal aspect delta, wider mode
 *
 * Returns 1 and writes *out_w/*out_h on success, 0 if no mode fits.
 */
static int KP_VidMode_PickLargestFitting (const kp_vid_size_t *modes, int count,
	int req_w, int req_h, int max_w, int max_h, int *out_w, int *out_h)
{
	int i;
	int best_w = 0, best_h = 0;
	long long best_area = -1;
	double best_aspect_diff = 1e9;
	double req_aspect = (req_w > 0 && req_h > 0) ? ((double)req_w / (double)req_h) : (16.0 / 9.0);

	if (!modes || count <= 0 || max_w < 640 || max_h < 480)
		return 0;

	for (i = 0; i < count; i++)
	{
		int w = modes[i].width;
		int h = modes[i].height;
		long long area;
		double diff;

		if (w < 640 || h < 480)
			continue;
		if (w > max_w || h > max_h)
			continue;

		area = (long long)w * (long long)h;
		diff = fabs (((double)w / (double)h) - req_aspect);

		if (area > best_area
			|| (area == best_area && diff + 1e-6 < best_aspect_diff)
			|| (area == best_area && fabs (diff - best_aspect_diff) <= 1e-6 && w > best_w))
		{
			best_area = area;
			best_aspect_diff = diff;
			best_w = w;
			best_h = h;
		}
	}

	if (best_w <= 0 || best_h <= 0)
		return 0;

	if (out_w) *out_w = best_w;
	if (out_h) *out_h = best_h;
	return 1;
}

/*
 * Computes an appropriate windowed client size when launching on a monitor of size
 * (mon_w x mon_h) with usable work area (work_w x work_h) and non-client window chrome
 * (frame_w x frame_h).
 *
 * - If req_w <= mon_w && req_h <= mon_h: leaves (req_w, req_h) untouched and returns 0
 *   (preserves intentional full-size windows such as 1920x1080 windowed on a 1920x1080 display).
 * - If req_w > mon_w || req_h > mon_h: steps down to the largest allowed mode that fits
 *   inside the usable work area minus chrome (falling back to proportional clamp if no
 *   listed mode fits comfortably), writes *out_w/*out_h, and returns 1.
 */
static int KP_VidMode_FitWindowed (const kp_vid_size_t *modes, int count,
	int req_w, int req_h, int mon_w, int mon_h, int work_w, int work_h,
	int frame_w, int frame_h, int *out_w, int *out_h)
{
	int max_cw, max_ch;
	int fit_w = 0, fit_h = 0;

	if (mon_w < 640 || mon_h < 480)
		return 0;

	if (req_w <= mon_w && req_h <= mon_h)
	{
		if (out_w) *out_w = req_w;
		if (out_h) *out_h = req_h;
		return 0;
	}

	if (work_w <= 0 || work_w > mon_w) work_w = mon_w;
	if (work_h <= 0 || work_h > mon_h) work_h = mon_h;
	if (frame_w < 0) frame_w = 0;
	if (frame_h < 0) frame_h = 0;

	max_cw = work_w - frame_w;
	max_ch = work_h - frame_h;
	if (max_cw < 640) max_cw = (mon_w >= 640) ? 640 : mon_w;
	if (max_ch < 480) max_ch = (mon_h >= 480) ? 480 : mon_h;

	if (KP_VidMode_PickLargestFitting (modes, count, req_w, req_h, max_cw, max_ch, &fit_w, &fit_h))
	{
		if (out_w) *out_w = fit_w;
		if (out_h) *out_h = fit_h;
		return 1;
	}

	/* Fallback if display mode list has no entry fitting inside the work area: proportional clamp */
	{
		double sx = (req_w > 0) ? ((double)max_cw / (double)req_w) : 1.0;
		double sy = (req_h > 0) ? ((double)max_ch / (double)req_h) : 1.0;
		double s = (sx < sy) ? sx : sy;
		if (s > 1.0) s = 1.0;
		fit_w = (int)(req_w * s + 0.5) & ~1;
		fit_h = (int)(req_h * s + 0.5) & ~1;
		if (fit_w > max_cw) fit_w = max_cw;
		if (fit_h > max_ch) fit_h = max_ch;
		if (fit_w < 640) fit_w = 640;
		if (fit_h < 480) fit_h = 480;
	}

	if (out_w) *out_w = fit_w;
	if (out_h) *out_h = fit_h;
	return 1;
}

/*
 * Pulls an off-screen saved window position back onto the target monitor's work area
 * so disconnecting a secondary monitor never strands the game window off-screen.
 * Returns 1 if adjusted, 0 if unchanged.
 */
static int KP_VidMode_ClampWindowPos (int x, int y, int outer_w, int outer_h,
	int work_left, int work_top, int work_right, int work_bottom,
	int *out_x, int *out_y)
{
	int nx = x, ny = y;
	int work_w = work_right - work_left;
	int work_h = work_bottom - work_top;

	if (work_w <= 0 || work_h <= 0)
	{
		if (out_x) *out_x = x;
		if (out_y) *out_y = y;
		return 0;
	}

	/* Ensure top-left title bar sits within work area and window isn't pushed past right/bottom */
	if (nx + outer_w > work_right)
		nx = work_right - outer_w;
	if (ny + outer_h > work_bottom)
		ny = work_bottom - outer_h;
	if (nx < work_left)
		nx = work_left;
	if (ny < work_top)
		ny = work_top;

	if (out_x) *out_x = nx;
	if (out_y) *out_y = ny;
	return (nx != x || ny != y) ? 1 : 0;
}

#endif /* KP_VIDMODE_H */
