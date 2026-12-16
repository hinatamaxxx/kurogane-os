/*
 * kurogane_dsp.c - C99 port of walkman_player/dsp-core (Kotlin, 94/94 checks passed).
 *
 * The structure, constants, coefficient tables and time constants follow the Kotlin sources 1:1
 * (BiquadFilter.kt, DynamicNormalizer.kt, DseeHxEngine.kt, DcPhaseLinearizer.kt, VinylProcessor.kt,
 *  64-bit double DSP chain: LUFS Normalizer, Harmonic Upscaler, Analog Phase, Turntable Warmth, Stage Clarity, 10-Band EQ, TruePeak Limiter).
 * "design" values (signature curves, DCPL corners, Stage Clarity) are the same design approximations as in Kotlin;
 * all DSP stages are pure 64-bit double-precision C99 implementations.
 *
 * Double precision internally, no allocation after wm_chain_create().
 */
#include "kurogane_dsp.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ======================================================================================= helpers */

static double clampd(double x, double lo, double hi) { return x < lo ? lo : (x > hi ? hi : x); }
static double maxd(double a, double b) { return a > b ? a : b; }
static double mind(double a, double b) { return a < b ? a : b; }
static double db2lin(double db) { return pow(10.0, db / 20.0); }
static double lin2db(double x) { return 20.0 * log10(maxd(fabs(x), 1e-12)); }
static double smooth_coef(double sec, double fs) { return 1.0 - exp(-1.0 / (maxd(sec, 1e-6) * fs)); }
static double decay_factor(double sec, double fs) { return exp(-1.0 / (maxd(sec, 1e-6) * fs)); }
static int next_pow2(int n) { int p = 1; while (p < n) p <<= 1; return p; }
static int finite_small(double x, double lim) { return fabs(x) < lim; }   /* false for NaN too */

static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 60; k++) {
        term *= q / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}
static double sinc(double x) { return fabs(x) < 1e-12 ? 1.0 : sin(M_PI * x) / (M_PI * x); }

/* xorshift64* (same as Kotlin XorShift64) */
typedef struct { uint64_t s; } wm_rng;
static void rng_seed(wm_rng *r, uint64_t seed) { r->s = seed ? seed : 0x9E3779B97F4A7C15ULL; }
static uint64_t rng_next(wm_rng *r)
{
    uint64_t x = r->s;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    r->s = x;
    return x * 0x2545F4914F6CDD1DULL;
}
static double rng_uniform(wm_rng *r) { return (double)(rng_next(r) >> 11) * (1.0 / 9007199254740992.0); }
static double rng_unit_rms(wm_rng *r) { return (rng_uniform(r) * 2.0 - 1.0) * 1.7320508075688772; }

/* ======================================================================================= biquad */

enum { BQ_THROUGH, BQ_PEAKING, BQ_LOW_SHELF, BQ_HIGH_SHELF, BQ_LPF, BQ_HPF, BQ_BPF, BQ_ALLPASS, BQ_NOTCH };

typedef struct { double b0, b1, b2, a1, a2, z1, z2; int through; } bq;

static void bq_through(bq *f) { f->b0 = 1.0; f->b1 = f->b2 = f->a1 = f->a2 = 0.0; f->through = 1; }
static void bq_init(bq *f) { bq_through(f); f->z1 = f->z2 = 0.0; }
static void bq_reset(bq *f) { f->z1 = f->z2 = 0.0; }
static void bq_copy(bq *d, const bq *s) { d->b0 = s->b0; d->b1 = s->b1; d->b2 = s->b2; d->a1 = s->a1; d->a2 = s->a2; d->through = s->through; }

static int bq_config(bq *f, int type, double fs, double freq, double q, double gain_db)
{
    if (type == BQ_THROUGH) { bq_through(f); return 1; }
    if (!(fs > 0.0) || !(freq > 0.0) || !(q >= 0.05 && q <= 60.0) || !isfinite(gain_db) || freq >= 0.495 * fs) {
        bq_through(f); return 0;
    }
    double w0 = 2.0 * M_PI * freq / fs, cw = cos(w0), sw = sin(w0), al = sw / (2.0 * q);
    double nb0, nb1, nb2, na0, na1, na2, a, t;
    switch (type) {
    case BQ_PEAKING:
        a = pow(10.0, gain_db / 40.0);
        nb0 = 1.0 + al * a; nb1 = -2.0 * cw; nb2 = 1.0 - al * a;
        na0 = 1.0 + al / a; na1 = -2.0 * cw; na2 = 1.0 - al / a; break;
    case BQ_LOW_SHELF:
        a = pow(10.0, gain_db / 40.0); t = 2.0 * sqrt(a) * al;
        nb0 = a * ((a + 1.0) - (a - 1.0) * cw + t);
        nb1 = 2.0 * a * ((a - 1.0) - (a + 1.0) * cw);
        nb2 = a * ((a + 1.0) - (a - 1.0) * cw - t);
        na0 = (a + 1.0) + (a - 1.0) * cw + t;
        na1 = -2.0 * ((a - 1.0) + (a + 1.0) * cw);
        na2 = (a + 1.0) + (a - 1.0) * cw - t; break;
    case BQ_HIGH_SHELF:
        a = pow(10.0, gain_db / 40.0); t = 2.0 * sqrt(a) * al;
        nb0 = a * ((a + 1.0) + (a - 1.0) * cw + t);
        nb1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cw);
        nb2 = a * ((a + 1.0) + (a - 1.0) * cw - t);
        na0 = (a + 1.0) - (a - 1.0) * cw + t;
        na1 = 2.0 * ((a - 1.0) - (a + 1.0) * cw);
        na2 = (a + 1.0) - (a - 1.0) * cw - t; break;
    case BQ_LPF:
        nb0 = (1.0 - cw) / 2.0; nb1 = 1.0 - cw; nb2 = (1.0 - cw) / 2.0;
        na0 = 1.0 + al; na1 = -2.0 * cw; na2 = 1.0 - al; break;
    case BQ_HPF:
        nb0 = (1.0 + cw) / 2.0; nb1 = -(1.0 + cw); nb2 = (1.0 + cw) / 2.0;
        na0 = 1.0 + al; na1 = -2.0 * cw; na2 = 1.0 - al; break;
    case BQ_BPF:
        nb0 = al; nb1 = 0.0; nb2 = -al;
        na0 = 1.0 + al; na1 = -2.0 * cw; na2 = 1.0 - al; break;
    case BQ_ALLPASS:
        nb0 = 1.0 - al; nb1 = -2.0 * cw; nb2 = 1.0 + al;
        na0 = 1.0 + al; na1 = -2.0 * cw; na2 = 1.0 - al; break;
    case BQ_NOTCH:
        nb0 = 1.0; nb1 = -2.0 * cw; nb2 = 1.0;
        na0 = 1.0 + al; na1 = -2.0 * cw; na2 = 1.0 - al; break;
    default: bq_through(f); return 1;
    }
    double ia0 = 1.0 / na0;
    nb0 *= ia0; nb1 *= ia0; nb2 *= ia0; na1 *= ia0; na2 *= ia0;
    int stable = fabs(na2) < 0.9999999 && fabs(na1) < 1.0 + na2 - 1e-9 &&
                 isfinite(nb0) && isfinite(nb1) && isfinite(nb2) && isfinite(na1) && isfinite(na2);
    if (!stable) { bq_through(f); return 0; }
    f->b0 = nb0; f->b1 = nb1; f->b2 = nb2; f->a1 = na1; f->a2 = na2; f->through = 0;
    return 1;
}

static inline double bq_run(bq *f, double x)
{
    double y = f->b0 * x + f->z1;
    if (!(fabs(y) < 1.0e9)) { f->z1 = f->z2 = 0.0; return fabs(x) < 1.0e9 ? x : 0.0; }
    double n1 = f->b1 * x - f->a1 * y + f->z2;
    double n2 = f->b2 * x - f->a2 * y;
    if (fabs(n1) < 1e-30) n1 = 0.0;
    if (fabs(n2) < 1e-30) n2 = 0.0;
    f->z1 = n1; f->z2 = n2;
    return y;
}

static double bq_mag2(const bq *f, double freq, double fs)
{
    double w = 2.0 * M_PI * freq / fs;
    double c1 = cos(w), s1 = sin(w), c2 = cos(2.0 * w), s2 = sin(2.0 * w);
    double nr = f->b0 + f->b1 * c1 + f->b2 * c2, ni = -(f->b1 * s1 + f->b2 * s2);
    double dr = 1.0 + f->a1 * c1 + f->a2 * c2, di = -(f->a1 * s1 + f->a2 * s2);
    return (nr * nr + ni * ni) / (dr * dr + di * di);
}
static double bq_phase(const bq *f, double freq, double fs)
{
    double w = 2.0 * M_PI * freq / fs;
    double c1 = cos(w), s1 = sin(w), c2 = cos(2.0 * w), s2 = sin(2.0 * w);
    double nr = f->b0 + f->b1 * c1 + f->b2 * c2, ni = -(f->b1 * s1 + f->b2 * s2);
    double dr = 1.0 + f->a1 * c1 + f->a2 * c2, di = -(f->a1 * s1 + f->a2 * s2);
    return atan2(ni, nr) - atan2(di, dr);
}
static double bq_group_delay(const bq *f, double freq, double fs)
{
    double h = maxd(freq * 1e-3, 1e-4);
    double d = bq_phase(f, freq + h, fs) - bq_phase(f, freq - h, fs);
    while (d > M_PI) d -= 2.0 * M_PI;
    while (d < -M_PI) d += 2.0 * M_PI;
    return -d / (2.0 * M_PI * 2.0 * h);
}

/* ======================================================================================= DynamicNormalizer */

#define NORM_SUB 32
typedef struct {
    double fs;
    bq kHpL, kHpR, kShL, kShR;
    double winSlow, winFast, peakRel, winMom;
    double ms, msFast; int primed; int fastSamples;
    double peakEnv, gainDb, gLin;
    double target, maxBoost, maxCut, peakGuard;
} wm_norm;

static void norm_configure(wm_norm *n, const wm_norm_cfg *c)
{
    n->target = clampd(c->target_lufs, -30.0, -8.0);
    n->maxBoost = clampd(c->max_boost_db, 0.0, 12.0);
    n->maxCut = clampd(c->max_cut_db, 0.0, 24.0);
    n->peakGuard = clampd(c->peak_guard_dbfs, -12.0, 0.0);
    bq_config(&n->kHpL, BQ_HPF, n->fs, 38.13, 0.5003, 0.0); bq_copy(&n->kHpR, &n->kHpL);
    bq_config(&n->kShL, BQ_HIGH_SHELF, n->fs, 1681.97, 0.7072, 3.9998); bq_copy(&n->kShR, &n->kShL);
}
static void norm_reset(wm_norm *n)
{
    bq_reset(&n->kHpL); bq_reset(&n->kHpR); bq_reset(&n->kShL); bq_reset(&n->kShR);
    n->ms = n->msFast = 0.0; n->primed = 0; n->peakEnv = 0.0; n->gainDb = 0.0; n->gLin = 1.0; n->fastSamples = (int)n->fs;
}
static void norm_init(wm_norm *n, double fs)
{
    memset(n, 0, sizeof *n);
    n->fs = fs;
    bq_init(&n->kHpL); bq_init(&n->kHpR); bq_init(&n->kShL); bq_init(&n->kShR);
    n->winSlow = smooth_coef(3.0, fs); n->winFast = smooth_coef(0.6, fs);
    n->peakRel = decay_factor(3.0, fs); n->winMom = smooth_coef(0.15, fs);
    n->gLin = 1.0; n->fastSamples = (int)fs;
    wm_norm_cfg d = { 0, -16.0, 6.0, 12.0, -3.0 };
    norm_configure(n, &d);
}
static void norm_track(wm_norm *n) { n->fastSamples = (int)n->fs; n->primed = 0; }

