#ifndef KUROGANE_LYRICS_H
#define KUROGANE_LYRICS_H

#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * Kurogane OS Synced Lyrics Engine (Local .lrc + Online LRCLIB Synced/Plain Lyrics)
 * Zero external dependencies; fetches asynchronously on track change without blocking UI or audio.
 */

#define LYRICS_MAX_LINES 256

typedef struct {
    int  time_ms;     /* >= 0 for synced LRC lines, -1 for plain text lines */
    char text[160];
} lyric_line_t;

typedef struct {
    volatile int visible;       /* 0 = Jacket Art, 1 = Synced Lyrics View */
    volatile int loading;
    volatile int synced;        /* 1 = timestamped LRC, 0 = plain lyrics */
    volatile int gen;
    volatile int task_gen;
    int  line_count;
    char status[64];
    lyric_line_t lines[LYRICS_MAX_LINES];
} kurogane_lyrics_t;

static kurogane_lyrics_t g_lyrics = { 0, 0, 0, 0, 0, 0, "歌詞を読み込み中...", { { 0, "" } } };
static pthread_mutex_t g_lyrics_mtx = PTHREAD_MUTEX_INITIALIZER;

static int lyrics_parse_text(const char *raw, int is_synced, lyric_line_t *out, int max_lines) {
    int n = 0;
    const char *p = raw;
    while (*p && n < max_lines) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;

        char line[256];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        if (is_synced) {
            /* Parse [mm:ss.xx] or [mm:ss] */
            char *s = line;
            if (s[0] == '[' && isdigit((unsigned char)s[1])) {
                int mm = atoi(s + 1);
                char *col = strchr(s + 1, ':');
                char *rb  = strchr(s + 1, ']');
                if (col && rb && col < rb) {
                    double sec = atof(col + 1);
                    int tms = (int)(mm * 60000.0 + sec * 1000.0 + 0.5);
                    char *txt = rb + 1;
                    while (*txt == ' ' || *txt == '\t') txt++;
                    if (*txt) {
                        out[n].time_ms = tms;
                        snprintf(out[n].text, sizeof(out[n].text), "%.159s", txt);
                        n++;
                    }
                }
            }
        } else {
            char *txt = line;
            while (*txt == ' ' || *txt == '\t') txt++;
            if (*txt) {
                out[n].time_ms = -1;
                snprintf(out[n].text, sizeof(out[n].text), "%.159s", txt);
                n++;
            }
        }

        if (!eol) break;
        p = eol + 1;
    }
    return n;
}

/* Parse a JSON string field allowing \n to stay as real '\n' for lyrics! */
static int lyrics_extract_json_field(const char *json, const char *key, char *out, size_t out_sz) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && i + 4 < out_sz) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n')      { out[i++] = '\n'; p++; }
            else if (*p == 'r') { p++; }
            else if (*p == 't') { out[i++] = ' '; p++; }
            else if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
                int h0 = ytm_hex_val(p[1]), h1 = ytm_hex_val(p[2]),
                    h2 = ytm_hex_val(p[3]), h3 = ytm_hex_val(p[4]);
                if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                    uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                    p += 5;
                    i += ytm_utf8_encode(cp, out + i, out_sz - 1 - i);
                } else {
                    out[i++] = *p++;
                }
            } else {
                out[i++] = *p++;
            }
        } else {
            out[i++] = *p++;
        }
    }
    out[i] = '\0';
    return (i > 0) ? 0 : -1;
}

static void lyrics_clean_query(const char *src, char *dst, size_t dst_sz) {
    /* Strip common noise like "(Official Music Video)", "[MV]", "• 123万回", etc. for higher LRCLIB hit rate */
    size_t j = 0;
    int in_paren = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        /* Stop at YouTube metadata separator " • " (E2 80 A2) */
        if (c == 0xE2 && (unsigned char)src[i + 1] == 0x80 && (unsigned char)src[i + 2] == 0xA2) break;
        if (c == '(' || c == '[' || c == '{') { in_paren++; continue; }
        if (c == ')' || c == ']' || c == '}') { if (in_paren > 0) in_paren--; continue; }
        if (in_paren > 0) continue;
        dst[j++] = (char)c;
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = '\0';
}

typedef struct {
    int  gen;
    char title[128];
    char artist[128];
    char local_path[256];
} lyrics_req_t;

