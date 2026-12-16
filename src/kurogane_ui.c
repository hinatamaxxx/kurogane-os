#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/wait.h>
#include <sched.h>
#include <sound/asound.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"

#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

#include "kurogane_wifi.h"
#include "kurogane_bt.h"
#include "kurogane_ytm.h"
#include "kurogane_lyrics.h"
#include "kurogane_dsp.h"
#include "kurogane_fir.h"
#include "kurogane_earpods_fir.h"
#include "kurogane_resampler.h"
#include "kurogane_mastering.h"
#include "kurogane_phantasm.h"

static int write_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return (n < 0) ? -1 : 0;
}

static void klog(const char *msg) {
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, "kurogane-ui: ", 12);
        (void)write(fd, msg, strlen(msg));
        (void)write(fd, "\n", 1);
        close(fd);
    }
}

/* ===================== Framebuffer + Cached RAM Backbuffer (100x faster!) ===================== */
static uint8_t *g_fb_hw = NULL;
static uint8_t *g_fb = NULL; /* Cached RAM backbuffer: fast reads for alpha-blending & AA rings! */
static int g_hw_dbl = 0;     /* 1 = true hardware double-buffer (yres_virtual >= 2*g_h) */
static int g_hw_page = 0;    /* active front page (0 or 1) */
static int g_w = 1080, g_h = 1920, g_line_len = 4320, g_bpp = 32;
static int g_r_shift = 0, g_g_shift = 8, g_b_shift = 16;
static uint32_t g_a_mask = 0;

static void fb_flush_band(int y0, int y1) {
    if (g_hw_dbl) return; /* Hardware double-buffer flips atomically on VSYNC in main loop! */
    if (!g_fb_hw || !g_fb) return;
    if (y0 < 0) y0 = 0;
    if (y1 > g_h) y1 = g_h;
    if (y1 <= y0) return;
    memcpy(g_fb_hw + (size_t)y0 * g_line_len,
           g_fb    + (size_t)y0 * g_line_len,
           (size_t)(y1 - y0) * g_line_len);
}

static void fb_flush_rect(int x0, int y0, int x1, int y1) {
    if (g_hw_dbl) return; /* Hardware double-buffer flips atomically on VSYNC in main loop! */
    if (!g_fb_hw || !g_fb) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g_w) x1 = g_w;
    if (y1 > g_h) y1 = g_h;
    if (x1 <= x0 || y1 <= y0) return;
    if (x0 == 0 && x1 == g_w) { fb_flush_band(y0, y1); return; }
    size_t bpp_bytes = (g_bpp == 24) ? 3u : 4u;
    size_t row_bytes = (size_t)(x1 - x0) * bpp_bytes;
    size_t xoff = (size_t)x0 * bpp_bytes;
    for (int y = y0; y < y1; y++) {
        size_t off = (size_t)y * g_line_len + xoff;
        memcpy(g_fb_hw + off, g_fb + off, row_bytes);
    }
}

static inline uint32_t mkcol(uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)r << g_r_shift) | ((uint32_t)g << g_g_shift) | ((uint32_t)b << g_b_shift) | g_a_mask;
}

static inline void put_px(int x, int y, uint32_t col) {
    if (x < 0 || x >= g_w || y < 0 || y >= g_h) return;
    if (g_bpp == 32) {
        ((uint32_t *)(g_fb + (size_t)y * g_line_len))[x] = col;
    } else if (g_bpp == 24) {
        uint8_t *p = g_fb + (size_t)y * g_line_len + (size_t)x * 3;
        p[0] = (uint8_t)(col & 0xFF);
        p[1] = (uint8_t)((col >> 8) & 0xFF);
        p[2] = (uint8_t)((col >> 16) & 0xFF);
    }
}

/* Fast exact integer alpha blend (zero division, white+white=255 per Astra Section 7.3) */
static inline uint8_t fast_blend_u8(uint8_t fg, uint8_t bg, uint8_t a) {
    unsigned n = (unsigned)fg * a + (unsigned)bg * (255u - a) + 128u;
    return (uint8_t)((n + (n >> 8)) >> 8);
}

static inline void blend_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t alpha) {
    if (x < 0 || x >= g_w || y < 0 || y >= g_h || alpha == 0) return;
    if (alpha == 255) { put_px(x, y, mkcol(r, g, b)); return; }
    if (g_bpp == 32) {
        uint32_t *dst = &((uint32_t *)(g_fb + (size_t)y * g_line_len))[x];
        uint32_t bg = *dst;
        uint8_t nr = fast_blend_u8(r, (bg >> g_r_shift) & 0xFF, alpha);
        uint8_t ng = fast_blend_u8(g, (bg >> g_g_shift) & 0xFF, alpha);
        uint8_t nb = fast_blend_u8(b, (bg >> g_b_shift) & 0xFF, alpha);
        *dst = mkcol(nr, ng, nb);
    } else if (g_bpp == 24) {
        uint8_t *p = g_fb + (size_t)y * g_line_len + (size_t)x * 3;
        uint32_t fg = mkcol(r, g, b);
        p[0] = fast_blend_u8(fg & 0xFF, p[0], alpha);
        p[1] = fast_blend_u8((fg >> 8) & 0xFF, p[1], alpha);
        p[2] = fast_blend_u8((fg >> 16) & 0xFF, p[2], alpha);
    }
}

static void fill_rect(int x, int y, int w, int h, uint32_t col) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_w) w = g_w - x;
    if (y + h > g_h) h = g_h - y;
    if (w <= 0 || h <= 0) return;
    if (g_bpp == 32) {
        if (col == 0) {
            if (x == 0 && (size_t)w * 4 == (size_t)g_line_len) {
                memset(g_fb + (size_t)y * g_line_len, 0, (size_t)h * g_line_len);
                return;
            }
            size_t row_bytes = (size_t)w * 4;
            for (int j = 0; j < h; j++)
                memset(g_fb + (size_t)(y + j) * g_line_len + (size_t)x * 4, 0, row_bytes);
            return;
        }
        uint64_t col64 = ((uint64_t)col << 32) | (uint64_t)col;
        for (int j = 0; j < h; j++) {
            uint32_t *row = (uint32_t *)(g_fb + (size_t)(y + j) * g_line_len) + x;
            int i = 0;
            if (((uintptr_t)row & 7u) && w > 0) { row[0] = col; i = 1; }
            for (; i + 1 < w; i += 2) *(uint64_t *)(row + i) = col64;
            if (i < w) row[i] = col;
        }
    } else if (g_bpp == 24) {
        uint8_t c0 = col & 0xFF, c1 = (col >> 8) & 0xFF, c2 = (col >> 16) & 0xFF;
        for (int j = 0; j < h; j++) {
            uint8_t *p = g_fb + (size_t)(y + j) * g_line_len + (size_t)x * 3;
            for (int i = 0; i < w; i++) { p[0] = c0; p[1] = c1; p[2] = c2; p += 3; }
        }
    }
}

static void draw_rect_outline(int x, int y, int w, int h, int t, uint32_t col) {
    fill_rect(x, y, w, t, col);
    fill_rect(x, y + h - t, w, t, col);
    fill_rect(x, y, t, h, col);
    fill_rect(x + w - t, y, t, h, col);
}

static void fill_circle(int cx, int cy, int r, uint32_t col) {
    int rr = r * r;
    for (int dy = -r; dy <= r; dy++) {
        int yy = cy + dy;
        if (yy < 0 || yy >= g_h) continue;
        int dy2 = dy * dy;
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy2 <= rr) put_px(cx + dx, yy, col);
        }
    }
}

/* Smooth anti-aliased thin ring (clean circular transport buttons) */
static void draw_aa_ring(int cx, int cy, float r, float thick, uint8_t cr, uint8_t cg, uint8_t cb) {
    int rad = (int)(r + thick + 2.0f);
    float half_t = thick * 0.5f;
    for (int dy = -rad; dy <= rad; dy++) {
        int yy = cy + dy;
        if (yy < 0 || yy >= g_h) continue;
        for (int dx = -rad; dx <= rad; dx++) {
            float dist = sqrtf((float)(dx * dx + dy * dy));
            float diff = fabsf(dist - r);
            if (diff <= half_t + 1.0f) {
                float cov = 1.0f - (diff - half_t);
                if (cov < 0.0f) cov = 0.0f;
                if (cov > 1.0f) cov = 1.0f;
                blend_px(cx + dx, yy, cr, cg, cb, (uint8_t)(cov * 255.0f));
            }
        }
    }
}

static void draw_line_thick(int x0, int y0, int x1, int y1, int thick, uint32_t col) {
    int dx = abs(x1 - x0), dy = abs(y1 - y0);
    int steps = dx > dy ? dx : dy;
    if (steps < 1) steps = 1;
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (x1 - x0) * i / steps;
        int y = y0 + (y1 - y0) * i / steps;
        fill_rect(x - thick / 2, y - thick / 2, thick, thick, col);
    }
}

/* Crisp filled triangle (for Play, Prev, Next, Volume ramp icons) */
static void fill_tri_right(int x, int y_mid, int w, int half_h, uint32_t col) {
    for (int i = 0; i < w; i++) {
        int h = half_h * (w - i) / w;
        fill_rect(x + i, y_mid - h, 1, h * 2 + 1, col);
    }
}

static void fill_tri_left(int x_right, int y_mid, int w, int half_h, uint32_t col) {
    for (int i = 0; i < w; i++) {
        int h = half_h * (w - i) / w;
        fill_rect(x_right - i, y_mid - h, 1, h * 2 + 1, col);
    }
}

/* ===================== TrueType Font Engine (stb_truetype + Full UTF-8 Japanese/Latin) ===================== */
static unsigned char *g_ttf_buf = NULL;
static stbtt_fontinfo g_font;
static int g_font_ok = 0;

static void init_ttf(void) {
    const char *paths[] = { "/assets/font_jp.ttf", "/assets/font.ttf", NULL };
    FILE *f = NULL;
    for (int i = 0; paths[i]; i++) {
        f = fopen(paths[i], "rb");
        if (f) break;
    }
    if (!f) { klog("font not found"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) { fclose(f); return; }
    g_ttf_buf = malloc((size_t)sz);
    if (!g_ttf_buf) { fclose(f); return; }
    if ((long)fread(g_ttf_buf, 1, (size_t)sz, f) == sz) {
        if (stbtt_InitFont(&g_font, g_ttf_buf, stbtt_GetFontOffsetForIndex(g_ttf_buf, 0))) {
            g_font_ok = 1;
            klog("TrueType UTF-8 font loaded cleanly");
        }
    }
    fclose(f);
}

/* Decode one UTF-8 codepoint and advance pointer */
static int utf8_next(const char **pp) {
    const unsigned char *p = (const unsigned char *)(*pp);
    if (!*p) return 0;
    unsigned char c = p[0];
    if (c < 0x80) { *pp += 1; return (int)c; }
    if ((c & 0xE0) == 0xC0 && p[1]) {
        int cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
        *pp += 2; return cp;
    }
    if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
        int cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        *pp += 3; return cp;
    }
    if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
        int cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        *pp += 4; return cp;
    }
    *pp += 1;
    return '?';
}

/* 1024-entry 4-way Set-Associative A8 Glyph Cache (eliminates per-frame stbtt rasterize/malloc!) */
typedef struct {
    int cp;
    uint16_t px;
    uint16_t w, h;
    int16_t xoff, yoff;
    float adv_px;
    uint32_t stamp;
    unsigned char *mask;
} wos_glyph_t;

static wos_glyph_t g_glyph_cache[256][4];
static uint32_t g_glyph_clock = 1;

static wos_glyph_t *glyph_get(int cp, int px_int, float scale) {
    if (!g_font_ok || px_int <= 0) return NULL;
    uint32_t hash = ((uint32_t)cp * 2654435761u) ^ ((uint32_t)px_int * 40503u);
    wos_glyph_t *set = g_glyph_cache[hash & 255u];
    int victim = 0;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int i = 0; i < 4; i++) {
        if (set[i].px == (uint16_t)px_int && set[i].cp == cp) {
            set[i].stamp = ++g_glyph_clock;
            return &set[i];
        }
        if (set[i].px == 0) {
            victim = i;
            oldest = 0;
        } else if (set[i].stamp < oldest) {
            oldest = set[i].stamp;
            victim = i;
        }
    }
    wos_glyph_t *e = &set[victim];
    if (e->mask) { stbtt_FreeBitmap(e->mask, NULL); e->mask = NULL; }
    int gw = 0, gh = 0, xoff = 0, yoff = 0, adv = 0, lsb = 0;
    e->mask = stbtt_GetCodepointBitmap(&g_font, scale, scale, cp, &gw, &gh, &xoff, &yoff);
    stbtt_GetCodepointHMetrics(&g_font, cp, &adv, &lsb);
    e->cp = cp;
    e->px = (uint16_t)px_int;
    e->w = (uint16_t)gw;
    e->h = (uint16_t)gh;
    e->xoff = (int16_t)xoff;
    e->yoff = (int16_t)yoff;
    e->adv_px = (float)adv * scale;
    e->stamp = ++g_glyph_clock;
    return e;
}

static int ttf_measure(float px_h, const char *s) {
    if (!g_font_ok || !s) return 0;
    int px_int = (int)(px_h + 0.5f);
    float scale = stbtt_ScaleForPixelHeight(&g_font, (float)px_int);
    float w = 0;
    const char *p = s;
    int prev_cp = 0;
    while (*p) {
        int cp = utf8_next(&p);
        if (prev_cp) w += stbtt_GetCodepointKernAdvance(&g_font, prev_cp, cp) * scale;
        wos_glyph_t *gl = glyph_get(cp, px_int, scale);
        if (gl) w += gl->adv_px;
        prev_cp = cp;
    }
    return (int)(w + 0.5f);
}

static void ttf_draw(int x, int y_baseline, float px_h, uint8_t r, uint8_t g, uint8_t b, const char *s) {
    if (!g_font_ok || !s) return;
    int px_int = (int)(px_h + 0.5f);
    float scale = stbtt_ScaleForPixelHeight(&g_font, (float)px_int);
    float fx = (float)x;
    const char *p = s;
    int prev_cp = 0;
    while (*p) {
        int cp = utf8_next(&p);
        if (prev_cp) fx += stbtt_GetCodepointKernAdvance(&g_font, prev_cp, cp) * scale;
        wos_glyph_t *gl = glyph_get(cp, px_int, scale);
        if (gl) {
            if (gl->mask) {
                int bx = (int)fx + gl->xoff;
                int by = y_baseline + gl->yoff;
                for (int j = 0; j < gl->h; j++) {
                    const unsigned char *mrow = gl->mask + j * gl->w;
                    for (int i = 0; i < gl->w; i++) {
                        uint8_t a = mrow[i];
                        if (a > 4) blend_px(bx + i, by + j, r, g, b, a);
                    }
                }
            }
            fx += gl->adv_px;
        }
        prev_cp = cp;
    }
}

static void ttf_draw_center(int cx, int y_baseline, float px_h, uint8_t r, uint8_t g, uint8_t b, const char *s) {
    int w = ttf_measure(px_h, s);
    ttf_draw(cx - w / 2, y_baseline, px_h, r, g, b, s);
}

static void ttf_draw_right(int rx, int y_baseline, float px_h, uint8_t r, uint8_t g, uint8_t b, const char *s) {
    int w = ttf_measure(px_h, s);
    ttf_draw(rx - w, y_baseline, px_h, r, g, b, s);
}

/* ===================== WCD9335 ALSA Direct Hardware Control ===================== */
static int g_alsa_fd = -1;
static char g_alsa_status[64] = "WCD9335 Checking...";
static char g_pcm_status[64]  = "Standby";
static wos_audio_route_t g_route = WOS_OUT_SPEAKER; /* Seamless: BT AirPods > 3.5mm > Speaker */
static volatile int g_vol_spk = 40;  /* Speaker volume 0..120 (default 40 = 1/3 bar) */
static volatile int g_vol_hph = 45;  /* Headphone volume 0..120 UNRESTRICTED (default 45) */
static volatile int g_vol_step = 40; /* Active volume for current route */
static volatile int g_muted = 0;     /* 1 = auto-muted (e.g. after 3.5mm unplug) until volume changed or replugged */
static volatile int g_jack_ui_dirty = 0; /* Set by dedicated instant jack thread to trigger UI refresh */
static volatile int g_unplug_automute = 1; /* 1 = auto-mute on 3.5mm->Speaker unplug (toggleable in Sound Settings) */
static volatile int g_dyn_norm = 0;        /* 1 = Dynamic Normalizer (constant perceived loudness across songs) */
static int g_amp_mode = 0;                 /* 0=CLS_H_HIFI (proven 100% rock-solid!), 1=CLS_AB (NORMAL_DSM_OUT), 2=CLS_H_LOHIFI */
static int g_bit24 = 0;                    /* Legacy flag; superseded by g_hires_mode (96kHz/24-bit S24_3LE!) */
static volatile int g_xfeed_mode = 1;      /* 0=OFF, 1=Meier Natural (650Hz/9.5dB), 2=Bauer Studio, 3=Holographic 250us ITD */
static volatile int g_iso226_on  = 1;      /* 1=ISO 226:2023 Dynamic Volume-Linked Equal-Loudness Contour */
static volatile int g_hires_mode = 0;      /* 0=96kHz/24-bit S24_3LE, 1=96kHz/16-bit, 2=48kHz/16-bit (Wannamaker-9) */
static volatile int g_phantasm_mode = 1;   /* 0=Off, 1=NEON APEX, 2=180g Vinyl MC, 3=Holographic Hall, 4=35mm Silk, 5=FEVER DREAM */
static volatile int g_hypersonic_on = 1;   /* 1=96kHz Oohashi/K2 Ultrasonic Harmonic Synthesizer (19-42 kHz) */
static volatile int g_master_dirty = 1;    /* Triggers smooth 42.7ms Hann crossfade when Mastering/Phantasm toggles */
static volatile int g_pcm_rate = 48000;    /* Active hardware PCM rate (48000 or 96000) */
static int g_s24_3le_ok = -1;              /* -1=untested, 1=S24_3LE OK, 0=fallback */
static int g_96k_ok = -1;                  /* -1=untested, 1=96kHz OK, 0=fallback */
static volatile int g_route_dirty = 0;
static volatile int g_amp_dirty = 0;       /* 1 = force clean PCM reopen when changing WCD9335 Amp Mode */
static volatile uint32_t g_track_sr = 48000;
static volatile uint32_t g_track_bps = 16;
static volatile int g_track_eof = 0;
static volatile int g_seek_req_sec = -1;
static int g_progress_sec = 0, g_duration_sec = 229;
static volatile uint64_t g_audio_frames_played = 0;
static volatile int g_audio_pos_ms = 0;
static uint64_t g_vol_overlay_until_ms = 0;

static inline int current_vol_max(void) {
    return 120;
}

/* Unrestricted, smooth perceptual volume -> linear gain (0..120 on BOTH Headphones and Speakers!). */
static float vol_step_to_gain(int step, int muted, wos_audio_route_t route) {
    if (muted || step <= 0) return 0.0f;
    if (step > 120) step = 120;
    float norm = (float)step / 120.0f;
    float db;
    if (route == WOS_OUT_HEADPHONE) {
        /* Natural, lively curve: steps 1..10 taper -54..-36 dB, steps 10..120 span -36..0 dB full scale */
        if (step < 10) db = -54.0f + 1.8f * (float)step;
        else           db = -36.0f + 36.0f * ((float)(step - 10) / 110.0f);
    } else {
        db = -42.0f * (1.0f - norm);
    }
    return powf(10.0f, db / 20.0f);
}

static void populate_sound_nodes(void) {
    DIR *d = opendir("/sys/class/sound");
    if (!d) return;
    mkdir("/dev/snd", 0755);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char devpath[128], sysdev[160], buf[64] = {0};
        snprintf(devpath, sizeof(devpath), "/dev/snd/%.64s", de->d_name);
        if (access(devpath, F_OK) == 0) continue;
        snprintf(sysdev, sizeof(sysdev), "/sys/class/sound/%.64s/dev", de->d_name);
        int fd = open(sysdev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            unsigned int maj = 0, min = 0;
            if (sscanf(buf, "%u:%u", &maj, &min) == 2) {
                mknod(devpath, S_IFCHR | 0666, makedev(maj, min));
            }
        }
    }
    closedir(d);
}

static int alsa_open(void) {
    if (g_alsa_fd >= 0) return g_alsa_fd;
    populate_sound_nodes();
    g_alsa_fd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
    if (g_alsa_fd >= 0) snprintf(g_alsa_status, sizeof(g_alsa_status), "WCD9335 Tasha DAC Online");
    else                snprintf(g_alsa_status, sizeof(g_alsa_status), "DAC Offline (%d)", errno);
    return g_alsa_fd;
}

typedef struct {
    char name[64];
    int found; /* 1=valid, -1=not found */
    struct snd_ctl_elem_info info;
} alsa_elem_cache_t;
static alsa_elem_cache_t g_alsa_cache[64];
static int g_alsa_cache_n = 0;
static pthread_mutex_t g_alsa_mtx = PTHREAD_MUTEX_INITIALIZER;

static int alsa_find_elem(int fd, const char *name, struct snd_ctl_elem_info *info) {
    for (int c = 0; c < g_alsa_cache_n; c++) {
        if (strcmp(g_alsa_cache[c].name, name) == 0) {
            if (g_alsa_cache[c].found < 0) return -1;
            *info = g_alsa_cache[c].info;
            return 0;
        }
    }
    memset(info, 0, sizeof(*info));
    info->id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy((char *)info->id.name, name, sizeof(info->id.name) - 1);
    int found = (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, info) == 0) ? 0 : -1;

    if (found < 0) {
        /* Fallback: case-insensitive scan of all mixer controls (runs ONCE per name, then cached!) */
        struct snd_ctl_elem_list list;
        memset(&list, 0, sizeof(list));
        if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) == 0 && list.count > 0) {
            struct snd_ctl_elem_id *ids = calloc(list.count, sizeof(*ids));
            if (ids) {
                list.space = list.count;
                list.pids = ids;
                if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) == 0) {
                    for (unsigned int i = 0; i < list.used; i++) {
                        if (strcasecmp((const char *)ids[i].name, name) == 0) {
                            memset(info, 0, sizeof(*info));
                            info->id = ids[i];
                            if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, info) == 0) { found = 0; break; }
                        }
                    }
                }
                free(ids);
            }
        }
    }
    if (g_alsa_cache_n < 64) {
        snprintf(g_alsa_cache[g_alsa_cache_n].name, sizeof(g_alsa_cache[0].name), "%.63s", name);
        g_alsa_cache[g_alsa_cache_n].found = (found == 0) ? 1 : -1;
        if (found == 0) g_alsa_cache[g_alsa_cache_n].info = *info;
        g_alsa_cache_n++;
    }
    return found;
}

static int alsa_get_int(const char *name) {
    pthread_mutex_lock(&g_alsa_mtx);
    int fd = alsa_open();
    if (fd < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -999; }
    struct snd_ctl_elem_info info;
    if (alsa_find_elem(fd, name, &info) < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -998; }
    struct snd_ctl_elem_value ev;
    memset(&ev, 0, sizeof(ev));
    ev.id = info.id;
    int rc = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &ev);
    pthread_mutex_unlock(&g_alsa_mtx);
    if (rc < 0) return -997;
    return (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) ? (int)ev.value.enumerated.item[0] : (int)ev.value.integer.value[0];
}

static int alsa_set_int(const char *name, long val) {
    pthread_mutex_lock(&g_alsa_mtx);
    int fd = alsa_open();
    if (fd < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -1; }
    struct snd_ctl_elem_info info;
    if (alsa_find_elem(fd, name, &info) < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -2; }
    struct snd_ctl_elem_value ev;
    memset(&ev, 0, sizeof(ev));
    ev.id = info.id;
    for (unsigned int i = 0; i < info.count && i < 128; i++) ev.value.integer.value[i] = val;
    int rc = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &ev);
    pthread_mutex_unlock(&g_alsa_mtx);
    return rc;
}

static int alsa_set_enum(const char *name, const char *item_name) {
    pthread_mutex_lock(&g_alsa_mtx);
    int fd = alsa_open();
    if (fd < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -1; }
    struct snd_ctl_elem_info info;
    if (alsa_find_elem(fd, name, &info) < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -2; }
    if (info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) { pthread_mutex_unlock(&g_alsa_mtx); return -3; }
    int match = -1;
    for (unsigned int idx = 0; idx < info.value.enumerated.items; idx++) {
        info.value.enumerated.item = idx;
        if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0 &&
            strcasecmp(info.value.enumerated.name, item_name) == 0) {
            match = (int)idx;
            break;
        }
    }
    if (match < 0) { pthread_mutex_unlock(&g_alsa_mtx); return -4; }
    struct snd_ctl_elem_value ev;
    memset(&ev, 0, sizeof(ev));
    ev.id = info.id;
    for (unsigned int i = 0; i < info.count && i < 128; i++) ev.value.enumerated.item[i] = (unsigned int)match;
    int rc = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &ev);
    pthread_mutex_unlock(&g_alsa_mtx);
    return rc;
}

/* WCD9335 (tasha) routes verified verbatim against stock 602SO /vendor/etc/mixer_paths_tasha.xml:
 *   SLIMBUS_0_RX -> AIF_MIX1_PB (NOT AIF1_PB!) -> SLIM RX0/RX1
 *   3.5mm   : SLIM RX0/RX1 -> RX INT1_1/INT2_1 MIX1 INP0 -> INT1/INT2 DEM MUX (CLSH_DSM_OUT) -> HPHL/HPHR PA
 *   Speaker : SLIM RX0/RX1 -> RX INT7_1/INT8_1 MIX1 INP0 -> COMP7/COMP8 -> WSA881x SpkrLeft/SpkrRight */
