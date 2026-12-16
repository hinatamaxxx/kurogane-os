#ifndef KUROGANE_YTM_H
#define KUROGANE_YTM_H

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Kurogane OS YouTube Music + YouTube Music Premium Engine (InnerTube API)
 * Inspired by open-source clients (Metrolist / OuterTune / InnerTune / ytmusicapi):
 *  - Direct HTTPS via static AArch64 curl (/mnt/sd/kurogane-bin/curl -> /tmp/wos-curl)
 *    and Mozilla CA bundle (/mnt/sd/kurogane-bin/cacert.pem -> /tmp/cacert.pem)
 *  - Guest Mode: instant search, Japan Quick Picks, and 160kbps Opus / 128kbps AAC streaming
 *  - Premium Mode: place Netscape cookies.txt (or raw Cookie header) at
 *    /mnt/sd/kurogane_ytm_cookies.txt -> pure-C SHA-1 SAPISIDHASH auth unlocks
 *    256kbps AAC (itag 141), ad-free streaming, and personal Liked Music (VLLM)!
 */

#include "qrcodegen.h"

#define YTM_MAX_ITEMS   64
#define YTM_MAX_SHELVES 8
#define YTM_IPROD_UA  "com.google.ios.youtubeproducer/0.147.945 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)"
#define YTM_IOS_UA    "com.google.ios.youtube/20.10.4 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)"
#define YTM_VR_UA     "com.google.android.apps.youtube.vr.oculus/1.65.10 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip"
#define YTM_ANDR_UA   "com.google.android.youtube/20.10.38 (Linux; U; Android 14) gzip"
#define YTM_AMUSIC_UA "com.google.android.apps.youtube.music/8.10.52 (Linux; U; Android 14) gzip"
#define YTM_WEB_UA    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
#define YTM_TV_UA     "Mozilla/5.0 (ChromiumStylePlatform) Cobalt/Version"

typedef struct {
    char title[96];
    char artist[96];
    char video_id[24];
    char thumb_url[320];
    int  duration_sec;
} ytm_item_t;

typedef struct {
    char title[80];
    int  layout_type; /* 0=iPhone 3x3 SpeedDial Grid, 1=Compact Track List, 2=2-Col Big Cards */
    int  start_idx;
    int  count;
} ytm_shelf_t;

#define YTM_THUMB_SZ 128

typedef struct {
    char api_host[96];
    char status[96];
    char last_query[96];
    char busy_msg[64];
    volatile int busy;
    volatile int silent_busy; /* 1 during background startup prefetch -> no modal popup! */
    volatile int is_premium;
    volatile int list_gen;
    volatile int thumb_gen;
    volatile int stream_ready_gen;
    volatile int playing_ytm_idx;
    int  active_tab; /* 0=Home, 1=Liked, 2=Charts, 3=Search, 4=History, 5=Uploads */
    int  item_count;
    int  shelf_count;
    ytm_shelf_t shelves[YTM_MAX_SHELVES];
    ytm_item_t items[YTM_MAX_ITEMS];

    /* Decoded RGB24 thumbnails for Home grid & track list (128x128 each) */
    uint8_t *thumb_rgb[YTM_MAX_ITEMS];
    int      thumb_w[YTM_MAX_ITEMS];
    int      thumb_h[YTM_MAX_ITEMS];
    volatile int thumb_loaded[YTM_MAX_ITEMS];
    volatile int thumb_task_gen;

    /* Live Japanese IME / YouTube search suggestions (up to 4 pills) */
    char sug[4][64];
    int  sug_count;
    volatile int sug_gen;
    volatile int sug_task_gen;
    volatile int play_task_gen;

    /* Resolved active stream */
    char stream_url[4096];
    char stream_ua[256];
    char stream_local_file[128]; /* "/tmp/ytm_track.m4a" when 0.3s parallel RAM-cached! */
    long stream_content_len;
    char stream_codec[40];
    char stream_title[96];
    char stream_artist[96];
    int  stream_duration_sec;
    int  stream_itag;
    int  stream_bitrate_kbps;
    int  stream_has_art;

    /* Premium OAuth2 Device Flow (QR Login) */
    volatile int qr_active;
    volatile int qr_cancel;
    volatile int qr_ready;
    volatile int qr_gen;
    char qr_url[256];
    char qr_user_code[32];
    char qr_status[96];
    uint8_t qr_modules[qrcodegen_BUFFER_LEN_MAX];
    int  qr_size;

    char oauth_client_id[160];
    char oauth_client_secret[96];
    char oauth_access_token[512];
    char oauth_refresh_token[512];
    long oauth_expiry;

    /* Optional Premium cookie auth cache */
    char cookie_hdr[8192];
    char sapisid[256];
} kurogane_ytm_state_t;

static kurogane_ytm_state_t g_ytm = {
    "music.youtube.com",
    "YouTube Music Ready",
    "",
    "",
    0, 0, 0, 0, 0, 0, -1, 0,
    0, 0,
    { { "", 0, 0, 0 } },
    { { "", "", "", "", 0 } },
    { NULL }, { 0 }, { 0 }, { 0 }, 0,
    { "", "", "", "" }, 0, 0, 0, 0,
    "", YTM_IPROD_UA, "", 0, "YTM", "", "", 0, 0, 0, 0,
    0, 0, 0, 0, "", "", "", {0}, 0,
    "", "", "", "", 0,
    "", ""
};

static pthread_mutex_t g_ytm_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_ytm_art_ready_gen = 0;
static char g_ytm_visitor_data[256] = "";

/* ===================== Pure-C SHA-1 (for SAPISIDHASH) ===================== */
static inline uint32_t ytm_rol32(uint32_t v, int bits) {
    return (v << bits) | (v >> (32 - bits));
}

static void ytm_sha1_hex(const char *msg, char out_hex[41]) {
    size_t len = strlen(msg);
    uint64_t bit_len = (uint64_t)len * 8ULL;
    size_t pad_len = ((len + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t *)calloc(1, pad_len);
    if (!buf) { out_hex[0] = '\0'; return; }
    memcpy(buf, msg, len);
    buf[len] = 0x80;
    for (int i = 0; i < 8; i++) {
        buf[pad_len - 1 - i] = (uint8_t)((bit_len >> (i * 8)) & 0xFF);
    }

    uint32_t h0 = 0x67452301U, h1 = 0xEFCDAB89U, h2 = 0x98BADCFEU, h3 = 0x10325476U, h4 = 0xC3D2E1F0U;
    for (size_t off = 0; off < pad_len; off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            w[i] = ((uint32_t)buf[off + i*4] << 24) |
                   ((uint32_t)buf[off + i*4 + 1] << 16) |
                   ((uint32_t)buf[off + i*4 + 2] << 8) |
                   ((uint32_t)buf[off + i*4 + 3]);
        }
        for (int i = 16; i < 80; i++) {
            w[i] = ytm_rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
        }
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999U; }
            else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1U; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCU; }
            else             { f = b ^ c ^ d;            k = 0xCA62C1D6U; }
            uint32_t tmp = ytm_rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = ytm_rol32(b, 30); b = a; a = tmp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    free(buf);
    snprintf(out_hex, 41, "%08x%08x%08x%08x%08x", h0, h1, h2, h3, h4);
}

static void ytm_build_sapisidhash(const char *sapisid, char *out, size_t out_sz) {
    long ts = (long)time(NULL);
    if (ts < 1700000000L) ts = 1765000000L; /* fallback if RTC unset */
    char input[512];
    snprintf(input, sizeof(input), "%ld %s https://music.youtube.com", ts, sapisid);
    char hex[41];
    ytm_sha1_hex(input, hex);
    snprintf(out, out_sz, "SAPISIDHASH %ld_%s", ts, hex);
}

/* ===================== Binary & CA Auto-Staging ===================== */
static void ytm_copy_file(const char *src, const char *dst, mode_t mode) {
    if (access(dst, (mode & 0111) ? X_OK : R_OK) == 0) return;
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (out >= 0) {
        unsigned char buf[65536];
        ssize_t n;
        while ((n = read(in, buf, sizeof(buf))) > 0) (void)write(out, buf, (size_t)n);
        close(out);
        chmod(dst, mode);
    }
    close(in);
}

static void ytm_sync_clock_sntp(void) {
    /* Qualcomm PM8994 RTC boots at 1970-01-01 in kexec -> TLS fails until clock is synced!
     * Pure-C SNTP query directly to time.google.com (216.239.35.0) & time.cloudflare.com (162.159.200.1). */
    if ((long)time(NULL) >= 1735689600L) return; /* Already >= 2025-01-01 */
    static const char *ntp_ips[] = { "216.239.35.0", "162.159.200.1", "216.239.35.4", NULL };
    for (int i = 0; ntp_ips[i]; i++) {
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) continue;
        struct timeval tv = { 2, 0 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(123);
        inet_pton(AF_INET, ntp_ips[i], &sa.sin_addr);
        unsigned char pkt[48];
        memset(pkt, 0, sizeof(pkt));
        pkt[0] = 0x23; /* LI=0, VN=4, Mode=3 (Client) */
        if (sendto(s, pkt, sizeof(pkt), 0, (struct sockaddr *)&sa, sizeof(sa)) == (ssize_t)sizeof(pkt)) {
            ssize_t n = recvfrom(s, pkt, sizeof(pkt), 0, NULL, NULL);
            if (n >= 48) {
                uint32_t secs = ((uint32_t)pkt[40] << 24) | ((uint32_t)pkt[41] << 16) |
                                ((uint32_t)pkt[42] << 8)  | (uint32_t)pkt[43];
                if (secs > 2208988800U + 1700000000U) {
                    struct timespec ts;
                    ts.tv_sec = (time_t)(secs - 2208988800U);
                    ts.tv_nsec = 0;
                    clock_settime(CLOCK_REALTIME, &ts);
                    close(s);
                    return;
                }
            }
        }
        close(s);
    }
}

static int wos_ytm_ensure_bins(void) {
    ytm_copy_file("/mnt/sd/kurogane-bin/curl", "/tmp/wos-curl", 0755);
    ytm_copy_file("/mnt/sd/kurogane-bin/cacert.pem", "/tmp/cacert.pem", 0644);
    ytm_sync_clock_sntp();
    return (access("/tmp/wos-curl", X_OK) == 0 && access("/tmp/cacert.pem", R_OK) == 0) ? 0 : -1;
}

static void ytm_save_oauth_conf(void) {
    FILE *f = fopen("/mnt/sd/kurogane_ytm_oauth.conf", "w");
    if (!f) return;
    fprintf(f, "CLIENT_ID=%s\nCLIENT_SECRET=%s\nACCESS_TOKEN=%s\nREFRESH_TOKEN=%s\nEXPIRY=%ld\n",
            g_ytm.oauth_client_id, g_ytm.oauth_client_secret,
            g_ytm.oauth_access_token, g_ytm.oauth_refresh_token, g_ytm.oauth_expiry);
    fclose(f);
}

