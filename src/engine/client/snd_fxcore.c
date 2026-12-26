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
 * snd_fxcore.c: Pure DSP & spatial-acoustics core for KPX optional audio features.
 *   - 2-pole Butterworth Topology-Preserving Transform State-Variable Filter (TPT SVF)
 *     with per-sample multiplicative cutoff smoothing, linear gain ramping, and 1e-15f denormal flushing.
 *   - Distance air-absorption, multi-ray doorway/corner diffraction occlusion, and underwater muffling.
 *   - Velocity-based Doppler pitch shift with teleport/first-frame safety and 32.32 fractional resampler.
 */
#include "snd_fxcore.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define SNDFX_PI                3.14159265358979323846f
#define SNDFX_BUTTERWORTH_K     1.41421356237309504880f /* sqrt(2): Q = 1/sqrt(2), flat passband */
#define SNDFX_G_RAMP_TAU_SEC    0.018f                  /* ~18 ms per e-fold (~50 ms across 4 octaves) */
#define SNDFX_GAIN_RAMP_SEC     0.025f                  /* 25 ms full-scale linear gain slew */
#define SNDFX_PITCH_SMOOTH_TAU  0.060f                  /* 60 ms pitch smoothing time constant */

static float sndfx_clampf (float v, float lo, float hi)
{
    if (!(v == v))
        return lo;
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static int sndfx_clamp_rate (int sample_rate)
{
    if (sample_rate < 8000)
        return 22050;
    if (sample_rate > 192000)
        return 192000;
    return sample_rate;
}

static float sndfx_flush (float x)
{
    if (!(x == x) || x > 1.0e12f || x < -1.0e12f)
        return 0.0f;
    return (x > -SNDFX_DENORMAL_EPS && x < SNDFX_DENORMAL_EPS) ? 0.0f : x;
}

static int sndfx_round_i32 (float v)
{
    return (v >= 0.0f) ? (int)(v + 0.5f) : (int)(v - 0.5f);
}

/* Ablation 6c: True when the LPF is settled at unity gain and >= 99% of open-air cutoff
 * (no active occlusion/underwater muffling and no active cutoff/gain ramp), allowing
 * unobstructed positional channels to bypass the per-sample TPT-SVF completely. */
int SNDFX_LPFIsOpenBypass (const sndfx_lpf_t *lpf)
{
    float open_fc, g_open;

    if (!lpf || !lpf->active)
        return 1;
    if (lpf->g != lpf->g_target || lpf->gain != lpf->gain_target)
        return 0;
    if (lpf->gain < 0.999f)
        return 0;
    open_fc = SNDFX_OpenCutoffHz (lpf->sample_rate);
    g_open = tanf (SNDFX_PI * (open_fc * 0.99f) / (float)sndfx_clamp_rate (lpf->sample_rate));
    return (lpf->g >= g_open) ? 1 : 0;
}

static void sndfx_update_coeffs (sndfx_lpf_t *lpf)
{
    float g = lpf->g;
    float a1 = 1.0f / (1.0f + g * (g + SNDFX_BUTTERWORTH_K));

    lpf->a1 = a1;
    lpf->a2 = g * a1;
    lpf->a3 = g * lpf->a2;
}

static int sndfx_next_sample_idx (int idx, int length, int loopstart, int autosound)
{
    if (idx + 1 < length)
        return idx + 1;
    if (autosound)
        return 0;
    if (loopstart >= 0 && loopstart < length)
        return loopstart;
    return length - 1;
}

/* ============================================================================
 * 2-Pole Butterworth TPT SVF Low-Pass Filter
 * ============================================================================ */

void SNDFX_LPFReset (sndfx_lpf_t *lpf)
{
    if (!lpf)
        return;
    memset (lpf, 0, sizeof(*lpf));
}

float SNDFX_OpenCutoffHz (int sample_rate)
{
    int fs = sndfx_clamp_rate (sample_rate);
    float nyq_max = (float)fs * SNDFX_NYQUIST_FRAC_MAX;

    return nyq_max < SNDFX_OPEN_CUTOFF_MAX_HZ ? nyq_max : SNDFX_OPEN_CUTOFF_MAX_HZ;
}

void SNDFX_LPFSetTarget (sndfx_lpf_t *lpf, int sample_rate, float cutoff_hz, float gain, int snap)
{
    int fs;
    float max_fc, fc, g_target, g_rate;

    if (!lpf)
        return;

    fs = sndfx_clamp_rate (sample_rate);
    max_fc = (float)fs * SNDFX_NYQUIST_FRAC_MAX;
    fc = sndfx_clampf (cutoff_hz, SNDFX_MIN_CUTOFF_HZ, max_fc);
    gain = sndfx_clampf (gain, 0.0f, 1.0f);

    g_target = tanf (SNDFX_PI * fc / (float)fs);
    if (g_target < 1.0e-4f)
        g_target = 1.0e-4f;

    if (!lpf->active || lpf->sample_rate != fs || lpf->g <= 0.0f)
    {
        lpf->ic1eq = 0.0f;
        lpf->ic2eq = 0.0f;
        lpf->sample_rate = fs;
        g_rate = 1.0f / (SNDFX_G_RAMP_TAU_SEC * (float)fs);
        lpf->g_up_mul = expf (g_rate);
        lpf->g_down_mul = expf (-g_rate);
        lpf->gain_step = 1.0f / (SNDFX_GAIN_RAMP_SEC * (float)fs);
        lpf->g = g_target;
        lpf->g_target = g_target;
        lpf->gain = gain;
        lpf->gain_target = gain;
        sndfx_update_coeffs (lpf);
        lpf->active = 1;
        return;
    }

    lpf->g_target = g_target;
    lpf->gain_target = gain;
    if (snap)
    {
        lpf->g = g_target;
        lpf->gain = gain;
        sndfx_update_coeffs (lpf);
    }
}

float SNDFX_LPFProcessSample (sndfx_lpf_t *lpf, float in)
{
    float v3, v1, v2;

    if (!lpf || !lpf->active)
        return in;

    if (lpf->g != lpf->g_target)
    {
        if (lpf->g < lpf->g_target)
        {
            lpf->g *= lpf->g_up_mul;
            if (lpf->g >= lpf->g_target)
                lpf->g = lpf->g_target;
        }
        else
        {
            lpf->g *= lpf->g_down_mul;
            if (lpf->g <= lpf->g_target)
                lpf->g = lpf->g_target;
        }
        sndfx_update_coeffs (lpf);
    }

    if (lpf->gain != lpf->gain_target)
    {
        if (lpf->gain < lpf->gain_target)
        {
            lpf->gain += lpf->gain_step;
            if (lpf->gain >= lpf->gain_target)
                lpf->gain = lpf->gain_target;
        }
        else
        {
            lpf->gain -= lpf->gain_step;
            if (lpf->gain <= lpf->gain_target)
                lpf->gain = lpf->gain_target;
        }
    }

    if (!(in == in) || in > 1.0e12f || in < -1.0e12f)
        in = 0.0f;

    v3 = in - lpf->ic2eq;
    v1 = lpf->a1 * lpf->ic1eq + lpf->a2 * v3;
    v2 = lpf->ic2eq + lpf->a2 * lpf->ic1eq + lpf->a3 * v3;
    lpf->ic1eq = sndfx_flush (2.0f * v1 - lpf->ic1eq);
    lpf->ic2eq = sndfx_flush (2.0f * v2 - lpf->ic2eq);

    return sndfx_flush (v2 * lpf->gain);
}

void SNDFX_LPFProcessBlock (sndfx_lpf_t *lpf, float *samples, int count)
{
    int i;

    if (!lpf || !lpf->active || !samples || count <= 0)
        return;

    for (i = 0; i < count; i++)
        samples[i] = SNDFX_LPFProcessSample (lpf, samples[i]);
}

/* ============================================================================
 * Spatial Audio EQ: Air Absorption, Multi-Ray Occlusion, Underwater Muffling
 * ============================================================================ */

float SNDFX_AirAbsorptionCutoff (float distance, int sample_rate)
{
    float fc_open = SNDFX_OpenCutoffHz (sample_rate);
    float fc_far = SNDFX_AIR_FAR_CUTOFF_HZ;
    float t, s;

    if (fc_far >= fc_open)
        return fc_open;
    if (!(distance == distance) || distance <= SNDFX_AIR_NEAR_DIST)
        return fc_open;
    if (distance >= SNDFX_AIR_FAR_DIST)
        return fc_far;

    t = (distance - SNDFX_AIR_NEAR_DIST) / (SNDFX_AIR_FAR_DIST - SNDFX_AIR_NEAR_DIST);
    s = t * t * (3.0f - 2.0f * t); /* smoothstep */
    return fc_open * powf (fc_far / fc_open, s);
}

static float sndfx_compute_diffraction_probes (const float listener_org[3], const float source_org[3],
                                               float dx, float dy, float dz, float dist,
                                               sndfx_blocked_fn is_blocked, void *ctx)
{
    static const float probe_signs[4][2] = {
        {  1.0f,  0.0f },   /* lateral +right */
        { -1.0f,  0.0f },   /* lateral -right */
        {  0.0f,  1.0f },   /* vertical +up (over crates / low walls) */
        {  0.0f, -0.6f }    /* vertical -down (under balconies / arches) */
    };
    float inv_dist = 1.0f / dist;
    float dir[3], ref_up[3], right[3], up[3];
    float r_len, inv_r, scale;
    float s_probe[3], e_probe[3];
    int blocked_probes = 0;
    int i, k;

    dir[0] = dx * inv_dist;
    dir[1] = dy * inv_dist;
    dir[2] = dz * inv_dist;

    if (fabsf (dir[2]) < 0.95f)
    {
        ref_up[0] = 0.0f; ref_up[1] = 0.0f; ref_up[2] = 1.0f;
    }
    else
    {
        ref_up[0] = 1.0f; ref_up[1] = 0.0f; ref_up[2] = 0.0f;
    }

    /* right = normalize(dir x ref_up) */
    right[0] = dir[1] * ref_up[2] - dir[2] * ref_up[1];
    right[1] = dir[2] * ref_up[0] - dir[0] * ref_up[2];
    right[2] = dir[0] * ref_up[1] - dir[1] * ref_up[0];
    r_len = sqrtf (right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
    if (r_len < 1.0e-6f)
        return 1.0f;
    inv_r = 1.0f / r_len;
    right[0] *= inv_r; right[1] *= inv_r; right[2] *= inv_r;

    /* up = right x dir */
    up[0] = right[1] * dir[2] - right[2] * dir[1];
    up[1] = right[2] * dir[0] - right[0] * dir[2];
    up[2] = right[0] * dir[1] - right[1] * dir[0];

    /* Shrink spread proportionally at close range so probes stay tight */
    scale = dist < 96.0f ? (dist / 96.0f) : 1.0f;

    for (i = 0; i < 4; i++)
    {
        float sr = probe_signs[i][0];
        float su = probe_signs[i][1];
        float lis_off = 16.0f * scale;
        float src_off = 32.0f * scale;

        for (k = 0; k < 3; k++)
        {
            float basis = sr * right[k] + su * up[k];
            s_probe[k] = listener_org[k] + basis * lis_off;
            e_probe[k] = source_org[k] + basis * src_off;
        }
        if (is_blocked (s_probe, e_probe, ctx))
            blocked_probes++;
    }

    /* 5 total probes (center + 4 diffraction): [0.20, 0.40, 0.60, 0.80, 1.00] */
    return (1.0f + (float)blocked_probes) * 0.2f;
}

float SNDFX_ComputeOcclusion (const float listener_org[3], const float source_org[3],
                              sndfx_blocked_fn is_blocked, void *ctx)
{
    float dx, dy, dz, dist;

    if (!listener_org || !source_org || !is_blocked)
        return 0.0f;

    dx = source_org[0] - listener_org[0];
    dy = source_org[1] - listener_org[1];
    dz = source_org[2] - listener_org[2];
    dist = sqrtf (dx * dx + dy * dy + dz * dz);
    if (dist < 16.0f)
        return 0.0f;

    /* Fast path: clear direct line-of-sight means zero wall occlusion (1 trace) */
    if (!is_blocked (listener_org, source_org, ctx))
        return 0.0f;

    return sndfx_compute_diffraction_probes (listener_org, source_org, dx, dy, dz, dist, is_blocked, ctx);
}

float SNDFX_ComputeEntityOcclusion (const float listener_org[3], const float base_org[3],
                                    const float upper_org[3], sndfx_blocked_fn is_blocked, void *ctx)
{
    const float *primary;
    float dx, dy, dz, dist;

    if (!listener_org || !base_org || !is_blocked)
        return 0.0f;

    primary = upper_org ? upper_org : base_org;
    dx = primary[0] - listener_org[0];
    dy = primary[1] - listener_org[1];
    dz = primary[2] - listener_org[2];
    dist = sqrtf (dx * dx + dy * dy + dz * dz);
    if (dist < 16.0f)
        return 0.0f;

    /* Fast path 1: player's upper torso / weapon muzzle has clear direct LOS */
    if (!is_blocked (listener_org, primary, ctx))
        return 0.0f;

    /* Fast path 2: lower origin has clear LOS (e.g., visible underneath a truck / garage door) */
    if (upper_org && (fabsf (upper_org[0] - base_org[0]) > 0.5f
        || fabsf (upper_org[1] - base_org[1]) > 0.5f
        || fabsf (upper_org[2] - base_org[2]) > 0.5f))
    {
        float bdx = base_org[0] - listener_org[0];
        float bdy = base_org[1] - listener_org[1];
        float bdz = base_org[2] - listener_org[2];
        float bdist = sqrtf (bdx * bdx + bdy * bdy + bdz * bdz);
        if (bdist < 16.0f || !is_blocked (listener_org, base_org, ctx))
            return 0.0f;
    }

    return sndfx_compute_diffraction_probes (listener_org, primary, dx, dy, dz, dist, is_blocked, ctx);
}

int SNDFX_ShouldUseHmgSingleSfx (int is_crash, int hmg_sfx_enabled, int hmg_rank, int single_rank)
{
    /* In Crash, MZ_BARMACHINEGUN is the AK-47/Dragunov (single-shot rifle using crash/pak1.pak
       weapons/hmg/hmg.wav), never Kingpin's 3-round-burst HMG. Never hijack it with single.wav. */
    if (is_crash)
        return 0;
    if (!hmg_sfx_enabled)
        return 0;
    if (single_rank < 0)
        return 0;
    /* If an active mod overrides weapons/hmg/hmg.wav at a higher gamedir rank without shipping
       its own matching weapons/hmg/single.*, preserve the mod's custom hmg.wav instead of
       falling back to base main/sound/weapons/hmg/single.wav. */
    if (hmg_rank >= 0 && single_rank < hmg_rank)
        return 0;
    return 1;
}

int SNDFX_IsDopplerEligibleChannel (int is_autosound, int loopstart)
{
    /* Restrict Doppler pitch shifting to continuous/looping emitters (flying rockets, moving
       machinery/vehicles, ambient loops). Impulsive one-shot sounds (gunshots, reloads,
       footsteps, voices, bullet impacts) stay 1:1 unpitched without mid-tail warble. */
    return (is_autosound || loopstart >= 0) ? 1 : 0;
}

int SNDFX_ChaseTargetEnt (int is_pm_freeze, int is_no_prediction, int pm_time, int max_clients)
{
    if (!is_pm_freeze || !is_no_prediction || max_clients <= 0)
        return 0;
    if (pm_time < 1 || pm_time > max_clients)
        return 0;
    return pm_time;
}

void SNDFX_ComputeSpatialEQ (float distance, float occlusion,
                             int listener_underwater, int source_underwater,
                             int sample_rate, float *out_cutoff_hz, float *out_gain)
{
    float fc_air = SNDFX_AirAbsorptionCutoff (distance, sample_rate);
    float fc = fc_air;
    float gain = 1.0f;
    float occ = sndfx_clampf (occlusion, 0.0f, 1.0f);

    if (occ > 0.0f)
    {
        float dt = 0.0f;
        float ds, fc_wall, min_gain;

        if (distance == distance && distance > SNDFX_WALL_NEAR_DIST)
        {
            if (distance >= SNDFX_WALL_FAR_DIST)
                dt = 1.0f;
            else
                dt = (distance - SNDFX_WALL_NEAR_DIST) / (SNDFX_WALL_FAR_DIST - SNDFX_WALL_NEAR_DIST);
        }
        ds = dt * dt * (3.0f - 2.0f * dt); /* smoothstep 0 (close cover) -> 1 (far wall) */
        fc_wall = SNDFX_WALL_NEAR_CUTOFF_HZ * powf (SNDFX_WALL_CUTOFF_HZ / SNDFX_WALL_NEAR_CUTOFF_HZ, ds);
        min_gain = SNDFX_WALL_NEAR_MIN_GAIN + (SNDFX_WALL_MIN_GAIN - SNDFX_WALL_NEAR_MIN_GAIN) * ds;

        if (fc_wall < fc_air)
            fc = fc_air * powf (fc_wall / fc_air, occ);
        gain = 1.0f - (1.0f - min_gain) * occ;
    }

    if (listener_underwater || source_underwater)
    {
        float fc_water = SNDFX_WATER_CUTOFF_HZ * (1.0f - 0.18f * occ);
        if (fc_water < fc)
            fc = fc_water;
        gain *= SNDFX_WATER_GAIN;
    }

    if (out_cutoff_hz)
        *out_cutoff_hz = sndfx_clampf (fc, SNDFX_MIN_CUTOFF_HZ, SNDFX_OpenCutoffHz (sample_rate));
    if (out_gain)
        *out_gain = sndfx_clampf (gain, 0.1f, 1.0f);
}

/* ============================================================================
 * Doppler Pitch Shift & Velocity Safety
 * ============================================================================ */

static int sndfx_isfinite (float x)
{
    return (x == x) && ((x - x) == 0.0f);
}

void SNDFX_ClampVelocity (float vel[3], float max_speed)
{
    float spd2, max2, scale;

    if (!vel || max_speed <= 0.0f)
        return;
    /* E-12: reject both NaN and +-Inf before squaring/scaling so +-Inf * 0.0f can never produce NaN */
    if (!sndfx_isfinite (vel[0]) || !sndfx_isfinite (vel[1]) || !sndfx_isfinite (vel[2]))
    {
        vel[0] = vel[1] = vel[2] = 0.0f;
        return;
    }
    spd2 = vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2];
    if (!sndfx_isfinite (spd2))
    {
        float ax = fabsf (vel[0]), ay = fabsf (vel[1]), az = fabsf (vel[2]);
        float m = ax > ay ? (ax > az ? ax : az) : (ay > az ? ay : az);
        if (m <= 0.0f || !sndfx_isfinite (m))
        {
            vel[0] = vel[1] = vel[2] = 0.0f;
            return;
        }
        vel[0] /= m;
        vel[1] /= m;
        vel[2] /= m;
        spd2 = vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2];
        scale = (spd2 > 0.0f && sndfx_isfinite (spd2)) ? (max_speed / sqrtf (spd2)) : 0.0f;
        vel[0] *= scale;
        vel[1] *= scale;
        vel[2] *= scale;
        return;
    }
    max2 = max_speed * max_speed;
    if (spd2 > max2)
    {
        scale = max_speed / sqrtf (spd2);
        vel[0] *= scale;
        vel[1] *= scale;
        vel[2] *= scale;
    }
}

