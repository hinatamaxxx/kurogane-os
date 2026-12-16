<p align="right"><a href="ARCHITECTURE.md">日本語</a> | <strong>English</strong></p>

# Kurogane OS — Technical Architecture & Code Walkthrough

Kurogane OS completely bypasses the Android userspace (no Zygote, SurfaceFlinger, AudioFlinger, Binder, or Android HALs). The entire operating system consists of **3 static ARM64 C binaries** running directly on top of the Linux kernel.

This guide maps every source file and explains how the system achieves gap-free real-time 96kHz/24-bit audio, snappy framebuffer UI, and instant streaming. It also doubles as a blueprint if you feed this repository to an AI agent to hack on.

---

## 1. High-Level Structure (Just 3 Static Binaries)

| Binary | Source | Responsibility |
| :--- | :--- | :--- |
| **`/init`** | [`src/kurogane_init.c`](../src/kurogane_init.c) | PID 1 init. Mounts virtual filesystems, configures USB Composite Gadget (ADB + Mass Storage), loads `wlan.ko`, runs a 3x-camera-button emergency reboot daemon, and runs the SD hot-swap respawn loop for `kurogane-ui`. |
| **`/sbin/kurogane-adbd`** | [`src/kurogane_adbd.c`](../src/kurogane_adbd.c) | Minimal native Linux FunctionFS ADB daemon (`KUROGANE01`). Handles `reboot`, `dmesg`, `cat`, `ls`, `ums-on`, `ums-off`, and `restart-ui` directly with zero BusyBox/shell dependency. |
| **`/bin/kurogane-ui`** | [`src/kurogane_ui.c`](../src/kurogane_ui.c) + modules | The core OS process: multi-threaded audio DSP, direct ALSA/WCD9335 hardware control, framebuffer UI, touch/button input, Wi-Fi/DHCP, YouTube Music, synced lyrics, and USB Mass Storage toggle. |

---

## 2. 4-Core Kryo CPU Pinning (Zero-Dropout Real-Time Audio)

Snapdragon 820 (MSM8996) boots safely via kexec with `maxcpus=1`; `enable_all_kryo_cores()` in [`src/kurogane_ui.c`](../src/kurogane_ui.c) brings `cpu1..3` online and pins workloads cleanly:

```text
CPU3 (2.15 GHz BIG, SCHED_RR prio 20)    -> audio_thread_fn (decode, 64-bit DSP, 4800-tap FIR, 96kHz, ALSA PCM)
CPU2 (2.15 GHz BIG, SCHED_OTHER)         -> main() (Clearpad touch, fb0 rendering, hardware volume/headset keys)
CPU0 (1.59 GHz LITTLE, SCHED_RR prio 25) -> jack_instant_thread_fn (3.5mm jack EV_SW interrupt monitor)
CPU0/1 (LITTLE, SCHED_OTHER)             -> cover-art decode, Wi-Fi, YouTube Music, forked curl / ffmpeg
```

Forked child processes (`curl` / `ffmpeg`) explicitly call `unpin_child_to_little_cores()` (`CPU0/1`, `SCHED_OTHER`) so heavy decoding or network bursts never preempt the real-time audio core on CPU3.

---

## 3. File-by-File Code Walkthrough (`src/`)

### Boot & Native ADB
- **`kurogane_init.c`**: Populates `/dev` nodes via `/sys/class/*` + `mknod` (stock 3.18 lacks `CONFIG_DEVTMPFS`), configures USB `adb` + `mass_storage`, and checks `/mnt/sd/kurogane-bin/kurogane-ui` on every UI restart so developers get **~15-second zero-reboot hot-swap deploys**.
- **`kurogane_adbd.c`**: Pure-C FunctionFS ADB server speaking the ADB framing protocol (`A_CNXN` / `A_OPEN` / `A_WRTE` / `A_OKAY` / `A_CLSE`) directly on `/dev/usb-ffs/adb/ep0..ep2`.