static void norm_process(wm_norm *n, double *L, double *R, int frames)
{
    const double DEAD = 0.7, CUT_RATE = 4.0, BOOST_RATE = 1.5;
    int i = 0;
    while (i < frames) {
        int cnt = frames - i < NORM_SUB ? frames - i : NORM_SUB;
        double peakBlock = 0.0;
        for (int k = i; k < i + cnt; k++) {
            double l = L[k], r = R[k];
            if (fabs(l) > peakBlock) peakBlock = fabs(l);
            if (fabs(r) > peakBlock) peakBlock = fabs(r);
            double wl = bq_run(&n->kShL, bq_run(&n->kHpL, l));
            double wr = bq_run(&n->kShR, bq_run(&n->kHpR, r));
            double p = wl * wl + wr * wr;
            if (!n->primed) { n->ms = p; n->msFast = p; n->primed = 1; }
            n->ms += (p - n->ms) * (n->fastSamples > 0 ? n->winFast : n->winSlow);
            n->msFast += (p - n->msFast) * n->winMom;
            if (n->fastSamples > 0) n->fastSamples--;
        }
        n->peakEnv = maxd(peakBlock, n->peakEnv * pow(n->peakRel, cnt));
        double loud = -0.691 + 10.0 * log10(n->ms + 1e-14);
        double loudM = -0.691 + 10.0 * log10(n->msFast + 1e-14);
        double dt = cnt / n->fs;
        if (loudM > -50.0 && loudM > loud - 6.0) {
            double desired = clampd(n->target - loud, -n->maxCut, n->maxBoost);
            if (n->peakEnv > 1e-6) desired = mind(desired, maxd(0.0, n->peakGuard - lin2db(n->peakEnv)));
            double diff = desired - n->gainDb;
            if (fabs(diff) > DEAD) {
                double boost = n->fastSamples > 0 ? 3.0 : 1.0;
                double maxStep = (diff < 0.0 ? CUT_RATE : BOOST_RATE) * boost * dt;
                double goal = diff > 0.0 ? desired - DEAD * 0.5 : desired + DEAD * 0.5;
                double step = goal - n->gainDb;
                n->gainDb += step > 0.0 ? mind(step, maxStep) : maxd(step, -maxStep);
            }
        }
        double gNew = pow(10.0, n->gainDb / 20.0);
        double st = (gNew - n->gLin) / cnt, g = n->gLin;
        for (int k = i; k < i + cnt; k++) { g += st; L[k] *= g; R[k] *= g; }
        n->gLin = gNew;
        i += cnt;
    }
}

/* ======================================================================================= Harmonic Upscaler (High-Frequency Overtones) */

typedef struct { bq f1, f2; double enbw, power, fast, octave; } band_meter;

static void bm_init(band_meter *m, double fc, double q, double fs)
{
    bq_init(&m->f1); bq_init(&m->f2);
    bq_config(&m->f1, BQ_BPF, fs, fc, q, 0.0); bq_copy(&m->f2, &m->f1);
    int n = 4096; double df = fs / 2.0 / n, acc = 0.0;
    for (int k = 1; k < n; k++) { double m2 = bq_mag2(&m->f1, k * df, fs); acc += m2 * m2 * df; }
    m->enbw = acc; m->power = 0.0; m->fast = 0.0;
    m->octave = log(fc / 1000.0) / log(2.0);
}
static inline double bm_feed(band_meter *m, double x, double slow, double fastc)
{
    double y = bq_run(&m->f2, bq_run(&m->f1, x)), p = y * y;
    m->power += (p - m->power) * slow;
    m->fast += (p - m->fast) * fastc;
    return y;
}
static void bm_reset(band_meter *m) { bq_reset(&m->f1); bq_reset(&m->f2); m->power = 0.0; m->fast = 0.0; }

static const double BW8_Q[4] = { 0.5098, 0.6013, 0.9000, 2.5629 };

typedef struct {
    double fs; int fillCapable;
    band_meter m1, m2, m3, m4, tgt, tgtFill; double xT;
    bq srcHp1, srcHp2, srcLp1, srcLp2, sqHp[4], cutA, cutB;
    bq airHpL[4], airLpL1, airLpL2, airHpR[4], airLpR1, airLpR2, roL, roR;
    wm_rng rngL, rngR; double airBandPower;
    double apw, afs, fsm, fsmDown; int tickN;
    double slopeCoef, slopeFast, missCoef, sibCoefDown, sibCoefUp;
    int cnt; double slopeSm; int slopeInit; int slopeFastLeft; double missSm, sdk, tFill, tAir, gFill, gAir, fbFast, sibBase;
    double amt, airFrac, guard, minSlope, capRms; int rolloffOn; double biasDb;
    double lastFillDb;
} wm_dsee;

static void dsee_configure(wm_dsee *d, const wm_dsee_cfg *c)
{
    double fs = d->fs;
    d->amt = d->fillCapable ? clampd(c->fill_pct, 0.0, 100.0) / 100.0 : 0.0;
    d->airFrac = clampd(c->air_pct, 0.0, 100.0) / 100.0 * 0.5;
    d->guard = clampd(c->sibilance_guard_pct, 0.0, 100.0) / 100.0;
    d->minSlope = clampd(c->min_slope_db_oct, 4.0, 16.0);
    d->capRms = db2lin(clampd(c->max_fill_rms_dbfs, -60.0, -20.0));
    d->rolloffOn = c->gentle_rolloff;
    double cut = clampd(c->cutoff_khz * 1000.0, 13500.0, mind(19000.0, 0.42 * fs));

    bq_config(&d->srcHp1, BQ_HPF, fs, 5500.0, 0.7071, 0); bq_copy(&d->srcHp2, &d->srcHp1);
    bq_config(&d->srcLp1, BQ_LPF, fs, 9000.0, 0.7071, 0); bq_copy(&d->srcLp2, &d->srcLp1);
    for (int k = 0; k < 4; k++) bq_config(&d->sqHp[k], BQ_HPF, fs, 11500.0, BW8_Q[k], 0);
    bq_config(&d->cutA, BQ_LPF, fs, cut, 0.5412, 0);
    bq_config(&d->cutB, BQ_LPF, fs, cut, 1.3066, 0);
    for (int k = 0; k < 4; k++) { bq_config(&d->airHpL[k], BQ_HPF, fs, 13000.0, BW8_Q[k], 0); bq_copy(&d->airHpR[k], &d->airHpL[k]); }
    bq_copy(&d->airLpL1, &d->cutA); bq_copy(&d->airLpL2, &d->cutB);
    bq_copy(&d->airLpR1, &d->cutA); bq_copy(&d->airLpR2, &d->cutB);
    bq_config(&d->roL, BQ_LPF, fs, mind(cut + 2000.0, 0.45 * fs), 0.7071, 0); bq_copy(&d->roR, &d->roL);

    double acc = 0.0; int n = 512; double df = fs / 2.0 / n;
    for (int k = 1; k < n; k++) {
        double f = k * df;
        if (f < 9000.0) continue;
        double h = bq_mag2(&d->airLpL1, f, fs) * bq_mag2(&d->airLpL2, f, fs);
        for (int j = 0; j < 4; j++) h *= bq_mag2(&d->airHpL[j], f, fs);
        double t = bq_mag2(&d->tgt.f1, f, fs);
        acc += h * t * t * df;
    }
    d->airBandPower = maxd(acc / (fs / 2.0), 1e-12);
}

static void dsee_reset(wm_dsee *d)
{
    bm_reset(&d->m1); bm_reset(&d->m2); bm_reset(&d->m3); bm_reset(&d->m4); bm_reset(&d->tgt); bm_reset(&d->tgtFill);
    bq_reset(&d->srcHp1); bq_reset(&d->srcHp2); bq_reset(&d->srcLp1); bq_reset(&d->srcLp2); bq_reset(&d->cutA); bq_reset(&d->cutB);
    for (int k = 0; k < 4; k++) { bq_reset(&d->sqHp[k]); bq_reset(&d->airHpL[k]); bq_reset(&d->airHpR[k]); }
    bq_reset(&d->airLpL1); bq_reset(&d->airLpL2); bq_reset(&d->airLpR1); bq_reset(&d->airLpR2); bq_reset(&d->roL); bq_reset(&d->roR);
    d->fbFast = 0.0; d->sibBase = -1.0;
    d->cnt = 0; d->missSm = 0.0; d->sdk = 1.0; d->tFill = d->tAir = d->gFill = d->gAir = 0.0;
    d->slopeInit = 0;
}

static void dsee_init(wm_dsee *d, double fs)
{
    memset(d, 0, sizeof *d);
    d->fs = fs; d->fillCapable = fs >= 40000.0;
    bm_init(&d->m1, 2500.0, 1.2, fs); bm_init(&d->m2, 4000.0, 1.4, fs); bm_init(&d->m3, 6300.0, 1.6, fs);
    bm_init(&d->m4, 9000.0, 1.8, fs); bm_init(&d->tgt, 15000.0, 4.0, fs); bm_init(&d->tgtFill, 15000.0, 4.0, fs);
    d->xT = d->tgt.octave;
    bq_init(&d->srcHp1); bq_init(&d->srcHp2); bq_init(&d->srcLp1); bq_init(&d->srcLp2); bq_init(&d->cutA); bq_init(&d->cutB);
    for (int k = 0; k < 4; k++) { bq_init(&d->sqHp[k]); bq_init(&d->airHpL[k]); bq_init(&d->airHpR[k]); }
    bq_init(&d->airLpL1); bq_init(&d->airLpL2); bq_init(&d->airLpR1); bq_init(&d->airLpR2); bq_init(&d->roL); bq_init(&d->roR);
    rng_seed(&d->rngL, 0x1234ABCDULL); rng_seed(&d->rngR, 0x7F4A7C15ULL);
    d->airBandPower = 1.0;
    d->apw = smooth_coef(0.040, fs); d->afs = smooth_coef(0.008, fs);
    d->fsm = smooth_coef(0.030, fs); d->fsmDown = smooth_coef(0.0015, fs);
    d->tickN = (int)lround(64.0 * fs / 48000.0); if (d->tickN < 16) d->tickN = 16;
    d->slopeCoef = 1.0 - exp(-d->tickN / (3.0 * fs));
    d->slopeFast = 1.0 - exp(-d->tickN / (0.25 * fs));
    d->missCoef = 1.0 - exp(-d->tickN / (0.15 * fs));
    d->sibCoefDown = 1.0 - exp(-d->tickN / (0.3 * fs));
    d->sibCoefUp = 1.0 - exp(-d->tickN / (8.0 * fs));
    d->slopeSm = -9.0; d->sdk = 1.0; d->sibBase = -1.0; d->biasDb = 0.0; d->lastFillDb = -200.0;
    wm_dsee_cfg dc = { 1, 60.0, 17.0, 25.0, 70.0, 6.0, 0, -34.0 };
    dsee_configure(d, &dc);
}