int SNDFX_SafeDeltaVelocity (const float prev_org[3], const float cur_org[3],
                             float dt_sec, float out_vel[3])
{
    float dx, dy, dz, d2;

    if (!out_vel)
        return 0;
    out_vel[0] = out_vel[1] = out_vel[2] = 0.0f;
    if (!prev_org || !cur_org || dt_sec < 1.0e-4f || !sndfx_isfinite (dt_sec))
        return 0;

    dx = cur_org[0] - prev_org[0];
    dy = cur_org[1] - prev_org[1];
    dz = cur_org[2] - prev_org[2];
    if (!sndfx_isfinite (dx) || !sndfx_isfinite (dy) || !sndfx_isfinite (dz))
        return 0;
    d2 = dx * dx + dy * dy + dz * dz;

    if (!sndfx_isfinite (d2) || d2 > SNDFX_TELEPORT_DIST * SNDFX_TELEPORT_DIST)
        return 0;

    out_vel[0] = dx / dt_sec;
    out_vel[1] = dy / dt_sec;
    out_vel[2] = dz / dt_sec;
    SNDFX_ClampVelocity (out_vel, SNDFX_DOPPLER_MAX_SPEED);
    return 1;
}

float SNDFX_ComputeDopplerPitch (const float listener_pos[3], const float listener_vel[3],
                                 const float source_pos[3], const float source_vel[3])
{
    float dx, dy, dz, dist, inv_dist;
    float ux, uy, uz;
    float vl, vs, num, den, pitch;

    if (!listener_pos || !source_pos)
        return 1.0f;

    dx = source_pos[0] - listener_pos[0];
    dy = source_pos[1] - listener_pos[1];
    dz = source_pos[2] - listener_pos[2];
    dist = sqrtf (dx * dx + dy * dy + dz * dz);
    if (!(dist == dist) || dist < 8.0f)
        return 1.0f;

    inv_dist = 1.0f / dist;
    ux = dx * inv_dist;
    uy = dy * inv_dist;
    uz = dz * inv_dist;

    vl = listener_vel ? (listener_vel[0] * ux + listener_vel[1] * uy + listener_vel[2] * uz) : 0.0f;
    vs = source_vel ? (source_vel[0] * ux + source_vel[1] * uy + source_vel[2] * uz) : 0.0f;
    if (!(vl == vl))
        vl = 0.0f;
    if (!(vs == vs))
        vs = 0.0f;

    vl *= SNDFX_DOPPLER_VEL_SCALE;
    vs *= SNDFX_DOPPLER_VEL_SCALE;

    num = SNDFX_SPEED_OF_SOUND + vl;
    den = SNDFX_SPEED_OF_SOUND + vs;
    if (num < SNDFX_SPEED_OF_SOUND * 0.25f)
        num = SNDFX_SPEED_OF_SOUND * 0.25f;
    if (den < SNDFX_SPEED_OF_SOUND * 0.25f)
        den = SNDFX_SPEED_OF_SOUND * 0.25f;

    pitch = num / den;
    return sndfx_clampf (pitch, SNDFX_DOPPLER_MIN_PITCH, SNDFX_DOPPLER_MAX_PITCH);
}

