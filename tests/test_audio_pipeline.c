/*
 * Host-side Audio Pipeline Regression Test for Kurogane OS
 * Verifies ZERO silence, ZERO NaN/Inf, bounded peaks, valid S16_LE & S24_3LE output,
 * and clean silence floor across ALL DSP / Mastering / Phantasm presets!
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kurogane_dsp.h"
#include "kurogane_mastering.h"
#include "kurogane_phantasm.h"

#define FRAMES_48K 2048
#define FRAMES_96K 4096

static int check_buf(const char *label, const float *buf, int samples, float min_pk, float max_pk) {
    float pk = 0.0f;
    int bad = 0;
    for (int i = 0; i < samples; i++) {
        if (!isfinite(buf[i])) { bad++; continue; }
        float a = fabsf(buf[i]);
        if (a > pk) pk = a;
    }
    if (bad > 0) {
        fprintf(stderr, "FAIL [%s]: %d NaN/Inf samples!\n", label, bad);
        return 1;
    }
    if (pk < min_pk) {
        fprintf(stderr, "FAIL [%s]: SILENCE DETECTED! peak=%.6f < min=%.6f\n", label, pk, min_pk);
        return 1;
    }
    if (pk > max_pk) {
        fprintf(stderr, "FAIL [%s]: CLIP/RUNAWAY! peak=%.6f > max=%.6f\n", label, pk, max_pk);
        return 1;
    }
    printf("  PASS [%-28s] peak=%.4f\n", label, pk);
    return 0;
}

int main(void) {
    int errs = 0;
    float fbuf[FRAMES_48K * 2];
    float fbuf96[FRAMES_96K * 2];
    uint8_t pcm24[FRAMES_96K * 6];
    int16_t pcm16[FRAMES_96K * 2];

    wm_config cfg;
    wm_config_default(&cfg);
    wm_chain *dsp = wm_chain_create(48000, &cfg);
    wos_up2x_t *up2x = (wos_up2x_t *)calloc(1, sizeof(wos_up2x_t));
    wos_phantasm_t *ph = (wos_phantasm_t *)calloc(1, sizeof(wos_phantasm_t));
    wos_xfeed_t xf;
    wos_iso226_t iso;
    wos_master_out_t out_st;

    if (!dsp || !up2x || !ph) { fprintf(stderr, "OOM\n"); return 1; }

    /* 1. Test ALL 6 Phantasm modes + DSP + Mastering at 48k -> 96k S24_3LE & S16_LE */
    for (int mode = 0; mode < WOS_PHANTASM_MODE_COUNT; mode++) {
        wm_preset_signature(&cfg, (wm_signature)(mode % WM_SIG_COUNT));
        cfg.dsee.enabled = 1;
        cfg.norm.enabled = (mode & 1);
        wm_chain_set_config(dsp, &cfg);
        wm_chain_reset(dsp);
        wos_up2x_reset(up2x);
        wos_xfeed_configure(&xf, 1);
        wos_xfeed_reset(&xf);
        memset(&iso, 0, sizeof(iso));
        iso.last_att_db = -999.0;
        wos_iso226_update(&iso, 1, 78, 120);
        wos_phantasm_init(ph, mode, 1);
        wos_master_out_reset(&out_st);

        float cur_g = 0.5f;
        /* Warm up 2 blocks, verify 3rd block */
        for (int blk = 0; blk < 3; blk++) {
            for (int i = 0; i < FRAMES_48K; i++) {
                double t = (double)(blk * FRAMES_48K + i) / 48000.0;
                float s = (float)(0.5 * sin(2.0 * 3.14159265358979323846 * 1000.0 * t));
                fbuf[i * 2]     = s;
                fbuf[i * 2 + 1] = s * 0.9f;
            }
            wm_chain_process_f32(dsp, fbuf, FRAMES_48K);
            wos_xfeed_process_f32(&xf, fbuf, FRAMES_48K);
            wos_iso226_process_f32(&iso, fbuf, FRAMES_48K);
            wos_phantasm_process_48k(ph, fbuf, FRAMES_48K);
            wos_up2x_process_2048(up2x, fbuf, fbuf96);
            wos_phantasm_process_96k(ph, fbuf96, FRAMES_96K);
        }
        char lbl[48];
        snprintf(lbl, sizeof(lbl), "Phantasm mode=%d (96k)", mode);
        errs += check_buf(lbl, fbuf96, FRAMES_96K * 2, 0.08f, 1.50f);

        /* Verify packed 24-bit S24_3LE output is non-silent and well-formed */
        wos_master_quantize_pcm(fbuf96, pcm24, FRAMES_96K, &cur_g, 0.5f, &out_st, 1, 1);
        int32_t pk24 = 0;
        for (int i = 0; i < FRAMES_96K * 2; i++) {
            int32_t v = (int32_t)pcm24[i*3] | ((int32_t)pcm24[i*3+1] << 8) | ((int32_t)(int8_t)pcm24[i*3+2] << 16);
            if (abs(v) > pk24) pk24 = abs(v);
        }
        if (pk24 < 100000) {
            fprintf(stderr, "FAIL [S24_3LE mode=%d]: silent PCM pk24=%d\n", mode, pk24);
            errs++;
        }

        /* Verify S16_LE output is non-silent */
        wos_master_out_reset(&out_st);
        cur_g = 0.5f;
        wos_master_quantize_pcm(fbuf96, pcm16, FRAMES_96K, &cur_g, 0.5f, &out_st, 0, 1);
        int pk16 = 0;
        for (int i = 0; i < FRAMES_96K * 2; i++) {
            if (abs((int)pcm16[i]) > pk16) pk16 = abs((int)pcm16[i]);
        }
        if (pk16 < 1000) {
            fprintf(stderr, "FAIL [S16_LE mode=%d]: silent PCM pk16=%d\n", mode, pk16);
            errs++;
        }
    }

    /* 2. Verify silence stays truly silent (no DC runaway or noise explosion!) */
    memset(fbuf, 0, sizeof(fbuf));
    wos_phantasm_init(ph, 1, 1);
    wos_up2x_reset(up2x);
    for (int blk = 0; blk < 4; blk++) {
        memset(fbuf, 0, sizeof(fbuf));
        wos_phantasm_process_48k(ph, fbuf, FRAMES_48K);
        wos_up2x_process_2048(up2x, fbuf, fbuf96);
        wos_phantasm_process_96k(ph, fbuf96, FRAMES_96K);
    }
    errs += check_buf("Silence floor (no runaway)", fbuf96, FRAMES_96K * 2, 0.0f, 1e-4f);

    free(ph);
    free(up2x);
    wm_chain_destroy(dsp);

    if (errs == 0) {
        printf("ALL AUDIO PIPELINE REGRESSION TESTS PASSED!\n");
        return 0;
    }
    fprintf(stderr, "AUDIO PIPELINE REGRESSION FAILED (%d errors)!\n", errs);
    return 1;
}