static void dsee_track(wm_dsee *d) { d->slopeInit = 0; d->slopeFastLeft = (int)(1.0 * d->fs / d->tickN); d->missSm = 0.0; }

static double density_db(const band_meter *m) { return 10.0 * log10(m->power / m->enbw + 1e-20); }
static double sq(double x) { return x * x; }

static void dsee_tick(wm_dsee *d)
{
    double l1 = density_db(&d->m1), l2 = density_db(&d->m2), l3 = density_db(&d->m3), l4 = density_db(&d->m4);
    double x1 = d->m1.octave, x2 = d->m2.octave, x3 = d->m3.octave, x4 = d->m4.octave;
    double xm = 0.25 * (x1 + x2 + x3 + x4), lm = 0.25 * (l1 + l2 + l3 + l4);
    double sxx = sq(x1 - xm) + sq(x2 - xm) + sq(x3 - xm) + sq(x4 - xm);
    double sxy = (x1 - xm) * (l1 - lm) + (x2 - xm) * (l2 - lm) + (x3 - xm) * (l3 - lm) + (x4 - xm) * (l4 - lm);
    double sfit = sxy / sxx, anc;
    double res4 = l4 - (lm + sfit * (x4 - xm));
    if (res4 < -2.5) {
        double xm3 = (x1 + x2 + x3) / 3.0, lm3 = (l1 + l2 + l3) / 3.0;
        double sxx3 = sq(x1 - xm3) + sq(x2 - xm3) + sq(x3 - xm3);
        double sxy3 = (x1 - xm3) * (l1 - lm3) + (x2 - xm3) * (l2 - lm3) + (x3 - xm3) * (l3 - lm3);
        sfit = sxy3 / sxx3;
        double sc = clampd(sfit, -20.0, -d->minSlope);
        anc = 0.5 * ((l2 - sc * x2) + (l3 - sc * x3));
    } else {
        double sc = clampd(sfit, -20.0, -d->minSlope);
        anc = 0.5 * ((l3 - sc * x3) + (l4 - sc * x4));
    }
    if (d->m3.power > 1e-11) {
        if (!d->slopeInit) { d->slopeSm = sfit; d->slopeInit = 1; }
        else {
            double c;
            if (d->slopeFastLeft > 0) { d->slopeFastLeft--; c = d->slopeFast; } else c = d->slopeCoef;
            d->slopeSm += (sfit - d->slopeSm) * c;
        }
    }
    double sc = clampd(d->slopeInit ? 0.5 * (d->slopeSm + sfit) : sfit, -20.0, -d->minSlope);
    double lpred = anc + sc * d->xT - d->biasDb * mind(maxd(-sfit, 0.0), 12.0) / 6.0;
    double ppred = pow(10.0, lpred / 10.0) * d->tgt.enbw;
    double pd = maxd(0.0, 0.7 * ppred - d->tgt.power);
    d->missSm += (pd - d->missSm) * d->missCoef;

    double sgate = mind(1.0, d->m4.power / 5e-7);
    double ratioFast = d->m3.fast / (d->m1.fast + 1e-12);
    double ratioSlow = d->m3.power / (d->m1.power + 1e-12);
    if (d->sibBase < 0.0) d->sibBase = ratioSlow;
    else d->sibBase += (ratioSlow - d->sibBase) * (ratioSlow < d->sibBase ? d->sibCoefDown : d->sibCoefUp);
    double rel = ratioFast / (d->sibBase + 1e-9);
    double dt = 1.0 / (1.0 + maxd(0.0, rel / 1.8 - 1.0) * 2.0 * d->guard);
    d->sdk += (dt - d->sdk) * (dt < d->sdk ? 0.5 : 0.05);

    double want = d->amt * d->missSm;
    double tp = maxd(d->tgtFill.power, d->tgtFill.fast);
    double gF = tp > 1e-18 ? sqrt(want / tp) : 0.0;
    double fbRms = sqrt(d->fbFast);
    if (fbRms > 1e-12) gF = mind(gF, d->capRms / fbRms);
    d->tFill = gF * sgate * d->sdk;
    double gA = sqrt(d->airFrac * want / d->airBandPower);
    gA = mind(gA, d->capRms * 0.5);
    d->tAir = gA * sgate * d->sdk;
    d->lastFillDb = d->tFill > 1e-12 ? 20.0 * log10(d->tFill) : -200.0;
}

static void dsee_process(wm_dsee *d, double *L, double *R, int frames)
{
    for (int i = 0; i < frames; i++) {
        double xl = L[i], xr = R[i];
        if (!finite_small(xl, 64.0) || !finite_small(xr, 64.0)) { xl = 0.0; xr = 0.0; }
        double mid = 0.5 * (xl + xr);
        bm_feed(&d->m1, mid, d->apw, d->afs); bm_feed(&d->m2, mid, d->apw, d->afs);
        bm_feed(&d->m3, mid, d->apw, d->afs); bm_feed(&d->m4, mid, d->apw, d->afs);
        bm_feed(&d->tgt, mid, d->apw, d->afs);
        if (++d->cnt >= d->tickN) { d->cnt = 0; dsee_tick(d); }

        double fill = 0.0, airL = 0.0, airR = 0.0;
        if (d->amt > 0.0) {
            double s = bq_run(&d->srcLp2, bq_run(&d->srcLp1, bq_run(&d->srcHp2, bq_run(&d->srcHp1, mid))));
            s = s * s;
            for (int k = 0; k < 4; k++) s = bq_run(&d->sqHp[k], s);
            s = bq_run(&d->cutB, bq_run(&d->cutA, s));
            bm_feed(&d->tgtFill, s, d->apw, d->afs);
            d->fbFast += (s * s - d->fbFast) * d->afs;
            d->gFill += (d->tFill - d->gFill) * (d->tFill < d->gFill ? d->fsmDown : d->fsm);
            d->gAir += (d->tAir - d->gAir) * (d->tAir < d->gAir ? d->fsmDown : d->fsm);
            fill = s * d->gFill;
            double an = rng_unit_rms(&d->rngL);
            for (int k = 0; k < 4; k++) an = bq_run(&d->airHpL[k], an);
            airL = bq_run(&d->airLpL2, bq_run(&d->airLpL1, an)) * d->gAir;
            an = rng_unit_rms(&d->rngR);
            for (int k = 0; k < 4; k++) an = bq_run(&d->airHpR[k], an);
            airR = bq_run(&d->airLpR2, bq_run(&d->airLpR1, an)) * d->gAir;
        }
        if (d->rolloffOn) { xl = bq_run(&d->roL, xl); xr = bq_run(&d->roR, xr); }
        double ol = xl + fill + airL, orr = xr + fill + airR;
        if (!finite_small(ol, 64.0) || !finite_small(orr, 64.0)) { dsee_reset(d); ol = L[i]; orr = R[i]; }
        L[i] = ol; R[i] = orr;
    }
}

/* ======================================================================================= DC Phase Linearizer */

#define DCPL_MAX 4
static const double DCPL_TABLE[WM_DCPL_COUNT][8] = {
    { 1.4, 0.60, 3.2, 0.65, 0, 0, 0, 0 },                    /* A Low      */
    { 1.6, 0.58, 3.6, 0.62, 8.0, 0.70, 0, 0 },               /* A Standard */
    { 2.0, 0.55, 4.5, 0.60, 10.0, 0.70, 22.0, 0.80 },        /* A High     */
    { 2.6, 0.70, 7.0, 0.75, 0, 0, 0, 0 },                    /* B Low      */
    { 3.2, 0.65, 8.0, 0.70, 18.0, 0.75, 0, 0 },              /* B Standard */
    { 4.0, 0.60, 10.0, 0.65, 22.0, 0.70, 48.0, 0.80 }        /* B High     */
};
static const int DCPL_SECTIONS[WM_DCPL_COUNT] = { 2, 3, 4, 2, 3, 4 };

typedef struct {
    double fs; bq secL[DCPL_MAX], secR[DCPL_MAX]; int sections;
    int pendingMode; double pendingScale; int pendingVersion, appliedVersion, haveApplied;
    int appliedMode; double appliedScale; double fade, fadeStep; int swapping;
} wm_dcpl;

static void dcpl_apply_now(wm_dcpl *p, int mode, double scale)
{
    p->sections = DCPL_SECTIONS[mode];
    for (int i = 0; i < DCPL_MAX; i++) {
        if (i < p->sections) {
            double f = clampd(DCPL_TABLE[mode][2 * i] * scale, 1.0, 0.45 * p->fs);
            double q = clampd(DCPL_TABLE[mode][2 * i + 1], 0.3, 4.0);
            bq_config(&p->secL[i], BQ_ALLPASS, p->fs, f, q, 0.0);
            bq_copy(&p->secR[i], &p->secL[i]);
        } else { bq_through(&p->secL[i]); bq_through(&p->secR[i]); }
        bq_reset(&p->secL[i]); bq_reset(&p->secR[i]);
    }
    p->appliedMode = p->pendingMode = mode;
    p->appliedScale = p->pendingScale = scale;
}
static void dcpl_init(wm_dcpl *p, double fs)
{
    memset(p, 0, sizeof *p);
    p->fs = fs;
    for (int i = 0; i < DCPL_MAX; i++) { bq_init(&p->secL[i]); bq_init(&p->secR[i]); }
    p->fade = 1.0; p->fadeStep = 1.0 / (0.008 * fs);
    dcpl_apply_now(p, WM_DCPL_A_STANDARD, 1.0);
}
static void dcpl_configure(wm_dcpl *p, const wm_dcpl_cfg *c)
{
    double scale = clampd(c->corner_scale_pct, 50.0, 200.0) / 100.0;
    int mode = (c->mode >= 0 && c->mode < WM_DCPL_COUNT) ? c->mode : WM_DCPL_A_STANDARD;
    if (!p->haveApplied) { p->haveApplied = 1; dcpl_apply_now(p, mode, scale); return; }
    if (mode == p->pendingMode && scale == p->pendingScale) return;
    p->pendingMode = mode; p->pendingScale = scale; p->pendingVersion++;
}
static void dcpl_reset(wm_dcpl *p)
{
    for (int i = 0; i < DCPL_MAX; i++) { bq_reset(&p->secL[i]); bq_reset(&p->secR[i]); }
    p->fade = 1.0; p->swapping = 0;
}
static void dcpl_process(wm_dcpl *p, double *L, double *R, int frames)
{
    if (p->pendingVersion != p->appliedVersion) { p->appliedVersion = p->pendingVersion; p->swapping = 1; }
    for (int i = 0; i < frames; i++) {
        if (p->swapping) {
            p->fade -= p->fadeStep;
            if (p->fade <= 0.0) { p->fade = 0.0; dcpl_apply_now(p, p->pendingMode, p->pendingScale); p->swapping = 0; }
        } else if (p->fade < 1.0) { p->fade += p->fadeStep; if (p->fade > 1.0) p->fade = 1.0; }
        double xl = L[i], xr = R[i];
        for (int s = 0; s < p->sections; s++) { xl = bq_run(&p->secL[s], xl); xr = bq_run(&p->secR[s], xr); }
        L[i] = xl * p->fade; R[i] = xr * p->fade;
    }
}