float SNDFX_SmoothPitch (float cur_pitch, float target_pitch, float dt_sec)
{
    float alpha;

    target_pitch = sndfx_clampf (target_pitch, SNDFX_DOPPLER_MIN_PITCH, SNDFX_DOPPLER_MAX_PITCH);
    if (!(cur_pitch == cur_pitch) || cur_pitch < 0.5f || cur_pitch > 2.0f)
        return target_pitch;
    if (dt_sec <= 0.0f)
        return cur_pitch;
    if (dt_sec > 0.25f)
        dt_sec = 0.25f;

    alpha = 1.0f - expf (-dt_sec / SNDFX_PITCH_SMOOTH_TAU);
    return sndfx_clampf (cur_pitch + (target_pitch - cur_pitch) * alpha,
                         SNDFX_DOPPLER_MIN_PITCH, SNDFX_DOPPLER_MAX_PITCH);
}

int SNDFX_PitchIsActive (float pitch)
{
    if (!(pitch == pitch) || pitch <= 0.0f)
        return 0;
    return fabsf (pitch - 1.0f) >= SNDFX_DOPPLER_DEADZONE ? 1 : 0;
}

/* ============================================================================
 * Fractional Resampling & Loop Timing
 * ============================================================================ */

uint64_t SNDFX_PitchToStep (float pitch)
{
    double p;

    if (!(pitch == pitch) || pitch < 0.01f)
        p = 1.0;
    else if (pitch > 8.0f)
        p = 8.0;
    else
        p = (double)pitch;

    return (uint64_t)(p * 4294967296.0 + 0.5);
}

