/*
 * sndfx_test.c: Offline unit tests for KPX Spatial Audio EQ (distance air-absorption,
 * multi-ray wall diffraction occlusion, underwater LPF) and Doppler pitch shift
 * (src/engine/client/snd_fxcore.{h,c}).
 *
 * Build & run:
 *   build-opt.cmd sndfxtest
 *   build-opt\sndfxtest\sndfx_test.exe
 */
#include "snd_fxcore.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PI 3.14159265358979323846

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fprintf(stderr, "\n"); \
    } \
} while (0)

/* Measure steady-state RMS gain of the LPF for a pure sine wave at freq_hz */
static float measure_sine_gain (int sample_rate, float cutoff_hz, float gain, float freq_hz)
{
    sndfx_lpf_t lpf;
    int warmup = sample_rate / 4;
    int measure = sample_rate / 2;
    double in_sq = 0.0, out_sq = 0.0;
    int i;

    SNDFX_LPFReset(&lpf);
    SNDFX_LPFSetTarget(&lpf, sample_rate, cutoff_hz, gain, 1);

    for (i = 0; i < warmup + measure; i++)
    {
        float x = (float)sin(2.0 * TEST_PI * (double)freq_hz * (double)i / (double)sample_rate);
        float y = SNDFX_LPFProcessSample(&lpf, x);

        if (!(y == y) || y > 10.0f || y < -10.0f)
            return -1.0f; /* NaN or blowup */

        if (i >= warmup)
        {
            in_sq += (double)x * (double)x;
            out_sq += (double)y * (double)y;
        }
    }
    if (in_sq <= 0.0)
        return 0.0f;
    return (float)sqrt(out_sq / in_sq);
}

static void test_lpf_frequency_response_all_rates (void)
{
    static const int rates[4] = { 11025, 22050, 44100, 48000 };
    int r;

    for (r = 0; r < 4; r++)
    {
        int fs = rates[r];
        float hi_freq = (fs <= 11025) ? 3400.0f : 4000.0f;
        float g_wall_lo, g_wall_fc, g_wall_hi;
        float g_water_lo, g_water_hi;
        float g_open_lo, g_open_hi;

        /* Wall occlusion (~1850 Hz far-wall floor, unity filter gain to verify pure Butterworth curve) */
        g_wall_lo = measure_sine_gain(fs, SNDFX_WALL_CUTOFF_HZ, 1.0f, 150.0f);
        g_wall_fc = measure_sine_gain(fs, SNDFX_WALL_CUTOFF_HZ, 1.0f, SNDFX_WALL_CUTOFF_HZ);
        g_wall_hi = measure_sine_gain(fs, SNDFX_WALL_CUTOFF_HZ, 1.0f, hi_freq);

        CHECK(g_wall_lo > 0.96f && g_wall_lo <= 1.01f,
              "fs=%d wall LPF low sine passes near unity (got %.4f)", fs, g_wall_lo);
        CHECK(g_wall_fc > 0.67f && g_wall_fc < 0.74f,
              "fs=%d wall LPF -3 dB at fc=%.0f Hz (got %.4f)", fs, SNDFX_WALL_CUTOFF_HZ, g_wall_fc);
        CHECK(g_wall_hi >= 0.10f && g_wall_hi < 0.25f,
              "fs=%d wall LPF softens %.0f Hz without underwater murk (got %.4f)", fs, hi_freq, g_wall_hi);

        /* Underwater (~650 Hz, unity gain) */
        g_water_lo = measure_sine_gain(fs, SNDFX_WATER_CUTOFF_HZ, 1.0f, 120.0f);
        g_water_hi = measure_sine_gain(fs, SNDFX_WATER_CUTOFF_HZ, 1.0f, hi_freq);
        CHECK(g_water_lo > 0.94f && g_water_lo <= 1.01f,
              "fs=%d underwater LPF low sine passes cleanly (got %.4f)", fs, g_water_lo);
        CHECK(g_water_hi >= 0.0f && g_water_hi < 0.05f,
              "fs=%d underwater LPF strongly attenuates %.0f Hz (got %.4f)", fs, hi_freq, g_water_hi);
        CHECK(g_water_hi < g_wall_hi,
              "fs=%d underwater LPF darker than wall LPF (%.4f < %.4f)", fs, g_water_hi, g_wall_hi);

        /* Open-air ceiling passes both low and mid-high frequencies cleanly */
        g_open_lo = measure_sine_gain(fs, SNDFX_OpenCutoffHz(fs), 1.0f, 200.0f);
        g_open_hi = measure_sine_gain(fs, SNDFX_OpenCutoffHz(fs), 1.0f, (fs <= 11025) ? 2500.0f : 4000.0f);
        CHECK(g_open_lo > 0.99f && g_open_lo <= 1.01f,
              "fs=%d open LPF low sine unity (got %.4f)", fs, g_open_lo);
        CHECK(g_open_hi > 0.93f && g_open_hi <= 1.01f,
              "fs=%d open LPF high sine near unity (got %.4f)", fs, g_open_hi);
    }
}

static void test_lpf_denormals_nan_and_reset (void)
{
    sndfx_lpf_t lpf;
    float nan_val;
    int i;

    SNDFX_LPFReset(&lpf);
    SNDFX_LPFSetTarget(&lpf, 44100, 850.0f, 0.72f, 1);

    /* Impulse followed by silence should decay strictly to exact 0.0f (no denormals) */
    (void)SNDFX_LPFProcessSample(&lpf, 32767.0f);
    for (i = 0; i < 44100; i++)
    {
        float y = SNDFX_LPFProcessSample(&lpf, 0.0f);
        CHECK(y == y && fabs((double)y) < 1.0e6, "no NaN/Inf during decay");
    }
    CHECK(lpf.ic1eq == 0.0f && lpf.ic2eq == 0.0f,
          "filter states flushed cleanly to exact 0 (ic1=%.3e ic2=%.3e)", lpf.ic1eq, lpf.ic2eq);

    /* Feed NaN & huge value -> must not poison filter state */
    nan_val = (float)sqrt(-1.0);
    (void)SNDFX_LPFProcessSample(&lpf, nan_val);
    (void)SNDFX_LPFProcessSample(&lpf, 1.0e20f);
    {
        float y = SNDFX_LPFProcessSample(&lpf, 100.0f);
        CHECK(y == y && fabs((double)y) < 1000.0, "NaN/huge input sanitized safely (y=%f)", y);
    }

    /* Reset wipes state cleanly so prior channel tail never bleeds */
    SNDFX_LPFSetTarget(&lpf, 44100, 480.0f, 0.8f, 1);
    for (i = 0; i < 200; i++)
        (void)SNDFX_LPFProcessSample(&lpf, 20000.0f);
    CHECK(fabs((double)lpf.ic2eq) > 100.0, "filter holds energy before reset");
    SNDFX_LPFReset(&lpf);
    CHECK(lpf.active == 0 && lpf.ic1eq == 0.0f && lpf.ic2eq == 0.0f, "reset clears all LPF state");
    SNDFX_LPFSetTarget(&lpf, 44100, 850.0f, 1.0f, 1);
    CHECK(SNDFX_LPFProcessSample(&lpf, 0.0f) == 0.0f, "zero tail bleed after reset");
}

