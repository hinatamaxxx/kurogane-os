<p align="right"><strong>日本語</strong> | <a href="ARCHITECTURE.en.md">English</a></p>

# Kurogane OS — 技術アーキテクチャ＆コード解説

Kurogane OS は Android フレームワーク（Zygote / SurfaceFlinger / AudioFlinger / Binder / HAL）を一切使わず、**Linux カーネル直上の静的リンク ARM64 バイナリ 3 本**だけで完結する専用 DAP OS です。

このドキュメントでは、「どのファイルが何をしていて、どういう設計で高速・高音質を実現しているか」をコードベースに沿って解説します。AI に改造を頼むときのマップとしてもそのまま使えます。

---

## 1. 全体構成（たった 3 つの実行バイナリ）

| バイナリ | ソース | 役割 |
| :--- | :--- | :--- |
| **`/init`** | [`src/kurogane_init.c`](../src/kurogane_init.c) | PID 1。仮想 FS マウント、USB Gadget (ADB + Mass Storage) 構成、Wi-Fi ドライバロード、ハードキー 3 回押し緊急再起動、`kurogane-ui` の SD ホットスワップ起動ループ |
| **`/sbin/kurogane-adbd`** | [`src/kurogane_adbd.c`](../src/kurogane_adbd.c) | 最小構成のネイティブ Linux FunctionFS ADB デーモン（`KUROGANE01`）。`reboot` / `dmesg` / `cat` / `ls` / `ums-on` / `ums-off` / `restart-ui` を外部シェルなしで直接処理 |
| **`/bin/kurogane-ui`** | [`src/kurogane_ui.c`](../src/kurogane_ui.c) ＋ 各 `.h` / `.c` | OS の心臓部。音声 DSP・ALSA 直接出力・フレームバッファ UI・タッチ入力・Wi-Fi・YouTube Music・歌詞同期・USB ドライブ化を 1 プロセス多スレッドで駆動 |

---

## 2. 4 コア Kryo CPU の役割分担（リアルタイム音途切れゼロ設計）

Xperia XZs（Snapdragon 820 / MSM8996）は 4 コア構成です。起動時は `maxcpus=1` で安全に kexec し、[`enable_all_kryo_cores()`](../src/kurogane_ui.c) で残り 3 コアをオンラインにして明示的にピン留めします：

```text
CPU3 (2.15 GHz BIG, SCHED_RR prio 20)  ──▶ audio_thread_fn（音声デコード・64-bit DSP・4800タップFIR・96kHz変換・ALSA出力）
CPU2 (2.15 GHz BIG, SCHED_OTHER)       ──▶ main()（Clearpad タッチ入力・フレームバッファ UI 描画・物理ボタン）
CPU0 (1.59 GHz LITTLE, SCHED_RR prio 25) ─▶ jack_instant_thread_fn（3.5mm ジャック EV_SW 割り込み即応監視）
CPU0/1 (LITTLE, SCHED_OTHER)           ──▶ art_decode_thread_fn / Wi-Fi / YouTube Music / fork した curl・ffmpeg
```

- **なぜこれが効くのか**：重いジャケ写デコードや `ffmpeg`/`curl` を `unpin_child_to_little_cores()` で LITTLE コア（CPU0/1）へ逃がし、音声スレッドに BIG コア（CPU3）を `SCHED_RR` で専有させることで、スクロールや画像読み込みで音が 1 サンプルも途切れません。

---

## 3. ファイル別コード解説（`src/` 全一覧）

### コア・起動・ADB
- **`kurogane_init.c`**
  - `CONFIG_DEVTMPFS` が無効な 3.18 カーネル上で `/sys/class/*` から `mknod` してデバイスノードを生成。
  - USB Composite Gadget（`adb` FunctionFS + `mass_storage` LUN）を構成し、カメラシャッターボタン 3 連打でいつでも純正 Android へ再起動できる安全デーモンを起動。
  - `/mnt/sd/kurogane-bin/kurogane-ui` があれば `/tmp/kurogane-ui` へコピーして `exec` する監視ループにより、**再起動ゼロ・約 15 秒のホットスワップ開発**を実現。