/* ======================================================================================= Vinyl Processor */

/* Analog turntable mechanical resonance & cartridge coloration table */
static const double VIB_FC[7] = { 50.0, 120.0, 175.0, 342.0, 400.0, 632.0, 200.0 };
static const double VIB_GAIN_DB[7] = { 13.0, 6.0, -12.0, -10.0, 5.0, 9.0, 0.0 };
static const double VIB_Q[7] = { 3.0, 9.0, 2.5, 5.0, 9.0, 9.0, 0.7071 };
#define VIB_DELAY_USEC 12000
#define VIB_GAIN_STANDARD_DB (-31.5)
#define VIB_GAIN_SUBTLE_DB (-34.0)
static const double ARM_GAIN_STD[3] = { -36.0, -42.0, -100.0 };
static const double ARM_GAIN_SUBTLE[3] = { -48.0, -54.0, -100.0 };
#define STYLUS_FREQ_HZ 0.70
#define STYLUS_GAIN_STD (-30.0)
#define STYLUS_GAIN_SUBTLE (-42.0)
#define NOISE_GAIN_STD (-30.5)
#define NOISE_GAIN_SUBTLE (-42.5)
#define NOISE_HPF_FC 20.0
#define NOISE_DIP_FC 1200.0
#define NOISE_DIP_Q 0.53
#define NOISE_DIP_BASIC (-5.5)
#define NOISE_DIP_FULL (-7.0)
static const double CART_BASIC_FC_L[3] = { 20.0, 7000.0, 20000.0 };
static const double CART_BASIC_FC_R[3] = { 25.0, 7000.0, 18000.0 };
static const double CART_BASIC_Q[3] = { 0.3, 0.5, 1.0 };
static const double CART_BASIC_GAIN[3] = { 1.0, 1.0, 0.5 };
static const double CART_FULL_FC_L[10] = { 20.0, 37.0, 74.0, 148.0, 296.0, 2500.0, 2875.0, 7000.0, 1000.0, 18000.0 };
static const double CART_FULL_FC_R[10] = { 22.0, 35.0, 70.0, 140.0, 280.0, 2600.0, 3000.0, 6800.0, 1000.0, 17000.0 };
static const double CART_FULL_Q[10] = { 0.8, 4.0, 4.0, 4.0, 4.0, 9.0, 9.0, 3.0, 1.0, 1.0 };
static const double CART_FULL_GAIN[10] = { 0.5, 2.0, 1.5, 1.0, 0.7, 0.2, 0.2, 0.5, 0.0, 1.0 };

#define VINYL_DLEN_MAX 8192   /* >= nextPow2(0.012 * 384000 + 8) */

typedef struct {
    double fs;
    bq vibL[7], vibR[7], cartL[10], cartR[10], noiL[3], noiR[3], clkL[2], clkR[2];
    int dlen, dmask, dsamp, dpos; double dlyL[VINYL_DLEN_MAX], dlyR[VINYL_DLEN_MAX];
    uint32_t lfsrL, lfsrR; wm_rng rng;
    double phA, phB, phM, phS, pop, popPh, popDec;
    double envIn, gg, envRel, gateA, gateR, gateRFast;
    double gVib, gArmA, gArmB, gArmM, gSty, gNz, gOut, mix, ckP, cartComp; int wobAm, gateOn;
} wm_vinyl;

static void vinyl_configure(wm_vinyl *v, const wm_vinyl_cfg *c)
{
    double fs = v->fs;
    int preset = c->preset;
    double vibg = VIB_GAIN_STANDARD_DB; int armOn = 0;
    double arma = ARM_GAIN_STD[0], armb = ARM_GAIN_STD[1], armm = ARM_GAIN_STD[2];
    int styOn = 0; double styg = STYLUS_GAIN_STD;
    int snOn = 0; double sng = NOISE_GAIN_STD, dip = NOISE_DIP_BASIC;
    int cartDetailed = 0; double cartAmt = 1.0, nlpf = 14000.0, ckRate = 0.0;
    if (preset == WM_VINYL_ARM) armOn = 1;
    if (preset == WM_VINYL_TURNTABLE) { armOn = 1; styOn = 1; snOn = 1; dip = NOISE_DIP_FULL; cartDetailed = 1; ckRate = 5.0; }
    if (preset == WM_VINYL_SUBTLE) {
        vibg = VIB_GAIN_SUBTLE_DB; armOn = 1; arma = ARM_GAIN_SUBTLE[0]; armb = ARM_GAIN_SUBTLE[1];
        styOn = 1; styg = STYLUS_GAIN_SUBTLE; snOn = 1; sng = NOISE_GAIN_SUBTLE; dip = NOISE_DIP_FULL;
        cartDetailed = 1; cartAmt = 0.7; nlpf = 9000.0; ckRate = 1.5;
    }
    double ca = cartAmt * clampd(c->cartridge_colour_pct, 0.0, 100.0) / 100.0;
    double tex = c->texture_trim_db;
    v->gVib = db2lin(vibg + c->body_trim_db);
    double ar = armOn ? 1.0 : 0.0;
    v->gArmA = ar * db2lin(arma + tex); v->gArmB = ar * db2lin(armb + tex); v->gArmM = ar * db2lin(armm + tex);
    v->gSty = (styOn ? 1.0 : 0.0) * db2lin(styg + tex);
    v->gNz = (snOn ? 1.0 : 0.0) * db2lin(sng + tex);
    v->gOut = db2lin(c->out_trim_db);
    v->mix = clampd(c->wet_pct, 0.0, 100.0) / 100.0;
    v->ckP = ckRate / fs;
    v->wobAm = !c->arm_additive;
    v->gateOn = c->silence_gate;

    for (int i = 0; i < 7; i++) {
        int type = i == 6 ? (c->body_hpf ? BQ_HPF : BQ_LPF) : BQ_PEAKING;
        bq_config(&v->vibL[i], type, fs, VIB_FC[i], VIB_Q[i], VIB_GAIN_DB[i]);
        bq_copy(&v->vibR[i], &v->vibL[i]);
    }
    for (int i = 0; i < 10; i++) { bq_through(&v->cartL[i]); bq_through(&v->cartR[i]); }
    if (!cartDetailed) {
        for (int i = 0; i < 3; i++) {
            double g = 20.0 * log10(CART_BASIC_GAIN[i]) * ca;
            bq_config(&v->cartL[i], BQ_PEAKING, fs, CART_BASIC_FC_L[i], CART_BASIC_Q[i], g);
            bq_config(&v->cartR[i], BQ_PEAKING, fs, CART_BASIC_FC_R[i], CART_BASIC_Q[i], g);
        }
    } else {
        for (int i = 0; i < 10; i++) {
            if (CART_FULL_GAIN[i] <= 0.0) continue;
            double g = 20.0 * log10(CART_FULL_GAIN[i]) * ca;
            bq_config(&v->cartL[i], BQ_PEAKING, fs, CART_FULL_FC_L[i], CART_FULL_Q[i], g);
            bq_config(&v->cartR[i], BQ_PEAKING, fs, CART_FULL_FC_R[i], CART_FULL_Q[i], g);
        }
    }
    bq_config(&v->noiL[0], BQ_HPF, fs, NOISE_HPF_FC, 0.7071, 0);
    bq_config(&v->noiL[1], BQ_PEAKING, fs, NOISE_DIP_FC, NOISE_DIP_Q, dip);
    bq_config(&v->noiL[2], BQ_LPF, fs, nlpf, 0.7071, 0);
    bq_config(&v->clkL[0], BQ_HPF, fs, 400.0, 0.7071, 0);
    bq_config(&v->clkL[1], BQ_BPF, fs, 3000.0, 0.9, 0);
    for (int i = 0; i < 3; i++) bq_copy(&v->noiR[i], &v->noiL[i]);
    for (int i = 0; i < 2; i++) bq_copy(&v->clkR[i], &v->clkL[i]);

    double pk = -100.0;
    for (int k = 0; k < 48; k++) {
        double f = 20.0 * pow(1000.0, k / 47.0);
        if (f >= 0.45 * fs) continue;
        double p = 1.0;
        for (int s = 0; s < 10; s++) p *= bq_mag2(&v->cartL[s], f, fs);
        double db = 10.0 * log10(maxd(p, 1e-30));
        if (db > pk) pk = db;
    }
    v->cartComp = c->auto_headroom ? db2lin(-mind(maxd(pk, 0.0) * 0.5, 3.0)) : 1.0;
}

static void vinyl_reset(wm_vinyl *v)
{
    for (int i = 0; i < 7; i++) { bq_reset(&v->vibL[i]); bq_reset(&v->vibR[i]); }
    for (int i = 0; i < 10; i++) { bq_reset(&v->cartL[i]); bq_reset(&v->cartR[i]); }
    for (int i = 0; i < 3; i++) { bq_reset(&v->noiL[i]); bq_reset(&v->noiR[i]); }
    for (int i = 0; i < 2; i++) { bq_reset(&v->clkL[i]); bq_reset(&v->clkR[i]); }
    memset(v->dlyL, 0, sizeof v->dlyL); memset(v->dlyR, 0, sizeof v->dlyR);
    v->envIn = 0.0; v->gg = 0.0; v->pop = 0.0;
}

static wm_vinyl_cfg vinyl_default_cfg(void)
{
    wm_vinyl_cfg c; memset(&c, 0, sizeof c);
    c.enabled = 0; c.preset = WM_VINYL_SUBTLE; c.wet_pct = 100.0; c.cartridge_colour_pct = 100.0;
    c.silence_gate = 1; c.auto_headroom = 1;
    return c;
}

