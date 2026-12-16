/*
 * Kurogane OS Clean-Room Flagship DAP UI & Boot Animation (30fps CPU Framebuffer Renderer)
 * Exact uniform 2.25x scaling (480x800 -> 1080x1800, centered at Y_OFF=60 on 1080x1920)
 * inspired by classic Japanese flagship portable digital audio players (1080x1800 canvas on 1080x1920).
 */
#ifndef KUROGANE_ONE_UI_H
#define KUROGANE_ONE_UI_H

#define WM_YOFF   60   /* Vertical centering of exact 1080x1800 (480:800) Kurogane DAP canvas on 1080x1920 */
#define WM_HDR_Y0 60
#define WM_HDR_Y1 208  /* 60 + 66*2.25 */
#define WM_NAV_Y0 1770 /* 60 + 760*2.25 */
#define WM_NAV_Y1 1920 /* Expanded full-height bottom dock (150px tall!) */
#define WM_BODY_H (WM_NAV_Y0 - WM_HDR_Y1) /* 1562 */
#define WM_LIST_Y0 406 /* 60 + 154*2.25 */
#define WM_ROW_H   189 /* 84*2.25 */

#define WM_SZ_LL  77.0f
#define WM_SZ_L   59.0f
#define WM_SZ_M   54.0f
#define WM_SZ_S   50.0f
#define WM_SZ_SS  45.0f

#define WM_COL_GOLD_R 192
#define WM_COL_GOLD_G 165
#define WM_COL_GOLD_B 101

static inline int SX(float lx) { return (int)(lx * 2.25f + 0.5f); }
static inline int SY(float ly) { return WM_YOFF + (int)(ly * 2.25f + 0.5f); }

/* Dirty flags for partial rendering & minimal framebuffer flushes */
enum {
    DIRTY_HEADER = 1u << 0,
    DIRTY_SEEK   = 1u << 1,
    DIRTY_BODY   = 1u << 2,
    DIRTY_DIAL   = 1u << 3,
    DIRTY_NAV    = 1u << 4,
    DIRTY_FULL   = 1u << 5
};
static unsigned g_dirty = DIRTY_FULL;

/* Scroll state (float physical pixels so micro-drags never truncate!) */
static float g_scroll_lib_px = 0.0f;
static float g_scroll_snd_px = 0.0f;
static float g_scroll_sys_px = 0.0f;
static float g_scroll_bar_alpha = 0.0f;

/* Interactive press / drag visual states (authentic Kurogane feedback) */
static int g_press_header    = 0;
static int g_press_transport = 0; /* 0=none, 1=shuf, 2=prev, 3=play, 4=next, 5=rep */
static int g_press_list_idx  = -1;
static int g_press_cfw_idx   = -1;
static int g_press_nav_idx   = -1;
static int g_press_vol_btn   = 0; /* 0=none, -1=minus, +1=plus, 2=close */
static int g_dial_pressed    = 0;

/* Live ScrubBar & Brightness Slider drag state */
static int g_seek_dragging    = 0;
static int g_seek_preview_sec = 0;
static int g_bright_dragging  = 0;
static int g_press_bright_btn = 0; /* -1=dim, +1=bright */

/* Keyboard callback target (0=none, 1=Wi-Fi SSID, 2=Wi-Fi Password) */
static int g_kbd_target = 0;
static float g_scroll_wifi_px = 0.0f;

/* Cached system info (updated every 2s in main loop) */
static int g_cached_batt_pct  = 80;
static int g_cached_mem_tot   = 0;
static int g_cached_mem_avail = 0;

/* Pre-scaled 900x900 ARGB32 artwork cache */
#define WM_ART_SZ 900
static uint32_t *g_art_cache = NULL;

/* ===================== Fast Anti-Aliased Primitives ===================== */
static inline void fill_rect_alpha(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_w) w = g_w - x;
    if (y + h > g_h) h = g_h - y;
    if (w <= 0 || h <= 0 || a == 0) return;
    if (a == 255) { fill_rect(x, y, w, h, mkcol(r, g, b)); return; }
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) blend_px(x + i, y + j, r, g, b, a);
    }
}

static void draw_aa_line(float x0, float y0, float x1, float y1, float thick, uint8_t r, uint8_t g, uint8_t b) {
    float dx = x1 - x0, dy = y1 - y0;
    float len2 = dx * dx + dy * dy;
    float half_t = thick * 0.5f;
    int pad = (int)(half_t + 2.0f);
    int minx = (int)(x0 < x1 ? x0 : x1) - pad;
    int maxx = (int)(x0 > x1 ? x0 : x1) + pad;
    int miny = (int)(y0 < y1 ? y0 : y1) - pad;
    int maxy = (int)(y0 > y1 ? y0 : y1) + pad;
    if (minx < 0) minx = 0;
    if (maxx >= g_w) maxx = g_w - 1;
    if (miny < 0) miny = 0;
    if (maxy >= g_h) maxy = g_h - 1;
    for (int y = miny; y <= maxy; y++) {
        float py = (float)y - y0;
        for (int x = minx; x <= maxx; x++) {
            float px = (float)x - x0;
            float t = (len2 > 0.0001f) ? ((px * dx + py * dy) / len2) : 0.0f;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            float cx = px - t * dx, cy = py - t * dy;
            float dist = sqrtf(cx * cx + cy * cy);
            float cov = half_t + 0.5f - dist;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                blend_px(x, y, r, g, b, (uint8_t)(cov * 255.0f));
            }
        }
    }
}

static void draw_aa_arc_deg(float cx, float cy, float r, float thick, float deg0, float deg1, uint8_t cr, uint8_t cg, uint8_t cb) {
    float step = 6.0f;
    float px = cx + r * cosf(deg0 * (3.14159265f / 180.0f));
    float py = cy + r * sinf(deg0 * (3.14159265f / 180.0f));
    for (float a = deg0 + step; a < deg1 + step * 0.5f; a += step) {
        float ca = (a > deg1) ? deg1 : a;
        float nx = cx + r * cosf(ca * (3.14159265f / 180.0f));
        float ny = cy + r * sinf(ca * (3.14159265f / 180.0f));
        draw_aa_line(px, py, nx, ny, thick, cr, cg, cb);
        px = nx; py = ny;
    }
}

static void ttf_draw_clipped(int x, int y_baseline, float px_h, uint8_t r, uint8_t g, uint8_t b,
                             const char *s, int clip_x0, int clip_x1, int clip_y0, int clip_y1) {
    if (!g_font_ok || !s) return;
    int px_int = (int)(px_h + 0.5f);
    float scale = stbtt_ScaleForPixelHeight(&g_font, (float)px_int);
    float fx = (float)x;
    const char *p = s;
    int prev_cp = 0;
    int fade_start = clip_x1 - 40;
    while (*p) {
        int cp = utf8_next(&p);
        if (prev_cp) fx += stbtt_GetCodepointKernAdvance(&g_font, prev_cp, cp) * scale;
        if ((int)fx >= clip_x1) break;
        wos_glyph_t *gl = glyph_get(cp, px_int, scale);
        if (gl) {
            if (gl->mask) {
                int bx = (int)fx + gl->xoff;
                int by = y_baseline + gl->yoff;
                if (bx + gl->w > clip_x0 && bx < clip_x1 && by + gl->h > clip_y0 && by < clip_y1) {
                    int j0 = (by < clip_y0) ? (clip_y0 - by) : 0;
                    int j1 = (by + gl->h > clip_y1) ? (clip_y1 - by) : gl->h;
                    int i0 = (bx < clip_x0) ? (clip_x0 - bx) : 0;
                    int i1 = (bx + gl->w > clip_x1) ? (clip_x1 - bx) : gl->w;
                    for (int j = j0; j < j1; j++) {
                        int yy = by + j;
                        const unsigned char *mrow = gl->mask + j * gl->w;
                        for (int i = i0; i < i1; i++) {
                            uint8_t a = mrow[i];
                            if (a <= 4) continue;
                            int xx = bx + i;
                            if (xx >= fade_start) {
                                int rem = clip_x1 - xx;
                                a = (uint8_t)((a * rem) / 40);
                            }
                            if (a > 4) blend_px(xx, yy, r, g, b, a);
                        }
                    }
                }
            }
            fx += gl->adv_px;
        }
        prev_cp = cp;
    }
}

static inline int ttf_vcenter_baseline(int cy, float px_h) {
    return cy + (int)(px_h * 0.34f);
}

/* Fast integer rounded-rectangle fill & outline primitives (shared by Gboard keyboard & YouTube Music UI!) */
static void fill_rounded_rect(int x, int y, int w, int h, int r, uint32_t col) {
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    int rr = r * r;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= g_h) continue;
        int inset = 0;
        if (j < r) {
            int dy = r - j;
            int dx = (int)sqrtf((float)(rr - dy * dy));
            inset = r - dx;
        } else if (j >= h - r) {
            int dy = j - (h - 1 - r);
            int dx = (int)sqrtf((float)(rr - dy * dy));
            inset = r - dx;
        }
        int x0 = x + inset;
        int x1 = x + w - inset;
        if (x0 < 0) x0 = 0;
        if (x1 > g_w) x1 = g_w;
        if (x1 > x0) {
            uint32_t *drow = (uint32_t *)(g_fb + (size_t)py * g_line_len);
            for (int px = x0; px < x1; px++) drow[px] = col;
        }
    }
}

static void draw_rounded_outline(int x, int y, int w, int h, int r, int thick, uint32_t col) {
    if (w <= 0 || h <= 0 || thick <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    int r_out2 = r * r;
    int r_in = (r > thick) ? (r - thick) : 0;
    int r_in2 = r_in * r_in;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= g_h) continue;
        uint32_t *drow = (uint32_t *)(g_fb + (size_t)py * g_line_len);
        int top_band = (j < r);
        int bot_band = (j >= h - r);
        if (!top_band && !bot_band) {
            for (int t = 0; t < thick; t++) {
                if (x + t >= 0 && x + t < g_w) drow[x + t] = col;
                if (x + w - 1 - t >= 0 && x + w - 1 - t < g_w) drow[x + w - 1 - t] = col;
            }
            continue;
        }
        int dy = top_band ? (r - j) : (j - (h - 1 - r));
        int dx_out = (int)sqrtf((float)(r_out2 - dy * dy));
        int x_out_l = x + r - dx_out;
        int x_out_r = x + w - 1 - (r - dx_out);
        if (j < thick || j >= h - thick) {
            int xl = x_out_l < 0 ? 0 : x_out_l;
            int xr = x_out_r >= g_w ? g_w - 1 : x_out_r;
            for (int px = xl; px <= xr; px++) drow[px] = col;
        } else {
            int dx_in = (dy < r_in) ? (int)sqrtf((float)(r_in2 - dy * dy)) : 0;
            int x_in_l = x + r - dx_in;
            int x_in_r = x + w - 1 - (r - dx_in);
            for (int px = x_out_l; px <= x_in_l; px++) if (px >= 0 && px < g_w) drow[px] = col;
            for (int px = x_in_r; px <= x_out_r; px++) if (px >= 0 && px < g_w) drow[px] = col;
        }
    }
}

#include "kurogane_kbd.h"

/* ===================== Pre-Scaled 900x900 Aspect-Ratio-Preserving Artwork Cache ===================== */
static void rebuild_art_cache(void) {
    if (!g_art_cache) {
        g_art_cache = (uint32_t *)malloc((size_t)WM_ART_SZ * WM_ART_SZ * sizeof(uint32_t));
        if (!g_art_cache) return;
    }
    if (g_art_rgb && g_art_w > 0 && g_art_h > 0) {
        /* Fit longer edge into WM_ART_SZ x WM_ART_SZ while strictly preserving aspect ratio (16:9 etc.) */
        uint32_t blk = mkcol(0, 0, 0);
        for (int k = 0; k < WM_ART_SZ * WM_ART_SZ; k++) g_art_cache[k] = blk;

        int dst_w = WM_ART_SZ, dst_h = WM_ART_SZ;
        if (g_art_w > g_art_h) {
            dst_h = (int)((int64_t)WM_ART_SZ * g_art_h / g_art_w);
            if (dst_h < 1) dst_h = 1;
        } else if (g_art_h > g_art_w) {
            dst_w = (int)((int64_t)WM_ART_SZ * g_art_w / g_art_h);
            if (dst_w < 1) dst_w = 1;
        }
        int ox = (WM_ART_SZ - dst_w) / 2;
        int oy = (WM_ART_SZ - dst_h) / 2;

        for (int j = 0; j < dst_h; j++) {
            float fy = ((float)j + 0.5f) * (float)g_art_h / (float)dst_h - 0.5f;
            if (fy < 0.0f) fy = 0.0f;
            int y0 = (int)fy;
            int y1 = (y0 + 1 < g_art_h) ? (y0 + 1) : y0;
            float wy = fy - (float)y0;
            const unsigned char *row0 = g_art_rgb + (size_t)y0 * (size_t)g_art_w * 3;
            const unsigned char *row1 = g_art_rgb + (size_t)y1 * (size_t)g_art_w * 3;
            uint32_t *dst = g_art_cache + (size_t)(oy + j) * WM_ART_SZ + ox;
            for (int i = 0; i < dst_w; i++) {
                float fx = ((float)i + 0.5f) * (float)g_art_w / (float)dst_w - 0.5f;
                if (fx < 0.0f) fx = 0.0f;
                int x0 = (int)fx;
                int x1 = (x0 + 1 < g_art_w) ? (x0 + 1) : x0;
                float wx = fx - (float)x0;
                const unsigned char *p00 = row0 + x0 * 3, *p10 = row0 + x1 * 3;
                const unsigned char *p01 = row1 + x0 * 3, *p11 = row1 + x1 * 3;
                float w00 = (1.0f - wx) * (1.0f - wy), w10 = wx * (1.0f - wy);
                float w01 = (1.0f - wx) * wy,          w11 = wx * wy;
                uint8_t r = (uint8_t)(p00[0]*w00 + p10[0]*w10 + p01[0]*w01 + p11[0]*w11);
                uint8_t g = (uint8_t)(p00[1]*w00 + p10[1]*w10 + p01[1]*w01 + p11[1]*w11);
                uint8_t b = (uint8_t)(p00[2]*w00 + p10[2]*w10 + p01[2]*w01 + p11[2]*w11);
                dst[i] = mkcol(r, g, b);
            }
        }
    } else {
        uint32_t bg = mkcol(18, 18, 20);
        uint32_t bd = mkcol(42, 42, 46);
        for (int j = 0; j < WM_ART_SZ; j++) {
            uint32_t *dst = g_art_cache + (size_t)j * WM_ART_SZ;
            for (int i = 0; i < WM_ART_SZ; i++) {
                dst[i] = (j == 0 || j == WM_ART_SZ - 1 || i == 0 || i == WM_ART_SZ - 1) ? bd : bg;
            }
        }
        int cx = WM_ART_SZ / 2, cy = WM_ART_SZ / 2;
        uint32_t nc = mkcol(102, 102, 108);
        for (int y = cy - 78; y < cy + 48; y++)
            for (int x = cx - 48; x < cx - 38; x++) g_art_cache[y * WM_ART_SZ + x] = nc;
        for (int y = cy - 94; y < cy + 32; y++)
            for (int x = cx + 42; x < cx + 52; x++) g_art_cache[y * WM_ART_SZ + x] = nc;
        for (int x = cx - 48; x <= cx + 51; x++) {
            int yc = cy - 78 - (16 * (x - (cx - 48))) / 100;
            for (int t = -7; t <= 7; t++) g_art_cache[(yc + t) * WM_ART_SZ + x] = nc;
        }
        int r2 = 24 * 24;
        for (int dy = -24; dy <= 24; dy++) {
            for (int dx = -24; dx <= 24; dx++) {
                if (dx * dx + dy * dy <= r2) {
                    g_art_cache[(cy + 48 + dy) * WM_ART_SZ + (cx - 64 + dx)] = nc;
                    g_art_cache[(cy + 32 + dy) * WM_ART_SZ + (cx + 26 + dx)] = nc;
                }
            }
        }
    }
    g_art_cache_valid = 1;
}

