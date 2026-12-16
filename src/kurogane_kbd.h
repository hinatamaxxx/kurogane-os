/*
 * Kurogane OS Gboard Material You Dark On-Screen Keyboard (1080x1920 / 3.0x xxhdpi Proportions)
 *  - Authentic Gboard Dark Palette: #1B1C1E surface, #2E3035 rounded keys, #23252A fn keys, #A8C7FA action pill
 *  - Japanese 12-Key Pure Flick (no garakei multi-tap collision!), flickable 、。?!, ゛゜小 live suggestions
 *  - Exact Gboard QWERTY stagger + floating key-preview bubble + vector Backspace/Shift icons (zero tofu!)
 */
#ifndef KUROGANE_KBD_H
#define KUROGANE_KBD_H

typedef enum {
    KBD_MODE_QWERTY = 0,
    KBD_MODE_KANA9  = 1,
    KBD_MODE_SYM    = 2
} wos_kbd_mode_t;

typedef struct {
    int active;
    int is_password;
    wos_kbd_mode_t mode;
    int shift;          /* QWERTY uppercase */
    int katakana;       /* Kana9 hiragana/katakana toggle */
    char title[64];
    char buf[128];
    int len;
    int max_len;
    int last_kana_key;
    int last_kana_step;
    int last_char_bytes;
    int flick_key;      /* Active pressed 12-key flick index (0..10; 10 = 、。?!) or -1 */
    int flick_dir;      /* 0=center, 1=left, 2=up, 3=right, 4=down */
    int pressed_key;    /* Visual highlight index for QWERTY/SYM/Fn */
    int done_ok;        /* Set to 1 on OK/Search, -1 on Cancel */
    int buf_dirty;      /* Set to 1 whenever text buffer changes (triggers live suggestions!) */
} wos_kbd_t;

static wos_kbd_t g_kbd;

/* 12-key Japanese Gboard flick table: [key 0..10][dir: 0=center, 1=left, 2=up, 3=right, 4=down] */
static const char *KANA_HIRA[11][5] = {
    { "あ", "い", "う", "え", "お" },
    { "か", "き", "く", "け", "こ" },
    { "さ", "し", "す", "せ", "そ" },
    { "た", "ち", "つ", "て", "と" },
    { "な", "に", "ぬ", "ね", "の" },
    { "は", "ひ", "ふ", "へ", "ほ" },
    { "ま", "み", "む", "め", "も" },
    { "や", "（", "ゆ", "）", "よ" },
    { "ら", "り", "る", "れ", "ろ" },
    { "わ", "を", "ん", "ー", "〜" },
    { "、", "。", "？", "！", "・" }
};
static const char *KANA_KATA[11][5] = {
    { "ア", "イ", "ウ", "エ", "オ" },
    { "カ", "キ", "ク", "ケ", "コ" },
    { "サ", "シ", "ス", "セ", "ソ" },
    { "タ", "チ", "ツ", "テ", "ト" },
    { "ナ", "ニ", "ヌ", "ネ", "ノ" },
    { "ハ", "ヒ", "フ", "ヘ", "ホ" },
    { "マ", "ミ", "ム", "メ", "モ" },
    { "ヤ", "（", "ユ", "）", "ヨ" },
    { "ラ", "リ", "ル", "レ", "ロ" },
    { "ワ", "ヲ", "ン", "ー", "〜" },
    { "、", "。", "？", "！", "・" }
};

static const char *QWERTY_R0 = "qwertyuiop";
static const char *QWERTY_R1 = "asdfghjkl";
static const char *QWERTY_R2 = "zxcvbnm";
static const char *SYM_R0    = "1234567890";
static const char *SYM_R1    = "@#$_&-+()/";
static const char *SYM_R2    = "*\"':;!?";

static void kbd_open(const char *title, const char *init_text, int max_len, int is_password, wos_kbd_mode_t init_mode) {
    memset(&g_kbd, 0, sizeof(g_kbd));
    g_kbd.active = 1;
    g_kbd.is_password = is_password;
    g_kbd.mode = init_mode;
    g_kbd.max_len = (max_len > 0 && max_len < 120) ? max_len : 63;
    g_kbd.last_kana_key = -1;
    g_kbd.flick_key = -1;
    g_kbd.pressed_key = -1;
    snprintf(g_kbd.title, sizeof(g_kbd.title), "%.63s", title ? title : "Input");
    if (init_text) {
        snprintf(g_kbd.buf, sizeof(g_kbd.buf), "%.*s", g_kbd.max_len, init_text);
        g_kbd.len = (int)strlen(g_kbd.buf);
    }
}