/* ===================== Premium OAuth2 & Cookie Loader ===================== */
static void wos_ytm_load_conf(void) {
    g_ytm.cookie_hdr[0] = '\0';
    g_ytm.sapisid[0] = '\0';
    g_ytm.is_premium = 0;

    /* 1. Load saved QR OAuth2 tokens from SD if present */
    FILE *of = fopen("/mnt/sd/kurogane_ytm_oauth.conf", "r");
    if (of) {
        char line[640];
        while (fgets(line, sizeof(line), of)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (strncmp(line, "CLIENT_ID=", 10) == 0)
                snprintf(g_ytm.oauth_client_id, sizeof(g_ytm.oauth_client_id), "%s", line + 10);
            else if (strncmp(line, "CLIENT_SECRET=", 14) == 0)
                snprintf(g_ytm.oauth_client_secret, sizeof(g_ytm.oauth_client_secret), "%s", line + 14);
            else if (strncmp(line, "ACCESS_TOKEN=", 13) == 0)
                snprintf(g_ytm.oauth_access_token, sizeof(g_ytm.oauth_access_token), "%s", line + 13);
            else if (strncmp(line, "REFRESH_TOKEN=", 14) == 0)
                snprintf(g_ytm.oauth_refresh_token, sizeof(g_ytm.oauth_refresh_token), "%s", line + 14);
            else if (strncmp(line, "EXPIRY=", 7) == 0)
                g_ytm.oauth_expiry = atol(line + 7);
        }
        fclose(of);
        if (g_ytm.oauth_access_token[0] || g_ytm.oauth_refresh_token[0]) {
            g_ytm.is_premium = 1;
        }
    }

    /* 2. Also support optional cookies.txt on SD */
    FILE *f = fopen("/mnt/sd/kurogane_ytm_cookies.txt", "r");
    if (!f) f = fopen("/mnt/sd/cookies.txt", "r");
    if (f) {
        char line[2048];
        size_t pos = 0;
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!line[0]) continue;
            if (line[0] == '#') {
                if (strncmp(line, "#HttpOnly_", 10) != 0) continue;
            }
            /* Support raw Cookie: header line */
            if (strncasecmp(line, "Cookie:", 7) == 0) {
                const char *p = line + 7;
                while (*p == ' ' || *p == '\t') p++;
                snprintf(g_ytm.cookie_hdr, sizeof(g_ytm.cookie_hdr), "%s", p);
                const char *sp = strstr(p, "SAPISID=");
                if (!sp) sp = strstr(p, "__Secure-3PAPISID=");
                if (sp) {
                    sp = strchr(sp, '=') + 1;
                    size_t i = 0;
                    while (sp[i] && sp[i] != ';' && i + 1 < sizeof(g_ytm.sapisid)) {
                        g_ytm.sapisid[i] = sp[i]; i++;
                    }
                    g_ytm.sapisid[i] = '\0';
                }
                break;
            }
            /* Standard Netscape cookies.txt: domain \t flag \t path \t secure \t exp \t name \t value */
            char *cols[7];
            int nc = 0;
            char *s = line;
            while (nc < 7) {
                cols[nc++] = s;
                char *tab = strchr(s, '\t');
                if (!tab) break;
                *tab = '\0';
                s = tab + 1;
            }
            if (nc < 7) continue;
            if (!strstr(cols[0], "youtube.com") && !strstr(cols[0], "google.com")) continue;
            const char *name = cols[5];
            const char *val  = cols[6];
            if (!name[0] || !val[0]) continue;
            if (strcmp(name, "SAPISID") == 0 ||
                (strcmp(name, "__Secure-3PAPISID") == 0 && !g_ytm.sapisid[0])) {
                snprintf(g_ytm.sapisid, sizeof(g_ytm.sapisid), "%.255s", val);
            }
            if (pos + strlen(name) + strlen(val) + 4 < sizeof(g_ytm.cookie_hdr)) {
                if (pos > 0) { g_ytm.cookie_hdr[pos++] = ';'; g_ytm.cookie_hdr[pos++] = ' '; }
                int w = snprintf(g_ytm.cookie_hdr + pos, sizeof(g_ytm.cookie_hdr) - pos, "%s=%s", name, val);
                if (w > 0) pos += (size_t)w;
            }
        }
        fclose(f);
        if (g_ytm.cookie_hdr[0] && g_ytm.sapisid[0]) {
            g_ytm.is_premium = 1;
        }
    }
    if (g_ytm.oauth_access_token[0] || g_ytm.oauth_refresh_token[0]) {
        snprintf(g_ytm.status, sizeof(g_ytm.status), "Signed In (QR OAuth2)");
    } else if (g_ytm.is_premium) {
        snprintf(g_ytm.status, sizeof(g_ytm.status), "Premium Active (Cookies)");
    } else {
        snprintf(g_ytm.status, sizeof(g_ytm.status), "Guest Mode (Tap QR Login)");
    }
}

/* ===================== JSON Helpers (UTF-8 + \uXXXX) ===================== */
static int ytm_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static size_t ytm_utf8_encode(uint32_t cp, char *dst, size_t avail) {
    if (cp < 0x80 && avail >= 1) {
        dst[0] = (char)cp; return 1;
    } else if (cp < 0x800 && avail >= 2) {
        dst[0] = (char)(0xC0 | (cp >> 6));
        dst[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp < 0x10000 && avail >= 3) {
        dst[0] = (char)(0xE0 | (cp >> 12));
        dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    } else if (cp <= 0x10FFFF && avail >= 4) {
        dst[0] = (char)(0xF0 | (cp >> 18));
        dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

/* Parse a JSON string starting right AFTER the opening '"' */
static const char *ytm_parse_jstr(const char *p, char *out, size_t out_sz) {
    size_t i = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
                int h0 = ytm_hex_val(p[1]), h1 = ytm_hex_val(p[2]),
                    h2 = ytm_hex_val(p[3]), h3 = ytm_hex_val(p[4]);
                if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                    uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                    p += 5;
                    /* Surrogate pair */
                    if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u' &&
                        p[2] && p[3] && p[4] && p[5]) {
                        int l0 = ytm_hex_val(p[2]), l1 = ytm_hex_val(p[3]),
                            l2 = ytm_hex_val(p[4]), l3 = ytm_hex_val(p[5]);
                        if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                            uint32_t lo = (uint32_t)((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                                p += 6;
                            }
                        }
                    }
                    if (i + 4 < out_sz) i += ytm_utf8_encode(cp, out + i, out_sz - 1 - i);
                    continue;
                }
            }
            char c = *p++;
            if (c == 'n' || c == 'r' || c == 't') c = ' ';
            if (i + 1 < out_sz) out[i++] = c;
        } else {
            if (i + 1 < out_sz) out[i++] = *p;
            p++;
        }
    }
    out[i] = '\0';
    return (*p == '"') ? p + 1 : p;
}

static void ytm_json_escape(const char *src, char *dst, size_t dst_sz) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 2 < dst_sz; i++) {
        if (src[i] == '"' || src[i] == '\\') { dst[j++] = '\\'; dst[j++] = src[i]; }
        else if ((unsigned char)src[i] >= 0x20) dst[j++] = src[i];
    }
    dst[j] = '\0';
}

/* ===================== InnerTube HTTPS GET/POST via static curl (Thread-Safe Unique Temp Files!) ===================== */
static volatile unsigned int g_ytm_http_seq = 0;

static char *ytm_http_get(const char *url, const char *ua) {
    if (wos_ytm_ensure_bins() != 0) return NULL;
    unsigned int seq = __sync_add_and_fetch(&g_ytm_http_seq, 1u);
    char res_path[64];
    snprintf(res_path, sizeof(res_path), "/tmp/ytm_get_%u.tmp", seq);
    unlink(res_path);
    char ua_hdr[256];
    snprintf(ua_hdr, sizeof(ua_hdr), "User-Agent: %s", ua ? ua : YTM_WEB_UA);
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        int ef = open("/tmp/ytm_curl.err", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); close(dn); }
        if (ef >= 0) { dup2(ef, 2); close(ef); }
        if ((long)time(NULL) < 1735689600L) {
            execl("/tmp/wos-curl", "curl", "-4", "-k", "-sSL", "--connect-timeout", "8", "--max-time", "20",
                  "-H", ua_hdr, "-o", res_path, url, NULL);
        } else {
            execl("/tmp/wos-curl", "curl", "-4",
                  "--cacert", "/tmp/cacert.pem", "-sSL", "--connect-timeout", "8", "--max-time", "20",
                  "-H", ua_hdr, "-o", res_path, url, NULL);
        }
        _exit(127);
    }
    if (pid < 0) return NULL;
    int st = 0;
    waitpid(pid, &st, 0);
    FILE *f = fopen(res_path, "rb");
    if (!f) { unlink(res_path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) { fclose(f); unlink(res_path); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); unlink(res_path); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    buf[got] = '\0';
    fclose(f);
    unlink(res_path);
    /* Opportunistically cache real session visitorData from YouTube responses */
    if (!g_ytm_visitor_data[0]) {
        const char *vp = strstr(buf, "\"visitorData\":\"");
        if (vp) {
            char vtmp[256] = "";
            ytm_parse_jstr(vp + 15, vtmp, sizeof(vtmp));
            if (strlen(vtmp) >= 12) snprintf(g_ytm_visitor_data, sizeof(g_ytm_visitor_data), "%s", vtmp);
        }
    }
    return buf;
}

static char *ytm_http_post(const char *url, const char *json_body, const char *ua, int with_auth);

static void ytm_refresh_oauth_if_needed(void) {
    if (!g_ytm.oauth_refresh_token[0] || !g_ytm.oauth_client_id[0] || !g_ytm.oauth_client_secret[0]) return;
    long now = (long)time(NULL);
    if (g_ytm.oauth_access_token[0] && g_ytm.oauth_expiry > now + 120) return;

    char body[1024];
    snprintf(body, sizeof(body),
             "{\"client_id\":\"%s\",\"client_secret\":\"%s\","
             "\"refresh_token\":\"%s\",\"grant_type\":\"refresh_token\"}",
             g_ytm.oauth_client_id, g_ytm.oauth_client_secret, g_ytm.oauth_refresh_token);
    char *resp = ytm_http_post("https://www.youtube.com/o/oauth2/token", body, YTM_TV_UA, 0);
    if (!resp) return;
    const char *ap = strstr(resp, "\"access_token\"");
    if (ap) {
        const char *q = strchr(ap + 14, '"');
        if (q) {
            ytm_parse_jstr(q + 1, g_ytm.oauth_access_token, sizeof(g_ytm.oauth_access_token));
            const char *ep = strstr(resp, "\"expires_in\"");
            int exp = 3600;
            if (ep) {
                const char *col = strchr(ep, ':');
                if (col) exp = atoi(col + 1);
            }
            g_ytm.oauth_expiry = (long)time(NULL) + (exp > 60 ? exp : 3600);
            g_ytm.is_premium = 1;
            ytm_save_oauth_conf();
        }
    }
    free(resp);
}