/* ===================== Pre-Computed Volume Dial LUT & Baked Backgrounds ===================== */
static int   g_dial_lut_ready = 0;
static float g_dial_cos[121], g_dial_sin[121];
static uint32_t *g_dial_bg[2] = { NULL, NULL };
#define WM_DIAL_CX 540
#define WM_DIAL_CY 987 /* 60 + 412*2.25 */
#define WM_DIAL_SZ 728
#define WM_DIAL_X0 (WM_DIAL_CX - WM_DIAL_SZ / 2) /* 176 */
#define WM_DIAL_Y0 (WM_DIAL_CY - WM_DIAL_SZ / 2) /* 623 */

static void ensure_dial_cache(void) {
    if (g_dial_lut_ready) return;
    for (int i = 0; i <= 120; i++) {
        float ang = (-240.0f + 2.5f * (float)i) * (3.14159265f / 180.0f);
        g_dial_cos[i] = cosf(ang);
        g_dial_sin[i] = sinf(ang);
    }
    for (int p = 0; p < 2; p++) {
        g_dial_bg[p] = (uint32_t *)malloc((size_t)WM_DIAL_SZ * WM_DIAL_SZ * sizeof(uint32_t));
        if (!g_dial_bg[p]) continue;
        uint32_t bg_out = mkcol(0, 0, 0);
        uint8_t fr = p ? 26 : 0;
        uint32_t bg_in  = mkcol(fr, fr, fr);
        float r_in = 321.5f;
        for (int j = 0; j < WM_DIAL_SZ; j++) {
            float dy = (float)(j - WM_DIAL_SZ / 2);
            uint32_t *row = g_dial_bg[p] + (size_t)j * WM_DIAL_SZ;
            for (int i = 0; i < WM_DIAL_SZ; i++) {
                float dx = (float)(i - WM_DIAL_SZ / 2);
                float d = sqrtf(dx * dx + dy * dy);
                float diff = fabsf(d - r_in);
                if (diff <= 2.5f) {
                    float cov = 2.0f - diff;
                    if (cov < 0.0f) cov = 0.0f;
                    if (cov > 1.0f) cov = 1.0f;
                    uint8_t base = (d < r_in) ? fr : 0;
                    uint8_t c = (uint8_t)(base + (77 - base) * cov);
                    row[i] = mkcol(c, c, c);
                } else {
                    row[i] = (d < r_in) ? bg_in : bg_out;
                }
            }
        }
    }
    g_dial_lut_ready = 1;
}

/* ===================== Section 2: Global Header (y = 0..208, Kurogane header at y = 60..208) ===================== */
static void draw_top_status_bar(void) {
    fill_rect(0, 0, g_w, WM_HDR_Y1, mkcol(0, 0, 0));

    /* Exact Kurogane StatusVolumeBar (Astra Spec Section 2 line 39):
     *   120 ticks across y = 60..78 (8*2.25 = 18px)
     *   i < vol : L1 (#FFFFFF WHITE!)
     *   vol <= i < vmax : L3 (#666666 GRAY!)
     *   i >= vmax : #000000 BLACK (off) */
    int vmax = current_vol_max();
    int vcur = g_muted ? 0 : (int)g_vol_step;
    for (int i = 0; i < 120; i++) {
        int tx = SX((float)(4 * i + 2));
        if (i < vcur) {
            fill_rect(tx, WM_HDR_Y0, 3, 18, mkcol(255, 255, 255));
        } else if (i < vmax) {
            fill_rect(tx, WM_HDR_Y0, 3, 18, mkcol(102, 102, 102));
        }
    }

    /* Row 1: Centered codec readout (dynamic format: YTM / FLAC / M4A / MP3 / WAV / OGG / OPUS / AAC / AIFF / DSD) */
    char fmt[64];
    int is_hires = 0;
    if (g_playing_ytm) {
        snprintf(fmt, sizeof(fmt), "%s -> %uk %dbit", g_ytm.stream_codec[0] ? g_ytm.stream_codec : "YouTube Music",
                 (unsigned)(g_pcm_rate / 1000), g_pcm_is_24bit ? 24 : 16);
        is_hires = (g_pcm_rate >= 96000 || g_pcm_is_24bit || g_ytm.stream_itag == 141);
    } else {
        const char *codec = "FLAC";
        const char *pdot = strrchr(g_play_path, '.');
        if (pdot) {
            if (strcasecmp(pdot, ".m4a") == 0 || strcasecmp(pdot, ".m4b") == 0) codec = "M4A";
            else if (strcasecmp(pdot, ".mp3") == 0)  codec = "MP3";
            else if (strcasecmp(pdot, ".wav") == 0)  codec = "WAV";
            else if (strcasecmp(pdot, ".ogg") == 0)  codec = "OGG";
            else if (strcasecmp(pdot, ".opus") == 0) codec = "OPUS";
            else if (strcasecmp(pdot, ".aac") == 0)  codec = "AAC";
            else if (strcasecmp(pdot, ".aif") == 0 || strcasecmp(pdot, ".aiff") == 0) codec = "AIFF";
            else if (strcasecmp(pdot, ".wma") == 0)  codec = "WMA";
            else if (strcasecmp(pdot, ".ape") == 0)  codec = "APE";
            else if (strcasecmp(pdot, ".dsf") == 0)  codec = "DSD";
            else if (strcasecmp(pdot, ".mp4") == 0)  codec = "MP4";
            else if (strcasecmp(pdot, ".webm") == 0) codec = "WEBM";
        }
        is_hires = (g_pcm_rate >= 96000 || g_pcm_is_24bit || g_track_sr > 48000 || g_track_bps > 16);
        if (g_pcm_rate >= 96000)
            snprintf(fmt, sizeof(fmt), "%s -> %ukHz / %dbit", codec, (unsigned)(g_pcm_rate / 1000), g_pcm_is_24bit ? 24 : 16);
        else if (g_track_sr == 44100)
            snprintf(fmt, sizeof(fmt), "%s 44.1 kHz / %u bit", codec, g_track_bps);
        else
            snprintf(fmt, sizeof(fmt), "%s %u kHz / %u bit", codec, g_track_sr / 1000, g_track_bps);
    }
    ttf_draw_center(540, SY(39.0f), WM_SZ_S,
                    is_hires ? WM_COL_GOLD_R : 255,
                    is_hires ? WM_COL_GOLD_G : 255,
                    is_hires ? WM_COL_GOLD_B : 255, fmt);

    /* Right: DAP volume ramp triangle (80% white) + 3-digit volume (#F1F1F1, SS=45px) */
    int rx = SX(404.0f), ry = SY(38.0f);
    uint32_t rc = g_muted ? mkcol(102, 102, 102) : mkcol(204, 204, 204);
    for (int i = 0; i < 36; i++) {
        int h = (i * 24) / 36 + 2;
        fill_rect(rx + i, ry - h, 1, h, rc);
    }
    if (g_muted) {
        draw_aa_line((float)rx, (float)(ry - 24), (float)(rx + 36), (float)ry, 3.0f, 204, 204, 204);
        ttf_draw(SX(428.0f), SY(39.0f), WM_SZ_SS, 152, 152, 152, "000");
    } else {
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "%03d", (int)g_vol_step);
        ttf_draw(SX(428.0f), SY(39.0f), WM_SZ_SS, 241, 241, 241, vbuf);
    }

    /* Row 2 (Status row, y = SY(54)..SY(66)): Left Play/Pause + Right left-terminal 4-slanted-bar battery */
    int sy_mid = SY(58.0f);
    if (g_playing) {
        fill_tri_right(SX(14.0f), sy_mid, 18, 10, mkcol(204, 204, 204));
    } else {
        fill_rect(SX(14.0f), sy_mid - 10, 6, 20, mkcol(204, 204, 204));
        fill_rect(SX(19.0f), sy_mid - 10, 6, 20, mkcol(204, 204, 204));
    }

    /* Row 2 right-middle: DAP Wi-Fi Status Icon (left of Battery) */
    {
        int wx = SX(408.0f), wy = sy_mid + 9;
        uint32_t wcol = g_wifi.connected ? mkcol(230, 230, 230)
                      : g_wifi_busy      ? mkcol(212, 175, 55)
                                         : mkcol(68, 68, 68);
        fill_circle(wx, wy, 3, wcol);
        const int radii[3] = { 10, 17, 24 };
        int max_arc = g_wifi.connected ? 3 : (g_wifi_busy ? 2 : 3);
        for (int a = 0; a < max_arc; a++) {
            float r = (float)radii[a];
            for (int deg = -132; deg <= -48; deg += 4) {
                float rad = (float)deg * (3.14159265f / 180.0f);
                int px = wx + (int)(cosf(rad) * r);
                int py = wy + (int)(sinf(rad) * r);
                fill_rect(px - 1, py - 1, 3, 3, wcol);
            }
        }
    }

    int bx = SX(438.0f), by = sy_mid - 12, bw = 82, bh = 24;
    fill_rect(bx - 6, by + 6, 6, 12, mkcol(204, 204, 204));
    draw_rect_outline(bx, by, bw, bh, 2, mkcol(204, 204, 204));
    int bars = (g_cached_batt_pct + 12) / 25;
    if (bars > 4) bars = 4;
    for (int i = 0; i < bars; i++) {
        int seg_x = bx + bw - 18 - i * 18;
        for (int row = 0; row < bh - 8; row++) {
            int slant = (bh - 8 - row) / 4;
            fill_rect(seg_x + slant, by + 4 + row, 12, 1, mkcol(204, 204, 204));
        }
    }

    if (g_press_header) {
        fill_rect_alpha(0, WM_HDR_Y0, g_w, WM_HDR_Y1 - WM_HDR_Y0, 255, 255, 255, 51);
    }
}

/* ===================== Section 2.2: 5-Slot Bottom NavigationBar (y = 1770..1920) ===================== */
/* 0: Now Playing (cx=108) | 1: Search / YT Music (cx=324) | 2: Local Files (cx=540) | 3: Sound (cx=756) | 4: Settings (cx=972) */
static void draw_bottom_icons(void) {
    fill_rect(0, WM_NAV_Y0, g_w, g_h - WM_NAV_Y0, mkcol(0, 0, 0));

    if (g_press_nav_idx >= 0 && g_press_nav_idx < 5) {
        fill_rect(g_press_nav_idx * 216 + 10, WM_NAV_Y0 + 14, 196, 122, mkcol(51, 51, 51));
    }

    int cy = (WM_NAV_Y0 + WM_NAV_Y1) / 2; /* 1845 */
    uint32_t N = mkcol(153, 153, 153);
    uint32_t A = mkcol(255, 255, 255);
    uint32_t G = mkcol(WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B);

    /* 0. Now Playing (cx = 108) */
    uint32_t c0 = (g_view == 0) ? A : N;
    fill_rect(77, cy - 22, 62, 44, c0);
    fill_tri_right(98, cy, 24, 14, mkcol(0, 0, 0));

    /* 1. Magnifying Glass -> Dedicated YouTube Music App (cx = 324) */
    uint8_t s_r = (g_view == 5) ? WM_COL_GOLD_R : 153;
    uint8_t s_g = (g_view == 5) ? WM_COL_GOLD_G : 153;
    uint8_t s_b = (g_view == 5) ? WM_COL_GOLD_B : 153;
    draw_aa_ring(316, cy - 7, 21.0f, 5.5f, s_r, s_g, s_b);
    draw_aa_line(331.0f, (float)(cy + 8), 350.0f, (float)(cy + 27), 6.5f, s_r, s_g, s_b);

    /* 2. Local Files Folder (cx = 540) */
    uint32_t c2 = (g_view == 1) ? A : N;
    fill_rect(510, cy - 26, 26, 10, c2);
    draw_rect_outline(510, cy - 18, 60, 44, 5, c2);

    /* 3. Sound / EQ sliders (cx = 756) */
    uint32_t c3 = (g_view == 2) ? A : N;
    fill_rect(732, cy - 30, 6, 60, c3); fill_rect(725, cy - 16, 20, 8, c3);
    fill_rect(753, cy - 30, 6, 60, c3); fill_rect(746, cy + 8,  20, 8, c3);
    fill_rect(774, cy - 30, 6, 60, c3); fill_rect(767, cy - 5,  20, 8, c3);

    /* 4. Settings / System & Wi-Fi (cx = 972) */
    uint32_t c4 = (g_view == 3 || g_view == 4) ? A : N;
    draw_rect_outline(941, cy - 19, 62, 46, 5, c4);
    draw_rect_outline(958, cy - 32, 28, 16, 5, c4);
    fill_rect(968, cy - 1, 8, 11, c4);

    /* Subtle Kurogane Gold active bar under current tab */
    int active_slot = (g_view == 0) ? 0 : (g_view == 5) ? 1 : (g_view == 1) ? 2 : (g_view == 2) ? 3 : 4;
    fill_rect(active_slot * 216 + 68, WM_NAV_Y1 - 8, 80, 5, G);
}

static float g_lrc_scroll_f = 0.0f;
static int   g_lrc_last_gen = -1;
static uint64_t g_lrc_manual_until_ms = 0; /* > now_ms() while user is manually scrolling lyrics */

/* ===================== Section 3: Now Playing (Exact 1:1 480:800 Proportions + Interactive Synced Lyrics!) ===================== */
static void draw_center_artwork(void) {
    const int ax = 90, ay = SY(74.0f); /* 90, 226 -> 900x900 (y=226..1126) */
    if (g_lyrics.visible) {
        fill_rect(ax, ay, WM_ART_SZ, WM_ART_SZ, mkcol(12, 12, 16));
        draw_rect_outline(ax, ay, WM_ART_SZ, WM_ART_SZ, 2, mkcol(56, 56, 64));
        ttf_draw(ax + 34, ay + 54, WM_SZ_SS, WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B, g_lyrics.status);
        /* Dedicated top-right Close ("閉じる") button so tapping/scrolling lyrics NEVER closes the view! */
        int cx0 = ax + WM_ART_SZ - 178, cy0 = ay + 14, cw = 158, ch = 52;
        fill_rect(cx0, cy0, cw, ch, mkcol(34, 34, 42));
        draw_rect_outline(cx0, cy0, cw, ch, 2, mkcol(96, 96, 108));
        ttf_draw_center(cx0 + cw / 2, cy0 + 37, 28.0f, 235, 235, 240, "✕ 閉じる");
        fill_rect(ax + 28, ay + 76, WM_ART_SZ - 56, 2, mkcol(44, 44, 52));

        pthread_mutex_lock(&g_lyrics_mtx);
        int lc = g_lyrics.line_count;
        if (lc <= 0) {
            ttf_draw_center(ax + WM_ART_SZ / 2, ay + WM_ART_SZ / 2, WM_SZ_M, 155, 155, 165, g_lyrics.status);
        } else {
            int cur_ms = g_audio_pos_ms;
            if (cur_ms <= 0 && g_progress_sec > 0) cur_ms = g_progress_sec * 1000;
            int active = 0;
            if (g_lyrics.synced) {
                for (int i = 0; i < lc; i++) {
                    if (g_lyrics.lines[i].time_ms <= cur_ms + 150) active = i;
                    else break;
                }
            } else if (g_duration_sec > 0) {
                active = (cur_ms * lc) / (g_duration_sec * 1000);
                if (active < 0) active = 0;
                if (active >= lc) active = lc - 1;
            }

            /* Auto-follow active line unless user is manually scrolling */
            uint64_t tnow_l = now_ms();
            if (g_lrc_last_gen != g_lyrics.gen) {
                g_lrc_scroll_f = (float)active;
                g_lrc_last_gen = g_lyrics.gen;
                g_lrc_manual_until_ms = 0;
            } else if (tnow_l >= g_lrc_manual_until_ms) {
                if (fabsf((float)active - g_lrc_scroll_f) > 8.0f) {
                    g_lrc_scroll_f = (float)active;
                } else {
                    g_lrc_scroll_f += ((float)active - g_lrc_scroll_f) * 0.24f;
                    if (fabsf((float)active - g_lrc_scroll_f) < 0.01f) g_lrc_scroll_f = (float)active;
                }
            }
            if (g_lrc_scroll_f < 0.0f) g_lrc_scroll_f = 0.0f;
            if (g_lrc_scroll_f > (float)(lc - 1)) g_lrc_scroll_f = (float)(lc - 1);

            /* Large Apple Music / YT Music style synced lyrics: 64px active, 44px surrounding, 134px spacing! */
            int clip_y0 = ay + 84;
            int clip_y1 = ay + WM_ART_SZ - 16;
            int center_y = ay + 476;
            float step_y = 134.0f;
            int center_idx = (int)(g_lrc_scroll_f + 0.5f);
            int min_i = center_idx - 5; if (min_i < 0) min_i = 0;
            int max_i = center_idx + 5; if (max_i >= lc) max_i = lc - 1;

            for (int idx = min_i; idx <= max_i; idx++) {
                int ly = center_y + (int)(((float)idx - g_lrc_scroll_f) * step_y);
                if (ly < clip_y0 - 60 || ly > clip_y1 + 60) continue;
                int is_act = (idx == active);
                int dist = abs(idx - active);
                float sz = is_act ? 64.0f : 44.0f;
                int max_w = WM_ART_SZ - 56;
                int tw = ttf_measure(sz, g_lyrics.lines[idx].text);
                if (tw > max_w) {
                    float scale = (float)max_w / (float)tw;
                    sz = sz * scale;
                    if (sz < 32.0f) sz = 32.0f;
                    tw = ttf_measure(sz, g_lyrics.lines[idx].text);
                }
                uint8_t c = is_act ? 255 : (dist == 1 ? 156 : 96);
                int tx = (tw <= max_w) ? (ax + (WM_ART_SZ - tw) / 2) : (ax + 28);
                ttf_draw_clipped(tx, ly, sz, c, c, c, g_lyrics.lines[idx].text,
                                 ax + 24, ax + WM_ART_SZ - 24, clip_y0, clip_y1);
            }
        }
        pthread_mutex_unlock(&g_lyrics_mtx);
        return;
    }

    if (!g_art_cache_valid) rebuild_art_cache();
    if (g_art_cache && g_bpp == 32) {
        for (int j = 0; j < WM_ART_SZ; j++) {
            memcpy(g_fb + (size_t)(ay + j) * g_line_len + (size_t)ax * 4,
                   g_art_cache + (size_t)j * WM_ART_SZ,
                   (size_t)WM_ART_SZ * 4);
        }
    }
    /* Show "歌詞" pill badge ONLY when lyrics actually exist for this track! */
    if (g_lyrics.line_count > 0) {
        int bx = ax + WM_ART_SZ - 128, by = ay + WM_ART_SZ - 68, bw = 114, bh = 52;
        fill_rect_alpha(bx, by, bw, bh, 0, 0, 0, 185);
        draw_rect_outline(bx, by, bw, bh, 2, mkcol(WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B));
        ttf_draw_center(bx + bw / 2, by + 37, 28.0f, WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B, "歌詞");
    }
}

