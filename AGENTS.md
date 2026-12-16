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

## 2. Golden Audio Anti-Silence & Anti-Blast Rules (STRICT — NEVER BREAK!)

Every rule below corresponds to a real hardware/protocol bug previously debugged on live 602SO hardware. **Never violate any of these 10 invariants:**

1. **Lock `RX INT1/2 DEM MUX = CLSH_DSM_OUT`** (`kurogane_ui.c`):
   - Switching to `NORMAL_DSM_OUT` (`CLS_AB`) completely disconnects the WCD9335 HPH PA in DAPM -> total silence.
   - Perform a one-time `NORMAL_DSM_OUT -> CLSH_DSM_OUT` (`0->1`) resync on startup to recover from any stale kernel DAPM state.
2. **Lock `COMP1 Switch = 0` & `COMP2 Switch = 0`, and NEVER close `pfd` on track switch**:
   - `wcd9335.c:3495, 3848`: `COMP1/2 = 1` clears `WCD9335_HPH_L_EN` bit `0x20`, bypassing `HPHL/HPHR Volume` and risking a +18 dB ear-shattering blast on track switch.
   - Keep `RX1/RX2 Digital Volume = 84` (0.0 dB unity) + `HPHL/HPHR Volume = 0..20`. Keep `pfd` (`pcmC0D0p`) open continuously across track/DSP/preset switches.
3. **Call `enforce_safe_hph_gain()` ONLY AFTER `POST_PMU` completes**:
   - After opening `pfd`, prime the full `start_threshold` (`6144` frames for 24-bit, `8192` frames for 16-bit) of silence so Q6 DMA actually triggers and `HPHL/HPHR PA POST_PMU` finishes, wait `5ms`, and THEN call `enforce_safe_hph_gain()`.
4. **Speaker <-> Headphone switch = `<1ms` old-output cutoff + clean PCM reopen**:
   - `wcd9335.c:11660` (`tasha_set_prim_interpolator_rate`) ONLY writes `RX{j}_RX_PATH_CTL` sample rate inside `tasha_hw_params()` for currently connected interpolators. Switching `INT7/8 <-> INT1/2` at 96 kHz without reopening PCM causes a 48k/96k clock mismatch (garbled/silent audio).
   - Speakers (`WSA881x`) ALWAYS run native `48 kHz S16_LE`; Headphones run `96 kHz S24_3LE` / `96 kHz S16_LE` / `48 kHz S16_LE`. Always set `g_route_dirty = 1` to reopen PCM cleanly (~20ms).
5. **Re-lock HPH registers after `wcd-mbhc-v2` ZDET finishes**:
   - ~150ms after `SW_JACK_PHYSICAL_INSERT=1`, `wcd-mbhc-v2` completes impedance detection and mutates HPH PA registers. Always re-apply `CLSH_DSM_OUT` + `enforce_safe_hph_gain()` when `SW_HEADPHONE_INSERT=1` / `SW_MICROPHONE_INSERT=1` arrives, and always clear `g_muted = 0` on plug-in.
6. **FFmpeg filter safety & `EINTR` handling**:
   - Do NOT pass unsupported `libswresample` options like `:phase_response=0` (causes instant 0-byte exit -> silence + auto-skip loop). Use `aresample=48000:resampler=soxr:precision=28:dither_method=none`.
   - Retry `read(ff_fd, ...)` on `errno == EINTR`, and guard `< 0.5s` decode failures against triggering `g_track_eof` auto-skip.
7. **YouTube / `curl` MUST use `-4` (IPv4) + `IOS_PRODUCER` + `&range=`**:
   - ISP IPv6 prefixes frequently trigger YouTube `LOGIN_REQUIRED` bot blocks, and IPv4/IPv6 mismatch between `/player` and `googlevideo.com` causes HTTP 403.
   - `IOS` and `ANDROID` URLs return HTTP 403 after the first ~1 MB without a PO token; `IOS_PRODUCER` over IPv4 returns HTTP 200 across the entire track.
8. **Thread-safe HTTP temp files & instant track-tap cancellation**:
   - Always use unique per-request temp files (`/tmp/ytm_req_%u.json` / `/tmp/ytm_resp_%u.json`) in `kurogane_ytm.h`.
   - On track tap, immediately stop previous playback and kill in-flight `curl`/`ffmpeg` so audio and UI metadata never desync.
9. **Touch Input (Clearpad)**:
   - Xperia XZs Clearpad uses Linux MT Protocol Type A (`SYN_MT_REPORT` + `ABS_MT_TRACKING_ID`), not Type B slots.
10. **Verified UMS Hot-Swap & Post-Change Audio Checklist**:
    - Always verify `/mnt/sd/kurogane-bin/ver.txt` on the device after `ums-off` BEFORE `restart-ui` (prevents stale Windows FAT32 cache deploys).
    - After any audio change, verify: (a) `/run/kurogane-alsa.status` all `=0`, (b) `/tmp/audio_diag.txt` shows `pk_in > 0`, `pcm_pk > 0`, `rx1=84`, `comp1=0`, (c) `/tmp/ffmpeg.err` empty, (d) SD <-> YouTube switch, and (e) 3.5mm plug/unplug round-trip!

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
