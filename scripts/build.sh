#!/usr/bin/env bash
# Cross-compile Kurogane OS (static ARM64 /init, /sbin/kurogane-adbd, /bin/kurogane-ui)
# and pack build/ramdisk-kurogane-os.cpio.gz
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC_DIR="$ROOT_DIR/src"
ASSETS_DIR="$ROOT_DIR/assets"
BLOBS_DIR="$ROOT_DIR/blobs"
BUILD_DIR="$ROOT_DIR/build"
ROOTFS="$BUILD_DIR/rootfs"
CC="${CC:-aarch64-linux-gnu-gcc}"
STRIP="${STRIP:-aarch64-linux-gnu-strip}"

mkdir -p "$BUILD_DIR" "$ROOT_DIR/sd-bin"
rm -rf "$ROOTFS"
mkdir -p "$ROOTFS"/{bin,sbin,proc,sys,dev,tmp,run,config,assets,kexec-modules,kexec-wifi-fw}

echo "=== 0. Running Structural Audio Invariants & DSP Regression Gate ==="
bash "$ROOT_DIR/scripts/verify-audio-invariants.sh"

echo "=== 1. Cross-compiling Kurogane OS static ARM64 binaries ==="
"$CC" -O2 -Wall -static "$SRC_DIR/kurogane_init.c" -o "$ROOTFS/init"
"$CC" -O2 -Wall -static "$SRC_DIR/kurogane_adbd.c" -o "$ROOTFS/sbin/kurogane-adbd"
"$CC" -O3 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation -Wno-unused-variable \
    -static -I"$SRC_DIR" \
    "$SRC_DIR/kurogane_ui.c" "$SRC_DIR/kurogane_dsp.c" "$SRC_DIR/qrcodegen.c" \
    -o "$ROOTFS/bin/kurogane-ui" -lm -lpthread

"$STRIP" "$ROOTFS/init" "$ROOTFS/sbin/kurogane-adbd" "$ROOTFS/bin/kurogane-ui"
cp "$ROOTFS/bin/kurogane-ui" "$ROOT_DIR/sd-bin/kurogane-ui"

echo "=== 2. Staging OSS assets ==="
cp "$ASSETS_DIR/font_jp.ttf" "$ROOTFS/assets/font_jp.ttf"
cp "$ASSETS_DIR/autoeq_se215.wav" "$ROOTFS/assets/autoeq_se215.wav"

echo "=== 3. Staging user-extracted Wi-Fi blobs (optional, from ./blobs/) ==="
if [ -d "$BLOBS_DIR/kexec-modules" ]; then
    cp -a "$BLOBS_DIR/kexec-modules/." "$ROOTFS/kexec-modules/" 2>/dev/null || true
fi
if [ -d "$BLOBS_DIR/kexec-wifi-fw" ]; then
    cp -a "$BLOBS_DIR/kexec-wifi-fw/." "$ROOTFS/kexec-wifi-fw/" 2>/dev/null || true
fi
if [ ! -f "$ROOTFS/kexec-modules/wlan.ko" ]; then
    echo "  [NOTE] blobs/kexec-modules/wlan.ko not found — ramdisk will boot offline (run scripts/extract-blobs.sh for Wi-Fi)."
fi

chmod 755 "$ROOTFS/init" "$ROOTFS/sbin/kurogane-adbd" "$ROOTFS/bin/kurogane-ui"

echo "=== 4. Packing build/ramdisk-kurogane-os.cpio.gz ==="
(cd "$ROOTFS" && find . | cpio -o -H newc --owner=0:0 2>/dev/null | gzip -9 > "$BUILD_DIR/ramdisk-kurogane-os.cpio.gz")

ls -lh "$BUILD_DIR/ramdisk-kurogane-os.cpio.gz" "$ROOT_DIR/sd-bin/kurogane-ui"
sha256sum "$BUILD_DIR/ramdisk-kurogane-os.cpio.gz"
