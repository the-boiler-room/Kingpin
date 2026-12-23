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
 * snd_fxcore.h: Pure DSP & spatial-acoustics core for KPX optional audio features:
 *   1. Spatial Audio EQ (distance air-absorption + multi-ray wall diffraction + underwater LPF)
 *   2. Doppler Pitch Shift (velocity-based pitch calculation + 32.32 fractional resampler)
 *
 * Standalone C: no engine/renderer/OS headers; shared by kingpin.exe and tools/validate/sndfx_test.c.
 */
#ifndef SND_FXCORE_H
#define SND_FXCORE_H

#include <stdint.h>

/* Denormal flush threshold (matches RV_SILENT in snd_reverb.c) */
#define SNDFX_DENORMAL_EPS          1.0e-15f

/* Teleport / discontinuity threshold in world units (matches RV_JUMP in snd_reverb.c) */
#define SNDFX_TELEPORT_DIST         256.0f

/* Distance air-absorption parameters (Quake / Kingpin world units) */
#define SNDFX_AIR_NEAR_DIST         350.0f
#define SNDFX_AIR_FAR_DIST          2400.0f
#define SNDFX_AIR_FAR_CUTOFF_HZ     3600.0f
#define SNDFX_OPEN_CUTOFF_MAX_HZ    18000.0f
#define SNDFX_MIN_CUTOFF_HZ         80.0f
#define SNDFX_NYQUIST_FRAC_MAX      0.46f

/* Wall / underwater occlusion targets (distance-scaled so close cover stays punchy & clear) */
#define SNDFX_WALL_NEAR_DIST        160.0f      /* close firefight cover distance */
#define SNDFX_WALL_FAR_DIST         750.0f      /* full room-away occlusion distance */
#define SNDFX_WALL_NEAR_CUTOFF_HZ   3600.0f     /* subtle behind-cover cue at close range (no underwater murk) */
#define SNDFX_WALL_CUTOFF_HZ        1850.0f     /* full solid-wall LPF at mid/far range */
#define SNDFX_WALL_NEAR_MIN_GAIN    0.93f       /* minimal loudness drop behind close cover (~-0.6 dB) */
#define SNDFX_WALL_MIN_GAIN         0.86f       /* gentle attenuation at full far-wall occlusion (~-1.3 dB) */
#define SNDFX_WATER_CUTOFF_HZ       650.0f      /* underwater LPF (clearly distinct from wall occlusion) */
#define SNDFX_WATER_GAIN            0.90f

/* Per-channel occlusion trace throttle interval (ms) */
#define SNDFX_TRACE_INTERVAL_MS     64

/* Doppler pitch shift parameters */
#define SNDFX_SPEED_OF_SOUND        11200.0f    /* Quake/Kingpin units/sec (~343 m/s @ ~33 u/m) */
#define SNDFX_DOPPLER_VEL_SCALE     0.75f       /* subtle scaling so rockets & players sound natural */
#define SNDFX_DOPPLER_MIN_PITCH     0.85f
#define SNDFX_DOPPLER_MAX_PITCH     1.18f
#define SNDFX_DOPPLER_DEADZONE      0.002f      /* |pitch - 1.0| < 0.002 -> exact 1:1 integer fast path */
#define SNDFX_DOPPLER_MAX_SPEED     2500.0f

/* 32.32 fixed-point cursor precision (matches snd_setplay.c) */
#define SNDFX_FRAC_BITS             32
#define SNDFX_FRAC_ONE              ((uint64_t)1ULL << 32)
#define SNDFX_FRAC_MASK             0xFFFFFFFFULL
#define SNDFX_FRAC_INV              (1.0f / 4294967296.0f)

/* Per-channel 2-pole Butterworth TPT State-Variable low-pass filter with click-free parameter ramping */
typedef struct sndfx_lpf_s
{
    float   ic1eq;          /* TPT SVF integrator 1 state */
    float   ic2eq;          /* TPT SVF integrator 2 state */
    float   g;              /* current tan(pi * fc / fs) */
    float   g_target;       /* target tan(pi * fc / fs) */
    float   a1;             /* cached 1 / (1 + g * (g + sqrt(2))) */
    float   a2;             /* cached g * a1 */
    float   a3;             /* cached g * a2 */
    float   gain;           /* current linear gain [0..1] */
    float   gain_target;    /* target linear gain [0..1] */
    float   g_up_mul;       /* per-sample upward multiplicative step for g */
    float   g_down_mul;     /* per-sample downward multiplicative step for g */
    float   gain_step;      /* per-sample linear ramp step for gain */
    int     sample_rate;    /* configured sample rate (Hz) */
    int     active;         /* 1 once initialized */
} sndfx_lpf_t;

/* Callback for multi-ray occlusion: returns non-zero if [start -> end] hits solid geometry */
typedef int (*sndfx_blocked_fn)(const float start[3], const float end[3], void *ctx);