static void kbd_append_str(const char *s) {
    int sl = (int)strlen(s);
    if (g_kbd.len + sl <= g_kbd.max_len) {
        memcpy(g_kbd.buf + g_kbd.len, s, (size_t)sl);
        g_kbd.len += sl;
        g_kbd.buf[g_kbd.len] = '\0';
        g_kbd.last_char_bytes = sl;
        g_kbd.buf_dirty = 1;
    }
}

static void kbd_backspace(void) {
    if (g_kbd.len <= 0) return;
    int i = g_kbd.len - 1;
    while (i > 0 && ((unsigned char)g_kbd.buf[i] & 0xC0) == 0x80) i--;
    g_kbd.len = i;
    g_kbd.buf[g_kbd.len] = '\0';
    g_kbd.last_kana_key = -1;
    g_kbd.last_char_bytes = 0;
    g_kbd.buf_dirty = 1;
}

/* Dakuten / Handakuten / Small-kana cycle on last UTF-8 character (also triggers live suggestions!) */
static void kbd_cycle_dakuten(void) {
    static const char *const pairs[][2] = {
        {"あ","ぁ"},{"ぁ","あ"},{"い","ぃ"},{"ぃ","い"},{"う","ぅ"},{"ぅ","ゔ"},{"ゔ","う"},
        {"え","ぇ"},{"ぇ","え"},{"お","ぉ"},{"ぉ","お"},
        {"か","が"},{"が","か"},{"き","ぎ"},{"ぎ","き"},{"く","ぐ"},{"ぐ","く"},{"け","げ"},{"げ","け"},{"こ","ご"},{"ご","こ"},
        {"さ","ざ"},{"ざ","さ"},{"し","じ"},{"じ","し"},{"す","ず"},{"ず","す"},{"せ","ぜ"},{"ぜ","せ"},{"そ","ぞ"},{"ぞ","そ"},
        {"た","だ"},{"だ","た"},{"ち","ぢ"},{"ぢ","ち"},{"つ","っ"},{"っ","づ"},{"づ","つ"},{"て","で"},{"で","て"},{"と","ど"},{"ど","と"},
        {"は","ば"},{"ば","ぱ"},{"ぱ","は"},{"ひ","び"},{"び","ぴ"},{"ぴ","ひ"},{"ふ","ぶ"},{"ぶ","ぷ"},{"ぷ","ふ"},{"へ","べ"},{"べ","ぺ"},{"ぺ","へ"},{"ほ","ぼ"},{"ぼ","ぽ"},{"ぽ","ほ"},
        {"や","ゃ"},{"ゃ","や"},{"ゆ","ゅ"},{"ゅ","ゆ"},{"よ","ょ"},{"ょ","よ"},
        {"ア","ァ"},{"ァ","ア"},{"イ","ィ"},{"ィ","イ"},{"ウ","ゥ"},{"ゥ","ヴ"},{"ヴ","ウ"},
        {"エ","ェ"},{"ェ","エ"},{"オ","ォ"},{"ォ","オ"},
        {"カ","ガ"},{"ガ","カ"},{"キ","ギ"},{"ギ","キ"},{"ク","グ"},{"グ","ク"},{"ケ","ゲ"},{"ゲ","ケ"},{"コ","ゴ"},{"ゴ","コ"},
        {"サ","ザ"},{"ザ","サ"},{"シ","ジ"},{"ジ","シ"},{"ス","ズ"},{"ズ","ス"},{"セ","ゼ"},{"ゼ","セ"},{"ソ","ゾ"},{"ゾ","ソ"},
        {"タ","ダ"},{"ダ","タ"},{"チ","ヂ"},{"ヂ","チ"},{"ツ","ッ"},{"ッ","ヅ"},{"ヅ","ツ"},{"テ","デ"},{"デ","テ"},{"ト","ド"},{"ド","ト"},
        {"ハ","バ"},{"バ","パ"},{"パ","ハ"},{"ヒ","ビ"},{"ビ","ピ"},{"ピ","ヒ"},{"フ","ブ"},{"ブ","プ"},{"プ","フ"},{"ヘ","ベ"},{"ベ","ペ"},{"ペ","ヘ"},{"ホ","ボ"},{"ボ","ポ"},{"ポ","ホ"},
        {"ヤ","ャ"},{"ャ","ヤ"},{"ユ","ュ"},{"ュ","ユ"},{"ヨ","ョ"},{"ョ","ヨ"},
        {NULL, NULL}
    };
    if (g_kbd.len <= 0) return;
    int i = g_kbd.len - 1;
    while (i > 0 && ((unsigned char)g_kbd.buf[i] & 0xC0) == 0x80) i--;
    const char *last = g_kbd.buf + i;
    for (int p = 0; pairs[p][0]; p++) {
        if (strcmp(last, pairs[p][0]) == 0) {
            int nl = (int)strlen(pairs[p][1]);
            if (i + nl <= g_kbd.max_len) {
                memcpy(g_kbd.buf + i, pairs[p][1], (size_t)nl);
                g_kbd.len = i + nl;
                g_kbd.buf[g_kbd.len] = '\0';
                g_kbd.buf_dirty = 1;
            }
            return;
        }
    }
}