- **`kurogane_adbd.c`**
  - `/dev/usb-ffs/adb/ep0..ep2` を直接叩く純 C の ADB プロトコル実装（`A_CNXN` / `A_OPEN` / `A_WRTE` / `A_OKAY` / `A_CLSE`）。`busybox` すら不要。

### 音声エンジン・ALSA・WCD9335 直接制御
- **`kurogane_ui.c`（音声スレッド ＆ ALSA 層）**
  - **ライブラリ依存ゼロの ALSA 直接制御**：`libasound` を使わず `/dev/snd/controlC0` と `/dev/snd/pcmC0D0p` へ Linux カーネルの `SNDRV_CTL_IOCTL_*` / `SNDRV_PCM_IOCTL_*` を直接発行（要素 ID キャッシュ＋`g_alsa_mtx` で排他制御）。
  - **WCD9335 (Tasha) DAC 固有の重要制御**：
    - `SLIMBUS_0_RX -> AIF_MIX1_PB -> SLIM RX0/RX1 -> RX INT1_1/2_1 MIX1 -> RX INT1/2 DEM MUX (CLSH_DSM_OUT) -> HPHL/HPHR PA`
    - 爆音防止のため `COMP1/2 Switch = 0`（固定レジスタゲイン）＋ `RX1/2 Digital Volume = 84`（0.0 dB unity）＋ `POST_PMU` 完了後の `enforce_safe_hph_gain()`＋ 実行時セルフヒーリング監視を実装。
    - 3.5mm 抜き差し時は旧出力を 1ms 未満で遮断したうえで `g_route_dirty = 1` により PCM を約 20ms で再オープンし、`wcd9335.c` の `tasha_hw_params()` に正確な補間器サンプルレート（イヤホン 96kHz / スピーカー 48kHz）を書かせます。
  - **ユニバーサルデコーダ**：FLAC（`dr_flac.h`）・MP3（`dr_mp3.h`）・WAV はインプロセスで直接 `float32` 展開。それ以外（M4A / AAC / ALAC / OGG / OPUS / YouTube ストリーム）は静的 `ffmpeg` を `fork + pipe` して `soxr` 高精度 48kHz `f32le` を受け取ります。
  - **ゼロクリック切替**：DSP / FIR / Phantasm の設定を再生中に切り替えた際は、`old_fbuf` と新設定 `fbuf` を **42.7 ms の Raised-Cosine Hann 窓でクロスフェード**するため、ブツッというノイズが一切出ません。
- **`kurogane_resampler.h`**
  - 44.1 kHz / 88.2 kHz / 192 kHz 等のローカル音源を内部基準 48 kHz へ変換する 64 タップ Kaiser 窓 Sinc ポリフェーズリサンプラー。
- **`kurogane_dsp.c` / `kurogane_dsp.h`**
  - 64-bit `double` DSP チェーン（ITU-R BS.1770 K-Weighted 音量均一化、高域倍音補完、アナログ低音位相補正、アナログ盤響き補正、音場クリア補正、10 バンド EQ、トゥルーピークリミッター）。
- **`kurogane_fir.h` / `kurogane_earpods_fir.h`**
  - 4800 タップ最小位相 FIR 畳み込みエンジン（Overlap-Add）。Shure SE215（`/assets/autoeq_se215.wav`）と有線 Apple EarPods（C 配列内蔵）＋ SD `/mnt/sd/AutoEq/*.wav` に対応。
- **`kurogane_mastering.h` / `kurogane_phantasm.h`**
  - 64-bit マスタリング段（Crossfeed / ISO 226 / Craven 96タップ 2x アップサンプラー / ISP ガード / Wannamaker 9次ディザ・`S24_3LE` パック）および 独自 6 理論 Phantasm Engine（詳細は [`AUDIO-TECH.md`](AUDIO-TECH.md)）。