#define WM_SEEK_Y0 1138 /* SY(479) */
#define WM_SEEK_Y1 1266 /* SY(536) */

static void draw_progress_section(void) {
    fill_rect(0, WM_SEEK_Y0, g_w, WM_SEEK_Y1 - WM_SEEK_Y0, mkcol(0, 0, 0));

    int disp_sec = g_seek_dragging ? g_seek_preview_sec : g_progress_sec;
    char t1[16], t2[16], cnt[24];
    snprintf(t1, sizeof(t1), "%02d:%02d", disp_sec / 60, disp_sec % 60);
    snprintf(t2, sizeof(t2), "%02d:%02d", g_duration_sec / 60, g_duration_sec % 60);
    if (g_playing_ytm && g_ytm.item_count > 0 && g_ytm.playing_ytm_idx >= 0) {
        snprintf(cnt, sizeof(cnt), "YTM %d / %d", g_ytm.playing_ytm_idx + 1, g_ytm.item_count);
    } else {
        snprintf(cnt, sizeof(cnt), "%d / %d", g_cur_track + 1, g_track_count);
    }

    int ty = SY(506.0f); /* 1198 */
    ttf_draw(90, ty, WM_SZ_SS, 152, 152, 152, t1);
    ttf_draw_center(540, ty, WM_SZ_SS, 102, 102, 102, cnt);
    ttf_draw_right(990, ty, WM_SZ_SS, 152, 152, 152, t2);

    int px = 90, pw = 900;
    int cy = SY(523.0f); /* 1237 */
    int gh = g_seek_dragging ? 9 : 5;
    fill_rect(px, cy - gh / 2, pw, gh, mkcol(51, 51, 51));
    int fw = (g_duration_sec > 0) ? (int)((int64_t)pw * disp_sec / g_duration_sec) : 0;
    if (fw < 0) fw = 0;
    if (fw > pw) fw = pw;
    fill_rect(px, cy - gh / 2, fw, gh, mkcol(255, 255, 255));
    fill_circle(px + fw, cy, g_seek_dragging ? 16 : 11, mkcol(255, 255, 255));
}

static void draw_shuffle_icon(int cx, int cy, int active) {
    uint8_t c = active ? 255 : 102;
    uint32_t col = mkcol(c, c, c);
    draw_aa_line((float)(cx - 26), (float)(cy - 12), (float)(cx - 6),  (float)(cy - 12), 4.0f, c, c, c);
    draw_aa_line((float)(cx - 6),  (float)(cy - 12), (float)(cx + 10), (float)(cy + 12), 4.0f, c, c, c);
    draw_aa_line((float)(cx + 10), (float)(cy + 12), (float)(cx + 22), (float)(cy + 12), 4.0f, c, c, c);
    draw_aa_line((float)(cx - 26), (float)(cy + 12), (float)(cx - 6),  (float)(cy + 12), 4.0f, c, c, c);
    draw_aa_line((float)(cx - 6),  (float)(cy + 12), (float)(cx + 10), (float)(cy - 12), 4.0f, c, c, c);
    draw_aa_line((float)(cx + 10), (float)(cy - 12), (float)(cx + 22), (float)(cy - 12), 4.0f, c, c, c);
    fill_tri_right(cx + 18, cy - 12, 12, 8, col);
    fill_tri_right(cx + 18, cy + 12, 12, 8, col);
}

static void draw_repeat_icon(int cx, int cy, int active) {
    uint8_t c = active ? 255 : 102;
    uint32_t col = mkcol(c, c, c);
    fill_rect(cx - 24, cy - 14, 42, 4, col);
    fill_rect(cx - 24, cy - 14, 4, 15, col);
    fill_rect(cx - 18, cy + 10, 42, 4, col);
    fill_rect(cx + 20, cy - 1,  4, 15, col);
    fill_tri_right(cx + 14, cy - 12, 12, 8, col);
    fill_tri_left(cx - 14,  cy + 12, 12, 8, col);
}

#define WM_TRANS_Y0 1522 /* SY(650) */

static void draw_now_playing_transport(void) {
    fill_rect(0, WM_TRANS_Y0, g_w, WM_NAV_Y0 - WM_TRANS_Y0, mkcol(0, 0, 0));
    int ty = SY(705.0f); /* 1646 */
    uint32_t W = mkcol(255, 255, 255);
    uint32_t P = mkcol(51, 51, 51);

    if (g_press_transport == 1) fill_circle(73, ty, 44, P);
    draw_shuffle_icon(73, ty, g_shuffle);

    if (g_press_transport == 2) fill_circle(270, ty, 88, P);
    draw_aa_ring(270, ty, 88.0f, 4.5f, 255, 255, 255);
    fill_rect(235, ty - 24, 6, 48, W);
    fill_tri_left(269, ty, 24, 20, W);
    fill_tri_left(297, ty, 24, 20, W);

    if (g_press_transport == 3) fill_circle(540, ty, 110, P);
    draw_aa_ring(540, ty, 110.0f, 5.0f, 255, 255, 255);
    if (g_playing) {
        fill_rect(514, ty - 34, 15, 68, W);
        fill_rect(551, ty - 34, 15, 68, W);
    } else {
        fill_tri_right(520, ty, 48, 32, W);
    }

    if (g_press_transport == 4) fill_circle(810, ty, 88, P);
    draw_aa_ring(810, ty, 88.0f, 4.5f, 255, 255, 255);
    fill_tri_right(783, ty, 24, 20, W);
    fill_tri_right(811, ty, 24, 20, W);
    fill_rect(839, ty - 24, 6, 48, W);

    if (g_press_transport == 5) fill_circle(1007, ty, 44, P);
    draw_repeat_icon(1007, ty, g_repeat);
}

static int g_np_marquee_active = 0;
static uint64_t g_np_marquee_t0_ms = 0;

static void ttf_draw_marquee_center(int base_y, float px_h, uint8_t r, uint8_t g, uint8_t b, const char *txt) {
    if (!txt || !txt[0]) return;
    int tw = ttf_measure(px_h, txt);
    const int x0 = 45, x1 = 1035, max_w = x1 - x0;
    if (tw <= max_w) {
        ttf_draw_center(540, base_y, px_h, r, g, b, txt);
        return;
    }
    g_np_marquee_active = 1;
    uint64_t dt = (now_ms() >= g_np_marquee_t0_ms) ? (now_ms() - g_np_marquee_t0_ms) : 0;
    int gap = 140;
    int cycle_px = tw + gap;
    int off = 0;
    if (dt > 1500ULL) {
        off = (int)(((dt - 1500ULL) * 80ULL) / 1000ULL) % cycle_px;
    }
    int y0 = base_y - (int)px_h - 8;
    int y1 = base_y + 24;
    ttf_draw_clipped(x0 - off, base_y, px_h, r, g, b, txt, x0, x1, y0, y1);
    if (x0 - off + cycle_px < x1) {
        ttf_draw_clipped(x0 - off + cycle_px, base_y, px_h, r, g, b, txt, x0, x1, y0, y1);
    }
}

static void draw_view_now_playing(void) {
    fill_rect(0, WM_HDR_Y1, g_w, 18, mkcol(0, 0, 0));
    fill_rect(0, 226, 90, WM_ART_SZ, mkcol(0, 0, 0));
    fill_rect(990, 226, 90, WM_ART_SZ, mkcol(0, 0, 0));
    fill_rect(0, 1126, g_w, 12, mkcol(0, 0, 0));
    draw_center_artwork();
    draw_progress_section();

    g_np_marquee_active = 0;
    fill_rect(0, WM_SEEK_Y1, g_w, WM_TRANS_Y0 - WM_SEEK_Y1, mkcol(0, 0, 0));
    if (g_playing_ytm) {
        ttf_draw_marquee_center(SY(562.0f), WM_SZ_LL, 255, 255, 255, g_ytm.stream_title);
        ttf_draw_marquee_center(SY(604.0f), WM_SZ_M,  152, 152, 152, g_ytm.stream_artist);
        ttf_draw_center(540, SY(638.0f), WM_SZ_M,  g_ytm.is_premium ? WM_COL_GOLD_R : 152,
                        g_ytm.is_premium ? WM_COL_GOLD_G : 152, g_ytm.is_premium ? WM_COL_GOLD_B : 152,
                        g_ytm.is_premium ? "YouTube Music Premium" : "YouTube Music");
    } else {
        ttf_draw_marquee_center(SY(562.0f), WM_SZ_LL, 255, 255, 255, g_tracks[g_cur_track]);
        ttf_draw_marquee_center(SY(604.0f), WM_SZ_M,  152, 152, 152, g_artists[g_cur_track]);
        ttf_draw_center(540, SY(638.0f), WM_SZ_M,  152, 152, 152, g_albums[g_cur_track]);
    }

    draw_now_playing_transport();
}

/* ===================== Section 4: Fast Kurogane 300-deg Volume Dial Overlay ===================== */
static void draw_volume_dial_dynamic(void) {
    ensure_dial_cache();
    uint32_t *bg = g_dial_bg[g_dial_pressed ? 1 : 0];
    if (bg && g_bpp == 32) {
        for (int j = 0; j < WM_DIAL_SZ; j++) {
            memcpy(g_fb + (size_t)(WM_DIAL_Y0 + j) * g_line_len + (size_t)WM_DIAL_X0 * 4,
                   bg + (size_t)j * WM_DIAL_SZ,
                   (size_t)WM_DIAL_SZ * 4);
        }
    }

    int vmax = current_vol_max();
    int vcur = g_muted ? 0 : (int)g_vol_step;
    for (int i = 0; i <= 120; i++) {
        float ca = g_dial_cos[i], sa = g_dial_sin[i];
        int x0 = WM_DIAL_CX + (int)(325.0f * ca);
        int y0 = WM_DIAL_CY + (int)(325.0f * sa);
        int x1 = WM_DIAL_CX + (int)(360.0f * ca);
        int y1 = WM_DIAL_CY + (int)(360.0f * sa);
        uint32_t col = (i <= vcur && vcur > 0) ? mkcol(255, 255, 255) :
                       (i <= vmax)             ? mkcol(77, 77, 77) :
                                                 mkcol(34, 34, 34);
        draw_line_thick(x0, y0, x1, y1, 3, col);
    }

    int n_idx = (vcur == 0) ? 1 : (vcur > 120 ? 120 : vcur);
    float nca = g_dial_cos[n_idx], nsa = g_dial_sin[n_idx];
    int nx0 = WM_DIAL_CX + (int)(264.0f * nca), ny0 = WM_DIAL_CY + (int)(264.0f * nsa);
    int nx1 = WM_DIAL_CX + (int)(322.0f * nca), ny1 = WM_DIAL_CY + (int)(322.0f * nsa);
    uint8_t nr = g_dial_pressed ? 255 : (g_muted ? 153 : WM_COL_GOLD_R);
    uint8_t ng = g_dial_pressed ? 255 : (g_muted ? 153 : WM_COL_GOLD_G);
    uint8_t nb = g_dial_pressed ? 255 : (g_muted ? 153 : WM_COL_GOLD_B);
    draw_aa_line((float)nx0, (float)ny0, (float)nx1, (float)ny1, 7.0f, nr, ng, nb);

    char vbig[16], vsub[32];
    snprintf(vbig, sizeof(vbig), "%03d", (int)g_vol_step);
    if (g_muted) snprintf(vsub, sizeof(vsub), "MUTED");
    else if (g_route == WOS_OUT_HEADPHONE) snprintf(vsub, sizeof(vsub), "LIMIT 080");
    else snprintf(vsub, sizeof(vsub), "/ 120");
    ttf_draw_center(WM_DIAL_CX, WM_DIAL_CY + 52, 160.0f,
                    g_muted ? 153 : 255, g_muted ? 153 : 255, g_muted ? 153 : 255, vbig);
    ttf_draw_center(WM_DIAL_CX, WM_DIAL_CY + 132, WM_SZ_SS,
                    g_route == WOS_OUT_HEADPHONE ? WM_COL_GOLD_R : 153,
                    g_route == WOS_OUT_HEADPHONE ? WM_COL_GOLD_G : 153,
                    g_route == WOS_OUT_HEADPHONE ? WM_COL_GOLD_B : 153, vsub);
}

#define WM_VOL_Y0     258 /* SY(88) */
#define WM_VOL_BTN_Y  1465
#define WM_BRIGHT_Y0  1575
#define WM_BRIGHT_CY  1672

static void draw_volume_brightness_bar(void) {
    /* Transplanted Display Brightness Seek-Bar inside VolumePopup (y = 1575..1756) */
    fill_rect(22, WM_BRIGHT_Y0, 1036, WM_NAV_Y0 - WM_BRIGHT_Y0 - 2, mkcol(0, 0, 0));
    fill_rect(45, WM_BRIGHT_Y0, 990, 2, mkcol(51, 51, 51));

    char bbuf[32];
    int pct = ((g_wled - 300) * 100) / 3700;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(bbuf, sizeof(bbuf), "Brightness  %d%%", pct);
    ttf_draw_center(540, WM_BRIGHT_Y0 + 48, 38.0f, 180, 180, 184, bbuf);

    int cy = WM_BRIGHT_CY;
    if (g_press_bright_btn == -1) fill_circle(114, cy, 48, mkcol(51, 51, 51));
    if (g_press_bright_btn ==  1) fill_circle(966, cy, 48, mkcol(51, 51, 51));
    fill_rect(92, cy - 3, 44, 6, mkcol(204, 204, 204));
    fill_rect(944, cy - 3, 44, 6, mkcol(204, 204, 204));
    fill_rect(963, cy - 22, 6, 44, mkcol(204, 204, 204));

    int tx = 190, tw = 700;
    int gh = g_bright_dragging ? 10 : 6;
    fill_rect(tx, cy - gh / 2, tw, gh, mkcol(77, 77, 77));
    int fw = (int)((int64_t)tw * (g_wled - 300) / 3700);
    if (fw < 0) fw = 0;
    if (fw > tw) fw = tw;
    fill_rect(tx, cy - gh / 2, fw, gh, mkcol(255, 255, 255));
    fill_circle(tx + fw, cy, g_bright_dragging ? 18 : 13, mkcol(255, 255, 255));
}