int SNDFX_RemainingOutputSamples (uint64_t fpos, int length, uint64_t step)
{
    uint64_t end_fpos, rem, count;

    if (length <= 0 || step == 0)
        return 0;
    end_fpos = ((uint64_t)(unsigned int)length) << SNDFX_FRAC_BITS;
    if (fpos >= end_fpos)
        return 0;
    rem = end_fpos - fpos;
    count = (rem + step - 1ULL) / step;
    if (count > 0x7FFFFFFFULL)
        return 0x7FFFFFFF;
    return (int)count;
}

uint64_t SNDFX_WrapLoopPos (uint64_t fpos, int length, int loopstart, int autosound)
{
    uint64_t len_fp, loop_fp;
    int loop_len;

    if (length <= 0)
        return 0;
    len_fp = ((uint64_t)(unsigned int)length) << SNDFX_FRAC_BITS;
    if (fpos < len_fp)
        return fpos;

    if (autosound)
    {
        loop_fp = len_fp;
        return fpos % loop_fp;
    }

    if (loopstart >= 0 && loopstart < length)
    {
        loop_len = length - loopstart;
        loop_fp = ((uint64_t)(unsigned int)loop_len) << SNDFX_FRAC_BITS;
        return (((uint64_t)(unsigned int)loopstart) << SNDFX_FRAC_BITS)
             + ((fpos - len_fp) % loop_fp);
    }

    return len_fp;
}