### UI・描画・タッチ・入力
- **`kurogane_one_ui.h` ＋ `kurogane_ui.c`（UI 描画層）**
  - **超高速 RAM バックバッファ描画**：`/dev/fb0` の遅い VRAM 読み出しを避けるため、RAM 上の `g_fb`（1080×1920×4B）に対して整数アルファブレンド・アンチエイリアス円弧・キャッシュ済みグリフマスク（`stb_truetype.h` + `M PLUS 1p`）を描画し、変更領域だけを `fb0` へ一括転送（対応時はダブルバッファ＋VSYNC フリップ）。
  - **Dirty Flag 部分再描画**：`DIRTY_HEADER` / `DIRTY_BODY` / `DIRTY_SEEK` / `DIRTY_NAV` の必要領域だけを再描画し、指に吸い付く慣性スクロールを実現。
  - **Clearpad MT Protocol Type A**：Xperia XZs のタッチドライバ固有の Type A イベント（`SYN_MT_REPORT`）を直接デコード。物理音量ボタン長押し連続加減算や 3.5mm マイク付きリモコンボタンも処理。
- **`kurogane_kbd.h`**
  - Gboard 風のダーク配色・日本語かな 9 キーフリック／英字／数字キーボード（リアルタイム予測変換候補バー付き）。
- **`kurogane_lyrics.h`**
  - LRCLIB API からタイムスタンプ付き LRC 歌詞を非同期取得し、再生位置に連動した滑らかなスクロール＋歌詞行タップによる即時シークを実現。

### 通信・YouTube Music・ストレージ
- **`kurogane_wifi.h`**
  - BCM4359 `wlan0` を `wpa_supplicant` 制御ソケット経由で非同期スキャン・接続し、外部ツール不要の **純 C 製 DHCPv4 クライアント**（UDP raw socket で `DISCOVER -> OFFER -> REQUEST -> ACK`）で IP・ゲートウェイ・DNS を自動設定。
- **`kurogane_ytm.h`**
  - 非公式 InnerTube API クライアント（QR OAuth2 デバイスログイン、パーソナライズされた 3×3 クイックピック／棚 UI、検索サジェスト、閲覧履歴・アップロード曲タブ）。
  - **爆速 0.3 秒再生パイプライン**：IPv4 強制（`-4`）＋ `IOS_PRODUCER` 4 段フォールバック（`visitorData` 自動キャッシュ＆リフレッシュ）で ~0.19 秒で URL 解決 → 即 `ytm://stream` ライブ再生開始 → 再生の裏で高解像度ジャケ写差し替え＆512KB 並列 RAM キャッシュを完了させ、歌詞タップシークも 20ms で応答。
- **USB Mass Storage 共存（`toggle_usb_mass_storage()`）**
  - SD カードを PC へマウントする際は再生を一時停止して `/mnt/sd` を安全にアンマウント → `f_mass_storage/lun/file` へブロックデバイスを渡します。PC 側で取り外しまたは `ums-off` すると自動で `/mnt/sd` を再マウントしてライブラリを再スキャンします。

---

## 4. 品質・無音再発防止の仕組み

- [`scripts/verify-audio-invariants.sh`](../scripts/verify-audio-invariants.sh)：WCD9335 レジスタ不変条件・FFmpeg フィルタ・IPv4 強制・商標クリーン状態を静的チェック。
- [`tests/test_audio_pipeline.c`](../tests/test_audio_pipeline.c)：ホスト上で全 6 Phantasm モード × 96kHz `S24_3LE`/`S16_LE` ＋ 無音フロアにテスト波形を通して無音・NaN・クリップを自動検知。
- [`.github/workflows/ci.yml`](../.github/workflows/ci.yml)：プッシュ／PR ごとに上記ゲートと ARM64 クロスビルドを自動実行。