static void draw_volume_overlay_frame(void) {
    if (now_ms() >= g_vol_overlay_until_ms) return;

    fill_rect_alpha(0, 0, g_w, WM_VOL_Y0, 0, 0, 0, 204);
    fill_rect_alpha(0, WM_VOL_Y0, 20, WM_NAV_Y0 - WM_VOL_Y0, 0, 0, 0, 204);
    fill_rect_alpha(1060, WM_VOL_Y0, 20, WM_NAV_Y0 - WM_VOL_Y0, 0, 0, 0, 204);

    fill_rect(20, WM_VOL_Y0, 1040, WM_NAV_Y0 - WM_VOL_Y0, mkcol(0, 0, 0));
    draw_rect_outline(20, WM_VOL_Y0, 1040, WM_NAV_Y0 - WM_VOL_Y0, 2, mkcol(102, 102, 102));

    ttf_draw(65, WM_VOL_Y0 + 96, WM_SZ_L, 255, 255, 255, "Volume");
    if (g_press_vol_btn == 2) fill_circle(990, WM_VOL_Y0 + 72, 44, mkcol(51, 51, 51));
    draw_aa_line(972.0f, (float)(WM_VOL_Y0 + 54), 1008.0f, (float)(WM_VOL_Y0 + 90), 5.0f, 204, 204, 204);
    draw_aa_line(1008.0f, (float)(WM_VOL_Y0 + 54), 972.0f, (float)(WM_VOL_Y0 + 90), 5.0f, 204, 204, 204);
    fill_rect(45, WM_VOL_Y0 + 144, 990, 2, mkcol(51, 51, 51));

    draw_volume_dial_dynamic();

    int by = WM_VOL_BTN_Y;
    if (g_press_vol_btn == -1) fill_circle(225, by, 62, mkcol(51, 51, 51));
    if (g_press_vol_btn ==  1) fill_circle(855, by, 62, mkcol(51, 51, 51));
    uint8_t mc = (g_press_vol_btn == -1) ? 224 : 204;
    uint8_t pc = (g_press_vol_btn ==  1) ? 224 : 204;
    fill_rect(195, by - 4, 60, 8, mkcol(mc, mc, mc));
    fill_rect(825, by - 4, 60, 8, mkcol(pc, pc, pc));
    fill_rect(851, by - 30, 8, 60, mkcol(pc, pc, pc));

    const char *out_name = (g_route == WOS_OUT_BLUETOOTH) ? "Bluetooth Audio" :
                           (g_route == WOS_OUT_HEADPHONE) ? "3.5mm Headphones" : "Speakers";
    ttf_draw_center(540, by - 6, WM_SZ_SS, 204, 204, 204, out_name);
    if (g_route == WOS_OUT_HEADPHONE && g_fir_idx > 0 && g_fir && g_fir->loaded) {
        char fbadge[96];
        snprintf(fbadge, sizeof(fbadge), "AutoEq: %.48s", g_fir_names[g_fir_idx]);
        ttf_draw_center(540, by + 42, 32.0f, WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B, fbadge);
    }

    draw_volume_brightness_bar();
}

/* ===================== Section 5: Scroll Indicator ===================== */
static void draw_scroll_indicator(float scroll_px, float content_px, int top_y, int view_h_px) {
    if (content_px <= (float)view_h_px || g_scroll_bar_alpha <= 0.02f) return;
    int bar_h = (int)((float)view_h_px * ((float)view_h_px / content_px));
    if (bar_h < 72) bar_h = 72;
    float max_scroll = content_px - (float)view_h_px;
    float frac = scroll_px / max_scroll;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    int bar_y = top_y + (int)(frac * (float)(view_h_px - bar_h));
    uint8_t a = (uint8_t)(g_scroll_bar_alpha * 190.0f);
    fill_rect_alpha(1062, bar_y, 9, bar_h, 255, 255, 255, a);
}

/* ===================== Section 6: Dedicated Local Files Library View (y = 208..1770) ===================== */
static float lib_max_scroll_px(void) {
    int count = g_track_count;
    float m = (float)count * (float)WM_ROW_H - (float)(WM_NAV_Y0 - WM_LIST_Y0 - 5);
    return m > 0.0f ? m : 0.0f;
}

/* ===================== Silky-60fps Pre-Rendered Scroll Surface Cache ===================== */
static uint8_t *g_lib_surf = NULL;
static int g_lib_surf_h = 0;
static int g_lib_surf_count = -1;
static int g_lib_surf_cur = -1;
static int g_lib_surf_prs = -2;

static void draw_view_library(void) {
    int count = g_track_count;
    float max_s = lib_max_scroll_px();
    if (g_scroll_lib_px < 0.0f) g_scroll_lib_px = 0.0f;
    if (g_scroll_lib_px > max_s) g_scroll_lib_px = max_s;
    int sc_i = (int)(g_scroll_lib_px + 0.5f);
    int bot = WM_NAV_Y0 - 5;
    int vis_h = bot - WM_LIST_Y0;

    fill_rect(0, WM_HDR_Y1, g_w, WM_LIST_Y0 - WM_HDR_Y1, mkcol(0, 0, 0));
    int ty = SY(114.0f); /* 316 */
    ttf_draw(45, ty, WM_SZ_L, 255, 255, 255, "Local Files");
    char sub[48];
    snprintf(sub, sizeof(sub), "%d tracks on SD", g_track_count);
    ttf_draw_right(1035, ty, WM_SZ_S, 153, 153, 153, sub);
    fill_rect(0, WM_LIST_Y0 - 5, g_w, 5, mkcol(153, 153, 153));

    int cur_sel_idx = !g_playing_ytm ? g_cur_track : -1;
    int total_h = count * WM_ROW_H;
    if (total_h < vis_h) total_h = vis_h;
    if (g_bpp == 32 && count > 0 && count <= 64) {
        if (!g_lib_surf || g_lib_surf_h < total_h) {
            free(g_lib_surf);
            g_lib_surf = (uint8_t *)malloc((size_t)total_h * (size_t)g_line_len);
            g_lib_surf_h = g_lib_surf ? total_h : 0;
            g_lib_surf_count = -1;
        }
        if (g_lib_surf && (g_lib_surf_count != count || g_lib_surf_cur != cur_sel_idx ||
                           g_lib_surf_prs != g_press_list_idx)) {
            uint8_t *saved_fb = g_fb;
            int saved_h = g_h;
            g_fb = g_lib_surf;
            g_h = total_h;
            memset(g_lib_surf, 0, (size_t)total_h * (size_t)g_line_len);
            for (int i = 0; i < count; i++) {
                int y0 = i * WM_ROW_H;
                int y1 = y0 + WM_ROW_H;
                int sel = (i == cur_sel_idx);
                int prs = (g_press_list_idx == i);
                if (prs)      fill_rect(0, y0, g_w, WM_ROW_H, mkcol(51, 51, 51));
                else if (sel) fill_rect(0, y0, g_w, WM_ROW_H, mkcol(25, 25, 25));
                if (sel) fill_tri_right(45, y0 + 86, 18, 11, mkcol(WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B));
                int tx = sel ? 82 : 45;
                ttf_draw_clipped(tx, y0 + 86,  WM_SZ_L, 255, 255, 255, g_tracks[i],  tx, 1035, 0, total_h);
                ttf_draw_clipped(tx, y0 + 146, WM_SZ_M, 152, 152, 152, g_artists[i], tx, 1035, 0, total_h);
                fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
            }
            g_fb = saved_fb;
            g_h = saved_h;
            g_lib_surf_count = count;
            g_lib_surf_cur   = cur_sel_idx;
            g_lib_surf_prs   = g_press_list_idx;
        }
        if (g_lib_surf) {
            if (sc_i + vis_h > total_h) sc_i = total_h - vis_h;
            if (sc_i < 0) sc_i = 0;
            memcpy(g_fb + (size_t)WM_LIST_Y0 * g_line_len,
                   g_lib_surf + (size_t)sc_i * g_line_len,
                   (size_t)vis_h * g_line_len);
            fill_rect(0, bot, g_w, 5, mkcol(153, 153, 153));
            draw_scroll_indicator(g_scroll_lib_px, (float)count * (float)WM_ROW_H, WM_LIST_Y0, vis_h);
            return;
        }
    }

    fill_rect(0, WM_LIST_Y0, g_w, vis_h, mkcol(0, 0, 0));
    for (int i = 0; i < count; i++) {
        int y0 = WM_LIST_Y0 + i * WM_ROW_H - sc_i;
        int y1 = y0 + WM_ROW_H;
        if (y1 <= WM_LIST_Y0 || y0 >= bot) continue;
        int sel = (i == cur_sel_idx);
        int prs = (g_press_list_idx == i);
        int ry0 = y0 < WM_LIST_Y0 ? WM_LIST_Y0 : y0;
        int ry1 = y1 > bot ? bot : y1;
        if (prs)      fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(51, 51, 51));
        else if (sel) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(25, 25, 25));
        if (sel && y0 + 88 >= WM_LIST_Y0 && y0 + 88 < bot) {
            fill_tri_right(45, y0 + 86, 18, 11, mkcol(WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B));
        }
        int tx = sel ? 82 : 45;
        ttf_draw_clipped(tx, y0 + 86,  WM_SZ_L, 255, 255, 255, g_tracks[i],  tx, 1035, WM_LIST_Y0, bot);
        ttf_draw_clipped(tx, y0 + 146, WM_SZ_M, 152, 152, 152, g_artists[i], tx, 1035, WM_LIST_Y0, bot);
        if (y1 - 2 >= WM_LIST_Y0 && y1 <= bot) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
    }
    fill_rect(0, bot, g_w, 5, mkcol(153, 153, 153));
    draw_scroll_indicator(g_scroll_lib_px, (float)count * (float)WM_ROW_H, WM_LIST_Y0, vis_h);
}

/* ===================== Section 6.5: Authentic YouTube Music App UI (g_view = 5) ===================== */
#define WM_YTM_TOP_Y0    WM_HDR_Y1 /* 208 */
#define WM_YTM_TOP_Y1    326       /* Clean 118px YouTube Music App Bar (Logo + Search + Account) */
#define WM_YTM_SEARCH_Y0 220       /* Rounded Pill Search Bar inside App Bar when searching */
#define WM_YTM_SEARCH_Y1 314
#define WM_YTM_LIST_Y0   326       /* Scrollable Dynamic Shelves / Track List starts right under App Bar! */
#define WM_YTM_BTAB_H    114       /* Authentic 4-Button Bottom YouTube Music Tab Bar (ホーム|検索|アップロード|履歴) */
#define WM_YTM_BTAB_Y0   (WM_NAV_Y0 - WM_YTM_BTAB_H) /* 1662 */
#define WM_YTM_MINI_H    148       /* Floating YouTube Music Mini-Player directly above Bottom Tab Bar */
#define WM_YTM_SH_HDR_H  112
#define WM_YTM_SD_CELL   320       /* Keep 3x3 SpeedDial proportions (user loves top Quick Picks!) */
#define WM_YTM_SD_GAP    16
#define WM_YTM_TRK_H     186       /* Large, crisp YouTube Music song row height */
#define WM_YTM_BIG_W     482
#define WM_YTM_BIG_H     612

static float g_scroll_ytm_px = 0.0f;
static int g_ytm_sd_page = 0;      /* Current horizontal swipe page (0..2) of 3x3 SpeedDial grid! */
static uint8_t *g_ytm_surf = NULL;
static int g_ytm_surf_h = 0;
static int g_ytm_surf_count = -1;
static int g_ytm_surf_cur = -1;
static int g_ytm_surf_prs = -2;
static int g_ytm_surf_gen = -1;
static int g_ytm_surf_tgen = -1;
static int g_ytm_surf_tab = -1;
static int g_ytm_surf_sdpage = -1;

static inline int ytm_has_mini_player(void) {
    return (g_playing_ytm || g_track_count > 0) ? 1 : 0;
}

static inline int ytm_list_bottom_y(void) {
    return ytm_has_mini_player() ? (WM_YTM_BTAB_Y0 - WM_YTM_MINI_H) : WM_YTM_BTAB_Y0;
}

static int ytm_sd_page_count(void) {
    if (g_ytm.active_tab != 0 || g_ytm.shelf_count <= 0 || g_ytm.shelves[0].layout_type != 0) return 1;
    int c = g_ytm.shelves[0].count;
    int p = (c + 8) / 9;
    if (p < 1) p = 1;
    if (p > 3) p = 3;
    return p;
}

static int ytm_shelf_height(const ytm_shelf_t *sh) {
    if (sh->count <= 0) return 0;
    if (sh->layout_type == 0) {
        int page_items = (sh->count > 9) ? 9 : sh->count;
        int rows = (page_items + 2) / 3;
        return 18 + rows * (WM_YTM_SD_CELL + WM_YTM_SD_GAP) + 64; /* 3x3 SpeedDial page + tappable swipe dots */
    } else if (sh->layout_type == 2) {
        int rows = (sh->count + 1) / 2;
        return WM_YTM_SH_HDR_H + rows * WM_YTM_BIG_H + 28;
    }
    return WM_YTM_SH_HDR_H + sh->count * WM_YTM_TRK_H + 34;
}

static int ytm_use_dynamic_shelves(void) {
    return (g_ytm.active_tab == 0 && g_ytm.shelf_count > 0) ? 1 : 0;
}

/* Returns 1 if screen y lies inside the swipeable 3x3 SpeedDial shelf (including its dots) */
static int ytm_is_in_speeddial(int y) {
    if (!ytm_use_dynamic_shelves() || g_ytm.shelves[0].layout_type != 0) return 0;
    if (y < WM_YTM_LIST_Y0 || y >= ytm_list_bottom_y()) return 0;
    int cy = (int)((float)(y - WM_YTM_LIST_Y0) + g_scroll_ytm_px);
    int sh_h = ytm_shelf_height(&g_ytm.shelves[0]);
    return (cy >= 0 && cy < sh_h) ? 1 : 0;
}

/* Tap directly on the pagination dots below 3x3 SpeedDial -> switch page! Returns 1 if handled. */
static int ytm_try_tap_sd_dots(int x, int y) {
    if (!ytm_use_dynamic_shelves() || g_ytm.shelves[0].layout_type != 0) return 0;
    int pages = ytm_sd_page_count();
    if (pages <= 1) return 0;
    int cy = (int)((float)(y - WM_YTM_LIST_Y0) + g_scroll_ytm_px);
    int sh_h = ytm_shelf_height(&g_ytm.shelves[0]);
    if (cy >= sh_h - 68 && cy <= sh_h + 12 && x >= 380 && x <= 700) {
        int np = (x < 495) ? 0 : ((x > 585 && pages >= 3) ? 2 : 1);
        if (np >= pages) np = pages - 1;
        g_ytm_sd_page = np;
        return 1;
    }
    return 0;
}

static int ytm_content_total_h(void) {
    if (g_ytm.item_count <= 0) return 0;
    if (ytm_use_dynamic_shelves()) {
        int th = 0;
        for (int s = 0; s < g_ytm.shelf_count; s++) th += ytm_shelf_height(&g_ytm.shelves[s]);
        return th + 28;
    }
    return g_ytm.item_count * WM_YTM_TRK_H + 28;
}

static float ytm_max_scroll_px(void) {
    float m = (float)ytm_content_total_h() - (float)(ytm_list_bottom_y() - WM_YTM_LIST_Y0);
    return m > 0.0f ? m : 0.0f;
}