float SNDFX_SampleLerp8 (const signed char *data, int length, int loopstart, int autosound, uint64_t fpos)
{
    int idx, idx1;
    float s0, s1, frac;

    if (!data || length <= 0)
        return 0.0f;

    idx = (int)(fpos >> SNDFX_FRAC_BITS);
    if (idx < 0)
        idx = 0;
    else if (idx >= length)
        idx = length - 1;

    idx1 = sndfx_next_sample_idx (idx, length, loopstart, autosound);
    frac = (float)(fpos & SNDFX_FRAC_MASK) * SNDFX_FRAC_INV;
    s0 = (float)data[idx] * 256.0f;
    s1 = (float)data[idx1] * 256.0f;
    return s0 + (s1 - s0) * frac;
}

float SNDFX_SampleLerp16 (const short *data, int length, int loopstart, int autosound, uint64_t fpos)
{
    int idx, idx1;
    float s0, s1, frac;

    if (!data || length <= 0)
        return 0.0f;

    idx = (int)(fpos >> SNDFX_FRAC_BITS);
    if (idx < 0)
        idx = 0;
    else if (idx >= length)
        idx = length - 1;

    idx1 = sndfx_next_sample_idx (idx, length, loopstart, autosound);
    frac = (float)(fpos & SNDFX_FRAC_MASK) * SNDFX_FRAC_INV;
    s0 = (float)data[idx];
    s1 = (float)data[idx1];
    return s0 + (s1 - s0) * frac;
}

float SNDFX_SampleLerpStereo16Mono (const short *data, int length, int loopstart, int autosound, uint64_t fpos)
{
    int idx, idx1;
    float s0, s1, frac;

    if (!data || length <= 0)
        return 0.0f;

    idx = (int)(fpos >> SNDFX_FRAC_BITS);
    if (idx < 0)
        idx = 0;
    else if (idx >= length)
        idx = length - 1;

    idx1 = sndfx_next_sample_idx (idx, length, loopstart, autosound);
    frac = (float)(fpos & SNDFX_FRAC_MASK) * SNDFX_FRAC_INV;
    s0 = (float)((data[idx * 2] + data[idx * 2 + 1]) >> 1);
    s1 = (float)((data[idx1 * 2] + data[idx1 * 2 + 1]) >> 1);
    return s0 + (s1 - s0) * frac;
}