static char *ytm_http_post(const char *url, const char *json_body, const char *ua, int with_auth) {
    if (wos_ytm_ensure_bins() != 0) return NULL;
    if (with_auth && g_ytm.oauth_refresh_token[0]) {
        ytm_refresh_oauth_if_needed();
    }
    unsigned int seq = __sync_add_and_fetch(&g_ytm_http_seq, 1u);
    char req_path[64], req_at[72], res_path[64];
    snprintf(req_path, sizeof(req_path), "/tmp/ytm_req_%u.json", seq);
    snprintf(req_at,   sizeof(req_at),   "@/tmp/ytm_req_%u.json", seq);
    snprintf(res_path, sizeof(res_path), "/tmp/ytm_resp_%u.json", seq);
    FILE *rf = fopen(req_path, "wb");
    if (!rf) return NULL;
    fwrite(json_body, 1, strlen(json_body), rf);
    fclose(rf);
    unlink(res_path);

    char auth_hdr[640] = "";
    char cookie_arg[8224] = "";
    char ua_hdr[256];
    snprintf(ua_hdr, sizeof(ua_hdr), "User-Agent: %s", ua);

    int use_bearer = (with_auth && g_ytm.oauth_access_token[0]);
    int use_cookie = (!use_bearer && with_auth && g_ytm.is_premium && g_ytm.sapisid[0] && g_ytm.cookie_hdr[0]);
    if (use_bearer) {
        snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", g_ytm.oauth_access_token);
    } else if (use_cookie) {
        char sh[128];
        ytm_build_sapisidhash(g_ytm.sapisid, sh, sizeof(sh));
        snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: %s", sh);
        snprintf(cookie_arg, sizeof(cookie_arg), "Cookie: %s", g_ytm.cookie_hdr);
    }

    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        int ef = open("/tmp/ytm_curl.err", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); close(dn); }
        if (ef >= 0) { dup2(ef, 2); close(ef); }
        const char *argv[32];
        int ac = 0;
        argv[ac++] = "/tmp/wos-curl";
        argv[ac++] = "-4"; /* Force IPv4: bypasses ISP IPv6 YouTube LOGIN_REQUIRED bot-block & IPv4/IPv6 mismatch 403! */
        if ((long)time(NULL) < 1735689600L) {
            argv[ac++] = "-k";
        } else {
            argv[ac++] = "--cacert"; argv[ac++] = "/tmp/cacert.pem";
        }
        argv[ac++] = "-sSL";
        argv[ac++] = "--connect-timeout"; argv[ac++] = "8";
        argv[ac++] = "--max-time"; argv[ac++] = "15";
        argv[ac++] = "-X"; argv[ac++] = "POST";
        argv[ac++] = "-H"; argv[ac++] = "Content-Type: application/json";
        if (strstr(url, "music.youtube.com")) {
            argv[ac++] = "-H"; argv[ac++] = "Origin: https://music.youtube.com";
            argv[ac++] = "-H"; argv[ac++] = "X-Origin: https://music.youtube.com";
        }
        argv[ac++] = "-H"; argv[ac++] = ua_hdr;
        char vis_hdr[300] = "";
        if (!use_bearer && g_ytm_visitor_data[0] && strstr(url, "youtube.com/youtubei/v1/")) {
            snprintf(vis_hdr, sizeof(vis_hdr), "X-Goog-Visitor-Id: %s", g_ytm_visitor_data);
            argv[ac++] = "-H"; argv[ac++] = vis_hdr;
        }
        if (use_bearer) {
            argv[ac++] = "-H"; argv[ac++] = auth_hdr;
        } else if (use_cookie) {
            argv[ac++] = "-H"; argv[ac++] = auth_hdr;
            argv[ac++] = "-H"; argv[ac++] = "X-Goog-AuthUser: 0";
            argv[ac++] = "-H"; argv[ac++] = cookie_arg;
        }
        argv[ac++] = "--data-binary"; argv[ac++] = req_at;
        argv[ac++] = "-o"; argv[ac++] = res_path;
        argv[ac++] = url;
        argv[ac++] = NULL;
        execv("/tmp/wos-curl", (char *const *)argv);
        _exit(127);
    }
    if (pid < 0) { unlink(req_path); unlink(res_path); return NULL; }
    int st = 0;
    waitpid(pid, &st, 0);
    unlink(req_path);

    FILE *f = fopen(res_path, "rb");
    if (!f) { unlink(res_path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 4 * 1024 * 1024) { fclose(f); unlink(res_path); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); unlink(res_path); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    buf[got] = '\0';
    fclose(f);
    unlink(res_path);
    /* Opportunistically cache real session visitorData from YouTube responses */
    if (!g_ytm_visitor_data[0]) {
        const char *vp = strstr(buf, "\"visitorData\":\"");
        if (vp) {
            char vtmp[256] = "";
            ytm_parse_jstr(vp + 15, vtmp, sizeof(vtmp));
            if (strlen(vtmp) >= 12) snprintf(g_ytm_visitor_data, sizeof(g_ytm_visitor_data), "%s", vtmp);
        }
    }
    return buf;
}

static int ytm_download_file(const char *url, const char *dst, const char *ua) {
    if (!url || !url[0] || wos_ytm_ensure_bins() != 0) return -1;
    unlink(dst);
    char ua_hdr[256];
    snprintf(ua_hdr, sizeof(ua_hdr), "User-Agent: %s", ua ? ua : YTM_WEB_UA);
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
        execl("/tmp/wos-curl", "curl", "-4",
              "--cacert", "/tmp/cacert.pem", "-sL", "--max-time", "10",
              "-H", ua_hdr, "-o", dst, url, NULL);
        _exit(127);
    }
    if (pid < 0) return -1;
    int st = 0;
    waitpid(pid, &st, 0);
    struct stat sb;
    return (stat(dst, &sb) == 0 && sb.st_size > 256) ? 0 : -1;
}

/* ===================== Parse musicResponsiveListItemRenderer ===================== */
static int ytm_parse_dur(const char *s) {
    /* Look for "M:SS" or "MM:SS" at end of artist/subtitle string */
    int len = (int)strlen(s);
    for (int i = len - 1; i >= 0; i--) {
        if (s[i] == ':') {
            int sec = atoi(s + i + 1);
            int mstart = i - 1;
            while (mstart > 0 && isdigit((unsigned char)s[mstart - 1])) mstart--;
            int mins = atoi(s + mstart);
            if (mins >= 0 && mins < 180 && sec >= 0 && sec < 60) {
                return mins * 60 + sec;
            }
        }
    }
    return 240;
}

static int ytm_parse_responsive_items(const char *json, ytm_item_t *out, int max_items) {
    int count = 0;
    const char *p = json;
    while (count < max_items && (p = strstr(p, "\"musicResponsiveListItemRenderer\"")) != NULL) {
        p += 33;
        const char *next_item = strstr(p, "\"musicResponsiveListItemRenderer\"");
        size_t chunk_len = next_item ? (size_t)(next_item - p) : strlen(p);
        if (chunk_len > 16384) chunk_len = 16384;

        /* Find videoId inside this renderer block */
        const char *vp = strstr(p, "\"videoId\":\"");
        if (!vp || (size_t)(vp - p) >= chunk_len) continue;
        char vid[24] = "";
        ytm_parse_jstr(vp + 11, vid, sizeof(vid));
        if (strlen(vid) != 11) continue;

        /* Deduplicate */
        int dup = 0;
        for (int k = 0; k < count; k++) {
            if (strcmp(out[k].video_id, vid) == 0) { dup = 1; break; }
        }
        if (dup) continue;

        /* Extract thumbnail URL (last "url":"https://..." before flexColumns) */
        char thumb[320] = "";
        const char *fc = strstr(p, "\"flexColumns\"");
        if (!fc || (size_t)(fc - p) >= chunk_len) continue;
        const char *tp = p;
        while (tp < fc) {
            const char *u = strstr(tp, "\"url\":\"https://");
            if (!u || u >= fc) break;
            ytm_parse_jstr(u + 7, thumb, sizeof(thumb));
            tp = u + 15;
        }
        /* Upgrade small googleusercontent thumbnail to 544x544 HD art */
        char *wpos = strstr(thumb, "=w");
        if (wpos && strstr(thumb, "googleusercontent.com")) {
            snprintf(wpos, sizeof(thumb) - (size_t)(wpos - thumb), "=w544-h544-l90-rj");
        }

        /* Extract title from flexColumns[0] and artist from flexColumns[1] */
        char title[96] = "";
        char artist[96] = "";
        const char *col0 = strstr(fc, "\"musicResponsiveListItemFlexColumnRenderer\"");
        if (!col0 || (size_t)(col0 - p) >= chunk_len) continue;
        const char *col1 = strstr(col0 + 43, "\"musicResponsiveListItemFlexColumnRenderer\"");
        if (col1 && (size_t)(col1 - p) >= chunk_len) col1 = NULL;

        const char *t0 = strstr(col0, "\"text\":\"");
        if (t0 && (!col1 || t0 < col1) && (size_t)(t0 - p) < chunk_len) {
            ytm_parse_jstr(t0 + 8, title, sizeof(title));
        }
        if (!title[0]) continue;

        if (col1) {
            const char *col2 = strstr(col1 + 43, "\"musicResponsiveListItemFlexColumnRenderer\"");
            const char *end1 = (col2 && (size_t)(col2 - p) < chunk_len) ? col2 : (p + chunk_len);
            const char *ap = col1;
            size_t apos = 0;
            while (ap < end1 && apos + 4 < sizeof(artist)) {
                const char *at = strstr(ap, "\"text\":\"");
                if (!at || at >= end1) break;
                char piece[64] = "";
                ap = ytm_parse_jstr(at + 8, piece, sizeof(piece));
                if (piece[0]) {
                    int w = snprintf(artist + apos, sizeof(artist) - apos, "%s", piece);
                    if (w > 0) apos += (size_t)w;
                }
            }
        }
        if (!artist[0]) snprintf(artist, sizeof(artist), "YouTube Music");

        snprintf(out[count].title, sizeof(out[count].title), "%.95s", title);
        snprintf(out[count].artist, sizeof(out[count].artist), "%.95s", artist);
        snprintf(out[count].video_id, sizeof(out[count].video_id), "%.23s", vid);
        snprintf(out[count].thumb_url, sizeof(out[count].thumb_url), "%.319s", thumb);
        out[count].duration_sec = ytm_parse_dur(artist);
        count++;
    }
    return count;
}

/* ===================== Async Search & Browse Threads ===================== */
static char g_ytm_req_query[96] = "";
static int  g_ytm_req_liked = 0;

/* Forward declarations for stb_image (defined in kurogane_ui.c) */
extern unsigned char *stbi_load(char const *filename, int *x, int *y, int *comp, int req_comp);
extern void stbi_image_free(void *retval_from_stbi_load);

static void ytm_clear_thumbs_locked(void) {
    for (int i = 0; i < YTM_MAX_ITEMS; i++) {
        if (g_ytm.thumb_rgb[i]) { stbi_image_free(g_ytm.thumb_rgb[i]); g_ytm.thumb_rgb[i] = NULL; }
        g_ytm.thumb_w[i] = 0;
        g_ytm.thumb_h[i] = 0;
        g_ytm.thumb_loaded[i] = 0;
    }
}