static void vinyl_init(wm_vinyl *v, double fs)
{
    memset(v, 0, sizeof *v);
    v->fs = fs;
    for (int i = 0; i < 7; i++) { bq_init(&v->vibL[i]); bq_init(&v->vibR[i]); }
    for (int i = 0; i < 10; i++) { bq_init(&v->cartL[i]); bq_init(&v->cartR[i]); }
    for (int i = 0; i < 3; i++) { bq_init(&v->noiL[i]); bq_init(&v->noiR[i]); }
    for (int i = 0; i < 2; i++) { bq_init(&v->clkL[i]); bq_init(&v->clkR[i]); }
    v->dlen = next_pow2((int)(0.012 * fs) + 8);
    if (v->dlen > VINYL_DLEN_MAX) v->dlen = VINYL_DLEN_MAX;
    v->dmask = v->dlen - 1;
    int ds = (int)(1e-6 * VIB_DELAY_USEC * fs);
    if (ds > v->dlen - 2) ds = v->dlen - 2;
    if (ds < 1) ds = 1;
    v->dsamp = ds;
    v->lfsrL = 0x2B992DDFu; v->lfsrR = 0x1D872B41u;
    rng_seed(&v->rng, 0x51A9ULL);
    v->popDec = decay_factor(0.018, fs);
    v->envRel = decay_factor(0.12, fs);
    v->gateA = smooth_coef(0.01, fs); v->gateR = smooth_coef(0.4, fs); v->gateRFast = smooth_coef(0.03, fs);
    v->gOut = 1.0; v->mix = 1.0; v->cartComp = 1.0; v->wobAm = 1; v->gateOn = 1;
    wm_vinyl_cfg c = vinyl_default_cfg();
    vinyl_configure(v, &c);
}

static inline double mls_step(uint32_t *s)
{
    uint32_t x = *s;
    uint32_t bit = ((x >> 30) ^ (x >> 27)) & 1u;
    x = (x << 1) | bit;
    *s = x;
    return (x & 1u) ? 1.0 : -1.0;
}

static inline double vinyl_crackle(wm_vinyl *v)
{
    if (rng_uniform(&v->rng) < v->ckP) {
        double u = rng_uniform(&v->rng);
        double sgn = rng_uniform(&v->rng) < 0.5 ? -20.0 : 20.0;
        return u * u * sgn * v->gNz;
    }
    return 0.0;
}

static void vinyl_process(wm_vinyl *v, double *L, double *R, int frames)
{
    const double fs = v->fs;
    for (int i = 0; i < frames; i++) {
        double dryL = L[i], dryR = R[i];
        double pkIn = maxd(fabs(dryL), fabs(dryR));
        v->envIn = pkIn > v->envIn ? pkIn : v->envIn * v->envRel;
        double gtar = v->gateOn ? (v->envIn > 0.0001 ? 1.0 : 0.0) : 1.0;
        v->gg += (gtar - v->gg) * (gtar > v->gg ? v->gateA : (v->envIn < 0.00001 ? v->gateRFast : v->gateR));

        v->phA += 10.5 / fs; if (v->phA >= 1.0) v->phA -= 1.0;
        v->phB += 12.5 / fs; if (v->phB >= 1.0) v->phB -= 1.0;
        v->phM += 91.0 / fs; if (v->phM >= 1.0) v->phM -= 1.0;
        double wsum = v->gArmA * sin(2.0 * M_PI * v->phA) + v->gArmB * sin(2.0 * M_PI * v->phB) + v->gArmM * sin(2.0 * M_PI * v->phM);
        double wobm = v->wobAm ? 1.0 + wsum : 1.0;
        double armv = v->wobAm ? 0.0 : wsum * v->gg;

        v->phS += STYLUS_FREQ_HZ / fs;
        if (v->phS >= 1.0) { v->phS -= 1.0; v->pop = 1.0; v->popPh = 0.0; }
        v->pop *= v->popDec;
        v->popPh += 70.0 / fs; if (v->popPh >= 1.0) v->popPh -= 1.0;
        double popv = -v->pop * v->gSty * v->gg * (0.6 * sin(2.0 * M_PI * v->popPh) + 0.4 * rng_unit_rms(&v->rng));

        /* left */
        v->dlyL[v->dpos] = dryL;
        double x = v->dlyL[(v->dpos - v->dsamp) & v->dmask];
        for (int s = 0; s < 7; s++) x = bq_run(&v->vibL[s], x);
        x = dryL + x * v->gVib;
        for (int s = 0; s < 10; s++) x = bq_run(&v->cartL[s], x);
        double cartoL = x * v->cartComp * wobm;
        x = mls_step(&v->lfsrL);
        for (int s = 0; s < 3; s++) x = bq_run(&v->noiL[s], x);
        double nzL = x * v->gNz * v->gg;
        x = vinyl_crackle(v);
        for (int s = 0; s < 2; s++) x = bq_run(&v->clkL[s], x);
        double wetL = cartoL + nzL + x * v->gg + armv + popv;

        /* right */
        v->dlyR[v->dpos] = dryR;
        x = v->dlyR[(v->dpos - v->dsamp) & v->dmask];
        for (int s = 0; s < 7; s++) x = bq_run(&v->vibR[s], x);
        x = dryR + x * v->gVib;
        for (int s = 0; s < 10; s++) x = bq_run(&v->cartR[s], x);
        double cartoR = x * v->cartComp * wobm;
        x = mls_step(&v->lfsrR);
        for (int s = 0; s < 3; s++) x = bq_run(&v->noiR[s], x);
        double nzR = x * v->gNz * v->gg;
        x = vinyl_crackle(v);
        for (int s = 0; s < 2; s++) x = bq_run(&v->clkR[s], x);
        double wetR = cartoR + nzR + x * v->gg + armv + popv;

        double ol = (dryL + v->mix * (wetL - dryL)) * v->gOut;
        double orr = (dryR + v->mix * (wetR - dryR)) * v->gOut;
        if (!finite_small(ol, 8.0) || !finite_small(orr, 8.0)) {
            vinyl_reset(v);
            ol = clampd(dryL, -0.9, 0.9); orr = clampd(dryR, -0.9, 0.9);
        }
        L[i] = ol; R[i] = orr;
        v->dpos = (v->dpos + 1) & v->dmask;
    }
}

/* ======================================================================================= Stage Clarity */

typedef struct {
    double fs;
    bq bassHpL, bassHpR, bassLpL1, bassLpL2, bassLpR1, bassLpR2; double bassBoostLin; int bassOn;
    double env, gSm, envAtk, envRel, gCoef, bassKnee;
    bq cpL[3], cpR[3]; int phaseOn;
    bq sideHp, sideLp; double vptHi, vptLo; int vptOn;
} wm_clear;

static void clear_configure(wm_clear *e, const wm_clear_cfg *c)
{
    double fs = e->fs;
    double b = clampd(c->bass_pct, 0, 100) / 100.0, p = clampd(c->phase_pct, 0, 100) / 100.0, v = clampd(c->vpt_pct, 0, 100) / 100.0;
    e->bassOn = b > 0.0;
    e->bassBoostLin = db2lin(5.5 * b) - 1.0;
    bq_config(&e->bassHpL, BQ_HPF, fs, 22.0, 0.7071, 0); bq_copy(&e->bassHpR, &e->bassHpL);
    bq_config(&e->bassLpL1, BQ_LPF, fs, 110.0, 0.5412, 0); bq_copy(&e->bassLpR1, &e->bassLpL1);
    bq_config(&e->bassLpL2, BQ_LPF, fs, 110.0, 1.3066, 0); bq_copy(&e->bassLpR2, &e->bassLpL2);
    e->phaseOn = p > 0.0;
    bq_config(&e->cpL[0], BQ_PEAKING, fs, 250.0, 0.9, -1.0 * p);
    bq_config(&e->cpL[1], BQ_PEAKING, fs, 3200.0, 0.8, 1.4 * p);
    bq_config(&e->cpL[2], BQ_HIGH_SHELF, fs, 9000.0, 0.7071, 1.0 * p);
    for (int i = 0; i < 3; i++) bq_copy(&e->cpR[i], &e->cpL[i]);
    e->vptOn = v > 0.0; e->vptHi = 0.45 * v; e->vptLo = 0.40 * v;
    bq_config(&e->sideHp, BQ_HPF, fs, 220.0, 0.7071, 0);
    bq_config(&e->sideLp, BQ_LPF, fs, 120.0, 0.7071, 0);
}
static void clear_reset(wm_clear *e)
{
    bq_reset(&e->bassHpL); bq_reset(&e->bassHpR); bq_reset(&e->bassLpL1); bq_reset(&e->bassLpL2); bq_reset(&e->bassLpR1); bq_reset(&e->bassLpR2);
    for (int i = 0; i < 3; i++) { bq_reset(&e->cpL[i]); bq_reset(&e->cpR[i]); }
    bq_reset(&e->sideHp); bq_reset(&e->sideLp);
    e->env = 0.0; e->gSm = 1.0;
}
static void clear_init(wm_clear *e, double fs)
{
    memset(e, 0, sizeof *e);
    e->fs = fs;
    bq_init(&e->bassHpL); bq_init(&e->bassHpR); bq_init(&e->bassLpL1); bq_init(&e->bassLpL2); bq_init(&e->bassLpR1); bq_init(&e->bassLpR2);
    for (int i = 0; i < 3; i++) { bq_init(&e->cpL[i]); bq_init(&e->cpR[i]); }
    bq_init(&e->sideHp); bq_init(&e->sideLp);
    e->gSm = 1.0; e->envAtk = smooth_coef(0.004, fs); e->envRel = decay_factor(0.060, fs); e->gCoef = smooth_coef(0.040, fs);
    e->bassKnee = 0.30;
    wm_clear_cfg c = { 0, 50.0, 50.0, 40.0 };
    clear_configure(e, &c);
}
static void clear_process(wm_clear *e, double *L, double *R, int frames)
{
    for (int i = 0; i < frames; i++) {
        double l = L[i], r = R[i];
        if (e->phaseOn) for (int s = 0; s < 3; s++) { l = bq_run(&e->cpL[s], l); r = bq_run(&e->cpR[s], r); }
        if (e->bassOn) {
            double lowL = bq_run(&e->bassLpL2, bq_run(&e->bassLpL1, bq_run(&e->bassHpL, l)));
            double lowR = bq_run(&e->bassLpR2, bq_run(&e->bassLpR1, bq_run(&e->bassHpR, r)));
            double pk = maxd(fabs(lowL), fabs(lowR));
            e->env = pk > e->env ? e->env + (pk - e->env) * e->envAtk : e->env * e->envRel;
            double k = e->env / e->bassKnee, target = 1.0 / (1.0 + k * k);
            e->gSm += (target - e->gSm) * e->gCoef;
            double add = e->bassBoostLin * e->gSm;
            l += lowL * add; r += lowR * add;
        }
        if (e->vptOn) {
            double m = 0.5 * (l + r), s = 0.5 * (l - r);
            double sh = bq_run(&e->sideHp, s), sl = bq_run(&e->sideLp, s);
            double s2 = s + e->vptHi * sh - e->vptLo * sl;
            l = m + s2; r = m - s2;
        }
        if (!finite_small(l, 64.0) || !finite_small(r, 64.0)) { clear_reset(e); l = 0.0; r = 0.0; }
        L[i] = l; R[i] = r;
    }
}

/* ======================================================================================= 10-band EQ + signature */