/* Exact hit-test for dynamic shelves (Paged 3x3 SpeedDial, Large Track List, 2-Col Big Cards + "すべて再生" button!) */
static int ytm_hit_test_item(int x, int y) {
    if (y < WM_YTM_LIST_Y0 || y >= ytm_list_bottom_y() || g_ytm.item_count <= 0) return -1;
    int cy = (int)((float)(y - WM_YTM_LIST_Y0) + g_scroll_ytm_px);
    if (ytm_use_dynamic_shelves()) {
        int sy = 0;
        for (int s = 0; s < g_ytm.shelf_count; s++) {
            const ytm_shelf_t *sh = &g_ytm.shelves[s];
            int sh_h = ytm_shelf_height(sh);
            int hdr_h = (sh->layout_type == 0) ? 18 : WM_YTM_SH_HDR_H;
            /* Tap on right-side "すべて再生" pill in shelf header plays first song of that shelf! */
            if (sh->layout_type != 0 && cy >= sy && cy < sy + hdr_h && x >= 750 && sh->count > 0) {
                return sh->start_idx;
            }
            if (cy >= sy + hdr_h && cy < sy + sh_h) {
                int ly = cy - (sy + hdr_h);
                if (sh->layout_type == 0) {
                    int page_items = (sh->count > 9) ? 9 : sh->count;
                    int rows = (page_items + 2) / 3;
                    int grid_h = rows * (WM_YTM_SD_CELL + WM_YTM_SD_GAP);
                    if (ly >= grid_h) return -1; /* Pagination dots region */
                    int pages = ytm_sd_page_count();
                    int pg = g_ytm_sd_page;
                    if (pg < 0) pg = 0;
                    if (pg >= pages) pg = pages - 1;
                    int row = ly / (WM_YTM_SD_CELL + WM_YTM_SD_GAP);
                    int col = (x - 44) / (WM_YTM_SD_CELL + WM_YTM_SD_GAP);
                    if (col < 0) col = 0;
                    if (col > 2) col = 2;
                    int rel = pg * 9 + row * 3 + col;
                    if (rel >= 0 && rel < sh->count) return sh->start_idx + rel;
                } else if (sh->layout_type == 2) {
                    int row = ly / WM_YTM_BIG_H;
                    int col = (x < 540) ? 0 : 1;
                    int rel = row * 2 + col;
                    if (rel >= 0 && rel < sh->count) return sh->start_idx + rel;
                } else {
                    int rel = ly / WM_YTM_TRK_H;
                    if (rel >= 0 && rel < sh->count) return sh->start_idx + rel;
                }
                return -1;
            }
            sy += sh_h;
        }
        return -1;
    }
    int idx = cy / WM_YTM_TRK_H;
    return (idx >= 0 && idx < g_ytm.item_count) ? idx : -1;
}

/* Rounded-corner center-crop square thumbnail blitter (exact iOS/Android YouTube Music look!) */
static void blit_ytm_thumb_rounded(int dst_x, int dst_y, int dst_sz, int rad, int item_idx) {
    uint8_t *rgb = NULL;
    int sw = 0, sh = 0;
    if (item_idx >= 0 && item_idx < YTM_MAX_ITEMS) {
        rgb = g_ytm.thumb_rgb[item_idx];
        sw  = g_ytm.thumb_w[item_idx];
        sh  = g_ytm.thumb_h[item_idx];
    }
    if (!rgb || sw <= 0 || sh <= 0) {
        fill_rounded_rect(dst_x, dst_y, dst_sz, dst_sz, rad, mkcol(28, 28, 34));
        fill_circle(dst_x + dst_sz / 2, dst_y + dst_sz / 2, dst_sz / 7, mkcol(52, 52, 60));
        fill_tri_right(dst_x + dst_sz / 2 - dst_sz / 20, dst_y + dst_sz / 2, dst_sz / 10, dst_sz / 12, mkcol(155, 155, 165));
        return;
    }
    int crop_sz = (sw < sh) ? sw : sh;
    int cx0 = (sw - crop_sz) / 2;
    int cy0 = (sh - crop_sz) / 2;
    int rr = rad * rad;
    for (int j = 0; j < dst_sz; j++) {
        int py = dst_y + j;
        if (py < 0 || py >= g_h) continue;
        int inset = 0;
        if (j < rad) {
            int dy = rad - j;
            inset = rad - (int)sqrtf((float)(rr - dy * dy));
        } else if (j >= dst_sz - rad) {
            int dy = j - (dst_sz - 1 - rad);
            inset = rad - (int)sqrtf((float)(rr - dy * dy));
        }
        int sy = cy0 + (j * crop_sz) / dst_sz;
        if (sy >= sh) sy = sh - 1;
        const uint8_t *srow = rgb + (size_t)sy * (size_t)sw * 3;
        uint32_t *drow = (uint32_t *)(g_fb + (size_t)py * g_line_len) + dst_x;
        for (int i = inset; i < dst_sz - inset; i++) {
            int px = dst_x + i;
            if (px < 0 || px >= g_w) continue;
            int sx = cx0 + (i * crop_sz) / dst_sz;
            if (sx >= sw) sx = sw - 1;
            const uint8_t *sp = srow + sx * 3;
            drow[i] = mkcol(sp[0], sp[1], sp[2]);
        }
    }
}

/* Smooth bottom vertical gradient scrim for 3x3 SpeedDial tiles (matches real YTM app!) */
static void fill_rounded_bottom_scrim(int x, int y, int sz, int rad, int scrim_h, int max_alpha) {
    int rr = rad * rad;
    int j0 = sz - scrim_h;
    if (j0 < 0) j0 = 0;
    for (int j = j0; j < sz; j++) {
        int py = y + j;
        if (py < 0 || py >= g_h) continue;
        int t = j - j0;
        int a = (t * t * max_alpha) / (scrim_h * scrim_h);
        if (a <= 0) continue;
        if (a > 240) a = 240;
        int inv = 255 - a;
        int inset = 0;
        if (j >= sz - rad) {
            int dy = j - (sz - 1 - rad);
            inset = rad - (int)sqrtf((float)(rr - dy * dy));
        }
        uint32_t *drow = (uint32_t *)(g_fb + (size_t)py * g_line_len) + x;
        for (int i = inset; i < sz - inset; i++) {
            int px = x + i;
            if (px < 0 || px >= g_w) continue;
            uint32_t p = drow[i];
            uint8_t pr = (uint8_t)(((p >> 16) & 0xFF) * inv / 255);
            uint8_t pg = (uint8_t)(((p >> 8)  & 0xFF) * inv / 255);
            uint8_t pb = (uint8_t)((p & 0xFF) * inv / 255);
            drow[i] = mkcol(pr, pg, pb);
        }
    }
}

/* Authentic 4-Button Bottom YouTube Music Tab Bar: [ ホーム | 検索 | アップロード | 履歴 ] */
static void draw_ytm_bottom_tabs(void) {
    int by = WM_YTM_BTAB_Y0;
    fill_rect(0, by, g_w, WM_YTM_BTAB_H, mkcol(18, 18, 22));
    fill_rect(0, by, g_w, 2, mkcol(42, 42, 48));
    const int tab_ids[4]   = { 0, 3, 5, 4 };
    const char *tab_lbl[4] = { "ホーム", "検索", "アップロード", "履歴" };
    for (int i = 0; i < 4; i++) {
        int cx = i * 270 + 135;
        int act = (g_ytm.active_tab == tab_ids[i]);
        uint8_t c = act ? 255 : 148;
        int iy = by + 40;
        if (act) fill_rounded_rect(cx - 56, by + 2, 112, 5, 2, mkcol(255, 255, 255));
        if (i == 0) {
            /* Home House Icon */
            draw_aa_line((float)cx, (float)(iy - 18), (float)(cx - 20), (float)(iy - 1), 3.8f, c, c, c);
            draw_aa_line((float)cx, (float)(iy - 18), (float)(cx + 20), (float)(iy - 1), 3.8f, c, c, c);
            draw_aa_line((float)(cx - 15), (float)(iy - 2), (float)(cx - 15), (float)(iy + 17), 3.8f, c, c, c);
            draw_aa_line((float)(cx + 15), (float)(iy - 2), (float)(cx + 15), (float)(iy + 17), 3.8f, c, c, c);
            draw_aa_line((float)(cx - 15), (float)(iy + 17), (float)(cx + 15), (float)(iy + 17), 3.8f, c, c, c);
        } else if (i == 1) {
            /* Search Magnifier Icon */
            draw_aa_ring(cx - 4, iy - 3, 14.0f, 3.6f, c, c, c);
            draw_aa_line((float)(cx + 6), (float)(iy + 7), (float)(cx + 18), (float)(iy + 19), 4.0f, c, c, c);
        } else if (i == 2) {
            /* Upload Arrow + Tray Icon */
            draw_aa_line((float)cx, (float)(iy - 17), (float)cx, (float)(iy + 8), 3.8f, c, c, c);
            draw_aa_line((float)cx, (float)(iy - 17), (float)(cx - 12), (float)(iy - 5), 3.8f, c, c, c);
            draw_aa_line((float)cx, (float)(iy - 17), (float)(cx + 12), (float)(iy - 5), 3.8f, c, c, c);
            draw_aa_line((float)(cx - 18), (float)(iy + 8), (float)(cx - 18), (float)(iy + 17), 3.6f, c, c, c);
            draw_aa_line((float)(cx + 18), (float)(iy + 8), (float)(cx + 18), (float)(iy + 17), 3.6f, c, c, c);
            draw_aa_line((float)(cx - 18), (float)(iy + 17), (float)(cx + 18), (float)(iy + 17), 3.6f, c, c, c);
        } else {
            /* History Clock Icon */
            draw_aa_ring(cx, iy, 17.0f, 3.4f, c, c, c);
            draw_aa_line((float)cx, (float)iy, (float)cx, (float)(iy - 10), 3.4f, c, c, c);
            draw_aa_line((float)cx, (float)iy, (float)(cx + 9), (float)(iy + 5), 3.4f, c, c, c);
        }
        ttf_draw_center(cx, by + 96, 26.0f, c, c, c, tab_lbl[i]);
    }
    fill_rect(0, WM_NAV_Y0 - 2, g_w, 2, mkcol(42, 42, 48));
}

static void draw_ytm_mini_player(void) {
    draw_ytm_bottom_tabs();
    if (!ytm_has_mini_player()) return;
    int my = WM_YTM_BTAB_Y0 - WM_YTM_MINI_H;
    /* Elevated #1E1E22 YouTube Music Mini-Player directly above Bottom Tab Bar! */
    fill_rect(0, my, g_w, WM_YTM_MINI_H, mkcol(30, 30, 35));
    /* Top 5px Live Playback Progress Bar */
    fill_rect(0, my, g_w, 5, mkcol(62, 62, 70));
    if (g_duration_sec > 0) {
        int pw = (int)((int64_t)g_w * g_progress_sec / g_duration_sec);
        if (pw < 0) pw = 0;
        if (pw > g_w) pw = g_w;
        fill_rect(0, my, pw, 5, mkcol(255, 255, 255));
    }
    /* Rounded 108x108 Live Jacket Thumbnail on Left */
    int ax = 28, ay = my + 22, asz = 108, arad = 12;
    if (g_art_rgb && g_art_w > 0 && g_art_h > 0) {
        int sw = g_art_w, sh = g_art_h;
        int crop = (sw < sh) ? sw : sh;
        int cx0 = (sw - crop) / 2, cy0 = (sh - crop) / 2;
        int rr = arad * arad;
        for (int j = 0; j < asz; j++) {
            int py = ay + j;
            int inset = 0;
            if (j < arad) { int dy = arad - j; inset = arad - (int)sqrtf((float)(rr - dy * dy)); }
            else if (j >= asz - arad) { int dy = j - (asz - 1 - arad); inset = arad - (int)sqrtf((float)(rr - dy * dy)); }
            int sy = cy0 + (j * crop) / asz;
            if (sy >= sh) sy = sh - 1;
            const uint8_t *srow = g_art_rgb + (size_t)sy * (size_t)sw * 3;
            uint32_t *drow = (uint32_t *)(g_fb + (size_t)py * g_line_len) + ax;
            for (int i = inset; i < asz - inset; i++) {
                int sx = cx0 + (i * crop) / asz;
                if (sx >= sw) sx = sw - 1;
                const uint8_t *sp = srow + sx * 3;
                drow[i] = mkcol(sp[0], sp[1], sp[2]);
            }
        }
    } else {
        fill_rounded_rect(ax, ay, asz, asz, arad, mkcol(44, 44, 52));
        fill_tri_right(ax + 42, ay + 54, 22, 15, mkcol(170, 170, 178));
    }
    /* Current Title & Artist (Large 42px / 34px — Tap -> Kurogane Now Playing!) */
    const char *mtitle = g_playing_ytm ? g_ytm.stream_title :
                         (g_track_count > 0 ? g_tracks[g_cur_track] : "KuroganeOS");
    const char *martist = g_playing_ytm ? g_ytm.stream_artist :
                          (g_track_count > 0 ? g_artists[g_cur_track] : "");
    ttf_draw_clipped(160, my + 66,  42.0f, 255, 255, 255, mtitle,  160, 820, my, WM_YTM_BTAB_Y0);
    ttf_draw_clipped(160, my + 118, 34.0f, 174, 174, 182, martist, 160, 820, my, WM_YTM_BTAB_Y0);

    /* Large Play/Pause Button (x = 835..955) */
    int pcx = 895, pcy = my + 76;
    if (g_playing) {
        fill_rect(pcx - 16, pcy - 22, 11, 44, mkcol(255, 255, 255));
        fill_rect(pcx + 5,  pcy - 22, 11, 44, mkcol(255, 255, 255));
    } else {
        fill_tri_right(pcx - 15, pcy, 34, 23, mkcol(255, 255, 255));
    }
    /* Large Next Track Button (x = 955..1075) */
    int ncx = 1012, ncy = my + 76;
    fill_tri_right(ncx - 20, ncy, 26, 18, mkcol(228, 228, 236));
    fill_rect(ncx + 12, ncy - 18, 7, 36, mkcol(228, 228, 236));
}

static void draw_ytm_qr_modal(void) {
    fill_rect_alpha(0, WM_HDR_Y1, g_w, WM_BODY_H, 0, 0, 0, 215);
    int mx = 75, my = 250, mw = g_w - 150, mh = 1440;
    fill_rounded_rect(mx, my, mw, mh, 28, mkcol(18, 18, 22));
    draw_rounded_outline(mx, my, mw, mh, 28, 2, mkcol(80, 80, 88));

    ttf_draw_center(g_w / 2, my + 86, WM_SZ_L, 255, 255, 255, "YouTube Music QR Login");
    ttf_draw_center(g_w / 2, my + 144, WM_SZ_SS, 175, 175, 182, "Smartphone camera -> Sign in with Google");

    int qbox = 600;
    int qx = (g_w - qbox) / 2;
    int qy = my + 200;
    fill_rounded_rect(qx, qy, qbox, qbox, 20, mkcol(255, 255, 255));

    if (g_ytm.qr_ready && g_ytm.qr_size > 0) {
        int qsz = g_ytm.qr_size;
        int pad = 44;
        int cell = (qbox - pad * 2) / qsz;
        if (cell < 2) cell = 2;
        int total_px = cell * qsz;
        int ox = qx + (qbox - total_px) / 2;
        int oy = qy + (qbox - total_px) / 2;
        uint32_t blk = mkcol(0, 0, 0);
        for (int r = 0; r < qsz; r++) {
            for (int c = 0; c < qsz; c++) {
                if (qrcodegen_getModule(g_ytm.qr_modules, c, r)) {
                    fill_rect(ox + c * cell, oy + r * cell, cell, cell, blk);
                }
            }
        }
    } else {
        ttf_draw_center(g_w / 2, qy + qbox / 2, WM_SZ_M, 40, 40, 44, "Generating QR...");
    }

    if (g_ytm.qr_user_code[0]) {
        ttf_draw_center(g_w / 2, qy + qbox + 88, WM_SZ_SS, 160, 160, 168, "google.com/device");
        ttf_draw_center(g_w / 2, qy + qbox + 178, 72.0f, WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B, g_ytm.qr_user_code);
    }
    ttf_draw_center(g_w / 2, qy + qbox + 265, WM_SZ_S, 220, 220, 226, g_ytm.qr_status);

    int phase = (int)((now_ms() / 400ULL) % 3ULL);
    for (int d = 0; d < 3; d++) {
        int dx = (g_w / 2) + (d - 1) * 44;
        int dy = qy + qbox + 335;
        fill_circle(dx, dy, (d == phase) ? 11 : 8,
                    (d == phase) ? mkcol(WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B) : mkcol(80, 80, 88));
    }

    int bx = 290, by = 1525, bw = 500, bh = 104;
    fill_rounded_rect(bx, by, bw, bh, 52, mkcol(42, 42, 48));
    draw_rounded_outline(bx, by, bw, bh, 52, 2, mkcol(120, 120, 128));
    ttf_draw_center(g_w / 2, by + 68, WM_SZ_M, 255, 255, 255, "Cancel");
}

