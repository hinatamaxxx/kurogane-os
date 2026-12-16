/*
 * kurogane_dsp.h - C99 port of the 64-bit double-precision Kurogane DSP engine.
 *
 *   in -> DynamicNormalizer -> HarmonicUpscaler -> AnalogPhase -> TurntableWarmth -> StageClarity -> 10-band EQ + signature
 *      -> output trim -> TruePeakLimiter (-1.5 dBTP) -> out
 *
 * One wm_chain per stream. No allocation after wm_chain_create(), no locks, no threads: the caller (the pipe
 * program) applies new configurations between blocks with wm_chain_set_config().
 */
#ifndef KUROGANE_DSP_H
#define KUROGANE_DSP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { WM_SIG_GOLD_BRASS = 0, WM_SIG_WARM_MIDNIGHT, WM_SIG_BRIGHT_DAWN, WM_SIG_NEUTRAL, WM_SIG_COUNT } wm_signature;
typedef enum { WM_DCPL_A_LOW = 0, WM_DCPL_A_STANDARD, WM_DCPL_A_HIGH, WM_DCPL_B_LOW, WM_DCPL_B_STANDARD, WM_DCPL_B_HIGH, WM_DCPL_COUNT } wm_dcpl_mode;
typedef enum { WM_VINYL_STANDARD = 0, WM_VINYL_ARM, WM_VINYL_TURNTABLE, WM_VINYL_SUBTLE, WM_VINYL_COUNT } wm_vinyl_preset;

/* All configs are plain values. Always create them with wm_config_default()/wm_preset() (memset based) and copy
 * them with memcpy, so that memcmp() comparisons of sub-structs are meaningful (padding bytes are zero). */
typedef struct { int enabled; double target_lufs, max_boost_db, max_cut_db, peak_guard_dbfs; } wm_norm_cfg;
typedef struct { int enabled; double fill_pct, cutoff_khz, air_pct, sibilance_guard_pct, min_slope_db_oct;
                 int gentle_rolloff; double max_fill_rms_dbfs; } wm_dsee_cfg;
typedef struct { int enabled; int mode; double corner_scale_pct; } wm_dcpl_cfg;
typedef struct { int enabled; int preset; double wet_pct, texture_trim_db, body_trim_db, cartridge_colour_pct;
                 int body_hpf, silence_gate, auto_headroom, arm_additive; double out_trim_db; } wm_vinyl_cfg;
typedef struct { int enabled; double bass_pct, phase_pct, vpt_pct; } wm_clear_cfg;
typedef struct { int enabled; double bands_db[10]; int signature; double signature_amount_pct; int auto_preamp; } wm_eq_cfg;
typedef struct { int enabled; double ceiling_dbfs, lookahead_ms, release_ms; } wm_lim_cfg;

typedef struct {
    int direct_source;          /* 1 = bit-through: the buffer is not touched at all */
    wm_norm_cfg  norm;
    wm_dsee_cfg  dsee;
    wm_dcpl_cfg  dcpl;
    wm_vinyl_cfg vinyl;
    wm_clear_cfg clear;         /* Stage Clarity stereo enhancer : OFF by default (clean gold tuning) */
    wm_eq_cfg    eq;
    wm_lim_cfg   lim;
    double out_trim_db;         /* before the limiter, -12..+6 dB */
} wm_config;

/* presets (names accepted by wm_preset_by_name): direct, flat, kurogane_gold, warm, bright, neutral, airpods */
void wm_config_default(wm_config *c);
void wm_preset_direct(wm_config *c);
void wm_preset_flat(wm_config *c);
void wm_preset_signature(wm_config *c, wm_signature s);
void wm_preset_airpods_ytm(wm_config *c);
int  wm_preset_by_name(wm_config *c, const char *name);   /* 0 = ok, -1 = unknown */

typedef struct wm_chain wm_chain;

wm_chain *wm_chain_create(int sample_rate, const wm_config *initial);
void      wm_chain_destroy(wm_chain *ch);
void      wm_chain_set_config(wm_chain *ch, const wm_config *c);   /* applied at the next process call */
const wm_config *wm_chain_config(const wm_chain *ch);
void      wm_chain_track_changed(wm_chain *ch);
void      wm_chain_reset(wm_chain *ch);
/* interleaved stereo float, in place. DirectSource: returns without touching the buffer. */
void      wm_chain_process_f32(wm_chain *ch, float *buf, int frames);
int       wm_chain_latency(const wm_chain *ch);                     /* samples; 0 in DirectSource */

/* meters */
double wm_chain_normalizer_gain_db(const wm_chain *ch);
double wm_chain_limiter_gr_db(const wm_chain *ch);
double wm_chain_eq_preamp_db(const wm_chain *ch);
double wm_chain_dsee_fill_db(const wm_chain *ch);

/* ---- analysis helpers (used by the verification program) ---- */
double wm_test_dcpl_group_delay_ms(int sample_rate, int mode, double freq);
double wm_test_dcpl_magnitude_db(int sample_rate, int mode, double freq);
double wm_test_eq_preamp_db(int sample_rate, int signature);
double wm_test_eq_response_db(int sample_rate, const wm_eq_cfg *eq, double freq);  /* incl. preamp */
double wm_test_vinyl_cartridge_db(int sample_rate, int preset, double freq);
int    wm_test_vinyl_delay_samples(int sample_rate);
double wm_test_clarity_db(int sample_rate, double phase_pct, double freq);
int    wm_test_limiter_latency(int sample_rate);
/* biquad check: type 0 peak,1 lshelf,2 hshelf,3 lpf,4 hpf,5 bpf,6 allpass; returns -999 when rejected */
double wm_test_biquad_db(int type, double fs, double fc, double q, double gain_db, double freq);

extern const char *const wm_signature_names[WM_SIG_COUNT];
extern const char *const wm_dcpl_names[WM_DCPL_COUNT];
extern const char *const wm_vinyl_names[WM_VINYL_COUNT];

#ifdef __cplusplus
}
#endif
#endif