/* ============================================================================
 * Channel-Block Mixing Helpers
 * ============================================================================ */

void SNDFX_MixChannel8 (const signed char *data, int length, int loopstart, int autosound,
                        int *io_pos, uint64_t *io_fpos, int use_doppler, uint64_t step,
                        sndfx_lpf_t *lpf, int use_eq,
                        int leftvol, int rightvol, int snd_vol,
                        int *paint_lr, int count)
{
    int i, pos, eq_active;
    uint64_t fpos;
    float lscale, rscale;

    if (!data || !paint_lr || length <= 0 || count <= 0)
        return;
    if (leftvol > 255)
        leftvol = 255;
    if (rightvol > 255)
        rightvol = 255;

    pos = io_pos ? *io_pos : 0;
    fpos = io_fpos ? *io_fpos : (((uint64_t)(unsigned int)(pos > 0 ? pos : 0)) << SNDFX_FRAC_BITS);
    eq_active = (use_eq && lpf && lpf->active && !SNDFX_LPFIsOpenBypass (lpf)) ? 1 : 0;

    if (!use_doppler && !eq_active)
    {
        /* Exact integer 1:1 bypass matching 8-bit scaletable precision */
        int lv = (leftvol >> 3) * 8 * snd_vol;
        int rv = (rightvol >> 3) * 8 * snd_vol;
        for (i = 0; i < count; i++)
        {
            int idx = pos + i;
            int s;
            if (idx >= length)
                idx = length - 1;
            s = (int)data[idx];
            paint_lr[i * 2]     += s * lv;
            paint_lr[i * 2 + 1] += s * rv;
        }
        if (io_pos)
            *io_pos = pos + count;
        return;
    }

    lscale = (float)(leftvol * snd_vol) * (1.0f / 256.0f);
    rscale = (float)(rightvol * snd_vol) * (1.0f / 256.0f);

    if (use_doppler)
    {
        for (i = 0; i < count; i++)
        {
            float s = SNDFX_SampleLerp8 (data, length, loopstart, autosound, fpos);
            fpos += step;
            if (eq_active)
                s = SNDFX_LPFProcessSample (lpf, s);
            paint_lr[i * 2]     += sndfx_round_i32 (s * lscale);
            paint_lr[i * 2 + 1] += sndfx_round_i32 (s * rscale);
        }
        if (io_fpos)
            *io_fpos = fpos;
        if (io_pos)
            *io_pos = (int)(fpos >> SNDFX_FRAC_BITS);
    }
    else
    {
        for (i = 0; i < count; i++)
        {
            int idx = pos + i;
            float s;
            if (idx >= length)
                idx = length - 1;
            s = (float)data[idx] * 256.0f;
            s = SNDFX_LPFProcessSample (lpf, s);
            paint_lr[i * 2]     += sndfx_round_i32 (s * lscale);
            paint_lr[i * 2 + 1] += sndfx_round_i32 (s * rscale);
        }
        if (io_pos)
            *io_pos = pos + count;
    }
}

void SNDFX_MixChannel16 (const short *data, int length, int loopstart, int autosound,
                         int *io_pos, uint64_t *io_fpos, int use_doppler, uint64_t step,
                         sndfx_lpf_t *lpf, int use_eq,
                         int leftvol, int rightvol, int snd_vol,
                         int *paint_lr, int count)
{
    int i, pos, eq_active;
    uint64_t fpos;
    float lscale, rscale;

    if (!data || !paint_lr || length <= 0 || count <= 0)
        return;

    pos = io_pos ? *io_pos : 0;
    fpos = io_fpos ? *io_fpos : (((uint64_t)(unsigned int)(pos > 0 ? pos : 0)) << SNDFX_FRAC_BITS);
    eq_active = (use_eq && lpf && lpf->active && !SNDFX_LPFIsOpenBypass (lpf)) ? 1 : 0;

    if (!use_doppler && !eq_active)
    {
        /* Exact stock S_PaintChannelFrom16 integer arithmetic */
        int lv = leftvol * snd_vol;
        int rv = rightvol * snd_vol;
        for (i = 0; i < count; i++)
        {
            int idx = pos + i;
            int s;
            if (idx >= length)
                idx = length - 1;
            s = (int)data[idx];
            paint_lr[i * 2]     += (s * lv) >> 8;
            paint_lr[i * 2 + 1] += (s * rv) >> 8;
        }
        if (io_pos)
            *io_pos = pos + count;
        return;
    }

    lscale = (float)(leftvol * snd_vol) * (1.0f / 256.0f);
    rscale = (float)(rightvol * snd_vol) * (1.0f / 256.0f);

    if (use_doppler)
    {
        for (i = 0; i < count; i++)
        {
            float s = SNDFX_SampleLerp16 (data, length, loopstart, autosound, fpos);
            fpos += step;
            if (eq_active)
                s = SNDFX_LPFProcessSample (lpf, s);
            paint_lr[i * 2]     += sndfx_round_i32 (s * lscale);
            paint_lr[i * 2 + 1] += sndfx_round_i32 (s * rscale);
        }
        if (io_fpos)
            *io_fpos = fpos;
        if (io_pos)
            *io_pos = (int)(fpos >> SNDFX_FRAC_BITS);
    }
    else
    {
        for (i = 0; i < count; i++)
        {
            int idx = pos + i;
            float s;
            if (idx >= length)
                idx = length - 1;
            s = (float)data[idx];
            s = SNDFX_LPFProcessSample (lpf, s);
            paint_lr[i * 2]     += sndfx_round_i32 (s * lscale);
            paint_lr[i * 2 + 1] += sndfx_round_i32 (s * rscale);
        }
        if (io_pos)
            *io_pos = pos + count;
    }
}

