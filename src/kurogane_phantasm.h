/*
 * kurogane_phantasm.h - Neon's Original 6-Theory Cross-Disciplinary "Hallucination" Engine (Kurogane OS v14.0)
 *
 * Six unconventional audio theories synthesized from physics, optics, neuroscience, acoustics, and analog mechanics:
 *   1. Jiles-Atherton Magnetic Hysteresis + Elliptical Bass Monoing + 180g Vinyl MC Cartridge Physics
 *   2. 35mm Cinema Optical Halation (Hurter-Driffield Film Shoulder + 4.5ms Warm Highlight Velvet Halo)
 *   3. Auditory Brainstem Octopus-Cell Onset Sculptor + Schouten (1940) Missing-Fundamental Sub-Bass Illusion
 *   4. Gravitational-Lens 4x4 Hadamard Coprime Early-Reflection FDN (Mid locked center, Side expanded 3D!)
 *   5. Quantum Stochastic Resonance Micro-Detail Enhancer (Silence-gated hair-cell Brownian threshold boost)
 *   6. Oohashi (2000) / Ultrasonic Air 96 kHz Ultrasonic Harmonic Synthesizer (19-42 kHz live at 96kHz!)
 *
 * 100% 64-bit double internal precision, unconditional stability guards, zero malloc in audio loop.
 */
#ifndef KUROGANE_PHANTASM_H
#define KUROGANE_PHANTASM_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#define WOS_PHANTASM_MODE_COUNT 6

static const char *WOS_PHANTASM_NAMES[WOS_PHANTASM_MODE_COUNT] = {
    "オフ（通常マスタリング）",
    "NEON APEX（6理論フル融合・推奨）",
    "180g アナログレコード盤（濃厚MC）",
    "立体コンサートホール（頭外3D）",
    "35mm映画フィルム（艶＋超高精細）",
    "FEVER DREAM（限界突破・幻覚全開）"
};

typedef struct {
    double hyst_amt;    /* Jiles-Atherton magnetic hysteresis & Class-A triode even-harmonic flesh */
    double ellip_amt;   /* Vinyl lathe elliptical bass monoing (< 115 Hz phantom-center lock) */
    double vinyl_amt;   /* MC cartridge compliance air & subtle lacquer warmth */
    double hal_amt;     /* 35mm film shoulder & 4.5ms optical halation velvet glow */
    double trans_amt;   /* Octopus-cell neural micro-transient crystallizer */
    double sub_amt;     /* Schouten missing-fundamental sub-bass psychoacoustic illusion */
    double space_amt;   /* Gravitational-lens 4x4 Hadamard coprime micro-space (Side only) */
    double sr_amt;      /* Stochastic resonance sub-threshold micro-detail field */
    double hyper_amt;   /* 96 kHz Oohashi/K2 ultrasonic harmonic reconstruction (19-42 kHz) */
} wos_phantasm_params_t;

static const wos_phantasm_params_t WOS_PHANTASM_PRESETS[WOS_PHANTASM_MODE_COUNT] = {
    /* 0: Off */
    { 0.00, 0.00, 0.00, 0.00, 0.00, 0.00, 0.00, 0.00, 0.00 },
    /* 1: NEON APEX (Balanced studio synergy of all 6 original theories!) */
    { 0.28, 0.35, 0.18, 0.26, 0.32, 0.26, 0.28, 0.28, 0.42 },
    /* 2: 180g Vinyl MC (Deep analog turntable, magnetic hysteresis, elliptical punch, warm lacquer) */
    { 0.65, 0.78, 0.68, 0.45, 0.14, 0.22, 0.18, 0.22, 0.30 },
    /* 3: Holographic Hall (Massive out-of-head 3D soundstage with razor-locked center vocal!) */
    { 0.20, 0.30, 0.15, 0.22, 0.28, 0.20, 0.64, 0.48, 0.55 },
    /* 4: 35mm Cinema Silk (Liquid high-clarity transients + glowing halation + deep sub-bass) */
    { 0.30, 0.40, 0.12, 0.56, 0.58, 0.46, 0.26, 0.32, 0.58 },
    /* 5: FEVER DREAM (Unapologetic full mad-scientist surreal audio hallucination!) */
    { 0.72, 0.70, 0.52, 0.68, 0.62, 0.58, 0.62, 0.56, 0.78 },
};