#define EQ_BANDS 10
#define EQ_MAX_TUNING 5
static const double EQ_CENTERS[EQ_BANDS] = { 31.25, 62.5, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0 };
#define EQ_Q_OCTAVE 1.4142
typedef struct { int type; double freq, q, gain; } tuning_band;
static const tuning_band TUNING[WM_SIG_COUNT][EQ_MAX_TUNING] = {
    { { BQ_LOW_SHELF, 90.0, 0.7071, 1.2 }, { BQ_PEAKING, 250.0, 0.9, 0.6 }, { BQ_PEAKING, 3200.0, 1.0, -0.8 }, { BQ_HIGH_SHELF, 9000.0, 0.7071, 0.8 }, { BQ_THROUGH, 0, 0, 0 } },
    { { BQ_LOW_SHELF, 70.0, 0.7071, 2.5 }, { BQ_PEAKING, 200.0, 0.9, 1.0 }, { BQ_PEAKING, 3500.0, 1.0, -1.0 }, { BQ_HIGH_SHELF, 8000.0, 0.7071, -1.5 }, { BQ_THROUGH, 0, 0, 0 } },
    { { BQ_LOW_SHELF, 100.0, 0.7071, -0.5 }, { BQ_PEAKING, 3500.0, 1.0, 1.2 }, { BQ_HIGH_SHELF, 6000.0, 0.7071, 2.0 }, { BQ_THROUGH, 0, 0, 0 }, { BQ_THROUGH, 0, 0, 0 } },
    { { BQ_THROUGH, 0, 0, 0 }, { BQ_THROUGH, 0, 0, 0 }, { BQ_THROUGH, 0, 0, 0 }, { BQ_THROUGH, 0, 0, 0 }, { BQ_THROUGH, 0, 0, 0 } }
};

typedef struct {
    double fs; bq fl[EQ_BANDS + EQ_MAX_TUNING], fr[EQ_BANDS + EQ_MAX_TUNING];
    int active[EQ_BANDS + EQ_MAX_TUNING]; int activeCount; double preamp, preampDb; int flat;
} wm_eq;

static void eq_configure(wm_eq *q, const wm_eq_cfg *c)
{
    int total = EQ_BANDS + EQ_MAX_TUNING;
    for (int i = 0; i < total; i++) { bq_through(&q->fl[i]); bq_through(&q->fr[i]); }
    q->activeCount = 0;
    for (int b = 0; b < EQ_BANDS; b++) {
        double g = clampd(c->bands_db[b], -12.0, 12.0);
        if (fabs(g) < 0.01) continue;
        if (bq_config(&q->fl[b], BQ_PEAKING, q->fs, EQ_CENTERS[b], EQ_Q_OCTAVE, g)) { bq_copy(&q->fr[b], &q->fl[b]); q->active[q->activeCount++] = b; }
    }
    double amount = clampd(c->signature_amount_pct, 0.0, 100.0) / 100.0;
    int sig = (c->signature >= 0 && c->signature < WM_SIG_COUNT) ? c->signature : WM_SIG_NEUTRAL;
    for (int t = 0; t < EQ_MAX_TUNING; t++) {
        const tuning_band *tb = &TUNING[sig][t];
        if (tb->type == BQ_THROUGH) continue;
        double g = tb->gain * amount;
        if (fabs(g) < 0.01) continue;
        int idx = EQ_BANDS + t;
        if (bq_config(&q->fl[idx], tb->type, q->fs, tb->freq, tb->q, g)) { bq_copy(&q->fr[idx], &q->fl[idx]); q->active[q->activeCount++] = idx; }
    }
    double peak = 0.0;
    if (c->auto_preamp && q->activeCount > 0) {
        for (int k = 0; k < 96; k++) {
            double f = 20.0 * pow(1000.0, k / 95.0);
            if (f >= 0.45 * q->fs) break;
            double p = 1.0;
            for (int a = 0; a < q->activeCount; a++) p *= bq_mag2(&q->fl[q->active[a]], f, q->fs);
            double db = 10.0 * log10(maxd(p, 1e-30));
            if (db > peak) peak = db;
        }
    }
    q->preampDb = -peak;
    q->preamp = db2lin(q->preampDb);
    q->flat = q->activeCount == 0;
}
static void eq_reset(wm_eq *q) { for (int i = 0; i < EQ_BANDS + EQ_MAX_TUNING; i++) { bq_reset(&q->fl[i]); bq_reset(&q->fr[i]); } }
static void eq_init(wm_eq *q, double fs)
{
    memset(q, 0, sizeof *q);
    q->fs = fs;
    for (int i = 0; i < EQ_BANDS + EQ_MAX_TUNING; i++) { bq_init(&q->fl[i]); bq_init(&q->fr[i]); }
    wm_eq_cfg c; memset(&c, 0, sizeof c); c.enabled = 1; c.signature = WM_SIG_NEUTRAL; c.signature_amount_pct = 100.0; c.auto_preamp = 1;
    eq_configure(q, &c);
}
static void eq_process(wm_eq *q, double *L, double *R, int frames)
{
    if (q->flat) return;
    int n = q->activeCount;
    for (int i = 0; i < frames; i++) {
        double l = L[i] * q->preamp, r = R[i] * q->preamp;
        for (int a = 0; a < n; a++) { int idx = q->active[a]; l = bq_run(&q->fl[idx], l); r = bq_run(&q->fr[idx], r); }
        L[i] = l; R[i] = r;
    }
}

/* ======================================================================================= True-peak limiter */

#define LIM_MAX_LOOK 2048
#define LIM_RING 4096       /* nextPow2(MAX_LOOK + 256) */
#define LIM_NRING 4096      /* nextPow2(MAX_LOOK + 8)   */
#define LIM_TAPS 48
#define LIM_TAPS2 96
#define LIM_MARGIN1 0.2
#define LIM_MARGIN2 0.3

typedef struct {
    int nTaps; double taps[3][LIM_TAPS2]; double skipFactor;
    double histL[LIM_RING], histR[LIM_RING]; int w;
    int look;
    long long dqIdx[LIM_NRING]; double dqVal[LIM_NRING]; long long dqHead, dqTail;
    double hmRing[LIM_NRING]; double hmSum; long long seq; double prevRaw, relG; int resync, quiet;
    double detectLin, relCoef, minGain;
} lim_core;

static void core_init(lim_core *c, int nTaps, double beta)
{
    memset(c, 0, sizeof *c);
    c->nTaps = nTaps; c->look = 72; c->prevRaw = 1.0; c->relG = 1.0; c->quiet = nTaps;
    c->detectLin = 1.0; c->relCoef = 0.001; c->minGain = 1.0;
    double i0b = bessel_i0(beta), leb = 1.0;
    for (int ph = 1; ph <= 3; ph++) {
        double sum = 0.0, *t = c->taps[ph - 1];
        for (int j = 0; j < nTaps; j++) {
            double tt = (double)(j - (nTaps / 2 - 1)) - ph / 4.0;
            double r = tt / (nTaps / 2.0);
            double win = fabs(r) >= 1.0 ? 0.0 : bessel_i0(beta * sqrt(1.0 - r * r)) / i0b;
            t[j] = sinc(tt) * win;
            sum += t[j];
        }
        double abssum = 0.0;
        for (int j = 0; j < nTaps; j++) { t[j] /= sum; abssum += fabs(t[j]); }
        leb = maxd(leb, abssum);
    }
    c->skipFactor = 1.0 / leb;
}
static int core_latency(const lim_core *c) { return c->look + c->nTaps / 2 - 1; }
static void core_reset_look(lim_core *c)
{
    for (int i = 0; i < LIM_NRING; i++) c->hmRing[i] = 1.0;
    c->dqHead = c->dqTail = 0; c->hmSum = c->look; c->seq = 0; c->prevRaw = 1.0; c->relG = 1.0; c->resync = 0; c->quiet = c->nTaps;
}
static void core_reset(lim_core *c) { memset(c->histL, 0, sizeof c->histL); memset(c->histR, 0, sizeof c->histR); c->w = 0; core_reset_look(c); }

static void core_process(lim_core *c, double *left, double *right, int frames, int enabled)
{
    const int Lk = c->look, half = c->nTaps / 2, nT = c->nTaps;
    const int rm = LIM_RING - 1; const long long nm = LIM_NRING - 1;
    const double skipThr = c->detectLin * c->skipFactor;
    for (int i = 0; i < frames; i++) {
        double xl = left[i], xr = right[i];
        if (!finite_small(xl, 1.0e6) || !finite_small(xr, 1.0e6)) { xl = 0.0; xr = 0.0; }
        c->histL[c->w] = xl; c->histR[c->w] = xr;
        double a0 = maxd(fabs(xl), fabs(xr));
        if (a0 >= skipThr) c->quiet = 0; else if (c->quiet < nT) c->quiet++;

        double raw = 1.0;
        if (enabled && c->quiet < nT) {
            double pk = 0.0; int base = c->w - (nT - 1);
            for (int ph = 0; ph < 3; ph++) {
                const double *t = c->taps[ph];
                double accL = 0.0, accR = 0.0; int idx = base;
                for (int j = 0; j < nT; j++) { int ix = idx & rm; accL += c->histL[ix] * t[j]; accR += c->histR[ix] * t[j]; idx++; }
                double a = maxd(fabs(accL), fabs(accR));
                if (a > pk) pk = a;
            }
            int s0 = (c->w - half) & rm, s1 = (c->w - half + 1) & rm;
            pk = maxd(pk, maxd(maxd(fabs(c->histL[s0]), fabs(c->histR[s0])), maxd(fabs(c->histL[s1]), fabs(c->histR[s1]))));
            if (pk > c->detectLin) raw = c->detectLin / pk;
        }
        double need = mind(c->prevRaw, raw);
        c->prevRaw = raw;

        long long k = c->seq;
        while (c->dqTail > c->dqHead && c->dqVal[(c->dqTail - 1) & nm] >= need) c->dqTail--;
        int ti = (int)(c->dqTail & nm);
        c->dqIdx[ti] = k; c->dqVal[ti] = need; c->dqTail++;
        while (c->dqIdx[c->dqHead & nm] <= k - Lk) c->dqHead++;
        double hm = c->dqVal[c->dqHead & nm];

        int slot = (int)(k & nm), oldSlot = (int)((k - Lk) & nm);
        c->hmSum += hm - c->hmRing[oldSlot];
        c->hmRing[slot] = hm;
        c->seq = k + 1;
        if (++c->resync >= 65536) {
            c->resync = 0; double s = 0.0;
            for (int j = 0; j < Lk; j++) s += c->hmRing[(k - j) & nm];
            c->hmSum = s;
        }
        double gsm = mind(1.0, c->hmSum / Lk);
        c->relG = mind(gsm, c->relG + (1.0 - c->relG) * c->relCoef);

        int outIx = (c->w - (half - 1) - (Lk - 1) - 1) & rm;
        left[i] = c->histL[outIx] * c->relG;
        right[i] = c->histR[outIx] * c->relG;
        if (c->relG < c->minGain) c->minGain = c->relG;
        c->w = (c->w + 1) & rm;
    }
}

typedef struct { double fs; lim_core core1, core2; int enabled; double ceilingLin, grDb; int latency; } wm_lim;