void SNDFX_MixChannelStereo16Mono (const short *data, int length, int loopstart, int autosound,
                                   int *io_pos, uint64_t *io_fpos, int use_doppler, uint64_t step,
                                   sndfx_lpf_t *lpf, int use_eq,
                                   int leftvol, int rightvol, int snd_vol,
                                   int *paint_lr, int count)
{
    int i, pos, eq_active;
    uint64_t fpos;
    float lscale, rscale;

    if (!data || !paint_lr || length <= 0 || count <= 0)
        return;

    pos = io_pos ? *io_pos : 0;
    fpos = io_fpos ? *io_fpos : (((uint64_t)(unsigned int)(pos > 0 ? pos : 0)) << SNDFX_FRAC_BITS);
    eq_active = (use_eq && lpf && lpf->active && !SNDFX_LPFIsOpenBypass (lpf)) ? 1 : 0;

    if (!use_doppler && !eq_active)
    {
        /* Exact stock S_PaintChannelFromStereo16 positional mono-downmix arithmetic */
        int lv = leftvol * snd_vol;
        int rv = rightvol * snd_vol;
        for (i = 0; i < count; i++)
        {
            int idx = pos + i;
            int s;
            if (idx >= length)
                idx = length - 1;
            s = (data[idx * 2] + data[idx * 2 + 1]) >> 1;
            paint_lr[i * 2]     += (s * lv) >> 8;
            paint_lr[i * 2 + 1] += (s * rv) >> 8;
        }
        if (io_pos)
            *io_pos = pos + count;
        return;
    }

    lscale = (float)(leftvol * snd_vol) * (1.0f / 256.0f);
    rscale = (float)(rightvol * snd_vol) * (1.0f / 256.0f);

    if (use_doppler)
    {
        for (i = 0; i < count; i++)
        {
            float s = SNDFX_SampleLerpStereo16Mono (data, length, loopstart, autosound, fpos);
            fpos += step;
            if (eq_active)
                s = SNDFX_LPFProcessSample (lpf, s);
            paint_lr[i * 2]     += sndfx_round_i32 (s * lscale);
            paint_lr[i * 2 + 1] += sndfx_round_i32 (s * rscale);
        }
        if (io_fpos)
            *io_fpos = fpos;
        if (io_pos)
            *io_pos = (int)(fpos >> SNDFX_FRAC_BITS);
    }
    else
    {
        for (i = 0; i < count; i++)
        {
            int idx = pos + i;
            float s;
            if (idx >= length)
                idx = length - 1;
            s = (float)((data[idx * 2] + data[idx * 2 + 1]) >> 1);
            s = SNDFX_LPFProcessSample (lpf, s);
            paint_lr[i * 2]     += sndfx_round_i32 (s * lscale);
            paint_lr[i * 2 + 1] += sndfx_round_i32 (s * rscale);
        }
        if (io_pos)
            *io_pos = pos + count;
    }
}

/* ============================================================================
 * Jump Sound Timing (s_jump_timing): Onset Detection & Local Echo Dedup
 * ============================================================================ */

static int sndfx_tolower_ascii (int c)
{
    if (c >= 'A' && c <= 'Z')
        return c + ('a' - 'A');
    return c;
}

static int sndfx_strncaseeq (const char *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++)
    {
        if (!a[i] || !b[i])
            return 0;
        if (sndfx_tolower_ascii ((unsigned char)a[i]) != sndfx_tolower_ascii ((unsigned char)b[i]))
            return 0;
    }
    return 1;
}

/* Match player jump sounds only: "*jump*" or "*actors/player/<dir>/jump*"
 * (never map jumppads like q3/jumppad.wav or music like dmg/jump_icp.wav). */
int SNDFX_IsPlayerJumpSound (const char *name)
{
    const char *p, *base, *slash;
    int has_player_dir = 0;

    if (!name || !name[0])
        return 0;

    if (name[0] == '*')
    {
        /* Sexed sound tag from server configstring: "*jump1.wav", "*jump2.wav", "*jump3.wav", "*jump.wav" */
        if (!sndfx_strncaseeq (name + 1, "jump", 4))
            return 0;
        p = name + 5;
        return (*p == '.' || (*p >= '0' && *p <= '9') || *p == '\0') ? 1 : 0;
    }

    /* Strip optional leading "sound/" or "#" */
    p = name;
    if (*p == '#')
        p++;
    if (sndfx_strncaseeq (p, "sound/", 6) || sndfx_strncaseeq (p, "sound\\", 6))
        p += 6;

    /* Must live under actors/player/ (handles male, female, and custom s_models folders) */
    for (slash = p; *slash; slash++)
    {
        if ((slash == p || slash[-1] == '/' || slash[-1] == '\\') &&
            (sndfx_strncaseeq (slash, "actors/player/", 14) ||
             sndfx_strncaseeq (slash, "actors\\player\\", 14)))
        {
            has_player_dir = 1;
            break;
        }
    }
    if (!has_player_dir)
        return 0;

    base = p;
    for (slash = p; *slash; slash++)
    {
        if (*slash == '/' || *slash == '\\')
            base = slash + 1;
    }

    if (!sndfx_strncaseeq (base, "jump", 4))
        return 0;
    p = base + 4;
    return (*p == '.' || (*p >= '0' && *p <= '9') || *p == '\0') ? 1 : 0;
}