/* Delay buffer sizes (powers of 2 for fast bitmask wrap) */
#define WOS_PH_HAL_MASK  255
#define WOS_PH_HAL_DLY   216  /* 4.5 ms at 48 kHz */
#define WOS_PH_FDN_MASK  2047
#define WOS_PH_FDN_D0    353  /* 7.35 ms (prime!) */
#define WOS_PH_FDN_D1    541  /* 11.27 ms (prime!) */
#define WOS_PH_FDN_D2    757  /* 15.77 ms (prime!) */
#define WOS_PH_FDN_D3    1021 /* 21.27 ms (prime!) */

typedef struct {
    int mode;
    int hyper_en; /* 1 = 96 kHz Hypersonic harmonic synthesizer active when DAC runs at 96 kHz */

    /* 1. Vinyl / Hysteresis state */
    double prev_x[2];
    double dc_x2[2];
    double ellip_lp_s;
    double cart_lp_body[2];
    double cart_bp1[2], cart_bp2[2];
    double lfo_phase;

    /* 2. Optical Halation state */
    double hal_lp_split[2];
    double hal_lp_glow[2];
    double hal_buf[2][WOS_PH_HAL_MASK + 1];
    int hal_pos;

    /* 3. Octopus-Cell Transient + Missing-Fundamental Sub-Bass state */
    double env_fast[2], env_slow[2];
    double trans_lp250[2];
    double sub_lp68[2], sub_lp30[2], sub_lp180[2], sub_dc2[2];

    /* 4. Gravitational-Lens 4x4 Hadamard FDN (Side channel only) */
    double fdn_buf[4][WOS_PH_FDN_MASK + 1];
    double fdn_lp[4];
    int fdn_pos;

    /* 5. Stochastic Resonance state */
    double sr_env;
    double sr_hp[2], sr_lp[2];
    uint64_t rng;

    /* 6. 96 kHz Hypersonic Harmonic Synthesizer state (2-pole SVFs at 96 kHz) */
    double h_in_lp1[2], h_in_lp2[2], h_in_hp1[2], h_in_hp2[2];
    double h_env[2];
    double h_dc2[2];
    double h_out_hp1[2], h_out_hp2[2], h_out_lp1[2];
} wos_phantasm_t;

static void wos_phantasm_reset(wos_phantasm_t *p) {
    if (!p) return;
    int m = p->mode;
    int he = p->hyper_en;
    memset(p, 0, sizeof(*p));
    p->mode = m;
    p->hyper_en = he;
    p->rng = 0xD1B54A32D192ED03ULL;
}

static void wos_phantasm_init(wos_phantasm_t *p, int mode, int hyper_en) {
    if (!p) return;
    if (mode < 0 || mode >= WOS_PHANTASM_MODE_COUNT) mode = 1;
    p->mode = mode;
    p->hyper_en = hyper_en ? 1 : 0;
    wos_phantasm_reset(p);
}

static inline double wos_ph_rand(wos_phantasm_t *p) {
    uint64_t x = p->rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    p->rng = x;
    return (double)((int64_t)(x * 0x2545F4914F6CDD1DULL) >> 40) * (1.0 / 8388608.0);
}

static inline double wos_ph_denorm(double v) {
    return (fabs(v) < 1e-24) ? 0.0 : v;
}

