#!/bin/bash
set -euo pipefail

# Build KuroganeBoot.apk using your own extracted/compiled kexec artifacts directory!
# Usage: KEXEC_DIR=/path/to/kexec-artifacts ANDROID_JAR=/opt/android-sdk/android.jar R8_JAR=/opt/android-sdk/r8.jar ./build-apk.sh

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
KRO_DIR="$(cd "$ROOT_DIR/.." && pwd)"
KEXEC_DIR="${KEXEC_DIR:-}"
ANDROID_JAR="${ANDROID_JAR:-/opt/android-sdk/android.jar}"
R8_JAR="${R8_JAR:-/opt/android-sdk/r8.jar}"
RAMDISK="${RAMDISK:-$KRO_DIR/build/ramdisk-kurogane-os.cpio.gz}"

if [ -z "$KEXEC_DIR" ]; then
  echo "Usage: KEXEC_DIR=/path/to/kexec-artifacts ./build-apk.sh"
  echo "Expected inside KEXEC_DIR: su98-memory-kallsyms, kexec, kexec_mod.ko, kexec_mod_arm64.ko, Image, keyaki-sbm-memfix.dtb"
  exit 1
fi

BUILD="/tmp/kurogane-boot-apk-build"
rm -rf "$BUILD"
mkdir -p "$BUILD"/{gen,obj,apk/lib/arm64-v8a,apk/assets/boot}

aapt package -f -m -J "$BUILD/gen" -M "$ROOT_DIR/AndroidManifest.xml" -I "$ANDROID_JAR"
javac -source 11 -target 11 -cp "$ANDROID_JAR" -d "$BUILD/obj" \
  "$ROOT_DIR/src/com/kurogane/boot/BootEngine.java" \
  "$ROOT_DIR/src/com/kurogane/boot/BootReceiver.java" \
  "$ROOT_DIR/src/com/kurogane/boot/MainActivity.java"
java -cp "$R8_JAR" com.android.tools.r8.D8 --release --min-api 24 --lib "$ANDROID_JAR" --output "$BUILD/apk" $(find "$BUILD/obj" -name '*.class')

cp "$KEXEC_DIR/su98-memory-kallsyms" "$BUILD/apk/lib/arm64-v8a/libkurogane_su98.so"
cp "$KEXEC_DIR/kexec"                "$BUILD/apk/lib/arm64-v8a/libkurogane_kexec.so"
cp "$KEXEC_DIR/kexec_mod.ko"         "$BUILD/apk/assets/boot/kexec_mod.ko"
cp "$KEXEC_DIR/kexec_mod_arm64.ko"   "$BUILD/apk/assets/boot/kexec_mod_arm64.ko"
cp "$KEXEC_DIR/Image"                "$BUILD/apk/assets/boot/kernel.Image"
cp "$KEXEC_DIR/keyaki-sbm-memfix.dtb" "$BUILD/apk/assets/boot/matching.dtb"
cp "$RAMDISK"                        "$BUILD/apk/assets/boot/ramdisk.bin"

aapt package -f -M "$ROOT_DIR/AndroidManifest.xml" -A "$BUILD/apk/assets" -I "$ANDROID_JAR" -F "$BUILD/unsigned.apk"
python3 - "$BUILD/unsigned.apk" "$BUILD/apk" <<'PY'
import os, sys, zipfile
apk_path, src_dir = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(apk_path, "a", compression=zipfile.ZIP_DEFLATED) as zf:
    zf.write(os.path.join(src_dir, "classes.dex"), "classes.dex")
    for root, _, files in os.walk(os.path.join(src_dir, "lib")):
        for fn in files:
            full = os.path.join(root, fn)
            zf.write(full, os.path.relpath(full, src_dir), compress_type=zipfile.ZIP_DEFLATED)
PY

KEYSTORE="$BUILD/kurogane-debug.keystore"
keytool -genkeypair -v -keystore "$KEYSTORE" -storepass kurogane -keypass kurogane \
  -alias kurogane -keyalg RSA -keysize 2048 -validity 10000 \
  -dname "CN=Kurogane OS, O=Hobby, C=JP" >/dev/null 2>&1

zipalign -f 4 "$BUILD/unsigned.apk" "$BUILD/aligned.apk"
apksigner sign --ks "$KEYSTORE" --ks-pass pass:kurogane --key-pass pass:kurogane \
  --out "$KRO_DIR/build/KuroganeBoot.apk" "$BUILD/aligned.apk"
apksigner verify "$KRO_DIR/build/KuroganeBoot.apk"
ls -lh "$KRO_DIR/build/KuroganeBoot.apk"