static void lim_configure(wm_lim *l, const wm_lim_cfg *c)
{
    l->enabled = c->enabled;
    double ceilDb = clampd(c->ceiling_dbfs, -12.0, 0.0);
    l->ceilingLin = db2lin(ceilDb);
    double rel = smooth_coef(clampd(c->release_ms, 5.0, 2000.0) * 0.001, l->fs);
    int look1 = (int)clampd(c->lookahead_ms * 0.001 * l->fs, 8.0, (double)LIM_MAX_LOOK);
    int look2 = (int)(look1 * 0.4); if (look2 < 8) look2 = 8;
    int changed = l->core1.look != look1 || l->latency == 0;
    l->core1.look = look1; l->core1.detectLin = l->ceilingLin * db2lin(-LIM_MARGIN1); l->core1.relCoef = rel;
    l->core2.look = look2; l->core2.detectLin = l->ceilingLin * db2lin(-LIM_MARGIN2); l->core2.relCoef = rel;
    l->latency = core_latency(&l->core1) + core_latency(&l->core2);
    if (changed) { core_reset_look(&l->core1); core_reset_look(&l->core2); }
}
static void lim_init(wm_lim *l, double fs)
{
    memset(l, 0, sizeof *l);
    l->fs = fs;
    core_init(&l->core1, LIM_TAPS, 6.0);
    core_init(&l->core2, LIM_TAPS2, 3.5);
    l->enabled = 1; l->ceilingLin = db2lin(-1.5);
    wm_lim_cfg c = { 1, -1.5, 1.5, 80.0 };
    lim_configure(l, &c);
}
static void lim_reset(wm_lim *l) { core_reset(&l->core1); core_reset(&l->core2); }
static void lim_process(wm_lim *l, double *L, double *R, int frames)
{
    core_process(&l->core1, L, R, frames, l->enabled);
    core_process(&l->core2, L, R, frames, l->enabled);
    double c = l->enabled ? l->ceilingLin : 1.0e6;
    for (int i = 0; i < frames; i++) { L[i] = clampd(L[i], -c, c); R[i] = clampd(R[i], -c, c); }
    l->grDb = lin2db(mind(l->core1.minGain, l->core2.minGain));
    l->core1.minGain = 1.0; l->core2.minGain = 1.0;
}

/* ======================================================================================= configs / presets */

const char *const wm_signature_names[WM_SIG_COUNT] = { "gold", "warm_midnight", "bright_dawn", "neutral" };
const char *const wm_dcpl_names[WM_DCPL_COUNT] = { "a_low", "a_standard", "a_high", "b_low", "b_standard", "b_high" };
const char *const wm_vinyl_names[WM_VINYL_COUNT] = { "standard", "arm", "turntable", "subtle" };

void wm_config_default(wm_config *c)
{
    memset(c, 0, sizeof *c);
    c->direct_source = 0;
    c->norm.enabled = 0; c->norm.target_lufs = -16.0; c->norm.max_boost_db = 6.0; c->norm.max_cut_db = 12.0; c->norm.peak_guard_dbfs = -3.0;
    c->dsee.enabled = 1; c->dsee.fill_pct = 60.0; c->dsee.cutoff_khz = 17.0; c->dsee.air_pct = 25.0;
    c->dsee.sibilance_guard_pct = 70.0; c->dsee.min_slope_db_oct = 6.0; c->dsee.gentle_rolloff = 0; c->dsee.max_fill_rms_dbfs = -34.0;
    c->dcpl.enabled = 1; c->dcpl.mode = WM_DCPL_A_STANDARD; c->dcpl.corner_scale_pct = 100.0;
    c->vinyl = vinyl_default_cfg();
    c->clear.enabled = 0; c->clear.bass_pct = 50.0; c->clear.phase_pct = 50.0; c->clear.vpt_pct = 40.0;
    c->eq.enabled = 1; c->eq.signature = WM_SIG_NEUTRAL; c->eq.signature_amount_pct = 100.0; c->eq.auto_preamp = 1;
    c->lim.enabled = 1; c->lim.ceiling_dbfs = -1.5; c->lim.lookahead_ms = 1.5; c->lim.release_ms = 80.0;
    c->out_trim_db = 0.0;
}

void wm_preset_direct(wm_config *c) { wm_config_default(c); c->direct_source = 1; }

void wm_preset_flat(wm_config *c)
{
    wm_config_default(c);
    c->norm.enabled = 0; c->dsee.enabled = 0; c->dcpl.enabled = 0; c->vinyl.enabled = 0; c->clear.enabled = 0; c->eq.enabled = 0;
}

void wm_preset_signature(wm_config *c, wm_signature s)
{
    wm_config_default(c);
    c->clear.enabled = 0;
    c->eq.signature = s;
    switch (s) {
    case WM_SIG_GOLD_BRASS:
        c->dsee.fill_pct = 55.0; c->dsee.cutoff_khz = 17.0; c->dsee.air_pct = 20.0; c->dcpl.mode = WM_DCPL_A_STANDARD; break;
    case WM_SIG_WARM_MIDNIGHT:
        c->dsee.fill_pct = 40.0; c->dsee.cutoff_khz = 16.0; c->dsee.air_pct = 15.0; c->dcpl.mode = WM_DCPL_A_HIGH; break;
    case WM_SIG_BRIGHT_DAWN:
        c->dsee.fill_pct = 75.0; c->dsee.cutoff_khz = 18.0; c->dsee.air_pct = 35.0; c->dsee.sibilance_guard_pct = 85.0;
        c->dcpl.mode = WM_DCPL_B_LOW; break;
    default:
        c->eq.signature = WM_SIG_NEUTRAL; c->dsee.fill_pct = 50.0; c->dcpl.mode = WM_DCPL_A_LOW; break;
    }
}

void wm_preset_airpods_ytm(wm_config *c)
{
    static const double bands[10] = { 0.5, 0.5, 0.3, 0, 0, 0, -0.3, -0.5, 0, 0 };
    wm_config_default(c);
    c->norm.enabled = 1; c->norm.target_lufs = -16.0; c->norm.max_boost_db = 6.0; c->norm.max_cut_db = 12.0; c->norm.peak_guard_dbfs = -3.0;
    c->dsee.enabled = 1; c->dsee.fill_pct = 55.0; c->dsee.cutoff_khz = 17.0; c->dsee.air_pct = 20.0; c->dsee.sibilance_guard_pct = 80.0;
    c->dsee.min_slope_db_oct = 6.0; c->dsee.gentle_rolloff = 0; c->dsee.max_fill_rms_dbfs = -36.0;
    c->dcpl.enabled = 1; c->dcpl.mode = WM_DCPL_A_STANDARD;
    c->vinyl.enabled = 0; c->vinyl.preset = WM_VINYL_SUBTLE;
    c->clear.enabled = 0;
    c->eq.enabled = 1; memcpy(c->eq.bands_db, bands, sizeof bands); c->eq.signature = WM_SIG_GOLD_BRASS; c->eq.auto_preamp = 1;
    c->lim.enabled = 1; c->lim.ceiling_dbfs = -1.5; c->lim.lookahead_ms = 1.5; c->lim.release_ms = 80.0;
}

int wm_preset_by_name(wm_config *c, const char *n)
{
    if (!strcmp(n, "direct") || !strcmp(n, "directsource")) wm_preset_direct(c);
    else if (!strcmp(n, "flat")) wm_preset_flat(c);
    else if (!strcmp(n, "gold")) wm_preset_signature(c, WM_SIG_GOLD_BRASS);
    else if (!strcmp(n, "warm") || !strcmp(n, "warm_midnight")) wm_preset_signature(c, WM_SIG_WARM_MIDNIGHT);
    else if (!strcmp(n, "bright") || !strcmp(n, "bright_dawn")) wm_preset_signature(c, WM_SIG_BRIGHT_DAWN);
    else if (!strcmp(n, "neutral")) wm_preset_signature(c, WM_SIG_NEUTRAL);
    else if (!strcmp(n, "airpods") || !strcmp(n, "airpods_ytm")) wm_preset_airpods_ytm(c);
    else return -1;
    return 0;
}

/* ======================================================================================= chain */

#define CHUNK 512
enum { ST_NORM, ST_UPSCALER, ST_DCPL, ST_VINYL, ST_CLEAR, ST_EQ, ST_COUNT };

struct wm_chain {
    int sr; double fs;
    wm_norm norm; wm_dsee dsee; wm_dcpl dcpl; wm_vinyl vinyl; wm_clear clear; wm_eq eq; wm_lim lim;
    /* parameter-change cross-fade (C port addition): the previous instance keeps running for 10 ms */
    wm_vinyl vinyl_old; wm_clear clear_old; wm_eq eq_old; double xf[ST_COUNT];
    double mix[ST_COUNT];
    double l[CHUNK], r[CHUNK], dryL[CHUNK], dryR[CHUNK], oL[CHUNK], oR[CHUNK];
    double rampStep;
    wm_config pending, applied; int haveApplied; int wasDirect; int trackFlag;
    double trimLin;
};

wm_chain *wm_chain_create(int sample_rate, const wm_config *initial)
{
    if (sample_rate < 8000 || sample_rate > 384000) return NULL;
    wm_chain *ch = (wm_chain *)calloc(1, sizeof *ch);
    if (!ch) return NULL;
    ch->sr = sample_rate; ch->fs = sample_rate;
    norm_init(&ch->norm, ch->fs); dsee_init(&ch->dsee, ch->fs); dcpl_init(&ch->dcpl, ch->fs);
    vinyl_init(&ch->vinyl, ch->fs); clear_init(&ch->clear, ch->fs); eq_init(&ch->eq, ch->fs); lim_init(&ch->lim, ch->fs);
    ch->rampStep = 1.0 / (0.010 * ch->fs);
    if (initial) memcpy(&ch->pending, initial, sizeof ch->pending); else wm_preset_airpods_ytm(&ch->pending);
    ch->trimLin = 1.0;
    return ch;
}
void wm_chain_destroy(wm_chain *ch) { free(ch); }
void wm_chain_set_config(wm_chain *ch, const wm_config *c) { memcpy(&ch->pending, c, sizeof ch->pending); }
const wm_config *wm_chain_config(const wm_chain *ch) { return &ch->pending; }
void wm_chain_track_changed(wm_chain *ch) { ch->trackFlag = 1; }

void wm_chain_reset(wm_chain *ch)
{
    norm_reset(&ch->norm); dsee_reset(&ch->dsee); dcpl_reset(&ch->dcpl); vinyl_reset(&ch->vinyl);
    clear_reset(&ch->clear); eq_reset(&ch->eq); lim_reset(&ch->lim);
    for (int i = 0; i < ST_COUNT; i++) { ch->mix[i] = 0.0; ch->xf[i] = 0.0; }
}

int wm_chain_latency(const wm_chain *ch) { return ch->pending.direct_source ? 0 : ch->lim.latency; }

#define CHANGED(field) (!ch->haveApplied || memcmp(&a->field, &cfg->field, sizeof cfg->field) != 0)