static void route_wcd9335_output(void) {
    const int spk = (g_route == WOS_OUT_SPEAKER);
    const int hph = (g_route == WOS_OUT_HEADPHONE);
    int r_mm1 = alsa_set_int("SLIMBUS_0_RX Audio Mixer MultiMedia1", 1);
    int r_ch  = alsa_set_enum("SLIM_0_RX Channels", "Two");
    int r_rx0 = alsa_set_enum("SLIM RX0 MUX", "AIF_MIX1_PB");
    int r_rx1 = alsa_set_enum("SLIM RX1 MUX", "AIF_MIX1_PB");
    (void)alsa_set_enum("RX INT1_1 MIX1 INP0", hph ? "RX0" : "ZERO");
    (void)alsa_set_enum("RX INT2_1 MIX1 INP0", hph ? "RX1" : "ZERO");
    (void)alsa_set_enum("RX INT1_2 MUX", "ZERO");
    (void)alsa_set_enum("RX INT2_2 MUX", "ZERO");
    /* CRITICAL (602SO WCD9335 Tasha): HPHL/HPHR DAPM ONLY routes CLSH_DSM_OUT!
     * Switching to NORMAL_DSM_OUT disconnects HPH PA completely -> total silence! Always lock CLSH_DSM_OUT!
     * Force a 0->1 transition once on startup if ever left desynced in NORMAL_DSM_OUT! */
    static int s_dem_repaired = 0;
    if (!s_dem_repaired) {
        (void)alsa_set_enum("RX INT1 DEM MUX", "NORMAL_DSM_OUT");
        (void)alsa_set_enum("RX INT2 DEM MUX", "NORMAL_DSM_OUT");
        s_dem_repaired = 1;
    }
    int r_d1 = alsa_set_enum("RX INT1 DEM MUX", "CLSH_DSM_OUT");
    int r_d2 = alsa_set_enum("RX INT2 DEM MUX", "CLSH_DSM_OUT");
    int r_i7  = alsa_set_enum("RX INT7_1 MIX1 INP0", spk ? "RX0" : "ZERO");
    int r_i8  = alsa_set_enum("RX INT8_1 MIX1 INP0", spk ? "RX1" : "ZERO");
    (void)alsa_set_int("RX1 Mix Digital Volume", 84);
    (void)alsa_set_int("RX2 Mix Digital Volume", 84);
    (void)alsa_set_int("RX7 Mix Digital Volume", 84);
    (void)alsa_set_int("RX8 Mix Digital Volume", 84);
    (void)alsa_set_int("COMP7 Switch", spk);
    (void)alsa_set_int("COMP8 Switch", spk);
    int r_sl  = alsa_set_int("SpkrLeft COMP Switch", spk);
    (void)alsa_set_int("SpkrRight COMP Switch", spk);
    (void)alsa_set_int("SpkrLeft BOOST Switch", spk);
    (void)alsa_set_int("SpkrRight BOOST Switch", spk);
    (void)alsa_set_int("SpkrLeft VISENSE Switch", spk);
    (void)alsa_set_int("SpkrRight VISENSE Switch", spk);
    (void)alsa_set_int("SpkrLeft SWR DAC_Port Switch", spk);
    (void)alsa_set_int("SpkrRight SWR DAC_Port Switch", spk);
    /* Fallback to WCD9335 direct front EAR speaker only if SpkrLeft is unavailable */
    const int ear = (spk && r_sl < 0);
    if (ear) {
        (void)alsa_set_enum("RX INT7_1 MIX1 INP0", "ZERO");
        (void)alsa_set_enum("RX INT8_1 MIX1 INP0", "ZERO");
        (void)alsa_set_enum("SLIM_0_RX Channels", "One");
    }
    int r_ear = alsa_set_enum("RX INT0_1 MIX1 INP0", ear ? "RX0" : "ZERO");
    (void)alsa_set_enum("RX INT0 DEM MUX", "CLSH_DSM_OUT");
    (void)alsa_set_enum("EAR PA Gain", "G_6_DB");
    (void)alsa_set_int("RX0 Mix Digital Volume", 84);
    (void)alsa_set_int("RX0 Digital Volume", (ear && !g_muted && g_vol_step > 0) ? 82 : 0);
    (void)alsa_set_enum("PM8996_Ear_Enable_States", ear ? "Enable" : "Disable");
    char sbuf[192];
    snprintf(sbuf, sizeof(sbuf), "mm1=%d ch=%d rx0=%d rx1=%d d1=%d d2=%d i7=%d i8=%d sl=%d ear=%d hph=%d amp=%d\n",
             r_mm1, r_ch, r_rx0, r_rx1, r_d1, r_d2, r_i7, r_i8, r_sl, r_ear, hph, g_amp_mode);
    int sfd = open("/run/kurogane-alsa.status", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (sfd >= 0) { (void)write(sfd, sbuf, strlen(sbuf)); close(sfd); }
}

/* ===================== Real ALSA PCM Audio Thread + Kurogane DSP Engine ===================== */
static volatile int g_playing = 0;
static volatile int g_audio_req_restart = 0;
static volatile pid_t g_active_ff_pid = -1;
static volatile pid_t g_active_curl_pid = -1;
static volatile int g_dsp_dirty = 1;
static char g_play_path[256] = "";
static wm_config g_dsp_cfg;
static pthread_mutex_t g_dsp_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_track_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_fir_mtx = PTHREAD_MUTEX_INITIALIZER;

/* ===================== AutoEq 4800-Tap Minimum-Phase FIR Convolver ===================== */
#define MAX_FIR_PROFILES 16
static wos_fir_t *g_fir = NULL;
static char g_fir_names[MAX_FIR_PROFILES][64];
static char g_fir_paths[MAX_FIR_PROFILES][256];
static int g_fir_count = 0;
static volatile int g_fir_idx = 1; /* 0=OFF, 1=Shure SE215 (oratory1990 4800-tap FIR), 2+=SD AutoEq WAVs */
static volatile int g_fir_dirty = 1;
static int g_fir_loaded_idx = -1;
static volatile int g_setting_fade = 0; /* 1 = fade live audio to 0 before applying FIR/DirectSource switch -> ZERO click! */

static void scan_autoeq_profiles(void) {
    pthread_mutex_lock(&g_fir_mtx);
    g_fir_count = 0;
    snprintf(g_fir_names[g_fir_count], 64, "OFF");
    g_fir_paths[g_fir_count][0] = '\0';
    g_fir_count++;
    if (access("/assets/autoeq_se215.wav", R_OK) == 0) {
        snprintf(g_fir_names[g_fir_count], 64, "Shure SE215 (4800t FIR)");
        snprintf(g_fir_paths[g_fir_count], 256, "/assets/autoeq_se215.wav");
        g_fir_count++;
    }
    /* Built-in Wired Apple EarPods (Rtings HMS II.3 4800-tap Minimum-Phase 48kHz AutoEq FIR) */
    snprintf(g_fir_names[g_fir_count], 64, "Apple EarPods (4800t FIR)");
    snprintf(g_fir_paths[g_fir_count], 256, "builtin://earpods");
    g_fir_count++;
    DIR *d = opendir("/mnt/sd/AutoEq");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && g_fir_count < MAX_FIR_PROFILES) {
            if (de->d_name[0] == '.') continue;
            const char *dot = strrchr(de->d_name, '.');
            if (dot && strcasecmp(dot, ".wav") == 0) {
                char nm[64];
                snprintf(nm, sizeof(nm), "%.58s", de->d_name);
                char *nd = strrchr(nm, '.');
                if (nd) *nd = '\0';
                snprintf(g_fir_names[g_fir_count], 64, "%s", nm);
                snprintf(g_fir_paths[g_fir_count], 256, "/mnt/sd/AutoEq/%.180s", de->d_name);
                g_fir_count++;
            }
        }
        closedir(d);
    }
    if (g_fir_idx < 0 || g_fir_idx >= g_fir_count) g_fir_idx = (g_fir_count > 1) ? 1 : 0;
    g_fir_dirty = 1;
    pthread_mutex_unlock(&g_fir_mtx);
}

static int load_fir_profile_locked(int idx) {
    if (!g_fir || idx <= 0 || idx >= g_fir_count || !g_fir_paths[idx][0]) return -1;
    if (strcmp(g_fir_paths[idx], "builtin://earpods") == 0) {
        return wos_fir_load_s16_mono(g_fir, WOS_EARPODS_FIR_S16, WOS_EARPODS_FIR_TAPS);
    }
    return wos_fir_load_wav(g_fir, g_fir_paths[idx]);
}

static void hw_param_set_mask(struct snd_pcm_hw_params *p, int var, unsigned int bit) {
    struct snd_mask *m = &p->masks[var - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m->bits, 0, sizeof(m->bits));
    m->bits[bit / 32] = (1U << (bit % 32));
}

static void hw_param_set_min(struct snd_pcm_hw_params *p, int var, unsigned int val) {
    struct snd_interval *i = &p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    i->min = val; i->max = val; i->integer = 1;
}

static void hw_param_set_range(struct snd_pcm_hw_params *p, int var, unsigned int mn, unsigned int mx) {
    struct snd_interval *i = &p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    i->min = mn; i->max = mx; i->integer = 1;
}

static volatile int g_pcm_is_24bit = 0;

static int open_pcm_cfg(unsigned int rate, int want_24_3le) {
    populate_sound_nodes();
    const char *devs[] = { "/dev/snd/pcmC0D0p", "/dev/snd/pcmC0D15p", NULL };
    int fd = -1;
    for (int i = 0; devs[i]; i++) {
        fd = open(devs[i], O_RDWR | O_CLOEXEC);
        if (fd >= 0) break;
    }
    if (fd < 0) { snprintf(g_pcm_status, sizeof(g_pcm_status), "PCM Open Err %d", errno); return -1; }

    struct snd_pcm_hw_params hp;
    memset(&hp, 0, sizeof(hp));
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_MASK; i <= SNDRV_PCM_HW_PARAM_LAST_MASK; i++)
        memset(hp.masks[i - SNDRV_PCM_HW_PARAM_FIRST_MASK].bits, 0xFF, sizeof(hp.masks[0].bits));
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; i++) {
        hp.intervals[i - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min = 0;
        hp.intervals[i - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].max = ~0U;
    }
    hp.rmask = ~0U;
    hw_param_set_mask(&hp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    hw_param_set_mask(&hp, SNDRV_PCM_HW_PARAM_FORMAT, want_24_3le ? SNDRV_PCM_FORMAT_S24_3LE : SNDRV_PCM_FORMAT_S16_LE);
    hw_param_set_mask(&hp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, want_24_3le ? 24 : 16);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_FRAME_BITS, want_24_3le ? 48 : 32);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_RATE, rate);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 2048);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_PERIOD_BYTES, want_24_3le ? 12288 : 8192);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_PERIODS, want_24_3le ? 4 : 8);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, want_24_3le ? 8192 : 16384);
    hw_param_set_min(&hp, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, want_24_3le ? 49152 : 65536);

    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) < 0) {
        int e = errno;
        FILE *lf = fopen("/tmp/pcm.log", "a");
        if (lf) { fprintf(lf, "hw_params(rate=%u s24_3le=%d) failed errno=%d\n", rate, want_24_3le, e); fclose(lf); }
        close(fd);
        return -1;
    }
    struct snd_pcm_sw_params sp;
    memset(&sp, 0, sizeof(sp));
    sp.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sp.period_step = 1;
    sp.avail_min = 2048;
    /* CRITICAL for MSM8996 Q6 ADSP: Q6 ASM immediately swallows 1-2 periods into its internal FIFO!
     * Buffering 3-4 periods (6144/8192 frames) before DMA trigger guarantees 0 XRUN! */
    sp.start_threshold = want_24_3le ? 6144 : 8192;
    sp.stop_threshold = want_24_3le ? 8192 : 16384;
    sp.boundary = 1073741824UL;
    (void)ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sp);
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        int e = errno;
        FILE *lf = fopen("/tmp/pcm.log", "a");
        if (lf) { fprintf(lf, "prepare(rate=%u s24_3le=%d) failed errno=%d\n", rate, want_24_3le, e); fclose(lf); }
        close(fd);
        return -1;
    }
    (void)alsa_set_int("Playback 0 Volume", 0x2000);
    g_pcm_is_24bit = want_24_3le;
    g_pcm_rate = (int)rate;
    {
        FILE *lf = fopen("/tmp/pcm.log", "a");
        if (lf) { fprintf(lf, "opened OK: rate=%u s24_3le=%d amp=%d\n", rate, want_24_3le, g_amp_mode); fclose(lf); }
    }
    snprintf(g_pcm_status, sizeof(g_pcm_status), "PCM %ukHz %d-bit %s",
             rate / 1000U, want_24_3le ? 24 : 16,
             (rate >= 96000) ? "(Apodizing 2x)" : "(Wannamaker-9)");
    return fd;
}

static int open_pcm_audio(void) {
    /* WSA881x smart speakers ALWAYS run rock-solid native 48 kHz S16_LE!
     * WCD9335 3.5mm Headphone DAC unlocks true 96 kHz / 24-bit S24_3LE & 96 kHz S16_LE! */
    if (g_route == WOS_OUT_HEADPHONE) {
        if (g_hires_mode == 0 && g_96k_ok != 0 && g_s24_3le_ok != 0) {
            (void)alsa_set_enum("SLIM_0_RX SampleRate", "KHZ_96");
            (void)alsa_set_enum("SLIM_0_RX Format", "S24_3LE");
            int fd = open_pcm_cfg(96000, 1);
            if (fd >= 0) { g_96k_ok = 1; g_s24_3le_ok = 1; return fd; }
            g_s24_3le_ok = 0;
        }
        if (g_hires_mode <= 1 && g_96k_ok != 0) {
            (void)alsa_set_enum("SLIM_0_RX SampleRate", "KHZ_96");
            (void)alsa_set_enum("SLIM_0_RX Format", "S16_LE");
            int fd = open_pcm_cfg(96000, 0);
            if (fd >= 0) { g_96k_ok = 1; return fd; }
            g_96k_ok = 0;
        }
    }
    (void)alsa_set_enum("SLIM_0_RX SampleRate", "KHZ_48");
    (void)alsa_set_enum("SLIM_0_RX Format", "S16_LE");
    int fd = open_pcm_cfg(48000, 0);
    if (fd < 0) snprintf(g_pcm_status, sizeof(g_pcm_status), "PCM HW Err %d", errno);
    return fd;
}

static void apply_dac_all(void);
static void enforce_safe_hph_gain(void);
static void silence_old_route_fast(wos_audio_route_t new_r);

static volatile unsigned long g_xrun_count = 0;

/* Complete PCM write loop: handles packed 24-bit S24_3LE (6B/frame) & 16-bit S16_LE (4B/frame), partial writes, EPIPE & ESTRPIPE resume! */
static void write_pcm_frames(int *pfd_ptr, void *buf, unsigned int frames) {
    if (*pfd_ptr < 0 || frames == 0) return;
    unsigned int bpf = g_pcm_is_24bit ? 6U : 4U;
    unsigned int off = 0;
    int retries = 0;
    while (off < frames && *pfd_ptr >= 0) {
        struct snd_xferi x;
        memset(&x, 0, sizeof(x));
        x.buf = (uint8_t *)buf + (size_t)off * bpf;
        x.frames = frames - off;
        if (ioctl(*pfd_ptr, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) {
            if (errno == EPIPE || errno == ESTRPIPE) {
                /* MSM8996 Q6 ASM (msm-pcm-q6-v2) wedges msm_pcm_copy() into 250ms wait_event_timeout slow-mo
                 * if PREPARE is called after XRUN/DROP without reopening the PCM fd!
                 * Cleanly close & let audio_thread_fn reopen a fresh Q6 ASM session (0 slow-mo guaranteed!). */
                g_xrun_count++;
                ioctl(*pfd_ptr, SNDRV_PCM_IOCTL_DROP);
                close(*pfd_ptr);
                *pfd_ptr = -1;
                return;
            }
            if (errno == EINTR && retries < 3) { retries++; continue; }
            {
                int e = errno;
                FILE *lf = fopen("/tmp/pcm.log", "a");
                if (lf) { fprintf(lf, "writei failed errno=%d 24b=%d amp=%d\n", e, g_pcm_is_24bit, g_amp_mode); fclose(lf); }
            }
            snprintf(g_pcm_status, sizeof(g_pcm_status), "PCM Err %d", errno);
            close(*pfd_ptr);
            *pfd_ptr = -1;
            usleep(120000);
            return;
        }
        if (x.result > 0) {
            off += (unsigned int)x.result;
        } else {
            break;
        }
    }
}

static void prime_pcm_and_enforce_gain(int *pfd_ptr, uint8_t *zbuf) {
    if (!pfd_ptr || *pfd_ptr < 0) return;
    /* Prime exact start_threshold frames (6144 for S24_3LE, 8192 for S16_LE) so Q6 ASM DMA
     * ACTUALLY starts and WCD9335 HPH PA POST_PMU completes BEFORE enforce_safe_hph_gain()! */
    if (g_pcm_is_24bit) {
        write_pcm_frames(pfd_ptr, zbuf, 4096);
        write_pcm_frames(pfd_ptr, zbuf, 2048);
    } else {
        write_pcm_frames(pfd_ptr, zbuf, 4096);
        write_pcm_frames(pfd_ptr, zbuf, 4096);
    }
    if (*pfd_ptr >= 0 && g_route == WOS_OUT_HEADPHONE) {
        usleep(5000);
        enforce_safe_hph_gain();
    }
}

/* 2nd-Order Psychoacoustic Noise-Shaped TPDF Dither + 4Hz Subsonic DC Blocker -> True 24-bit S24_LE or S16_LE */
static uint32_t g_dither_rng = 0x12345678u;
static inline double tpdf_dither_lsb_d(void) {
    g_dither_rng = g_dither_rng * 1664525u + 1013904223u;
    double r1 = (double)(g_dither_rng >> 8) * (1.0 / 16777216.0);
    g_dither_rng = g_dither_rng * 1664525u + 1013904223u;
    double r2 = (double)(g_dither_rng >> 8) * (1.0 / 16777216.0);
    return (r1 - r2);
}

static inline double soft_peak_guard_d(double x) {
    /* Transparent below -0.35 dBFS (0.96), smooth soft-knee above -> ZERO harsh digital clipping! */
    if (x > 0.96)  return 0.96 + 0.039 * tanh((x - 0.96) / 0.039);
    if (x < -0.96) return -0.96 + 0.039 * tanh((x + 0.96) / 0.039);
    return x;
}

typedef struct {
    double dc_x1[2], dc_y1[2]; /* 4 Hz DC blocker state */
    double ns_e1[2], ns_e2[2]; /* 2nd-order noise-shaping error feedback */
} wos_out_stage_t;

static void wos_out_stage_reset(wos_out_stage_t *st) {
    memset(st, 0, sizeof(*st));
}

static void apply_gain_and_dither_f32_to_pcm(const float *fbuf, void *out_buf, int frames,
                                             float *cur_gain, float target_gain,
                                             wos_out_stage_t *st, int is_24bit) {
    double g = (double)(*cur_gain);
    const double tg = (double)target_gain;
    const double alpha = 0.0025; /* ~25 ms smooth ramp at 48 kHz */
    const double dc_r = 0.99947; /* 4 Hz subsonic DC blocker at 48 kHz */
    const double scale = is_24bit ? 8388607.0 : 32767.0;
    const double cmin  = is_24bit ? -8388608.0 : -32768.0;
    const double cmax  = is_24bit ?  8388607.0 :  32767.0;
    int32_t *out32 = (int32_t *)out_buf;
    int16_t *out16 = (int16_t *)out_buf;

    for (int i = 0; i < frames; i++) {
        g += (tg - g) * alpha;
        if (fabs(g - tg) < 1e-6) g = tg;
        for (int ch = 0; ch < 2; ch++) {
            double x = (double)fbuf[i * 2 + ch];
            /* 1. Transparent 4 Hz DC blocker (prevents diaphragm bias & click on SE215) */
            double y = x - st->dc_x1[ch] + dc_r * st->dc_y1[ch];
            if (fabs(y) < 1e-24) y = 0.0;
            st->dc_x1[ch] = x;
            st->dc_y1[ch] = y;

            /* 2. Soft-knee peak guard + scale to 24-bit or 16-bit */
            double s = soft_peak_guard_d(y * g) * scale;

            /* 3. 2nd-order psychoacoustic noise-shaped TPDF dither (pushes noise above 18 kHz!) */
            double shaped = s - 1.50 * st->ns_e1[ch] + 0.56 * st->ns_e2[ch];
            double q = floor(shaped + tpdf_dither_lsb_d() + 0.5);
            if (q > cmax) q = cmax;
            else if (q < cmin) q = cmin;
            double err = q - shaped;
            if (fabs(err) > 4.0) err = 0.0; /* stability guard on overload */
            st->ns_e2[ch] = st->ns_e1[ch];
            st->ns_e1[ch] = err;

            if (is_24bit) out32[i * 2 + ch] = (int32_t)q;
            else          out16[i * 2 + ch] = (int16_t)q;
        }
    }
    *cur_gain = (float)g;
}

static void pin_current_thread_cpu(int cpu_id) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu_id, &set);
    (void)sched_setaffinity(0, sizeof(set), &set);
}

static void unpin_child_to_little_cores(void) {
    /* Move forked ffmpeg/curl off audio_thread's dedicated RT CPU3 onto LITTLE cores (CPU0/1, SCHED_OTHER) */
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    CPU_SET(1, &set);
    (void)sched_setaffinity(0, sizeof(set), &set);
    struct sched_param sp = { .sched_priority = 0 };
    (void)sched_setscheduler(0, SCHED_OTHER, &sp);
}

static void enable_all_kryo_cores(void) {
    /* Bring secondary Kryo cores online cleanly (proven zero-panic in Trial #435!):
     *   cpu0, cpu1 = 1.59 GHz LITTLE Kryo (IRQs, background art/ffmpeg/Wi-Fi)
     *   cpu2, cpu3 = 2.15 GHz BIG Kryo    (dedicated UI on cpu2, Audio DSP/FIR on cpu3!) */
    write_str("/sys/devices/system/cpu/cpu1/online", "1");
    write_str("/sys/devices/system/cpu/cpu2/online", "1");
    write_str("/sys/devices/system/cpu/cpu3/online", "1");
}