static void draw_view_ytm(void) {
    int count = g_ytm.item_count;
    float max_s = ytm_max_scroll_px();
    if (g_scroll_ytm_px < 0.0f) g_scroll_ytm_px = 0.0f;
    if (g_scroll_ytm_px > max_s) g_scroll_ytm_px = max_s;
    int sc_i = (int)(g_scroll_ytm_px + 0.5f);
    int bot = ytm_list_bottom_y();
    int vis_h = bot - WM_YTM_LIST_Y0;

    /* 1. Ambient YouTube Music Atmospheric Top Gradient (#161B26 -> #030303 OLED Black) */
    for (int py = WM_YTM_TOP_Y0; py < WM_YTM_LIST_Y0; py++) {
        int t = py - WM_YTM_TOP_Y0;
        int span = WM_YTM_LIST_Y0 - WM_YTM_TOP_Y0;
        int r = 20 - (17 * t) / span;
        int g = 25 - (22 * t) / span;
        int b = 36 - (33 * t) / span;
        fill_rect(0, py, g_w, 1, mkcol((uint8_t)r, (uint8_t)g, (uint8_t)b));
    }

    /* 2. Authentic Sleek Top App Bar (y = 208..330): Larger Logo/Icons OR Active Rounded Pill Search Bar! */
    int kbd_searching = (g_kbd.active && g_kbd_target == 3);
    if (kbd_searching) {
        fill_rounded_rect(36, WM_YTM_SEARCH_Y0, 1008, WM_YTM_SEARCH_Y1 - WM_YTM_SEARCH_Y0, 47, mkcol(36, 36, 42));
        draw_rounded_outline(36, WM_YTM_SEARCH_Y0, 1008, WM_YTM_SEARCH_Y1 - WM_YTM_SEARCH_Y0, 47, 2, mkcol(105, 105, 118));
        /* Back Arrow (x = 36..122) */
        draw_aa_line(72.0f, 269.0f, 94.0f, 249.0f, 4.5f, 230, 230, 238);
        draw_aa_line(72.0f, 269.0f, 94.0f, 289.0f, 4.5f, 230, 230, 238);
        draw_aa_line(74.0f, 269.0f, 110.0f, 269.0f, 4.5f, 230, 230, 238);
        char sdisp[140];
        snprintf(sdisp, sizeof(sdisp), "%s|", g_kbd.buf);
        ttf_draw_clipped(134, 288, 44.0f, 255, 255, 255, sdisp, 134, 940, WM_YTM_SEARCH_Y0, WM_YTM_SEARCH_Y1);
        /* Clear (x) Button (x = 940..1044) */
        ttf_draw_center(992, 288, 48.0f, 208, 208, 216, "×");
    } else {
        /* Larger Authentic YouTube Music Red Circle + White Inner Ring + White Play Triangle + Bold "Music" */
        fill_circle(78, 269, 34, mkcol(255, 0, 51));
        draw_aa_ring(78, 269, 21.0f, 2.6f, 255, 255, 255);
        fill_tri_right(71, 269, 19, 12, mkcol(255, 255, 255));
        ttf_draw(130, 290, 58.0f, 255, 255, 255, "Music");

        /* Right-side Larger Search Icon Button (x = 780..920) */
        draw_aa_ring(858, 263, 20.0f, 4.2f, 245, 245, 250);
        draw_aa_line(872.0f, 277.0f, 890.0f, 295.0f, 4.8f, 245, 245, 250);

        /* Right-side Larger Account / Premium Avatar Circle (x = 925..1044, tap for QR Login) */
        fill_circle(990, 269, 36, g_ytm.is_premium ? mkcol(34, 78, 52) : mkcol(54, 46, 26));
        draw_aa_ring(990, 269, 36.0f, 3.4f,
                     g_ytm.is_premium ? 110 : WM_COL_GOLD_R,
                     g_ytm.is_premium ? 235 : WM_COL_GOLD_G,
                     g_ytm.is_premium ? 150 : WM_COL_GOLD_B);
        ttf_draw_center(990, 284, 32.0f, 255, 255, 255, g_ytm.is_premium ? "P" : "QR");
    }

    /* 4. Authentic OLED Black Scrollable Dynamic Shelves & Compact Track Lists (60fps Surface Cache!) */
    if (count == 0) {
        fill_rect(0, WM_YTM_LIST_Y0, g_w, vis_h, mkcol(3, 3, 3));
        const char *empty_msg = g_ytm.busy ? "YouTube Music を読み込み中..." :
                                (g_ytm.active_tab == 5 ? "アップロード済みの曲が見つかりません" :
                                 g_ytm.active_tab == 4 ? "再生・閲覧履歴がまだありません" : g_ytm.status);
        ttf_draw_center(g_w / 2, WM_YTM_LIST_Y0 + 260, WM_SZ_M, 190, 190, 198, empty_msg);
        ttf_draw_center(g_w / 2, WM_YTM_LIST_Y0 + 336, WM_SZ_SS, 126, 126, 136, "下のタブ（ホーム・検索・アップロード・履歴）から選べます");
        draw_ytm_mini_player();
        return;
    }

    int cur_sel_idx = g_playing_ytm ? g_ytm.playing_ytm_idx : -1;
    int dyn_shelves = ytm_use_dynamic_shelves();
    int total_h = ytm_content_total_h();
    if (total_h < vis_h) total_h = vis_h;
    if (g_bpp == 32 && count > 0 && count <= YTM_MAX_ITEMS) {
        if (!g_ytm_surf || g_ytm_surf_h < total_h) {
            free(g_ytm_surf);
            g_ytm_surf = (uint8_t *)malloc((size_t)total_h * (size_t)g_line_len);
            g_ytm_surf_h = g_ytm_surf ? total_h : 0;
            g_ytm_surf_count = -1;
        }
        if (g_ytm_surf && (g_ytm_surf_count != count || g_ytm_surf_cur != cur_sel_idx ||
                           g_ytm_surf_prs != g_press_list_idx || g_ytm_surf_gen != g_ytm.list_gen ||
                           g_ytm_surf_tgen != g_ytm.thumb_gen || g_ytm_surf_tab != g_ytm.active_tab ||
                           g_ytm_surf_sdpage != g_ytm_sd_page)) {
            uint8_t *saved_fb = g_fb;
            int saved_h = g_h;
            g_fb = g_ytm_surf;
            g_h = total_h;
            /* Pure #030303 YouTube Music OLED Dark Canvas */
            fill_rect(0, 0, g_w, total_h, mkcol(3, 3, 3));

            pthread_mutex_lock(&g_ytm_mtx);
            if (dyn_shelves) {
                int sy = 0;
                for (int s = 0; s < g_ytm.shelf_count; s++) {
                    const ytm_shelf_t *sh = &g_ytm.shelves[s];
                    if (sh->count <= 0) continue;

                    if (sh->layout_type == 0) {
                        /* Horizontal-Swipeable 3x3 SpeedDial Rounded Grid (Up to 3 Pages x 9 Songs!) */
                        int pages = ytm_sd_page_count();
                        if (g_ytm_sd_page < 0) g_ytm_sd_page = 0;
                        if (g_ytm_sd_page >= pages) g_ytm_sd_page = pages - 1;
                        int page_start = g_ytm_sd_page * 9;
                        int page_cnt = sh->count - page_start;
                        if (page_cnt > 9) page_cnt = 9;
                        if (page_cnt < 0) page_cnt = 0;
                        int cy0 = sy + 18;
                        for (int k = 0; k < page_cnt; k++) {
                            int idx = sh->start_idx + page_start + k;
                            int row = k / 3, col = k % 3;
                            int tx = 44 + col * (WM_YTM_SD_CELL + WM_YTM_SD_GAP);
                            int ty = cy0 + row * (WM_YTM_SD_CELL + WM_YTM_SD_GAP);
                            int sel = (idx == cur_sel_idx);
                            int prs = (g_press_list_idx == idx);
                            blit_ytm_thumb_rounded(tx, ty, WM_YTM_SD_CELL, 20, idx);
                            fill_rounded_bottom_scrim(tx, ty, WM_YTM_SD_CELL, 20, 114, 228);
                            if (prs) fill_rect_alpha(tx + 4, ty + 4, WM_YTM_SD_CELL - 8, WM_YTM_SD_CELL - 8, 255, 255, 255, 42);
                            if (sel) draw_rounded_outline(tx, ty, WM_YTM_SD_CELL, WM_YTM_SD_CELL, 20, 5, mkcol(255, 255, 255));
                            ttf_draw_clipped(tx + 14, ty + WM_YTM_SD_CELL - 20, 34.0f, 255, 255, 255,
                                             g_ytm.items[idx].title, tx + 12, tx + WM_YTM_SD_CELL - 12, 0, total_h);
                        }
                        /* Interactive Pagination Dots (move smoothly on horizontal swipe!) */
                        int max_rows = ((sh->count > 9 ? 9 : sh->count) + 2) / 3;
                        int dy = cy0 + max_rows * (WM_YTM_SD_CELL + WM_YTM_SD_GAP) + 22;
                        int dot_gap = 38;
                        int dx0 = 540 - ((pages - 1) * dot_gap) / 2;
                        for (int p = 0; p < pages; p++) {
                            int act = (p == g_ytm_sd_page);
                            fill_circle(dx0 + p * dot_gap, dy, act ? 10 : 8,
                                        act ? mkcol(255, 255, 255) : mkcol(84, 84, 94));
                        }
                    } else {
                        /* Larger Bold Shelf Header (58px) + Outlined Pill "すべて再生" Button (274x70, 34px) */
                        ttf_draw_clipped(40, sy + 76, 58.0f, 255, 255, 255, sh->title, 40, 750, 0, total_h);
                        draw_rounded_outline(768, sy + 22, 274, 70, 35, 2, mkcol(92, 92, 102));
                        ttf_draw_center(905, sy + 70, 34.0f, 245, 245, 250, "すべて再生");
                        int cy0 = sy + WM_YTM_SH_HDR_H;

                        if (sh->layout_type == 2) {
                            /* 2-Column Rounded Large Jacket Cards (Larger 42px / 34px text!) */
                            for (int k = 0; k < sh->count; k++) {
                                int idx = sh->start_idx + k;
                                int row = k / 2, col = k % 2;
                                int cx = (col == 0) ? 42 : 556;
                                int cy = cy0 + row * WM_YTM_BIG_H;
                                int sel = (idx == cur_sel_idx);
                                int prs = (g_press_list_idx == idx);
                                int art_sz = 466;
                                int ax = cx + (WM_YTM_BIG_W - art_sz) / 2;
                                if (prs) fill_rounded_rect(ax - 8, cy - 6, art_sz + 16, WM_YTM_BIG_H - 12, 22, mkcol(34, 34, 40));
                                blit_ytm_thumb_rounded(ax, cy + 4, art_sz, 18, idx);
                                if (sel) draw_rounded_outline(ax, cy + 4, art_sz, art_sz, 18, 4, mkcol(255, 255, 255));
                                ttf_draw_clipped(ax + 2, cy + art_sz + 52, 42.0f,
                                                 sel ? WM_COL_GOLD_R : 255, sel ? WM_COL_GOLD_G : 255, sel ? WM_COL_GOLD_B : 255,
                                                 g_ytm.items[idx].title, ax, ax + art_sz, 0, total_h);
                                ttf_draw_clipped(ax + 2, cy + art_sz + 100, 34.0f, 170, 170, 178,
                                                 g_ytm.items[idx].artist, ax, ax + art_sz, 0, total_h);
                            }
                        } else {
                            /* Larger Airy YouTube Music Track Rows (154x154 Thumb, 46px Title, 36px Artist!) */
                            for (int k = 0; k < sh->count; k++) {
                                int idx = sh->start_idx + k;
                                int y0 = cy0 + k * WM_YTM_TRK_H;
                                int sel = (idx == cur_sel_idx);
                                int prs = (g_press_list_idx == idx);
                                if (prs)      fill_rounded_rect(18, y0 + 4, g_w - 36, WM_YTM_TRK_H - 8, 18, mkcol(42, 42, 48));
                                else if (sel) fill_rounded_rect(18, y0 + 4, g_w - 36, WM_YTM_TRK_H - 8, 18, mkcol(22, 22, 26));
                                int th_sz = 154;
                                int th_y = y0 + (WM_YTM_TRK_H - th_sz) / 2;
                                blit_ytm_thumb_rounded(40, th_y, th_sz, 16, idx);
                                if (sel) {
                                    fill_rect_alpha(40, th_y, th_sz, th_sz, 0, 0, 0, 125);
                                    fill_rect(40 + 50, th_y + 78, 12, 40, mkcol(255, 255, 255));
                                    fill_rect(40 + 71, th_y + 46, 12, 72, mkcol(255, 255, 255));
                                    fill_rect(40 + 92, th_y + 64, 12, 54, mkcol(255, 255, 255));
                                }
                                int tx = 220;
                                ttf_draw_clipped(tx, y0 + 84,  46.0f, sel ? WM_COL_GOLD_R : 255, sel ? WM_COL_GOLD_G : 255, sel ? WM_COL_GOLD_B : 255,
                                                 g_ytm.items[idx].title,  tx, 976, 0, total_h);
                                ttf_draw_clipped(tx, y0 + 140, 36.0f, 172, 172, 180,
                                                 g_ytm.items[idx].artist, tx, 976, 0, total_h);
                                fill_circle(1022, y0 + 71, 5, mkcol(160, 160, 168));
                                fill_circle(1022, y0 + 93, 5, mkcol(160, 160, 168));
                                fill_circle(1022, y0 + 115, 5, mkcol(160, 160, 168));
                            }
                        }
                    }
                    sy += ytm_shelf_height(sh);
                }
            } else {
                /* Larger Rounded Thumbnail Track Rows for Liked / Charts / Search Results */
                for (int i = 0; i < count; i++) {
                    int y0 = i * WM_YTM_TRK_H;
                    int sel = (i == cur_sel_idx);
                    int prs = (g_press_list_idx == i);
                    if (prs)      fill_rounded_rect(18, y0 + 4, g_w - 36, WM_YTM_TRK_H - 8, 18, mkcol(42, 42, 48));
                    else if (sel) fill_rounded_rect(18, y0 + 4, g_w - 36, WM_YTM_TRK_H - 8, 18, mkcol(22, 22, 26));
                    int th_sz = 154;
                    int th_y = y0 + (WM_YTM_TRK_H - th_sz) / 2;
                    blit_ytm_thumb_rounded(40, th_y, th_sz, 16, i);
                    if (sel) {
                        fill_rect_alpha(40, th_y, th_sz, th_sz, 0, 0, 0, 125);
                        fill_rect(40 + 50, th_y + 78, 12, 40, mkcol(255, 255, 255));
                        fill_rect(40 + 71, th_y + 46, 12, 72, mkcol(255, 255, 255));
                        fill_rect(40 + 92, th_y + 64, 12, 54, mkcol(255, 255, 255));
                    }
                    int tx = 220;
                    ttf_draw_clipped(tx, y0 + 84,  46.0f, sel ? WM_COL_GOLD_R : 255, sel ? WM_COL_GOLD_G : 255, sel ? WM_COL_GOLD_B : 255,
                                     g_ytm.items[i].title,  tx, 976, 0, total_h);
                    ttf_draw_clipped(tx, y0 + 140, 36.0f, 172, 172, 180,
                                     g_ytm.items[i].artist, tx, 976, 0, total_h);
                    fill_circle(1022, y0 + 71, 5, mkcol(160, 160, 168));
                    fill_circle(1022, y0 + 93, 5, mkcol(160, 160, 168));
                    fill_circle(1022, y0 + 115, 5, mkcol(160, 160, 168));
                }
            }
            pthread_mutex_unlock(&g_ytm_mtx);

            g_fb = saved_fb;
            g_h = saved_h;
            g_ytm_surf_count  = count;
            g_ytm_surf_cur    = cur_sel_idx;
            g_ytm_surf_prs    = g_press_list_idx;
            g_ytm_surf_gen    = g_ytm.list_gen;
            g_ytm_surf_tgen   = g_ytm.thumb_gen;
            g_ytm_surf_tab    = g_ytm.active_tab;
            g_ytm_surf_sdpage = g_ytm_sd_page;
        }
        if (g_ytm_surf) {
            if (sc_i + vis_h > total_h) sc_i = total_h - vis_h;
            if (sc_i < 0) sc_i = 0;
            memcpy(g_fb + (size_t)WM_YTM_LIST_Y0 * g_line_len,
                   g_ytm_surf + (size_t)sc_i * g_line_len,
                   (size_t)vis_h * g_line_len);
            draw_scroll_indicator(g_scroll_ytm_px, (float)total_h, WM_YTM_LIST_Y0, vis_h);
            draw_ytm_mini_player();
            return;
        }
    }
    draw_ytm_mini_player();
}