/* Filter lifecycle & DSP */
void     SNDFX_LPFReset (sndfx_lpf_t *lpf);
void     SNDFX_LPFSetTarget (sndfx_lpf_t *lpf, int sample_rate, float cutoff_hz, float gain, int snap);
float    SNDFX_LPFProcessSample (sndfx_lpf_t *lpf, float in);
void     SNDFX_LPFProcessBlock (sndfx_lpf_t *lpf, float *samples, int count);

/* Spatial EQ acoustics (air absorption + multi-ray diffraction + underwater) */
float    SNDFX_OpenCutoffHz (int sample_rate);
float    SNDFX_AirAbsorptionCutoff (float distance, int sample_rate);
float    SNDFX_ComputeOcclusion (const float listener_org[3], const float source_org[3],
                                 sndfx_blocked_fn is_blocked, void *ctx);
float    SNDFX_ComputeEntityOcclusion (const float listener_org[3], const float base_org[3],
                                       const float upper_org[3], sndfx_blocked_fn is_blocked, void *ctx);
void     SNDFX_ComputeSpatialEQ (float distance, float occlusion,
                                 int listener_underwater, int source_underwater,
                                 int sample_rate, float *out_cutoff_hz, float *out_gain);

/* Channel & weapon-SFX policy helpers */
int      SNDFX_ShouldUseHmgSingleSfx (int is_crash, int hmg_sfx_enabled, int hmg_rank, int single_rank);
int      SNDFX_IsDopplerEligibleChannel (int is_autosound, int loopstart);
int      SNDFX_ChaseTargetEnt (int is_pm_freeze, int is_no_prediction, int pm_time, int max_clients);

/* Jump sound timing (s_jump_timing): leading-silence onset detection & local/server echo deduplication */
#define SNDFX_JUMP_DEDUP_CAP        4
#define SNDFX_JUMP_DEDUP_WINDOW_MS  550

typedef struct sndfx_jump_dedup_s
{
    int     times_ms[SNDFX_JUMP_DEDUP_CAP];
    int     count;
} sndfx_jump_dedup_t;

int      SNDFX_IsPlayerJumpSound (const char *name);
int      SNDFX_FindJumpOnsetSample (const void *data, int length, int width, int stereo, int sample_rate);
void     SNDFX_JumpDedupReset (sndfx_jump_dedup_t *d);
void     SNDFX_JumpDedupRecord (sndfx_jump_dedup_t *d, int now_ms);
int      SNDFX_JumpDedupConsume (sndfx_jump_dedup_t *d, int now_ms, int window_ms);

/* Doppler math & velocity guards */
float    SNDFX_ComputeDopplerPitch (const float listener_pos[3], const float listener_vel[3],
                                    const float source_pos[3], const float source_vel[3]);
float    SNDFX_SmoothPitch (float cur_pitch, float target_pitch, float dt_sec);
int      SNDFX_PitchIsActive (float pitch);
int      SNDFX_SafeDeltaVelocity (const float prev_org[3], const float cur_org[3],
                                  float dt_sec, float out_vel[3]);
void     SNDFX_ClampVelocity (float vel[3], float max_speed);

/* Fractional resampling cursor & loop timing */
uint64_t SNDFX_PitchToStep (float pitch);
int      SNDFX_RemainingOutputSamples (uint64_t fpos, int length, uint64_t step);
uint64_t SNDFX_WrapLoopPos (uint64_t fpos, int length, int loopstart, int autosound);

/* Linearly interpolated single-sample reads (16-bit full-scale float output, safe bounds & loop-seam) */
float    SNDFX_SampleLerp8 (const signed char *data, int length, int loopstart, int autosound, uint64_t fpos);
float    SNDFX_SampleLerp16 (const short *data, int length, int loopstart, int autosound, uint64_t fpos);
float    SNDFX_SampleLerpStereo16Mono (const short *data, int length, int loopstart, int autosound, uint64_t fpos);

/* Channel paint helpers (shared between snd_mix.c and offline sndfx_test.c) */
void     SNDFX_MixChannel8 (const signed char *data, int length, int loopstart, int autosound,
                            int *io_pos, uint64_t *io_fpos, int use_doppler, uint64_t step,
                            sndfx_lpf_t *lpf, int use_eq,
                            int leftvol, int rightvol, int snd_vol,
                            int *paint_lr, int count);
void     SNDFX_MixChannel16 (const short *data, int length, int loopstart, int autosound,
                             int *io_pos, uint64_t *io_fpos, int use_doppler, uint64_t step,
                             sndfx_lpf_t *lpf, int use_eq,
                             int leftvol, int rightvol, int snd_vol,
                             int *paint_lr, int count);
void     SNDFX_MixChannelStereo16Mono (const short *data, int length, int loopstart, int autosound,
                                       int *io_pos, uint64_t *io_fpos, int use_doppler, uint64_t step,
                                       sndfx_lpf_t *lpf, int use_eq,
                                       int leftvol, int rightvol, int snd_vol,
                                       int *paint_lr, int count);

#endif /* SND_FXCORE_H */