static void *audio_thread_fn(void *arg) {
    (void)arg;
    /* Pin audio DSP + 4800-tap FIR to dedicated 2.15 GHz BIG Kryo core (cpu3) */
    pin_current_thread_cpu(3);
    /* Elevate audio thread priority so single-core (maxcpus=1) UI redraws NEVER preempt audio! */
    struct sched_param sp = { .sched_priority = 20 };
    if (pthread_setschedparam(pthread_self(), SCHED_RR, &sp) != 0) {
        (void)setpriority(PRIO_PROCESS, 0, -16);
    }

    uint8_t *buf   = (uint8_t *)calloc(1, 4096 * 6); /* Sized for 96kHz 24-bit S24_3LE (6B/frame) & 16-bit S16_LE (4B/frame)! */
    uint8_t *zbuf  = (uint8_t *)calloc(1, 4096 * 6);
    float *fbuf96  = (float *)calloc(1, 4096 * 2 * sizeof(float));
    int16_t wtmp[2048 * 2];
    float fbuf[2048 * 2];
    float old_fbuf[2048 * 2];   /* For zero-click, zero-dropout 42.7ms studio crossfade on DSP / FIR / Mastering switch! */
    float raw_in[2048 * 2];
    int cur_direct_src = g_dsp_cfg.direct_source;
    int cur_fir_idx = g_fir_idx;
    int cur_xfeed_mode = g_xfeed_mode;
    int cur_iso226_on = g_iso226_on;
    int cur_phantasm_mode = g_phantasm_mode;
    int cur_hypersonic_on = g_hypersonic_on;
    wos_resampler_t *rs = (wos_resampler_t *)calloc(1, sizeof(wos_resampler_t));
    wos_up2x_t *up2x = (wos_up2x_t *)calloc(1, sizeof(wos_up2x_t));
    wos_phantasm_t *ph = (wos_phantasm_t *)calloc(1, sizeof(wos_phantasm_t));
    if (ph) wos_phantasm_init(ph, cur_phantasm_mode, cur_hypersonic_on);
    wos_xfeed_t xfeed;
    memset(&xfeed, 0, sizeof(xfeed));
    wos_xfeed_configure(&xfeed, cur_xfeed_mode);
    wos_iso226_t iso226;
    memset(&iso226, 0, sizeof(iso226));
    iso226.last_att_db = -999.0;
    wos_master_out_t out_st;
    wos_master_out_reset(&out_st);
    int pfd = -1;
    int paused_blocks = 0;
    FILE *wav = NULL;
    drflac *flac = NULL;
    drmp3 mp3;
    int mp3_open = 0;
    int ff_fd = -1;
    pid_t ff_pid = -1;
    pid_t curl_pid = -1;
    uint64_t ff_frames_read = 0;
    char ff_path[256] = "";
    float cur_gain = 0.0f;
    wm_chain *dsp = wm_chain_create(48000, &g_dsp_cfg);

    while (1) {
        /* When paused/silent, apply pending DSP/FIR/Mastering changes immediately without waiting for an audio block */
        if (!g_playing || cur_gain <= 0.005f) {
            if (g_dsp_dirty && dsp) {
                pthread_mutex_lock(&g_dsp_mtx);
                wm_config ncfg = g_dsp_cfg;
                g_dsp_dirty = 0;
                pthread_mutex_unlock(&g_dsp_mtx);
                if (cur_direct_src && !ncfg.direct_source) wm_chain_reset(dsp);
                wm_chain_set_config(dsp, &ncfg);
                cur_direct_src = ncfg.direct_source;
            }
            if (g_fir_dirty && g_fir) {
                pthread_mutex_lock(&g_fir_mtx);
                g_fir_dirty = 0;
                cur_fir_idx = g_fir_idx;
                if (cur_fir_idx > 0 && cur_fir_idx < g_fir_count) {
                    if (g_fir_loaded_idx != cur_fir_idx || !g_fir->loaded) {
                        if (load_fir_profile_locked(cur_fir_idx) == 0)
                            g_fir_loaded_idx = cur_fir_idx;
                    } else {
                        wos_fir_reset(g_fir);
                    }
                } else {
                    wos_fir_reset(g_fir);
                }
                pthread_mutex_unlock(&g_fir_mtx);
            }
            if (g_master_dirty) {
                g_master_dirty = 0;
                cur_xfeed_mode = g_xfeed_mode;
                cur_iso226_on = g_iso226_on;
                cur_phantasm_mode = g_phantasm_mode;
                cur_hypersonic_on = g_hypersonic_on;
                wos_xfeed_configure(&xfeed, cur_xfeed_mode);
                wos_xfeed_reset(&xfeed);
                wos_iso226_reset(&iso226);
                iso226.last_att_db = -999.0;
                if (ph) wos_phantasm_init(ph, cur_phantasm_mode, cur_hypersonic_on);
            }
        }

        /* Keep PCM open continuously once started -> ZERO DAPM PA power-cycle pop noise on Pause/Resume! */
        if (pfd < 0) {
            if (!g_playing) {
                usleep(20000);
                continue;
            }
            apply_dac_all();
            pfd = open_pcm_audio();
            if (pfd < 0) { usleep(2000000); continue; }
            cur_gain = 0.0f;
            prime_pcm_and_enforce_gain(&pfd, zbuf);
        }

        /* Hardware-synchronized route / amp / Hi-Res switch (~20ms):
         * WCD9335 tasha_set_prim_interpolator_rate() (wcd9335.c:11660) ONLY sets RX{1,2,7,8}_RX_PATH_CTL
         * sample rate inside tasha_hw_params() for currently-connected interpolators!
         * Always cleanly reopen PCM on route change so INT1/2 (96k/48k) and INT7/8 (48k WSA881x)
         * NEVER suffer a 48k/96k hardware clock mismatch! */
        if (g_route_dirty || g_amp_dirty) {
            g_route_dirty = 0;
            g_amp_dirty = 0;
            cur_gain = 0.0f;
            if (pfd >= 0) {
                ioctl(pfd, SNDRV_PCM_IOCTL_DROP);
                close(pfd);
                pfd = -1;
            }
            if (up2x) wos_up2x_reset(up2x);
            wos_master_out_reset(&out_st);
            apply_dac_all();
            if (g_playing) {
                pfd = open_pcm_audio();
                if (pfd >= 0) {
                    prime_pcm_and_enforce_gain(&pfd, zbuf);
                }
            }
            continue;
        }

        /* Instant, ear-safe track switch: keep Q6 PCM & WCD9335 HPH PA running continuously!
         * NEVER close/reopen pfd on track switch -> ZERO HPH PA power-cycle, ZERO tasha->hph_l_gain
         * +18dB blast bug, ZERO pop, ZERO slow-mo! Smooth 40ms fade-in from 0.0 on the new song! */
        if (g_audio_req_restart) {
            g_audio_req_restart = 0;
            cur_gain = 0.0f;
            paused_blocks = 0;
            wos_master_out_reset(&out_st);
            wos_xfeed_reset(&xfeed);
            wos_iso226_reset(&iso226);
            if (ph) wos_phantasm_reset(ph);
            if (up2x) wos_up2x_reset(up2x);
            if (rs) wos_rs_reset(rs);
            if (wav) { fclose(wav); wav = NULL; }
            if (flac) { drflac_close(flac); flac = NULL; }
            if (mp3_open) { drmp3_uninit(&mp3); mp3_open = 0; }
            if (ff_fd >= 0) { close(ff_fd); ff_fd = -1; }
            if (ff_pid > 0) { kill(ff_pid, SIGKILL); waitpid(ff_pid, NULL, 0); ff_pid = -1; }
            if (curl_pid > 0) { kill(curl_pid, SIGKILL); waitpid(curl_pid, NULL, 0); curl_pid = -1; }
            g_active_ff_pid = -1;
            g_active_curl_pid = -1;
            ff_frames_read = 0;
            g_audio_frames_played = 0;
            g_audio_pos_ms = 0;
            ff_path[0] = '\0';
            if (dsp) wm_chain_reset(dsp);
            if (g_fir) wos_fir_reset(g_fir);
            g_track_eof = 0;
            /* Re-assert exact safe hardware gain on every track switch (belt-and-suspenders ear protection!) */
            enforce_safe_hph_gain();
            continue;
        }

        /* When paused and faded to silence: hold PCM briefly for pop-free quick resume, then cleanly
         * close PCM after 10s so Q6 ADSP / WCD9335 NEVER wedge during long idle (fixes long-idle no-sound!) */
        if (!g_playing && cur_gain <= 0.0001f) {
            cur_gain = 0.0f;
            paused_blocks++;
            if (paused_blocks >= 240) { /* ~10.2 seconds idle -> cleanly release PCM & Q6 ADSP! */
                if (pfd >= 0) {
                    ioctl(pfd, SNDRV_PCM_IOCTL_DROP);
                    close(pfd);
                    pfd = -1;
                }
                usleep(60000);
            } else {
                write_pcm_frames(&pfd, zbuf, (g_pcm_rate == 96000) ? 4096U : 2048U);
            }
            continue;
        }
        paused_blocks = 0;

        if (!wav && !flac && !mp3_open && ff_fd < 0) {
            char local_path[256];
            pthread_mutex_lock(&g_track_mtx);
            snprintf(local_path, sizeof(local_path), "%.255s", g_play_path);
            pthread_mutex_unlock(&g_track_mtx);
            if (local_path[0]) {
                const char *dot = strrchr(local_path, '.');
                if (dot && strcasecmp(dot, ".flac") == 0) {
                    flac = drflac_open_file(local_path, NULL);
                    if (flac) {
                        g_track_sr = flac->sampleRate ? flac->sampleRate : 48000;
                        g_track_bps = flac->bitsPerSample ? flac->bitsPerSample : 16;
                        if (rs && g_track_sr != 48000) wos_rs_configure(rs, g_track_sr, 48000);
                        if (flac->totalPCMFrameCount > 0 && flac->sampleRate > 0) {
                            g_duration_sec = (int)(flac->totalPCMFrameCount / flac->sampleRate);
                            if (g_duration_sec < 1) g_duration_sec = 1;
                        }
                        snprintf(g_pcm_status, sizeof(g_pcm_status), "FLAC %uHz %ub -> 48k/24b", g_track_sr, g_track_bps);
                    } else {
                        snprintf(g_pcm_status, sizeof(g_pcm_status), "FLAC Open Err");
                    }
                } else if (dot && strcasecmp(dot, ".mp3") == 0) {
                    if (drmp3_init_file(&mp3, local_path, NULL)) {
                        mp3_open = 1;
                        g_track_sr = mp3.sampleRate ? mp3.sampleRate : 48000;
                        g_track_bps = 16;
                        if (rs && g_track_sr != 48000) wos_rs_configure(rs, g_track_sr, 48000);
                        snprintf(g_pcm_status, sizeof(g_pcm_status), "MP3 %uHz -> 48k/24b", g_track_sr);
                    }
                } else if (dot && strcasecmp(dot, ".wav") == 0) {
                    wav = fopen(local_path, "rb");
                    if (wav) {
                        uint8_t wh[44];
                        uint32_t wsr = 48000;
                        if (fread(wh, 1, 44, wav) == 44) {
                            uint32_t r = (uint32_t)wh[24] | ((uint32_t)wh[25] << 8) | ((uint32_t)wh[26] << 16) | ((uint32_t)wh[27] << 24);
                            if (r >= 8000 && r <= 384000) wsr = r;
                        }
                        g_track_sr = wsr; g_track_bps = 16;
                        if (rs && g_track_sr != 48000) wos_rs_configure(rs, g_track_sr, 48000);
                        snprintf(g_pcm_status, sizeof(g_pcm_status), "WAV %uHz -> 48k/24b", g_track_sr);
                    }
                } else {
                    /* Universal audio decoder via static ARM64 ffmpeg (M4A AAC/ALAC, OGG, OPUS, AAC, AIFF, WMA, DSF, etc.) */
                    if (access("/tmp/wos-ffmpeg", X_OK) != 0 && access("/mnt/sd/kurogane-bin/ffmpeg", R_OK) == 0) {
                        int in = open("/mnt/sd/kurogane-bin/ffmpeg", O_RDONLY | O_CLOEXEC);
                        int out = (in >= 0) ? open("/tmp/wos-ffmpeg", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755) : -1;
                        if (in >= 0 && out >= 0) {
                            unsigned char cb[65536]; ssize_t rn;
                            while ((rn = read(in, cb, sizeof(cb))) > 0) (void)write(out, cb, (size_t)rn);
                        }
                        if (in >= 0) close(in);
                        if (out >= 0) close(out);
                        chmod("/tmp/wos-ffmpeg", 0755);
                    }
                    if (access("/tmp/wos-ffmpeg", X_OK) == 0) {
                        if (strcmp(local_path, "ytm://stream") == 0) {
                            /* Live YouTube Music HTTPS Stream: static curl (TLS 1.3 + &range=0-... bypasses 403!) | ffmpeg -> float32 PCM */
                            char surl[4160];
                            char sua[256];
                            long sclen = 0;
                            pthread_mutex_lock(&g_ytm_mtx);
                            snprintf(surl, sizeof(surl), "%s", g_ytm.stream_url);
                            snprintf(sua, sizeof(sua), "%s", g_ytm.stream_ua[0] ? g_ytm.stream_ua : YTM_IPROD_UA);
                            sclen = g_ytm.stream_content_len;
                            pthread_mutex_unlock(&g_ytm_mtx);
                            if (surl[0] && strstr(surl, "&range=") == NULL) {
                                size_t sl = strlen(surl);
                                snprintf(surl + sl, sizeof(surl) - sl, "&range=0-%ld", (sclen > 0) ? (sclen - 1) : 99999999L);
                            }
                            if (surl[0] && wos_ytm_ensure_bins() == 0) {
                                int c2f[2], f2a[2];
                                if (pipe(c2f) == 0) {
                                    if (pipe(f2a) == 0) {
                                        pid_t cp1 = fork();
                                        if (cp1 == 0) {
                                            unpin_child_to_little_cores();
                                            close(c2f[0]); close(f2a[0]); close(f2a[1]);
                                            dup2(c2f[1], 1); close(c2f[1]);
                                            int dn = open("/dev/null", O_RDWR);
                                            int ef = open("/tmp/ytm_stream.err", O_WRONLY | O_CREAT | O_TRUNC, 0644);
                                            if (dn >= 0) { dup2(dn, 0); close(dn); }
                                            if (ef >= 0) { dup2(ef, 2); close(ef); }
                                            if ((long)time(NULL) < 1735689600L) {
                                                execl("/tmp/wos-curl", "curl", "-4", "-k",
                                                      "-fSL", "--connect-timeout", "8",
                                                      "--speed-time", "10", "--speed-limit", "1024",
                                                      "--retry", "2",
                                                      "-A", sua, surl, NULL);
                                            } else {
                                                execl("/tmp/wos-curl", "curl", "-4",
                                                      "--cacert", "/tmp/cacert.pem",
                                                      "-fSL", "--connect-timeout", "8",
                                                      "--speed-time", "10", "--speed-limit", "1024",
                                                      "--retry", "2",
                                                      "-A", sua, surl, NULL);
                                            }
                                            _exit(127);
                                        }
                                        pid_t cp2 = fork();
                                        if (cp2 == 0) {
                                            unpin_child_to_little_cores();
                                            close(c2f[1]); close(f2a[0]);
                                            dup2(c2f[0], 0); close(c2f[0]);
                                            dup2(f2a[1], 1); close(f2a[1]);
                                            int ef = open("/tmp/ffmpeg.err", O_WRONLY | O_CREAT | O_TRUNC, 0644);
                                            if (ef >= 0) { dup2(ef, 2); close(ef); }
                                            execl("/tmp/wos-ffmpeg", "ffmpeg", "-v", "error",
                                                  "-i", "pipe:0", "-vn",
                                                  "-af", "aresample=48000:resampler=soxr:precision=28:dither_method=none",
                                                  "-f", "f32le", "-ac", "2", "-ar", "48000", "pipe:1", NULL);
                                            _exit(127);
                                        }
                                        close(c2f[0]); close(c2f[1]); close(f2a[1]);
                                        if (cp1 > 0 && cp2 > 0) {
                                            curl_pid = cp1;
                                            ff_pid = cp2;
                                            g_active_curl_pid = cp1;
                                            g_active_ff_pid = cp2;
                                            ff_fd = f2a[0];
                                            snprintf(ff_path, sizeof(ff_path), "ytm://stream");
                                            g_track_sr = 48000; g_track_bps = 24;
                                            snprintf(g_pcm_status, sizeof(g_pcm_status), "%.63s", g_ytm.stream_codec);
                                        } else {
                                            close(f2a[0]);
                                            if (cp1 > 0) { kill(cp1, SIGKILL); waitpid(cp1, NULL, 0); }
                                            if (cp2 > 0) { kill(cp2, SIGKILL); waitpid(cp2, NULL, 0); }
                                        }
                                    } else {
                                        close(c2f[0]); close(c2f[1]);
                                    }
                                }
                            }
                        } else {
                            int p[2];
                            if (pipe(p) == 0) {
                                pid_t cp = fork();
                                if (cp == 0) {
                                    unpin_child_to_little_cores();
                                    close(p[0]);
                                    dup2(p[1], 1);
                                    close(p[1]);
                                    int dn = open("/dev/null", O_RDWR);
                                    int ef = open("/tmp/ffmpeg.err", O_WRONLY | O_CREAT | O_TRUNC, 0644);
                                    if (dn >= 0) { dup2(dn, 0); close(dn); }
                                    if (ef >= 0) { dup2(ef, 2); close(ef); }
                                    execl("/tmp/wos-ffmpeg", "ffmpeg", "-v", "error",
                                          "-i", local_path, "-vn",
                                          "-af", "aresample=48000:resampler=soxr:precision=28:dither_method=none",
                                          "-f", "f32le", "-ac", "2", "-ar", "48000", "pipe:1", NULL);
                                    _exit(127);
                                }
                                close(p[1]);
                                if (cp > 0) {
                                    ff_fd = p[0];
                                    ff_pid = cp;
                                    g_active_ff_pid = cp;
                                    snprintf(ff_path, sizeof(ff_path), "%.255s", local_path);
                                    g_track_sr = 48000; g_track_bps = 24;
                                    if (strncmp(local_path, "/tmp/ytm_track_", 15) == 0 && g_ytm.stream_codec[0])
                                        snprintf(g_pcm_status, sizeof(g_pcm_status), "%.63s", g_ytm.stream_codec);
                                    else
                                        snprintf(g_pcm_status, sizeof(g_pcm_status), "FFMPEG 48kHz (f32)");
                                } else {
                                    close(p[0]);
                                }
                            }
                        }
                    } else {
                        snprintf(g_pcm_status, sizeof(g_pcm_status), "Need SD kurogane-bin/ffmpeg");
                    }
                }
            }
        }
        if (g_seek_req_sec >= 0) {
            int ssec = g_seek_req_sec;
            g_seek_req_sec = -1;
            g_track_eof = 0;
            g_audio_frames_played = (uint64_t)ssec * 48000ULL;
            g_audio_pos_ms = ssec * 1000;
            /* Keep Q6 PCM running continuously (NEVER DROP+PREPARE on msm-pcm-q6-v2 -> avoids 250ms msm_pcm_copy wedge!).
             * Smooth 25ms de-click fade-in from the new lyric/seek position with ZERO slow-mo & ZERO pop! */
            cur_gain = 0.0f;
            wos_master_out_reset(&out_st);
            wos_xfeed_reset(&xfeed);
            wos_iso226_reset(&iso226);
            if (ph) wos_phantasm_reset(ph);
            if (up2x) wos_up2x_reset(up2x);
            if (flac && flac->sampleRate > 0) {
                drflac_seek_to_pcm_frame(flac, (drflac_uint64)ssec * flac->sampleRate);
                if (rs) wos_rs_reset(rs);
            } else if (mp3_open && mp3.sampleRate > 0) {
                drmp3_seek_to_pcm_frame(&mp3, (drmp3_uint64)ssec * mp3.sampleRate);
                if (rs) wos_rs_reset(rs);
            } else if (ff_path[0]) {
                if (ff_fd >= 0) { close(ff_fd); ff_fd = -1; }
                if (ff_pid > 0) { kill(ff_pid, SIGKILL); waitpid(ff_pid, NULL, 0); ff_pid = -1; }
                if (curl_pid > 0) { kill(curl_pid, SIGKILL); waitpid(curl_pid, NULL, 0); curl_pid = -1; }
                g_active_ff_pid = -1;
                g_active_curl_pid = -1;
                /* If background RAM cache finished downloading, upgrade ytm://stream -> local RAM file for 20ms instant seek! */
                if (strcmp(ff_path, "ytm://stream") == 0) {
                    char bg_local[128] = "";
                    pthread_mutex_lock(&g_ytm_mtx);
                    snprintf(bg_local, sizeof(bg_local), "%s", g_ytm.stream_local_file);
                    pthread_mutex_unlock(&g_ytm_mtx);
                    if (bg_local[0] && access(bg_local, R_OK) == 0) {
                        snprintf(ff_path, sizeof(ff_path), "%s", bg_local);
                    }
                }
                char ssbuf[24];
                snprintf(ssbuf, sizeof(ssbuf), "%d", ssec);
                if (strcmp(ff_path, "ytm://stream") == 0) {
                    char surl[4160], sua[256];
                    long sclen = 0;
                    pthread_mutex_lock(&g_ytm_mtx);
                    snprintf(surl, sizeof(surl), "%s", g_ytm.stream_url);
                    snprintf(sua, sizeof(sua), "%s", g_ytm.stream_ua[0] ? g_ytm.stream_ua : YTM_IPROD_UA);
                    sclen = g_ytm.stream_content_len;
                    pthread_mutex_unlock(&g_ytm_mtx);
                    if (surl[0] && strstr(surl, "&range=") == NULL) {
                        size_t sl = strlen(surl);
                        snprintf(surl + sl, sizeof(surl) - sl, "&range=0-%ld", (sclen > 0) ? (sclen - 1) : 99999999L);
                    }
                    int c2f[2], f2a[2];
                    if (surl[0] && pipe(c2f) == 0) {
                        if (pipe(f2a) == 0) {
                            pid_t cp1 = fork();
                            if (cp1 == 0) {
                                unpin_child_to_little_cores();
                                close(c2f[0]); close(f2a[0]); close(f2a[1]);
                                dup2(c2f[1], 1); close(c2f[1]);
                                int dn = open("/dev/null", O_RDWR);
                                if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); close(dn); }
                                if ((long)time(NULL) < 1735689600L) {
                                    execl("/tmp/wos-curl", "curl", "-4", "-k",
                                          "-fSL", "--connect-timeout", "8",
                                          "--speed-time", "10", "--speed-limit", "1024",
                                          "--retry", "2", "-A", sua, surl, NULL);
                                } else {
                                    execl("/tmp/wos-curl", "curl", "-4", "--cacert", "/tmp/cacert.pem",
                                          "-fSL", "--connect-timeout", "8",
                                          "--speed-time", "10", "--speed-limit", "1024",
                                          "--retry", "2", "-A", sua, surl, NULL);
                                }
                                _exit(127);
                            }
                            pid_t cp2 = fork();
                            if (cp2 == 0) {
                                unpin_child_to_little_cores();
                                close(c2f[1]); close(f2a[0]);
                                dup2(c2f[0], 0); close(c2f[0]);
                                dup2(f2a[1], 1); close(f2a[1]);
                                int dn = open("/dev/null", O_RDWR);
                                if (dn >= 0) { dup2(dn, 2); close(dn); }
                                execl("/tmp/wos-ffmpeg", "ffmpeg", "-v", "quiet",
                                      "-i", "pipe:0", "-ss", ssbuf, "-vn",
                                      "-af", "aresample=48000:resampler=soxr:precision=28:dither_method=none",
                                      "-f", "f32le", "-ac", "2", "-ar", "48000", "pipe:1", NULL);
                                _exit(127);
                            }
                            close(c2f[0]); close(c2f[1]); close(f2a[1]);
                            if (cp1 > 0 && cp2 > 0) {
                                curl_pid = cp1; ff_pid = cp2; ff_fd = f2a[0];
                                g_active_curl_pid = cp1; g_active_ff_pid = cp2;
                            }
                            else {
                                close(f2a[0]);
                                if (cp1 > 0) { kill(cp1, SIGKILL); waitpid(cp1, NULL, 0); }
                                if (cp2 > 0) { kill(cp2, SIGKILL); waitpid(cp2, NULL, 0); }
                            }
                        } else { close(c2f[0]); close(c2f[1]); }
                    }
                } else {
                    int p[2];
                    if (pipe(p) == 0) {
                        pid_t cp = fork();
                        if (cp == 0) {
                            unpin_child_to_little_cores();
                            close(p[0]); dup2(p[1], 1); close(p[1]);
                            int dn = open("/dev/null", O_RDWR);
                            if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); close(dn); }
                            execl("/tmp/wos-ffmpeg", "ffmpeg", "-v", "quiet",
                                  "-ss", ssbuf, "-i", ff_path, "-vn",
                                  "-af", "aresample=48000:resampler=soxr:precision=28:dither_method=none",
                                  "-f", "f32le", "-ac", "2", "-ar", "48000", "pipe:1", NULL);
                            _exit(127);
                        }
                        close(p[1]);
                        if (cp > 0) { ff_fd = p[0]; ff_pid = cp; g_active_ff_pid = cp; }
                        else close(p[0]);
                    }
                }
            }
        }

        /* Step 1: Decode directly into 32-bit float + 64-tap Kaiser-Sinc resample if src_rate != 48000! */
        if (g_track_eof) {
            memset(fbuf, 0, sizeof(fbuf));
        } else if (flac && flac->channels == 2) {
            if (rs && flac->sampleRate != 48000 && flac->sampleRate > 0) {
                int produced = 0;
                while (produced < 2048) {
                    int p = wos_rs_pull(rs, fbuf + produced * 2, 2048 - produced);
                    produced += p;
                    if (produced < 2048) {
                        drflac_uint64 got = drflac_read_pcm_frames_f32(flac, 1024, raw_in);
                        if (got == 0) { g_track_eof = 1; break; }
                        wos_rs_push(rs, raw_in, (int)got);
                    }
                }
                if (produced < 2048) memset(fbuf + produced * 2, 0, (size_t)(2048 - produced) * 2 * sizeof(float));
            } else {
                drflac_uint64 got = drflac_read_pcm_frames_f32(flac, 2048, fbuf);
                if (got < 2048) {
                    memset(fbuf + got * 2, 0, (size_t)(2048 - got) * 2 * sizeof(float));
                    g_track_eof = 1;
                }
            }
        } else if (mp3_open && mp3.channels == 2) {
            if (rs && mp3.sampleRate != 48000 && mp3.sampleRate > 0) {
                int produced = 0;
                while (produced < 2048) {
                    int p = wos_rs_pull(rs, fbuf + produced * 2, 2048 - produced);
                    produced += p;
                    if (produced < 2048) {
                        drmp3_uint64 got = drmp3_read_pcm_frames_f32(&mp3, 1024, raw_in);
                        if (got == 0) { g_track_eof = 1; break; }
                        wos_rs_push(rs, raw_in, (int)got);
                    }
                }
                if (produced < 2048) memset(fbuf + produced * 2, 0, (size_t)(2048 - produced) * 2 * sizeof(float));
            } else {
                drmp3_uint64 got = drmp3_read_pcm_frames_f32(&mp3, 2048, fbuf);
                if (got < 2048) {
                    memset(fbuf + got * 2, 0, (size_t)(2048 - got) * 2 * sizeof(float));
                    g_track_eof = 1;
                }
            }
        } else if (wav) {
            if (rs && g_track_sr != 48000 && g_track_sr > 0) {
                int produced = 0;
                while (produced < 2048) {
                    int p = wos_rs_pull(rs, fbuf + produced * 2, 2048 - produced);
                    produced += p;
                    if (produced < 2048) {
                        size_t got = fread(wtmp, 4, 1024, wav);
                        if (got == 0) { g_track_eof = 1; break; }
                        for (size_t i = 0; i < got * 2; i++) raw_in[i] = (float)wtmp[i] / 32768.0f;
                        wos_rs_push(rs, raw_in, (int)got);
                    }
                }
                if (produced < 2048) memset(fbuf + produced * 2, 0, (size_t)(2048 - produced) * 2 * sizeof(float));
            } else {
                size_t got = fread(wtmp, 4, 2048, wav);
                for (size_t i = 0; i < got * 2; i++) fbuf[i] = (float)wtmp[i] / 32768.0f;
                if (got < 2048) {
                    memset(fbuf + got * 2, 0, (2048 - got) * 2 * sizeof(float));
                    g_track_eof = 1;
                }
            }
        } else if (ff_fd >= 0) {
            size_t need = 2048 * 2 * sizeof(float);
            size_t got_b = 0;
            unsigned char *dst = (unsigned char *)fbuf;
            int stall_ticks = 0;
            int stream_stalled = 0;
            while (got_b < need) {
                struct pollfd fpfd = { ff_fd, POLLIN, 0 };
                int pr = poll(&fpfd, 1, 500);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (pr == 0) {
                    if (g_audio_req_restart || g_route_dirty || g_seek_req_sec >= 0 || !g_playing) break;
                    /* If live ytm://stream stalls > 6s (e.g., Wi-Fi blip with screen off), hand off cleanly! */
                    if (strcmp(ff_path, "ytm://stream") == 0 && ++stall_ticks >= 12) {
                        stream_stalled = 1;
                        break;
                    }
                    continue;
                }
                stall_ticks = 0;
                ssize_t r = read(ff_fd, dst + got_b, need - got_b);
                if (r < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (r == 0) break;
                got_b += (size_t)r;
            }
            ff_frames_read += (uint64_t)(got_b / (2 * sizeof(float)));
            if (got_b < need) {
                memset(dst + got_b, 0, need - got_b);
                if (g_audio_req_restart || g_route_dirty || g_seek_req_sec >= 0 || !g_playing) {
                    /* Control transition requested while waiting on pipe -> let next loop handle cleanly */
                } else if (strcmp(ff_path, "ytm://stream") == 0 &&
                           (stream_stalled || (g_duration_sec > 20 && (g_audio_pos_ms / 1000) < g_duration_sec - 10))) {
                    /* Premature Wi-Fi stall/EOF during live YTM stream: seamlessly switch to full RAM cache
                     * at the exact millisecond so playback NEVER cuts out or skips mid-song! */
                    char bg_local[128] = "";
                    pthread_mutex_lock(&g_ytm_mtx);
                    snprintf(bg_local, sizeof(bg_local), "%s", g_ytm.stream_local_file);
                    pthread_mutex_unlock(&g_ytm_mtx);
                    if (bg_local[0] && access(bg_local, R_OK) == 0) {
                        g_seek_req_sec = (g_audio_pos_ms > 0) ? (g_audio_pos_ms / 1000) : 0;
                    } else if (ff_frames_read < 24000) {
                        close(ff_fd); ff_fd = -1;
                        if (ff_pid > 0) { kill(ff_pid, SIGKILL); waitpid(ff_pid, NULL, 0); ff_pid = -1; }
                        if (curl_pid > 0) { kill(curl_pid, SIGKILL); waitpid(curl_pid, NULL, 0); curl_pid = -1; }
                        g_active_ff_pid = -1; g_active_curl_pid = -1;
                        snprintf(g_pcm_status, sizeof(g_pcm_status), "Stream Stall");
                        g_track_eof = 1;
                    } else {
                        if (stream_stalled) {
                            close(ff_fd); ff_fd = -1;
                            if (ff_pid > 0) { kill(ff_pid, SIGKILL); waitpid(ff_pid, NULL, 0); ff_pid = -1; }
                            if (curl_pid > 0) { kill(curl_pid, SIGKILL); waitpid(curl_pid, NULL, 0); curl_pid = -1; }
                            g_active_ff_pid = -1; g_active_curl_pid = -1;
                        }
                        g_track_eof = 1;
                    }
                } else if (ff_frames_read < 24000) {
                    /* Decoder/stream failed before playing 0.5s -> stop cleanly instead of runaway auto-skipping! */
                    close(ff_fd); ff_fd = -1;
                    if (ff_pid > 0) { kill(ff_pid, SIGKILL); waitpid(ff_pid, NULL, 0); ff_pid = -1; }
                    if (curl_pid > 0) { kill(curl_pid, SIGKILL); waitpid(curl_pid, NULL, 0); curl_pid = -1; }
                    g_active_ff_pid = -1; g_active_curl_pid = -1;
                    snprintf(g_pcm_status, sizeof(g_pcm_status), "Decode Err (FFmpeg)");
                    g_playing = 0;
                } else {
                    g_track_eof = 1;
                }
            }
        } else {
            memset(fbuf, 0, sizeof(fbuf));
        }

        float diag_in = 0.0f;
        for (int k = 0; k < 2048 * 2; k += 8) { float a = fabsf(fbuf[k]); if (a > diag_in) diag_in = a; }

        /* Step 2 & 3: Kurogane 64-bit DSP + 4800-tap AutoEq FIR + Binaural Crossfeed + ISO 226 Loudness
         * with Silky 42.7ms Raised-Cosine Hann Crossfade (ZERO click, ZERO dip on any live toggle!) */
        int do_xfade = ((g_dsp_dirty || g_fir_dirty || g_master_dirty) && g_playing && cur_gain > 0.005f) ? 1 : 0;
        if (do_xfade) {
            memcpy(old_fbuf, fbuf, sizeof(old_fbuf));
            if (dsp && (!cur_direct_src || g_dyn_norm)) {
                wm_chain_process_f32(dsp, old_fbuf, 2048);
            }
            int old_fir_active = (g_fir && g_fir->loaded && cur_fir_idx > 0 && g_route == WOS_OUT_HEADPHONE);
            if (old_fir_active) {
                wos_fir_process_f32_2048(g_fir, old_fbuf);
            } else if (g_route == WOS_OUT_HEADPHONE) {
                for (int i = 0; i < 2048 * 2; i++) old_fbuf[i] *= 0.52f;
            }
            if (g_route == WOS_OUT_HEADPHONE) {
                if (cur_xfeed_mode > 0) wos_xfeed_process_f32(&xfeed, old_fbuf, 2048);
                if (cur_iso226_on) {
                    wos_iso226_update(&iso226, 1, (int)g_vol_step, 120);
                    wos_iso226_process_f32(&iso226, old_fbuf, 2048);
                }
                if (ph && cur_phantasm_mode > 0) wos_phantasm_process_48k(ph, old_fbuf, 2048);
            }
        }
        if (g_dsp_dirty && dsp) {
            pthread_mutex_lock(&g_dsp_mtx);
            wm_config ncfg = g_dsp_cfg;
            g_dsp_dirty = 0;
            pthread_mutex_unlock(&g_dsp_mtx);
            if (cur_direct_src && !ncfg.direct_source) wm_chain_reset(dsp);
            wm_chain_set_config(dsp, &ncfg);
            cur_direct_src = ncfg.direct_source;
        }
        if (g_fir_dirty && g_fir) {
            pthread_mutex_lock(&g_fir_mtx);
            g_fir_dirty = 0;
            cur_fir_idx = g_fir_idx;
            if (cur_fir_idx > 0 && cur_fir_idx < g_fir_count) {
                if (g_fir_loaded_idx != cur_fir_idx || !g_fir->loaded) {
                    if (load_fir_profile_locked(cur_fir_idx) == 0)
                        g_fir_loaded_idx = cur_fir_idx;
                } else {
                    wos_fir_reset(g_fir);
                }
            } else {
                wos_fir_reset(g_fir);
            }
            pthread_mutex_unlock(&g_fir_mtx);
        }
        if (g_master_dirty) {
            g_master_dirty = 0;
            cur_xfeed_mode = g_xfeed_mode;
            cur_iso226_on = g_iso226_on;
            cur_phantasm_mode = g_phantasm_mode;
            cur_hypersonic_on = g_hypersonic_on;
            wos_xfeed_configure(&xfeed, cur_xfeed_mode);
            wos_xfeed_reset(&xfeed);
            wos_iso226_reset(&iso226);
            iso226.last_att_db = -999.0;
            if (ph) wos_phantasm_init(ph, cur_phantasm_mode, cur_hypersonic_on);
        }

        if (dsp && (!cur_direct_src || g_dyn_norm)) {
            wm_chain_process_f32(dsp, fbuf, 2048);
        }
        int fir_active = (g_fir && g_fir->loaded && cur_fir_idx > 0 && g_route == WOS_OUT_HEADPHONE);
        if (fir_active) {
            wos_fir_process_f32_2048(g_fir, fbuf);
        } else if (g_route == WOS_OUT_HEADPHONE) {
            /* Match AutoEq FIR -5.7/-6.2 dB preamp inside float headroom -> zero loudness jump! */
            for (int i = 0; i < 2048 * 2; i++) fbuf[i] *= 0.52f;
        }
        if (g_route == WOS_OUT_HEADPHONE) {
            if (cur_xfeed_mode > 0) wos_xfeed_process_f32(&xfeed, fbuf, 2048);
            if (cur_iso226_on) {
                wos_iso226_update(&iso226, 1, (int)g_vol_step, 120);
                wos_iso226_process_f32(&iso226, fbuf, 2048);
            }
            if (ph && cur_phantasm_mode > 0) wos_phantasm_process_48k(ph, fbuf, 2048);
        }
        if (do_xfade) {
            const float pi_inv = 3.1415926535f / 2048.0f;
            for (int i = 0; i < 2048; i++) {
                float w = 0.5f * (1.0f - cosf(pi_inv * (float)i));
                float ow = 1.0f - w;
                fbuf[i * 2]     = old_fbuf[i * 2]     * ow + fbuf[i * 2]     * w;
                fbuf[i * 2 + 1] = old_fbuf[i * 2 + 1] * ow + fbuf[i * 2 + 1] * w;
            }
        }

        float diag_dsp = 0.0f;
        for (int k = 0; k < 2048 * 2; k += 8) { float a = fabsf(fbuf[k]); if (a > diag_dsp) diag_dsp = a; }

        /* Step 4: Peter Craven 96-Tap Min-Phase Apodizing 2x Upsampler (48->96kHz) +
         *         96 kHz Oohashi/K2 Hypersonic Harmonic Synthesizer +
         *         Nielsen/Lund ISP Mastering Guard + Wannamaker (JAES 1992 Table 3) 9th-Order Noise-Shaped TPDF Dither */
        int fading_out = (!g_playing || g_audio_req_restart || g_route_dirty || g_amp_dirty);
        float target_gain = fading_out ? 0.0f : vol_step_to_gain(g_vol_step, g_muted, g_route);
        if (g_pcm_rate == 96000 && up2x && fbuf96) {
            wos_up2x_process_2048(up2x, fbuf, fbuf96);
            if (ph && g_route == WOS_OUT_HEADPHONE) wos_phantasm_process_96k(ph, fbuf96, 4096);
            wos_master_quantize_pcm(fbuf96, buf, 4096, &cur_gain, target_gain, &out_st, g_pcm_is_24bit, 1);
            write_pcm_frames(&pfd, buf, 4096);
        } else {
            wos_master_quantize_pcm(fbuf, buf, 2048, &cur_gain, target_gain, &out_st, g_pcm_is_24bit, 0);
            write_pcm_frames(&pfd, buf, 2048);
        }
        {
            static int diag_cnt = 0;
            if ((++diag_cnt % 24) == 0) {
                int pcm_pk = 0;
                if (!g_pcm_is_24bit) {
                    const int16_t *p16 = (const int16_t *)buf;
                    for (int k = 0; k < 2048; k += 4) { int v = abs((int)p16[k]); if (v > pcm_pk) pcm_pk = v; }
                }
                FILE *df = fopen("/tmp/audio_diag.txt", "w");
                if (df) {
                    const char *src_t = flac ? "flac" : (mp3_open ? "mp3" : (wav ? "wav" : (ff_fd >= 0 ? "ff" : "none")));
                    int cur_rx1 = alsa_get_int("RX1 Digital Volume");
                    int cur_hph = alsa_get_int("HPHL Volume");
                    int cur_cmp = alsa_get_int("COMP1 Switch");
                    /* Runtime self-healing watchdog: if kernel/MBHC ever mutates COMP1 or RX1 during headphone playback,
                     * auto-restore CLSH_DSM_OUT + safe unity/analog gain immediately! */
                    if (g_route == WOS_OUT_HEADPHONE && g_playing && (cur_cmp != 0 || cur_rx1 != 84)) {
                        (void)alsa_set_enum("RX INT1 DEM MUX", "CLSH_DSM_OUT");
                        (void)alsa_set_enum("RX INT2 DEM MUX", "CLSH_DSM_OUT");
                        enforce_safe_hph_gain();
                        cur_rx1 = alsa_get_int("RX1 Digital Volume");
                        cur_hph = alsa_get_int("HPHL Volume");
                        cur_cmp = alsa_get_int("COMP1 Switch");
                    }
                    fprintf(df, "play=%d mute=%d route=%d vol=%d eof=%d src=%s ff_fd=%d ff_fr=%llu gpath=%s ff=%s\n"
                                "pk_in=%.4f pk_dsp=%.4f cur_g=%.4f tgt_g=%.4f pcm_pk=%d rate=%d b24=%d\n"
                                "rx1=%d hphl=%d comp1=%d mode=%d sr_e=%d fmt_e=%d pb0=%d\n",
                            g_playing, g_muted, (int)g_route, (int)g_vol_step, g_track_eof,
                            src_t, ff_fd, (unsigned long long)ff_frames_read, g_play_path, ff_path,
                            diag_in, diag_dsp, cur_gain, target_gain, pcm_pk, g_pcm_rate, g_pcm_is_24bit,
                            cur_rx1, cur_hph, cur_cmp, alsa_get_int("RX HPH Mode"),
                            alsa_get_int("SLIM_0_RX SampleRate"), alsa_get_int("SLIM_0_RX Format"),
                            alsa_get_int("Playback 0 Volume"));
                    fclose(df);
                }
            }
        }
        if (g_playing && !g_track_eof && (flac || mp3_open || wav || ff_fd >= 0)) {
            g_audio_frames_played += 2048ULL;
            g_audio_pos_ms = (int)((g_audio_frames_played * 1000ULL) / 48000ULL);
        }
    }
    return NULL;
}

