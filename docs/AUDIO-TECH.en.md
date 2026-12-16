<p align="right"><a href="AUDIO-TECH.md">日本語</a> | <strong>English</strong></p>

# Kurogane OS — Original Audio "Mad Science" & 64-bit Mastering Deep-Dive

The entire Kurogane OS audio pipeline is written in pure **64-bit double-precision C99 (`double`)** with **zero `malloc` inside the real-time audio loop**.

Because a plain 5-band EQ felt way too boring for a scratch-built DAP OS, Kurogane OS stacks an original **6-theory cross-disciplinary "Hallucination" Engine (`src/kurogane_phantasm.h`)** on top of a **peer-reviewed audiophile mastering chain (`src/kurogane_mastering.h` + `src/kurogane_fir.h`)**.

---

## Complete Signal Flow (Dedicated CPU3 `SCHED_RR` Thread)

```text
FLAC / MP3 / WAV / FFmpeg (M4A, OPUS, YouTube Live Stream)
  │
  ▼ [48 kHz Base] 64-Tap Kaiser-Windowed Sinc Polyphase Resampler (kurogane_resampler.h)
  │
  ▼ [64-bit DSP]  Kurogane DSP (ITU-R BS.1770 LUFS Normalizer / Harmonic Upscaler /
  │               Analog Phase / Turntable Warmth / Stage Clarity / 10-Band EQ)
  │
  ▼ [AutoEq FIR]  4800-Tap Minimum-Phase FIR Convolver (kurogane_fir.h: SE215, EarPods, custom WAV)
  │
  ▼ [Mastering]   Bauer / Meier 250us ITD Crossfeed -> ISO 226:2023 Dynamic Equal-Loudness
  │
  ▼ [Phantasm A]  Stage A @ 48 kHz: Magnetic Hysteresis / 35mm Optical Halation /
  │               Octopus-Cell Transients & Missing-Fundamental Sub-Bass /
  │               Gravitational-Lens Side-Only Hadamard FDN / Quantum Stochastic Resonance
  │
  ▼ [2x Upsample] Peter Craven (JAES 2004) 96-Tap Cepstral Min-Phase Apodizing 2x (48 -> 96 kHz)
  │
  ▼ [Phantasm B]  Stage B @ 96 kHz: 19-42 kHz Hypersonic Ultrasonic Harmonic Synthesizer
  │
  ▼ [Quantizer]   Nielsen & Lund ISP Soft Guard -> Wannamaker (JAES 1992) 9th-Order Noise-Shaped TPDF Dither
  │
  ▼ [Direct DAC]  WCD9335 (Tasha) Unlocked 0.48 Hz HPF + Native 96 kHz / 24-bit (S24_3LE) Output
```

---

## Part 1: Phantasm Engine — 6 Cross-Disciplinary Audio Theories (`src/kurogane_phantasm.h`)

Six ideas borrowed from **ferromagnetism, cinema optics, auditory neuroscience, room acoustics, statistical physics, and psychoacoustics**, engineered to be unconditionally stable and subtle enough for daily listening.

### Theory 1: Jiles-Atherton Magnetic Hysteresis + Elliptical Bass Monoing + 180g Vinyl MC Physics
- **Inspiration**: Ferromagnetic hysteresis in analog master tape (Jiles-Atherton model), vinyl cutting-lathe physical bass constraints, and Moving-Coil cartridge compliance.
- **How it works**:
  - Uses sample-to-sample flux slew ($dB/dt$) to apply subtle magnetic hysteresis memory alongside a **zero-DC Class-A triode 2nd harmonic** stage for tactile body without muddying low-level detail.
  - Gently mono-centers the Side (`L-R`) component below **115 Hz** (Elliptical Bass Monoing), locking bass punch dead-center just like a freshly cut 180g LP.

### Theory 2: 35mm Cinema Optical Halation (Hurter-Driffield Shoulder + 4.5 ms Velvet Halo)
- **Inspiration**: Kodak 35mm motion-picture film — bright highlights roll off smoothly along the Hurter-Driffield characteristic curve while light scatters slightly through the film base to create a warm red halo (halation).
- **How it works**:
  - Replaces harsh digital ceiling saturation with a film-shoulder curve, and blends a tiny, warm **`4.5 ms` (`216` samples @ 48 kHz), `1.8 kHz`-bandlimited** highlight halo that turns clinical digital glare into cinema-grade silk.

### Theory 3: Auditory Brainstem "Octopus-Cell" Transients + Schouten (1940) Missing-Fundamental Sub-Bass
- **Inspiration**: Octopus cells in the ventral cochlear nucleus (which fire strictly on ultra-fast acoustic onsets) and Dutch physicist J. F. Schouten's 1940 psychoacoustic discovery that the human brain reconstructs deep fundamental pitch from clean harmonic overtones.
- **How it works**:
  - Extracts the fast-minus-slow onset envelope above 250 Hz to crystallize micro-transients without cranking harsh treble EQ.
  - Simultaneously synthesizes clean 2nd/3rd harmonics (`60-180 Hz`) driven by `30-68 Hz` sub-bass energy so compact earphones/IEMs produce a convincing visceral sub-bass illusion.