static void *ytm_thumb_thread_fn(void *arg) {
    int my_gen = (int)(intptr_t)arg;
    if (wos_ytm_ensure_bins() != 0) return NULL;

    char urls[YTM_MAX_ITEMS][320];
    int n = 0;
    pthread_mutex_lock(&g_ytm_mtx);
    if (my_gen != g_ytm.thumb_task_gen) { pthread_mutex_unlock(&g_ytm_mtx); return NULL; }
    n = g_ytm.item_count;
    if (n > YTM_MAX_ITEMS) n = YTM_MAX_ITEMS;
    for (int i = 0; i < n; i++) {
        snprintf(urls[i], sizeof(urls[i]), "%s", g_ytm.items[i].thumb_url);
        char *wp = strstr(urls[i], "=w");
        if (wp && strstr(urls[i], "googleusercontent.com")) {
            snprintf(wp, sizeof(urls[i]) - (size_t)(wp - urls[i]),
                     (i < 27) ? "=w226-h226-l90-rj" : "=w180-h180-l90-rj");
        }
    }
    pthread_mutex_unlock(&g_ytm_mtx);
    if (n <= 0) return NULL;

    /* Batch-download thumbnails in waves of 32 via curl 8.24 --parallel (-Z) (~0.4s per wave!) */
    char out_paths[YTM_MAX_ITEMS][40];
    for (int base = 0; base < n; base += 32) {
        if (my_gen != g_ytm.thumb_task_gen) return NULL;
        int cnt = n - base;
        if (cnt > 32) cnt = 32;
        const char *argv[128];
        int ac = 0;
        argv[ac++] = "/tmp/wos-curl";
        argv[ac++] = "-4";
        if ((long)time(NULL) < 1735689600L) argv[ac++] = "-k";
        else { argv[ac++] = "--cacert"; argv[ac++] = "/tmp/cacert.pem"; }
        argv[ac++] = "-sL";
        argv[ac++] = "-Z";
        argv[ac++] = "--parallel-max"; argv[ac++] = "8";
        argv[ac++] = "--max-time"; argv[ac++] = "10";
        int queued = 0;
        for (int k = 0; k < cnt; k++) {
            int i = base + k;
            if (!urls[i][0]) continue;
            snprintf(out_paths[i], sizeof(out_paths[i]), "/tmp/ytm_th_%d.jpg", i);
            unlink(out_paths[i]);
            argv[ac++] = "-o"; argv[ac++] = out_paths[i];
            argv[ac++] = urls[i];
            queued++;
        }
        argv[ac++] = NULL;

        if (queued > 0) {
            pid_t pid = fork();
            if (pid == 0) {
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
                execv("/tmp/wos-curl", (char *const *)argv);
                _exit(127);
            }
            if (pid > 0) { int st = 0; waitpid(pid, &st, 0); }
        }
        for (int k = 0; k < cnt; k++) {
            int i = base + k;
            if (my_gen != g_ytm.thumb_task_gen) return NULL;
            if (!urls[i][0]) continue;
            int w = 0, h = 0, ch = 0;
            unsigned char *rgb = stbi_load(out_paths[i], &w, &h, &ch, 3);
            if (rgb && w > 0 && h > 0) {
                pthread_mutex_lock(&g_ytm_mtx);
                if (my_gen == g_ytm.thumb_task_gen) {
                    if (g_ytm.thumb_rgb[i]) stbi_image_free(g_ytm.thumb_rgb[i]);
                    g_ytm.thumb_rgb[i] = rgb;
                    g_ytm.thumb_w[i] = w;
                    g_ytm.thumb_h[i] = h;
                    g_ytm.thumb_loaded[i] = 1;
                } else {
                    stbi_image_free(rgb);
                }
                pthread_mutex_unlock(&g_ytm_mtx);
            } else if (rgb) {
                stbi_image_free(rgb);
            }
        }
        if (my_gen == g_ytm.thumb_task_gen) {
            g_ytm.thumb_gen++;
        }
    }
    return NULL;
}

static void ytm_kick_thumbs_locked(void) {
    ytm_clear_thumbs_locked();
    int gen = ++g_ytm.thumb_task_gen;
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_thumb_thread_fn, (void *)(intptr_t)gen) == 0) {
        pthread_detach(th);
    }
}

/* ===================== Live Japanese Predictive Conversion / Search Suggestions ===================== */
static char g_ytm_sug_q[96] = "";

static void ytm_url_encode(const char *src, char *dst, size_t dst_sz) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 4 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[j++] = (char)c;
        } else if (c == ' ') {
            dst[j++] = '+';
        } else {
            dst[j++] = '%';
            dst[j++] = hex[c >> 4];
            dst[j++] = hex[c & 0x0F];
        }
    }
    dst[j] = '\0';
}

static void *ytm_suggest_thread_fn(void *arg) {
    int my_gen = (int)(intptr_t)arg;
    /* Small 120ms debounce so rapid flick typing doesn't spam requests */
    usleep(120000);
    if (my_gen != g_ytm.sug_task_gen) return NULL;

    char qenc[288];
    ytm_url_encode(g_ytm_sug_q, qenc, sizeof(qenc));
    if (!qenc[0]) return NULL;

    char url[512];
    snprintf(url, sizeof(url),
             "https://suggestqueries.google.com/complete/search?client=firefox&ds=yt&hl=ja&gl=jp&q=%s",
             qenc);
    char *resp = ytm_http_get(url, YTM_WEB_UA);
    if (!resp || my_gen != g_ytm.sug_task_gen) { free(resp); return NULL; }

    /* Response format: ["query",["cand1","cand2","cand3",...]] */
    char cands[4][64];
    int nc = 0;
    const char *p = strstr(resp, ",[");
    if (p) {
        p += 2;
        while (*p && *p != ']' && nc < 4) {
            if (*p == '"') {
                p = ytm_parse_jstr(p + 1, cands[nc], sizeof(cands[nc]));
                if (cands[nc][0]) nc++;
            } else {
                p++;
            }
        }
    }
    free(resp);

    pthread_mutex_lock(&g_ytm_mtx);
    if (my_gen == g_ytm.sug_task_gen) {
        g_ytm.sug_count = nc;
        for (int i = 0; i < nc; i++) snprintf(g_ytm.sug[i], 64, "%.63s", cands[i]);
        g_ytm.sug_gen++;
    }
    pthread_mutex_unlock(&g_ytm_mtx);
    return NULL;
}

static void wos_ytm_suggest_async(const char *query) {
    int gen = ++g_ytm.sug_task_gen;
    if (!query || !query[0]) {
        pthread_mutex_lock(&g_ytm_mtx);
        g_ytm.sug_count = 0;
        g_ytm.sug_gen++;
        pthread_mutex_unlock(&g_ytm_mtx);
        return;
    }
    snprintf(g_ytm_sug_q, sizeof(g_ytm_sug_q), "%.95s", query);
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_suggest_thread_fn, (void *)(intptr_t)gen) == 0) pthread_detach(th);
}

static void *ytm_search_thread_fn(void *arg) {
    (void)arg;
    char qesc[192];
    ytm_json_escape(g_ytm_req_query, qesc, sizeof(qesc));
    char body[512];
    snprintf(body, sizeof(body),
             "{\"context\":{\"client\":{\"clientName\":\"WEB_REMIX\","
             "\"clientVersion\":\"1.20241101.01.00\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
             "\"query\":\"%s\",\"params\":\"EgWKAQIIAWoKEAMQBBAJEAoQBQ%%3D%%3D\"}",
             qesc);

    /* IMPORTANT: WEB_REMIX search MUST NOT send TV OAuth2 Bearer token (returns 401/400)! */
    char *resp = ytm_http_post("https://music.youtube.com/youtubei/v1/search?prettyPrint=false",
                               body, YTM_WEB_UA, 0);
    ytm_item_t tmp[YTM_MAX_ITEMS];
    int n = resp ? ytm_parse_responsive_items(resp, tmp, YTM_MAX_ITEMS) : 0;
    free(resp);

    pthread_mutex_lock(&g_ytm_mtx);
    if (n > 0) {
        memcpy(g_ytm.items, tmp, (size_t)n * sizeof(ytm_item_t));
        g_ytm.item_count = n;
        g_ytm.active_tab = 3;
        snprintf(g_ytm.status, sizeof(g_ytm.status), "Search: %s (%d songs)", g_ytm_req_query, n);
        ytm_kick_thumbs_locked();
    } else {
        snprintf(g_ytm.status, sizeof(g_ytm.status), "No results / Check Wi-Fi");
    }
    g_ytm.list_gen++;
    g_ytm.busy = 0;
    g_ytm.silent_busy = 0;
    pthread_mutex_unlock(&g_ytm_mtx);
    return NULL;
}

static void wos_ytm_search_async(const char *query) {
    if (!query || !query[0]) return;
    snprintf(g_ytm_req_query, sizeof(g_ytm_req_query), "%.95s", query);
    snprintf(g_ytm.last_query, sizeof(g_ytm.last_query), "%.95s", query);
    snprintf(g_ytm.status, sizeof(g_ytm.status), "Searching: %s...", query);
    g_ytm.active_tab = 3;
    g_ytm.silent_busy = 1; /* No annoying modal popup! */
    g_ytm.busy = 1;
    g_ytm.list_gen++;
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_search_thread_fn, NULL) == 0) pthread_detach(th);
    else { g_ytm.busy = 0; g_ytm.silent_busy = 0; }
}

/* ===================== Parse TVHTML5 Dynamic Shelves + tileRenderer ===================== */
static int ytm_parse_tile_chunk(const char *start, const char *end, ytm_item_t *out, int cur_count, int max_items) {
    int count = cur_count;
    const char *p = start;
    while (count < max_items && p < end && (p = strstr(p, "\"tileRenderer\"")) != NULL && p < end) {
        p += 14;
        const char *next_tile = strstr(p, "\"tileRenderer\"");
        if (!next_tile || next_tile > end) next_tile = end;
        size_t chunk_len = (size_t)(next_tile - p);
        if (chunk_len > 12288) chunk_len = 12288;

        const char *vp = strstr(p, "\"videoId\":\"");
        if (!vp || (size_t)(vp - p) >= chunk_len) continue;
        char vid[24] = "";
        ytm_parse_jstr(vp + 11, vid, sizeof(vid));
        if (strlen(vid) != 11) continue;

        int dup = 0;
        for (int k = 0; k < count; k++) {
            if (strcmp(out[k].video_id, vid) == 0) { dup = 1; break; }
        }
        if (dup) continue;

        char thumb[320] = "";
        const char *meta = strstr(p, "\"tileMetadataRenderer\"");
        if (!meta || (size_t)(meta - p) >= chunk_len) continue;
        const char *tp = p;
        while (tp < meta) {
            const char *u = strstr(tp, "\"url\":\"https://");
            if (!u || u >= meta) break;
            ytm_parse_jstr(u + 7, thumb, sizeof(thumb));
            tp = u + 15;
        }
        char *wpos = strstr(thumb, "=w");
        if (wpos && strstr(thumb, "googleusercontent.com")) {
            snprintf(wpos, sizeof(thumb) - (size_t)(wpos - thumb), "=w544-h544-l90-rj");
        }

        char title[96] = "";
        char artist[96] = "";
        const char *end_chunk = p + chunk_len;
        const char *st = strstr(meta, "\"simpleText\":\"");
        const char *rt = strstr(meta, "\"text\":\"");
        const char *t_use = NULL;
        int t_off = 0;
        if (st && st < end_chunk && (!rt || st < rt)) { t_use = st; t_off = 14; }
        else if (rt && rt < end_chunk)                { t_use = rt; t_off = 8; }
        if (!t_use) continue;
        const char *after_t = ytm_parse_jstr(t_use + t_off, title, sizeof(title));
        if (!title[0]) continue;

        const char *li = strstr(after_t, "\"lineItemRenderer\"");
        if (li && li < end_chunk) {
            const char *ast = strstr(li, "\"simpleText\":\"");
            const char *art = strstr(li, "\"text\":\"");
            if (ast && ast < end_chunk && (!art || ast < art)) {
                ytm_parse_jstr(ast + 14, artist, sizeof(artist));
            } else if (art && art < end_chunk) {
                ytm_parse_jstr(art + 8, artist, sizeof(artist));
            }
        }
        if (!artist[0]) snprintf(artist, sizeof(artist), "YouTube Music");

        snprintf(out[count].title, sizeof(out[count].title), "%.95s", title);
        snprintf(out[count].artist, sizeof(out[count].artist), "%.95s", artist);
        snprintf(out[count].video_id, sizeof(out[count].video_id), "%.23s", vid);
        snprintf(out[count].thumb_url, sizeof(out[count].thumb_url), "%.319s", thumb);
        out[count].duration_sec = 240;
        count++;
    }
    return count;
}