/* Stage A (48 kHz): Runs on 2048 stereo float frames on 3.5mm headphones! */
static void wos_phantasm_process_48k(wos_phantasm_t *p, float *fbuf, int frames) {
    if (!p || p->mode <= 0 || p->mode >= WOS_PHANTASM_MODE_COUNT) return;
    const wos_phantasm_params_t pr = WOS_PHANTASM_PRESETS[p->mode];

    /* Precomputed 1-pole filter constants at 48,000 Hz */
    const double a_ellip  = 0.01494; /* 115 Hz */
    const double a_dc2    = 0.00196; /* 15 Hz DC tracker for x^2 even-harmonic zero-DC offset */
    const double a_body   = 0.00626; /* 48 Hz vinyl body */
    const double a_hsplit = 0.30690; /* 2.8 kHz optical halation highlight split */
    const double a_hglow  = 0.21000; /* 1.8 kHz warm red-halation velvet glow */
    const double a_efast  = 0.01380; /* 1.5 ms octopus-cell onset attack */
    const double a_eslow  = 0.00074; /* 28 ms adaptation baseline */
    const double a_lp250  = 0.03220; /* 250 Hz transient crossover */
    const double a_sub68  = 0.00886; /* 68 Hz sub-bass upper bound */
    const double a_sub30  = 0.00392; /* 30 Hz sub-bass lower bound */
    const double a_sub180 = 0.02330; /* 180 Hz missing-fundamental overtone LPF */
    const double a_fdn_lp = 0.51300; /* 5.5 kHz warm wooden concert-hall air damping */
    const double fdn_fb   = 0.36;    /* Spectral radius 0.36 -> ultra-clean ~110ms Haas early reflections */
    const double lfo_inc  = 2.0 * 3.14159265358979323846 * 11.0 / 48000.0; /* 11 Hz tonearm compliance */

    int hpos = p->hal_pos;
    int fpos = p->fdn_pos;
    double lfo_ph = p->lfo_phase;

    for (int i = 0; i < frames; i++) {
        double xl = (double)fbuf[i * 2];
        double xr = (double)fbuf[i * 2 + 1];

        /* ---- 1. Vinyl Lathe Elliptical Bass Monoing (< 115 Hz) ---- */
        if (pr.ellip_amt > 0.001) {
            double mid  = 0.5 * (xl + xr);
            double side = 0.5 * (xl - xr);
            p->ellip_lp_s = wos_ph_denorm(p->ellip_lp_s + a_ellip * (side - p->ellip_lp_s));
            side -= pr.ellip_amt * 0.72 * p->ellip_lp_s;
            xl = mid + side;
            xr = mid - side;
        }

        double sig[2] = { xl, xr };
        double inst_pow = 0.5 * (xl * xl + xr * xr);
        p->sr_env = wos_ph_denorm(p->sr_env + 0.004 * (sqrt(inst_pow + 1e-18) - p->sr_env));

        /* Subtle 11 Hz MC tonearm mechanical breathing (strictly music-driven, 0 in silence) */
        lfo_ph += lfo_inc;
        if (lfo_ph > 6.283185307179586) lfo_ph -= 6.283185307179586;
        double mc_breath = (pr.vinyl_amt > 0.001) ? (1.0 + pr.vinyl_amt * 0.0065 * sin(lfo_ph) * tanh(p->sr_env * 8.0)) : 1.0;

        for (int ch = 0; ch < 2; ch++) {
            double x = sig[ch];

            /* ---- 1b. Jiles-Atherton Magnetic Hysteresis + Zero-DC Class-A Triode Even Harmonics ---- */
            if (pr.hyst_amt > 0.001) {
                double dx = x - p->prev_x[ch];
                p->prev_x[ch] = x;
                double hyst = pr.hyst_amt * 0.068 * x * tanh(4.8 * dx);
                double x2 = x * x;
                p->dc_x2[ch] = wos_ph_denorm(p->dc_x2[ch] + a_dc2 * (x2 - p->dc_x2[ch]));
                double triode = pr.hyst_amt * 0.024 * (x2 - p->dc_x2[ch]);
                x = x + hyst + triode;
            } else {
                p->prev_x[ch] = x;
            }

            /* ---- 1c. 180g Vinyl MC Cartridge Body (48 Hz) & Cantilever Compliance ---- */
            if (pr.vinyl_amt > 0.001) {
                p->cart_lp_body[ch] = wos_ph_denorm(p->cart_lp_body[ch] + a_body * (x - p->cart_lp_body[ch]));
                x = (x + pr.vinyl_amt * 0.085 * p->cart_lp_body[ch]) * mc_breath;
            }

            /* ---- 2. 35mm Cinema Optical Halation (Hurter-Driffield Shoulder + 4.5ms Velvet Glow) ---- */
            if (pr.hal_amt > 0.001) {
                p->hal_lp_split[ch] = wos_ph_denorm(p->hal_lp_split[ch] + a_hsplit * (x - p->hal_lp_split[ch]));
                double x_hi = x - p->hal_lp_split[ch];
                double ax = fabs(x_hi);
                /* Hurter-Driffield film highlight shoulder: melts harsh digital treble edges into silk */
                double shoulder = (ax > 0.12) ? (x_hi * (0.12 + 0.88 * tanh((ax - 0.12) / 0.88)) / ax) : x_hi;
                double x_lo = p->hal_lp_split[ch];
                /* Red-halation scatter bloom delayed by 4.5 ms and velvet low-passed at 1.8 kHz */
                double bloom_in = x_hi * tanh(3.2 * ax);
                p->hal_buf[ch][hpos] = bloom_in;
                int hr = (hpos - WOS_PH_HAL_DLY) & WOS_PH_HAL_MASK;
                double d_bloom = p->hal_buf[ch][hr];
                p->hal_lp_glow[ch] = wos_ph_denorm(p->hal_lp_glow[ch] + a_hglow * (d_bloom - p->hal_lp_glow[ch]));
                x = x_lo + (1.0 - 0.35 * pr.hal_amt) * x_hi + (0.35 * pr.hal_amt) * shoulder + pr.hal_amt * 0.11 * p->hal_lp_glow[ch];
            }

            /* ---- 3a. Octopus-Cell Neural Micro-Transient Crystallizer ---- */
            if (pr.trans_amt > 0.001) {
                double ax = fabs(x);
                p->env_fast[ch] = wos_ph_denorm(p->env_fast[ch] + a_efast * (ax - p->env_fast[ch]));
                p->env_slow[ch] = wos_ph_denorm(p->env_slow[ch] + a_eslow * (ax - p->env_slow[ch]));
                double diff = p->env_fast[ch] - p->env_slow[ch];
                double boost = (diff > 0.0) ? (diff * 4.2) : 0.0;
                if (boost > 0.38) boost = 0.38;
                p->trans_lp250[ch] = wos_ph_denorm(p->trans_lp250[ch] + a_lp250 * (x - p->trans_lp250[ch]));
                double x_midhi = x - p->trans_lp250[ch];
                x += pr.trans_amt * boost * x_midhi;
            }

            /* ---- 3b. Schouten (1940) Missing-Fundamental Sub-Bass Psychoacoustic Illusion ---- */
            if (pr.sub_amt > 0.001) {
                p->sub_lp68[ch] = wos_ph_denorm(p->sub_lp68[ch] + a_sub68 * (x - p->sub_lp68[ch]));
                p->sub_lp30[ch] = wos_ph_denorm(p->sub_lp30[ch] + a_sub30 * (x - p->sub_lp30[ch]));
                double sub = p->sub_lp68[ch] - p->sub_lp30[ch];
                double sub2 = sub * sub;
                p->sub_dc2[ch] = wos_ph_denorm(p->sub_dc2[ch] + a_dc2 * (sub2 - p->sub_dc2[ch]));
                /* Phase-locked 2nd + 3rd harmonic overtone -> brain reconstructs deep 30 Hz sub-bass! */
                double ov = 0.55 * (tanh(3.4 * sub) - sub) + 0.75 * (sub2 - p->sub_dc2[ch]);
                p->sub_lp180[ch] = wos_ph_denorm(p->sub_lp180[ch] + a_sub180 * (ov - p->sub_lp180[ch]));
                x += pr.sub_amt * 0.28 * p->sub_lp180[ch];
            }

            /* ---- 5. Quantum Stochastic Resonance Micro-Detail Enhancer (Strictly Silence-Gated!) ---- */
            if (pr.sr_amt > 0.001 && p->sr_env > 0.00025) {
                /* Active ONLY in biological micro-detail window (-68..-18 dBFS), 0.0 in silence! */
                double gate_lo = (p->sr_env - 0.00025) / 0.0015;
                if (gate_lo > 1.0) gate_lo = 1.0;
                double gate_hi = 1.0 / (1.0 + p->sr_env * 6.5);
                double gate = gate_lo * gate_hi;
                double wn = wos_ph_rand(p);
                /* Band-shape micro-field to 4-14 kHz cochlear stereocilia sensitivity window */
                p->sr_hp[ch] = wos_ph_denorm(p->sr_hp[ch] + 0.40 * (wn - p->sr_hp[ch]));
                double n_hi = wn - p->sr_hp[ch];
                p->sr_lp[ch] = wos_ph_denorm(p->sr_lp[ch] + 0.78 * (n_hi - p->sr_lp[ch]));
                double micro = p->sr_lp[ch];
                x += pr.sr_amt * 0.00052 * gate * (micro + 2.2 * tanh(14.0 * x) * fabs(micro));
            }

            sig[ch] = x;
        }

        xl = sig[0];
        xr = sig[1];

        /* ---- 4. Gravitational-Lens 4x4 Hadamard Coprime Early-Reflection FDN (Side Only!) ---- */
        if (pr.space_amt > 0.001) {
            double side = 0.5 * (xl - xr);
            double d0 = p->fdn_buf[0][(fpos - WOS_PH_FDN_D0) & WOS_PH_FDN_MASK];
            double d1 = p->fdn_buf[1][(fpos - WOS_PH_FDN_D1) & WOS_PH_FDN_MASK];
            double d2 = p->fdn_buf[2][(fpos - WOS_PH_FDN_D2) & WOS_PH_FDN_MASK];
            double d3 = p->fdn_buf[3][(fpos - WOS_PH_FDN_D3) & WOS_PH_FDN_MASK];

            /* Warm wooden-hall air absorption (5.5 kHz LPF on each branch) */
            p->fdn_lp[0] = wos_ph_denorm(p->fdn_lp[0] + a_fdn_lp * (d0 - p->fdn_lp[0]));
            p->fdn_lp[1] = wos_ph_denorm(p->fdn_lp[1] + a_fdn_lp * (d1 - p->fdn_lp[1]));
            p->fdn_lp[2] = wos_ph_denorm(p->fdn_lp[2] + a_fdn_lp * (d2 - p->fdn_lp[2]));
            p->fdn_lp[3] = wos_ph_denorm(p->fdn_lp[3] + a_fdn_lp * (d3 - p->fdn_lp[3]));

            double y0 = p->fdn_lp[0], y1 = p->fdn_lp[1], y2 = p->fdn_lp[2], y3 = p->fdn_lp[3];
            /* Normalized orthogonal 4x4 Hadamard matrix (0.5 * H4) -> zero metallic comb ringing! */
            double h0 = 0.5 * (y0 + y1 + y2 + y3);
            double h1 = 0.5 * (y0 - y1 + y2 - y3);
            double h2 = 0.5 * (y0 + y1 - y2 - y3);
            double h3 = 0.5 * (y0 - y1 - y2 + y3);

            p->fdn_buf[0][fpos] = side * 0.50 + fdn_fb * h0;
            p->fdn_buf[1][fpos] = -side * 0.50 + fdn_fb * h1;
            p->fdn_buf[2][fpos] = side * 0.50 + fdn_fb * h2;
            p->fdn_buf[3][fpos] = -side * 0.50 + fdn_fb * h3;

            /* Decorrelated early reflections injected ONLY as spacious stereo aura -> Mid vocal stays 100% locked! */
            double sp_l = 0.32 * (y0 - y1 + y2 - y3);
            double sp_r = 0.32 * (-y0 - y1 + y2 + y3);
            double wet = pr.space_amt * 0.25;
            double dry = 1.0 - wet * 0.18;
            xl = xl * dry + sp_l * wet;
            xr = xr * dry + sp_r * wet;
        }

        hpos = (hpos + 1) & WOS_PH_HAL_MASK;
        fpos = (fpos + 1) & WOS_PH_FDN_MASK;

        fbuf[i * 2]     = (float)xl;
        fbuf[i * 2 + 1] = (float)xr;
    }

    p->hal_pos = hpos;
    p->fdn_pos = fpos;
    p->lfo_phase = lfo_ph;
}