/* Exact Gboard Material You Dimensions for 1080x1920 (3.0x xxhdpi = 360x640dp):
 *   Suggestion strip: 100px (33dp)  y = 1140..1240
 *   Key grid area   : 660px (220dp) y = 1244..1904 (4 rows x 150px + 14px gap + bottom thumb margin!) */
#define KBD_TOP_Y   992
#define KBD_SUG_Y0  1140
#define KBD_SUG_Y1  1240
#define KBD_GRID_Y  1244

/* Clean vector Backspace icon (no missing font tofu!) */
static void kbd_draw_bs_icon(int cx, int cy, uint8_t r, uint8_t g, uint8_t b) {
    draw_aa_line((float)(cx - 26), (float)cy, (float)(cx - 10), (float)(cy - 16), 3.6f, r, g, b);
    draw_aa_line((float)(cx - 26), (float)cy, (float)(cx - 10), (float)(cy + 16), 3.6f, r, g, b);
    draw_aa_line((float)(cx - 10), (float)(cy - 16), (float)(cx + 24), (float)(cy - 16), 3.6f, r, g, b);
    draw_aa_line((float)(cx - 10), (float)(cy + 16), (float)(cx + 24), (float)(cy + 16), 3.6f, r, g, b);
    draw_aa_line((float)(cx + 24), (float)(cy - 16), (float)(cx + 24), (float)(cy + 16), 3.6f, r, g, b);
    draw_aa_line((float)(cx - 1),  (float)(cy - 8),  (float)(cx + 15), (float)(cy + 8),  3.4f, r, g, b);
    draw_aa_line((float)(cx + 15), (float)(cy - 8),  (float)(cx - 1),  (float)(cy + 8),  3.4f, r, g, b);
}

/* Clean vector Shift arrow icon */
static void kbd_draw_shift_icon(int cx, int cy, int active) {
    uint8_t r = active ? 6 : 230, g = active ? 46 : 230, b = active ? 111 : 236;
    draw_aa_line((float)cx, (float)(cy - 20), (float)(cx - 18), (float)(cy + 2), 4.0f, r, g, b);
    draw_aa_line((float)cx, (float)(cy - 20), (float)(cx + 18), (float)(cy + 2), 4.0f, r, g, b);
    draw_aa_line((float)(cx - 18), (float)(cy + 2), (float)(cx - 8), (float)(cy + 2), 4.0f, r, g, b);
    draw_aa_line((float)(cx + 18), (float)(cy + 2), (float)(cx + 8), (float)(cy + 2), 4.0f, r, g, b);
    draw_aa_line((float)(cx - 8), (float)(cy + 2), (float)(cx - 8), (float)(cy + 18), 4.0f, r, g, b);
    draw_aa_line((float)(cx + 8), (float)(cy + 2), (float)(cx + 8), (float)(cy + 18), 4.0f, r, g, b);
    draw_aa_line((float)(cx - 8), (float)(cy + 18), (float)(cx + 8), (float)(cy + 18), 4.0f, r, g, b);
}