/* ===================== Section 7: Sound Settings ===================== */
static void draw_wm_switch(int rx, int cy, int on, int enabled) {
    int tw = 112, th = 52, tx = rx - tw, ty = cy - th / 2;
    uint32_t track = !enabled ? mkcol(38, 38, 38) :
                     on       ? mkcol(143, 123, 79) : mkcol(77, 77, 77);
    fill_rect(tx + th / 2, ty, tw - th, th, track);
    fill_circle(tx + th / 2, cy, th / 2, track);
    fill_circle(tx + tw - th / 2, cy, th / 2, track);
    int kx = on ? (tx + tw - th / 2) : (tx + th / 2);
    uint32_t knob = !enabled ? mkcol(102, 102, 102) :
                    on       ? mkcol(255, 255, 255) : mkcol(204, 204, 204);
    fill_circle(kx, cy, th / 2 - 6, knob);
}

static void draw_wm_chevron(int rx, int cy, int enabled) {
    uint8_t c = enabled ? 204 : 102;
    draw_aa_line((float)(rx - 20), (float)(cy - 18), (float)(rx - 4), (float)cy, 4.0f, c, c, c);
    draw_aa_line((float)(rx - 4),  (float)cy, (float)(rx - 20), (float)(cy + 18), 4.0f, c, c, c);
}

static void draw_wm_switch_row(int y0, int y1, const char *title, const char *sub, int on, int enabled, int pressed) {
    if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) return;
    int ry0 = y0 < WM_LIST_Y0 ? WM_LIST_Y0 : y0;
    int ry1 = y1 > WM_NAV_Y0 ? WM_NAV_Y0 : y1;
    if (pressed && enabled) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(51, 51, 51));
    else if (on && enabled) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(25, 25, 25));

    uint8_t tc = enabled ? 255 : 102;
    uint8_t sc = enabled ? 153 : 85;
    int cy = (y0 + y1) / 2;
    if (sub && sub[0]) {
        ttf_draw_clipped(45, y0 + 82,  WM_SZ_L, tc, tc, tc, title, 45, 890, WM_LIST_Y0, WM_NAV_Y0);
        ttf_draw_clipped(45, y0 + 142, WM_SZ_M, sc, sc, sc, sub,   45, 890, WM_LIST_Y0, WM_NAV_Y0);
    } else {
        ttf_draw_clipped(45, ttf_vcenter_baseline(cy, WM_SZ_L), WM_SZ_L, tc, tc, tc, title, 45, 890, WM_LIST_Y0, WM_NAV_Y0);
    }
    if (cy - 28 >= WM_LIST_Y0 && cy + 28 <= WM_NAV_Y0) draw_wm_switch(1035, cy, on, enabled);
    if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
}

static void draw_wm_select_row(int y0, int y1, const char *title, const char *val, int enabled, int active_tint, int pressed) {
    if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) return;
    int ry0 = y0 < WM_LIST_Y0 ? WM_LIST_Y0 : y0;
    int ry1 = y1 > WM_NAV_Y0 ? WM_NAV_Y0 : y1;
    if (pressed && enabled) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(51, 51, 51));
    else if (active_tint && enabled) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(25, 25, 25));

    uint8_t tc = enabled ? 255 : 102;
    uint8_t vc = enabled ? 153 : 85;
    int cy = (y0 + y1) / 2;
    ttf_draw_clipped(45, y0 + 82,  WM_SZ_L, tc, tc, tc, title, 45, 960, WM_LIST_Y0, WM_NAV_Y0);
    ttf_draw_clipped(45, y0 + 142, WM_SZ_M, vc, vc, vc, val,   45, 960, WM_LIST_Y0, WM_NAV_Y0);
    if (cy - 22 >= WM_LIST_Y0 && cy + 22 <= WM_NAV_Y0) draw_wm_chevron(1035, cy, enabled);
    if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
}

static void draw_wm_slider_row(int y0, int y1, const char *title, const char *val, int cur, int vmin, int vmax) {
    if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) return;
    ttf_draw_clipped(45, y0 + 70, WM_SZ_L, 255, 255, 255, title, 45, 760, WM_LIST_Y0, WM_NAV_Y0);
    int vw = ttf_measure(WM_SZ_S, val);
    ttf_draw_clipped(1035 - vw, y0 + 70, WM_SZ_S, 204, 204, 204, val, 700, 1035, WM_LIST_Y0, WM_NAV_Y0);
    int sy = y0 + 138;
    if (sy - 16 >= WM_LIST_Y0 && sy + 16 < WM_NAV_Y0) {
        fill_rect(60, sy - 3, 36, 6, mkcol(204, 204, 204));
        fill_rect(984, sy - 3, 36, 6, mkcol(204, 204, 204));
        fill_rect(999, sy - 18, 6, 36, mkcol(204, 204, 204));
        int tx = 189, tw = 702;
        fill_rect(tx, sy - 3, tw, 6, mkcol(77, 77, 77));
        int fw = (vmax > vmin) ? (int)((int64_t)tw * (cur - vmin) / (vmax - vmin)) : 0;
        if (fw < 0) fw = 0;
        if (fw > tw) fw = tw;
        fill_rect(tx, sy - 3, fw, 6, mkcol(255, 255, 255));
        fill_circle(tx + fw, sy, 12, mkcol(255, 255, 255));
    }
    if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
}

static float snd_max_scroll_px(void) {
    return 17.0f * (float)WM_ROW_H - (float)(WM_NAV_Y0 - WM_LIST_Y0);
}

static void draw_view_sound(void) {
    fill_rect(0, WM_HDR_Y1, g_w, WM_BODY_H, mkcol(0, 0, 0));
    ttf_draw(45, SY(104.0f), WM_SZ_L, 255, 255, 255, "音質設定");
    const char *out_str = (g_route == WOS_OUT_BLUETOOTH) ? "Bluetooth オーディオ" :
                          (g_route == WOS_OUT_HEADPHONE) ? "3.5mm イヤホン接続中" : "本体スピーカー";
    ttf_draw(45, SY(136.0f), WM_SZ_SS, 153, 153, 153, out_str);
    fill_rect(0, WM_LIST_Y0 - 5, g_w, 5, mkcol(153, 153, 153));

    float max_s = snd_max_scroll_px();
    if (g_scroll_snd_px < 0.0f) g_scroll_snd_px = 0.0f;
    if (g_scroll_snd_px > max_s) g_scroll_snd_px = max_s;

    int sc_i = (int)(g_scroll_snd_px + 0.5f);
    int dsp_en = !g_direct_src;
    int is_hph = (g_route == WOS_OUT_HEADPHONE);
    static const char *dcpl_jp[6] = {
        "タイプA 弱", "タイプA 標準", "タイプA 強", "タイプB 弱", "タイプB 標準", "タイプB 強"
    };
    static const char *vinyl_jp[4] = {
        "標準", "アーム共振", "ターンテーブル", "控えめ"
    };
    const char *dcpl_str  = (g_dcpl_mode >= 1 && g_dcpl_mode <= 6) ? dcpl_jp[g_dcpl_mode - 1] : "オフ";
    const char *vinyl_str = (g_vinyl_mode >= 1 && g_vinyl_mode <= 4) ? vinyl_jp[g_vinyl_mode - 1] : "オフ";
    char fir_buf[96];
    const char *raw_fir = (g_fir_idx >= 0 && g_fir_idx < g_fir_count) ? g_fir_names[g_fir_idx] : "オフ";
    if (g_fir_idx == 0) raw_fir = "オフ";
    if (!is_hph && g_fir_idx > 0) snprintf(fir_buf, sizeof(fir_buf), "%.52s（スピーカー時オフ）", raw_fir);
    else                          snprintf(fir_buf, sizeof(fir_buf), "%.80s", raw_fir);
    const char *fir_str = fir_buf;

    for (int i = 0; i < 17; i++) {
        int y0 = WM_LIST_Y0 + i * WM_ROW_H - sc_i;
        int y1 = y0 + WM_ROW_H;
        if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) continue;
        int prs = (g_press_list_idx == i);
        switch (i) {
        case 0: {
            ttf_draw_clipped(45, y0 + 54, WM_SZ_SS, 153, 153, 153, "Kurogane 音質プリセット（タップで切替）", 45, 1035, WM_LIST_Y0, WM_NAV_Y0);
            int by0 = y0 + 76, bh = 90;
            int bw = 234, gap = 18;
            if (by0 + bh > WM_LIST_Y0 && by0 < WM_NAV_Y0) {
                int cy0 = by0 < WM_LIST_Y0 ? WM_LIST_Y0 : by0;
                int cy1 = (by0 + bh) > WM_NAV_Y0 ? WM_NAV_Y0 : (by0 + bh);
                for (int k = 0; k < 4; k++) {
                    int bx = 45 + k * (bw + gap);
                    int act = (g_cfw_tuning == k);
                    int kprs = (g_press_cfw_idx == k);
                    uint32_t bg = kprs ? mkcol(51, 51, 51) : (act ? mkcol(28, 25, 18) : mkcol(14, 14, 16));
                    fill_rect(bx, cy0, bw, cy1 - cy0, bg);
                    if (by0 >= WM_LIST_Y0 && by0 + bh <= WM_NAV_Y0) {
                        draw_rect_outline(bx, by0, bw, bh, act ? 3 : 2,
                                          act ? mkcol(WM_COL_GOLD_R, WM_COL_GOLD_G, WM_COL_GOLD_B) : mkcol(77, 77, 77));
                    }
                    int tw = ttf_measure(WM_SZ_S, CFW_NAMES[k]);
                    ttf_draw_clipped(bx + (bw - tw) / 2, ttf_vcenter_baseline(by0 + bh / 2, WM_SZ_S), WM_SZ_S,
                                     act ? 255 : 178, act ? 255 : 178, act ? 255 : 178,
                                     CFW_NAMES[k], bx + 6, bx + bw - 6, WM_LIST_Y0, WM_NAV_Y0);
                }
            }
            if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
            break;
        }
        case 1: draw_wm_select_row(y0, y1, "イヤホン自動音質補正 (AutoEq)", fir_str, 1, g_fir_idx > 0, prs); break;
        case 2: draw_wm_switch_row(y0, y1, "高音域倍音補完（Harmonic Upscaler）", g_dsee_hx ? "オン" : "オフ", g_dsee_hx && dsp_en, dsp_en, prs); break;
        case 3: draw_wm_switch_row(y0, y1, "おまかせ音場クリア補正（Stage Clarity）", g_clear_audio ? "オン" : "オフ", g_clear_audio && dsp_en, dsp_en, prs); break;
        case 4: draw_wm_select_row(y0, y1, "アナログ低音位相補正（Analog Phase）", dsp_en ? dcpl_str : "オフ", dsp_en, dsp_en && g_dcpl_mode > 0, prs); break;
        case 5: draw_wm_select_row(y0, y1, "アナログ盤響き補正（Turntable Warmth）", dsp_en ? vinyl_str : "オフ", dsp_en, dsp_en && g_vinyl_mode > 0, prs); break;
        case 6: draw_wm_switch_row(y0, y1, "ダイレクトソース（エフェクト全オフ）", g_direct_src ? "オン（原音そのまま）" : "オフ", g_direct_src, 1, prs); break;
        case 7: draw_wm_switch_row(y0, y1, "イヤホン抜き自動ミュート", g_unplug_automute ? "オン" : "オフ", g_unplug_automute, 1, prs); break;
        case 8: draw_wm_switch_row(y0, y1, "音量均一化（ダイナミックノーマライザー）", g_dyn_norm ? "オン（曲ごとの音量差を一定に）" : "オフ", g_dyn_norm, 1, prs); break;
        case 9: {
            char vbuf[32];
            snprintf(vbuf, sizeof(vbuf), "%d / %d", (int)g_vol_step, current_vol_max());
            draw_wm_slider_row(y0, y1, "音量", vbuf, (int)g_vol_step, 0, current_vol_max());
            break;
        }
        case 10: {
            char gbuf[32];
            snprintf(gbuf, sizeof(gbuf), "%d / 20", g_hph_gain);
            draw_wm_slider_row(y0, y1, "イヤホン出力ゲイン（アナログ）", gbuf, g_hph_gain, 0, 20);
            break;
        }
        case 11: {
            const char *am = (g_amp_mode == 1) ? "低ノイズ Lo-HiFi" :
                             (g_amp_mode == 2) ? "省電力 LP" : "高音質 Hi-Fi（標準）";
            draw_wm_select_row(y0, y1, "DACアンプ動作モード", am, 1, g_amp_mode == 0, prs);
            break;
        }
        case 12: {
            const char *xf = (g_xfeed_mode == 1) ? "自然・ナチュラル（おすすめ）" :
                             (g_xfeed_mode == 2) ? "スタジオモニター風" :
                             (g_xfeed_mode == 3) ? "立体ホログラフィック（250µs遅延）" : "オフ";
            draw_wm_select_row(y0, y1, "立体音場クロスフィード（頭外定位）", xf, 1, g_xfeed_mode > 0, prs);
            break;
        }
        case 13:
            draw_wm_switch_row(y0, y1, "小音量バランス補正（ISO 226）",
                               g_iso226_on ? "オン（小音量でも低音・艶を維持）" : "オフ（フラット）",
                               g_iso226_on, 1, prs);
            break;
        case 14: {
            const char *hm = (g_hires_mode == 0) ? "96kHz / 24bit（超高精細・推奨）" :
                             (g_hires_mode == 1) ? "96kHz / 16bit（2倍アップサンプル）" :
                                                   "48kHz / 16bit（聴覚ディザ）";
            draw_wm_select_row(y0, y1, "ハイレゾDAC出力（3.5mm）", hm, 1, g_hires_mode < 2, prs);
            break;
        }
        case 15: {
            const char *pm = (g_phantasm_mode >= 0 && g_phantasm_mode < WOS_PHANTASM_MODE_COUNT)
                             ? WOS_PHANTASM_NAMES[g_phantasm_mode] : "オフ";
            draw_wm_select_row(y0, y1, "独自幻覚エンジン（Phantasm）", pm, 1, g_phantasm_mode > 0, prs);
            break;
        }
        case 16:
            draw_wm_switch_row(y0, y1, "96kHz 超高周波ハーモニクス（Air）",
                               g_hypersonic_on ? "オン（19〜42kHz 倍音合成）" : "オフ",
                               g_hypersonic_on && g_phantasm_mode > 0, 1, prs);
            break;
        }
    }
    draw_scroll_indicator(g_scroll_snd_px, 17.0f * (float)WM_ROW_H, WM_LIST_Y0, WM_NAV_Y0 - WM_LIST_Y0);
}

/* ===================== Section 8: Settings View ===================== */
static void draw_wm_info_row(int y0, int y1, const char *title, const char *sub, int pressed) {
    if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) return;
    int ry0 = y0 < WM_LIST_Y0 ? WM_LIST_Y0 : y0;
    int ry1 = y1 > WM_NAV_Y0 ? WM_NAV_Y0 : y1;
    if (pressed) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(51, 51, 51));
    ttf_draw_clipped(45, y0 + 82,  WM_SZ_L, 255, 255, 255, title, 45, 1035, WM_LIST_Y0, WM_NAV_Y0);
    ttf_draw_clipped(45, y0 + 142, WM_SZ_M, 153, 153, 153, sub,   45, 1035, WM_LIST_Y0, WM_NAV_Y0);
    if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
}

static float sys_max_scroll_px(void) {
    return 10.0f * (float)WM_ROW_H - (float)(WM_NAV_Y0 - WM_LIST_Y0);
}