static int ytm_parse_tv_shelves(const char *json, ytm_item_t *out, int max_items,
                                ytm_shelf_t *shelves, int max_shelves, int *out_shelf_count) {
    int total_items = 0;
    int sc = 0;
    const char *p = json;
    while (sc < max_shelves && total_items < max_items && (p = strstr(p, "\"shelfRenderer\"")) != NULL) {
        p += 15;
        const char *next_sh = strstr(p, "\"shelfRenderer\"");
        const char *sh_end = next_sh ? next_sh : (p + strlen(p));

        /* Extract real dynamic shelf title from shelfHeaderRenderer -> avatarLockupRenderer -> title -> runs[0].text */
        char stitle[80] = "";
        const char *hdr = strstr(p, "\"shelfHeaderRenderer\"");
        if (hdr && hdr < sh_end) {
            const char *tkey = strstr(hdr, "\"title\"");
            if (tkey && tkey < sh_end && (size_t)(tkey - hdr) < 600) {
                const char *rt = strstr(tkey, "\"text\":\"");
                const char *st = strstr(tkey, "\"simpleText\":\"");
                if (rt && rt < sh_end && (size_t)(rt - tkey) < 120) {
                    ytm_parse_jstr(rt + 8, stitle, sizeof(stitle));
                } else if (st && st < sh_end && (size_t)(st - tkey) < 120) {
                    ytm_parse_jstr(st + 14, stitle, sizeof(stitle));
                }
            }
        }

        int start_idx = total_items;
        int new_total = ytm_parse_tile_chunk(p, sh_end, out, total_items, max_items);
        int added = new_total - start_idx;
        if (added > 0) {
            snprintf(shelves[sc].title, sizeof(shelves[sc].title), "%.79s",
                     stitle[0] ? stitle : (sc == 0 ? "ピックアップ" : "おすすめ"));
            /* Dynamic iPhone-style layout: Shelf 0 = 3x3 SpeedDial Grid, odd = Compact Track List, even>=2 = 2-Col Cards */
            shelves[sc].layout_type = (sc == 0) ? 0 : ((sc % 2 == 1) ? 1 : 2);
            shelves[sc].start_idx = start_idx;
            /* Keep up to 27 items (3 swipeable 3x3 SpeedDial pages!) in Shelf 0 */
            shelves[sc].count = (sc == 0 && added > 27) ? 27 : added;
            total_items = start_idx + shelves[sc].count;
            sc++;
        }
        if (!next_sh) break;
        p = next_sh;
    }
    /* Fallback if no shelfRenderer wrapper (e.g. VLLM playlist) */
    if (total_items == 0) {
        total_items = ytm_parse_tile_chunk(json, json + strlen(json), out, 0, max_items);
        if (total_items > 0) {
            snprintf(shelves[0].title, sizeof(shelves[0].title), "Playlist");
            shelves[0].layout_type = 1;
            shelves[0].start_idx = 0;
            shelves[0].count = total_items;
            sc = 1;
        }
    }
    *out_shelf_count = sc;
    return total_items;
}

static void ytm_append_local_history(const ytm_item_t *it) {
    if (!it || !it->video_id[0]) return;
    /* Keep most-recent 30 played tracks in /mnt/sd/kurogane_ytm_history.conf (instant offline/fallback history!) */
    ytm_item_t hist[32];
    int hc = 0;
    hist[hc++] = *it;
    FILE *rf = fopen("/mnt/sd/kurogane_ytm_history.conf", "r");
    if (rf) {
        char line[600];
        while (hc < 30 && fgets(line, sizeof(line), rf)) {
            char *nl = strpbrk(line, "\r\n"); if (nl) *nl = '\0';
            char *p1 = strchr(line, '\t'); if (!p1) continue; *p1++ = '\0';
            char *p2 = strchr(p1, '\t');   if (!p2) continue; *p2++ = '\0';
            char *p3 = strchr(p2, '\t');   if (!p3) continue; *p3++ = '\0';
            if (strcmp(line, it->video_id) == 0) continue;
            memset(&hist[hc], 0, sizeof(hist[hc]));
            snprintf(hist[hc].video_id, sizeof(hist[hc].video_id), "%.23s", line);
            snprintf(hist[hc].title, sizeof(hist[hc].title), "%.95s", p1);
            snprintf(hist[hc].artist, sizeof(hist[hc].artist), "%.95s", p2);
            snprintf(hist[hc].thumb_url, sizeof(hist[hc].thumb_url), "%.319s", p3);
            hist[hc].duration_sec = 240;
            hc++;
        }
        fclose(rf);
    }
    FILE *wf = fopen("/mnt/sd/kurogane_ytm_history.conf", "w");
    if (wf) {
        for (int i = 0; i < hc; i++) {
            fprintf(wf, "%s\t%s\t%s\t%s\n", hist[i].video_id, hist[i].title, hist[i].artist, hist[i].thumb_url);
        }
        fclose(wf);
    }
}

static int ytm_load_local_history(ytm_item_t *out, int max_items) {
    FILE *rf = fopen("/mnt/sd/kurogane_ytm_history.conf", "r");
    if (!rf) return 0;
    int hc = 0;
    char line[600];
    while (hc < max_items && fgets(line, sizeof(line), rf)) {
        char *nl = strpbrk(line, "\r\n"); if (nl) *nl = '\0';
        char *p1 = strchr(line, '\t'); if (!p1) continue; *p1++ = '\0';
        char *p2 = strchr(p1, '\t');   if (!p2) continue; *p2++ = '\0';
        char *p3 = strchr(p2, '\t');   if (!p3) continue; *p3++ = '\0';
        memset(&out[hc], 0, sizeof(out[hc]));
        snprintf(out[hc].video_id, sizeof(out[hc].video_id), "%.23s", line);
        snprintf(out[hc].title, sizeof(out[hc].title), "%.95s", p1);
        snprintf(out[hc].artist, sizeof(out[hc].artist), "%.95s", p2);
        snprintf(out[hc].thumb_url, sizeof(out[hc].thumb_url), "%.319s", p3);
        out[hc].duration_sec = 240;
        hc++;
    }
    fclose(rf);
    return hc;
}

static void *ytm_browse_thread_fn(void *arg) {
    (void)arg;
    ytm_item_t tmp[YTM_MAX_ITEMS];
    ytm_shelf_t sh_tmp[YTM_MAX_SHELVES];
    int n = 0, sc = 0;
    const char *label = "ホーム";
    if (g_ytm_req_liked == 1)      label = "高評価";
    else if (g_ytm_req_liked == 2) label = "チャート";
    else if (g_ytm_req_liked == 4) label = "閲覧履歴";
    else if (g_ytm_req_liked == 5) label = "アップロード";

    /* 1. Signed-in OAuth2 endpoints: Home (FEtopics_music), Liked (VLLM), History (FEhistory), Uploads (privately_owned_tracks) */
    if (g_ytm.oauth_access_token[0] && (g_ytm_req_liked == 0 || g_ytm_req_liked == 1 || g_ytm_req_liked == 4 || g_ytm_req_liked == 5)) {
        if (g_ytm_req_liked == 5) {
            /* Uploaded songs on YouTube Music: try ANDROID_MUSIC + TVHTML5 privately_owned_tracks / landing */
            const char *up_bids[3] = {
                "FEmusic_library_privately_owned_tracks",
                "FEmusic_library_privately_owned_landing",
                "FEmusic_library_privately_owned_releases"
            };
            for (int u = 0; u < 3 && n == 0; u++) {
                char body[384];
                snprintf(body, sizeof(body),
                         "{\"context\":{\"client\":{\"clientName\":\"ANDROID_MUSIC\","
                         "\"clientVersion\":\"8.10.52\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
                         "\"browseId\":\"%s\"}", up_bids[u]);
                char *resp = ytm_http_post("https://music.youtube.com/youtubei/v1/browse?prettyPrint=false",
                                           body, YTM_AMUSIC_UA, 1);
                if (resp) {
                    n = ytm_parse_responsive_items(resp, tmp, YTM_MAX_ITEMS);
                    if (n == 0) n = ytm_parse_tv_shelves(resp, tmp, YTM_MAX_ITEMS, sh_tmp, YTM_MAX_SHELVES, &sc);
                    free(resp);
                }
            }
            if (n == 0) {
                char body[384];
                snprintf(body, sizeof(body),
                         "{\"context\":{\"client\":{\"clientName\":\"TVHTML5\","
                         "\"clientVersion\":\"7.20260707.07.00\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
                         "\"browseId\":\"FEmusic_library_privately_owned_tracks\"}");
                char *resp = ytm_http_post("https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
                                           body, YTM_TV_UA, 1);
                if (resp) {
                    n = ytm_parse_tv_shelves(resp, tmp, YTM_MAX_ITEMS, sh_tmp, YTM_MAX_SHELVES, &sc);
                    if (n == 0) n = ytm_parse_responsive_items(resp, tmp, YTM_MAX_ITEMS);
                    free(resp);
                }
            }
        } else {
            const char *tv_bid = (g_ytm_req_liked == 1) ? "VLLM" :
                                 (g_ytm_req_liked == 4) ? "FEhistory" : "FEtopics_music";
            char body[384];
            snprintf(body, sizeof(body),
                     "{\"context\":{\"client\":{\"clientName\":\"TVHTML5\","
                     "\"clientVersion\":\"7.20260707.07.00\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
                     "\"browseId\":\"%s\"}", tv_bid);
            char *resp = ytm_http_post("https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
                                       body, YTM_TV_UA, 1);
            if (resp) {
                n = ytm_parse_tv_shelves(resp, tmp, YTM_MAX_ITEMS, sh_tmp, YTM_MAX_SHELVES, &sc);
                if (n == 0) n = ytm_parse_responsive_items(resp, tmp, YTM_MAX_ITEMS);
                free(resp);
            }
            if (n == 0 && g_ytm_req_liked == 4) {
                /* Secondary Music History browse via ANDROID_MUSIC FEmusic_history */
                snprintf(body, sizeof(body),
                         "{\"context\":{\"client\":{\"clientName\":\"ANDROID_MUSIC\","
                         "\"clientVersion\":\"8.10.52\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
                         "\"browseId\":\"FEmusic_history\"}");
                resp = ytm_http_post("https://music.youtube.com/youtubei/v1/browse?prettyPrint=false",
                                     body, YTM_AMUSIC_UA, 1);
                if (resp) {
                    n = ytm_parse_responsive_items(resp, tmp, YTM_MAX_ITEMS);
                    free(resp);
                }
            }
            if (n == 0 && g_ytm_req_liked == 1) {
                snprintf(body, sizeof(body),
                         "{\"context\":{\"client\":{\"clientName\":\"TVHTML5\","
                         "\"clientVersion\":\"7.20260707.07.00\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
                         "\"browseId\":\"VLLL\"}");
                resp = ytm_http_post("https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
                                     body, YTM_TV_UA, 1);
                if (resp) {
                    n = ytm_parse_tv_shelves(resp, tmp, YTM_MAX_ITEMS, sh_tmp, YTM_MAX_SHELVES, &sc);
                    free(resp);
                }
            }
        }
    }

    /* Local Kurogane OS history fallback if History tab is empty or signed out */
    if (n == 0 && g_ytm_req_liked == 4) {
        n = ytm_load_local_history(tmp, YTM_MAX_ITEMS);
    }

    /* 2. WEB_REMIX fallback (for Charts, Guest mode, or Cookies-based Premium!) */
    if (n == 0 && g_ytm_req_liked != 4 && g_ytm_req_liked != 5) {
        const char *bid = "FEmusic_home";
        if (g_ytm_req_liked == 1)      bid = "VLLM";
        else if (g_ytm_req_liked == 2) bid = "FEmusic_charts";
        char body[384];
        snprintf(body, sizeof(body),
                 "{\"context\":{\"client\":{\"clientName\":\"WEB_REMIX\","
                 "\"clientVersion\":\"1.20241101.01.00\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
                 "\"browseId\":\"%s\"}", bid);
        char *resp = ytm_http_post("https://music.youtube.com/youtubei/v1/browse?prettyPrint=false",
                                   body, YTM_WEB_UA, 0);
        if (resp) {
            n = ytm_parse_responsive_items(resp, tmp, YTM_MAX_ITEMS);
            free(resp);
        }
        if (n > 0) {
            if (g_ytm_req_liked == 0 && n >= 9) {
                snprintf(sh_tmp[0].title, sizeof(sh_tmp[0].title), "クイックピック");
                sh_tmp[0].layout_type = 0; sh_tmp[0].start_idx = 0; sh_tmp[0].count = 9;
                snprintf(sh_tmp[1].title, sizeof(sh_tmp[1].title), "おすすめの曲");
                sh_tmp[1].layout_type = 1; sh_tmp[1].start_idx = 9; sh_tmp[1].count = n - 9;
                sc = 2;
            } else {
                snprintf(sh_tmp[0].title, sizeof(sh_tmp[0].title), "%s", label);
                sh_tmp[0].layout_type = 1; sh_tmp[0].start_idx = 0; sh_tmp[0].count = n;
                sc = 1;
            }
        }
    }

    pthread_mutex_lock(&g_ytm_mtx);
    if (n > 0) {
        memcpy(g_ytm.items, tmp, (size_t)n * sizeof(ytm_item_t));
        g_ytm.item_count = n;
        if (sc > 0) {
            memcpy(g_ytm.shelves, sh_tmp, (size_t)sc * sizeof(ytm_shelf_t));
            g_ytm.shelf_count = sc;
        } else {
            g_ytm.shelf_count = 0;
        }
        snprintf(g_ytm.status, sizeof(g_ytm.status), "%s (%d songs)%s",
                 label, n, g_ytm.is_premium ? " [Premium]" : "");
        ytm_kick_thumbs_locked();
    } else {
        snprintf(g_ytm.status, sizeof(g_ytm.status), "Failed to load (Check Wi-Fi)");
    }
    g_ytm.list_gen++;
    g_ytm.busy = 0;
    g_ytm.silent_busy = 0;
    pthread_mutex_unlock(&g_ytm_mtx);
    return NULL;
}