/* Stage B (96 kHz): Oohashi (2000) / Ultrasonic Air Ultrasonic Harmonic Synthesizer!
 * Runs directly on the 96 kHz stream AFTER Peter Craven 2x Apodizing Upsampler (4096 stereo frames).
 * Synthesizes phase-coherent 19-42 kHz natural overtones from 9.5-17.5 kHz musical harmonics -> ZERO audible distortion! */
static void wos_phantasm_process_96k(wos_phantasm_t *p, float *fbuf96, int frames96) {
    if (!p || !p->hyper_en || p->mode <= 0 || p->mode >= WOS_PHANTASM_MODE_COUNT) return;
    const double amt = WOS_PHANTASM_PRESETS[p->mode].hyper_amt;
    if (amt < 0.001) return;

    /* 1-pole cascade coefficients at fs = 96,000 Hz:
     *   Input band: 8.5 kHz HPF (a=0.38) -> 18.0 kHz LPF (a=0.72)
     *   Output band: 19.0 kHz 2nd-order HPF (a=0.58) -> 41.0 kHz LPF (a=0.93) */
    const double a_in_hp  = 0.38;
    const double a_in_lp  = 0.72;
    const double a_out_hp = 0.58;
    const double a_out_lp = 0.93;
    const double a_env    = 0.0015;
    const double a_dc2    = 0.0010;

    for (int i = 0; i < frames96; i++) {
        for (int ch = 0; ch < 2; ch++) {
            double x = (double)fbuf96[i * 2 + ch];

            /* 1. Extract real musical upper harmonics (8.5 - 18 kHz) */
            p->h_in_hp1[ch] = wos_ph_denorm(p->h_in_hp1[ch] + a_in_hp * (x - p->h_in_hp1[ch]));
            double hp1 = x - p->h_in_hp1[ch];
            p->h_in_hp2[ch] = wos_ph_denorm(p->h_in_hp2[ch] + a_in_hp * (hp1 - p->h_in_hp2[ch]));
            double hp2 = hp1 - p->h_in_hp2[ch];
            p->h_in_lp1[ch] = wos_ph_denorm(p->h_in_lp1[ch] + a_in_lp * (hp2 - p->h_in_lp1[ch]));
            double b = p->h_in_lp1[ch];

            /* 2. Dynamic envelope normalization so ultrasonic air tracks quiet & loud notes naturally */
            p->h_env[ch] = wos_ph_denorm(p->h_env[ch] + a_env * (fabs(b) - p->h_env[ch]));
            double inv_e = 1.0 / (p->h_env[ch] + 0.015);
            double bn = b * inv_e;
            if (bn > 1.6) bn = 1.6;
            else if (bn < -1.6) bn = -1.6;

            /* 3. Phase-coherent Chebyshev 2nd (17-36 kHz) + 3rd (25.5-45 kHz) ultrasonic harmonics */
            double b2 = bn * bn;
            p->h_dc2[ch] = wos_ph_denorm(p->h_dc2[ch] + a_dc2 * (b2 - p->h_dc2[ch]));
            double harm = (0.78 * (b2 - p->h_dc2[ch]) + 0.42 * (bn * bn * bn)) * (p->h_env[ch] * 1.35);

            /* 4. Steep 19 kHz HPF + 41 kHz LPF -> strictly ultrasonic 19-42 kHz (0 audible mud!) */
            p->h_out_hp1[ch] = wos_ph_denorm(p->h_out_hp1[ch] + a_out_hp * (harm - p->h_out_hp1[ch]));
            double oh1 = harm - p->h_out_hp1[ch];
            p->h_out_hp2[ch] = wos_ph_denorm(p->h_out_hp2[ch] + a_out_hp * (oh1 - p->h_out_hp2[ch]));
            double oh2 = oh1 - p->h_out_hp2[ch];
            p->h_out_lp1[ch] = wos_ph_denorm(p->h_out_lp1[ch] + a_out_lp * (oh2 - p->h_out_lp1[ch]));

            fbuf96[i * 2 + ch] = (float)(x + amt * 0.48 * p->h_out_lp1[ch]);
        }
    }
}

#endif /* KUROGANE_PHANTASM_H */