/* ===================== System Helpers & SD Library ===================== */
static void set_wled(int val) {
    if (val < 300) val = 300;
    if (val > 4000) val = 4000;
    char b[16];
    snprintf(b, sizeof(b), "%d", val);
    write_str("/sys/class/leds/wled/brightness", b);
}

static void read_mem_mb(int *tot, int *avail) {
    *tot = 0; *avail = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        int kb = 0;
        if (sscanf(line, "MemTotal: %d kB", &kb) == 1) *tot = kb / 1024;
        else if (sscanf(line, "MemAvailable: %d kB", &kb) == 1) *avail = kb / 1024;
    }
    fclose(f);
}

static int read_battery_pct(void) {
    int pct = 80;
    FILE *f = fopen("/sys/class/power_supply/battery/capacity", "r");
    if (f) { (void)fscanf(f, "%d", &pct); fclose(f); }
    return pct;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int g_wifi_loaded = 0;
static void load_wifi_now(void) {
    if (g_wifi_loaded) return;
    int fd = open("/kexec-modules/wlan.ko", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        long rc = syscall(SYS_finit_module, fd, "", 0);
        close(fd);
        if (rc == 0 || errno == EEXIST) {
            write_str("/sys/module/wlan/parameters/firmware_path", "/kexec-wifi-fw/fw_bcmdhd.bin");
            write_str("/sys/module/wlan/parameters/nvram_path", "/kexec-wifi-fw/bcmdhd.cal");
            g_wifi_loaded = 1;
        }
    }
}

#define MAX_TRACKS 256
static char g_tracks[MAX_TRACKS][64];
static char g_artists[MAX_TRACKS][64];
static char g_albums[MAX_TRACKS][64];
static char g_track_paths[MAX_TRACKS][256];
static int g_track_count = 0;
static int g_cur_track = 0;

/* ===================== SD Card Auto-Mount + PC USB Mass Storage ===================== */
static int g_sd_mounted = 0;
static int g_ums_active = 0;
static char g_sd_blk_whole[64] = "";
static char g_sd_status[64] = "Checking SD...";

static void populate_block_nodes(void) {
    DIR *d = opendir("/sys/class/block");
    if (!d) return;
    mkdir("/dev/block", 0755);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char devpath[128], sysdev[160], buf[64] = {0};
        snprintf(devpath, sizeof(devpath), "/dev/block/%.64s", de->d_name);
        if (access(devpath, F_OK) == 0) continue;
        snprintf(sysdev, sizeof(sysdev), "/sys/class/block/%.64s/dev", de->d_name);
        int fd = open(sysdev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            unsigned int maj = 0, min = 0;
            if (sscanf(buf, "%u:%u", &maj, &min) == 2)
                mknod(devpath, S_IFBLK | 0660, makedev(maj, min));
        }
    }
    closedir(d);
}

static void ensure_sd_mounted(void) {
    if (g_ums_active) return;
    populate_block_nodes();
    if (access("/dev/block/mmcblk0", F_OK) == 0)
        snprintf(g_sd_blk_whole, sizeof(g_sd_blk_whole), "/dev/block/mmcblk0");
    else if (access("/dev/block/mmcblk1", F_OK) == 0)
        snprintf(g_sd_blk_whole, sizeof(g_sd_blk_whole), "/dev/block/mmcblk1");
    else
        g_sd_blk_whole[0] = '\0';

    if (g_sd_mounted) return;
    mkdir("/mnt", 0755);
    mkdir("/mnt/sd", 0755);
    const char *parts[] = { "/dev/block/mmcblk0p1", "/dev/block/mmcblk1p1", "/dev/block/mmcblk0", NULL };
    for (int i = 0; parts[i]; i++) {
        if (access(parts[i], F_OK) != 0) continue;
        if (mount(parts[i], "/mnt/sd", "vfat", 0, "utf8,shortname=mixed") == 0 ||
            mount(parts[i], "/mnt/sd", "vfat", 0, NULL) == 0) {
            g_sd_mounted = 1;
            snprintf(g_sd_status, sizeof(g_sd_status), "SD FAT32 Mounted (/mnt/sd)");
            return;
        }
        if (mount(parts[i], "/mnt/sd", "ext4", 0, NULL) == 0) {
            g_sd_mounted = 1;
            snprintf(g_sd_status, sizeof(g_sd_status), "SD ext4 Mounted (/mnt/sd)");
            return;
        }
        if (errno == EBUSY) {
            g_sd_mounted = 1;
            snprintf(g_sd_status, sizeof(g_sd_status), "SD Mounted (/mnt/sd)");
            return;
        }
    }
    if (g_sd_blk_whole[0])
        snprintf(g_sd_status, sizeof(g_sd_status), "SD Present (Format FAT32 on PC)");
    else
        snprintf(g_sd_status, sizeof(g_sd_status), "No SD Card Detected");
}

static void init_library(void);

static void toggle_usb_mass_storage(void) {
    populate_block_nodes();
    if (!g_sd_blk_whole[0]) {
        if (access("/dev/block/mmcblk0", F_OK) == 0)
            snprintf(g_sd_blk_whole, sizeof(g_sd_blk_whole), "/dev/block/mmcblk0");
        else if (access("/dev/block/mmcblk1", F_OK) == 0)
            snprintf(g_sd_blk_whole, sizeof(g_sd_blk_whole), "/dev/block/mmcblk1");
    }
    if (!g_ums_active) {
        if (!g_sd_blk_whole[0]) {
            snprintf(g_sd_status, sizeof(g_sd_status), "No SD Card for PC Mount");
            return;
        }
        /* Pause playback cleanly & close open SD files before handing raw block device to PC! */
        g_playing = 0;
        g_audio_req_restart = 1;
        usleep(200000);
        sync();
        if (g_sd_mounted) {
            if (umount("/mnt/sd") != 0) umount2("/mnt/sd", MNT_DETACH);
            g_sd_mounted = 0;
        }
        (void)write_str("/sys/class/android_usb/android0/f_mass_storage/lun/ro", "0");
        if (write_str("/sys/class/android_usb/android0/f_mass_storage/lun/file", g_sd_blk_whole) == 0) {
            g_ums_active = 1;
            snprintf(g_sd_status, sizeof(g_sd_status), "PC USB Drive ACTIVE (%.16s)", g_sd_blk_whole + 11);
        } else {
            snprintf(g_sd_status, sizeof(g_sd_status), "UMS Attach Err %d", errno);
            ensure_sd_mounted();
        }
    } else {
        /* Detach from PC (try forced_eject first so Windows SCSI lock never stalls!),
         * remount /mnt/sd immediately, and refresh library cleanly. */
        (void)write_str("/sys/class/android_usb/android0/f_mass_storage/lun/forced_eject", "1");
        (void)write_str("/sys/class/android_usb/android0/f_mass_storage/lun/file", "\n");
        g_ums_active = 0;
        usleep(120000);
        ensure_sd_mounted();
        init_library();
    }
}

/* Auto-detect PC-side Windows Eject (lun/file becomes empty) or ADB /tmp/wos_ums_cmd ("1"/"0") */
static int poll_pc_ums_events(void) {
    /* 1. Check ADB command file /tmp/wos_ums_cmd */
    FILE *cf = fopen("/tmp/wos_ums_cmd", "r");
    if (cf) {
        char c = (char)fgetc(cf);
        fclose(cf);
        unlink("/tmp/wos_ums_cmd");
        if (c == '1' && !g_ums_active) { toggle_usb_mass_storage(); return 1; }
        if (c == '0' &&  g_ums_active) { toggle_usb_mass_storage(); return 1; }
    }
    /* 2. If UMS is active, check if PC already ejected the drive (lun/file == empty) */
    if (g_ums_active) {
        FILE *lf = fopen("/sys/class/android_usb/android0/f_mass_storage/lun/file", "r");
        if (lf) {
            char buf[64] = "";
            (void)fgets(buf, sizeof(buf), lf);
            fclose(lf);
            buf[strcspn(buf, "\r\n ")] = '\0';
            if (buf[0] == '\0') {
                g_ums_active = 0;
                ensure_sd_mounted();
                init_library();
                return 1;
            }
        }
    }
    return 0;
}

static int has_audio_ext(const char *n) {
    const char *dot = strrchr(n, '.');
    if (!dot) return 0;
    return strcasecmp(dot, ".wav") == 0 || strcasecmp(dot, ".flac") == 0 ||
           strcasecmp(dot, ".mp3") == 0 || strcasecmp(dot, ".m4a") == 0 ||
           strcasecmp(dot, ".aac") == 0 || strcasecmp(dot, ".ogg") == 0 ||
           strcasecmp(dot, ".opus") == 0 || strcasecmp(dot, ".aif") == 0 ||
           strcasecmp(dot, ".aiff") == 0 || strcasecmp(dot, ".wma") == 0 ||
           strcasecmp(dot, ".ape") == 0 || strcasecmp(dot, ".dsf") == 0 ||
           strcasecmp(dot, ".m4b") == 0 || strcasecmp(dot, ".mp4") == 0 ||
           strcasecmp(dot, ".webm") == 0;
}

static void load_track_metadata_and_art(int idx, int want_art);

static void scan_dir_audio_depth(const char *dir, const char *folder_label, int depth) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_track_count < MAX_TRACKS) {
        if (de->d_name[0] == '.') continue;
        char full[256];
        snprintf(full, sizeof(full), "%s/%.180s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (depth > 0) scan_dir_audio_depth(full, de->d_name, depth - 1);
            continue;
        }
        if (has_audio_ext(de->d_name)) {
            char title[64];
            snprintf(title, sizeof(title), "%.60s", de->d_name);
            char *dot = strrchr(title, '.');
            if (dot) *dot = '\0';
            snprintf(g_tracks[g_track_count], 64, "%s", title);
            snprintf(g_artists[g_track_count], 64, "%.63s", folder_label ? folder_label : "Kurogane Library");
            snprintf(g_albums[g_track_count], 64, "Hi-Res Audio");
            snprintf(g_track_paths[g_track_count], 256, "%s", full);
            int idx = g_track_count++;
            load_track_metadata_and_art(idx, 0); /* Read real FLAC Vorbis Japanese/Latin tags! */
        }
    }
    closedir(d);
}

/* ===================== Real Embedded FLAC Cover Art & Vorbis Tags ===================== */
static unsigned char *g_art_rgb = NULL;
static int g_art_w = 0, g_art_h = 0;
static int g_art_track_idx = -1;
static int g_art_cache_valid = 0;

typedef struct {
    int track_idx;
    int want_art;
    int got_art;
} flac_meta_ctx_t;

static void flac_meta_cb(void *pUserData, drflac_metadata *pMetadata) {
    flac_meta_ctx_t *ctx = (flac_meta_ctx_t *)pUserData;
    if (!ctx || !pMetadata) return;
    if (pMetadata->type == DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT) {
        drflac_vorbis_comment_iterator it;
        drflac_init_vorbis_comment_iterator(&it, pMetadata->data.vorbis_comment.commentCount,
                                            pMetadata->data.vorbis_comment.pComments);
        drflac_uint32 clen = 0;
        const char *cstr;
        while ((cstr = drflac_next_vorbis_comment(&it, &clen)) != NULL) {
            if (clen > 6 && strncasecmp(cstr, "TITLE=", 6) == 0) {
                size_t n = clen - 6; if (n > 63) n = 63;
                memcpy(g_tracks[ctx->track_idx], cstr + 6, n);
                g_tracks[ctx->track_idx][n] = '\0';
            } else if (clen > 7 && strncasecmp(cstr, "ARTIST=", 7) == 0) {
                size_t n = clen - 7; if (n > 63) n = 63;
                memcpy(g_artists[ctx->track_idx], cstr + 7, n);
                g_artists[ctx->track_idx][n] = '\0';
            } else if (clen > 6 && strncasecmp(cstr, "ALBUM=", 6) == 0) {
                size_t n = clen - 6; if (n > 63) n = 63;
                memcpy(g_albums[ctx->track_idx], cstr + 6, n);
                g_albums[ctx->track_idx][n] = '\0';
            }
        }
    } else if (ctx->want_art && !ctx->got_art && pMetadata->type == DRFLAC_METADATA_BLOCK_TYPE_PICTURE) {
        const unsigned char *pdata = (const unsigned char *)pMetadata->data.picture.pPictureData;
        int plen = (int)pMetadata->data.picture.pictureDataSize;
        if (pdata && plen > 32 && plen < 8 * 1024 * 1024) {
            int w = 0, h = 0, ch = 0;
            unsigned char *rgb = stbi_load_from_memory(pdata, plen, &w, &h, &ch, 3);
            if (rgb && w > 0 && h > 0) {
                if (g_art_rgb) stbi_image_free(g_art_rgb);
                g_art_rgb = rgb;
                g_art_w = w;
                g_art_h = h;
                ctx->got_art = 1;
            }
        }
    }
}