### Audio Engine & Direct WCD9335 Hardware Control
- **`kurogane_ui.c` (Audio Thread & ALSA Layer)**:
  - **Zero-dependency direct ALSA**: Issues `SNDRV_CTL_IOCTL_*` and `SNDRV_PCM_IOCTL_*` straight to `/dev/snd/controlC0` and `/dev/snd/pcmC0D0p` with mixer element caching and `g_alsa_mtx`.
  - **WCD9335 (Tasha) hardware routing**:
    - `SLIMBUS_0_RX -> AIF_MIX1_PB -> SLIM RX0/RX1 -> RX INT1_1/2_1 MIX1 -> RX INT1/2 DEM MUX (CLSH_DSM_OUT) -> HPHL/HPHR PA`.
    - Locks `COMP1/2 Switch = 0` and `RX1/2 Digital Volume = 84` (0.0 dB unity) to eliminate the kernel compander +18 dB blast bug, primes full `start_threshold` frames before `enforce_safe_hph_gain()` so `POST_PMU` finishes first, and runs a 1-second runtime self-healing watchdog.
    - On 3.5mm plug/unplug: cuts off the old output in `<1ms`, then cleanly reopens PCM (~20ms) so `wcd9335.c`'s `tasha_hw_params()` programs exact interpolator rates (96kHz/24-bit on headphones, native 48kHz on WSA881x speakers), plus re-locks HPH registers when `SW_HEADPHONE_INSERT` arrives after `wcd-mbhc-v2` ZDET.
  - **Universal decoder**: Native in-process `dr_flac.h`, `dr_mp3.h`, and WAV decoders; everything else (M4A, AAC, ALAC, OGG, OPUS, live streams) pipes through static ARM64 `ffmpeg` (`soxr` 48kHz `f32le`) with `EINTR`-safe reads.
  - **Zero-click live toggling**: Live DSP/FIR/Mastering/Phantasm switches crossfade between `old_fbuf` and new `fbuf` over a **42.7 ms raised-cosine Hann window**.
- **`kurogane_resampler.h`**: 64-tap Kaiser-windowed Sinc polyphase resampler converting arbitrary input sample rates cleanly to the 48 kHz internal DSP bus.
- **`kurogane_dsp.c` / `kurogane_dsp.h`**: 64-bit `double` DSP chain (ITU-R BS.1770 K-weighted LUFS Dynamic Normalizer, Harmonic Upscaler, Analog Phase, Turntable Warmth, Stage Clarity, 10-band EQ, true-peak limiter).
- **`kurogane_fir.h` / `kurogane_earpods_fir.h`**: 4800-tap minimum-phase overlap-add FIR convolver for AutoEq headphone correction (SE215, Apple EarPods, and custom `/mnt/sd/AutoEq/*.wav`).
- **`kurogane_mastering.h` / `kurogane_phantasm.h`**: Peer-reviewed 64-bit mastering chain (Crossfeed, ISO 226, Craven 96-tap apodizing 2x upsampler, ISP guard, Wannamaker 9th-order dither -> `S24_3LE` / `S16_LE`) and the 6-theory Phantasm Engine (see [`AUDIO-TECH.en.md`](AUDIO-TECH.en.md)).

### Framebuffer UI, Touch, Keyboard & Lyrics
- **`kurogane_one_ui.h` + `kurogane_ui.c` (UI Layer)**:
  - Renders into a fast RAM backbuffer (`g_fb`, 1080×1920 RGBA) using integer alpha blending, anti-aliased rings/arcs, and a glyph bitmap cache (`stb_truetype.h` + `M PLUS 1p`), flushing only dirty regions (`DIRTY_HEADER` / `DIRTY_BODY` / `DIRTY_SEEK` / `DIRTY_NAV`) to `/dev/fb0` (with double-buffered VSYNC pan when supported).
  - Decodes Xperia XZs Clearpad MT Protocol Type A (`SYN_MT_REPORT`), physical volume hold acceleration, and 3.5mm inline headset remote buttons.
- **`kurogane_kbd.h`**: Dark Kana-9 Japanese flick / QWERTY / numeric touch keyboard with a live predictive suggestion bar.
- **`kurogane_lyrics.h`**: Async LRCLIB LRC fetcher with smooth playback-synced scrolling and tap-a-line-to-seek.

### Networking, YouTube Music & USB Storage
- **`kurogane_wifi.h`**: Drives BCM4359 `wlan0` via `wpa_supplicant` control socket plus a **pure-C built-in DHCPv4 client** (`DISCOVER -> OFFER -> REQUEST -> ACK` over raw UDP socket).
- **`kurogane_ytm.h`**: Unofficial InnerTube client (QR OAuth2 device flow, Home shelves, search suggestions, history/uploads). Uses **IPv4-forced (`-4`) 4-tier `IOS_PRODUCER`** resolution (~0.19s) -> immediate `ytm://stream` playback (~0.30s to first note) -> asynchronous background hi-res artwork upgrade + 512KB parallel RAM cache for 20ms lyric-tap seeking.
- **USB Mass Storage Coexistence (`toggle_usb_mass_storage()`)**: Cleanly pauses audio and unmounts `/mnt/sd` before exposing `/dev/block/mmcblk0` to a host PC via `f_mass_storage/lun/file`, then automatically remounts and rescans the library on eject.

---

## 4. Structural Regression Safety

- [`scripts/verify-audio-invariants.sh`](../scripts/verify-audio-invariants.sh) enforces all WCD9335/FFmpeg/IPv4/hygiene invariants on every build.
- [`tests/test_audio_pipeline.c`](../tests/test_audio_pipeline.c) runs real test waveforms through all 6 Phantasm + Mastering modes at 96kHz (`S24_3LE` & `S16_LE`) plus a silence-floor check on the host before any binary is packaged.
- [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) runs the full gate + ARM64 cross-compile on every push and pull request.
