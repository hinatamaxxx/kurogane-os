<p align="right"><strong>日本語</strong> | <a href="README.en.md">English</a></p>

# Kurogane OS (黒鉄 OS)

**ブートローダー未解除の Xperia XZs (602SO / MSM8996 + WCD9335) 上で Android を完全に排して動く、ゼロ Android 専用高音質 DAP OS（実験・趣味プロジェクト）**

日本の高級ポータブルオーディオプレイヤー（ソニーのウォークマン等）の操作感や世界観を意識して、Linux フレームバッファ + ALSA 直接制御 + 64bit DSP でゼロから組んだ最小構成の専用音楽プレイヤー OS です。

> **ステータス / スタンス**
> とりあえず一通り動く状態になったので公開しました！
> 今後、趣味でゆるく拡張して使いやすくしていく予定です。そのまま AI（Claude / Gemini / Codex 等）に読ませて改造・移植・活用してもらうベースとしても大歓迎です（AI エージェント向けの引き継ぎ資料は [`AGENTS.md`](AGENTS.md) にまとめてあります）。

---

## スクリーンショット (Screenshots)

| 再生画面 (Now Playing) | 音楽ライブラリ (Library) | 音質設定 (Sound DSP) | システム設定 (System) |
| :---: | :---: | :---: | :---: |
| ![Now Playing](docs/screenshots/01_now_playing.png) | ![Library](docs/screenshots/02_library.png) | ![Sound Settings](docs/screenshots/03_sound_settings.png) | ![System Settings](docs/screenshots/04_system_settings.png) |

---

## 主な特徴 (Features)

- **ゼロ Android・超軽量ネイティブ C 構成**
  - `/init`・`/sbin/kurogane-adbd`・`/bin/kurogane-ui` の 3 バイナリのみ（静的リンク ARM64）。
  - 4コア Kryo CPU 活用（CPU3 = リアルタイム音声 DSP 専用、CPU2 = UI 描画、CPU0/1 = 通信・デコード・3.5mm ジャック割り込み監視）。
- **ハードウェア直結 96kHz / 24-bit ハイレゾ音声エンジン**
  - WCD9335 (Tasha) DAC へ ALSA ioctl で直接出力（3.5mm ヘッドホン出力は **96kHz / 24-bit `S24_3LE`** 対応、スピーカーは WSA881x 48kHz ネイティブ駆動）。
  - 3.5mm 抜き差し専用リアルタイムスレッド（旧出力を 1ms 未満で遮断＋約 20ms でハードウェアクロック同期切替、挿し直し時の自動ミュート解除、誤爆音防止保護付き）。
  - ローカル再生対応：FLAC / MP3 / WAV（内蔵デコーダ）＋ M4A / AAC / ALAC / OGG / OPUS 等（外部静的 `ffmpeg` パイプ）。
- **64-bit Double オーディオ DSP & マスタリングエンジン**
  - **Kurogane DSP (`kurogane_dsp.c`)**：ITU-R BS.1770 K-Weighted 音量均一化（Dynamic Normalizer）、高域倍音補完（Harmonic Upscaler）、アナログ位相補正（Analog Phase）、アナログ盤響き補正（Turntable Warmth）、音場クリア補正（Stage Clarity）、10バンド EQ。
  - **4800タップ最小位相 AutoEq FIR 畳み込み (`kurogane_fir.h`)**：Shure SE215 / Apple EarPods（3.5mm）向け補正プロファイル内蔵＋SD カード `/mnt/sd/AutoEq/*.wav` 追加対応。
  - **Mastering Engine (`kurogane_mastering.h`)**：Bauer / Meier バイノーラルクロスフィード（250µs ITD）、ISO 226:2023 小音量バランス補正、Peter Craven 96タップ最小位相アポダイジング 2x アップサンプラー（48→96kHz）、ISP リミッター、Wannamaker 9次聴覚ノイズシェーピング TPDF ディザ。
  - **Phantasm Engine (`kurogane_phantasm.h`)**：物理学・光学・脳神経科学・音響心理学を音声 DSP に落とし込んだ **独自 6 理論クロスディシプリナリ「幻覚」エンジン**（詳細は下記）。