static int sndfx_read_mono_sample (const void *data, int idx, int width, int stereo)
{
    if (stereo)
    {
        const short *s16 = (const short *)data;
        return ((int)s16[idx * 2] + (int)s16[idx * 2 + 1]) >> 1;
    }
    if (width == 1)
    {
        const signed char *s8 = (const signed char *)data;
        return ((int)s8[idx]) * 256;
    }
    return (int)((const short *)data)[idx];
}

/* Locate the audible grunt attack in a decoded player jump sound, backing off by
 * a 20 ms natural-attack pre-roll and snapping to the nearest zero crossing so
 * playback starts immediately on takeoff without clicking or mutating cached PCM. */
int SNDFX_FindJumpOnsetSample (const void *data, int length, int width, int stereo, int sample_rate)
{
    int i, peak = 0;
    int win_len, max_scan, preroll, min_trim, onset = -1;
    int start_pos, zc_win, best_pos, best_abs;
    double rms_thresh;

    if (!data || length <= 0 || sample_rate <= 0)
        return 0;
    if (width != 1 && width != 2)
        return 0;

    for (i = 0; i < length; i++)
    {
        int v = sndfx_read_mono_sample (data, i, width, stereo);
        int av = v < 0 ? -v : v;
        if (av > peak)
            peak = av;
    }
    /* Ignore silent / near-silent clips (noise floor only) */
    if (peak < 512)
        return 0;

    win_len = (sample_rate * 4) / 1000;     /* 4 ms RMS window */
    if (win_len < 16)
        win_len = 16;
    if (win_len > length)
        return 0;

    max_scan = (sample_rate * 350) / 1000;  /* never trim more than 350 ms */
    if (max_scan > length / 2)
        max_scan = length / 2;              /* never trim more than half the clip */
    if (max_scan <= win_len)
        return 0;

    rms_thresh = (double)peak * 0.08;       /* 8% of peak RMS cleanly skips low wind-up rumble */

    for (i = 0; i + win_len <= max_scan; i += win_len / 2)
    {
        double sum_sq = 0.0;
        double rms;
        int k;

        for (k = 0; k < win_len; k++)
        {
            double s = (double)sndfx_read_mono_sample (data, i + k, width, stereo);
            sum_sq += s * s;
        }
        rms = sqrt (sum_sq / (double)win_len);
        if (rms >= rms_thresh)
        {
            onset = i;
            break;
        }
    }

    if (onset <= 0)
        return 0;

    preroll = (sample_rate * 20) / 1000;    /* keep 20 ms of natural breath attack */
    start_pos = onset - preroll;
    min_trim = (sample_rate * 8) / 1000;    /* don't bother trimming < 8 ms */
    if (start_pos < min_trim)
        return 0;

    /* Walk backward up to 2 ms to the nearest zero crossing (or quietest sample) for click-free start */
    zc_win = (sample_rate * 2) / 1000;
    if (zc_win < 8)
        zc_win = 8;
    if (zc_win > start_pos)
        zc_win = start_pos;

    best_pos = start_pos;
    best_abs = sndfx_read_mono_sample (data, start_pos, width, stereo);
    if (best_abs < 0)
        best_abs = -best_abs;

    for (i = start_pos; i > start_pos - zc_win; i--)
    {
        int s_cur = sndfx_read_mono_sample (data, i, width, stereo);
        int s_prev = sndfx_read_mono_sample (data, i - 1, width, stereo);
        int acur = s_cur < 0 ? -s_cur : s_cur;

        if ((s_cur >= 0 && s_prev <= 0) || (s_cur <= 0 && s_prev >= 0))
            return i;
        if (acur < best_abs)
        {
            best_abs = acur;
            best_pos = i;
        }
    }

    return best_pos;
}

void SNDFX_JumpDedupReset (sndfx_jump_dedup_t *d)
{
    if (!d)
        return;
    memset (d, 0, sizeof(*d));
}

void SNDFX_JumpDedupRecord (sndfx_jump_dedup_t *d, int now_ms)
{
    int i;

    if (!d)
        return;
    if (d->count >= SNDFX_JUMP_DEDUP_CAP)
    {
        for (i = 1; i < SNDFX_JUMP_DEDUP_CAP; i++)
            d->times_ms[i - 1] = d->times_ms[i];
        d->times_ms[SNDFX_JUMP_DEDUP_CAP - 1] = now_ms;
        d->count = SNDFX_JUMP_DEDUP_CAP;
        return;
    }
    d->times_ms[d->count++] = now_ms;
}

int SNDFX_JumpDedupConsume (sndfx_jump_dedup_t *d, int now_ms, int window_ms)
{
    int i, j;

    if (!d || d->count <= 0)
        return 0;
    if (window_ms <= 0)
        window_ms = SNDFX_JUMP_DEDUP_WINDOW_MS;

    /* Drop expired or clock-reset entries from the front, then consume the oldest live match */
    while (d->count > 0)
    {
        int age = now_ms - d->times_ms[0];
        if (age < 0 || age > window_ms)
        {
            for (i = 1; i < d->count; i++)
                d->times_ms[i - 1] = d->times_ms[i];
            d->count--;
            continue;
        }
        /* Match found: pop front entry */
        for (j = 1; j < d->count; j++)
            d->times_ms[j - 1] = d->times_ms[j];
        d->count--;
        return 1;
    }
    return 0;
}
