<p align="right"><a href="README.md">日本語</a> | <strong>English</strong></p>

# Kurogane OS (黒鉄 OS)

**A zero-Android, bare-metal 96kHz / 24-bit dedicated DAP OS running directly on a bootloader-locked Xperia XZs (602SO / MSM8996 + WCD9335 Tasha DAC) — an experimental hobby audio project.**

Built from scratch on Linux framebuffer (`fb0`), direct ALSA ioctls, and a 64-bit double-precision C99 DSP/mastering stack, inspired by the tactile philosophy and obsidian-black × brass-gold aesthetic of classic Japanese flagship portable audio players (such as Sony Walkman).

> **Status & Philosophy**
> It's finally working end-to-end, so I'm publishing it as-is!
> I plan to keep tinkering with it and making it nicer as a hobby project. You are also completely welcome to feed this repo directly to AI coding agents (Claude / Gemini / Codex, etc.) to customize, port, or extend it — see [`AGENTS.md`](AGENTS.md) for the hardware/protocol onboarding guide.

---

## Screenshots

| Now Playing | Music Library | Sound Settings (DSP) | System Settings |
| :---: | :---: | :---: | :---: |
| ![Now Playing](docs/screenshots/01_now_playing.png) | ![Library](docs/screenshots/02_library.png) | ![Sound Settings](docs/screenshots/03_sound_settings.png) | ![System Settings](docs/screenshots/04_system_settings.png) |

---

## Key Features

- **Zero-Android, Ultra-Lean Native C Userspace**
  - Just 3 static ARM64 binaries: `/init`, `/sbin/kurogane-adbd`, and `/bin/kurogane-ui`.
  - Dedicated 4-core Kryo scheduling: CPU3 (`SCHED_RR`) for real-time audio DSP, CPU2 for framebuffer UI rendering, CPU0 (`SCHED_RR`) for 3.5mm jack IRQ watching, CPU0/1 for networking, cover art, and background decoding.
- **Direct Hardware 96kHz / 24-bit Hi-Res Audio Engine**
  - Talks directly to the Qualcomm WCD9335 (Tasha) DAC over ALSA ioctls: **native 96kHz / 24-bit `S24_3LE`** on the 3.5mm headphone jack (plus unlocked hidden `0.48 Hz` DAC HPF), and native 48kHz on the stereo WSA881x smart speakers.
  - Dedicated 3.5mm jack IRQ thread: `<1ms` old-output cutoff (zero speaker leak) + ~20ms clock-synchronized PCM handoff + automatic unplug mute / plug-in unmute + hardware blast protection (`COMP1/2 = 0` locked).
  - Local playback: built-in FLAC / MP3 / WAV decoders + M4A / AAC / ALAC / OGG / OPUS via external static ARM64 `ffmpeg`.
- **64-bit Double Audio DSP, Mastering & "Phantasm" Engine**
  - **Kurogane DSP (`src/kurogane_dsp.c`)**: ITU-R BS.1770 K-Weighted Dynamic Normalizer, Harmonic Upscaler, Analog Phase, Turntable Warmth, Stage Clarity, and 10-band EQ.
  - **4800-Tap Minimum-Phase AutoEq FIR (`src/kurogane_fir.h`)**: Built-in correction profiles for Shure SE215 and wired Apple EarPods (3.5mm), plus drop-in `/mnt/sd/AutoEq/*.wav` support.
  - **Mastering Engine (`src/kurogane_mastering.h`)**: Bauer/Meier 250µs ITD Binaural Crossfeed, ISO 226:2023 volume-linked equal-loudness contour, Peter Craven (JAES 2004) 96-tap Cepstral Minimum-Phase Apodizing 2x Upsampler (48 -> 96kHz), ISP mastering guard, and Wannamaker (JAES 1992) 9th-order psychoacoustic noise-shaped TPDF dither.
  - **Phantasm Engine (`src/kurogane_phantasm.h`)**: Original 6-theory cross-disciplinary "Audio Hallucination" engine (details below!).
- **Everyday DAP Goodies**
  - Native Japanese UI (`M PLUS 1p` font), synced lyrics display with tap-to-seek, USB Mass Storage PC mount, ~15-second zero-reboot SD hot-swap updates, built-in Wi-Fi (BCM4359 + `wpa_supplicant` + pure-C DHCPv4), Kana-9 touch keyboard, and an unofficial YouTube Music client (QR OAuth2 login, personalized Home, search, ~0.3s live stream start + background RAM cache).
- **Structural Anti-Silence Guardrails**
  - Every build automatically runs [`scripts/verify-audio-invariants.sh`](scripts/verify-audio-invariants.sh) + [`tests/test_audio_pipeline.c`](tests/test_audio_pipeline.c) (host DSP regression test across all 6 modes at 96kHz `S24_3LE` & `S16_LE`) + GitHub Actions CI + a runtime ALSA self-healing watchdog so silent/blast regressions cannot sneak back in.

---

## Original Audio "Mad Science" Highlights (Phantasm Engine & 64-bit Mastering)

> For the full signal-flow diagram, theory notes, and preset table, see **[`docs/AUDIO-TECH.en.md`](docs/AUDIO-TECH.en.md)**. For the complete system architecture and file-by-file C code walkthrough, see **[`docs/ARCHITECTURE.en.md`](docs/ARCHITECTURE.en.md)**!

Because writing a DAP OS from scratch is the perfect excuse to get weird, Kurogane OS includes **6 unconventional cross-disciplinary DSP theories** running in 64-bit `double`:

1. **Jiles-Atherton Magnetic Hysteresis + Elliptical Bass Monoing** — Ferromagnetic tape hysteresis dynamics, zero-DC Class-A triode 2nd harmonic warmth, and vinyl-lathe `<115 Hz` sub-bass mono centering.
2. **35mm Cinema Optical Halation** — Hurter-Driffield film highlight shoulder plus a subtle `4.5 ms` / `1.8 kHz` velvet optical glow inspired by 35mm cinema stock.
3. **Brainstem "Octopus-Cell" Transients + Schouten (1940) Missing-Fundamental Sub-Bass** — Neural onset-detector micro-transient sculpting paired with clean 2nd/3rd sub-harmonics so tiny earphones trick your brain into feeling deep sub-bass.
4. **Gravitational-Lens 4×4 Hadamard Coprime FDN (Side-Channel Only)** — Coprime prime-length early reflections (`353 / 541 / 757 / 1021` samples) applied **strictly to Side (`L-R`)**, expanding the 3D soundstage while keeping center vocals (`Mid`) 100% razor-locked.
5. **Silence-Gated Quantum Stochastic Resonance** — Inspired by inner-ear hair-cell Brownian motion: reveals threshold micro-detail in `4-14 kHz` while gating cleanly to `-151 dBFS` on silence.
6. **96 kHz Hypersonic Harmonic Synthesizer** — Synthesizes `19-42 kHz` ultrasonic harmonics live inside the native 96 kHz / 24-bit DAC domain.

---

## Two-Repository Split

To keep kernel (GPL-2.0) and userspace (MIT) licenses cleanly separated:

1. **Locked-BL kexec Boot Foundation**: [`xperia-xzs-locked-bl-kexec`](https://github.com/hinatamaxxx/xperia-xzs-locked-bl-kexec) (**GPL-2.0**)
   - Temp-root -> `kexec_mod_arm64` -> custom kernel / SD LineageOS / Kurogane OS launcher for bootloader-locked 602SO.
2. **This Repository (`kurogane-os`)** (**MIT**)
   - Zero-Android DAP userspace, 64-bit DSP/Mastering/Phantasm engines, UI, build scripts, and structural CI tests.

---

## Build & Boot Overview

> **Note**: Proprietary device firmware (`wlan.ko`, `fw_bcmdhd.bin`, `bcmdhd.cal`) and external standalone tools (`ffmpeg`, `curl`, `wpa_supplicant`) are **not** bundled in this repository. Extract device blobs from your own phone and fetch external tools from upstream.

### 1. Install Cross-Toolchain (WSL / Ubuntu)
```bash
sudo apt update
sudo apt install -y gcc gcc-aarch64-linux-gnu cpio gzip curl xz-utils
```

### 2. Extract Wi-Fi Blobs from Your Own Xperia XZs (602SO) (Optional)
```bash
./scripts/extract-blobs.sh
```

### 3. Verify Invariants & Cross-Compile (`build/ramdisk-kurogane-os.cpio.gz` + `sd-bin/kurogane-ui`)
```bash
./scripts/build.sh
```

### 4. Fetch Runtime Tools for SD Card (`/kurogane-bin/`)
```bash
./scripts/fetch-tools.sh
```
Copy `sd-bin/` (`kurogane-ui`, `curl`, `cacert.pem`, plus your chosen static ARM64 `ffmpeg` and `wpa_supplicant`) to `/kurogane-bin/` on your microSD card.

### 5. Boot via kexec (Windows PowerShell)
Point `-KexecDir` to your prepared artifacts from `xperia-xzs-locked-bl-kexec`:
```powershell
.\scripts\Boot-KuroganeOS.ps1 -KexecDir "path\to\kexec-artifacts"
```

### 6. 15-Second Zero-Reboot Hot-Swap Updates
While Kurogane OS is running over USB:
```powershell
.\scripts\Deploy-HotSwap.ps1 -DriveLetter F -VersionTag "v1.1"
```

### 7. PC-Less Persistent Auto-Boot (`kurogane-boot-apk/`)
Includes a clean Android 8.0 launcher APK source (`kurogane-boot-apk/`) that achieves **PC-less auto-boot on a locked bootloader** without touching `/boot` or `/system` (zero brick risk):
- **Full Customizability**: Drop custom `ramdisk.cpio.gz`, `kernel.Image`, `matching.dtb`, or `cmdline.txt` into `<SD>/kurogane-boot/` (or `/sdcard/kurogane-boot/`) to override the built-in APK fallback without rebuilding/reinstalling the APK. Everyday UI/DSP changes still deploy in 15s via SD hot-swap.
- **Safety Nets**: Interactive cancel countdown to stay in stock Android 8.0 anytime, automatic `<120s` bootloop guard, and `DISABLE_AUTOBOOT` SD escape hatch.

---

## Disclaimer, License & Trademarks

- **Use at Your Own Risk**: Provided "as-is" under the **MIT License** with no warranty. By design, Kurogane OS boots strictly in RAM via kexec and uses only the external microSD card — it never writes to internal eMMC/UFS or TA partitions. Rebooting always returns to stock Android.
- **Unofficial & Non-Affiliated**: Sony, Xperia, Walkman, Qualcomm, Broadcom, Shure, Apple, EarPods, YouTube, and YouTube Music are trademarks of their respective owners. Kurogane OS is an independent, unofficial hobby project and is not affiliated with or endorsed by any of those companies.
- **Third-Party Licenses**: See [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md) (`M PLUS 1p` OFL-1.1, `stb`, `dr_libs`, `qrcodegen`, `AutoEq`, etc.).
- **Unofficial Streaming Client**: The YouTube Music integration uses unofficial endpoints and may break whenever upstream changes. Any user OAuth tokens or cookies are stored strictly locally on the user's microSD card.