/* mode: 0=Home, 1=Liked Music, 2=Top Charts */
static void wos_ytm_load_tab_async(int mode) {
    if (g_ytm.busy) return;
    g_ytm_req_liked = mode;
    g_ytm.active_tab = mode;
    g_ytm.silent_busy = 0;
    snprintf(g_ytm.busy_msg, sizeof(g_ytm.busy_msg),
             mode == 1 ? "Loading Liked Music..." :
             mode == 2 ? "Loading Top Charts..." : "Loading YT Music Home...");
    g_ytm.busy = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_browse_thread_fn, NULL) == 0) pthread_detach(th);
    else g_ytm.busy = 0;
}

/* Silent background prefetch right when Wi-Fi connects (ZERO popup, instant YT Music tab!) */
static void wos_ytm_prefetch_home_silent(void) {
    if (g_ytm.busy || g_ytm.item_count > 0) return;
    wos_ytm_load_conf();
    g_ytm_req_liked = 0;
    g_ytm.active_tab = 0;
    g_ytm.silent_busy = 1;
    g_ytm.busy = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_browse_thread_fn, NULL) == 0) pthread_detach(th);
    else { g_ytm.busy = 0; g_ytm.silent_busy = 0; }
}

static void wos_ytm_load_home_async(int liked_if_premium) {
    wos_ytm_load_tab_async((liked_if_premium && g_ytm.is_premium) ? 1 : 0);
}

/* ===================== QR Code OAuth2 Device Login Thread ===================== */
static int ytm_fetch_tv_client_id(char *cid, size_t cid_sz, char *csec, size_t csec_sz) {
    char *html = ytm_http_get("https://www.youtube.com/tv", YTM_TV_UA);
    if (!html) return -1;
    const char *p = strstr(html, "id=\"base-js\"");
    if (!p) p = strstr(html, "id='base-js'");
    const char *src = p ? strstr(p, "src=\"") : NULL;
    char js_path[384] = "";
    if (src) {
        src += 5;
        size_t i = 0;
        while (src[i] && src[i] != '"' && i + 1 < sizeof(js_path)) { js_path[i] = src[i]; i++; }
        js_path[i] = '\0';
    }
    free(html);
    if (!js_path[0]) return -1;

    char js_url[512];
    if (strncmp(js_path, "http", 4) == 0) snprintf(js_url, sizeof(js_url), "%s", js_path);
    else snprintf(js_url, sizeof(js_url), "https://www.youtube.com%s", js_path);

    char *js = ytm_http_get(js_url, YTM_TV_UA);
    if (!js) return -1;
    int ok = -1;
    const char *cm = strstr(js, "clientId:\"");
    if (cm) {
        const char *after_id = ytm_parse_jstr(cm + 10, cid, cid_sz);
        /* Next quoted string right after clientId:"...",<key>:"<secret>" */
        const char *q1 = strchr(after_id, '"');
        if (q1 && (q1 - after_id) < 40) {
            ytm_parse_jstr(q1 + 1, csec, csec_sz);
            if (cid[0] && csec[0]) ok = 0;
        }
    }
    free(js);
    return ok;
}

static void *ytm_qr_login_thread_fn(void *arg) {
    (void)arg;
    snprintf(g_ytm.qr_status, sizeof(g_ytm.qr_status), "Connecting to Google OAuth2...");
    g_ytm.qr_gen++;

    char cid[160] = "", csec[96] = "";
    if (ytm_fetch_tv_client_id(cid, sizeof(cid), csec, sizeof(csec)) != 0) {
        snprintf(g_ytm.qr_status, sizeof(g_ytm.qr_status), "Failed to reach YouTube TV (Check Wi-Fi)");
        g_ytm.qr_gen++;
        return NULL;
    }
    if (g_ytm.qr_cancel) { g_ytm.qr_active = 0; g_ytm.qr_gen++; return NULL; }

    char req_body[512];
    snprintf(req_body, sizeof(req_body),
             "{\"client_id\":\"%s\","
             "\"scope\":\"http://gdata.youtube.com https://www.googleapis.com/auth/youtube-paid-content\","
             "\"device_id\":\"kurogane-xzs-602so\",\"device_model\":\"Kurogane OS\"}", cid);

    char *resp = ytm_http_post("https://www.youtube.com/o/oauth2/device/code", req_body, YTM_TV_UA, 0);
    if (!resp) {
        snprintf(g_ytm.qr_status, sizeof(g_ytm.qr_status), "OAuth2 Request Failed");
        g_ytm.qr_gen++;
        return NULL;
    }

    char dev_code[256] = "", user_code[32] = "", ver_url[160] = "https://www.google.com/device";
    int interval = 5;
    const char *dp = strstr(resp, "\"device_code\"");
    if (dp) { const char *q = strchr(dp + 13, '"'); if (q) ytm_parse_jstr(q + 1, dev_code, sizeof(dev_code)); }
    const char *up = strstr(resp, "\"user_code\"");
    if (up) { const char *q = strchr(up + 11, '"'); if (q) ytm_parse_jstr(q + 1, user_code, sizeof(user_code)); }
    const char *vp = strstr(resp, "\"verification_url\"");
    if (vp) { const char *q = strchr(vp + 18, '"'); if (q) ytm_parse_jstr(q + 1, ver_url, sizeof(ver_url)); }
    const char *ip = strstr(resp, "\"interval\"");
    if (ip) { const char *col = strchr(ip, ':'); if (col) { int iv = atoi(col + 1); if (iv >= 3 && iv <= 15) interval = iv; } }
    free(resp);

    if (!dev_code[0] || !user_code[0]) {
        snprintf(g_ytm.qr_status, sizeof(g_ytm.qr_status), "Invalid Device Code Response");
        g_ytm.qr_gen++;
        return NULL;
    }

    /* Generate razor-sharp ISO QR Code for smartphone camera! */
    char qr_text[256];
    snprintf(qr_text, sizeof(qr_text), "%s?user_code=%s", ver_url, user_code);
    uint8_t temp_buf[qrcodegen_BUFFER_LEN_MAX];
    uint8_t qr_buf[qrcodegen_BUFFER_LEN_MAX];
    int ok_qr = qrcodegen_encodeText(qr_text, temp_buf, qr_buf,
                                     qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                     qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true);
    pthread_mutex_lock(&g_ytm_mtx);
    snprintf(g_ytm.qr_url, sizeof(g_ytm.qr_url), "%s", qr_text);
    snprintf(g_ytm.qr_user_code, sizeof(g_ytm.qr_user_code), "%s", user_code);
    if (ok_qr) {
        memcpy(g_ytm.qr_modules, qr_buf, sizeof(g_ytm.qr_modules));
        g_ytm.qr_size = qrcodegen_getSize(qr_buf);
        g_ytm.qr_ready = 1;
    }
    snprintf(g_ytm.qr_status, sizeof(g_ytm.qr_status), "Scan QR with smartphone & approve!");
    g_ytm.qr_gen++;
    pthread_mutex_unlock(&g_ytm_mtx);

    /* Poll Google OAuth2 token endpoint until approved or cancelled (up to 10 minutes) */
    for (int tries = 0; tries < 120 && !g_ytm.qr_cancel && g_ytm.qr_active; tries++) {
        for (int s = 0; s < interval * 5 && !g_ytm.qr_cancel && g_ytm.qr_active; s++) usleep(200000);
        if (g_ytm.qr_cancel || !g_ytm.qr_active) break;

        char pbody[768];
        snprintf(pbody, sizeof(pbody),
                 "{\"client_id\":\"%s\",\"client_secret\":\"%s\","
                 "\"code\":\"%s\",\"grant_type\":\"http://oauth.net/grant_type/device/1.0\"}",
                 cid, csec, dev_code);
        char *presp = ytm_http_post("https://www.youtube.com/o/oauth2/token", pbody, YTM_TV_UA, 0);
        if (!presp) continue;
        const char *at = strstr(presp, "\"access_token\"");
        if (at) {
            char acc[512] = "", ref[512] = "";
            const char *q = strchr(at + 14, '"');
            if (q) ytm_parse_jstr(q + 1, acc, sizeof(acc));
            const char *rt = strstr(presp, "\"refresh_token\"");
            if (rt) { const char *q2 = strchr(rt + 15, '"'); if (q2) ytm_parse_jstr(q2 + 1, ref, sizeof(ref)); }
            int exp = 3600;
            const char *ep = strstr(presp, "\"expires_in\"");
            if (ep) { const char *col = strchr(ep, ':'); if (col) exp = atoi(col + 1); }
            free(presp);

            if (acc[0]) {
                pthread_mutex_lock(&g_ytm_mtx);
                snprintf(g_ytm.oauth_client_id, sizeof(g_ytm.oauth_client_id), "%s", cid);
                snprintf(g_ytm.oauth_client_secret, sizeof(g_ytm.oauth_client_secret), "%s", csec);
                snprintf(g_ytm.oauth_access_token, sizeof(g_ytm.oauth_access_token), "%s", acc);
                if (ref[0]) snprintf(g_ytm.oauth_refresh_token, sizeof(g_ytm.oauth_refresh_token), "%s", ref);
                g_ytm.oauth_expiry = (long)time(NULL) + (exp > 60 ? exp : 3600);
                g_ytm.is_premium = 1;
                ytm_save_oauth_conf();
                snprintf(g_ytm.status, sizeof(g_ytm.status), "Signed In (YouTube Music Premium)");
                g_ytm.qr_active = 0;
                g_ytm.qr_ready = 0;
                g_ytm.qr_gen++;
                g_ytm.list_gen++;
                pthread_mutex_unlock(&g_ytm_mtx);
                /* Automatically load personalized YouTube Music Home! */
                wos_ytm_load_tab_async(0);
                return NULL;
            }
        } else {
            free(presp);
        }
    }
    g_ytm.qr_active = 0;
    g_ytm.qr_ready = 0;
    g_ytm.qr_gen++;
    return NULL;
}