static uint32_t be32_at(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Fast pure-C MP4/M4A box walker for embedded cover art (covr) and title/artist tags */
static void mp4_walk_boxes(FILE *f, long end_off, int idx, int want_art, int depth) {
    if (depth > 8) return;
    while (ftell(f) + 8 <= end_off) {
        long box_start = ftell(f);
        unsigned char hdr[8];
        if (fread(hdr, 1, 8, f) != 8) break;
        uint64_t sz = be32_at(hdr);
        if (sz == 1) {
            unsigned char ext[8];
            if (fread(ext, 1, 8, f) != 8) break;
            sz = ((uint64_t)be32_at(ext) << 32) | be32_at(ext + 4);
        } else if (sz == 0) {
            sz = (uint64_t)(end_off - box_start);
        }
        if (sz < 8 || box_start + (long)sz > end_off) break;
        long box_end = box_start + (long)sz;

        if (memcmp(hdr + 4, "moov", 4) == 0 || memcmp(hdr + 4, "udta", 4) == 0 ||
            memcmp(hdr + 4, "ilst", 4) == 0) {
            mp4_walk_boxes(f, box_end, idx, want_art, depth + 1);
        } else if (memcmp(hdr + 4, "meta", 4) == 0) {
            /* FullBox: skip 4-byte version/flags */
            if (fseek(f, 4, SEEK_CUR) == 0) mp4_walk_boxes(f, box_end, idx, want_art, depth + 1);
        } else if (memcmp(hdr + 4, "covr", 4) == 0 && want_art && !g_art_rgb) {
            /* Walk child 'data' atom inside covr */
            while (ftell(f) + 16 <= box_end) {
                long ds = ftell(f);
                unsigned char dh[16];
                if (fread(dh, 1, 16, f) != 16) break;
                uint32_t dsz = be32_at(dh);
                if (dsz < 16 || ds + (long)dsz > box_end) break;
                if (memcmp(dh + 4, "data", 4) == 0) {
                    size_t plen = dsz - 16;
                    if (plen > 32 && plen < 8 * 1024 * 1024) {
                        unsigned char *img = (unsigned char *)malloc(plen);
                        if (img) {
                            if (fread(img, 1, plen, f) == plen) {
                                int w = 0, h = 0, ch = 0;
                                unsigned char *rgb = stbi_load_from_memory(img, (int)plen, &w, &h, &ch, 3);
                                if (rgb && w > 0 && h > 0) { g_art_rgb = rgb; g_art_w = w; g_art_h = h; }
                            }
                            free(img);
                        }
                    }
                    break;
                }
                fseek(f, ds + (long)dsz, SEEK_SET);
            }
        } else if ((memcmp(hdr + 4, "\xA9" "nam", 4) == 0 || memcmp(hdr + 4, "\xA9" "ART", 4) == 0 ||
                    memcmp(hdr + 4, "\xA9" "alb", 4) == 0) && box_end - ftell(f) >= 16) {
            unsigned char dh[16];
            if (fread(dh, 1, 16, f) == 16 && memcmp(dh + 4, "data", 4) == 0) {
                uint32_t dsz = be32_at(dh);
                if (dsz > 16 && dsz < 256) {
                    size_t slen = dsz - 16;
                    if (slen > 63) slen = 63;
                    char tmp[64];
                    if (fread(tmp, 1, slen, f) == slen) {
                        tmp[slen] = '\0';
                        if (hdr[5] == 'n')      snprintf(g_tracks[idx],  64, "%s", tmp);
                        else if (hdr[5] == 'A') snprintf(g_artists[idx], 64, "%s", tmp);
                        else if (hdr[5] == 'a') snprintf(g_albums[idx],  64, "%s", tmp);
                    }
                }
            }
        }
        if (fseek(f, box_end, SEEK_SET) != 0) break;
    }
}

/* Fast pure-C MP3 ID3v2 APIC embedded cover art reader */
static void load_mp3_id3_art(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    unsigned char h[10];
    if (fread(h, 1, 10, f) != 10 || memcmp(h, "ID3", 3) != 0) { fclose(f); return; }
    int ver = h[3];
    uint32_t tag_sz = ((uint32_t)(h[6] & 0x7F) << 21) | ((uint32_t)(h[7] & 0x7F) << 14) |
                      ((uint32_t)(h[8] & 0x7F) << 7)  |  (uint32_t)(h[9] & 0x7F);
    long end = 10 + (long)tag_sz;
    while (ftell(f) + 10 <= end) {
        unsigned char fh[10];
        if (fread(fh, 1, 10, f) != 10 || fh[0] == 0) break;
        uint32_t fsz = (ver == 4)
            ? (((uint32_t)(fh[4] & 0x7F) << 21) | ((uint32_t)(fh[5] & 0x7F) << 14) |
               ((uint32_t)(fh[6] & 0x7F) << 7)  |  (uint32_t)(fh[7] & 0x7F))
            : be32_at(fh + 4);
        long next_pos = ftell(f) + (long)fsz;
        if (fsz == 0 || next_pos > end) break;
        if (memcmp(fh, "APIC", 4) == 0 && fsz > 32 && fsz < 8 * 1024 * 1024) {
            unsigned char *buf = (unsigned char *)malloc(fsz);
            if (buf) {
                if (fread(buf, 1, fsz, f) == fsz) {
                    uint32_t p = 1; /* skip encoding byte */
                    while (p < fsz && buf[p] != 0) p++; /* skip MIME */
                    p += 2; /* skip NUL + picture type */
                    if (buf[0] == 1 || buf[0] == 2) {
                        while (p + 1 < fsz && !(buf[p] == 0 && buf[p + 1] == 0)) p += 2;
                        p += 2;
                    } else {
                        while (p < fsz && buf[p] != 0) p++;
                        p += 1;
                    }
                    if (p < fsz) {
                        int w = 0, h2 = 0, ch = 0;
                        unsigned char *rgb = stbi_load_from_memory(buf + p, (int)(fsz - p), &w, &h2, &ch, 3);
                        if (rgb && w > 0 && h2 > 0) { g_art_rgb = rgb; g_art_w = w; g_art_h = h2; }
                    }
                }
                free(buf);
            }
            break;
        }
        if (fseek(f, next_pos, SEEK_SET) != 0) break;
    }
    fclose(f);
}

static void load_track_metadata_and_art(int idx, int want_art) {
    if (idx < 0 || idx >= g_track_count) return;
    if (want_art && g_art_track_idx == idx && g_art_rgb) return;
    const char *path = g_track_paths[idx];
    if (!path || !path[0]) return;
    if (want_art) {
        if (g_art_rgb) { stbi_image_free(g_art_rgb); g_art_rgb = NULL; }
        g_art_w = g_art_h = 0;
        g_art_track_idx = idx;
        g_art_cache_valid = 0;
    }
    const char *dot = strrchr(path, '.');
    if (dot && strcasecmp(dot, ".flac") == 0) {
        flac_meta_ctx_t ctx = { idx, want_art, 0 };
        drflac *f = drflac_open_file_with_metadata(path, flac_meta_cb, &ctx, NULL);
        if (f) drflac_close(f);
    } else if (dot && (strcasecmp(dot, ".m4a") == 0 || strcasecmp(dot, ".mp4") == 0 || strcasecmp(dot, ".m4b") == 0)) {
        FILE *mf = fopen(path, "rb");
        if (mf) {
            fseek(mf, 0, SEEK_END);
            long fsz = ftell(mf);
            fseek(mf, 0, SEEK_SET);
            if (fsz > 16) mp4_walk_boxes(mf, fsz, idx, want_art, 0);
            fclose(mf);
        }
    } else if (dot && strcasecmp(dot, ".mp3") == 0 && want_art) {
        load_mp3_id3_art(path);
    }
    /* Fallback 1: matching <track_basename>.jpg / .png right next to the audio file */
    if (want_art && !g_art_rgb && dot) {
        const char *exts[] = { ".jpg", ".jpeg", ".png", NULL };
        size_t base_len = (size_t)(dot - path);
        for (int i = 0; exts[i] && base_len < 240; i++) {
            char cpath[256];
            memcpy(cpath, path, base_len);
            snprintf(cpath + base_len, sizeof(cpath) - base_len, "%s", exts[i]);
            int w = 0, h = 0, ch = 0;
            unsigned char *rgb = stbi_load(cpath, &w, &h, &ch, 3);
            if (rgb && w > 0 && h > 0) { g_art_rgb = rgb; g_art_w = w; g_art_h = h; break; }
        }
    }
    /* Fallback 2: cover/folder.jpg/.png or any .jpg/.png in the track's directory */
    if (want_art && !g_art_rgb) {
        const char *slash = strrchr(path, '/');
        if (slash) {
            char dir[220];
            size_t dlen = (size_t)(slash - path);
            if (dlen >= sizeof(dir)) dlen = sizeof(dir) - 1;
            memcpy(dir, path, dlen); dir[dlen] = '\0';
            const char *cands[] = { "cover.jpg", "cover.png", "folder.jpg", "folder.png", "Cover.jpg", "Folder.jpg", NULL };
            for (int i = 0; cands[i]; i++) {
                char cpath[256];
                snprintf(cpath, sizeof(cpath), "%s/%s", dir, cands[i]);
                int w = 0, h = 0, ch = 0;
                unsigned char *rgb = stbi_load(cpath, &w, &h, &ch, 3);
                if (rgb && w > 0 && h > 0) {
                    g_art_rgb = rgb; g_art_w = w; g_art_h = h;
                    break;
                }
            }
            if (!g_art_rgb) {
                DIR *dd = opendir(dir);
                if (dd) {
                    struct dirent *de;
                    while ((de = readdir(dd)) != NULL) {
                        const char *ed = strrchr(de->d_name, '.');
                        if (!ed) continue;
                        if (strcasecmp(ed, ".jpg") == 0 || strcasecmp(ed, ".jpeg") == 0 || strcasecmp(ed, ".png") == 0) {
                            char cpath[256];
                            snprintf(cpath, sizeof(cpath), "%s/%.180s", dir, de->d_name);
                            int w = 0, h = 0, ch = 0;
                            unsigned char *rgb = stbi_load(cpath, &w, &h, &ch, 3);
                            if (rgb && w > 0 && h > 0) { g_art_rgb = rgb; g_art_w = w; g_art_h = h; break; }
                        }
                    }
                    closedir(dd);
                }
            }
        }
    }
    if (want_art) g_art_cache_valid = 0;
}

static pthread_mutex_t g_art_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_art_req_idx = -1;
static volatile int g_art_ready_dirty = 0;

static void *art_decode_thread_fn(void *arg) {
    (void)arg;
    /* Pin background cover-art decoding to cpu1 (zero interference with UI on cpu2!) */
    pin_current_thread_cpu(1);
    while (1) {
        int req = g_art_req_idx;
        if (req >= 0) {
            g_art_req_idx = -1;
            pthread_mutex_lock(&g_art_mtx);
            load_track_metadata_and_art(req, 1);
            g_art_ready_dirty = 1;
            pthread_mutex_unlock(&g_art_mtx);
        } else {
            usleep(20000);
        }
    }
    return NULL;
}

static volatile int g_playing_ytm = 0;

static void set_play_track(int idx) {
    if (g_track_count <= 0) return;
    g_playing_ytm = 0;
    g_ytm.play_task_gen++; /* Cancel any in-flight YTM resolve so it never hijacks our SD song! */
    g_ytm.busy = 0;
    g_ytm.silent_busy = 0;
    g_cur_track = ((idx % g_track_count) + g_track_count) % g_track_count;
    /* Kick async background art/tag decode & lyrics fetch (ZERO UI stall on track switch!) */
    g_art_req_idx = g_cur_track;
    wos_lyrics_fetch_async(g_tracks[g_cur_track], g_artists[g_cur_track], g_track_paths[g_cur_track]);
    pthread_mutex_lock(&g_track_mtx);
    snprintf(g_play_path, sizeof(g_play_path), "%.255s", g_track_paths[g_cur_track]);
    pthread_mutex_unlock(&g_track_mtx);
    if (g_active_curl_pid > 0) kill(g_active_curl_pid, SIGKILL);
    if (g_active_ff_pid > 0) kill(g_active_ff_pid, SIGKILL);
    g_progress_sec = 0;
    g_audio_req_restart = 1;
}

static void init_library(void) {
    ensure_sd_mounted();
    g_track_count = 0;
    scan_dir_audio_depth("/mnt/sd/Music", "SD Music", 2);
    scan_dir_audio_depth("/tmp/Music", "RAM Music", 1);
    if (g_track_count == 0) scan_dir_audio_depth("/mnt/sd", "SD Card", 1);
    if (g_track_count == 0) {
        const char *titles[]  = { "Hi-Res Reference Tone", "Midnight Session", "Signature Acoustic", "Direct Source Test", NULL };
        const char *artists[] = { "Kurogane Gold",      "Phantasm Engine", "WCD9335 Tasha DAC",  "Reference 96k/24b",  NULL };
        const char *albums[]  = { "Kurogane OS",       "Gold Brass Edition","Studio Reference",   "Hi-Res Audio 192k",  NULL };
        for (int i = 0; titles[i] && g_track_count < MAX_TRACKS; i++) {
            snprintf(g_tracks[g_track_count], 64, "%s", titles[i]);
            snprintf(g_artists[g_track_count], 64, "%s", artists[i]);
            snprintf(g_albums[g_track_count], 64, "%s", albums[i]);
            g_track_paths[g_track_count][0] = '\0';
            g_track_count++;
        }
    }
    if (g_cur_track >= g_track_count) g_cur_track = 0;
    load_track_metadata_and_art(g_cur_track, 1);
    pthread_mutex_lock(&g_track_mtx);
    snprintf(g_play_path, sizeof(g_play_path), "%.255s", g_track_paths[g_cur_track]);
    pthread_mutex_unlock(&g_track_mtx);
}

/* ===================== Touch Discovery ===================== */
static int g_touch_fd = -1;            /* current Clearpad evdev fd (shown on System tab) */
static int g_touch_err = 0;            /* last evdev open errno (shown on System tab) */
static unsigned long g_touch_frames = 0; /* touch SYN_REPORT frames with ABS data */
static void populate_input_nodes(void) {
    DIR *d = opendir("/sys/class/input");
    if (!d) return;
    mkdir("/dev/input", 0755);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char devpath[128], sysdev[160], buf[64] = {0};
        snprintf(devpath, sizeof(devpath), "/dev/input/%.64s", de->d_name);
        if (access(devpath, F_OK) == 0) continue;
        snprintf(sysdev, sizeof(sysdev), "/sys/class/input/%.64s/dev", de->d_name);
        int fd = open(sysdev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            unsigned int maj = 0, min = 0;
            if (sscanf(buf, "%u:%u", &maj, &min) == 2) mknod(devpath, S_IFCHR | 0660, makedev(maj, min));
        }
    }
    closedir(d);
}

static int open_touch_evdev(void) {
    populate_input_nodes();
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *de;
    int fallback_fd = -1;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/input/%.64s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) { g_touch_err = errno; continue; }
        char name[96] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        if (strstr(name, "clearpad")) {
            if (fallback_fd >= 0) close(fallback_fd);
            closedir(d);
            return fd;
        }
        if (fallback_fd < 0 && strstr(name, "touch")) {
            fallback_fd = fd;
        } else {
            close(fd);
        }
    }
    closedir(d);
    return fallback_fd;
}

static int g_jack_fd = -1;
static int g_btn_jack_fd = -1;

static int open_hwkey_evdevs(int *out_fds, int max_fds) {
    populate_input_nodes();
    int n = 0;
    DIR *d = opendir("/dev/input");
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < max_fds) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/input/%.64s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[96] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        int is_headset_jack = (strstr(name, "Headset Jack") != NULL) ? 1 : 0;
        int is_btn_jack = (strstr(name, "Button Jack") != NULL || strstr(name, "tasha") != NULL) ? 1 : 0;
        if (is_headset_jack || is_btn_jack || strstr(name, "key") || strstr(name, "gpio") || strstr(name, "pwr") || strstr(name, "qpnp") || strstr(name, "pon")) {
            if (is_headset_jack && g_jack_fd < 0) {
                /* Give dedicated jack_instant_thread_fn exclusive 0.05ms IRQ ownership of Headset Jack evdev! */
                g_jack_fd = fd;
                continue;
            }
            if (strstr(name, "Button Jack") != NULL && g_btn_jack_fd < 0) g_btn_jack_fd = fd;
            out_fds[n++] = fd;
        } else {
            close(fd);
        }
    }
    closedir(d);
    return n;
}

static int open_fb0_retry(void) {
    const char *paths[] = { "/dev/graphics/fb0", "/dev/fb0", NULL };
    for (int retry = 0; retry < 30; retry++) {
        for (int i = 0; paths[i]; i++) {
            int fd = open(paths[i], O_RDWR | O_CLOEXEC);
            if (fd >= 0) return fd;
        }
        usleep(200000);
    }
    return -1;
}

/* ===================== Kurogane OS State ===================== */
/* Automatic 3.5mm headphone jack detection (like a real dedicated DAP!):
 * returns 1 if headphones/headset inserted, 0 if unplugged */
static int detect_headphone_jack(void) {
    /* 1. Instant 0.01ms cached Headset Jack EVIOCGSW check (direct kernel switch state!) */
    if (g_jack_fd >= 0) {
        unsigned char sw_bits[(SW_MAX + 7) / 8] = {0};
        if (ioctl(g_jack_fd, EVIOCGSW(sizeof(sw_bits)), sw_bits) >= 0) {
            int hp  = (sw_bits[SW_HEADPHONE_INSERT / 8] >> (SW_HEADPHONE_INSERT % 8)) & 1;
            int mic = (sw_bits[SW_MICROPHONE_INSERT / 8] >> (SW_MICROPHONE_INSERT % 8)) & 1;
            int lo  = (sw_bits[SW_LINEOUT_INSERT / 8] >> (SW_LINEOUT_INSERT % 8)) & 1;
            int phy = (sw_bits[SW_JACK_PHYSICAL_INSERT / 8] >> (SW_JACK_PHYSICAL_INSERT % 8)) & 1;
            return (hp || mic || lo || phy) ? 1 : 0;
        }
    }
    /* 2. Fallback sysfs h2w switch check */
    FILE *f = fopen("/sys/class/switch/h2w/state", "r");
    if (f) {
        int st = 0;
        if (fscanf(f, "%d", &st) == 1 && st > 0) { fclose(f); return 1; }
        fclose(f);
    }
    populate_input_nodes();
    DIR *d = opendir("/dev/input");
    if (!d) return 0;
    struct dirent *de;
    int ev_val = 0;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/input/%.64s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[96] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        if (strstr(name, "Headset Jack") || strstr(name, "Jack") || strstr(name, "tasha")) {
            unsigned char sw_bits[(SW_MAX + 7) / 8] = {0};
            if (ioctl(fd, EVIOCGSW(sizeof(sw_bits)), sw_bits) >= 0) {
                int hp  = (sw_bits[SW_HEADPHONE_INSERT / 8] >> (SW_HEADPHONE_INSERT % 8)) & 1;
                int mic = (sw_bits[SW_MICROPHONE_INSERT / 8] >> (SW_MICROPHONE_INSERT % 8)) & 1;
                int lo  = (sw_bits[SW_LINEOUT_INSERT / 8] >> (SW_LINEOUT_INSERT % 8)) & 1;
                int phy = (sw_bits[SW_JACK_PHYSICAL_INSERT / 8] >> (SW_JACK_PHYSICAL_INSERT % 8)) & 1;
                if (hp || mic || lo || phy) ev_val = 1;
            }
        }
        close(fd);
        if (ev_val) break;
    }
    closedir(d);
    return ev_val;
}

static int g_view = 0;         /* 0=Now Playing, 1=Library/YTM, 2=Sound Settings, 3=System */
static int g_lib_mode = 0;     /* 0=Local SD Library, 1=YouTube Music (Open-Source Piped) */
static wos_audio_route_t g_last_auto_route = (wos_audio_route_t)-1;
static int g_shuffle = 0, g_repeat = 1;

static int g_cfw_tuning = 0;   /* 0=Gold Brass, 1=Bright Clear, 2=EarPods YTM, 3=Midnight */
static int g_rate_idx = 1;     /* 0=44.1, 1=48, 2=96, 3=192 */
static int g_direct_src = 0;   /* 0=Kurogane DSP active (Harmonic Upscaler ON by default), 1=Bit-Perfect Direct */
static int g_dsee_hx = 1;      /* High-frequency harmonic upscaler */
static int g_clear_audio = 0;  /* Stage Clarity stereo enhancer */
static int g_dcpl_mode = 0;    /* 0=OFF, 1..6=Type A/B Low/Std/High */
static int g_vinyl_mode = 0;   /* 0=OFF, 1..4=Std/Arm/Turntable/Subtle */
static int g_hph_gain = 4;     /* Ultra-low-noise analog PA gain for 17-ohm SE215 (-6 dB hiss vs gain 8!) */
static int g_wled = 2500;

static const char *CFW_NAMES[]   = { "Gold", "Clear", "EarPods", "Midnight" };
/* All 3 WCD9335 Amp Modes use proven audible Class-H Hi-Fi paths (CLSH_DSM_OUT -> ZERO silence bug!) */
static const char *AMP_LABELS[]  = { "CLS_H_HIFI", "CLS_H_LOHIFI", "CLS_H_LP", "CLS_H_HIFI" };
static const char *RATE_ALSA[]   = { "KHZ_44P1", "KHZ_48", "KHZ_96", "KHZ_192" };

static void enforce_safe_hph_gain(void) {
    /* COMP1/2=0 locks WCD9335_HPH_L_EN bit 0x20=1 -> strict fixed-register HPHL/HPHR Volume (zero compander blast!).
     * RX1/RX2 Digital Volume = 84 (0.0 dB TRUE BIT-ACCURATE UNITY!) -> full clean headroom without -28dB crush! */
    (void)alsa_set_int("COMP1 Switch", 0);
    (void)alsa_set_int("COMP2 Switch", 0);
    (void)alsa_set_int("HPHL Volume", g_hph_gain);
    (void)alsa_set_int("HPHR Volume", g_hph_gain);
    (void)alsa_set_int("RX1 Digital Volume", 84);
    (void)alsa_set_int("RX2 Digital Volume", 84);
}

/* Instant (<1ms) cutoff of the OLD output on jack plug/unplug so ZERO audio leaks while
 * audio_thread_fn cleanly reopens PCM (~20ms) with exact WCD9335 tasha_hw_params() clock sync! */
static void silence_old_route_fast(wos_audio_route_t new_r) {
    if (new_r == WOS_OUT_HEADPHONE) {
        (void)alsa_set_enum("RX INT7_1 MIX1 INP0", "ZERO");
        (void)alsa_set_enum("RX INT8_1 MIX1 INP0", "ZERO");
        (void)alsa_set_int("SpkrLeft SWR DAC_Port Switch", 0);
        (void)alsa_set_int("SpkrRight SWR DAC_Port Switch", 0);
    } else {
        (void)alsa_set_enum("RX INT1_1 MIX1 INP0", "ZERO");
        (void)alsa_set_enum("RX INT2_1 MIX1 INP0", "ZERO");
    }
}

static void apply_dac_all(void) {
    route_wcd9335_output();
    (void)alsa_set_enum("RX HPH Mode", AMP_LABELS[g_amp_mode % 3]);
    /* CRITICAL EAR-SAFETY (wcd9335.c:3495 & 3848):
     * COMP1/2=1 clears WCD9335_HPH_L_EN bit 0x20 -> bypasses HPHL/HPHR Volume register and lets
     * hardware compander blast at full +18dB gain on track switch!
     * Locking COMP1/2=0 keeps bit 0x20=1 (strict fixed register HPHL/HPHR Volume + cleaner audiophile path!) */
    (void)alsa_set_int("COMP1 Switch", 0);
    (void)alsa_set_int("COMP2 Switch", 0);
    (void)alsa_set_int("HPHL Volume", g_hph_gain);
    (void)alsa_set_int("HPHR Volume", g_hph_gain);
    /* Bit-accurate 0.0 dB digital unity on RX1/RX2 (84 = 0 dB) so analog HPHL/R Volume (0..20)
     * and software VOL_HPH (0..120) give unrestricted, hiss-free dynamic range! */
    (void)alsa_set_int("RX1 Digital Volume", 84);
    (void)alsa_set_int("RX2 Digital Volume", 84);
    (void)alsa_set_int("RX7 Digital Volume", 82);
    (void)alsa_set_int("RX8 Digital Volume", 82);
    /* Unlock WCD9335 hidden 0.48 Hz interpolator HPF (stock default is 4 Hz -> eliminates sub-bass phase lag!) */
    (void)alsa_set_enum("RX INT1_1 HPF cut off", "CF_NEG_3DB_0P48HZ");
    (void)alsa_set_enum("RX INT2_1 HPF cut off", "CF_NEG_3DB_0P48HZ");
    int want_96k = (g_route == WOS_OUT_HEADPHONE && g_hires_mode <= 1 && g_96k_ok != 0);
    int want_24b = (g_route == WOS_OUT_HEADPHONE && g_hires_mode == 0 && g_96k_ok != 0 && g_s24_3le_ok != 0);
    (void)alsa_set_enum("SLIM_0_RX SampleRate", want_96k ? "KHZ_96" : "KHZ_48");
    (void)alsa_set_enum("SLIM_0_RX Format", want_24b ? "S24_3LE" : "S16_LE");
    (void)alsa_set_int("Compress Gapless Playback", 1);
}

static void sync_dsp_flags_locked(void) {
    g_dsp_cfg.direct_source = g_direct_src;
    /* Genuine ITU-R BS.1770 K-Weighted LUFS Dynamic Normalizer (64-bit double, True-Peak Guard!) */
    g_dsp_cfg.norm.enabled = g_dyn_norm;
    g_dsp_cfg.norm.target_lufs = -16.0;
    g_dsp_cfg.norm.max_boost_db = 6.0;
    g_dsp_cfg.norm.max_cut_db = 12.0;
    g_dsp_cfg.norm.peak_guard_dbfs = -1.5;
    g_dsp_cfg.dsee.enabled  = g_dsee_hx;
    g_dsp_cfg.clear.enabled = g_clear_audio;
    if (g_dcpl_mode > 0) {
        g_dsp_cfg.dcpl.enabled = 1;
        g_dsp_cfg.dcpl.mode = g_dcpl_mode - 1;
    } else {
        g_dsp_cfg.dcpl.enabled = 0;
    }
    if (g_vinyl_mode > 0) {
        g_dsp_cfg.vinyl.enabled = 1;
        g_dsp_cfg.vinyl.preset = g_vinyl_mode - 1;
    } else {
        g_dsp_cfg.vinyl.enabled = 0;
    }
    g_dsp_dirty = 1;
}

static void apply_cfw_tuning_ex(int idx, int preserve_hw) {
    (void)preserve_hw;
    g_cfw_tuning = idx % 4;
    pthread_mutex_lock(&g_dsp_mtx);
    if (g_cfw_tuning == 0) {
        wm_preset_signature(&g_dsp_cfg, WM_SIG_GOLD_BRASS);
    } else if (g_cfw_tuning == 1) {
        wm_preset_signature(&g_dsp_cfg, WM_SIG_BRIGHT_DAWN);
    } else if (g_cfw_tuning == 2) {
        wm_preset_airpods_ytm(&g_dsp_cfg);
    } else {
        wm_preset_signature(&g_dsp_cfg, WM_SIG_WARM_MIDNIGHT);
    }
    sync_dsp_flags_locked();
    pthread_mutex_unlock(&g_dsp_mtx);
    /* Pure 64-bit DSP crossfade (NEVER tear down Q6 PCM / WCD9335 amp rails on CFW switch!) */
}

static void apply_cfw_tuning(int idx) {
    apply_cfw_tuning_ex(idx, 0);
}

static void sync_route_volume(wos_audio_route_t r) {
    if (r == WOS_OUT_HEADPHONE) {
        if (g_vol_hph > 120) g_vol_hph = 120;
        if (g_vol_hph < 0)   g_vol_hph = 0;
        g_vol_step = g_vol_hph;
    } else {
        if (g_vol_spk > 120) g_vol_spk = 120;
        if (g_vol_spk < 0)   g_vol_spk = 0;
        g_vol_step = g_vol_spk;
    }
}

static void *jack_instant_thread_fn(void *arg) {
    (void)arg;
    /* Dedicated 0.05ms IRQ-driven 3.5mm jack watcher on CPU0:
     * 1. Immediately silences old output (<1ms, zero speaker leak!) on SW_JACK_PHYSICAL_INSERT.
     * 2. Signals audio_thread_fn (g_route_dirty=1) for clean ~20ms PCM reopen so tasha_hw_params()
     *    ALWAYS programs exact WCD9335 RX{1,2,7,8}_RX_PATH_CTL interpolator rates!
     * 3. Re-enforces HPHL/HPHR gain + CLSH_DSM_OUT when SW_HEADPHONE_INSERT fires after wcd-mbhc-v2 ZDET! */
    pin_current_thread_cpu(0);
    struct sched_param sp = { .sched_priority = 25 };
    (void)pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
    while (1) {
        int fd = g_jack_fd;
        if (fd < 0) { usleep(50000); continue; }
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int rc = poll(&pfd, 1, -1);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            struct input_event ev;
            while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_SW &&
                    (ev.code == SW_JACK_PHYSICAL_INSERT || ev.code == SW_HEADPHONE_INSERT ||
                     ev.code == SW_MICROPHONE_INSERT || ev.code == SW_LINEOUT_INSERT)) {
                    int plugged = (ev.code == SW_JACK_PHYSICAL_INSERT) ? (ev.value ? 1 : 0) : detect_headphone_jack();
                    wos_audio_route_t desired = wos_select_seamless_route(plugged);
                    if (desired != g_last_auto_route) {
                        wos_audio_route_t prev = g_last_auto_route;
                        if (prev == WOS_OUT_HEADPHONE && desired == WOS_OUT_SPEAKER && g_unplug_automute) {
                            g_muted = 1;
                        } else if (desired == WOS_OUT_HEADPHONE) {
                            g_muted = 0; /* Always auto-unmute immediately when earphones are plugged in! */
                        }
                        g_last_auto_route = desired;
                        g_route = desired;
                        sync_route_volume(desired);
                        /* Instant <1ms cutoff of old output + clean PCM reopen for hardware clock sync! */
                        silence_old_route_fast(desired);
                        g_route_dirty = 1;
                        g_jack_ui_dirty = 1;
                    } else if (desired == WOS_OUT_HEADPHONE && ev.value == 1 &&
                               (ev.code == SW_HEADPHONE_INSERT || ev.code == SW_MICROPHONE_INSERT)) {
                        /* wcd-mbhc-v2 just finished ZDET impedance measurement (~150ms post-insert):
                         * re-lock CLSH_DSM_OUT & safe analog/digital HPH gain so ZDET never leaves HPH muted! */
                        (void)alsa_set_enum("RX INT1 DEM MUX", "CLSH_DSM_OUT");
                        (void)alsa_set_enum("RX INT2 DEM MUX", "CLSH_DSM_OUT");
                        enforce_safe_hph_gain();
                    }
                }
            }
        }
    }
    return NULL;
}

static volatile uint64_t g_vol_save_at_ms = 0;

static void load_vol_settings(void) {
    FILE *f = fopen("/mnt/sd/kurogane_vol.conf", "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        if (sscanf(line, "VOL_SPK=%d", &v) == 1) {
            if (v < 0) v = 0;
            if (v > 120) v = 120;
            g_vol_spk = v;
        } else if (sscanf(line, "VOL_HPH=%d", &v) == 1) {
            if (v < 0) v = 0;
            if (v > 120) v = 120;
            g_vol_hph = v;
        } else if (sscanf(line, "WLED=%d", &v) == 1) {
            if (v < 300) v = 300;
            if (v > 4000) v = 4000;
            g_wled = v;
        } else if (sscanf(line, "UNPLUG_MUTE=%d", &v) == 1) {
            g_unplug_automute = (v != 0);
        } else if (sscanf(line, "DYN_NORM=%d", &v) == 1) {
            g_dyn_norm = (v != 0);
        } else if (sscanf(line, "AMP_MODE=%d", &v) == 1) {
            if (v >= 0 && v <= 2) g_amp_mode = v;
        } else if (sscanf(line, "HPH_GAIN=%d", &v) == 1) {
            if (v >= 0 && v <= 20) g_hph_gain = v;
        } else if (sscanf(line, "CFW_TUNING=%d", &v) == 1) {
            if (v >= 0 && v <= 3) g_cfw_tuning = v;
        } else if (sscanf(line, "FIR_IDX=%d", &v) == 1) {
            if (v >= 0 && v < MAX_FIR_PROFILES) g_fir_idx = v;
        } else if (sscanf(line, "HARMONIC_UP=%d", &v) == 1) {
            g_dsee_hx = (v != 0);
        } else if (sscanf(line, "STAGE_CLARITY=%d", &v) == 1) {
            g_clear_audio = (v != 0);
        } else if (sscanf(line, "DCPL_MODE=%d", &v) == 1) {
            if (v >= 0 && v <= WM_DCPL_COUNT) g_dcpl_mode = v;
        } else if (sscanf(line, "VINYL_MODE=%d", &v) == 1) {
            if (v >= 0 && v <= WM_VINYL_COUNT) g_vinyl_mode = v;
        } else if (sscanf(line, "DIRECT_SRC=%d", &v) == 1) {
            g_direct_src = (v != 0);
        } else if (sscanf(line, "XFEED_MODE=%d", &v) == 1) {
            if (v >= 0 && v <= 3) g_xfeed_mode = v;
        } else if (sscanf(line, "ISO226_ON=%d", &v) == 1) {
            g_iso226_on = (v != 0);
        } else if (sscanf(line, "HIRES_MODE=%d", &v) == 1) {
            if (v >= 0 && v <= 2) g_hires_mode = v;
        } else if (sscanf(line, "PHANTASM_MODE=%d", &v) == 1) {
            if (v >= 0 && v < WOS_PHANTASM_MODE_COUNT) g_phantasm_mode = v;
        } else if (sscanf(line, "HYPERSONIC_ON=%d", &v) == 1) {
            g_hypersonic_on = (v != 0);
        }
    }
    fclose(f);
}

