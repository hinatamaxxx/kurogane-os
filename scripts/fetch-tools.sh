#!/usr/bin/env bash
# Fetch standalone open-source ARM64 runtime tools for SD card (/mnt/sd/kurogane-bin/)
# Tools are downloaded from upstream official releases and NEVER committed to this repo.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="$ROOT_DIR/sd-bin"
mkdir -p "$OUT_DIR"

echo "=== 1. Download Mozilla CA bundle (cacert.pem, MPL-2.0) ==="
curl -fsSL https://curl.se/ca/cacert.pem -o "$OUT_DIR/cacert.pem"

echo "=== 2. Download static ARM64 curl (stunnel/static-curl, curl license) ==="
CURL_URL="$(curl -fsSL https://api.github.com/repos/stunnel/static-curl/releases/latest \
    | grep -oE 'https://[^"]+curl-linux-aarch64-musl-[^"]+\.tar\.xz' | head -n 1)"
if [ -n "$CURL_URL" ]; then
    TMP_TAR="$(mktemp)"
    curl -fsSL "$CURL_URL" -o "$TMP_TAR"
    tar -xJf "$TMP_TAR" -C "$OUT_DIR" curl
    chmod 755 "$OUT_DIR/curl"
    rm -f "$TMP_TAR"
    echo "  Installed $OUT_DIR/curl"
else
    echo "  [WARN] Could not resolve static-curl URL automatically."
fi

echo ""
echo "=== 3. Optional additional binaries to place into $OUT_DIR (and copy to SD /kurogane-bin/) ==="
echo "  - ffmpeg         : Static ARM64 Linux ffmpeg (for M4A/Opus/AAC/OGG & streaming decode)"
echo "                     e.g. https://johnvansickle.com/ffmpeg/ or BtbN/FFmpeg-Builds (linuxarm64)"
echo "  - wpa_supplicant : Static ARM64 wpa_supplicant (for WPA2 Wi-Fi; extract from Alpine aarch64 or build)"
echo ""
ls -lh "$OUT_DIR"
