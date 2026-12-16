#!/usr/bin/env bash
# Extract proprietary Wi-Fi kernel module & firmware from YOUR OWN Xperia XZs (602SO)
# into gitignored ./blobs/ so build.sh can pack ramdisk-kurogane-os.cpio.gz without
# ever committing proprietary vendor files.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BLOBS_DIR="$ROOT_DIR/blobs"
ADB="${ADB:-adb}"

mkdir -p "$BLOBS_DIR/kexec-modules" "$BLOBS_DIR/kexec-wifi-fw"

echo "=== Extracting Wi-Fi blobs from connected stock 602SO via ADB ==="
echo "Note: Requires readable /system/lib/modules/wlan.ko and /vendor/firmware/ (or /etc/wifi/)"

pull_first() {
    local dst="$1"
    shift
    for src in "$@"; do
        if "$ADB" shell "test -r '$src'" 2>/dev/null; then
            echo "  pull $src -> $dst"
            "$ADB" pull "$src" "$dst" >/dev/null
            return 0
        fi
    done
    echo "  [WARN] Could not pull $(basename "$dst") automatically (may need temp-root or manual copy)."
    return 1
}

pull_first "$BLOBS_DIR/kexec-modules/wlan.ko" \
    /system/lib/modules/wlan.ko \
    /vendor/lib/modules/wlan.ko || true

pull_first "$BLOBS_DIR/kexec-wifi-fw/fw_bcmdhd.bin" \
    /vendor/firmware/fw_bcmdhd.bin \
    /system/etc/firmware/fw_bcmdhd.bin \
    /etc/wifi/fw_bcmdhd.bin || true

pull_first "$BLOBS_DIR/kexec-wifi-fw/fw_bcmdhd.bin_b1" \
    /vendor/firmware/fw_bcmdhd.bin_b1 \
    /system/etc/firmware/fw_bcmdhd.bin_b1 \
    /etc/wifi/fw_bcmdhd.bin_b1 || true

pull_first "$BLOBS_DIR/kexec-wifi-fw/bcmdhd.cal" \
    /vendor/firmware/bcmdhd.cal \
    /system/etc/firmware/bcmdhd.cal \
    /etc/wifi/bcmdhd.cal || true

pull_first "$BLOBS_DIR/kexec-wifi-fw/bcmdhd.cal_b1" \
    /vendor/firmware/bcmdhd.cal_b1 \
    /system/etc/firmware/bcmdhd.cal_b1 \
    /etc/wifi/bcmdhd.cal_b1 || true

echo "=== Done. Contents of $BLOBS_DIR ==="
find "$BLOBS_DIR" -type f -exec ls -lh {} +