static void test_lpf_smooth_ramping_no_clicks (void)
{
    sndfx_lpf_t lpf;
    const int fs = 44100;
    const int block = 256;
    const int total_blocks = 40; /* ~232 ms */
    float prev_y = 0.0f;
    float max_step = 0.0f;
    float natural_step;
    int b, i, n = 0;

    /* Continuous 250 Hz sine at amplitude 10000: max natural slope = 10000 * 2*pi*250/44100 ~= 356.2 */
    natural_step = (float)(10000.0 * 2.0 * TEST_PI * 250.0 / (double)fs);

    SNDFX_LPFReset(&lpf);
    SNDFX_LPFSetTarget(&lpf, fs, SNDFX_OpenCutoffHz(fs), 1.0f, 1);

    for (b = 0; b < total_blocks; b++)
    {
        /* Abruptly switch acoustic environments at buffer boundaries (no snap) */
        if (b == 5)
            SNDFX_LPFSetTarget(&lpf, fs, SNDFX_WALL_CUTOFF_HZ, SNDFX_WALL_MIN_GAIN, 0);
        else if (b == 15)
            SNDFX_LPFSetTarget(&lpf, fs, SNDFX_WATER_CUTOFF_HZ, SNDFX_WALL_MIN_GAIN * SNDFX_WATER_GAIN, 0);
        else if (b == 25)
            SNDFX_LPFSetTarget(&lpf, fs, SNDFX_OpenCutoffHz(fs), 1.0f, 0);

        for (i = 0; i < block; i++, n++)
        {
            float x = 10000.0f * (float)sin(2.0 * TEST_PI * 250.0 * (double)n / (double)fs);
            float y = SNDFX_LPFProcessSample(&lpf, x);
            float dy = (n > 0) ? (float)fabs((double)(y - prev_y)) : 0.0f;

            CHECK(y == y && fabs((double)y) < 25000.0, "ramp output finite and bounded");
            if (n > 10 && dy > max_step)
                max_step = dy;
            prev_y = y;
        }
    }

    /* No sudden click/step discontinuity across any buffer boundary or cutoff sweep */
    CHECK(max_step < natural_step * 1.45f,
          "smooth cutoff/gain ramp click-free (max_step=%.2f, natural=%.2f)", max_step, natural_step);

    /* Converged exactly to final target within finite time */
    CHECK(lpf.g == lpf.g_target && lpf.gain == lpf.gain_target,
          "ramped filter converged exactly to target (g=%.5f/%.5f, gain=%.4f/%.4f)",
          lpf.g, lpf.g_target, lpf.gain, lpf.gain_target);
}

/* Synthetic 3D obstacle scenes for multi-ray occlusion testing */
typedef struct
{
    int mode;      /* 0=open, 1=solid wall at x=100, 2=doorway wall at x=100 (open for y>12), 3=low crate at x=100 (open for z>14) */
    int calls;
} mock_scene_t;

static int mock_is_blocked (const float start[3], const float end[3], void *ctx)
{
    mock_scene_t *sc = (mock_scene_t *)ctx;
    float t, y_hit, z_hit;

    sc->calls++;
    if (sc->mode == 0)
        return 0;

    /* Plane at x = 100 */
    if ((start[0] < 100.0f && end[0] < 100.0f) || (start[0] > 100.0f && end[0] > 100.0f))
        return 0;
    if (fabs((double)(end[0] - start[0])) < 1.0e-5)
        return 1;
    t = (100.0f - start[0]) / (end[0] - start[0]);
    y_hit = start[1] + t * (end[1] - start[1]);
    z_hit = start[2] + t * (end[2] - start[2]);

    if (sc->mode == 1)
        return 1; /* Infinite solid wall */
    if (sc->mode == 2)
        return (y_hit <= 12.0f) ? 1 : 0; /* Doorway opens at y > 12 */
    if (sc->mode == 3)
        return (z_hit <= 14.0f) ? 1 : 0; /* Waist-high crate opens above z = 14 */
    return 0;
}