### Theory 4: Gravitational-Lens 4×4 Hadamard Coprime FDN (Side-Channel Only)
- **Inspiration**: Spatial lensing + colorless orthonormal Feedback Delay Networks with mutually coprime prime delay lines.
- **How it works**:
  - Splits stereo into **Mid (`L+R`)** and **Side (`L-R`)**. Applies a 4×4 orthonormal Hadamard FDN with four prime delays (**`353` / `541` / `757` / `1021` samples** = `7.35` / `11.27` / `15.77` / `21.27 ms`) **exclusively to the Side channel**.
  - Because **Mid is never touched by reverb**, center vocals and kick drums stay 100% locked and dry while the stereo stage expands naturally outside your head.

### Theory 5: Silence-Gated Quantum Stochastic Resonance (`4-14 kHz` Micro-Detail)
- **Inspiration**: Brownian stochastic resonance in inner-ear hair cells, where tiny uncorrelated fluctuations help sub-threshold signals cross detection thresholds.
- **How it works**:
  - Injects a microscopic, envelope-proportional uncorrelated field in `4-14 kHz` strictly while music is active. On silence, the gate closes completely (`< -151 dBFS`, zero hiss).

### Theory 6: 96 kHz Hypersonic Harmonic Synthesizer (`19-42 kHz`)
- **Inspiration**: Oohashi et al. (2000) Hypersonic Effect research on ultrasonic spectral content above 20 kHz.
- **How it works**:
  - Runs natively inside the **96 kHz stage (`wos_phantasm_process_96k`)** after 2x upsampling, synthesizing smooth **`19-42 kHz` ultrasonic harmonics** from upper-band musical partials and delivering them straight to the 96 kHz / 24-bit WCD9335 DAC.

### The 6 Phantasm Presets
| Preset | Character |
| :--- | :--- |
| **Off** | Pure peer-reviewed mastering chain only |
| **NEON APEX (Recommended)** | Balanced studio-grade synergy of all 6 theories |
| **180g Vinyl MC** | Heavy magnetic hysteresis, elliptical bass punch, warm lacquer |
| **Holographic Hall** | Maximum Side-only 4×4 Hadamard 3D expansion with dry center vocals |
| **35mm Cinema Silk** | Optical halation + crystalline transients + missing-fundamental sub-bass |
| **FEVER DREAM** | Unapologetic full mad-scientist surreal mode |

---

## Part 2: Peer-Reviewed Mastering Foundation (`src/kurogane_mastering.h` + `src/kurogane_fir.h`)

1. **Peter Craven (JAES 2004) 96-Tap Cepstral Minimum-Phase Apodizing 2x Upsampler (48 -> 96 kHz)** — `0%` pre-ringing (peak at tap 6 = `0.06 ms`), `±0.12 dB` flat to 20 kHz, `-240 dB` stopband null at 48 kHz.
2. **Robert A. Wannamaker (JAES 1992, Table 3) 9th-Order Psychoacoustic Noise-Shaped TPDF Dither** — `-25.2 dB` quantization noise depression at the 3.5 kHz ear-canal resonance (`~121 dB` perceptual DR on 16-bit, `>160 dB` on 24-bit `S24_3LE`), switching to a 3rd-order ultrasonic shaper (`>28 kHz`) at 96 kHz.
3. **Bauer (1961) / Linkwitz (1971) / Jan Meier Binaural Crossfeed + 250 µs ITD** — 700 Hz head-shadow LPF + interaural time delay with energy-conserving tonal compensation.
4. **ISO 226:2023 Volume-Linked Equal-Loudness Contour** — Automatically restores 95 Hz warmth and 8.5 kHz air only at quiet listening volumes, tapering seamlessly to `0.0 dB` flat at reference volume.
5. **4800-Tap Minimum-Phase AutoEq FIR (`src/kurogane_fir.h`)** — Real-time FFT/overlap-add convolution for Shure SE215, Apple EarPods, and any user-provided `/mnt/sd/AutoEq/*.wav`.
6. **WCD9335 Hidden Hardware Capabilities (`src/kurogane_ui.c`)** — Unlocks the hidden **`0.48 Hz`** DAC interpolator HPF (`CF_NEG_3DB_0P48HZ`, stock default is 4 Hz) and runs true **native 96 kHz / 24-bit `S24_3LE`** straight over SLIMBUS.

---

## Structural Regression Protection

Every build compiles and executes [`tests/test_audio_pipeline.c`](../tests/test_audio_pipeline.c) across all 6 Phantasm modes at 96 kHz (`S24_3LE` & `S16_LE`) plus a silence-floor runaway test so zero-sound or NaN regressions are caught before a binary can ever be packaged.