static void wos_ytm_start_qr_login(void) {
    if (g_ytm.qr_active) return;
    g_ytm.qr_cancel = 0;
    g_ytm.qr_ready = 0;
    g_ytm.qr_size = 0;
    g_ytm.qr_user_code[0] = '\0';
    snprintf(g_ytm.qr_status, sizeof(g_ytm.qr_status), "Generating QR Code...");
    g_ytm.qr_active = 1;
    g_ytm.qr_gen++;
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_qr_login_thread_fn, NULL) == 0) pthread_detach(th);
    else g_ytm.qr_active = 0;
}

static void wos_ytm_cancel_qr_login(void) {
    g_ytm.qr_cancel = 1;
    g_ytm.qr_active = 0;
    g_ytm.qr_ready = 0;
    g_ytm.qr_gen++;
}

/* ===================== Async Player Stream Resolver ===================== */
static int g_ytm_play_req_idx = -1;

/* Exact JSON array end finder (handles nested arrays [...] and escaped strings cleanly!) */
static const char *ytm_find_array_end(const char *arr_open) {
    if (!arr_open || *arr_open != '[') return NULL;
    int depth = 0, in_str = 0;
    for (const char *p = arr_open; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == '"') in_str = 0;
        } else {
            if (*p == '"') in_str = 1;
            else if (*p == '[') depth++;
            else if (*p == ']') {
                depth--;
                if (depth == 0) return p;
            }
        }
    }
    return NULL;
}

static int ytm_extract_best_audio(const char *json, char *out_url, size_t url_sz,
                                  int *out_itag, int *out_kbps, int *out_dur, long *out_clen) {
    /* Extract lengthSeconds if present */
    const char *lp = strstr(json, "\"lengthSeconds\":\"");
    if (lp) {
        int d = atoi(lp + 17);
        if (d > 0) *out_dur = d;
    }

    const char *af = strstr(json, "\"adaptiveFormats\":[");
    if (!af) return -1;
    const char *af_end = ytm_find_array_end(af + 18);
    if (!af_end) af_end = af + strlen(af);

    int best_score = -1;
    int best_itag = 0;
    int best_kbps = 0;
    long best_clen = 0;
    char best_url[4096] = "";

    const char *p = af;
    while (p < af_end && (p = strstr(p, "{\"itag\":")) != NULL && p < af_end) {
        int itag = atoi(p + 8);
        const char *end = strstr(p + 8, "{\"itag\":");
        if (!end || end > af_end) end = af_end;
        size_t span = (size_t)(end - p);
        if (span > 8192) span = 8192;

        /* Must be audio/ and have direct googlevideo.com/videoplayback URL inside this format object */
        const char *mp = strstr(p, "\"mimeType\":\"audio/");
        const char *up = strstr(p, "\"url\":\"https://");
        if (mp && up && (size_t)(mp - p) < span && (size_t)(up - p) < span) {
            int br = 0;
            const char *bp = strstr(p, "\"bitrate\":");
            if (bp && (size_t)(bp - p) < span) br = atoi(bp + 10) / 1000;
            long cl = 0;
            const char *cp = strstr(p, "\"contentLength\":\"");
            if (cp && (size_t)(cp - p) < span) cl = atol(cp + 17);

            /* Quality ranking: 141 (256k AAC Premium) > 251 (160k Opus) > 140 (128k AAC) > others */
            int score = 10 + br;
            if (itag == 141)      score = 10000;
            else if (itag == 251) score = 8000;
            else if (itag == 140) score = 7000;
            else if (itag == 250) score = 5000;

            if (score > best_score) {
                char u[4096] = "";
                ytm_parse_jstr(up + 7, u, sizeof(u));
                if (strncmp(u, "https://", 8) == 0 && strstr(u, "googlevideo.com/videoplayback") != NULL) {
                    best_score = score;
                    best_itag = itag;
                    best_kbps = br > 0 ? br : (itag == 141 ? 256 : itag == 251 ? 160 : 128);
                    best_clen = cl;
                    snprintf(best_url, sizeof(best_url), "%s", u);
                }
            }
        }
        if (end >= af_end) break;
        p = end;
    }

    if (best_score < 0 || !best_url[0]) return -1;
    snprintf(out_url, url_sz, "%s", best_url);
    *out_itag = best_itag;
    *out_kbps = best_kbps;
    if (out_clen) *out_clen = best_clen;
    return 0;
}

/* Turbo parallel &range= RAM downloader (512KB chunks -> single wave in ~0.4s for instant 20ms lyric seek!)
 * Includes automatic 2-pass retry for any missing/short chunks over Wi-Fi! */