static void test_spatial_eq_acoustics_and_occlusion (void)
{
    const float lis[3] = { 0.0f, 0.0f, 0.0f };
    const float src[3] = { 200.0f, 0.0f, 0.0f };
    mock_scene_t sc;
    float occ, fc_near, fc_mid, fc_far, fc, gain;

    /* Distance air-absorption curve */
    fc_near = SNDFX_AirAbsorptionCutoff(200.0f, 44100);
    fc_mid  = SNDFX_AirAbsorptionCutoff(1300.0f, 44100);
    fc_far  = SNDFX_AirAbsorptionCutoff(2600.0f, 44100);
    CHECK(fabs((double)(fc_near - SNDFX_OpenCutoffHz(44100))) < 1.0,
          "close range (<350u) keeps full brightness (%.1f Hz)", fc_near);
    CHECK(fc_mid < fc_near && fc_mid > fc_far,
          "air absorption rolls off smoothly with distance (%.1f -> %.1f -> %.1f)", fc_near, fc_mid, fc_far);
    CHECK(fc_far >= 3200.0f && fc_far <= 4000.0f,
          "far range air absorption lands in 3200-4000 Hz (got %.1f Hz)", fc_far);

    /* Open scene: 0.0 occlusion in exactly 1 center trace */
    sc.mode = 0; sc.calls = 0;
    occ = SNDFX_ComputeOcclusion(lis, src, mock_is_blocked, &sc);
    CHECK(occ == 0.0f && sc.calls == 1, "clear LOS returns 0.0 in 1 trace (occ=%.2f, calls=%d)", occ, sc.calls);

    /* Solid wall at close firefight range (~150u): stays punchy & much brighter than far wall or underwater */
    sc.mode = 1; sc.calls = 0;
    occ = SNDFX_ComputeOcclusion(lis, src, mock_is_blocked, &sc);
    CHECK(occ == 1.0f && sc.calls == 5, "solid wall returns 1.0 across 5 rays (occ=%.2f, calls=%d)", occ, sc.calls);
    SNDFX_ComputeSpatialEQ(150.0f, occ, 0, 0, 44100, &fc, &gain);
    CHECK(fc >= 3200.0f && fc <= 4000.0f, "close-range wall cutoff stays subtle in 3200-4000 Hz (got %.1f Hz)", fc);
    CHECK(gain >= 0.90f && gain <= 0.96f, "close-range wall gain stays loud in 0.90-0.96x (got %.3f)", gain);

    /* Solid wall at far room range (800u): deeper muffling, still well above underwater */
    SNDFX_ComputeSpatialEQ(800.0f, occ, 0, 0, 44100, &fc, &gain);
    CHECK(fc >= 1600.0f && fc <= 2100.0f, "far solid wall cutoff in 1600-2100 Hz (got %.1f Hz)", fc);
    CHECK(gain >= 0.82f && gain <= 0.90f, "far solid wall gain in 0.82-0.90x (got %.3f)", gain);

    /* Doorway edge: center blocked, lateral probe clears -> partial occlusion (no hard pop) */
    sc.mode = 2; sc.calls = 0;
    occ = SNDFX_ComputeOcclusion(lis, src, mock_is_blocked, &sc);
    CHECK(occ > 0.0f && occ < 1.0f, "doorway produces partial diffraction occlusion (occ=%.2f)", occ);
    SNDFX_ComputeSpatialEQ(200.0f, occ, 0, 0, 44100, &fc, &gain);
    CHECK(fc > SNDFX_WALL_NEAR_CUTOFF_HZ && fc < SNDFX_OpenCutoffHz(44100),
          "doorway cutoff lies strictly between close wall and open air (got %.1f Hz)", fc);

    /* Low crate: center blocked, +up probe clears -> partial occlusion */
    sc.mode = 3; sc.calls = 0;
    occ = SNDFX_ComputeOcclusion(lis, src, mock_is_blocked, &sc);
    CHECK(occ > 0.0f && occ < 1.0f, "low crate produces partial vertical diffraction occlusion (occ=%.2f)", occ);

    /* Underwater check (listener OR source submerged -> 550-750 Hz, clearly below wall occlusion) */
    SNDFX_ComputeSpatialEQ(200.0f, 0.0f, 1, 0, 44100, &fc, &gain);
    CHECK(fc >= 550.0f && fc <= 750.0f, "listener underwater cutoff in 550-750 Hz (got %.1f Hz)", fc);
    CHECK(gain >= 0.80f && gain <= 0.95f, "underwater gain stays readable (got %.3f)", gain);

    SNDFX_ComputeSpatialEQ(200.0f, 0.0f, 0, 1, 44100, &fc, &gain);
    CHECK(fc >= 550.0f && fc <= 750.0f, "source underwater cutoff in 550-750 Hz (got %.1f Hz)", fc);
}

static void test_doppler_math_and_guards (void)
{
    const float lis_pos[3] = { 0.0f, 0.0f, 0.0f };
    const float src_pos[3] = { 300.0f, 0.0f, 0.0f };
    const float zero_vel[3] = { 0.0f, 0.0f, 0.0f };
    const float approach_vel[3] = { -850.0f, 0.0f, 0.0f }; /* rocket coming toward listener */
    const float recede_vel[3]   = {  850.0f, 0.0f, 0.0f }; /* rocket moving away */
    const float perp_vel[3]     = { 0.0f, 850.0f, 0.0f };  /* moving perpendicular */
    const float insane_vel[3]   = { -500000.0f, 0.0f, 0.0f };
    const float insane_rec[3]   = {  500000.0f, 0.0f, 0.0f };
    float p_app, p_rec, p_perp, p_comove, p_lis_app, p_max, p_min, p_sm;
    float vel_out[3];
    const float a[3] = { 0.0f, 0.0f, 0.0f };
    const float b_ok[3] = { 90.0f, 0.0f, 0.0f };
    const float b_tp[3] = { 300.0f, 0.0f, 0.0f };

    p_app = SNDFX_ComputeDopplerPitch(lis_pos, zero_vel, src_pos, approach_vel);
    p_rec = SNDFX_ComputeDopplerPitch(lis_pos, zero_vel, src_pos, recede_vel);
    p_perp = SNDFX_ComputeDopplerPitch(lis_pos, zero_vel, src_pos, perp_vel);
    p_comove = SNDFX_ComputeDopplerPitch(lis_pos, recede_vel, src_pos, recede_vel);
    p_lis_app = SNDFX_ComputeDopplerPitch(lis_pos, recede_vel, src_pos, zero_vel);
    p_max = SNDFX_ComputeDopplerPitch(lis_pos, zero_vel, src_pos, insane_vel);
    p_min = SNDFX_ComputeDopplerPitch(lis_pos, zero_vel, src_pos, insane_rec);

    CHECK(p_app > 1.03f && p_app < 1.12f, "approaching rocket shifts pitch up naturally (got %.4f)", p_app);
    CHECK(p_rec < 0.97f && p_rec > 0.89f, "receding rocket shifts pitch down naturally (got %.4f)", p_rec);
    CHECK(fabs((double)(p_perp - 1.0f)) < 1.0e-5, "perpendicular velocity produces zero shift (got %.5f)", p_perp);
    CHECK(fabs((double)(p_comove - 1.0f)) < 1.0e-5, "identical listener/source velocity produces zero shift (got %.5f)", p_comove);
    CHECK(p_lis_app > 1.03f && p_lis_app < 1.12f, "listener moving toward source shifts pitch up (got %.4f)", p_lis_app);
    CHECK(p_max == SNDFX_DOPPLER_MAX_PITCH, "extreme approaching velocity strictly clamps to %.2f (got %.4f)", SNDFX_DOPPLER_MAX_PITCH, p_max);
    CHECK(p_min == SNDFX_DOPPLER_MIN_PITCH, "extreme receding velocity strictly clamps to %.2f (got %.4f)", SNDFX_DOPPLER_MIN_PITCH, p_min);

    /* Deadzone checks for exact 1:1 fast path */
    CHECK(!SNDFX_PitchIsActive(1.0f), "pitch 1.0 uses fast path");
    CHECK(!SNDFX_PitchIsActive(1.0019f) && !SNDFX_PitchIsActive(0.9981f), "pitch within 0.002 deadzone uses fast path");
    CHECK(SNDFX_PitchIsActive(1.0025f) && SNDFX_PitchIsActive(0.9975f), "pitch outside 0.002 deadzone activates Doppler");

    /* Teleport velocity guard (> 256u jump) */
    CHECK(SNDFX_SafeDeltaVelocity(a, b_ok, 0.1f, vel_out) == 1 && fabs((double)(vel_out[0] - 900.0f)) < 1.0,
          "normal 90u/0.1s step yields 900 u/s (got %.1f)", vel_out[0]);
    CHECK(SNDFX_SafeDeltaVelocity(a, b_tp, 0.1f, vel_out) == 0 && vel_out[0] == 0.0f && vel_out[1] == 0.0f && vel_out[2] == 0.0f,
          "teleport jump > 256u zeroes velocity cleanly");

    /* Smoothing monotonicity */
    p_sm = 1.0f;
    p_sm = SNDFX_SmoothPitch(p_sm, 1.15f, 0.02f);
    CHECK(p_sm > 1.0f && p_sm < 1.15f, "pitch smoothing moves monotonically toward target (got %.4f)", p_sm);
}

