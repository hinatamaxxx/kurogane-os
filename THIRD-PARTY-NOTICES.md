# Third-Party Notices & Licenses

Kurogane OS includes or uses the following open-source libraries and assets.
No proprietary vendor firmware, kernel modules, or copyrighted brand assets are distributed in this repository.

---

## Bundled Open-Source Libraries & Assets

### 1. M PLUS 1p Regular (`assets/font_jp.ttf`)
- Copyright (c) 2016 The M+ Project Authors.
- License: **SIL Open Font License, Version 1.1 (OFL-1.1)** (`http://scripts.sil.org/OFL`)

### 2. stb_image.h & stb_truetype.h (`src/stb_image.h`, `src/stb_truetype.h`)
- Copyright (c) Sean Barrett and contributors.
- License: Dual-licensed **MIT** or **Public Domain (Unlicense)**.

### 3. dr_flac.h & dr_mp3.h (`src/dr_flac.h`, `src/dr_mp3.h`)
- Copyright (c) David Reid (`mackron/dr_libs`).
- License: Dual-licensed **MIT-0 (MIT No Attribution)** or **Public Domain**.

### 4. QR Code generator library (`src/qrcodegen.c`, `src/qrcodegen.h`)
- Copyright (c) Project Nayuki (`nayuki/QR-Code-generator`).
- License: **MIT License**.

### 5. AutoEq FIR Profiles (`assets/autoeq_se215.wav`, `assets/autoeq_earpods.wav`, `src/kurogane_earpods_fir.h`)
- Copyright (c) Jaakko Pasanen (`jaakkopasanen/AutoEq`).
- Minimum-phase 4800-tap FIR impulse responses derived from AutoEq (`MIT License`), based on third-party headphone measurements (e.g., Rtings, oratory1990 / community measurement databases credited in the upstream AutoEq repository).
- License: **MIT License** (AutoEq software and generated profiles; underlying measurements belong to their respective measurement authors).

---

## External Runtime Tools (Not Bundled — Fetched Separately by User)

The following standalone binaries are **not** included in this repository and must be obtained by the user (see `scripts/fetch-tools.sh`):
- **curl** (`stunnel/static-curl`): curl License (MIT/X derivate)
- **Mozilla CA Bundle (`cacert.pem`)**: MPL-2.0
- **FFmpeg** (static ARM64 build for M4A/Opus/AAC/OGG decoding): LGPL-2.1+ or GPL-2.0+/GPL-3.0 depending on the build chosen by the user
- **wpa_supplicant**: BSD-3-Clause

## Device-Proprietary Blobs (Not Bundled — Extracted from User's Own Device)

Wi-Fi firmware and kernel modules (`wlan.ko`, `fw_bcmdhd.bin`, `bcmdhd.cal`) belong to their respective hardware/OEM vendors and are **never** stored in this repository. Users extract them directly from their own device using `scripts/extract-blobs.sh`.

---

## Trademark Disclaimer

All product names, trademarks, and registered trademarks mentioned for hardware compatibility or descriptive purposes (including Sony, Xperia, Walkman, Qualcomm, Broadcom, Shure, Apple, EarPods, YouTube, YouTube Music, and Linux) are the property of their respective owners.
Kurogane OS is an independent, unofficial hobby project and is not affiliated with, endorsed by, or sponsored by any of those companies.