static void save_vol_settings(void) {
    if (g_ums_active) return;
    FILE *f = fopen("/mnt/sd/kurogane_vol.conf", "w");
    if (!f) return;
    fprintf(f,
            "VOL_SPK=%d\nVOL_HPH=%d\nWLED=%d\nUNPLUG_MUTE=%d\nDYN_NORM=%d\n"
            "AMP_MODE=%d\nHPH_GAIN=%d\nCFW_TUNING=%d\nFIR_IDX=%d\n"
            "HARMONIC_UP=%d\nSTAGE_CLARITY=%d\nDCPL_MODE=%d\nVINYL_MODE=%d\nDIRECT_SRC=%d\n"
            "XFEED_MODE=%d\nISO226_ON=%d\nHIRES_MODE=%d\nPHANTASM_MODE=%d\nHYPERSONIC_ON=%d\n",
            (int)g_vol_spk, (int)g_vol_hph, g_wled, g_unplug_automute, g_dyn_norm,
            g_amp_mode, g_hph_gain, g_cfw_tuning, (int)g_fir_idx,
            g_dsee_hx, g_clear_audio, g_dcpl_mode, g_vinyl_mode, g_direct_src,
            (int)g_xfeed_mode, (int)g_iso226_on, (int)g_hires_mode,
            (int)g_phantasm_mode, (int)g_hypersonic_on);
    fclose(f);
}

static void adjust_volume_step(int new_step) {
    int vmax = current_vol_max();
    if (new_step < 0) new_step = 0;
    if (new_step > vmax) new_step = vmax;
    g_vol_step = new_step;
    if (g_route == WOS_OUT_HEADPHONE) g_vol_hph = new_step;
    else                              g_vol_spk = new_step;
    g_muted = 0; /* Any volume adjustment unmutes; NEVER forces volume popup open! */
    g_vol_save_at_ms = now_ms() + 1500ULL;
}

/* ===================== Pixel-Exact Kurogane UI (Astra Spec, Clean-Room) ===================== */
#include "kurogane_one_ui.h"

static int read_wled_brightness(void) {
    int v = 0;
    FILE *f = fopen("/sys/class/leds/wled/brightness", "r");
    if (f) { (void)fscanf(f, "%d", &v); fclose(f); }
    return v;
}

static double read_uptime_sec(void) {
    double u = 0.0;
    FILE *f = fopen("/proc/uptime", "r");
    if (f) { (void)fscanf(f, "%lf", &u); fclose(f); }
    return u;
}

/* Clearpad driver's own readiness: its fwinfo sysfs attr stays empty until post_probe is done,
 * then reports "state=running ... active=true" (clearpad_core.c clearpad_state_show). */
static int clearpad_ready(void) {
    char path[64], buf[256];
    for (int i = 0; i < 16; i++) {
        snprintf(path, sizeof(path), "/sys/class/input/event%d/device/fwinfo", i);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) return 0;
        buf[n] = '\0';
        return strstr(buf, "state=running") && strstr(buf, "active=true");
    }
    return 0;
}