static void test_doppler_resampler_timing_and_loops (void)
{
    /* Guard-buffered 16-bit source: fill guard sentinels before & after to catch any OOB read */
    short guarded_buf[1024 + 16];
    short *src = &guarded_buf[8];
    const int len = 1024;
    int i;

    for (i = 0; i < 8; i++)
    {
        guarded_buf[i] = 32000;
        guarded_buf[8 + len + i] = -32000;
    }
    /* Smooth constant value = 1000 so ANY read of ±32000 canary immediately shows up! */
    for (i = 0; i < len; i++)
        src[i] = 1000;

    /* 1. One-shot completion timing & zero OOB across pitch < 1, == 1, > 1 */
    {
        static const float pitches[3] = { 0.85f, 1.0f, 1.18f };
        int pi;

        for (pi = 0; pi < 3; pi++)
        {
            float pitch = pitches[pi];
            uint64_t step = SNDFX_PitchToStep(pitch);
            uint64_t fpos = 0;
            int pos = 0;
            int rem = SNDFX_RemainingOutputSamples(fpos, len, step);
            int expected = (int)ceil((double)len / (double)pitch);
            int painted = 0;
            int out[2 * 64];

            CHECK(abs(rem - expected) <= 1, "pitch=%.2f remaining samples=%d matches ceil(len/pitch)=%d", pitch, rem, expected);

            while (rem > 0)
            {
                int chunk = rem > 64 ? 64 : rem;
                int k;
                memset(out, 0, sizeof(out));
                SNDFX_MixChannel16(src, len, -1, 0, &pos, &fpos, 1, step, NULL, 0, 255, 255, 256, out, chunk);
                for (k = 0; k < chunk; k++)
                {
                    int want = 1000 * 255;
                    CHECK(abs(out[k * 2] - want) <= 2,
                          "pitch=%.2f sample %d OOB/clamp check (got %d, want %d)", pitch, painted + k, out[k * 2], want);
                }
                painted += chunk;
                rem = SNDFX_RemainingOutputSamples(fpos, len, step);
            }
            CHECK(fpos >= ((uint64_t)len << SNDFX_FRAC_BITS), "one-shot reached exact EOF at pitch=%.2f", pitch);
            CHECK(abs(painted - expected) <= 1, "one-shot painted=%d vs expected=%d at pitch=%.2f", painted, expected, pitch);
        }
    }

    /* 2. Dynamic mid-sound pitch sweep neither truncates early nor overruns EOF */
    {
        uint64_t fpos = 0;
        int pos = 0;
        int block_idx = 0;
        int out[2 * 64];

        while (1)
        {
            float p = (block_idx & 1) ? 1.15f : 0.88f;
            uint64_t step = SNDFX_PitchToStep(p);
            int rem = SNDFX_RemainingOutputSamples(fpos, len, step);
            int chunk;
            if (rem <= 0)
                break;
            chunk = rem > 64 ? 64 : rem;
            memset(out, 0, sizeof(out));
            SNDFX_MixChannel16(src, len, -1, 0, &pos, &fpos, 1, step, NULL, 0, 200, 200, 256, out, chunk);
            CHECK(abs(out[0] - 1000 * 200) <= 2 && abs(out[(chunk - 1) * 2] - 1000 * 200) <= 2,
                  "dynamic pitch sweep block %d stayed in-bounds", block_idx);
            block_idx++;
            if (block_idx > 100)
                break;
        }
        CHECK(block_idx > 10 && block_idx < 30 && fpos >= ((uint64_t)len << SNDFX_FRAC_BITS),
              "dynamic pitch sweep terminated cleanly at EOF (%d blocks)", block_idx);
    }

    /* 3. Periodic sine wave loop wraparound (both loopstart >= 0 and autosound): zero click & exact phase preservation */
    {
        short loop_wav[256];
        const int loop_len = 256;
        const int loop_start = 64; /* loop length = 192 samples = exact 6 cycles of sine */
        uint64_t step = SNDFX_PitchToStep(1.13f);
        uint64_t fpos = ((uint64_t)loop_start) << SNDFX_FRAC_BITS;
        int pos = loop_start;
        float prev = 0.0f;
        float max_diff = 0.0f;
        int total = 0;
        int out[2 * 32];

        for (i = 0; i < loop_len; i++)
            loop_wav[i] = (short)(10000.0 * sin(2.0 * TEST_PI * 6.0 * (double)(i - loop_start) / (double)(loop_len - loop_start)));

        while (total < 2000)
        {
            int rem = SNDFX_RemainingOutputSamples(fpos, loop_len, step);
            int chunk = rem > 32 ? 32 : rem;
            int k;
            if (chunk <= 0)
            {
                fpos = SNDFX_WrapLoopPos(fpos, loop_len, loop_start, 0);
                pos = (int)(fpos >> SNDFX_FRAC_BITS);
                continue;
            }
            memset(out, 0, sizeof(out));
            SNDFX_MixChannel16(loop_wav, loop_len, loop_start, 0, &pos, &fpos, 1, step, NULL, 0, 256, 256, 256, out, chunk);
            for (k = 0; k < chunk; k++)
            {
                float v = (float)out[k * 2] / 256.0f;
                if (total + k > 0)
                {
                    float d = (float)fabs((double)(v - prev));
                    if (d > max_diff)
                        max_diff = d;
                }
                prev = v;
            }
            total += chunk;
            if (fpos >= ((uint64_t)loop_len << SNDFX_FRAC_BITS))
            {
                fpos = SNDFX_WrapLoopPos(fpos, loop_len, loop_start, 0);
                pos = (int)(fpos >> SNDFX_FRAC_BITS);
                CHECK(pos >= loop_start && pos < loop_len, "wrapped loopstart cursor in range (%d)", pos);
            }
        }
        /* Natural max step at pitch 1.13: 10000 * 2*pi*6*1.13 / 192 ~= 2219 */
        CHECK(max_diff < 2450.0f, "loopstart wraparound preserves phase with zero click (max_diff=%.1f)", max_diff);
    }

    /* 4. 1-sample loop & autosound corner cases never hang or read OOB */
    {
        short one = 1234;
        uint64_t step = SNDFX_PitchToStep(1.18f);
        uint64_t fpos = 0;
        int pos = 0;
        int out[2] = { 0, 0 };

        CHECK(SNDFX_RemainingOutputSamples(0, 1, step) == 1, "1-sample sound has 1 remaining sample");
        SNDFX_MixChannel16(&one, 1, 0, 1, &pos, &fpos, 1, step, NULL, 0, 128, 128, 256, out, 1);
        CHECK(out[0] == 1234 * 128, "1-sample autosound mixes cleanly without OOB");
        fpos = SNDFX_WrapLoopPos(fpos, 1, 0, 1);
        CHECK(fpos < SNDFX_FRAC_ONE, "1-sample autosound wraps cleanly inside [0, 1)");
    }

    /* 5. Verify pitch-shifted sine frequency actually shifts by pitch ratio */
    {
        short sine_src[4096];
        int out_up[2 * 2048];
        int out_dn[2 * 2048];
        int pos_u = 0, pos_d = 0;
        uint64_t fp_u = 0, fp_d = 0;
        int zc_up = 0, zc_dn = 0;

        /* 200 cycles over 4096 samples -> ~100 zero-crossing pairs per 2048 samples at 1.0x */
        for (i = 0; i < 4096; i++)
            sine_src[i] = (short)(16000.0 * sin(2.0 * TEST_PI * 200.0 * (double)i / 4096.0));

        memset(out_up, 0, sizeof(out_up));
        memset(out_dn, 0, sizeof(out_dn));
        SNDFX_MixChannel16(sine_src, 4096, -1, 0, &pos_u, &fp_u, 1, SNDFX_PitchToStep(1.15f), NULL, 0, 200, 200, 256, out_up, 2048);
        SNDFX_MixChannel16(sine_src, 4096, -1, 0, &pos_d, &fp_d, 1, SNDFX_PitchToStep(0.85f), NULL, 0, 200, 200, 256, out_dn, 2048);

        for (i = 1; i < 2048; i++)
        {
            if (out_up[(i - 1) * 2] <= 0 && out_up[i * 2] > 0)
                zc_up++;
            if (out_dn[(i - 1) * 2] <= 0 && out_dn[i * 2] > 0)
                zc_dn++;
        }
        CHECK(abs(zc_up - 115) <= 2, "pitch 1.15x shifts frequency up cleanly (zc=%d, expected ~115)", zc_up);
        CHECK(abs(zc_dn - 85) <= 2,  "pitch 0.85x shifts frequency down cleanly (zc=%d, expected ~85)", zc_dn);
    }
}