static void chain_prepare(wm_chain *ch)
{
    const wm_config *cfg = &ch->pending, *a = &ch->applied;
    if (ch->wasDirect) { ch->wasDirect = 0; wm_chain_reset(ch); ch->haveApplied = 0; }
    if (!ch->haveApplied || memcmp(a, cfg, sizeof *cfg) != 0) {
        if (CHANGED(norm)) norm_configure(&ch->norm, &cfg->norm);
        if (CHANGED(dsee)) dsee_configure(&ch->dsee, &cfg->dsee);
        if (CHANGED(dcpl)) dcpl_configure(&ch->dcpl, &cfg->dcpl);
        if (CHANGED(vinyl)) {
            if (ch->haveApplied && ch->mix[ST_VINYL] > 0.0) { memcpy(&ch->vinyl_old, &ch->vinyl, sizeof ch->vinyl); ch->xf[ST_VINYL] = 1.0; }
            vinyl_configure(&ch->vinyl, &cfg->vinyl);
        }
        if (CHANGED(clear)) {
            if (ch->haveApplied && ch->mix[ST_CLEAR] > 0.0) { memcpy(&ch->clear_old, &ch->clear, sizeof ch->clear); ch->xf[ST_CLEAR] = 1.0; }
            clear_configure(&ch->clear, &cfg->clear);
        }
        if (CHANGED(eq)) {
            if (ch->haveApplied && ch->mix[ST_EQ] > 0.0) { memcpy(&ch->eq_old, &ch->eq, sizeof ch->eq); ch->xf[ST_EQ] = 1.0; }
            eq_configure(&ch->eq, &cfg->eq);
        }
        if (CHANGED(lim)) lim_configure(&ch->lim, &cfg->lim);
        if (CHANGED(out_trim_db)) ch->trimLin = db2lin(clampd(cfg->out_trim_db, -12.0, 6.0));
        if (!ch->haveApplied) {
            ch->mix[ST_NORM] = cfg->norm.enabled ? 1.0 : 0.0;
            ch->mix[ST_UPSCALER] = cfg->dsee.enabled ? 1.0 : 0.0;
            ch->mix[ST_DCPL] = cfg->dcpl.enabled ? 1.0 : 0.0;
            ch->mix[ST_VINYL] = cfg->vinyl.enabled ? 1.0 : 0.0;
            ch->mix[ST_CLEAR] = cfg->clear.enabled ? 1.0 : 0.0;
            ch->mix[ST_EQ] = cfg->eq.enabled ? 1.0 : 0.0;
        }
        memcpy(&ch->applied, cfg, sizeof *cfg);
        ch->haveApplied = 1;
    }
    if (ch->trackFlag) { ch->trackFlag = 0; norm_track(&ch->norm); dsee_track(&ch->dsee); }
}

static void stage_proc_old(wm_chain *ch, int st, double *L, double *R, int n)
{
    switch (st) {
    case ST_VINYL: vinyl_process(&ch->vinyl_old, L, R, n); break;
    case ST_CLEAR: clear_process(&ch->clear_old, L, R, n); break;
    case ST_EQ: eq_process(&ch->eq_old, L, R, n); break;
    default: break;
    }
}

static void stage_proc_cur(wm_chain *ch, int st, double *L, double *R, int n);

/* runs a stage; while a parameter change is fading (xf > 0) the old instance runs in parallel */
static void stage_proc(wm_chain *ch, int st, double *L, double *R, int n)
{
    double x = ch->xf[st];
    if (x <= 0.0) { stage_proc_cur(ch, st, L, R, n); return; }
    memcpy(ch->oL, L, n * sizeof(double)); memcpy(ch->oR, R, n * sizeof(double));
    stage_proc_old(ch, st, ch->oL, ch->oR, n);
    stage_proc_cur(ch, st, L, R, n);
    for (int i = 0; i < n; i++) {
        x -= ch->rampStep; if (x < 0.0) x = 0.0;
        L[i] += x * (ch->oL[i] - L[i]);
        R[i] += x * (ch->oR[i] - R[i]);
    }
    ch->xf[st] = x;
}

static void stage_proc_cur(wm_chain *ch, int st, double *L, double *R, int n)
{
    switch (st) {
    case ST_NORM: norm_process(&ch->norm, L, R, n); break;
    case ST_UPSCALER: dsee_process(&ch->dsee, L, R, n); break;
    case ST_DCPL: dcpl_process(&ch->dcpl, L, R, n); break;
    case ST_VINYL: vinyl_process(&ch->vinyl, L, R, n); break;
    case ST_CLEAR: clear_process(&ch->clear, L, R, n); break;
    default: eq_process(&ch->eq, L, R, n); break;
    }
}
static void stage_reset(wm_chain *ch, int st)
{
    switch (st) {
    case ST_NORM: norm_reset(&ch->norm); break;
    case ST_UPSCALER: dsee_reset(&ch->dsee); break;
    case ST_DCPL: dcpl_reset(&ch->dcpl); break;
    case ST_VINYL: vinyl_reset(&ch->vinyl); break;
    case ST_CLEAR: clear_reset(&ch->clear); break;
    default: eq_reset(&ch->eq); break;
    }
}

static void stage(wm_chain *ch, int st, int enabled, int n)
{
    double target = enabled ? 1.0 : 0.0, m = ch->mix[st];
    if (m == 0.0 && target == 0.0) return;
    if (m == 1.0 && target == 1.0) { stage_proc(ch, st, ch->l, ch->r, n); return; }
    if (m == 0.0) { stage_reset(ch, st); ch->xf[st] = 0.0; }
    memcpy(ch->dryL, ch->l, n * sizeof(double));
    memcpy(ch->dryR, ch->r, n * sizeof(double));
    stage_proc(ch, st, ch->l, ch->r, n);
    int up = target > m;
    for (int i = 0; i < n; i++) {
        if (up) { m += ch->rampStep; if (m > 1.0) m = 1.0; } else { m -= ch->rampStep; if (m < 0.0) m = 0.0; }
        ch->l[i] = ch->dryL[i] + m * (ch->l[i] - ch->dryL[i]);
        ch->r[i] = ch->dryR[i] + m * (ch->r[i] - ch->dryR[i]);
    }
    ch->mix[st] = m;
}

static void chain_run(wm_chain *ch, int n)
{
    const wm_config *cfg = &ch->pending;
    stage(ch, ST_NORM, cfg->norm.enabled, n);
    stage(ch, ST_UPSCALER, cfg->dsee.enabled, n);
    stage(ch, ST_DCPL, cfg->dcpl.enabled, n);
    stage(ch, ST_VINYL, cfg->vinyl.enabled, n);
    stage(ch, ST_CLEAR, cfg->clear.enabled, n);
    stage(ch, ST_EQ, cfg->eq.enabled, n);
    if (ch->trimLin != 1.0) for (int i = 0; i < n; i++) { ch->l[i] *= ch->trimLin; ch->r[i] *= ch->trimLin; }
    lim_process(&ch->lim, ch->l, ch->r, n);
}

void wm_chain_process_f32(wm_chain *ch, float *buf, int frames)
{
    if (ch->pending.direct_source) { ch->wasDirect = 1; return; }
    chain_prepare(ch);
    int done = 0;
    while (done < frames) {
        int n = frames - done < CHUNK ? frames - done : CHUNK;
        float *p = buf + 2 * done;
        for (int i = 0; i < n; i++) { ch->l[i] = p[2 * i]; ch->r[i] = p[2 * i + 1]; }
        chain_run(ch, n);
        for (int i = 0; i < n; i++) {
            double a = ch->l[i], b = ch->r[i];
            p[2 * i] = finite_small(a, 8.0) ? (float)a : 0.0f;
            p[2 * i + 1] = finite_small(b, 8.0) ? (float)b : 0.0f;
        }
        done += n;
    }
}

double wm_chain_normalizer_gain_db(const wm_chain *ch) { return ch->norm.gainDb; }
double wm_chain_limiter_gr_db(const wm_chain *ch) { return ch->lim.grDb; }
double wm_chain_eq_preamp_db(const wm_chain *ch) { return ch->eq.preampDb; }
double wm_chain_dsee_fill_db(const wm_chain *ch) { return ch->dsee.lastFillDb; }

/* ======================================================================================= analysis helpers */

double wm_test_dcpl_group_delay_ms(int sr, int mode, double freq)
{
    static wm_dcpl p; dcpl_init(&p, sr);
    wm_dcpl_cfg c = { 1, mode, 100.0 }; dcpl_configure(&p, &c);
    double d = 0.0;
    for (int s = 0; s < p.sections; s++) d += bq_group_delay(&p.secL[s], freq, sr);
    return d * 1000.0;
}
double wm_test_dcpl_magnitude_db(int sr, int mode, double freq)
{
    static wm_dcpl p; dcpl_init(&p, sr);
    wm_dcpl_cfg c = { 1, mode, 100.0 }; dcpl_configure(&p, &c);
    double m = 1.0;
    for (int s = 0; s < p.sections; s++) m *= bq_mag2(&p.secL[s], freq, sr);
    return 10.0 * log10(maxd(m, 1e-30));
}
double wm_test_eq_preamp_db(int sr, int sig)
{
    static wm_eq q; eq_init(&q, sr);
    wm_eq_cfg c; memset(&c, 0, sizeof c); c.enabled = 1; c.signature = sig; c.signature_amount_pct = 100.0; c.auto_preamp = 1;
    eq_configure(&q, &c);
    return q.preampDb;
}
double wm_test_eq_response_db(int sr, const wm_eq_cfg *cfg, double freq)
{
    static wm_eq q; eq_init(&q, sr); eq_configure(&q, cfg);
    double p = 1.0;
    for (int a = 0; a < q.activeCount; a++) p *= bq_mag2(&q.fl[q.active[a]], freq, sr);
    return 10.0 * log10(maxd(p, 1e-30)) + q.preampDb;
}
double wm_test_vinyl_cartridge_db(int sr, int preset, double freq)
{
    static wm_vinyl v; vinyl_init(&v, sr);
    wm_vinyl_cfg c = vinyl_default_cfg(); c.enabled = 1; c.preset = preset;
    vinyl_configure(&v, &c);
    double p = 1.0;
    for (int s = 0; s < 10; s++) p *= bq_mag2(&v.cartL[s], freq, sr);
    return 10.0 * log10(maxd(p, 1e-30));
}
int wm_test_vinyl_delay_samples(int sr) { static wm_vinyl v; vinyl_init(&v, sr); return v.dsamp; }
double wm_test_clarity_db(int sr, double phase_pct, double freq)
{
    static wm_clear e; clear_init(&e, sr);
    wm_clear_cfg c = { 1, 0.0, phase_pct, 0.0 }; clear_configure(&e, &c);
    double p = 1.0;
    for (int s = 0; s < 3; s++) p *= bq_mag2(&e.cpL[s], freq, sr);
    return 10.0 * log10(maxd(p, 1e-30));
}
int wm_test_limiter_latency(int sr) { static wm_lim l; lim_init(&l, sr); return l.latency; }
double wm_test_biquad_db(int type, double fs, double fc, double q, double g, double freq)
{
    static const int map[7] = { BQ_PEAKING, BQ_LOW_SHELF, BQ_HIGH_SHELF, BQ_LPF, BQ_HPF, BQ_BPF, BQ_ALLPASS };
    bq f; bq_init(&f);
    if (type < 0 || type > 6 || !bq_config(&f, map[type], fs, fc, q, g)) return -999.0;
    return 10.0 * log10(maxd(bq_mag2(&f, freq, fs), 1e-30));
}