---

## 独自オーディオ「謎技術」ハイライト（Phantasm Engine & 64-bit Mastering）

> 詳しい数式・信号フロー・プリセット解説は **[`docs/AUDIO-TECH.md`](docs/AUDIO-TECH.md)**、全体のシステム構成＆Cソースコード徹底解説は **[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)** にまとめてあります！

「せっかく専用 OS をゼロから書くなら」と、異分野の理論を 64-bit `double` 演算で本気で実装した 6 理論を積んでいます：

1. **Jiles-Atherton 強磁性ヒステリシス ＋ 楕円ベースモノ化** — 磁気テープの磁化履歴方程式と純 A 級三極管 2 次倍音、115 Hz 以下のレコード盤風モノラル引き締め
2. **35mm 映画フィルム光学ハレーション** — Hurter-Driffield 感光曲線＋4.5ms / 1.8kHz の「光のにじみ」を音声ハイライトへ適用
3. **脳幹「タコ細胞（Octopus Cell）」トランジェント ＋ Schouten (1940) ミッシング・ファンダメンタル** — 音の立ち上がり神経着想の輪郭彫刻＋倍音列で脳に超低音を錯覚させる重低音合成
4. **重力レンズ着想 4×4 Hadamard 素数遅延 FDN（Side 限定）** — 素数遅延（`353 / 541 / 757 / 1021` サンプル）を Side（L−R）だけに掛けて、ボーカル（Mid）を 1 ミリも曇らせずに 3D 頭外展開
5. **無音ゲート付き量子確率共鳴（Stochastic Resonance）** — 内耳の有毛細胞のブラウン運動着想、無音時は `-151 dBFS` に完全閉鎖しつつ 4〜14 kHz の微小ディテールを浮き彫り
6. **96 kHz ハイパーソニック・ハーモニクス合成** — 96 kHz ネイティブ空間で 19〜42 kHz の可聴域外ハーモニクスを生合成して WCD9335 24-bit DAC へ直結

さらに土台には **Peter Craven (JAES 2004) 96タップ最小位相アポダイジング 2x アップサンプラー**、**Wannamaker (JAES 1992) 9次聴覚ノイズシェーピング**、**4800タップ最小位相 AutoEq FIR**、**WCD9335 隠し 0.48 Hz HPF 解放** を搭載しています。
- **日本語 UI & 便利機能**
  - 漆黒 × ゴールド基調の日本語ネイティブ UI（`M PLUS 1p` フォント）、歌詞同期表示＆歌詞タップシーク、SD カード USB ドライブ化（PC マウント）、SD ホットスワップ更新（再起動なしで約 15 秒デプロイ）。
  - 内蔵 Wi-Fi（BCM4359 + `wpa_supplicant` + 内蔵 DHCPv4）、Gboard 風かな 9 キー日本語キーボード、非公式 YouTube Music クライアント（QR OAuth2 ログイン・ホーム・検索・ライブストリーム再生・裏 RAM キャッシュ）。

---

## リポジトリ構成（2分割）

本プロジェクトはライセンスと用途を分けるため、以下の 2 リポジトリ構成としています：