static void test_disabled_byte_for_byte_stock_identity (void)
{
    signed char data8[512];
    short data16[512];
    short stereo16[1024];
    int pb_stock[1024], pb_fx[1024];
    int scaletable[32][256];
    int i, j, pos_s, pos_f;
    uint64_t fpos;
    sndfx_lpf_t lpf;

    /* Populate deterministic test signals covering full signed ranges */
    for (i = 0; i < 512; i++)
    {
        data8[i] = (signed char)((i * 73 - 128) & 0xFF);
        data16[i] = (short)((i * 19937 - 32768) & 0xFFFF);
        stereo16[i * 2]     = (short)((i * 13579 - 30000) & 0xFFFF);
        stereo16[i * 2 + 1] = (short)((i * 24681 - 15000) & 0xFFFF);
    }

    /* Build stock S_InitScaletable at s_volume = 0.75 (exact binary fraction: snd_vol = 192) */
    for (i = 0; i < 32; i++)
    {
        int scale = i * 8 * 192;
        for (j = 0; j < 256; j++)
            scaletable[i][j] = ((signed char)j) * scale;
    }

    SNDFX_LPFReset(&lpf);
    SNDFX_LPFSetTarget(&lpf, 44100, 600.0f, 0.7f, 1); /* primed LPF must STILL be ignored when use_eq == 0 */

    /* 1. 8-bit bypass identity */
    memset(pb_stock, 0, sizeof(pb_stock));
    memset(pb_fx, 0, sizeof(pb_fx));
    {
        int leftvol = 187, rightvol = 93;
        int *lscale = scaletable[leftvol >> 3];
        int *rscale = scaletable[rightvol >> 3];
        pos_s = 13; pos_f = 13; fpos = 0;
        for (i = 0; i < 400; i++)
        {
            unsigned char d = (unsigned char)data8[pos_s + i];
            pb_stock[i * 2]     += lscale[d];
            pb_stock[i * 2 + 1] += rscale[d];
        }
        pos_s += 400;

        SNDFX_MixChannel8(data8, 512, -1, 0, &pos_f, &fpos, 0, SNDFX_FRAC_ONE,
                          &lpf, 0, leftvol, rightvol, 192, pb_fx, 400);
        CHECK(pos_f == pos_s && memcmp(pb_stock, pb_fx, sizeof(pb_stock)) == 0,
              "8-bit disabled FX matches stock mixer byte-for-byte");
    }

    /* 2. 16-bit mono bypass identity (tested across non-power-of-two snd_vol too) */
    memset(pb_stock, 0, sizeof(pb_stock));
    memset(pb_fx, 0, sizeof(pb_fx));
    {
        int leftvol = 211, rightvol = 77, snd_vol = 179;
        int lv = leftvol * snd_vol, rv = rightvol * snd_vol;
        pos_s = 7; pos_f = 7; fpos = 0;
        for (i = 0; i < 450; i++)
        {
            int d = data16[pos_s + i];
            pb_stock[i * 2]     += (d * lv) >> 8;
            pb_stock[i * 2 + 1] += (d * rv) >> 8;
        }
        pos_s += 450;

        SNDFX_MixChannel16(data16, 512, -1, 0, &pos_f, &fpos, 0, SNDFX_FRAC_ONE,
                           &lpf, 0, leftvol, rightvol, snd_vol, pb_fx, 450);
        CHECK(pos_f == pos_s && memcmp(pb_stock, pb_fx, sizeof(pb_stock)) == 0,
              "16-bit disabled FX matches stock mixer byte-for-byte");
    }

    /* 3. Stereo16 positional mono-downmix bypass identity */
    memset(pb_stock, 0, sizeof(pb_stock));
    memset(pb_fx, 0, sizeof(pb_fx));
    {
        int leftvol = 144, rightvol = 230, snd_vol = 179;
        int lv = leftvol * snd_vol, rv = rightvol * snd_vol;
        pos_s = 5; pos_f = 5; fpos = 0;
        for (i = 0; i < 480; i++)
        {
            int d = (stereo16[(pos_s + i) * 2] + stereo16[(pos_s + i) * 2 + 1]) >> 1;
            pb_stock[i * 2]     += (d * lv) >> 8;
            pb_stock[i * 2 + 1] += (d * rv) >> 8;
        }
        pos_s += 480;

        SNDFX_MixChannelStereo16Mono(stereo16, 512, -1, 0, &pos_f, &fpos, 0, SNDFX_FRAC_ONE,
                                     &lpf, 0, leftvol, rightvol, snd_vol, pb_fx, 480);
        CHECK(pos_f == pos_s && memcmp(pb_stock, pb_fx, sizeof(pb_stock)) == 0,
              "Stereo16 disabled FX matches stock mixer byte-for-byte");
    }

    /* 4. Combined EQ + Doppler runs cleanly on 8-bit, 16-bit, and Stereo16 without NaN/clipping blowup */
    {
        int pos8 = 0, pos16 = 0, posst = 0;
        uint64_t fp8 = 0, fp16 = 0, fpst = 0;
        sndfx_lpf_t lpf8, lpf16, lpfst;
        int pb8[256], pb16[256], pbst[256];
        long long e8 = 0, e16 = 0, est = 0;

        SNDFX_LPFReset(&lpf8);  SNDFX_LPFSetTarget(&lpf8,  22050, 850.0f, 0.72f, 1);
        SNDFX_LPFReset(&lpf16); SNDFX_LPFSetTarget(&lpf16, 44100, 850.0f, 0.72f, 1);
        SNDFX_LPFReset(&lpfst); SNDFX_LPFSetTarget(&lpfst, 48000, 480.0f, 0.64f, 1);
        memset(pb8, 0, sizeof(pb8));
        memset(pb16, 0, sizeof(pb16));
        memset(pbst, 0, sizeof(pbst));

        SNDFX_MixChannel8(data8, 512, -1, 0, &pos8, &fp8, 1, SNDFX_PitchToStep(1.08f),
                          &lpf8, 1, 200, 100, 179, pb8, 128);
        SNDFX_MixChannel16(data16, 512, -1, 0, &pos16, &fp16, 1, SNDFX_PitchToStep(0.92f),
                           &lpf16, 1, 200, 100, 179, pb16, 128);
        SNDFX_MixChannelStereo16Mono(stereo16, 512, -1, 0, &posst, &fpst, 1, SNDFX_PitchToStep(1.05f),
                                     &lpfst, 1, 200, 100, 179, pbst, 128);

        for (i = 0; i < 256; i++)
        {
            e8  += llabs((long long)pb8[i]);
            e16 += llabs((long long)pb16[i]);
            est += llabs((long long)pbst[i]);
        }
        CHECK(e8 > 0 && e16 > 0 && est > 0, "combined EQ + Doppler produces audible non-zero output on 8/16/Stereo16");
        CHECK(pos8 > 128 && pos16 < 128 && posst > 128,
              "combined EQ + Doppler advances cursor at shifted pitch rates (pos8=%d pos16=%d posst=%d)", pos8, pos16, posst);
    }
}