static int ytm_download_track_ram(const char *url, const char *ua, long clen, const char *dst_path, int my_gen) {
    if (!url || !url[0] || clen <= 0 || clen > 24L * 1024L * 1024L) return -1; /* >24MB uses streaming fallback */
    const long chunk_sz = 524288L; /* 512 KB per &range= chunk (~8 chunks for 3.7MB = 1 parallel wave!) */
    int nchunks = (int)((clen + chunk_sz - 1) / chunk_sz);
    if (nchunks <= 0 || nchunks > 64) return -1;

    char **urls = (char **)calloc((size_t)nchunks, sizeof(char *));
    char (*paths)[40] = (char (*)[40])calloc((size_t)nchunks, 40);
    if (!urls || !paths) { free(urls); free(paths); return -1; }

    int ok_all = 1;
    for (int ci = 0; ci < nchunks; ci++) {
        long s = (long)ci * chunk_sz;
        long e = s + chunk_sz - 1;
        if (e >= clen) e = clen - 1;
        snprintf(paths[ci], 40, "/tmp/ytm_c_%d_%d.bin", my_gen, ci);
        unlink(paths[ci]);
        size_t ulen = strlen(url) + 48;
        urls[ci] = (char *)malloc(ulen);
        if (!urls[ci]) { ok_all = 0; break; }
        snprintf(urls[ci], ulen, "%s&range=%ld-%ld", url, s, e);
    }

    /* Up to 2 passes: pass 0 downloads all chunks in parallel, pass 1 retries only any failed/short chunks */
    for (int pass = 0; pass < 2 && ok_all; pass++) {
        int pending[96];
        int npend = 0;
        for (int ci = 0; ci < nchunks; ci++) {
            long s = (long)ci * chunk_sz;
            long e = s + chunk_sz - 1;
            if (e >= clen) e = clen - 1;
            long exp_sz = e - s + 1;
            struct stat sb;
            if (stat(paths[ci], &sb) == 0 && sb.st_size == exp_sz) continue;
            unlink(paths[ci]);
            pending[npend++] = ci;
        }
        if (npend == 0) break;

        for (int base = 0; base < npend && ok_all; base += 24) {
            if (my_gen != g_ytm.play_task_gen) { ok_all = 0; break; }
            int cnt = npend - base;
            if (cnt > 24) cnt = 24;
            const char *argv[120];
            int ac = 0;
            argv[ac++] = "/tmp/wos-curl";
            argv[ac++] = "-4"; /* Match /player IPv4 &ip= binding -> ZERO googlevideo HTTP 403! */
            if ((long)time(NULL) < 1735689600L) argv[ac++] = "-k";
            else { argv[ac++] = "--cacert"; argv[ac++] = "/tmp/cacert.pem"; }
            argv[ac++] = "-fsL";
            argv[ac++] = "-Z";
            argv[ac++] = "--parallel-max"; argv[ac++] = (pass == 0) ? "6" : "3";
            argv[ac++] = "--max-time"; argv[ac++] = "15";
            argv[ac++] = "-A"; argv[ac++] = ua;

            for (int k = 0; k < cnt; k++) {
                int ci = pending[base + k];
                argv[ac++] = "-o"; argv[ac++] = paths[ci];
                argv[ac++] = urls[ci];
            }
            argv[ac++] = NULL;

            pid_t pid = fork();
            if (pid == 0) {
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
                execv("/tmp/wos-curl", (char *const *)argv);
                _exit(127);
            }
            if (pid > 0) { int st = 0; waitpid(pid, &st, 0); }
            else ok_all = 0;
        }
    }

    /* Concatenate verified byte-exact chunks into RAM file */
    if (ok_all && my_gen == g_ytm.play_task_gen) {
        char tmp_dst[144];
        snprintf(tmp_dst, sizeof(tmp_dst), "%s.tmp", dst_path);
        int out = open(tmp_dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        long written = 0;
        if (out >= 0) {
            unsigned char cpbuf[65536];
            for (int ci = 0; ci < nchunks && ok_all; ci++) {
                long s = (long)ci * chunk_sz;
                long e = s + chunk_sz - 1;
                if (e >= clen) e = clen - 1;
                long exp_sz = e - s + 1;
                struct stat sb;
                if (stat(paths[ci], &sb) != 0 || sb.st_size != exp_sz) { ok_all = 0; break; }
                int in = open(paths[ci], O_RDONLY | O_CLOEXEC);
                if (in < 0) { ok_all = 0; break; }
                ssize_t rn;
                while ((rn = read(in, cpbuf, sizeof(cpbuf))) > 0) {
                    if (write(out, cpbuf, (size_t)rn) != rn) { ok_all = 0; break; }
                    written += rn;
                }
                close(in);
            }
            close(out);
            if (ok_all && written == clen) {
                rename(tmp_dst, dst_path);
            } else {
                unlink(tmp_dst);
                ok_all = 0;
            }
        } else {
            ok_all = 0;
        }
    }

    for (int ci = 0; ci < nchunks; ci++) {
        if (paths[ci][0]) unlink(paths[ci]);
        free(urls[ci]);
    }
    free(urls);
    free(paths);
    return ok_all ? 0 : -1;
}

static void ytm_log_tier_resp(FILE *plog, const char *tag, const char *resp, int ok, int itag, long clen) {
    if (!plog) return;
    if (!resp) { fprintf(plog, "%s: resp=NULL\n", tag); fflush(plog); return; }
    char pst[48] = "?", prsn[96] = "";
    const char *ps = strstr(resp, "\"playabilityStatus\"");
    if (ps) {
        const char *st = strstr(ps, "\"status\":\"");
        if (st && (st - ps) < 512) ytm_parse_jstr(st + 10, pst, sizeof(pst));
        const char *rs = strstr(ps, "\"reason\":\"");
        if (rs && (rs - ps) < 1024) ytm_parse_jstr(rs + 10, prsn, sizeof(prsn));
    }
    int has_af = (strstr(resp, "\"adaptiveFormats\"") != NULL) ? 1 : 0;
    int has_sc = (strstr(resp, "\"signatureCipher\"") != NULL) ? 1 : 0;
    fprintf(plog, "%s: len=%zu ok=%d itag=%d clen=%ld ps=%s af=%d sc=%d rsn=%s\n",
            tag, strlen(resp), ok, itag, clen, pst, has_af, has_sc, prsn);
    fflush(plog);
}

static int ytm_try_player_tier(FILE *plog, const char *tag, const char *endpoint,
                               const char *body, const char *ua, int with_auth,
                               char *url, size_t url_sz, char *used_ua, size_t ua_sz,
                               int *itag, int *kbps, int *dur, long *clen) {
    char *resp = ytm_http_post(endpoint, body, ua, with_auth);
    if (!resp) {
        ytm_log_tier_resp(plog, tag, NULL, -1, 0, 0);
        return -1;
    }
    int ok = ytm_extract_best_audio(resp, url, url_sz, itag, kbps, dur, clen);
    ytm_log_tier_resp(plog, tag, resp, ok, *itag, *clen);
    free(resp);
    if (ok == 0) snprintf(used_ua, ua_sz, "%s", ua);
    return ok;
}

static void ytm_refresh_visitor_data(void) {
    g_ytm_visitor_data[0] = '\0';
    const char *vbody = "{\"context\":{\"client\":{\"clientName\":\"IOS_PRODUCER\","
                        "\"clientVersion\":\"0.147.945\",\"deviceMake\":\"Apple\","
                        "\"deviceModel\":\"iPhone16,2\",\"osName\":\"iPhone\","
                        "\"osVersion\":\"18.3.2.22D82\",\"hl\":\"ja\",\"gl\":\"JP\"}}}";
    char *vr = ytm_http_post("https://www.youtube.com/youtubei/v1/visitor_id?prettyPrint=false",
                             vbody, YTM_IPROD_UA, 0);
    if (vr) {
        const char *vp = strstr(vr, "\"visitorData\":\"");
        if (vp) {
            char vtmp[256] = "";
            ytm_parse_jstr(vp + 15, vtmp, sizeof(vtmp));
            if (strlen(vtmp) >= 12) snprintf(g_ytm_visitor_data, sizeof(g_ytm_visitor_data), "%s", vtmp);
        }
        free(vr);
    }
}

static void *ytm_play_thread_fn(void *arg) {
    int my_gen = (int)(intptr_t)arg;
    int idx = g_ytm_play_req_idx;
    ytm_item_t item;
    pthread_mutex_lock(&g_ytm_mtx);
    if (idx < 0 || idx >= g_ytm.item_count || my_gen != g_ytm.play_task_gen) {
        g_ytm.busy = 0; g_ytm.silent_busy = 0;
        pthread_mutex_unlock(&g_ytm_mtx);
        return NULL;
    }
    item = g_ytm.items[idx];
    pthread_mutex_unlock(&g_ytm_mtx);

    char url[4096] = "";
    char used_ua[256] = YTM_IPROD_UA;
    int itag = 0, kbps = 0, dur = item.duration_sec;
    long clen = 0;
    int ok = -1;
    int has_oauth = (g_ytm.oauth_access_token[0] || g_ytm.oauth_refresh_token[0]) ? 1 : 0;

    FILE *plog = fopen("/tmp/ytm_play.log", "w");
    if (plog) { fprintf(plog, "vid=%s title=%s oauth=%d\n", item.video_id, item.title, has_oauth); fflush(plog); }

    char body_iprod[640];
    snprintf(body_iprod, sizeof(body_iprod),
             "{\"context\":{\"client\":{\"clientName\":\"IOS_PRODUCER\","
             "\"clientVersion\":\"0.147.945\",\"deviceMake\":\"Apple\","
             "\"deviceModel\":\"iPhone16,2\",\"osName\":\"iPhone\","
             "\"osVersion\":\"18.3.2.22D82\",\"hl\":\"ja\",\"gl\":\"JP\"}},"
             "\"videoId\":\"%s\",\"contentCheckOk\":true,\"racyCheckOk\":true}",
             item.video_id);

    /* Resilient 4-tier IPv4 IOS_PRODUCER resolver (100% full-track HTTP 200, ~0.19s on T1!):
     * T1: www.youtube.com with cached visitorData
     * T2: music.youtube.com (different edge frontend + Origin)
     * T3: fetch fresh visitorData via /youtubei/v1/visitor_id -> retry www.youtube.com
     * T4: clean music.youtube.com without visitorData */
    if (ok != 0 && my_gen == g_ytm.play_task_gen)
        ok = ytm_try_player_tier(plog, "T1_IPROD",
                                 "https://www.youtube.com/youtubei/v1/player?prettyPrint=false",
                                 body_iprod, YTM_IPROD_UA, 0,
                                 url, sizeof(url), used_ua, sizeof(used_ua), &itag, &kbps, &dur, &clen);
    if (ok != 0 && my_gen == g_ytm.play_task_gen)
        ok = ytm_try_player_tier(plog, "T2_IPROD_M",
                                 "https://music.youtube.com/youtubei/v1/player?prettyPrint=false",
                                 body_iprod, YTM_IPROD_UA, 0,
                                 url, sizeof(url), used_ua, sizeof(used_ua), &itag, &kbps, &dur, &clen);
    if (ok != 0 && my_gen == g_ytm.play_task_gen) {
        ytm_refresh_visitor_data();
        if (my_gen == g_ytm.play_task_gen)
            ok = ytm_try_player_tier(plog, "T3_IPROD_V",
                                     "https://www.youtube.com/youtubei/v1/player?prettyPrint=false",
                                     body_iprod, YTM_IPROD_UA, 0,
                                     url, sizeof(url), used_ua, sizeof(used_ua), &itag, &kbps, &dur, &clen);
    }
    if (ok != 0 && my_gen == g_ytm.play_task_gen) {
        g_ytm_visitor_data[0] = '\0';
        ok = ytm_try_player_tier(plog, "T4_IPROD_CLEAN",
                                 "https://music.youtube.com/youtubei/v1/player?prettyPrint=false",
                                 body_iprod, YTM_IPROD_UA, 0,
                                 url, sizeof(url), used_ua, sizeof(used_ua), &itag, &kbps, &dur, &clen);
    }

    /* Self-healing network recovery: if Wi-Fi / DHCP / router ARP dropped during screen-off playback,
     * heal Wi-Fi + renew DHCP automatically and retry resolving the song so music NEVER goes silent! */
    if (ok != 0 && my_gen == g_ytm.play_task_gen) {
        if (plog) { fprintf(plog, "NET_HEAL: attempting Wi-Fi/DHCP self-heal...\n"); fflush(plog); }
        int hrc = wos_wifi_self_heal_sync();
        if (plog) { fprintf(plog, "NET_HEAL: rc=%d\n", hrc); fflush(plog); }
        if (hrc == 0 && my_gen == g_ytm.play_task_gen) {
            ok = ytm_try_player_tier(plog, "T5_HEAL_W",
                                     "https://www.youtube.com/youtubei/v1/player?prettyPrint=false",
                                     body_iprod, YTM_IPROD_UA, 0,
                                     url, sizeof(url), used_ua, sizeof(used_ua), &itag, &kbps, &dur, &clen);
            if (ok != 0 && my_gen == g_ytm.play_task_gen)
                ok = ytm_try_player_tier(plog, "T6_HEAL_M",
                                         "https://music.youtube.com/youtubei/v1/player?prettyPrint=false",
                                         body_iprod, YTM_IPROD_UA, 0,
                                         url, sizeof(url), used_ua, sizeof(used_ua), &itag, &kbps, &dur, &clen);
        }
    }

    if (my_gen != g_ytm.play_task_gen) { if (plog) fclose(plog); return NULL; }
    if (ok == 0) ytm_append_local_history(&item);

    /* INSTANT PLAYBACK (~0.30s from tap!): Start streaming audio IMMEDIATELY before waiting for
     * full RAM cache or hi-res cover art download (both finish asynchronously in background!) */
    pthread_mutex_lock(&g_ytm_mtx);
    if (my_gen == g_ytm.play_task_gen) {
        if (ok == 0) {
            snprintf(g_ytm.stream_url, sizeof(g_ytm.stream_url), "%s", url);
            snprintf(g_ytm.stream_ua, sizeof(g_ytm.stream_ua), "%s", used_ua);
            g_ytm.stream_local_file[0] = '\0'; /* Background RAM cache will populate this for 20ms seek! */
            g_ytm.stream_content_len = clen;
            snprintf(g_ytm.stream_title, sizeof(g_ytm.stream_title), "%.95s", item.title);
            snprintf(g_ytm.stream_artist, sizeof(g_ytm.stream_artist), "%.95s", item.artist);
            g_ytm.stream_duration_sec = dur > 0 ? dur : 240;
            g_ytm.stream_itag = itag;
            g_ytm.stream_bitrate_kbps = kbps;
            g_ytm.stream_has_art = 0;
            g_ytm.playing_ytm_idx = idx;
            if (itag == 141)      snprintf(g_ytm.stream_codec, sizeof(g_ytm.stream_codec), "YTM 256k AAC (Premium)");
            else if (itag == 251) snprintf(g_ytm.stream_codec, sizeof(g_ytm.stream_codec), "YTM %dk OPUS", kbps);
            else                  snprintf(g_ytm.stream_codec, sizeof(g_ytm.stream_codec), "YTM %dk AAC", kbps);
            snprintf(g_ytm.status, sizeof(g_ytm.status), "Playing: %s", g_ytm.stream_codec);
            g_ytm.stream_ready_gen++;
        } else {
            snprintf(g_ytm.status, sizeof(g_ytm.status), "取得エラー (もう一度タップ)");
        }
        g_ytm.busy = 0;
        g_ytm.silent_busy = 0;
    }
    pthread_mutex_unlock(&g_ytm_mtx);

    /* Background Phase 1: Upgrade hi-res artwork seamlessly while song is ALREADY playing! */
    if (ok == 0 && my_gen == g_ytm.play_task_gen && item.thumb_url[0]) {
        if (ytm_download_file(item.thumb_url, "/tmp/ytm_art.jpg", YTM_WEB_UA) == 0 &&
            my_gen == g_ytm.play_task_gen) {
            pthread_mutex_lock(&g_ytm_mtx);
            if (my_gen == g_ytm.play_task_gen) {
                g_ytm.stream_has_art = 1;
                g_ytm_art_ready_gen++;
            }
            pthread_mutex_unlock(&g_ytm_mtx);
        }
    }

    /* Background Phase 2: Full RAM cache (~0.4s) so lyric-tap seek is instant 20ms! */
    if (ok == 0 && my_gen == g_ytm.play_task_gen && clen > 0 && clen <= 24L * 1024L * 1024L) {
        static int cache_slot = 0;
        cache_slot ^= 1;
        char cpath[128];
        snprintf(cpath, sizeof(cpath), "/tmp/ytm_track_%d.%s", cache_slot, (itag == 251 || itag == 250) ? "webm" : "m4a");
        int dl_rc = ytm_download_track_ram(url, used_ua, clen, cpath, my_gen);
        if (plog) { fprintf(plog, "BG_DL: rc=%d path=%s\n", dl_rc, cpath); fflush(plog); }
        if (dl_rc == 0 && my_gen == g_ytm.play_task_gen) {
            pthread_mutex_lock(&g_ytm_mtx);
            if (my_gen == g_ytm.play_task_gen) {
                snprintf(g_ytm.stream_local_file, sizeof(g_ytm.stream_local_file), "%s", cpath);
            }
            pthread_mutex_unlock(&g_ytm_mtx);
        }
    }
    if (plog) fclose(plog);
    return NULL;
}

static void wos_ytm_play_async(int idx) {
    if (idx < 0 || idx >= g_ytm.item_count) return;
    int gen = ++g_ytm.play_task_gen;
    g_ytm_play_req_idx = idx;
    /* Immediately pre-populate Now Playing metadata so UI transitions INSTANTLY with ZERO loading popup! */
    pthread_mutex_lock(&g_ytm_mtx);
    snprintf(g_ytm.stream_title, sizeof(g_ytm.stream_title), "%.95s", g_ytm.items[idx].title);
    snprintf(g_ytm.stream_artist, sizeof(g_ytm.stream_artist), "%.95s", g_ytm.items[idx].artist);
    g_ytm.stream_duration_sec = g_ytm.items[idx].duration_sec > 0 ? g_ytm.items[idx].duration_sec : 240;
    g_ytm.playing_ytm_idx = idx;
    g_ytm.silent_busy = 1; /* ZERO modal loading animation! */
    g_ytm.busy = 1;
    pthread_mutex_unlock(&g_ytm_mtx);
    pthread_t th;
    if (pthread_create(&th, NULL, ytm_play_thread_fn, (void *)(intptr_t)gen) == 0) pthread_detach(th);
    else { g_ytm.busy = 0; g_ytm.silent_busy = 0; }
}

#endif /* KUROGANE_YTM_H */