1. **kexec 起動基盤（ブートローダー未解除 602SO 向け）**: [`xperia-xzs-locked-bl-kexec`](https://github.com/hinatamaxxx/xperia-xzs-locked-bl-kexec)（GPL-2.0）
   - 一時 root → `kexec_mod_arm64` → カスタムカーネル / LineageOS 起動基盤
2. **本リポジトリ (`kurogane-os`)**（MIT）
   - 専用 DAP OS のユーザースペース本体・DSP・UI・ビルドスクリプト

---

## ビルド＆起動の流れ（概要）

> **重要**：プロプライエタリな端末ファームウェア（`wlan.ko`, `fw_bcmdhd.bin`, `bcmdhd.cal`）および外部バイナリ（`ffmpeg`, `curl`, `wpa_supplicant`）はこのリポジトリには含めていません。ご自身の端末および公式配布元から取得してください。

### 1. クロスコンパイル環境の準備（WSL / Ubuntu 等）
```bash
sudo apt update
sudo apt install -y gcc-aarch64-linux-gnu cpio gzip curl xz-utils
```

### 2. ご自身の Xperia XZs (602SO) から Wi-Fi ファームウェアを抽出（任意・Wi-Fi を使う場合）
```bash
./scripts/extract-blobs.sh
```

### 3. ビルド（`build/ramdisk-kurogane-os.cpio.gz` と `sd-bin/kurogane-ui` を生成）
```bash
./scripts/build.sh
```

### 4. 外部ランタイムツールの取得（SD カード `/kurogane-bin/` 用）
```bash
./scripts/fetch-tools.sh
```
生成された `sd-bin/`（`kurogane-ui`, `curl`, `cacert.pem`＋別途用意した静的 ARM64 `ffmpeg`, `wpa_supplicant`）を microSD カードの `/kurogane-bin/` にコピーします。

### 5. kexec で起動（Windows PowerShell）
`xperia-xzs-locked-bl-kexec` 側で用意した kexec 成果物ディレクトリを指定して実行します：
```powershell
.\scripts\Boot-KuroganeOS.ps1 -KexecDir "path\to\kexec-artifacts"
```

### 6. 開発中の高速ホットスワップ（再起動不要・約 15 秒）
Kurogane OS が起動している状態で USB 接続したまま：
```powershell
.\scripts\Deploy-HotSwap.ps1 -DriveLetter F -VersionTag "v1.1"
```

### 7. PC なし永続化（自動起動 APK：`kurogane-boot-apk/`）
ブートローダー未解除のまま `/boot` や `/system` を一切書き換えずに、電源オン／再起動から **PC なしで自動 kexec 起動** できるランチャー APK のソースを `kurogane-boot-apk/` に同梱しています：
- **カスタマイズ柔軟性**：SD カードの `/kurogane-boot/`（または `/sdcard/kurogane-boot/`）に `ramdisk.cpio.gz` / `kernel.Image` / `matching.dtb` / `cmdline.txt` を置くだけで、APK を再インストールせずに次回起動から自動適用されます（未配置なら APK 内蔵ゴールデンイメージを使用）。
- **安全機構**：起動時カウントダウン中に 1 タップで純正 Android 8.0 へキャンセル可能＋120 秒以内の異常再起動を検知すると自動起動を一時停止するブートループ防止＋`DISABLE_AUTOBOOT` 脱出ファイル対応。

---

## AI エージェントに改造を任せたい方へ

このリポジトリは AI コーディングエージェントとの共同開発で作られました。
ハードウェア固有の注意点（WCD9335 の `CLSH_DSM_OUT` / `COMP1=0` / `tasha_hw_params` クロック同期、YouTube IPv4 `-4` 制約、15秒ホットスワップ手順など）を [`AGENTS.md`](AGENTS.md) にまとめてあるので、AI にまず `AGENTS.md` を読ませるとスムーズに改造・機能追加できます。

---

## 免責事項・ライセンス・商標について

- **自己責任**：本ソフトウェアは実験的な趣味プロジェクトであり、無保証（MIT License）で提供されます。導入・利用による端末の不具合やデータ損失について作者は一切の責任を負いません（なお設計上は RAM 上の kexec 起動であり、本体 eMMC/UFS や TA 領域への書き込みは行いません）。
- **非公式・非提携**：Sony、Xperia、Walkman、Qualcomm、Broadcom、Shure、Apple、EarPods、YouTube、YouTube Music 等の名称は各権利者の商標または登録商標です。本プロジェクトはこれらの企業・サービスとは一切関係のない独立した非公式プロジェクトです。
- **サードパーティライセンス**：同梱しているオープンソースライブラリおよびフォント（`M PLUS 1p` OFL-1.1 等）の著作権表記は [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md) を参照してください。
- **YouTube 連携機能**：非公式のクライアント実装であり、外部サービス側の仕様変更により予告なく動作しなくなる場合があります。個人の認証情報（OAuth トークン・Cookie 等）は端末の SD カード上にのみ保存され、外部サーバーへ送信されません。