static void test_weapon_sfx_doppler_policy_and_player_occlusion (void)
{
    /* 1. HMG single.wav vs Crash AK-47 / mod hmg.wav gamedir rank policy */
    CHECK(SNDFX_ShouldUseHmgSingleSfx(1, 1, 2, 1) == 0,
          "Crash never hijacks AK-47 (hmg.wav) with main/single.wav");
    CHECK(SNDFX_ShouldUseHmgSingleSfx(1, 1, 2, 2) == 0,
          "Crash never uses single.wav even if loose crash/sound/weapons/hmg/single.wav exists");
    CHECK(SNDFX_ShouldUseHmgSingleSfx(0, 1, 1, 1) == 1,
          "Stock main (DM/BM) uses per-shot HMG single.wav when cl_hmg_sfx enabled");
    CHECK(SNDFX_ShouldUseHmgSingleSfx(0, 0, 1, 1) == 0,
          "Disabled cl_hmg_sfx always falls back to stock hmg.wav");
    CHECK(SNDFX_ShouldUseHmgSingleSfx(0, 1, 2, 1) == 0,
          "Custom mod overriding hmg.wav without single.wav keeps mod hmg.wav");
    CHECK(SNDFX_ShouldUseHmgSingleSfx(0, 1, 2, 2) == 1,
          "Custom mod shipping both hmg.wav and single.wav uses mod single.wav");
    CHECK(SNDFX_ShouldUseHmgSingleSfx(0, 1, 1, -1) == 0,
          "Missing single.wav falls back to hmg.wav");

    /* 2. Doppler eligibility: continuous/looping emitters only, never one-shot gunshots/voices */
    CHECK(SNDFX_IsDopplerEligibleChannel(1, -1) == 1,
          "autosound entity loop (flying rocket, vehicle, ambient loop) eligible for Doppler");
    CHECK(SNDFX_IsDopplerEligibleChannel(0, 0) == 1,
          "looping wav (loopstart >= 0) eligible for Doppler");
    CHECK(SNDFX_IsDopplerEligibleChannel(0, 128) == 1,
          "mid-sample loopstart eligible for Doppler");
    CHECK(SNDFX_IsDopplerEligibleChannel(0, -1) == 0,
          "one-shot impulsive channel (gunshot, reload, voice, footstep) NOT Doppler-shifted");

    /* 3. Chasecam target detection (bypass chased player's own gunshots from Spatial EQ/Doppler) */
    CHECK(SNDFX_ChaseTargetEnt(1, 1, 5, 32) == 5,
          "PM_FREEZE + PMF_NO_PREDICTION + valid pm_time detects chase target entity 5");
    CHECK(SNDFX_ChaseTargetEnt(1, 1, 0, 32) == 0,
          "pm_time=0 (intermission / no target) returns 0");
    CHECK(SNDFX_ChaseTargetEnt(1, 0, 5, 32) == 0,
          "PM_FREEZE without PMF_NO_PREDICTION returns 0");
    CHECK(SNDFX_ChaseTargetEnt(0, 1, 5, 32) == 0,
          "non-PM_FREEZE returns 0");
    CHECK(SNDFX_ChaseTargetEnt(1, 1, 40, 32) == 0,
          "out-of-range pm_time > max_clients returns 0");

    /* 4. Player upper-torso / muzzle occlusion avoids false muffling behind waist-high cover */
    {
        const float lis[3] = { 0.0f, 0.0f, 36.0f };
        const float base_org[3] = { 200.0f, 0.0f, 0.0f };    /* knees/pelvis behind crate (z <= 14) */
        const float upper_org[3] = { 200.0f, 0.0f, 28.0f };  /* chest/weapon muzzle above crate */
        mock_scene_t sc;
        float occ_old, occ_new;

        /* Waist-high crate at x=100, solid for z <= 14:
           center ray to base_org hits z=18? Use z=0 for listener and z=0 for base, upper z=30 so
           ray lis(0,0,10)->base(200,0,0) crosses x=100 at z=5 (blocked!), while
           ray lis(0,0,10)->upper(200,0,30) crosses x=100 at z=20 (clear!). */
        const float lis_low[3] = { 0.0f, 0.0f, 10.0f };
        const float upper_hi[3] = { 200.0f, 0.0f, 30.0f };
        sc.mode = 3; sc.calls = 0;
        occ_old = SNDFX_ComputeOcclusion(lis_low, base_org, mock_is_blocked, &sc);
        CHECK(occ_old > 0.0f, "legacy waist-height trace gets falsely occluded by waist-high crate (occ=%.2f)", occ_old);

        sc.mode = 3; sc.calls = 0;
        occ_new = SNDFX_ComputeEntityOcclusion(lis_low, base_org, upper_hi, mock_is_blocked, &sc);
        CHECK(occ_new == 0.0f && sc.calls == 1,
              "player chest/muzzle trace clears waist-high crate in 1 ray (occ=%.2f calls=%d)", occ_new, sc.calls);

        /* Full solid wall blocking BOTH upper & lower still produces full occlusion (1.0) without duplicate center trace */
        sc.mode = 1; sc.calls = 0;
        occ_new = SNDFX_ComputeEntityOcclusion(lis, base_org, upper_org, mock_is_blocked, &sc);
        CHECK(occ_new == 1.0f && sc.calls == 6,
              "solid wall blocking both muzzle and waist returns 1.0 occlusion cleanly (occ=%.2f calls=%d)", occ_new, sc.calls);
    }
}

