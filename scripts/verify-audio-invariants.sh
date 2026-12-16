#!/usr/bin/env bash
# Structural Audio Anti-Silence, Anti-Blast & Hygiene Gate for Kurogane OS
# Automatically runs inside scripts/build.sh AND GitHub Actions CI so broken audio CANNOT ship!
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT_DIR/src"
FAIL=0

fail() { echo "  [FAIL] $1"; FAIL=$((FAIL + 1)); }
pass() { echo "  [PASS] $1"; }

echo "=== Kurogane OS Structural Audio Invariant & Hygiene Gate ==="

# 1. WCD9335 CLSH_DSM_OUT must be locked & CLS_AB must NEVER be used in AMP_LABELS
if grep -q '"CLS_AB"' "$SRC/kurogane_ui.c"; then
    fail "CLS_AB found in kurogane_ui.c (disconnects WCD9335 HPH PA -> total silence!)"
else
    pass "WCD9335 CLS_AB forbidden (CLSH_DSM_OUT locked)"
fi

# 2. COMP1/COMP2 Switch must NEVER be enabled (= 1) -> prevents +18dB blast on track switch!
if grep -En 'alsa_set_int\("COMP[12] Switch",[[:space:]]*1\)' "$SRC/kurogane_ui.c" >/dev/null; then
    fail "COMP1/COMP2 Switch=1 found (causes +18dB ear-blast bug per wcd9335.c:3495!)"
else
    pass "COMP1/COMP2 Switch locked to 0 (anti-blast protected)"
fi

# 3. RX1/RX2 Digital Volume must be 84 (0.0 dB unity)
if grep -q 'alsa_set_int("RX1 Digital Volume", 84)' "$SRC/kurogane_ui.c" && \
   grep -q 'alsa_set_int("RX2 Digital Volume", 84)' "$SRC/kurogane_ui.c"; then
    pass "RX1/RX2 Digital Volume locked to 84 (0.0 dB unity)"
else
    fail "RX1/RX2 Digital Volume != 84 (over-attenuation / silence risk)"
fi

# 4. POST_PMU priming & ZDET re-lock must exist
if grep -q 'prime_pcm_and_enforce_gain' "$SRC/kurogane_ui.c" && \
   grep -q 'SW_HEADPHONE_INSERT' "$SRC/kurogane_ui.c"; then
    pass "POST_PMU priming & wcd-mbhc-v2 ZDET re-lock present"
else
    fail "Missing POST_PMU priming or ZDET re-lock in kurogane_ui.c"
fi

# 5. FFmpeg unsupported :phase_response=0 must NEVER reappear
if grep -q 'phase_response=0' "$SRC/kurogane_ui.c"; then
    fail "Unsupported ffmpeg :phase_response=0 found (causes instant 0-byte silence + skip loop!)"
else
    pass "FFmpeg filter graph verified (no :phase_response=0)"
fi

# 6. EINTR retry on ff_fd read loop
if grep -q 'errno == EINTR' "$SRC/kurogane_ui.c"; then
    pass "FFmpeg pipe read() handles EINTR cleanly"
else
    fail "Missing EINTR retry in ff_fd read loop"
fi

# 7. IPv4 (-4) & IOS_PRODUCER enforced on YouTube curl calls
if grep -q '"-4"' "$SRC/kurogane_ytm.h" && grep -q 'IOS_PRODUCER' "$SRC/kurogane_ytm.h"; then
    pass "YouTube Music enforces IPv4 (-4) + IOS_PRODUCER (anti-IPv6-botblock & anti-403)"
else
    fail "Missing -4 IPv4 flag or IOS_PRODUCER in kurogane_ytm.h"
fi

# 8. Host DSP / Mastering / Phantasm / S24_3LE / S16_LE unit test (ZERO silence / ZERO NaN!)
if command -v gcc >/dev/null 2>&1; then
    TMP_BIN="$(mktemp)"
    gcc -O2 -Wall -Wno-unused-function -Wno-unused-variable -I"$SRC" "$ROOT_DIR/tests/test_audio_pipeline.c" "$SRC/kurogane_dsp.c" -o "$TMP_BIN" -lm
    "$TMP_BIN"
    rm -f "$TMP_BIN"
    pass "Host audio DSP/Mastering/Phantasm/S24_3LE regression test passed"
else
    echo "  [WARN] Host gcc not available; skipped host DSP test"
fi

# 9. Public repo hygiene: no Sony/Walkman trademarks in code/scripts, no personal paths
if grep -rniE --exclude="verify-audio-invariants.sh" 'Walkman|WM1Z|WM1A|DMP-Z1|ClearAudio|MrWalkman|ウォークマン|C:\\Users|C:/Users' \
    "$SRC"/kurogane_*.{c,h} "$ROOT_DIR/scripts/" >/dev/null 2>&1 || \
   grep -rnE --exclude="verify-audio-invariants.sh" 'DSEE' \
    "$SRC"/kurogane_*.{c,h} "$ROOT_DIR/scripts/" >/dev/null 2>&1; then
    fail "Trademark string or personal host path detected in src/ or scripts/!"
else
    pass "Zero trademark strings and zero personal host paths in src/ & scripts/"
fi

if [ "$FAIL" -gt 0 ]; then
    echo "=== GATE FAILED ($FAIL error(s)) ==="
    exit 1
fi
echo "=== ALL STRUCTURAL INVARIANTS PASSED ==="