static void draw_keyboard_overlay(void) {
    if (!g_kbd.active) return;

    const uint32_t bg_panel  = mkcol(27, 28, 30);   /* Gboard Material You Dark #1B1C1E */
    const uint32_t key_char  = mkcol(46, 48, 53);   /* Gboard Keycap #2E3035 */
    const uint32_t key_prs   = mkcol(74, 77, 85);   /* Gboard Pressed #4A4D55 */
    const uint32_t key_fn    = mkcol(35, 37, 42);   /* Gboard Function Key #23252A */
    const uint32_t key_fn_p  = mkcol(60, 63, 71);
    const uint32_t key_act   = mkcol(168, 199, 250);/* Gboard Material You Accent Blue #A8C7FA */
    const uint32_t key_act_p = mkcol(138, 180, 248);

    if (g_kbd_target == 3) {
        fill_rect(0, KBD_SUG_Y0, g_w, g_h - KBD_SUG_Y0, bg_panel);
        fill_rect(0, KBD_SUG_Y0, g_w, 2, mkcol(50, 52, 58));
    } else {
        /* Wi-Fi SSID / Password Input Header + Gboard Panel */
        fill_rect(0, KBD_TOP_Y, g_w, g_h - KBD_TOP_Y, bg_panel);
        fill_rect(0, KBD_TOP_Y, g_w, 2, mkcol(56, 58, 66));
        ttf_draw(34, KBD_TOP_Y + 42, 34.0f, 168, 172, 180, g_kbd.title);
        ttf_draw_right(g_w - 34, KBD_TOP_Y + 42, 32.0f, 168, 199, 250,
                       g_kbd.mode == KBD_MODE_QWERTY ? "QWERTY" :
                       (g_kbd.mode == KBD_MODE_KANA9 ? (g_kbd.katakana ? "カナ" : "かな") : "123"));
        fill_rounded_rect(28, KBD_TOP_Y + 56, g_w - 56, 76, 18, mkcol(38, 40, 46));
        draw_rounded_outline(28, KBD_TOP_Y + 56, g_w - 56, 76, 18, 2, mkcol(76, 80, 92));
        char disp[140];
        snprintf(disp, sizeof(disp), "%s|", g_kbd.buf);
        ttf_draw_clipped(48, KBD_TOP_Y + 109, 44.0f, 255, 255, 255, disp, 48, g_w - 48, KBD_TOP_Y + 58, KBD_TOP_Y + 130);
    }

    /* 1. Gboard Live Predictive Conversion / Suggestion Strip (y = 1140..1240, 100px = 33dp) */
    if (g_kbd_target == 3) {
        pthread_mutex_lock(&g_ytm_mtx);
        int sc = g_ytm.sug_count;
        if (sc > 0) {
            int pw = (g_w - 32 - (sc - 1) * 12) / sc;
            for (int i = 0; i < sc; i++) {
                int px = 16 + i * (pw + 12);
                fill_rounded_rect(px, KBD_SUG_Y0 + 14, pw, 72, 20, mkcol(42, 44, 50));
                ttf_draw_clipped(px + 18, KBD_SUG_Y0 + 62, 34.0f, 244, 244, 248,
                                 g_ytm.sug[i], px + 14, px + pw - 14, KBD_SUG_Y0 + 12, KBD_SUG_Y1 - 8);
            }
        } else {
            ttf_draw(34, KBD_SUG_Y0 + 62, 32.0f, 136, 140, 148,
                     g_kbd.len > 0 ? "検索候補を取得中..." : "フリック入力または英字で検索...");
        }
        pthread_mutex_unlock(&g_ytm_mtx);
    }

    int gy = KBD_GRID_Y + 8;
    const char *act_label = (g_kbd_target == 3) ? "検索" : "確定";

    if (g_kbd.mode == KBD_MODE_KANA9) {
        /* Authentic Gboard Japanese 12-Key Flick Layout (1080px wide, 660px tall):
         *   5 cols x 199px wide, 15px gap; 4 rows x 148px tall, 14px gap, rounded r=20px
         *   Col 0: [カナ/かな] [ABC] [123] [閉じる]
         *   Col 1..3: あ か さ / た な は / ま や ら / ゛゜小  わ  、。?!
         *   Col 4: [⌫] [空白] [検索/確定 (2 rows, Gboard Material You Blue Pill!)] */
        const int cw = 199, ch = 148, gx = 15, gy_gap = 14;
        const int x0 = (g_w - (5 * cw + 4 * gx)) / 2;
        const char *(*tbl)[5] = g_kbd.katakana ? KANA_KATA : KANA_HIRA;

        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 5; c++) {
                if (r == 3 && c == 4) continue; /* Action pill spans r=2..3, c=4 */
                int bx = x0 + c * (cw + gx);
                int by = gy + r * (ch + gy_gap);
                int bh = (r == 2 && c == 4) ? (ch * 2 + gy_gap) : ch;
                int kidx = -1;
                const char *lbl = "";
                const char *sub = "";
                int is_ok = 0, is_fn = 0, is_bs = 0;

                if (c >= 1 && c <= 3 && r < 3) {
                    kidx = r * 3 + (c - 1);
                    lbl = tbl[kidx][0];
                    sub = (kidx == 7) ? "ゆ よ" : "";
                } else if (r == 3 && c == 2) {
                    kidx = 9;
                    lbl = tbl[9][0];
                    sub = "を ん ー";
                } else if (r == 3 && c == 3) {
                    kidx = 10;
                    lbl = "、。?!";
                } else if (r == 3 && c == 1) {
                    lbl = "゛゜小"; is_fn = 1;
                } else if (c == 0 && r == 0) {
                    lbl = g_kbd.katakana ? "かな" : "カナ"; is_fn = 1;
                } else if (c == 0 && r == 1) {
                    lbl = "ABC"; is_fn = 1;
                } else if (c == 0 && r == 2) {
                    lbl = "123"; is_fn = 1;
                } else if (c == 0 && r == 3) {
                    lbl = "閉じる"; is_fn = 1;
                } else if (c == 4 && r == 0) {
                    is_fn = 1; is_bs = 1;
                } else if (c == 4 && r == 1) {
                    lbl = "空白"; is_fn = 1;
                } else if (c == 4 && r == 2) {
                    lbl = act_label; is_ok = 1;
                }

                int prs = (kidx >= 0 && g_kbd.flick_key == kidx) || (g_kbd.pressed_key == (r * 5 + c));
                uint32_t bg = is_ok ? (prs ? key_act_p : key_act) :
                              is_fn ? (prs ? key_fn_p  : key_fn) :
                                      (prs ? key_prs   : key_char);
                fill_rounded_rect(bx, by, cw, bh, is_ok ? 32 : 20, bg);
                if (is_bs) {
                    kbd_draw_bs_icon(bx + cw / 2, by + bh / 2, 232, 234, 240);
                } else {
                    float fsz = is_ok ? 44.0f : (is_fn ? 36.0f : (kidx == 10 ? 36.0f : 54.0f));
                    uint8_t tr = is_ok ? 6 : 244, tg = is_ok ? 46 : 246, tb = is_ok ? 111 : 250;
                    int ty_off = sub[0] ? (by + bh / 2 + 12) : ttf_vcenter_baseline(by + bh / 2, fsz);
                    ttf_draw_center(bx + cw / 2, ty_off, fsz, tr, tg, tb, lbl);
                    if (sub[0]) ttf_draw_center(bx + cw / 2, by + bh - 16, 22.0f, 146, 150, 160, sub);
                }
            }
        }

        /* Gboard Material You Rounded 5-Way Flick Flower Popup! */
        if (g_kbd.flick_key >= 0 && g_kbd.flick_key < 11) {
            int fk = g_kbd.flick_key;
            int fr = (fk >= 9) ? 3 : (fk / 3);
            int fc = (fk == 9) ? 2 : (fk == 10 ? 3 : (fk % 3 + 1));
            int cx = x0 + fc * (cw + gx) + cw / 2;
            int cy = gy + fr * (ch + gy_gap) + ch / 2;
            const int ox[5] = { 0, -118, 0, 118, 0 };
            const int oy[5] = { 0, 0, -118, 0, 118 };
            for (int d = 0; d < 5; d++) {
                int px = cx + ox[d] - 54, py = cy + oy[d] - 54;
                if (px < 8) px = 8;
                if (px + 108 > g_w - 8) px = g_w - 116;
                if (py + 108 > g_h - 8) py = g_h - 116;
                int act = (g_kbd.flick_dir == d);
                fill_rounded_rect(px, py, 108, 108, 24, act ? key_act : mkcol(58, 61, 68));
                if (!act) draw_rounded_outline(px, py, 108, 108, 24, 2, mkcol(96, 100, 112));
                ttf_draw_center(px + 54, ttf_vcenter_baseline(py + 54, 54.0f), 54.0f,
                                act ? 6 : 250, act ? 46 : 250, act ? 111 : 255, tbl[fk][d]);
            }
        }
    } else {
        /* Authentic Gboard QWERTY / Symbols Layout (Exact 360dp / 1080px Proportions!):
         *   Keycap width 97px, gap 10px, height 144px, vertical gap 18px, corner radius 16px */
        const char *r0 = (g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R0 : SYM_R0;
        const char *r1 = (g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R1 : SYM_R1;
        const char *r2 = (g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R2 : SYM_R2;
        const int rh = 144, rgap = 18;
        int pop_x = -1, pop_y = -1;
        char pop_ch[2] = { 0, 0 };

        /* Row 0 (10 keys) */
        const int kw0 = 97, kg0 = 10, x0 = (g_w - (10 * kw0 + 9 * kg0)) / 2;
        for (int i = 0; i < 10; i++) {
            int bx = x0 + i * (kw0 + kg0), by = gy;
            char ch[2] = { r0[i], 0 };
            if (g_kbd.mode == KBD_MODE_QWERTY && g_kbd.shift && ch[0] >= 'a' && ch[0] <= 'z') ch[0] -= 32;
            int prs = (g_kbd.pressed_key == i);
            fill_rounded_rect(bx, by, kw0, rh, 16, prs ? key_prs : key_char);
            ttf_draw_center(bx + kw0 / 2, ttf_vcenter_baseline(by + rh / 2, 50.0f), 50.0f, 244, 246, 250, ch);
            if (prs) { pop_x = bx + kw0 / 2; pop_y = by - 124; pop_ch[0] = ch[0]; }
        }

        /* Row 1 (9 or 10 keys, Gboard centered half-key stagger!) */
        int n1 = (int)strlen(r1);
        int kw1 = 97, kg1 = 10;
        int x1 = (g_w - (n1 * kw1 + (n1 - 1) * kg1)) / 2;
        int y1 = gy + (rh + rgap);
        for (int i = 0; i < n1; i++) {
            int bx = x1 + i * (kw1 + kg1);
            char ch[2] = { r1[i], 0 };
            if (g_kbd.mode == KBD_MODE_QWERTY && g_kbd.shift && ch[0] >= 'a' && ch[0] <= 'z') ch[0] -= 32;
            int prs = (g_kbd.pressed_key == 10 + i);
            fill_rounded_rect(bx, y1, kw1, rh, 16, prs ? key_prs : key_char);
            ttf_draw_center(bx + kw1 / 2, ttf_vcenter_baseline(y1 + rh / 2, 50.0f), 50.0f, 244, 246, 250, ch);
            if (prs) { pop_x = bx + kw1 / 2; pop_y = y1 - 124; pop_ch[0] = ch[0]; }
        }

        /* Row 2: [Shift/ABC 144px] + 7 centered keys (97px) + [BS 144px] */
        int y2 = gy + 2 * (rh + rgap);
        const int sw = 144;
        int sh_act = (g_kbd.mode == KBD_MODE_QWERTY && g_kbd.shift);
        fill_rounded_rect(10, y2, sw, rh, 16, sh_act ? key_act : key_fn);
        if (g_kbd.mode == KBD_MODE_QWERTY) {
            kbd_draw_shift_icon(10 + sw / 2, y2 + rh / 2, sh_act);
        } else {
            ttf_draw_center(10 + sw / 2, ttf_vcenter_baseline(y2 + rh / 2, 36.0f), 36.0f, 232, 234, 240, "ABC");
        }

        int n2 = (int)strlen(r2);
        int kw2 = 97, kg2 = 10;
        int x2 = (g_w - (n2 * kw2 + (n2 - 1) * kg2)) / 2;
        for (int i = 0; i < n2; i++) {
            int bx = x2 + i * (kw2 + kg2);
            char ch[2] = { r2[i], 0 };
            if (g_kbd.mode == KBD_MODE_QWERTY && g_kbd.shift && ch[0] >= 'a' && ch[0] <= 'z') ch[0] -= 32;
            int prs = (g_kbd.pressed_key == 20 + i);
            fill_rounded_rect(bx, y2, kw2, rh, 16, prs ? key_prs : key_char);
            ttf_draw_center(bx + kw2 / 2, ttf_vcenter_baseline(y2 + rh / 2, 50.0f), 50.0f, 244, 246, 250, ch);
            if (prs) { pop_x = bx + kw2 / 2; pop_y = y2 - 124; pop_ch[0] = ch[0]; }
        }

        fill_rounded_rect(g_w - 10 - sw, y2, sw, rh, 16, key_fn);
        kbd_draw_bs_icon(g_w - 10 - sw / 2, y2 + rh / 2, 232, 234, 240);

        /* Row 3: [かな 148px] [123 128px] [Space 444px] [閉じる 132px] [Gboard Blue 検索/確定 168px] */
        int y3 = gy + 3 * (rh + rgap);
        const int bx[5] = { 10, 168, 306, 760, 902 };
        const int bw[5] = { 148, 128, 444, 132, 168 };
        const char *bl[5] = { "かな", g_kbd.mode == KBD_MODE_SYM ? "ABC" : "?123", "スペース", "閉じる", act_label };
        for (int i = 0; i < 5; i++) {
            int ok = (i == 4);
            int sp = (i == 2);
            fill_rounded_rect(bx[i], y3, bw[i], rh, ok ? 72 : 20, ok ? key_act : (sp ? key_char : key_fn));
            ttf_draw_center(bx[i] + bw[i] / 2, ttf_vcenter_baseline(y3 + rh / 2, ok ? 40.0f : 34.0f),
                            ok ? 40.0f : 34.0f,
                            ok ? 6 : 236, ok ? 46 : 238, ok ? 111 : 244, bl[i]);
        }

        /* Gboard Floating Pressed Keycap Preview Bubble above finger! */
        if (pop_x >= 0 && pop_ch[0]) {
            int px = pop_x - 56;
            if (px < 8) px = 8;
            if (px + 112 > g_w - 8) px = g_w - 120;
            fill_rounded_rect(px, pop_y, 112, 118, 22, mkcol(74, 78, 88));
            draw_rounded_outline(px, pop_y, 112, 118, 22, 2, mkcol(138, 180, 248));
            ttf_draw_center(px + 56, ttf_vcenter_baseline(pop_y + 59, 62.0f), 62.0f, 255, 255, 255, pop_ch);
        }
    }
}

/* Keyboard Touch Handlers: returns 1 if redraw needed */
static int kbd_on_down(int x, int y) {
    if (!g_kbd.active || y < KBD_GRID_Y) return 0;
    int gy = KBD_GRID_Y + 8;
    if (g_kbd.mode == KBD_MODE_KANA9) {
        const int cw = 199, ch = 148, gx = 15, gy_gap = 14;
        const int x0 = (g_w - (5 * cw + 4 * gx)) / 2;
        int c = (x - x0) / (cw + gx);
        int r = (y - gy) / (ch + gy_gap);
        if (c < 0) c = 0; if (c > 4) c = 4;
        if (r < 0) r = 0; if (r > 3) r = 3;
        g_kbd.pressed_key = r * 5 + c;
        if (c >= 1 && c <= 3 && r < 3) {
            g_kbd.flick_key = r * 3 + (c - 1);
            g_kbd.flick_dir = 0;
        } else if (r == 3 && c == 2) {
            g_kbd.flick_key = 9;
            g_kbd.flick_dir = 0;
        } else if (r == 3 && c == 3) {
            g_kbd.flick_key = 10;
            g_kbd.flick_dir = 0;
        } else {
            g_kbd.flick_key = -1;
        }
        return 1;
    } else {
        const int rh = 144, rgap = 18;
        int row = (y - gy) / (rh + rgap);
        if (row == 0) {
            int x0 = (g_w - (10 * 97 + 9 * 10)) / 2;
            int idx = (x - x0) / 107;
            if (idx >= 0 && idx < 10) { g_kbd.pressed_key = idx; return 1; }
        } else if (row == 1) {
            int n1 = (int)strlen((g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R1 : SYM_R1);
            int x1 = (g_w - (n1 * 97 + (n1 - 1) * 10)) / 2;
            int idx = (x - x1) / 107;
            if (idx >= 0 && idx < n1) { g_kbd.pressed_key = 10 + idx; return 1; }
        } else if (row == 2) {
            if (x > 160 && x < g_w - 160) {
                int n2 = (int)strlen((g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R2 : SYM_R2);
                int x2 = (g_w - (n2 * 97 + (n2 - 1) * 10)) / 2;
                int idx = (x - x2) / 107;
                if (idx >= 0 && idx < n2) { g_kbd.pressed_key = 20 + idx; return 1; }
            }
        }
    }
    return 0;
}

static int kbd_on_move(int dx, int dy) {
    if (!g_kbd.active || g_kbd.mode != KBD_MODE_KANA9 || g_kbd.flick_key < 0) return 0;
    int nd = 0;
    /* Crisp Gboard 26px flick threshold (fast, effortless Japanese flick typing!) */
    if (abs(dx) > 26 || abs(dy) > 26) {
        if (abs(dx) >= abs(dy)) nd = (dx < 0) ? 1 : 3; /* Left / Right */
        else                    nd = (dy < 0) ? 2 : 4; /* Up / Down */
    }
    if (nd != g_kbd.flick_dir) {
        g_kbd.flick_dir = nd;
        return 1;
    }
    return 0;
}

static int kbd_on_up(int x, int y) {
    if (!g_kbd.active) return 0;
    /* Tap on Live Predictive Conversion / Suggestion Strip -> Fill & Instant Search! */
    if (g_kbd_target == 3 && y >= KBD_SUG_Y0 && y < KBD_GRID_Y) {
        pthread_mutex_lock(&g_ytm_mtx);
        int sc = g_ytm.sug_count;
        if (sc > 0) {
            int idx = (x - 16) * sc / (g_w - 32);
            if (idx < 0) idx = 0;
            if (idx >= sc) idx = sc - 1;
            snprintf(g_kbd.buf, sizeof(g_kbd.buf), "%.63s", g_ytm.sug[idx]);
            g_kbd.len = (int)strlen(g_kbd.buf);
            g_kbd.active = 0;
            g_kbd.done_ok = 1;
        }
        pthread_mutex_unlock(&g_ytm_mtx);
        return 1;
    }
    int gy = KBD_GRID_Y + 8;
    if (g_kbd.mode == KBD_MODE_KANA9) {
        const char *(*tbl)[5] = g_kbd.katakana ? KANA_KATA : KANA_HIRA;
        if (g_kbd.flick_key >= 0 && g_kbd.flick_key < 11) {
            /* Pure Gboard Flick input: center tap ALWAYS appends cleanly (e.g. "ああ", "ここ"!) */
            int fk = g_kbd.flick_key, fd = g_kbd.flick_dir;
            g_kbd.flick_key = -1; g_kbd.flick_dir = 0; g_kbd.pressed_key = -1;
            kbd_append_str(tbl[fk][fd]);
            return 1;
        }
        int pk = g_kbd.pressed_key;
        g_kbd.pressed_key = -1;
        if (pk >= 0) {
            int r = pk / 5, c = pk % 5;
            if (c == 0 && r == 0)      { g_kbd.katakana ^= 1; }
            else if (c == 0 && r == 1) { g_kbd.mode = KBD_MODE_QWERTY; }
            else if (c == 0 && r == 2) { g_kbd.mode = KBD_MODE_SYM; }
            else if (c == 0 && r == 3) { g_kbd.active = 0; g_kbd.done_ok = -1; }
            else if (c == 1 && r == 3) { kbd_cycle_dakuten(); }
            else if (c == 4 && r == 0) { kbd_backspace(); }
            else if (c == 4 && r == 1) { kbd_append_str(" "); }
            else if (c == 4 && (r == 2 || r == 3)) { g_kbd.active = 0; g_kbd.done_ok = 1; }
        }
        return 1;
    } else {
        g_kbd.pressed_key = -1;
        if (y < KBD_GRID_Y) return 1;
        const char *r0 = (g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R0 : SYM_R0;
        const char *r1 = (g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R1 : SYM_R1;
        const char *r2 = (g_kbd.mode == KBD_MODE_QWERTY) ? QWERTY_R2 : SYM_R2;
        const int rh = 144, rgap = 18;
        int row = (y - gy) / (rh + rgap);
        char out[2] = { 0, 0 };
        if (row == 0) {
            int x0 = (g_w - (10 * 97 + 9 * 10)) / 2;
            int idx = (x - x0) / 107;
            if (idx >= 0 && idx < 10) out[0] = r0[idx];
        } else if (row == 1) {
            int n1 = (int)strlen(r1);
            int x1 = (g_w - (n1 * 97 + (n1 - 1) * 10)) / 2;
            int idx = (x - x1) / 107;
            if (idx >= 0 && idx < n1) out[0] = r1[idx];
        } else if (row == 2) {
            if (x <= 160) {
                if (g_kbd.mode == KBD_MODE_QWERTY) g_kbd.shift ^= 1;
                else g_kbd.mode = KBD_MODE_QWERTY;
                return 1;
            } else if (x >= g_w - 160) {
                kbd_backspace();
                return 1;
            } else {
                int n2 = (int)strlen(r2);
                int x2 = (g_w - (n2 * 97 + (n2 - 1) * 10)) / 2;
                int idx = (x - x2) / 107;
                if (idx >= 0 && idx < n2) out[0] = r2[idx];
            }
        } else if (row == 3) {
            if (x < 163)      { g_kbd.mode = KBD_MODE_KANA9; return 1; }
            else if (x < 301) { g_kbd.mode = (g_kbd.mode == KBD_MODE_SYM) ? KBD_MODE_QWERTY : KBD_MODE_SYM; return 1; }
            else if (x < 755) { kbd_append_str(" "); return 1; }
            else if (x < 897) { g_kbd.active = 0; g_kbd.done_ok = -1; return 1; }
            else              { g_kbd.active = 0; g_kbd.done_ok = 1; return 1; }
        }
        if (out[0]) {
            if (g_kbd.mode == KBD_MODE_QWERTY && g_kbd.shift && out[0] >= 'a' && out[0] <= 'z') {
                out[0] -= 32;
                g_kbd.shift = 0;
            }
            kbd_append_str(out);
        }
        return 1;
    }
}

#endif /* KUROGANE_KBD_H */