static void run_kurogane_boot_animation(int fb, struct fb_var_screeninfo *vinfo, int *out_tfd) {
    int tfd = -1;
    int frame = 0;

    /* Show frame 0 immediately so the very first pixel when LCD wakes is the Kurogane boot animation! */
    draw_kurogane_boot_frame(0, 1.0f);
    fb_flush_band(0, g_h);
    vinfo->yoffset = 0;
    vinfo->activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
    ioctl(fb, FBIOPAN_DISPLAY, vinfo);

    if (access("/run/dsi_done", F_OK) != 0) {
        usleep(300000);
        if (write_str("/proc/kexec_dsi_step", "31") == 0) {
            int dfd = open("/run/dsi_done", O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
            if (dfd >= 0) close(dfd);
        }
    }

    while (1) {
        double up = read_uptime_sec();

        if (tfd < 0) tfd = open_touch_evdev();
        populate_sound_nodes();

        float alpha = (up < 0.8) ? (float)(up / 0.8) : 1.0f;
        if (alpha > 1.0f) alpha = 1.0f;

        draw_kurogane_boot_frame(frame, alpha);
        fb_flush_band(0, g_h);
        vinfo->yoffset = 0;
        vinfo->activate = FB_ACTIVATE_NOW;
        ioctl(fb, FBIOPAN_DISPLAY, vinfo);

        /* Poll clearpad_ready() from t>=4s and transition after 1.5s baseline settle (fallback cap 35s). */
        static double cp_ready_at = 0.0;
        if (up >= 4.0 && tfd >= 0 && (frame % 8) == 0) {
            if (cp_ready_at == 0.0 && clearpad_ready()) cp_ready_at = up;
            if (cp_ready_at > 0.0 && (up - cp_ready_at) >= 1.5) break;
        }
        if (up >= 35.0) {
            break;
        }

        frame++;
        usleep(33333); /* Exact 30fps Kurogane bootanimation.zip timing */
    }

    /* Smooth fade-out before revealing Home/Now Playing */
    for (int f = 6; f >= 0; f--) {
        draw_kurogane_boot_frame(frame++, (float)f / 6.0f);
        fb_flush_band(0, g_h);
        vinfo->yoffset = 0;
        vinfo->activate = FB_ACTIVATE_NOW;
        ioctl(fb, FBIOPAN_DISPLAY, vinfo);
        usleep(28000);
    }

    *out_tfd = tfd;
}

/* ===================== 30fps Screen Transition Buffers & Helpers ===================== */
static uint8_t *g_fb_prev = NULL;
static uint8_t *g_fb_next = NULL;
static int g_trans_active = 0;
static int g_trans_type   = 0; /* 1=slide_down(lib in), 2=slide_up(lib out/snd in), 3=slide_down(snd out), 4=fade */
static uint64_t g_trans_start_ms = 0;
static uint64_t g_trans_dur_ms   = 180;

static void start_view_transition(int new_view, uint64_t tnow) {
    if (new_view == g_view) return;
    (void)tnow;
    /* Instant crisp page switch (no vertical slide/roll animation) */
    g_trans_active = 0;
    g_view = new_view;
    g_dirty |= DIRTY_BODY | DIRTY_NAV | DIRTY_HEADER;
}

static void render_transition_step(uint64_t tnow) {
    if (!g_trans_active) return;
    float u = (float)(tnow - g_trans_start_ms) / (float)g_trans_dur_ms;
    if (u >= 1.0f) {
        size_t body_bytes = (size_t)WM_BODY_H * (size_t)g_line_len;
        memcpy(g_fb + (size_t)WM_HDR_Y1 * g_line_len, g_fb_next, body_bytes);
        g_trans_active = 0;
        return;
    }
    float um1 = u - 1.0f;
    float e = sqrtf(1.0f - um1 * um1);
    int H = WM_BODY_H;
    if (g_trans_type == 1) {
        int cut = (int)(e * (float)H);
        if (cut < 0) cut = 0;
        if (cut > H) cut = H;
        if (cut > 0) {
            memcpy(g_fb + (size_t)WM_HDR_Y1 * g_line_len,
                   g_fb_next + (size_t)(H - cut) * g_line_len,
                   (size_t)cut * g_line_len);
        }
        if (cut < H) {
            memcpy(g_fb + (size_t)(WM_HDR_Y1 + cut) * g_line_len,
                   g_fb_prev,
                   (size_t)(H - cut) * g_line_len);
        }
    } else if (g_trans_type == 2) {
        int cut = (int)(e * (float)H);
        if (cut < 0) cut = 0;
        if (cut > H) cut = H;
        if (H - cut > 0) {
            memcpy(g_fb + (size_t)WM_HDR_Y1 * g_line_len,
                   g_fb_prev + (size_t)cut * g_line_len,
                   (size_t)(H - cut) * g_line_len);
        }
        if (cut > 0) {
            memcpy(g_fb + (size_t)(WM_HDR_Y1 + H - cut) * g_line_len,
                   g_fb_next,
                   (size_t)cut * g_line_len);
        }
    } else {
        uint32_t a = (uint32_t)(e * 255.0f);
        uint32_t ia = 255u - a;
        for (int y = 0; y < H; y++) {
            const uint32_t *sp = (const uint32_t *)(g_fb_prev + (size_t)y * g_line_len);
            const uint32_t *sn = (const uint32_t *)(g_fb_next + (size_t)y * g_line_len);
            uint32_t *dp       = (uint32_t *)(g_fb + (size_t)(WM_HDR_Y1 + y) * g_line_len);
            for (int x = 0; x < g_w; x++) {
                uint32_t p = sp[x], n = sn[x];
                uint32_t rb = (((p & 0x00FF00FFu) * ia + (n & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
                uint32_t g  = ((((p >> 8) & 0xFFu) * ia + ((n >> 8) & 0xFFu) * a) >> 8) << 8;
                dp[x] = rb | g | g_a_mask;
            }
        }
    }
}

static void kill_inflight_stream_fast(void) {
    pid_t cp = g_active_curl_pid;
    pid_t fp = g_active_ff_pid;
    if (cp > 0) kill(cp, SIGKILL);
    if (fp > 0) kill(fp, SIGKILL);
}

static void start_ytm_track_clean(int idx, uint64_t tnow, int jump_to_np) {
    if (g_ytm.item_count <= 0) return;
    idx = ((idx % g_ytm.item_count) + g_ytm.item_count) % g_ytm.item_count;

    /* INSTANT CUT (<15ms): Stop the previous SD/YTM track the VERY instant the thumbnail is tapped!
     * Immediately switch Now Playing title, artist, and artwork so there is ZERO old-song bleed or mismatch! */
    g_playing_ytm = 1;
    g_playing = 0;
    pthread_mutex_lock(&g_track_mtx);
    g_play_path[0] = '\0';
    pthread_mutex_unlock(&g_track_mtx);
    kill_inflight_stream_fast();
    g_audio_req_restart = 1;
    g_progress_sec = 0;
    g_audio_frames_played = 0;
    g_audio_pos_ms = 0;
    g_track_eof = 0;
    g_np_marquee_t0_ms = tnow;

    /* Kick instant ~0.19s IPv4 IOS_PRODUCER resolve + live stream (~0.30s to first note!) + synced lyrics */
    wos_ytm_play_async(idx);
    wos_lyrics_fetch_async(g_ytm.items[idx].title, g_ytm.items[idx].artist, "ytm://stream");

    /* Immediately swap cached thumbnail into Now Playing / Mini-Player artwork */
    pthread_mutex_lock(&g_art_mtx);
    pthread_mutex_lock(&g_ytm_mtx);
    if (g_ytm.thumb_rgb[idx] && g_ytm.thumb_w[idx] > 0 && g_ytm.thumb_h[idx] > 0) {
        size_t sz = (size_t)g_ytm.thumb_w[idx] * (size_t)g_ytm.thumb_h[idx] * 3;
        unsigned char *cp = (unsigned char *)malloc(sz);
        if (cp) {
            memcpy(cp, g_ytm.thumb_rgb[idx], sz);
            if (g_art_rgb) stbi_image_free(g_art_rgb);
            g_art_rgb = cp;
            g_art_w = g_ytm.thumb_w[idx];
            g_art_h = g_ytm.thumb_h[idx];
            g_art_cache_valid = 0;
        }
    }
    g_duration_sec = g_ytm.items[idx].duration_sec > 0 ? g_ytm.items[idx].duration_sec : 240;
    pthread_mutex_unlock(&g_ytm_mtx);
    pthread_mutex_unlock(&g_art_mtx);

    if (jump_to_np) start_view_transition(0, tnow);
}

static void execute_list_tap(int x, int y, uint64_t tnow) {
    if (g_view == 1) {
        /* Dedicated Local Files Library */
        if (y >= WM_LIST_Y0 && y < WM_NAV_Y0 - 5) {
            int idx = (int)((float)(y - WM_LIST_Y0) + g_scroll_lib_px) / WM_ROW_H;
            if (idx >= 0 && idx < g_track_count) {
                set_play_track(idx);
                g_playing = 1;
                start_view_transition(0, tnow);
                g_dirty |= DIRTY_HEADER;
            }
        }
    } else if (g_view == 5) {
        /* Dedicated YouTube Music App View */
        if (g_ytm.qr_active) {
            /* Cancel button at bottom of QR modal (y >= 1490) */
            if (y >= 1480 || x < 75 || x > g_w - 75) {
                wos_ytm_cancel_qr_login();
                g_dirty |= DIRTY_BODY;
            }
            return;
        }
        if (y >= WM_YTM_TOP_Y0 && y < WM_YTM_TOP_Y1) {
            /* Sleek Top App Bar: Search Icon (x=780..925) | Account/Premium QR Avatar (x>=925) */
            if (x >= 925) {
                wos_ytm_start_qr_login();
                g_dirty |= DIRTY_BODY;
            } else if (x >= 780) {
                g_kbd_target = 3;
                kbd_open("Search YouTube Music", g_ytm.last_query, 63, 0, KBD_MODE_KANA9);
                wos_ytm_suggest_async(g_kbd.buf);
                g_dirty |= DIRTY_FULL;
            }
        } else if (y >= WM_YTM_BTAB_Y0 && y < WM_NAV_Y0) {
            /* Authentic 4-Button Bottom YouTube Music Tab Bar: [ ホーム | 検索 | アップロード | 履歴 ] */
            int slot = x / 270;
            if (slot < 0) slot = 0;
            if (slot > 3) slot = 3;
            if (slot == 1) {
                /* 検索 -> Open Gboard Search directly! */
                g_kbd_target = 3;
                kbd_open("Search YouTube Music", g_ytm.last_query, 63, 0, KBD_MODE_KANA9);
                wos_ytm_suggest_async(g_kbd.buf);
                g_dirty |= DIRTY_FULL;
            } else {
                const int slot_to_tab[4] = { 0, 3, 5, 4 };
                g_scroll_ytm_px = 0.0f;
                g_ytm_sd_page = 0;
                wos_ytm_load_conf();
                wos_ytm_load_tab_async(slot_to_tab[slot]);
                g_dirty |= DIRTY_BODY;
            }
        } else if (ytm_has_mini_player() && y >= ytm_list_bottom_y() && y < WM_YTM_BTAB_Y0) {
            /* Floating YouTube Music Mini-Player Bar: Play/Pause | Next | Tap body -> Kurogane Now Playing! */
            if (x >= 955) {
                if (g_playing_ytm && g_ytm.item_count > 0) {
                    start_ytm_track_clean(g_ytm.playing_ytm_idx + 1, tnow, 0);
                } else if (g_track_count > 0) {
                    set_play_track(g_cur_track + 1);
                }
                g_dirty |= DIRTY_BODY | DIRTY_HEADER;
            } else if (x >= 835) {
                g_playing ^= 1;
                g_dirty |= DIRTY_BODY | DIRTY_HEADER;
            } else {
                start_view_transition(0, tnow);
                g_dirty |= DIRTY_FULL;
            }
        } else if (y >= WM_YTM_LIST_Y0 && y < ytm_list_bottom_y()) {
            if (ytm_try_tap_sd_dots(x, y)) {
                g_dirty |= DIRTY_BODY;
            } else {
                int idx = ytm_hit_test_item(x, y);
                if (idx >= 0 && idx < g_ytm.item_count) {
                    start_ytm_track_clean(idx, tnow, 1);
                    g_dirty |= DIRTY_FULL;
                }
            }
        }
    } else if (g_view == 2) {
        if (y >= WM_LIST_Y0 && y < WM_NAV_Y0) {
            int idx = (int)((float)(y - WM_LIST_Y0) + g_scroll_snd_px) / WM_ROW_H;
            switch (idx) {
            case 0: {
                int k = (x - 45) / 252;
                if (k < 0) k = 0;
                if (k > 3) k = 3;
                apply_cfw_tuning(k);
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            }
            case 1:
                if (g_fir_count > 1) {
                    g_fir_idx = (g_fir_idx + 1) % g_fir_count;
                    g_fir_dirty = 1;
                    g_vol_save_at_ms = tnow + 400ULL;
                    g_dirty |= DIRTY_BODY;
                }
                break;
            case 2:
                g_dsee_hx ^= 1; if (g_dsee_hx) g_direct_src = 0;
                pthread_mutex_lock(&g_dsp_mtx); sync_dsp_flags_locked(); pthread_mutex_unlock(&g_dsp_mtx);
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 3:
                g_clear_audio ^= 1; if (g_clear_audio) g_direct_src = 0;
                pthread_mutex_lock(&g_dsp_mtx); sync_dsp_flags_locked(); pthread_mutex_unlock(&g_dsp_mtx);
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 4:
                g_dcpl_mode = (g_dcpl_mode + 1) % (WM_DCPL_COUNT + 1);
                if (g_dcpl_mode > 0) g_direct_src = 0;
                pthread_mutex_lock(&g_dsp_mtx); sync_dsp_flags_locked(); pthread_mutex_unlock(&g_dsp_mtx);
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 5:
                g_vinyl_mode = (g_vinyl_mode + 1) % (WM_VINYL_COUNT + 1);
                if (g_vinyl_mode > 0) g_direct_src = 0;
                pthread_mutex_lock(&g_dsp_mtx); sync_dsp_flags_locked(); pthread_mutex_unlock(&g_dsp_mtx);
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 6:
                g_direct_src ^= 1;
                pthread_mutex_lock(&g_dsp_mtx); sync_dsp_flags_locked(); pthread_mutex_unlock(&g_dsp_mtx);
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 7:
                g_unplug_automute ^= 1;
                g_vol_save_at_ms = tnow + 500ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 8:
                g_dyn_norm ^= 1;
                pthread_mutex_lock(&g_dsp_mtx); sync_dsp_flags_locked(); pthread_mutex_unlock(&g_dsp_mtx);
                g_vol_save_at_ms = tnow + 500ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 9:
                if (x < 189) adjust_volume_step((int)g_vol_step - 1);
                else if (x > 891) adjust_volume_step((int)g_vol_step + 1);
                else adjust_volume_step((x - 189) * current_vol_max() / 702);
                g_dirty |= DIRTY_BODY | DIRTY_HEADER;
                break;
            case 10:
                if (x < 189) { g_hph_gain -= 1; if (g_hph_gain < 0) g_hph_gain = 0; }
                else if (x > 891) { g_hph_gain += 1; if (g_hph_gain > 20) g_hph_gain = 20; }
                else { g_hph_gain = (x - 189) * 20 / 702; }
                (void)alsa_set_int("HPHL Volume", g_hph_gain);
                (void)alsa_set_int("HPHR Volume", g_hph_gain);
                g_vol_save_at_ms = tnow + 500ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 11:
                /* Cycle WCD9335 DAC Amp Mode: CLS_AB (Pure Fixed-Rail) / CLS_H_HIFI / CLS_H_LOHIFI */
                g_amp_mode = (g_amp_mode + 1) % 3;
                g_amp_dirty = 1; /* Re-initialize DAPM PA rails cleanly! */
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 12:
                /* Cycle Bauer / Jan Meier Natural Binaural Crossfeed + 250us ITD */
                g_xfeed_mode = (g_xfeed_mode + 1) % 4;
                g_master_dirty = 1;
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 13:
                /* Toggle ISO 226:2023 Dynamic Volume-Linked Equal-Loudness Contour */
                g_iso226_on ^= 1;
                g_master_dirty = 1;
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 14:
                /* Cycle DAC Hi-Res Output: 96k/24b S24_3LE -> 96k/16b -> 48k/16b Wannamaker-9 */
                g_hires_mode = (g_hires_mode + 1) % 3;
                g_amp_dirty = 1;
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY | DIRTY_HEADER;
                break;
            case 15:
                /* Cycle Neon's Original 6-Theory Phantasm Engine (with silky 42.7ms Hann crossfade!) */
                g_phantasm_mode = (g_phantasm_mode + 1) % WOS_PHANTASM_MODE_COUNT;
                g_master_dirty = 1;
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            case 16:
                /* Toggle 96 kHz Oohashi/K2 Hypersonic Ultrasonic Harmonic Synthesizer (19-42 kHz) */
                g_hypersonic_on ^= 1;
                g_master_dirty = 1;
                g_vol_save_at_ms = tnow + 400ULL;
                g_dirty |= DIRTY_BODY;
                break;
            }
        }
    } else if (g_view == 3) {
        if (y >= WM_LIST_Y0 && y < WM_NAV_Y0) {
            int idx = (int)((float)(y - WM_LIST_Y0) + g_scroll_sys_px) / WM_ROW_H;
            switch (idx) {
            case 4:
                wos_wifi_load_conf();
                start_view_transition(4, tnow);
                wos_wifi_scan_async();
                break;
            case 5:
                if (x < 189) { g_wled -= 400; if (g_wled < 300) g_wled = 300; }
                else if (x > 891) { g_wled += 400; if (g_wled > 4000) g_wled = 4000; }
                else { g_wled = 300 + (x - 189) * 3700 / 702; }
                set_wled(g_wled); g_dirty |= DIRTY_BODY;
                break;
            case 6: toggle_usb_mass_storage(); g_dirty |= DIRTY_BODY; break;
            case 8: start_view_transition(0, tnow); break;
            case 9: sync(); reboot(LINUX_REBOOT_CMD_RESTART); write_str("/proc/sysrq-trigger", "b"); break;
            }
        }
    } else if (g_view == 4) {
        /* Dedicated Smartphone-Style Async Wi-Fi Settings view */
        if (y >= WM_LIST_Y0 && y < WM_NAV_Y0) {
            int idx = (int)((float)(y - WM_LIST_Y0) + g_scroll_wifi_px) / WM_ROW_H;
            if (idx == 0) {
                wos_wifi_scan_async();
                g_dirty |= DIRTY_BODY;
            } else if (idx == 1) {
                g_kbd_target = 1;
                kbd_open("Wi-Fi SSID", g_wifi.ssid, 63, 0, KBD_MODE_QWERTY);
                g_dirty |= DIRTY_FULL;
            } else if (idx == 2) {
                g_kbd_target = 2;
                kbd_open("Wi-Fi Password", g_wifi.psk, 63, 1, KBD_MODE_QWERTY);
                g_dirty |= DIRTY_FULL;
            } else if (idx == 3) {
                wos_wifi_connect_async();
                g_dirty |= DIRTY_BODY;
            } else if (idx >= 4) {
                pthread_mutex_lock(&g_wifi_mtx);
                int ap = idx - 4;
                int ok = (ap >= 0 && ap < g_wifi.ap_count);
                char chosen[64] = {0};
                int sec = 1;
                if (ok) {
                    snprintf(chosen, sizeof(chosen), "%.63s", g_wifi.aps[ap].ssid);
                    sec = g_wifi.aps[ap].secure;
                }
                pthread_mutex_unlock(&g_wifi_mtx);
                if (ok) {
                    snprintf(g_wifi.ssid, sizeof(g_wifi.ssid), "%.63s", chosen);
                    if (sec) {
                        g_kbd_target = 2;
                        kbd_open(g_wifi.ssid, g_wifi.psk, 63, 1, KBD_MODE_QWERTY);
                        g_dirty |= DIRTY_FULL;
                    } else {
                        g_wifi.psk[0] = '\0';
                        wos_wifi_connect_async();
                        g_dirty |= DIRTY_BODY;
                    }
                }
            }
        }
    }
}

static float *current_scroll_ptr(float *out_max) {
    if (g_view == 1)      { *out_max = lib_max_scroll_px(); return &g_scroll_lib_px; }
    else if (g_view == 2) { *out_max = snd_max_scroll_px(); return &g_scroll_snd_px; }
    else if (g_view == 3) { *out_max = sys_max_scroll_px(); return &g_scroll_sys_px; }
    else if (g_view == 4) { *out_max = wifi_max_scroll_px(); return &g_scroll_wifi_px; }
    else if (g_view == 5) { *out_max = ytm_max_scroll_px(); return &g_scroll_ytm_px; }
    *out_max = 0.0f;
    return NULL;
}

int main(void) {
    enable_all_kryo_cores();
    /* Pin main Touch + 60fps UI compositor thread to dedicated 2.15 GHz BIG Kryo core (cpu2)! */
    pin_current_thread_cpu(2);
    int fb = open_fb0_retry();
    if (fb < 0) { klog("fb0 open failed!"); return 1; }

    ioctl(fb, FBIOBLANK, FB_BLANK_UNBLANK);
    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    ioctl(fb, FBIOGET_VSCREENINFO, &vinfo);
    vinfo.bits_per_pixel = 32;
    vinfo.yoffset = 0;
    vinfo.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
    ioctl(fb, FBIOPUT_VSCREENINFO, &vinfo);
    ioctl(fb, FBIOGET_VSCREENINFO, &vinfo);
    ioctl(fb, FBIOGET_FSCREENINFO, &finfo);

    g_w = vinfo.xres > 0 ? (int)vinfo.xres : 1080;
    g_h = vinfo.yres > 0 ? (int)vinfo.yres : 1920;
    g_line_len = finfo.line_length > 0 ? (int)finfo.line_length : (g_w * 4);
    g_bpp = vinfo.bits_per_pixel > 0 ? (int)vinfo.bits_per_pixel : 32;
    g_r_shift = vinfo.red.offset;
    g_g_shift = vinfo.green.offset;
    g_b_shift = vinfo.blue.offset;
    g_a_mask  = (vinfo.transp.length > 0) ? (0xFFu << vinfo.transp.offset) : 0u;

    wm_config_default(&g_dsp_cfg);

    size_t map_len = finfo.smem_len > 0 ? (size_t)finfo.smem_len : ((size_t)g_line_len * g_h);
    g_fb_hw = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (g_fb_hw == MAP_FAILED) { klog("fb0 mmap failed!"); return 2; }
    g_fb = calloc((size_t)g_h, (size_t)g_line_len);
    if (!g_fb) { klog("ram fb alloc failed!"); return 3; }
    g_fb_prev = malloc((size_t)WM_BODY_H * (size_t)g_line_len);
    g_fb_next = malloc((size_t)WM_BODY_H * (size_t)g_line_len);

    init_ttf();

    int tfd = -1;
    run_kurogane_boot_animation(fb, &vinfo, &tfd);

    /* Enable true tear-free hardware double-buffering (1080x3840 -> page 0/1 VSYNC flip!) */
    g_hw_dbl = (vinfo.yres_virtual >= (uint32_t)(g_h * 2) &&
                map_len >= (size_t)g_h * 2 * (size_t)g_line_len) ? 1 : 0;
    g_hw_page = 0;

    init_library();
    load_vol_settings();
    set_wled(g_wled);
    g_fir = (wos_fir_t *)calloc(1, sizeof(*g_fir));
    scan_autoeq_profiles();
    wos_ytm_load_conf();
    g_route = wos_select_seamless_route(detect_headphone_jack());
    g_last_auto_route = g_route;
    sync_route_volume(g_route);
    apply_cfw_tuning_ex(g_cfw_tuning, 1); /* Restore saved CFW/DSP without clobbering saved AMP_MODE/HPH_GAIN/24-bit! */
    apply_dac_all(); /* Immediately initialize & repair WCD9335 DAPM (CLSH_DSM_OUT) at startup! */
    g_cached_batt_pct = read_battery_pct();
    read_mem_mb(&g_cached_mem_tot, &g_cached_mem_avail);

    draw_full_screen();
    fb_flush_band(0, g_h);
    vinfo.yoffset = 0;
    vinfo.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
    ioctl(fb, FBIOPAN_DISPLAY, &vinfo);
    g_dirty = 0;

    pthread_t ath;
    pthread_create(&ath, NULL, audio_thread_fn, NULL);
    pthread_detach(ath);
    klog("Kurogane OS v10.0 kurogane-ui running (Silky 60fps cached compositor, async art, M4A, Wi-Fi)");
    { pthread_t ath; if (pthread_create(&ath, NULL, art_decode_thread_fn, NULL) == 0) pthread_detach(ath); }
    wos_wifi_autoconnect_if_saved();

    int kfds[8];
    int nkfds = open_hwkey_evdevs(kfds, 8);
    { pthread_t jth; if (pthread_create(&jth, NULL, jack_instant_thread_fn, NULL) == 0) pthread_detach(jth); }

    enum {
        TM_NONE = 0, TM_HEADER, TM_NAV, TM_SEEK, TM_TRANSPORT,
        TM_LIST, TM_DIAL, TM_VOL_BTN, TM_BRIGHT, TM_PAGE_SWIPE, TM_KBD, TM_LYRICS
    };
    int tm = TM_NONE;
    float lrc_drag_start_f = 0.0f;
    int lrc_dragging = 0;
    int tx = g_w / 2, ty = g_h / 2;
    int down_x = 0, down_y = 0, last_y = 0;
    int saw_abs = 0, saw_down = 0, saw_up = 0, finger_down = 0;
    uint64_t down_ms = 0, last_move_ms = 0;

    /* Scroll drag + authentic cubic flick inertia + 85ms Android/iOS tap-highlight delay */
    int list_dragging = 0;
    int sd_horiz_swipe = 0;
    int pend_list_idx = -1, pend_cfw_idx = -1;
    uint64_t pend_press_at_ms = 0;
    float scroll_start_px = 0.0f;
    float drag_vel_px_s = 0.0f;
    int flick_active = 0;
    float flick_s0 = 0.0f, flick_v0 = 0.0f;
    uint64_t flick_t0_ms = 0;
    uint64_t sb_hide_at_ms = 0;

    /* Volume dial rotary drag & +/- repeat + physical hw volume hold repeat */
    float dial_prev_ang = 0.0f;
    float dial_needle_deg = 0.0f;
    uint64_t vol_rep_next_ms = 0;
    int vol_rep_fired = 0;
    int hw_vol_hold_dir = 0;
    uint64_t hw_vol_next_ms = 0;

    /* Screen-off playback state */
    int g_screen_off = 0;

    /* Independent timers + 30fps (33ms) frame pacing */
    uint64_t last_sec_ms    = now_ms();
    uint64_t last_route_ms  = last_sec_ms;
    uint64_t last_sysinfo_ms = last_sec_ms;
    uint64_t next_frame_ms  = last_sec_ms;

    while (1) {
        if (tfd < 0) tfd = open_touch_evdev();
        g_touch_fd = tfd;

        struct pollfd pfds[10];
        int npfds = 0;
        int t_idx = -1;
        if (tfd >= 0) { t_idx = npfds; pfds[npfds].fd = tfd; pfds[npfds].events = POLLIN; npfds++; }
        for (int i = 0; i < nkfds && npfds < 10; i++) {
            pfds[npfds].fd = kfds[i];
            pfds[npfds].events = POLLIN;
            npfds++;
        }

        static int hs_click_cnt = 0;
        static uint64_t hs_click_deadline_ms = 0;
        int interactive = finger_down || list_dragging || flick_active || (hw_vol_hold_dir != 0) ||
                          (tm == TM_SEEK) || (tm == TM_DIAL) || (tm == TM_BRIGHT) || (tm == TM_VOL_BTN);
        int anim_busy = interactive || ((!g_screen_off) && (g_trans_active || sb_hide_at_ms != 0 || g_dirty != 0 || g_ytm.busy));
        int poll_ms = (hw_vol_hold_dir != 0 || interactive) ? 4 : (hs_click_cnt > 0 ? 20 : (g_screen_off ? 200 : (anim_busy ? 8 : 33)));
        int prc = (npfds > 0) ? poll(pfds, (nfds_t)npfds, poll_ms) : (usleep((useconds_t)poll_ms * 1000), 0);
        uint64_t tnow = now_ms();

        /* 1. Hardware Keys, 3.5mm Inline Remote & Instant Headset Jack EV_SW (<40ms switch!) */
        if (prc > 0) {
            for (int i = (t_idx >= 0 ? 1 : 0); i < npfds; i++) {
                if (!(pfds[i].revents & POLLIN)) continue;
                struct input_event ev;
                while (read(pfds[i].fd, &ev, sizeof(ev)) == sizeof(ev)) {
                    if (ev.type == EV_SW &&
                        (ev.code == SW_HEADPHONE_INSERT || ev.code == SW_MICROPHONE_INSERT ||
                         ev.code == SW_LINEOUT_INSERT || ev.code == SW_JACK_PHYSICAL_INSERT)) {
                        /* React INSTANTLY on SW_JACK_PHYSICAL_INSERT edge (0ms) instead of waiting for slow MBHC bits! */
                        int plugged = (ev.code == SW_JACK_PHYSICAL_INSERT) ? (ev.value ? 1 : 0) : detect_headphone_jack();
                        wos_audio_route_t desired = wos_select_seamless_route(plugged);
                        if (desired != g_last_auto_route) {
                            wos_audio_route_t prev = g_last_auto_route;
                            g_last_auto_route = desired;
                            g_route = desired;
                            sync_route_volume(desired);
                            if (prev == WOS_OUT_HEADPHONE && desired == WOS_OUT_SPEAKER && g_unplug_automute) {
                                g_muted = 1;
                            }
                            g_route_dirty = 1;
                            if (!g_playing) apply_dac_all();
                            if (!g_screen_off) g_dirty |= DIRTY_FULL;
                        }
                        continue;
                    }
                    if (ev.type != EV_KEY) continue;
                    if (pfds[i].fd == g_btn_jack_fd) {
                        FILE *bf = fopen("/tmp/btn.log", "a");
                        if (bf) { fprintf(bf, "code=%u val=%d\n", (unsigned)ev.code, ev.value); fclose(bf); }
                    }
                    if (ev.code == KEY_POWER && ev.value == 1) {
                        g_screen_off ^= 1;
                        if (g_screen_off) {
                            write_str("/sys/class/leds/wled/brightness", "0");
                            tm = TM_NONE; finger_down = 0; g_trans_active = 0; flick_active = 0;
                            g_press_header = 0; g_press_transport = 0; g_press_list_idx = -1;
                            g_press_cfw_idx = -1; g_press_nav_idx = -1; g_press_vol_btn = 0;
                            g_dial_pressed = 0; g_seek_dragging = 0;
                        } else {
                            set_wled(g_wled);
                            g_dirty |= DIRTY_FULL;
                        }
                    } else if (ev.code == KEY_MEDIA || ev.code == KEY_PLAYPAUSE || ev.code == KEY_PLAY || ev.code == KEY_PAUSE) {
                        /* 3.5mm Headset Inline Button: 1x=Play/Pause, 2x=Next, 3x=Prev (works screen-off too!) */
                        if (ev.value == 1) {
                            hs_click_cnt++;
                            hs_click_deadline_ms = tnow + 380ULL;
                        }
                    } else if (ev.code == KEY_NEXTSONG && ev.value == 1) {
                        if (g_playing_ytm && g_ytm.item_count > 0) {
                            start_ytm_track_clean(g_ytm.playing_ytm_idx + 1, tnow, 0);
                        } else {
                            set_play_track(g_cur_track + 1);
                        }
                        if (!g_screen_off) g_dirty |= DIRTY_FULL;
                    } else if (ev.code == KEY_PREVIOUSSONG && ev.value == 1) {
                        if (g_playing_ytm && g_ytm.item_count > 0) {
                            start_ytm_track_clean(g_ytm.playing_ytm_idx - 1, tnow, 0);
                        } else {
                            set_play_track(g_cur_track - 1);
                        }
                        if (!g_screen_off) g_dirty |= DIRTY_FULL;
                    } else if (ev.code == KEY_VOLUMEUP || (pfds[i].fd == g_btn_jack_fd && ev.code == BTN_4)) {
                        if (ev.value == 1 && hw_vol_hold_dir != 1) {
                            adjust_volume_step((int)g_vol_step + 1);
                            hw_vol_hold_dir = 1;
                            hw_vol_next_ms = tnow + 250ULL;
                            if (!g_screen_off) {
                                g_dirty |= DIRTY_HEADER;
                                if (g_vol_overlay_until_ms > tnow) g_dirty |= DIRTY_DIAL;
                            }
                        } else if (ev.value == 0 && hw_vol_hold_dir == 1) {
                            hw_vol_hold_dir = 0;
                        }
                    } else if (ev.code == KEY_VOLUMEDOWN || (pfds[i].fd == g_btn_jack_fd && ev.code == BTN_5)) {
                        if (ev.value == 1 && hw_vol_hold_dir != -1) {
                            adjust_volume_step((int)g_vol_step - 1);
                            hw_vol_hold_dir = -1;
                            hw_vol_next_ms = tnow + 250ULL;
                            if (!g_screen_off) {
                                g_dirty |= DIRTY_HEADER;
                                if (g_vol_overlay_until_ms > tnow) g_dirty |= DIRTY_DIAL;
                            }
                        } else if (ev.value == 0 && hw_vol_hold_dir == -1) {
                            hw_vol_hold_dir = 0;
                        }
                    }
                }
            }
        }
        /* Resolve 3.5mm headset multi-click (1x=Play/Pause, 2x=Next, 3x=Prev) */
        if (hs_click_cnt > 0 && tnow >= hs_click_deadline_ms) {
            int cc = hs_click_cnt;
            hs_click_cnt = 0;
            if (cc == 1) {
                g_playing ^= 1;
                if (!g_screen_off) g_dirty |= DIRTY_BODY | DIRTY_HEADER;
            } else if (cc == 2) {
                if (g_playing_ytm && g_ytm.item_count > 0) {
                    start_ytm_track_clean(g_ytm.playing_ytm_idx + 1, tnow, 0);
                } else {
                    set_play_track(g_cur_track + 1);
                }
                if (!g_screen_off) g_dirty |= DIRTY_FULL;
            } else {
                if (g_playing_ytm && g_ytm.item_count > 0) {
                    start_ytm_track_clean(g_ytm.playing_ytm_idx - 1, tnow, 0);
                } else {
                    set_play_track(g_cur_track - 1);
                }
                if (!g_screen_off) g_dirty |= DIRTY_FULL;
            }
        }
        /* Continuous uninterrupted physical Volume Up/Down hold-repeat (250ms initial -> smooth 55ms steady!) */
        if (hw_vol_hold_dir != 0 && tnow >= hw_vol_next_ms) {
            while (tnow >= hw_vol_next_ms) {
                adjust_volume_step((int)g_vol_step + hw_vol_hold_dir);
                hw_vol_next_ms += 55ULL;
            }
            if (!g_screen_off) {
                g_dirty |= DIRTY_HEADER;
                if (g_vol_overlay_until_ms > tnow) g_dirty |= DIRTY_DIAL;
            }
        }

        /* 2. Touch Input Coalescing (ignored completely while screen is off!) */
        if (prc > 0 && t_idx >= 0 && (pfds[t_idx].revents & POLLIN)) {
            struct input_event ev;
            while (read(tfd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (g_screen_off) continue;
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X) { tx = ev.value; saw_abs = 1; }
                    else if (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y) { ty = ev.value; saw_abs = 1; }
                    else if (ev.code == ABS_MT_TRACKING_ID) {
                        if (ev.value >= 0) saw_down = 1;
                        else               saw_up = 1;
                    }
                } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
                    if (ev.value == 1) saw_down = 1;
                    else if (ev.value == 0) saw_up = 1;
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    tnow = now_ms();
                    if (saw_abs) g_touch_frames++;
                    /* Sony 602SO Clearpad uses Linux MT Protocol Type A (clearpad_core.c:4109):
                     * finger release emits an empty SYN_MT_REPORT + SYN_REPORT with zero ABS events! */
                    if (finger_down && !saw_abs && !saw_down) saw_up = 1;

                    /* Touch DOWN */
                    if (!finger_down && (saw_down || saw_abs) && !saw_up) {
                        finger_down = 1;
                        down_x = tx; down_y = ty; last_y = ty;
                        down_ms = tnow; last_move_ms = tnow;
                        flick_active = 0; /* Any touch immediately halts scroll inertia */
                        list_dragging = 0;
                        sd_horiz_swipe = 0;
                        drag_vel_px_s = 0.0f;

                        if (g_kbd.active) {
                            /* Top Pill Search Bar: Back Arrow (x<120) closes keyboard, (X) (x>=930) clears text */
                            if (g_kbd_target == 3 && ty >= WM_YTM_SEARCH_Y0 && ty <= WM_YTM_SEARCH_Y1 && tx < 120) {
                                g_kbd.active = 0; g_kbd_target = 0;
                                g_dirty |= DIRTY_FULL;
                                tm = TM_NONE;
                            } else if (g_kbd_target == 3 && ty >= WM_YTM_SEARCH_Y0 && ty <= WM_YTM_SEARCH_Y1 && tx >= 930) {
                                g_kbd.buf[0] = '\0'; g_kbd.len = 0; g_kbd.last_kana_key = -1;
                                wos_ytm_suggest_async("");
                                g_dirty |= DIRTY_FULL;
                                tm = TM_NONE;
                            } else if (g_kbd_target == 3 && ty < KBD_SUG_Y0 && (ty < WM_YTM_SEARCH_Y0 || ty > WM_YTM_SEARCH_Y1)) {
                                g_kbd.active = 0; g_kbd_target = 0;
                                g_dirty |= DIRTY_FULL;
                                tm = TM_NONE;
                            } else {
                                tm = TM_KBD;
                                if (kbd_on_down(tx, ty)) g_dirty |= DIRTY_FULL;
                            }
                        } else if (ty >= WM_NAV_Y0) {
                            tm = TM_NAV;
                            g_press_nav_idx = tx / 216;
                            if (g_press_nav_idx > 4) g_press_nav_idx = 4;
                            g_dirty |= DIRTY_NAV;
                        } else if (g_vol_overlay_until_ms > tnow) {
                            if (tx < 20 || tx > 1060 || ty < WM_VOL_Y0 || (tx >= 910 && ty <= WM_VOL_Y0 + 144)) {
                                tm = TM_VOL_BTN;
                                g_press_vol_btn = (tx >= 910 && ty <= WM_VOL_Y0 + 144) ? 2 : 0;
                                g_dirty |= DIRTY_FULL;
                            } else if (ty >= WM_BRIGHT_Y0) {
                                tm = TM_BRIGHT;
                                g_vol_overlay_until_ms = tnow + 4500ULL;
                                if (tx < 175) {
                                    g_press_bright_btn = -1;
                                    g_dirty |= DIRTY_FULL;
                                } else if (tx > 905) {
                                    g_press_bright_btn = 1;
                                    g_dirty |= DIRTY_FULL;
                                } else {
                                    g_bright_dragging = 1;
                                    int nw = 300 + (tx - 190) * 3700 / 700;
                                    if (nw < 300) nw = 300;
                                    if (nw > 4000) nw = 4000;
                                    g_wled = nw;
                                    set_wled(g_wled);
                                    g_dirty |= DIRTY_FULL;
                                }
                            } else if (ty >= WM_VOL_BTN_Y - 85 && ty < WM_BRIGHT_Y0) {
                                tm = TM_VOL_BTN;
                                g_press_vol_btn = (tx < 360) ? -1 : (tx > 720 ? 1 : 0);
                                vol_rep_next_ms = tnow + 500ULL;
                                vol_rep_fired = 0;
                                g_vol_overlay_until_ms = tnow + 4000ULL;
                                g_dirty |= DIRTY_FULL;
                            } else {
                                float ddx = (float)(tx - WM_DIAL_CX), ddy = (float)(ty - WM_DIAL_CY);
                                float dist = sqrtf(ddx * ddx + ddy * ddy);
                                if (dist > 0.0f && dist <= 420.0f) {
                                    tm = TM_DIAL;
                                    g_dial_pressed = 1;
                                    dial_prev_ang = atan2f(ddx, -ddy) * (180.0f / 3.14159265f);
                                    dial_needle_deg = -150.0f + 2.5f * (float)g_vol_step;
                                    g_dirty |= DIRTY_DIAL;
                                } else {
                                    tm = TM_NONE;
                                }
                            }
                        } else if (ty < WM_HDR_Y1) {
                            tm = TM_HEADER;
                            g_press_header = 1;
                            g_dirty |= DIRTY_HEADER;
                        } else if (g_view == 0) {
                            if (ty >= WM_SEEK_Y0 && ty <= WM_SEEK_Y1 + 24) {
                                tm = TM_SEEK;
                                int sx = tx < 90 ? 90 : (tx > 990 ? 990 : tx);
                                g_seek_preview_sec = (int)((int64_t)(sx - 90) * g_duration_sec / 900);
                            } else if (ty >= WM_TRANS_Y0 && ty < WM_NAV_Y0) {
                                tm = TM_TRANSPORT;
                                if (tx < 146) g_press_transport = 1;
                                else if (tx < 394) g_press_transport = 2;
                                else if (tx >= 416 && tx < 664) g_press_transport = 3;
                                else if (tx >= 686 && tx < 934) g_press_transport = 4;
                                else if (tx >= 934) g_press_transport = 5;
                                g_dirty |= DIRTY_BODY;
                            } else if (g_lyrics.visible && ty >= 220 && ty <= 1130 && tx >= 80 && tx <= 1000) {
                                tm = TM_LYRICS;
                                lrc_drag_start_f = g_lrc_scroll_f;
                                lrc_dragging = 0;
                            } else {
                                tm = TM_PAGE_SWIPE;
                            }
                        } else {
                            tm = TM_LIST;
                            float max_s = 0.0f;
                            float *sp = current_scroll_ptr(&max_s);
                            scroll_start_px = sp ? *sp : 0.0f;
                            /* Defer list-row highlight by 85ms so scrolling NEVER flashes a highlight
                             * (and never invalidates g_lib_surf at scroll start!) */
                            pend_list_idx = -1; pend_cfw_idx = -1;
                            pend_press_at_ms = tnow + 180ULL;
                            if (g_view == 1 && ty >= WM_LIST_Y0 && ty < WM_NAV_Y0 - 5) {
                                pend_list_idx = (int)((float)(ty - WM_LIST_Y0) + g_scroll_lib_px) / WM_ROW_H;
                            } else if (g_view == 5 && !g_ytm.qr_active && ty >= WM_YTM_LIST_Y0 && ty < ytm_list_bottom_y()) {
                                pend_list_idx = ytm_hit_test_item(tx, ty);
                            } else if (g_view == 2 && ty >= WM_LIST_Y0 && ty < WM_NAV_Y0) {
                                int ridx = (int)((float)(ty - WM_LIST_Y0) + g_scroll_snd_px) / WM_ROW_H;
                                if (ridx == 0) {
                                    int k = (tx - 45) / 252;
                                    if (k >= 0 && k <= 3) pend_cfw_idx = k;
                                } else {
                                    pend_list_idx = ridx;
                                }
                            } else if ((g_view == 3 || g_view == 4) && ty >= WM_LIST_Y0 && ty < WM_NAV_Y0) {
                                float sc = (g_view == 4) ? g_scroll_wifi_px : g_scroll_sys_px;
                                pend_list_idx = (int)((float)(ty - WM_LIST_Y0) + sc) / WM_ROW_H;
                            }
                        }
                    } else if (finger_down && saw_abs && !saw_up) {
                        /* Touch MOVE */
                        int dx_tot = tx - down_x, dy_tot = ty - down_y;
                        if (tm == TM_KBD) {
                            if (kbd_on_move(dx_tot, dy_tot)) g_dirty |= DIRTY_FULL;
                        } else if (tm == TM_LYRICS) {
                            if (lrc_dragging || abs(dy_tot) > 14) {
                                lrc_dragging = 1;
                                g_lrc_manual_until_ms = tnow + 4000ULL;
                                float nf = lrc_drag_start_f - (float)dy_tot / 134.0f;
                                int lc = g_lyrics.line_count;
                                if (nf < 0.0f) nf = 0.0f;
                                if (lc > 0 && nf > (float)(lc - 1)) nf = (float)(lc - 1);
                                g_lrc_scroll_f = nf;
                                g_dirty |= DIRTY_BODY;
                            }
                        } else if (tm == TM_BRIGHT) {
                            if (g_bright_dragging || abs(dx_tot) > 12) {
                                g_bright_dragging = 1;
                                g_press_bright_btn = 0;
                                int nw = 300 + (tx - 190) * 3700 / 700;
                                if (nw < 300) nw = 300;
                                if (nw > 4000) nw = 4000;
                                if (nw != g_wled) {
                                    g_wled = nw;
                                    set_wled(g_wled);
                                    g_dirty |= DIRTY_FULL;
                                }
                            }
                            g_vol_overlay_until_ms = tnow + 4500ULL;
                        } else if (tm == TM_SEEK) {
                            if (!g_seek_dragging && (abs(dx_tot) > 10 || (tnow - down_ms) >= 50)) {
                                g_seek_dragging = 1;
                            }
                            if (g_seek_dragging) {
                                int sx = tx < 90 ? 90 : (tx > 990 ? 990 : tx);
                                int psec = (int)((int64_t)(sx - 90) * g_duration_sec / 900);
                                if (psec < 0) psec = 0;
                                if (psec > g_duration_sec) psec = g_duration_sec;
                                if (psec != g_seek_preview_sec) {
                                    g_seek_preview_sec = psec;
                                    g_dirty |= DIRTY_SEEK;
                                } else {
                                    g_dirty |= DIRTY_SEEK;
                                }
                            }
                        } else if (tm == TM_DIAL) {
                            /* Authentic Kurogane rotary delta tracking (Astra Section 5.2) */
                            float ddx = (float)(tx - WM_DIAL_CX), ddy = (float)(ty - WM_DIAL_CY);
                            float dist = sqrtf(ddx * ddx + ddy * ddy);
                            if (dist > 90.0f && dist <= 460.0f) {
                                float ang = atan2f(ddx, -ddy) * (180.0f / 3.14159265f);
                                float diff = ang - dial_prev_ang;
                                if (fabsf(diff) > 65.0f) {
                                    dial_prev_ang = ang; /* Ignore >65 deg discontinuity */
                                } else {
                                    if (diff > 15.0f) diff = 15.0f;
                                    if (diff < -15.0f) diff = -15.0f;
                                    dial_prev_ang += diff;
                                    dial_needle_deg += diff;
                                    float max_deg = -150.0f + 2.5f * (float)current_vol_max();
                                    if (dial_needle_deg < -150.0f) dial_needle_deg = -150.0f;
                                    if (dial_needle_deg > max_deg) dial_needle_deg = max_deg;
                                    int nv = (int)((dial_needle_deg + 150.0f) / 2.5f + 0.5f);
                                    if (nv != (int)g_vol_step || g_muted) {
                                        adjust_volume_step(nv);
                                        g_dirty |= DIRTY_DIAL | DIRTY_HEADER;
                                    }
                                }
                            }
                            g_vol_overlay_until_ms = tnow + 4000ULL;
                        } else if (tm == TM_TRANSPORT) {
                            if (abs(dx_tot) > 24 || abs(dy_tot) > 24) {
                                if (g_press_transport != 0) {
                                    g_press_transport = 0;
                                    g_dirty |= DIRTY_BODY;
                                }
                                tm = TM_NONE;
                            }
                        } else if (tm == TM_LIST) {
                            /* Horizontal swipe on 3x3 SpeedDial Quick Picks switches pages (● ○ ○)! */
                            if (g_view == 5 && !g_ytm.qr_active && !list_dragging && !sd_horiz_swipe &&
                                ytm_is_in_speeddial(down_y) && abs(dx_tot) > 22 && abs(dx_tot) > abs(dy_tot)) {
                                sd_horiz_swipe = 1;
                                pend_list_idx = -1;
                                if (g_press_list_idx != -1) { g_press_list_idx = -1; g_dirty |= DIRTY_BODY; }
                            }
                            if (!sd_horiz_swipe && !list_dragging && (abs(dy_tot) > 8 || abs(dx_tot) > 8)) {
                                pend_list_idx = -1;
                                pend_cfw_idx = -1;
                                if (g_press_list_idx != -1 || g_press_cfw_idx != -1) {
                                    g_press_list_idx = -1;
                                    g_press_cfw_idx = -1;
                                    g_dirty |= DIRTY_BODY;
                                }
                                if (abs(dy_tot) > 8) list_dragging = 1;
                            }
                            if (!sd_horiz_swipe && list_dragging) {
                                float max_s = 0.0f;
                                float *sp = current_scroll_ptr(&max_s);
                                if (sp && max_s > 0.0f) {
                                    float ns = scroll_start_px - (float)(ty - down_y);
                                    if (ns < 0.0f) ns = 0.0f;
                                    if (ns > max_s) ns = max_s;
                                    uint64_t dt = (tnow > last_move_ms) ? (tnow - last_move_ms) : 16ULL;
                                    float inst_v = -(float)(ty - last_y) * 1000.0f / (float)dt;
                                    drag_vel_px_s = drag_vel_px_s * 0.45f + inst_v * 0.55f;
                                    *sp = ns;
                                    g_scroll_bar_alpha = 1.0f;
                                    sb_hide_at_ms = tnow + 1000ULL;
                                    g_dirty |= DIRTY_BODY;
                                }
                            }
                        }
                        last_y = ty;
                        last_move_ms = tnow;
                    }

                    /* Touch UP */
                    if (saw_up && finger_down) {
                        if (tm == TM_KBD) {
                            (void)kbd_on_up(tx, ty);
                            if (g_kbd.done_ok == 1) {
                                if (g_kbd_target == 1) {
                                    snprintf(g_wifi.ssid, sizeof(g_wifi.ssid), "%.63s", g_kbd.buf);
                                } else if (g_kbd_target == 2) {
                                    snprintf(g_wifi.psk, sizeof(g_wifi.psk), "%.63s", g_kbd.buf);
                                    wos_wifi_connect_async();
                                } else if (g_kbd_target == 3) {
                                    wos_ytm_search_async(g_kbd.buf);
                                }
                                g_kbd.done_ok = 0;
                                g_kbd_target = 0;
                            } else if (g_kbd.done_ok == -1) {
                                g_kbd.done_ok = 0;
                                g_kbd_target = 0;
                            }
                            g_dirty |= DIRTY_FULL;
                        } else if (tm == TM_BRIGHT) {
                            int bb = g_press_bright_btn;
                            g_press_bright_btn = 0;
                            g_bright_dragging = 0;
                            if (bb == -1) {
                                g_wled -= 250; if (g_wled < 300) g_wled = 300;
                                set_wled(g_wled);
                            } else if (bb == 1) {
                                g_wled += 250; if (g_wled > 4000) g_wled = 4000;
                                set_wled(g_wled);
                            }
                            g_vol_overlay_until_ms = tnow + 4000ULL;
                            g_dirty |= DIRTY_FULL;
                        } else if (tm == TM_NAV) {
                            int nav = g_press_nav_idx;
                            g_press_nav_idx = -1;
                            g_vol_overlay_until_ms = 0;
                            if (g_ytm.qr_active) wos_ytm_cancel_qr_login();
                            if (ty >= WM_NAV_Y0 - 20 && nav >= 0) {
                                /* 0=Now Playing, 1=Search/YT Music (g_view=5), 2=Local Files (g_view=1), 3=Sound (2), 4=Settings (3) */
                                int target = (nav == 0) ? 0 :
                                             (nav == 1) ? 5 :
                                             (nav == 2) ? 1 :
                                             (nav == 3) ? 2 : 3;
                                start_view_transition(target, tnow);
                                if (target == 5) {
                                    wos_ytm_load_conf();
                                    if (g_ytm.item_count == 0 && !g_ytm.busy) {
                                        wos_ytm_load_tab_async(0); /* Auto-load YouTube Music Home! */
                                    }
                                }
                            }
                            g_dirty |= DIRTY_NAV | DIRTY_BODY;
                        } else if (tm == TM_HEADER) {
                            g_press_header = 0;
                            if (ty < WM_HDR_Y1 + 20) {
                                g_vol_overlay_until_ms = tnow + 4000ULL;
                                g_dirty |= DIRTY_FULL;
                            } else {
                                g_dirty |= DIRTY_HEADER;
                            }
                        } else if (tm == TM_VOL_BTN) {
                            int vb = g_press_vol_btn;
                            g_press_vol_btn = 0;
                            if (vb == 2 || (tx < 20 || tx > 1060 || ty < WM_VOL_Y0)) {
                                g_vol_overlay_until_ms = 0;
                                g_dirty |= DIRTY_FULL;
                            } else if ((vb == -1 || vb == 1) && !vol_rep_fired) {
                                adjust_volume_step((int)g_vol_step + vb);
                                g_vol_overlay_until_ms = tnow + 4000ULL;
                                g_dirty |= DIRTY_FULL;
                            } else {
                                g_dirty |= DIRTY_FULL;
                            }
                        } else if (tm == TM_DIAL) {
                            g_dial_pressed = 0;
                            g_vol_overlay_until_ms = tnow + 3500ULL;
                            g_dirty |= DIRTY_DIAL;
                        } else if (tm == TM_SEEK) {
                            int sx = tx < 90 ? 90 : (tx > 990 ? 990 : tx);
                            int psec = (int)((int64_t)(sx - 90) * g_duration_sec / 900);
                            if (psec < 0) psec = 0;
                            if (psec > g_duration_sec) psec = g_duration_sec;
                            g_progress_sec = psec;
                            g_seek_req_sec = psec;
                            g_seek_dragging = 0;
                            g_dirty |= DIRTY_SEEK;
                        } else if (tm == TM_TRANSPORT) {
                            int btn = g_press_transport;
                            g_press_transport = 0;
                            if (btn == 1)      { g_shuffle ^= 1; g_dirty |= DIRTY_BODY; }
                            else if (btn == 2) {
                                if (g_playing_ytm && g_ytm.item_count > 0) {
                                    start_ytm_track_clean(g_ytm.playing_ytm_idx - 1, tnow, 0);
                                } else {
                                    set_play_track(g_cur_track - 1);
                                }
                                g_dirty |= DIRTY_FULL;
                            }
                            else if (btn == 3) { g_playing ^= 1; g_dirty |= DIRTY_BODY | DIRTY_HEADER; }
                            else if (btn == 4) {
                                if (g_playing_ytm && g_ytm.item_count > 0) {
                                    start_ytm_track_clean(g_ytm.playing_ytm_idx + 1, tnow, 0);
                                } else {
                                    set_play_track(g_cur_track + 1);
                                }
                                g_dirty |= DIRTY_FULL;
                            }
                            else if (btn == 5) { g_repeat ^= 1; g_dirty |= DIRTY_BODY; }
                        } else if (tm == TM_LYRICS) {
                            if (!lrc_dragging) {
                                /* Top-right Close ("✕ 閉じる") button (x >= 780, y <= 320) closes lyrics view */
                                if (tx >= 780 && ty >= 220 && ty <= 320) {
                                    g_lyrics.visible = 0;
                                    g_lrc_manual_until_ms = 0;
                                    g_dirty |= DIRTY_BODY;
                                } else if (ty > 310 && ty < 1126 && g_lyrics.line_count > 0) {
                                    /* Tap on ANY lyric line -> Seek song directly to that lyric's timestamp! */
                                    int center_y = 226 + 476;
                                    float rel = ((float)ty - (float)center_y) / 134.0f;
                                    int tapped_idx = (int)floorf(g_lrc_scroll_f + rel + 0.5f);
                                    pthread_mutex_lock(&g_lyrics_mtx);
                                    if (tapped_idx >= 0 && tapped_idx < g_lyrics.line_count) {
                                        int target_sec = -1;
                                        if (g_lyrics.synced && g_lyrics.lines[tapped_idx].time_ms >= 0) {
                                            target_sec = g_lyrics.lines[tapped_idx].time_ms / 1000;
                                        } else if (g_duration_sec > 0) {
                                            target_sec = (tapped_idx * g_duration_sec) / g_lyrics.line_count;
                                        }
                                        if (target_sec >= 0) {
                                            if (target_sec >= g_duration_sec) target_sec = g_duration_sec - 1;
                                            g_progress_sec = target_sec;
                                            g_audio_pos_ms = target_sec * 1000;
                                            g_seek_req_sec = target_sec;
                                            g_lrc_scroll_f = (float)tapped_idx;
                                            g_lrc_manual_until_ms = 0;
                                            g_playing = 1;
                                        }
                                    }
                                    pthread_mutex_unlock(&g_lyrics_mtx);
                                    g_dirty |= DIRTY_BODY | DIRTY_SEEK;
                                }
                            } else {
                                g_lrc_manual_until_ms = tnow + 4000ULL;
                            }
                            lrc_dragging = 0;
                        } else if (tm == TM_PAGE_SWIPE) {
                            int dy_tot = ty - down_y;
                            int dx_tot = tx - down_x;
                            if (dy_tot > 180)       start_view_transition(1, tnow); /* Swipe down -> Local Files */
                            else if (dy_tot < -180) start_view_transition(2, tnow); /* Swipe up -> Sound Settings */
                            else if (abs(dy_tot) < 40 && abs(dx_tot) < 40 && down_y >= 220 && down_y <= 1130) {
                                /* Tap on Artwork -> Toggle Synced Lyrics View (only when lyrics exist or returning to jacket) */
                                if (g_lyrics.visible || g_lyrics.line_count > 0) {
                                    g_lyrics.visible ^= 1;
                                    g_dirty |= DIRTY_BODY;
                                }
                            }
                        } else if (tm == TM_LIST) {
                            pend_list_idx = -1;
                            pend_cfw_idx = -1;
                            g_press_list_idx = -1;
                            g_press_cfw_idx = -1;
                            if (sd_horiz_swipe) {
                                sd_horiz_swipe = 0;
                                int dx_tot = tx - down_x;
                                int pages = ytm_sd_page_count();
                                if (pages > 1) {
                                    if (dx_tot < -50) {
                                        g_ytm_sd_page = (g_ytm_sd_page + 1) % pages;
                                        g_dirty |= DIRTY_BODY;
                                    } else if (dx_tot > 50) {
                                        g_ytm_sd_page = (g_ytm_sd_page - 1 + pages) % pages;
                                        g_dirty |= DIRTY_BODY;
                                    }
                                }
                            } else if (list_dragging) {
                                /* Authentic Kurogane cubic flick inertia (T=2.5s, cap 5000*2.4 px/s) */
                                float max_s = 0.0f;
                                float *sp = current_scroll_ptr(&max_s);
                                if (sp && max_s > 0.0f && fabsf(drag_vel_px_s) > 180.0f) {
                                    float v = drag_vel_px_s;
                                    if (v >  12000.0f) v =  12000.0f;
                                    if (v < -12000.0f) v = -12000.0f;
                                    flick_active = 1;
                                    flick_s0 = *sp;
                                    flick_v0 = v;
                                    flick_t0_ms = tnow;
                                }
                                g_dirty |= DIRTY_BODY;
                            } else {
                                /* Clear list row highlight on screen IMMEDIATELY before any slow art/file action! */
                                draw_active_body();
                                fb_flush_band(WM_HDR_Y1, WM_NAV_Y0);
                                vinfo.yoffset = 0; vinfo.activate = FB_ACTIVATE_NOW;
                                ioctl(fb, FBIOPAN_DISPLAY, &vinfo);
                                execute_list_tap(down_x, down_y, tnow);
                            }
                        }
                        finger_down = 0;
                        tm = TM_NONE;
                        list_dragging = 0;
                        next_frame_ms = tnow; /* Instant release feedback (zero 33ms wait!) */
                    }
                    saw_abs = 0; saw_down = 0; saw_up = 0;
                }
            }
        }

        /* 3. Hold timers (85ms list tap-highlight, 50ms ScrubBar & 500ms/100ms Volume +/- repeat) */
        if (!g_screen_off && finger_down) {
            if (!list_dragging && tm == TM_LIST && (pend_list_idx >= 0 || pend_cfw_idx >= 0) && tnow >= pend_press_at_ms) {
                g_press_list_idx = pend_list_idx;
                g_press_cfw_idx  = pend_cfw_idx;
                pend_list_idx = -1; pend_cfw_idx = -1;
                g_dirty |= DIRTY_BODY;
            }
            if (tm == TM_SEEK && !g_seek_dragging && (tnow - down_ms) >= 50ULL) {
                g_seek_dragging = 1;
                g_dirty |= DIRTY_SEEK;
            }
            if (tm == TM_VOL_BTN && (g_press_vol_btn == -1 || g_press_vol_btn == 1) && tnow >= vol_rep_next_ms) {
                while (tnow >= vol_rep_next_ms) {
                    adjust_volume_step((int)g_vol_step + g_press_vol_btn);
                    vol_rep_next_ms += 55ULL;
                }
                vol_rep_fired = 1;
                g_vol_overlay_until_ms = tnow + 4000ULL;
                g_dirty |= DIRTY_DIAL | DIRTY_HEADER;
            }
        }

        /* 4. Auto-dismiss Volume Popup (paused while finger holds dial, +/-, or brightness slider) */
        if (g_vol_overlay_until_ms != 0 && tnow >= g_vol_overlay_until_ms && tm != TM_DIAL && tm != TM_VOL_BTN && tm != TM_BRIGHT) {
            g_vol_overlay_until_ms = 0;
            g_dial_pressed = 0;
            g_press_vol_btn = 0;
            g_bright_dragging = 0;
            g_press_bright_btn = 0;
            if (!g_screen_off) g_dirty |= DIRTY_FULL;
        }

        /* 4.5 Immediate EOF track advance (<33ms latency, ZERO double-skip while YTM next track caches!) */
        if (g_playing && g_track_eof && !(g_playing_ytm && g_ytm.busy)) {
            g_track_eof = 0;
            if (g_playing_ytm && g_ytm.item_count > 0) {
                start_ytm_track_clean(g_ytm.playing_ytm_idx + 1, tnow, 0);
            } else {
                set_play_track(g_cur_track + 1);
            }
            if (!g_screen_off && (g_view == 0 || g_view == 5)) g_dirty |= DIRTY_FULL;
        }
        /* 4.6 YouTube Music Silent Background Prefetch, List/Thumbs Ready & Popup Animation */
        {
            static int seen_ytm_list_gen = 0;
            static int seen_ytm_thumb_gen = 0;
            static int seen_ytm_sug_gen = 0;
            static int seen_ytm_stream_gen = 0;
            static int seen_ytm_art_gen = 0;
            static int seen_ytm_qr_gen = 0;
            static int seen_lyrics_gen = 0;
            static int ytm_prefetched = 0;
            static char last_kbd_sug_q[128] = "";

            if (g_lyrics.gen != seen_lyrics_gen) {
                seen_lyrics_gen = g_lyrics.gen;
                if (!g_screen_off && g_view == 0) g_dirty |= DIRTY_BODY;
            }

            /* Live predictive conversion / search suggestions whenever search keyboard text changes */
            if (g_kbd.active && g_kbd_target == 3) {
                if (strcmp(last_kbd_sug_q, g_kbd.buf) != 0) {
                    snprintf(last_kbd_sug_q, sizeof(last_kbd_sug_q), "%.127s", g_kbd.buf);
                    wos_ytm_suggest_async(g_kbd.buf);
                }
            } else if (last_kbd_sug_q[0]) {
                last_kbd_sug_q[0] = '\0';
            }
            if (g_ytm.sug_gen != seen_ytm_sug_gen) {
                seen_ytm_sug_gen = g_ytm.sug_gen;
                if (!g_screen_off && g_kbd.active && g_kbd_target == 3) g_dirty |= DIRTY_FULL;
            }

            /* As soon as Wi-Fi is connected, silently prefetch YT Music Home + thumbnails in background! */
            if (!ytm_prefetched && g_wifi.connected && g_ytm.item_count == 0 && !g_ytm.busy) {
                ytm_prefetched = 1;
                wos_ytm_prefetch_home_silent();
            }
            if (g_ytm.list_gen != seen_ytm_list_gen) {
                seen_ytm_list_gen = g_ytm.list_gen;
                if (!g_screen_off && g_view == 5) g_dirty |= DIRTY_BODY;
            }
            if (g_ytm.thumb_gen != seen_ytm_thumb_gen) {
                seen_ytm_thumb_gen = g_ytm.thumb_gen;
                if (!g_screen_off && g_view == 5) g_dirty |= DIRTY_BODY;
            }
            if (g_ytm.qr_gen != seen_ytm_qr_gen) {
                seen_ytm_qr_gen = g_ytm.qr_gen;
                if (!g_screen_off) g_dirty |= DIRTY_BODY;
            }
            if (g_ytm.stream_ready_gen != seen_ytm_stream_gen) {
                seen_ytm_stream_gen = g_ytm.stream_ready_gen;
                /* Keep already-loaded cached thumbnail crisp (zero flash!) and start audio IMMEDIATELY! */
                g_playing_ytm = 1;
                g_duration_sec = g_ytm.stream_duration_sec > 0 ? g_ytm.stream_duration_sec : 240;
                g_progress_sec = 0;
                g_audio_frames_played = 0;
                g_audio_pos_ms = 0;
                g_track_eof = 0;
                char ytm_local[128] = "";
                pthread_mutex_lock(&g_ytm_mtx);
                snprintf(ytm_local, sizeof(ytm_local), "%s", g_ytm.stream_local_file);
                pthread_mutex_unlock(&g_ytm_mtx);
                pthread_mutex_lock(&g_track_mtx);
                if (ytm_local[0]) snprintf(g_play_path, sizeof(g_play_path), "%s", ytm_local);
                else              snprintf(g_play_path, sizeof(g_play_path), "ytm://stream");
                pthread_mutex_unlock(&g_track_mtx);
                g_playing = 1;
                g_audio_req_restart = 1;
                if (!g_screen_off) g_dirty |= DIRTY_FULL;
            }
            if (g_ytm_art_ready_gen != seen_ytm_art_gen) {
                seen_ytm_art_gen = g_ytm_art_ready_gen;
                if (g_playing_ytm && g_ytm.stream_has_art) {
                    int w = 0, h = 0, ch = 0;
                    unsigned char *rgb = stbi_load("/tmp/ytm_art.jpg", &w, &h, &ch, 3);
                    if (rgb && w > 0 && h > 0) {
                        pthread_mutex_lock(&g_art_mtx);
                        if (g_art_rgb) stbi_image_free(g_art_rgb);
                        g_art_rgb = rgb; g_art_w = w; g_art_h = h;
                        g_art_cache_valid = 0;
                        pthread_mutex_unlock(&g_art_mtx);
                        if (!g_screen_off && g_view == 0) g_dirty |= DIRTY_BODY;
                    }
                }
            }
            if (((g_ytm.busy && !g_ytm.silent_busy) || g_ytm.qr_active) && (g_view == 0 || g_view == 5) && !g_screen_off) {
                static uint64_t last_ytm_anim_ms = 0;
                if (tnow - last_ytm_anim_ms >= 350ULL) {
                    last_ytm_anim_ms = tnow;
                    g_dirty |= DIRTY_BODY;
                }
            }
            /* Smooth 20fps marquee scroll & live synced lyrics smooth vertical scroll */
            if ((g_np_marquee_active || (g_lyrics.visible && g_lyrics.line_count > 0)) &&
                g_view == 0 && !g_screen_off && g_vol_overlay_until_ms == 0 && !g_kbd.active) {
                static uint64_t last_mq_ms = 0;
                if (tnow - last_mq_ms >= 50ULL) {
                    last_mq_ms = tnow;
                    g_dirty |= DIRTY_BODY;
                }
            }
        }
        if (g_wifi_dirty) {
            g_wifi_dirty = 0;
            if (!g_screen_off) {
                g_dirty |= DIRTY_HEADER;
                if (g_view == 3 || g_view == 4) g_dirty |= DIRTY_BODY;
            }
        }
        /* Animate scanning/connecting modal popup dots smoothly at ~3 Hz while busy */
        if (g_wifi_busy && g_view == 4 && !g_screen_off && !g_trans_active) {
            static uint64_t last_wifi_anim_ms = 0;
            if (tnow - last_wifi_anim_ms >= 330ULL) {
                last_wifi_anim_ms = tnow;
                g_dirty |= DIRTY_BODY;
            }
        }

        if (g_art_ready_dirty) {
            g_art_ready_dirty = 0;
            if (!g_screen_off && g_view == 0) g_dirty |= DIRTY_BODY | DIRTY_HEADER;
        }
        if (!finger_down && !list_dragging && !flick_active && hw_vol_hold_dir == 0 && g_vol_save_at_ms != 0 && tnow >= g_vol_save_at_ms) {
            g_vol_save_at_ms = 0;
            save_vol_settings();
        }
        if (g_jack_ui_dirty) {
            g_jack_ui_dirty = 0;
            if (!g_screen_off) g_dirty |= DIRTY_FULL;
        }
        /* 5. Independent 200ms Fallback Headphone Jack Check + PC UMS Eject (dedicated jack thread fires at <3ms!) */
        if (!finger_down && !list_dragging && !flick_active && hw_vol_hold_dir == 0 && tnow - last_route_ms >= 200ULL) {
            last_route_ms = tnow;
            if (poll_pc_ums_events() && !g_screen_off) g_dirty |= DIRTY_BODY | DIRTY_HEADER;
            wos_audio_route_t desired = wos_select_seamless_route(detect_headphone_jack());
            if (desired != g_last_auto_route) {
                wos_audio_route_t prev = g_last_auto_route;
                g_last_auto_route = desired;
                g_route = desired;
                sync_route_volume(desired);
                if (prev == WOS_OUT_HEADPHONE && desired == WOS_OUT_SPEAKER && g_unplug_automute) {
                    g_muted = 1;
                } else if (desired == WOS_OUT_HEADPHONE) {
                    g_muted = 0;
                }
                silence_old_route_fast(desired);
                g_route_dirty = 1;
                if (!g_screen_off) g_dirty |= DIRTY_FULL;
            }
        }

        /* 6. Independent 1-second Playback Clock + 2-second Battery/Mem Cache */
        if (tnow - last_sec_ms >= 1000ULL) {
            last_sec_ms = tnow;
            if (g_playing && !(g_playing_ytm && g_ytm.busy)) {
                g_progress_sec++;
                if (g_track_eof || g_progress_sec >= g_duration_sec) {
                    g_track_eof = 0;
                    if (g_playing_ytm && g_ytm.item_count > 0) {
                        start_ytm_track_clean(g_ytm.playing_ytm_idx + 1, tnow, 0);
                    } else {
                        set_play_track(g_cur_track + 1);
                    }
                    if (!g_screen_off && (g_view == 0 || g_view == 5)) g_dirty |= DIRTY_FULL;
                } else if (!g_screen_off && g_view == 0 && !g_seek_dragging && g_vol_overlay_until_ms == 0) {
                    g_dirty |= g_lyrics.visible ? (DIRTY_SEEK | DIRTY_BODY) : DIRTY_SEEK;
                } else if (!g_screen_off && g_view == 5 && ytm_has_mini_player() && !finger_down && !list_dragging && !flick_active && !g_kbd.active && g_vol_overlay_until_ms == 0) {
                    g_dirty |= DIRTY_BODY;
                }
            }
        }
        if (!finger_down && !list_dragging && !flick_active && hw_vol_hold_dir == 0 && tnow - last_sysinfo_ms >= 2000ULL) {
            last_sysinfo_ms = tnow;
            int nb = read_battery_pct();
            if (nb != g_cached_batt_pct) {
                g_cached_batt_pct = nb;
                if (!g_screen_off && g_vol_overlay_until_ms == 0) g_dirty |= DIRTY_HEADER;
            }
            read_mem_mb(&g_cached_mem_tot, &g_cached_mem_avail);
            if (!g_screen_off && g_view == 3 && g_vol_overlay_until_ms == 0) g_dirty |= DIRTY_BODY;
        }

        /* 7. 30fps (33ms) Frame-Paced Render & Partial Flush (ZERO work while screen is off!) */
        if (!g_screen_off && tnow >= next_frame_ms) {
            /* Update cubic scroll inertia */
            if (flick_active) {
                float T = 2.5f;
                float t = (float)(tnow - flick_t0_ms) / 1000.0f;
                float max_s = 0.0f;
                float *sp = current_scroll_ptr(&max_s);
                if (!sp || t >= T || max_s <= 0.0f) {
                    flick_active = 0;
                } else {
                    float q = 1.0f - (t / T);
                    float ns = flick_s0 + flick_v0 * T * (1.0f - q * q * q * q) * 0.25f;
                    if (ns <= 0.0f) { ns = 0.0f; flick_active = 0; }
                    else if (ns >= max_s) { ns = max_s; flick_active = 0; }
                    *sp = ns;
                    g_scroll_bar_alpha = 1.0f;
                    sb_hide_at_ms = tnow + 1000ULL;
                    g_dirty |= DIRTY_BODY;
                }
            }
            /* Update scrollbar 1000ms hold -> 1000ms OutCubic fade */
            if (sb_hide_at_ms != 0 && tnow >= sb_hide_at_ms && !list_dragging && !flick_active) {
                float u = (float)(tnow - sb_hide_at_ms) / 1000.0f;
                if (u >= 1.0f) {
                    g_scroll_bar_alpha = 0.0f;
                    sb_hide_at_ms = 0;
                } else {
                    float q = 1.0f - u;
                    g_scroll_bar_alpha = q * q * q;
                }
                if (g_view >= 1 && g_vol_overlay_until_ms == 0) g_dirty |= DIRTY_BODY;
            }

            if (g_trans_active || g_dirty != 0) {
                int did_pan = 0;
                if (g_trans_active) {
                    render_transition_step(tnow);
                    fb_flush_band(WM_HDR_Y1, WM_NAV_Y0);
                    did_pan = 1;
                    /* During slide/fade transition, NEVER let DIRTY_FULL/BODY/SEEK overwrite the body! */
                    g_dirty &= ~(DIRTY_FULL | DIRTY_BODY | DIRTY_SEEK);
                }
                if (g_dirty & DIRTY_FULL) {
                    draw_full_screen();
                    fb_flush_band(0, g_h);
                    did_pan = 1;
                } else {
                    if (g_dirty & DIRTY_HEADER) {
                        draw_top_status_bar();
                        if (g_vol_overlay_until_ms > tnow) fill_rect_alpha(0, 0, g_w, WM_HDR_Y1, 0, 0, 0, 204);
                        fb_flush_band(0, WM_HDR_Y1);
                        did_pan = 1;
                    }
                    if ((g_dirty & DIRTY_SEEK) && !g_trans_active && g_view == 0 && g_vol_overlay_until_ms == 0) {
                        draw_progress_section();
                        fb_flush_band(WM_SEEK_Y0, WM_SEEK_Y1);
                        did_pan = 1;
                    }
                    if ((g_dirty & DIRTY_BODY) && !g_trans_active && g_vol_overlay_until_ms == 0) {
                        pthread_mutex_lock(&g_art_mtx);
                        draw_active_body();
                        pthread_mutex_unlock(&g_art_mtx);
                        /* During active list scroll/flick, flush ONLY the list viewport (saves ~25% MMIO bandwidth!) */
                        if ((list_dragging || flick_active) && g_view >= 1)
                            fb_flush_band(WM_LIST_Y0, WM_NAV_Y0);
                        else
                            fb_flush_band(WM_HDR_Y1, WM_NAV_Y0);
                        did_pan = 1;
                    }
                    if ((g_dirty & DIRTY_DIAL) && g_vol_overlay_until_ms > tnow) {
                        draw_volume_dial_dynamic();
                        fb_flush_rect(WM_DIAL_X0, WM_DIAL_Y0, WM_DIAL_X0 + WM_DIAL_SZ, WM_DIAL_Y0 + WM_DIAL_SZ);
                        did_pan = 1;
                    }
                    if (g_dirty & DIRTY_NAV) {
                        draw_bottom_icons();
                        fb_flush_band(WM_NAV_Y0, g_h);
                        did_pan = 1;
                    }
                }
                g_dirty = 0;
                if (did_pan) {
                    uint64_t tp0 = now_ms();
                    if (g_hw_dbl) {
                        g_hw_page ^= 1;
                        memcpy(g_fb_hw + (size_t)(g_hw_page * g_h) * g_line_len,
                               g_fb, (size_t)g_h * g_line_len);
                        vinfo.yoffset = (uint32_t)(g_hw_page * g_h);
                        vinfo.activate = FB_ACTIVATE_VBL;
                    } else {
                        vinfo.yoffset = 0;
                        vinfo.activate = FB_ACTIVATE_NOW;
                    }
                    ioctl(fb, FBIOPAN_DISPLAY, &vinfo);
                    uint64_t tp1 = now_ms();
                    static int pf_cnt = 0;
                    if (++pf_cnt % 15 == 0) {
                        FILE *pf = fopen("/tmp/perf.log", "w");
                        if (pf) {
                            fprintf(pf, "view=%d dbl=%d draw_ms=%llu flip_ms=%llu total_ms=%llu interactive=%d\n",
                                    g_view, g_hw_dbl, (unsigned long long)(tp0 - tnow),
                                    (unsigned long long)(tp1 - tp0),
                                    (unsigned long long)(tp1 - tnow), interactive);
                            fclose(pf);
                        }
                    }
                }
                next_frame_ms = tnow + (interactive ? 16ULL : 33ULL); /* True 60fps interactive, 30fps idle */
            }
        }
    }
    return 0;
}