static void draw_view_system(void) {
    fill_rect(0, WM_HDR_Y1, g_w, WM_BODY_H, mkcol(0, 0, 0));
    ttf_draw(45, SY(114.0f), WM_SZ_L, 255, 255, 255, "システム設定");
    fill_rect(0, WM_LIST_Y0 - 5, g_w, 5, mkcol(153, 153, 153));

    float max_s = sys_max_scroll_px();
    if (g_scroll_sys_px < 0.0f) g_scroll_sys_px = 0.0f;
    if (g_scroll_sys_px > max_s) g_scroll_sys_px = max_s;

    char rbuf[48], bbuf[48];
    snprintf(rbuf, sizeof(rbuf), "%d / %d MB 空き", g_cached_mem_avail, g_cached_mem_tot);
    snprintf(bbuf, sizeof(bbuf), "%d / 4000", g_wled);

    int sc_i = (int)(g_scroll_sys_px + 0.5f);
    for (int i = 0; i < 10; i++) {
        int y0 = WM_LIST_Y0 + i * WM_ROW_H - sc_i;
        int y1 = y0 + WM_ROW_H;
        if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) continue;
        int cy = (y0 + y1) / 2;
        int prs = (g_press_list_idx == i);
        switch (i) {
        case 0: draw_wm_info_row(y0, y1, "バージョン",   "Kurogane OS v1.0（Phantasm Engine）", 0); break;
        case 1: draw_wm_info_row(y0, y1, "SDカード",     g_sd_status, 0); break;
        case 2: draw_wm_info_row(y0, y1, "音声出力状況", g_pcm_status, 0); break;
        case 3: draw_wm_info_row(y0, y1, "メモリ",       rbuf, 0); break;
        case 4: draw_wm_select_row(y0, y1, "Wi-Fi設定", g_wifi.status[0] ? g_wifi.status : "待機中", 1, g_wifi.connected, prs); break;
        case 5: draw_wm_slider_row(y0, y1, "画面の明るさ", bbuf, g_wled, 300, 4000); break;
        case 6: draw_wm_select_row(y0, y1, "PCへUSBドライブ接続",
                                   g_ums_active ? "PCからSDカードを取り外す" : "PCにSDカードをマウント", 1, g_ums_active, prs); break;
        case 7: draw_wm_select_row(y0, y1, "認証情報 (602SO)", "602SOの純正表示データなし", 0, 0, 0); break;
        case 8: {
            int ry0 = y0 < WM_LIST_Y0 ? WM_LIST_Y0 : y0, ry1 = y1 > WM_NAV_Y0 ? WM_NAV_Y0 : y1;
            if (prs) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(51, 51, 51));
            ttf_draw_clipped(45, ttf_vcenter_baseline(cy, WM_SZ_L), WM_SZ_L, 255, 255, 255, "再生画面に戻る", 45, 920, WM_LIST_Y0, WM_NAV_Y0);
            if (cy - 20 >= WM_LIST_Y0 && cy + 20 <= WM_NAV_Y0) {
                fill_rect(960, cy - 16, 48, 32, mkcol(204, 204, 204));
                fill_tri_right(976, cy, 18, 10, mkcol(0, 0, 0));
            }
            if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
            break;
        }
        case 9: {
            int ry0 = y0 < WM_LIST_Y0 ? WM_LIST_Y0 : y0, ry1 = y1 > WM_NAV_Y0 ? WM_NAV_Y0 : y1;
            if (prs) fill_rect(0, ry0, g_w, ry1 - ry0, mkcol(51, 51, 51));
            ttf_draw_clipped(45, ttf_vcenter_baseline(cy, WM_SZ_L), WM_SZ_L, 255, 255, 255, "純正Androidへ再起動", 45, 920, WM_LIST_Y0, WM_NAV_Y0);
            if (cy - 28 >= WM_LIST_Y0 && cy + 28 <= WM_NAV_Y0) {
                draw_aa_arc_deg(986.0f, (float)cy, 25.0f, 4.5f, -55.0f, 235.0f, 204, 204, 204);
                draw_aa_line(986.0f, (float)(cy - 28), 986.0f, (float)(cy - 2), 4.5f, 204, 204, 204);
            }
            if (y1 >= WM_LIST_Y0 && y1 < WM_NAV_Y0) fill_rect(45, y1 - 2, 990, 2, mkcol(51, 51, 51));
            break;
        }
        }
    }
    draw_scroll_indicator(g_scroll_sys_px, 10.0f * (float)WM_ROW_H, WM_LIST_Y0, WM_NAV_Y0 - WM_LIST_Y0);
}

/* ===================== Section 8.5: Dedicated Wi-Fi Settings View (g_view == 4) ===================== */
static float wifi_max_scroll_px(void) {
    int rows = 4 + g_wifi.ap_count;
    float m = (float)rows * (float)WM_ROW_H - (float)(WM_NAV_Y0 - WM_LIST_Y0);
    return m > 0.0f ? m : 0.0f;
}

static void draw_view_wifi(void) {
    fill_rect(0, WM_HDR_Y1, g_w, WM_BODY_H, mkcol(0, 0, 0));
    ttf_draw(45, SY(104.0f), WM_SZ_L, 255, 255, 255, "Wi-Fi設定");
    ttf_draw(45, SY(136.0f), WM_SZ_SS, 153, 153, 153, g_wifi.status[0] ? g_wifi.status : "待機中");
    fill_rect(0, WM_LIST_Y0 - 5, g_w, 5, mkcol(153, 153, 153));

    float max_s = wifi_max_scroll_px();
    if (g_scroll_wifi_px < 0.0f) g_scroll_wifi_px = 0.0f;
    if (g_scroll_wifi_px > max_s) g_scroll_wifi_px = max_s;

    int total = 4 + g_wifi.ap_count;
    int sc_i = (int)(g_scroll_wifi_px + 0.5f);
    for (int i = 0; i < total; i++) {
        int y0 = WM_LIST_Y0 + i * WM_ROW_H - sc_i;
        int y1 = y0 + WM_ROW_H;
        if (y1 <= WM_LIST_Y0 || y0 >= WM_NAV_Y0) continue;
        int prs = (g_press_list_idx == i);
        if (i == 0) {
            draw_wm_select_row(y0, y1, "Wi-Fiを再スキャン", "周囲の電波を検索", 1, g_wifi.iface_up, prs);
        } else if (i == 1) {
            draw_wm_select_row(y0, y1, "ネットワーク名 (SSID)", g_wifi.ssid[0] ? g_wifi.ssid : "（タップして入力）", 1, 0, prs);
        } else if (i == 2) {
            draw_wm_select_row(y0, y1, "パスワード", g_wifi.psk[0] ? "********（保存済み）" : "（タップして入力）", 1, 0, prs);
        } else if (i == 3) {
            draw_wm_select_row(y0, y1, "接続してSDに保存", g_wifi.connected ? g_wifi.ip_addr : "入力した内容で接続", 1, g_wifi.connected, prs);
        } else {
            int ap = i - 4;
            char sig[48];
            snprintf(sig, sizeof(sig), "電波強度 %d dBm（タップで選択）", g_wifi.aps[ap].rssi);
            draw_wm_select_row(y0, y1, g_wifi.aps[ap].ssid, sig, 1,
                               strcmp(g_wifi.ssid, g_wifi.aps[ap].ssid) == 0, prs);
        }
    }
    draw_scroll_indicator(g_scroll_wifi_px, (float)total * (float)WM_ROW_H, WM_LIST_Y0, WM_NAV_Y0 - WM_LIST_Y0);

    /* Kurogane Modal Popup while Scanning / Connecting */
    if (g_wifi_busy) {
        fill_rect_alpha(0, WM_HDR_Y1, g_w, WM_BODY_H, 0, 0, 0, 180);
        int px = 110, py = 720, pw = g_w - 220, ph = 310;
        fill_rect(px, py, pw, ph, mkcol(22, 22, 24));
        fill_rect(px, py, pw, 6, mkcol(212, 175, 55)); /* Kurogane Gold top accent */
        fill_rect(px, py + ph - 2, pw, 2, mkcol(80, 80, 86));
        fill_rect(px, py, 2, ph, mkcol(80, 80, 86));
        fill_rect(px + pw - 2, py, 2, ph, mkcol(80, 80, 86));

        const char *st = g_wifi.status[0] ? g_wifi.status : "Scanning Wi-Fi...";
        ttf_draw_center(g_w / 2, py + 95, WM_SZ_M, 255, 255, 255, st);
        ttf_draw_center(g_w / 2, py + 150, WM_SZ_SS, 153, 153, 153, "BCM4359 2.4GHz / 5GHz");

        /* Animated 3-dot progress indicator */
        int phase = (int)((now_ms() / 330ULL) % 3ULL);
        for (int d = 0; d < 3; d++) {
            int dx = (g_w / 2) + (d - 1) * 44;
            int dy = py + 230;
            uint32_t col = (d == phase) ? mkcol(212, 175, 55) : mkcol(80, 80, 86);
            fill_circle(dx, dy, (d == phase) ? 12 : 9, col);
        }
    }
}

static void draw_active_body(void) {
    if (g_view == 0) draw_view_now_playing();
    else if (g_view == 1) draw_view_library();
    else if (g_view == 2) draw_view_sound();
    else if (g_view == 3) draw_view_system();
    else if (g_view == 4) draw_view_wifi();
    else draw_view_ytm();

    /* Kurogane QR Code Login Modal (takes priority when active!) */
    if (g_ytm.qr_active) {
        draw_ytm_qr_modal();
    } else if (g_ytm.busy && !g_ytm.silent_busy && (g_view == 0 || g_view == 5)) {
        /* Kurogane Modal Popup while YouTube Music is Searching / Loading Stream */
        fill_rect_alpha(0, WM_HDR_Y1, g_w, WM_BODY_H, 0, 0, 0, 180);
        int px = 110, py = 720, pw = g_w - 220, ph = 310;
        fill_rect(px, py, pw, ph, mkcol(22, 22, 24));
        fill_rect(px, py, pw, 6, mkcol(212, 175, 55));
        fill_rect(px, py + ph - 2, pw, 2, mkcol(80, 80, 86));
        fill_rect(px, py, 2, ph, mkcol(80, 80, 86));
        fill_rect(px + pw - 2, py, 2, ph, mkcol(80, 80, 86));
        const char *st = g_ytm.busy_msg[0] ? g_ytm.busy_msg : "Loading YouTube Music...";
        ttf_draw_center(g_w / 2, py + 95, WM_SZ_M, 255, 255, 255, st);
        ttf_draw_center(g_w / 2, py + 150, WM_SZ_SS, 153, 153, 153,
                        g_ytm.is_premium ? "YouTube Music Premium (256k AAC)" : "YouTube Music (InnerTube)");
        int phase = (int)((now_ms() / 330ULL) % 3ULL);
        for (int d = 0; d < 3; d++) {
            int dx = (g_w / 2) + (d - 1) * 44;
            int dy = py + 230;
            uint32_t col = (d == phase) ? mkcol(212, 175, 55) : mkcol(80, 80, 86);
            fill_circle(dx, dy, (d == phase) ? 12 : 9, col);
        }
    }
}

static void draw_full_screen(void) {
    draw_top_status_bar();
    draw_active_body();
    if (now_ms() < g_vol_overlay_until_ms) draw_volume_overlay_frame();
    draw_bottom_icons();
    if (g_kbd.active) draw_keyboard_overlay();
}

/* ===================== Section 9: Authentic 181-Frame Kurogane Boot Animation (30 fps) ===================== */
static float boot_wave_eval(float x, float f_phase, int line_j, float amp_scale) {
    static const float xs[13] = { 0, 40, 80, 120, 160, 200, 240, 280, 320, 360, 400, 440, 479 };
    static const float as[13] = { 2.1f, 5.0f, 8.1f, 11.2f, 14.2f, 17.3f, 20.4f, 23.4f, 26.5f, 29.6f, 32.5f, 35.6f, 38.9f };
    static const float ps[13] = { 72.7f, 49.8f, 17.1f, -18.0f, -53.9f, -90.4f, -127.0f, -163.6f, -200.4f, -237.2f, -274.1f, -310.9f, -346.9f };
    int k = 0;
    while (k < 11 && x > xs[k + 1]) k++;
    float t = (x - xs[k]) / (xs[k + 1] - xs[k]);
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    float A = as[k] + t * (as[k + 1] - as[k]);
    float phi = ps[k] + t * (ps[k + 1] - ps[k]);
    float ang = (4.0f * f_phase + phi + 20.0f * (float)line_j) * (3.14159265f / 180.0f);
    return 99.5f + amp_scale * 1.13f * A * cosf(ang);
}

static void draw_kurogane_boot_frame(int n, float fade_alpha) {
    fill_rect(0, 0, g_w, g_h, mkcol(0, 0, 0));
    const float oy = 735.0f;
    static const uint8_t pcols[6][3] = {
        {205, 157, 49}, {205, 157, 57}, {230, 202, 139},
        {98, 93, 98},   {65, 60, 57},   {255, 255, 255}
    };

    if (n < 62) {
        int f = n % 31;
        float pulse = 1.0f + 0.14f * sinf((float)f * 3.14159265f / 15.0f);
        uint32_t seed = 0x5A17C321u;
        for (int i = 0; i < 65; i++) {
            seed = seed * 1664525u + 1013904223u;
            float u1 = (float)(seed >> 16) / 65536.0f;
            seed = seed * 1664525u + 1013904223u;
            float u2 = (float)(seed >> 16) / 65536.0f;
            float rad = sqrtf(u1) * 34.0f * pulse;
            float ang = u2 * 6.2831853f + (float)f * 0.015f;
            int px = (int)((62.0f + rad * cosf(ang)) * 2.25f);
            int py = (int)(oy + (92.0f + rad * 0.85f * sinf(ang)) * 2.25f);
            int pr = (int)((1.5f + (1.0f - u1) * 3.0f) * 2.25f);
            const uint8_t *pc = pcols[i % 6];
            fill_circle(px, py, pr, mkcol((uint8_t)(pc[0]*fade_alpha), (uint8_t)(pc[1]*fade_alpha), (uint8_t)(pc[2]*fade_alpha)));
        }
        uint8_t w = (uint8_t)(255.0f * fade_alpha);
        ttf_draw((int)(158.0f * 2.25f), (int)(oy + 66.0f * 2.25f), 64.0f, w, w, w, "KUROGANE OS");
        ttf_draw((int)(112.0f * 2.25f), (int)(oy + 106.0f * 2.25f), 81.0f, w, w, w, "Pure Audio Player");
    } else if (n < 122) {
        int f = n - 62;
        if (f <= 12) {
            float k = 1.0f - (float)f / 12.0f;
            uint8_t w = (uint8_t)(255.0f * k * fade_alpha);
            ttf_draw((int)(158.0f * 2.25f), (int)(oy + 66.0f * 2.25f), 64.0f, w, w, w, "KUROGANE OS");
            ttf_draw((int)(112.0f * 2.25f), (int)(oy + 106.0f * 2.25f), 81.0f, w, w, w, "Pure Audio Player");
        }
        float x_start = (f < 21) ? (112.0f * (1.0f - (float)f / 21.0f)) : 0.0f;
        float amp_s = 0.0f;
        if (f >= 45) amp_s = 1.0f;
        else if (f >= 24) amp_s = (float)(f - 24) / 21.0f;
        uint8_t w = (uint8_t)(255.0f * fade_alpha);
        if (amp_s <= 0.01f) {
            draw_aa_line(x_start * 2.25f, oy + 106.0f * 2.25f, 1079.0f, oy + 106.0f * 2.25f, 2.5f, w, w, w);
        } else {
            for (int j = -2; j <= 2; j++) {
                float px = 0.0f, py = oy + boot_wave_eval(0.0f, (float)(f - 60), j, amp_s) * 2.25f;
                for (int x = 12; x <= 479; x += 12) {
                    float nx = (float)x * 2.25f;
                    float ny = oy + boot_wave_eval((float)x, (float)(f - 60), j, amp_s) * 2.25f;
                    draw_aa_line(px, py, nx, ny, 2.25f, w, w, w);
                    px = nx; py = ny;
                }
            }
        }
    } else {
        int f = (n - 122) % 90;
        uint8_t w = (uint8_t)(255.0f * fade_alpha);
        for (int j = -2; j <= 2; j++) {
            float px = 0.0f, py = oy + boot_wave_eval(0.0f, (float)f, j, 1.0f) * 2.25f;
            for (int x = 12; x <= 479; x += 12) {
                float nx = (float)x * 2.25f;
                float ny = oy + boot_wave_eval((float)x, (float)f, j, 1.0f) * 2.25f;
                draw_aa_line(px, py, nx, ny, 2.25f, w, w, w);
                px = nx; py = ny;
            }
        }
    }
}

#endif