static void test_jump_sound_timing_and_dedup (void)
{
    /* 1. Path classification: player jump sounds match; jumppads/music/other sounds rejected */
    CHECK(SNDFX_IsPlayerJumpSound("*jump1.wav") == 1, "*jump1.wav matches");
    CHECK(SNDFX_IsPlayerJumpSound("*jump2.wav") == 1, "*jump2.wav matches");
    CHECK(SNDFX_IsPlayerJumpSound("*jump3.wav") == 1, "*jump3.wav matches");
    CHECK(SNDFX_IsPlayerJumpSound("actors/player/male/jump1.wav") == 1, "male jump1.wav matches");
    CHECK(SNDFX_IsPlayerJumpSound("actors/player/female/jump2.wav") == 1, "female jump2.wav matches");
    CHECK(SNDFX_IsPlayerJumpSound("sound/actors/player/custom_thug/JUMP3.ogg") == 1, "custom s_models jump3.ogg matches");
    CHECK(SNDFX_IsPlayerJumpSound("q3/jumppad.wav") == 0, "q3/jumppad.wav excluded");
    CHECK(SNDFX_IsPlayerJumpSound("turbo/jumppad1.wav") == 0, "turbo/jumppad1.wav excluded");
    CHECK(SNDFX_IsPlayerJumpSound("ricochet/triggerjump.wav") == 0, "triggerjump.wav excluded");
    CHECK(SNDFX_IsPlayerJumpSound("dmg/jump_icp.wav") == 0, "dmg/jump_icp.wav excluded");
    CHECK(SNDFX_IsPlayerJumpSound("actors/player/male/land1.wav") == 0, "land1.wav excluded");
    CHECK(SNDFX_IsPlayerJumpSound("actors/player/male/jump_pad.wav") == 0, "jump_pad.wav excluded");
    CHECK(SNDFX_IsPlayerJumpSound(NULL) == 0 && SNDFX_IsPlayerJumpSound("") == 0, "null/empty rejected");

    /* 2. Synthetic PCM onset detection: 16-bit mono, 8-bit mono, 16-bit stereo, and zero-crossing alignment */
    {
        const int sr = 22050;
        const int len = 14000; /* ~635 ms */
        const int silence_end = (sr * 220) / 1000; /* 220 ms of quiet lead-in */
        short pcm16[14000];
        signed char pcm8[14000];
        short pcm_st[14000 * 2];
        int i, pos16, pos8, pos_st;

        for (i = 0; i < len; i++)
        {
            double env = 0.0;
            double s;
            if (i < silence_end)
                env = 0.015; /* low lead-in noise floor */
            else if (i < silence_end + 1100)
                env = 0.015 + 0.985 * (double)(i - silence_end) / 1100.0;
            else
                env = 0.9 * exp(-(double)(i - silence_end - 1100) / 4000.0);
            s = env * sin(2.0 * TEST_PI * 260.0 * (double)i / (double)sr);
            pcm16[i] = (short)(s * 24000.0);
            pcm8[i] = (signed char)(s * 96.0);
            pcm_st[i * 2] = pcm16[i];
            pcm_st[i * 2 + 1] = pcm16[i];
        }

        pos16 = SNDFX_FindJumpOnsetSample(pcm16, len, 2, 0, sr);
        pos8 = SNDFX_FindJumpOnsetSample(pcm8, len, 1, 0, sr);
        pos_st = SNDFX_FindJumpOnsetSample(pcm_st, len, 2, 1, sr);

        /* Onset at ~224ms minus 20ms pre-roll -> ~200..210ms (~4410..4650 samples) */
        CHECK(pos16 >= (sr * 185) / 1000 && pos16 <= (sr * 215) / 1000,
              "16-bit mono onset trimmed lead-in cleanly (pos=%d = %.1f ms)", pos16, pos16 * 1000.0 / sr);
        CHECK(pos8 >= (sr * 185) / 1000 && pos8 <= (sr * 215) / 1000,
              "8-bit mono onset trimmed lead-in cleanly (pos=%d = %.1f ms)", pos8, pos8 * 1000.0 / sr);
        CHECK(pos_st >= (sr * 185) / 1000 && pos_st <= (sr * 215) / 1000,
              "16-bit stereo onset trimmed lead-in cleanly (pos=%d = %.1f ms)", pos_st, pos_st * 1000.0 / sr);
        /* Zero-crossing / low-amplitude start prevents audible click */
        CHECK(abs((int)pcm16[pos16]) < 600, "16-bit onset starts near zero crossing (val=%d)", (int)pcm16[pos16]);

        /* Already-crisp sound (loud from sample 0) is NOT trimmed */
        for (i = 0; i < 4000; i++)
            pcm16[i] = (short)(24000.0 * sin(2.0 * TEST_PI * 300.0 * (double)i / (double)sr));
        CHECK(SNDFX_FindJumpOnsetSample(pcm16, 4000, 2, 0, sr) == 0,
              "already-crisp sound returns onset 0");

        /* Silent clip returns 0 cleanly */
        memset(pcm16, 0, sizeof(pcm16));
        CHECK(SNDFX_FindJumpOnsetSample(pcm16, 4000, 2, 0, sr) == 0,
              "silent clip returns onset 0");
    }

    /* 3. Real stock Kingpin jump WAVs (when local C:\Games\kingpin2 is present) */
    {
        static const struct { const char *path; int min_ms; int max_ms; } real_wavs[] = {
            { "C:\\Games\\kingpin2\\main\\sound\\actors\\player\\male\\jump1.wav",   220, 290 },
            { "C:\\Games\\kingpin2\\main\\sound\\actors\\player\\male\\jump2.wav",   185, 240 },
            { "C:\\Games\\kingpin2\\main\\sound\\actors\\player\\male\\jump3.wav",   185, 235 },
            { "C:\\Games\\kingpin2\\main\\sound\\actors\\player\\female\\jump1.wav",   0,   0 },
            { "C:\\Games\\kingpin2\\main\\sound\\actors\\player\\female\\jump2.wav",  12,  35 },
            { "C:\\Games\\kingpin2\\main\\sound\\actors\\player\\female\\jump3.wav",   0,   0 }
        };
        int wi;

        for (wi = 0; wi < (int)(sizeof(real_wavs) / sizeof(real_wavs[0])); wi++)
        {
            FILE *fp = fopen(real_wavs[wi].path, "rb");
            if (!fp)
                continue;
            fseek(fp, 0, SEEK_END);
            {
                long sz = ftell(fp);
                unsigned char *buf;
                if (sz > 44 && sz < 2000000)
                {
                    buf = (unsigned char *)malloc((size_t)sz);
                    if (buf)
                    {
                        int sr, bits, ch, ofs = 12, data_ofs = 0, data_len = 0;
                        fseek(fp, 0, SEEK_SET);
                        if ((long)fread(buf, 1, (size_t)sz, fp) == sz)
                        {
                            sr = (int)buf[24] | ((int)buf[25] << 8) | ((int)buf[26] << 16) | ((int)buf[27] << 24);
                            ch = (int)buf[22] | ((int)buf[23] << 8);
                            bits = (int)buf[34] | ((int)buf[35] << 8);
                            while (ofs + 8 <= sz)
                            {
                                int clen = (int)buf[ofs+4] | ((int)buf[ofs+5] << 8) | ((int)buf[ofs+6] << 16) | ((int)buf[ofs+7] << 24);
                                if (memcmp(buf + ofs, "data", 4) == 0)
                                {
                                    data_ofs = ofs + 8;
                                    data_len = clen;
                                    break;
                                }
                                ofs += 8 + clen + (clen & 1);
                            }
                            if (data_ofs > 0 && data_len > 0 && data_ofs + data_len <= sz && sr > 0 && bits == 16 && ch == 1)
                            {
                                int frames = data_len / 2;
                                int pos = SNDFX_FindJumpOnsetSample(buf + data_ofs, frames, 2, 0, sr);
                                int ms = (int)((double)pos * 1000.0 / (double)sr + 0.5);
                                CHECK(ms >= real_wavs[wi].min_ms && ms <= real_wavs[wi].max_ms,
                                      "real WAV %s onset=%d ms within [%d..%d] ms",
                                      real_wavs[wi].path, ms, real_wavs[wi].min_ms, real_wavs[wi].max_ms);
                            }
                        }
                        free(buf);
                    }
                }
            }
            fclose(fp);
        }
    }

    /* 4. FIFO server-echo deduplication (normal jump, rapid double-jump, expiry, reset) */
    {
        sndfx_jump_dedup_t d;
        SNDFX_JumpDedupReset(&d);

        CHECK(SNDFX_JumpDedupConsume(&d, 1000, SNDFX_JUMP_DEDUP_WINDOW_MS) == 0,
              "empty dedup does not suppress server jump");

        /* Normal jump: predicted at t=1000, server echo arrives at t=1090 */
        SNDFX_JumpDedupRecord(&d, 1000);
        CHECK(SNDFX_JumpDedupConsume(&d, 1090, SNDFX_JUMP_DEDUP_WINDOW_MS) == 1,
              "matching server echo within window suppressed");
        CHECK(SNDFX_JumpDedupConsume(&d, 1100, SNDFX_JUMP_DEDUP_WINDOW_MS) == 0,
              "second duplicate without prediction is NOT suppressed");

        /* Rapid double-jump: predicted at t=2000 & t=2140; echoes arrive at t=2110 & t=2250 */
        SNDFX_JumpDedupRecord(&d, 2000);
        SNDFX_JumpDedupRecord(&d, 2140);
        CHECK(SNDFX_JumpDedupConsume(&d, 2110, SNDFX_JUMP_DEDUP_WINDOW_MS) == 1,
              "double-jump echo #1 suppressed");
        CHECK(SNDFX_JumpDedupConsume(&d, 2250, SNDFX_JUMP_DEDUP_WINDOW_MS) == 1,
              "double-jump echo #2 suppressed");
        CHECK(SNDFX_JumpDedupConsume(&d, 2260, SNDFX_JUMP_DEDUP_WINDOW_MS) == 0,
              "queue empty after both double-jump echoes consumed");

        /* Expired entry does NOT suppress a much later unpredicted server jump */
        SNDFX_JumpDedupRecord(&d, 3000);
        CHECK(SNDFX_JumpDedupConsume(&d, 3700, SNDFX_JUMP_DEDUP_WINDOW_MS) == 0,
              "expired prediction (>550ms) dropped instead of suppressing later sound");

        /* Clock reset (now < recorded) cleanly drops stale entry */
        SNDFX_JumpDedupRecord(&d, 5000);
        CHECK(SNDFX_JumpDedupConsume(&d, 100, SNDFX_JUMP_DEDUP_WINDOW_MS) == 0,
              "stale prediction after clock reset dropped cleanly");
    }
}

int main (void)
{
    test_lpf_frequency_response_all_rates();
    test_lpf_denormals_nan_and_reset();
    test_lpf_smooth_ramping_no_clicks();
    test_spatial_eq_acoustics_and_occlusion();
    test_doppler_math_and_guards();
    test_doppler_resampler_timing_and_loops();
    test_disabled_byte_for_byte_stock_identity();
    test_weapon_sfx_doppler_policy_and_player_occlusion();
    test_jump_sound_timing_and_dedup();

    if (g_fails == 0)
    {
        printf("sndfx_test: ALL PASSED (%d checks)\n", g_checks);
        return 0;
    }
    fprintf(stderr, "sndfx_test: %d FAILURE(S) out of %d checks\n", g_fails, g_checks);
    return 1;
}