static void *lyrics_fetch_thread_fn(void *arg) {
    lyrics_req_t *req = (lyrics_req_t *)arg;
    int my_gen = req->gen;
    lyric_line_t *tmp = (lyric_line_t *)calloc(LYRICS_MAX_LINES, sizeof(lyric_line_t));
    int n = 0, is_synced = 0;

    /* 1. Try local sidecar .lrc file first (instant 0ms for SD tracks!) */
    if (tmp && req->local_path[0] && strncmp(req->local_path, "ytm://", 6) != 0) {
        const char *dot = strrchr(req->local_path, '.');
        if (dot) {
            char lrc_path[264];
            size_t blen = (size_t)(dot - req->local_path);
            if (blen < 256) {
                memcpy(lrc_path, req->local_path, blen);
                snprintf(lrc_path + blen, sizeof(lrc_path) - blen, ".lrc");
                FILE *f = fopen(lrc_path, "rb");
                if (f) {
                    fseek(f, 0, SEEK_END);
                    long sz = ftell(f);
                    fseek(f, 0, SEEK_SET);
                    if (sz > 0 && sz < 128 * 1024) {
                        char *raw = (char *)malloc((size_t)sz + 1);
                        if (raw) {
                            size_t got = fread(raw, 1, (size_t)sz, f);
                            raw[got] = '\0';
                            n = lyrics_parse_text(raw, 1, tmp, LYRICS_MAX_LINES);
                            if (n > 0) is_synced = 1;
                            else n = lyrics_parse_text(raw, 0, tmp, LYRICS_MAX_LINES);
                            free(raw);
                        }
                    }
                    fclose(f);
                }
            }
        }
    }

    /* 2. Online LRCLIB synced/plain lyrics fetch (works for BOTH YouTube Music & Local SD tracks!) */
    if (tmp && n == 0 && my_gen == g_lyrics.task_gen && req->title[0] && wos_ytm_ensure_bins() == 0) {
        char ct[96], ca[96];
        lyrics_clean_query(req->title, ct, sizeof(ct));
        lyrics_clean_query(req->artist, ca, sizeof(ca));
        if (!ct[0]) snprintf(ct, sizeof(ct), "%.95s", req->title);

        char queries[2][192];
        int nq = 0;
        if (ca[0] && strcasecmp(ca, "YouTube Music") != 0 && strcasecmp(ca, "SD Music") != 0) {
            snprintf(queries[nq++], sizeof(queries[0]), "%s %s", ct, ca);
        }
        snprintf(queries[nq++], sizeof(queries[0]), "%s", ct);

        char *lbuf = (char *)malloc(32768);
        for (int qi = 0; qi < nq && n == 0 && lbuf && my_gen == g_lyrics.task_gen; qi++) {
            char qenc[384];
            ytm_url_encode(queries[qi], qenc, sizeof(qenc));
            char url[512];
            snprintf(url, sizeof(url), "https://lrclib.net/api/search?q=%s", qenc);
            char *resp = ytm_http_get(url, "Kurogane OS/11.6");
            if (resp) {
                if (lyrics_extract_json_field(resp, "syncedLyrics", lbuf, 32768) == 0) {
                    n = lyrics_parse_text(lbuf, 1, tmp, LYRICS_MAX_LINES);
                    if (n > 0) is_synced = 1;
                }
                if (n == 0 && lyrics_extract_json_field(resp, "plainLyrics", lbuf, 32768) == 0) {
                    n = lyrics_parse_text(lbuf, 0, tmp, LYRICS_MAX_LINES);
                    is_synced = 0;
                }
                free(resp);
            }
        }
        free(lbuf);
    }

    pthread_mutex_lock(&g_lyrics_mtx);
    if (my_gen == g_lyrics.task_gen) {
        if (tmp && n > 0) {
            memcpy(g_lyrics.lines, tmp, (size_t)n * sizeof(lyric_line_t));
            g_lyrics.line_count = n;
            g_lyrics.synced = is_synced;
            snprintf(g_lyrics.status, sizeof(g_lyrics.status), is_synced ? "Synced Lyrics" : "Lyrics");
        } else {
            g_lyrics.line_count = 0;
            g_lyrics.synced = 0;
            g_lyrics.visible = 0;
            snprintf(g_lyrics.status, sizeof(g_lyrics.status), "歌詞が見つかりませんでした");
        }
        g_lyrics.loading = 0;
        g_lyrics.gen++;
    }
    pthread_mutex_unlock(&g_lyrics_mtx);

    free(tmp);
    free(req);
    return NULL;
}

static void wos_lyrics_fetch_async(const char *title, const char *artist, const char *local_path) {
    lyrics_req_t *req = (lyrics_req_t *)calloc(1, sizeof(lyrics_req_t));
    if (!req) return;
    pthread_mutex_lock(&g_lyrics_mtx);
    int gen = ++g_lyrics.task_gen;
    g_lyrics.line_count = 0;
    g_lyrics.synced = 0;
    g_lyrics.loading = 1;
    snprintf(g_lyrics.status, sizeof(g_lyrics.status), "歌詞を取得中...");
    g_lyrics.gen++;
    pthread_mutex_unlock(&g_lyrics_mtx);

    req->gen = gen;
    if (title)      snprintf(req->title, sizeof(req->title), "%.127s", title);
    if (artist)     snprintf(req->artist, sizeof(req->artist), "%.127s", artist);
    if (local_path) snprintf(req->local_path, sizeof(req->local_path), "%.255s", local_path);

    pthread_t th;
    if (pthread_create(&th, NULL, lyrics_fetch_thread_fn, req) == 0) pthread_detach(th);
    else free(req);
}

#endif /* KUROGANE_LYRICS_H */
