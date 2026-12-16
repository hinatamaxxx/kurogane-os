# AGENTS.md — AI Coding Agent Guide for Kurogane OS

Welcome! If a user hands you this repository to add features, port to another device, or customize the UI/DSP, read this file first — it documents every hard-won hardware and protocol invariant on Xperia XZs (602SO / MSM8996 + WCD9335).

## 1. Architecture Overview

Kurogane OS is a zero-Android minimal Linux DAP OS built from 3 static ARM64 C binaries:

- [`src/kurogane_init.c`](src/kurogane_init.c) (`/init`): PID 1 init. Mounts `/proc`, `/sys`, `/dev`, `/tmp`, `/run`, `/mnt/sd`, brings up USB FunctionFS ADB + Mass Storage gadget, loads `wlan.ko`, and runs a respawn loop that hot-swaps `/mnt/sd/kurogane-bin/kurogane-ui` -> `/tmp/kurogane-ui`.
- [`src/kurogane_adbd.c`](src/kurogane_adbd.c) (`/sbin/kurogane-adbd`): Minimal native Linux FunctionFS ADB daemon (`KUROGANE01`). Supports single built-in shell commands (`reboot`, `dmesg`, `cat <path>`, `ls <dir>`, `ums-on`, `ums-off`, `restart-ui`). Note: `;` command chaining inside one `adb shell` string is NOT supported; run separate `adb shell` invocations.
- [`src/kurogane_ui.c`](src/kurogane_ui.c) (`/bin/kurogane-ui`): Main application:
  - **CPU3 (`SCHED_RR`, prio 20)**: `audio_thread_fn` — FLAC/MP3/WAV/FFmpeg decode -> `kurogane_resampler.h` (64-tap Kaiser-Sinc) -> `kurogane_dsp.c` (64-bit DSP) -> `kurogane_fir.h` (4800-tap min-phase AutoEq FIR) -> `kurogane_mastering.h` (Crossfeed, ISO 226, Craven 96-tap 2x upsampler 48->96kHz, ISP guard, Wannamaker 9th-order dither -> `S24_3LE` / `S16_LE`) -> `kurogane_phantasm.h` -> ALSA `pcmC0D0p`.
  - **CPU2**: Main UI event & framebuffer (`fb0`) render loop (`kurogane_one_ui.h`, `kurogane_kbd.h`, `kurogane_lyrics.h`).
  - **CPU0 (`SCHED_RR`, prio 25)**: `jack_instant_thread_fn` — exclusive `EV_SW` IRQ monitor for `Headset Jack`.
  - **CPU0/1 (`SCHED_OTHER`)**: Forked `curl` / `ffmpeg` / `wpa_supplicant` + cover-art decode (`kurogane_wifi.h`, `kurogane_ytm.h`).

## 2. Critical Hardware Invariants (DO NOT BREAK!)

1. **WCD9335 (Tasha) Headphone Routing (`kurogane_ui.c`)**:
   - `HPHL/HPHR` DAPM **ONLY** routes through `RX INT1/2 DEM MUX = CLSH_DSM_OUT`. Setting `NORMAL_DSM_OUT` (`CLS_AB`) disconnects the HPH PA completely -> total silence!
   - `COMP1 Switch` and `COMP2 Switch` MUST stay `0`. Setting `COMP1/2 = 1` clears `WCD9335_HPH_L_EN` bit `0x20`, bypassing `HPHL/HPHR Volume` and risking a +18 dB blast on track switch (`wcd9335.c:3495, 3848`).
   - `RX1/RX2 Digital Volume = 84` (0.0 dB unity) + `HPHL/HPHR Volume = 0..20`.
   - **Never close/reopen PCM `pfd` on normal track switches** (prevents PA power-cycle pop and `tasha->hph_l_gain` race).
   - **ALWAYS reopen PCM `pfd` on Speaker <-> Headphone route switches**: `wcd9335.c:11660` (`tasha_set_prim_interpolator_rate`) ONLY writes `RX{j}_RX_PATH_CTL` sample rate inside `tasha_hw_params()` for currently connected interpolators! Speakers (`WSA881x`) must run at native `48 kHz S16_LE`; Headphones support `96 kHz S24_3LE` / `96 kHz S16_LE` / `48 kHz S16_LE`.
   - Always prime full `start_threshold` frames (`6144` for 24-bit, `8192` for 16-bit) before calling `enforce_safe_hph_gain()` so `POST_PMU` has actually completed.
   - Re-apply `CLSH_DSM_OUT` + `enforce_safe_hph_gain()` when `SW_HEADPHONE_INSERT` / `SW_MICROPHONE_INSERT` arrives (~150ms after `SW_JACK_PHYSICAL_INSERT`), because `wcd-mbhc-v2` ZDET mutates HPH registers during impedance detection.
2. **Touch Input (Clearpad)**:
   - Xperia XZs Clearpad uses Linux MT Protocol Type A (`SYN_MT_REPORT` + `ABS_MT_TRACKING_ID`), not Type B slots.
3. **FFmpeg Filter Graph**:
   - Do NOT pass `:phase_response=0` to `aresample` (unsupported on standard `libswresample` builds -> immediate exit with 0 bytes). Use `aresample=48000:resampler=soxr:precision=28:dither_method=none`.
4. **YouTube Music (`src/kurogane_ytm.h`)**:
   - Always pass `-4` (force IPv4) to `curl`: ISP IPv6 prefixes frequently trigger YouTube `LOGIN_REQUIRED` bot blocks, and IPv4/IPv6 mismatch between `/player` and `googlevideo.com` causes HTTP 403.
   - Use `IOS_PRODUCER` over IPv4 (`&range=0-<clen-1>`), which returns HTTP 200 across the entire track without requiring a PO token (`IOS` and `ANDROID` return HTTP 403 after the first ~1 MB).

## 3. Build & Fast Iteration Workflow

- **Compile**: `./scripts/build.sh` (requires `aarch64-linux-gnu-gcc`).
- **Hot-swap deploy (no reboot, ~15s)**: `.\scripts\Deploy-HotSwap.ps1 -DriveLetter F -VersionTag "v1.x"`.
- **Diagnostics on live device**:
  - `adb -s KUROGANE01 shell "cat /tmp/audio_diag.txt"`
  - `adb -s KUROGANE01 shell "cat /tmp/ytm_play.log"`
  - `adb -s KUROGANE01 shell "cat /tmp/ffmpeg.err"`
  - `adb -s KUROGANE01 shell "cat /run/kurogane-alsa.status"`

## 4. Safety & Licensing Rules

- Never write to eMMC/UFS or TA partitions; everything runs in RAM + microSD (`/mnt/sd`).
- Never commit proprietary vendor blobs (`wlan.ko`, `fw_bcmdhd.bin`, `bcmdhd.cal`), third-party prebuilt binaries (`ffmpeg`, `curl`, `wpa_supplicant`), personal configs (`*.conf`, `cookies.txt`), or Sony/Walkman trademarked logos/assets.
