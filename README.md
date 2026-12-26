<p align="center">
  <img src="runtime/vita/sce_sys/livearea/contents/bg0.png" alt="BALDR FORCE EXE Vita" width="820">
</p>

# BALDR FORCE EXE Vita

PS2版『BALDR FORCE EXE』(`SLPM_659.04`) の MIPS R5900 バイナリを C++17 へ静的リコンパイルし、HLE ランタイムによって **PS Vita ネイティブ（ARMv7 / GXM）** および **Linux ホスト（x86_64 / OpenGL）** で動作させるプロジェクトです。

> [!IMPORTANT]
> 本リポジトリにはゲームデータは含まれていません。ご自身で所有する PS2 版『BALDR FORCE EXE』ディスクからISOファイルを抽出してご利用ください。

---

## 主な特徴

- **静的リコンパイル**: MIPS R5900 `.text`（8,067 関数・命令カバレッジ 100.00%）を C++ へ事前変換。エミュレータや JIT は使用しません。
- **グラフィックス (`IRenderer`) & 960×544 ネイティブ表示**:
  - VIF1 / VU1 マイクロコード（`.vutext` 全 524 命令）実行器 + GS 仮想 VRAM（4 MiB）・CSM1 CLUT デコード・Render-to-CLUT 対応。
  - **ADV パート表示切替**: 4:3 フィット表示（左右ピラーボックス壁紙付き）と、背景・立ち絵のみを 16:9 拡大（メッセージウィンドウ位置固定・十字キー上下で背景スクロール）するモードを切替可能。メニュー・セーブロード・バックログ画面は常に従来の 4:3 表示を維持します。
  - **バトルパート真のワイドスクリーン化**: ADV の表示設定に関係なく、従来の大きさ・アスペクト比のまま横方向の視野を 848×448 相当へ拡張して 960×544 全画面に表示します。
  - Linux: SDL2 + OpenGL 3.3（ヘッドレス時は `SoftwareRenderer`）
  - PS Vita: `sceGxm` バックエンド（`psp2cgc.exe` による `.cg` → `.gxp` 事前コンパイル対応、未配置時は GXM CDRAM フレームバッファ出力フォールバック）
- **3系統サウンド HLE (`AudioMixer`)**:
  - BGM / ボイスSE: CRI AFS / ADX (v3/v4) ソフトウェアデコーダ
  - 効果音: PS2 SPU2 VAG ADPCM デコーダ（`SE.MSH` + `SE.MSB`）
  - キャラボイス: `VOICE.MRG` / `VOICE2.MRG`（`LV7\0` / `LV,\0` + `MZX0` 圧縮 ADX）
  - 出力: Linux は SDL2 Audio、PS Vita は `sceAudioOut` 専用スレッド（44.1 kHz ステレオ）
- **入力 (`IInput`)・ADV 拡張操作 & セーブ (`libmc`)**:
  - ADV パートにて前面タッチジェスチャーに加え、**`×` ボタン巻き戻し（1 セリフ戻る）・`L` ボタンバックログ開閉・`□` ボタンバックログジャンプ（確認ダイアログ付き、最大 100 件保持）**に対応。
  - Linux: SDL2 キーボード / ゲームパッド / マウス（ADV タッチ操作エミュレーション対応）、セーブ先は `saves/`、設定ファイルは `saves/config.ini`
  - PS Vita: `sceCtrlPeekBufferPositive2` + 前面タッチ（ADV パート専用ジェスチャー対応、背面タッチは無効）、セーブ先は `ux0:/data/baldrforce/saves/`、設定ファイルは `ux0:/data/baldrforce/config.ini`

---

## PS Vita 実機インストール手順

### 1. 必要なカーネルプラグインの導入

以下のプラグインを導入し、`ur0:tai/config.txt`（または `ux0:tai/config.txt`）の `*KERNEL` セクションに追記して PS Vita を再起動してください。

- [kubridge](https://github.com/bythos14/kubridge/releases)（0.3.1 以降）
- [CapUnlocker](https://github.com/GrapheneCt/CapUnlocker/releases)

```ini
*KERNEL
ur0:tai/kubridge.skprx
ur0:tai/CapUnlocker.skprx
```

プラグイン導入後、PS Vita を再起動してください。

### 2. VPK のインストール

`baldrforce-vita.vpk` を PS Vita へ転送し、VitaShell からインストールします。

### 3. ディスクイメージの配置 (`ux0:/data/baldrforce/`)

所有する PS2 版『BALDR FORCE EXE』(`SLPM_659.04`) の **ISO イメージ（`.iso`、ファイル名は任意）をそのまま `ux0:/data/baldrforce/` に 1 ファイル配置**してください。

- アプリ起動時に ISO 9660 のディレクトリ構造を直接マウントするため、**事前の展開作業や初回展開待ち時間は不要**です（セーブデータは `ux0:/data/baldrforce/saves/`、設定ファイルは `ux0:/data/baldrforce/config.ini` に自動生成されます）。
- 従来の展開済みファイル構成（`SLPM_659.04`, `ALLPAC.MRG`, `BGM.AFS`, `VSE.AFS`, `SE.MSH`, `SE.MSB`, `VOICE*.MRG` 等を直接配置）にも対応しており、展開済みファイルがある場合はそちらが優先されます。

### 4. （任意）カスタム壁紙の配置

4:3 フィット表示時の左右ピラーボックスに表示する壁紙を差し替えることができます。

- **PS Vita**: `ux0:/data/baldrforce/wallpaper.png`
- **Linux**: `assets/wallpaper.png`
- 推奨解像度は `960×544` の PNG 画像（RGB / RGBA）です。未配置時は内蔵のサイバー風デフォルト壁紙が表示されます。

---

## ビルド手順

### 1. ゲームデータの配置と静的リコンパイル

所有する PS2 版『BALDR FORCE EXE』の **ISO イメージ（`.iso`）** を `assets/` に配置し、リコンパイラを実行します（展開済みの `assets/disc/` フォルダ構成にも対応しています）。

```bash
# assets/baldrforce.iso（ファイル名は任意）または assets/disc/SLPM_659.04 を自動検出
./scripts/translate.sh
```

`generated/` 配下に 32 個の C++ 翻訳ユニットと関数ディスパッチテーブルが出力されます。

### 2. Linux ホスト向けビルド & 実行

```bash
./scripts/build-linux.sh
./build/linux-x86_64/cpu_tests
./build/linux-x86_64/baldr_force_exe --run --window
```

### 3. PS Vita 向け VPK ビルド

前提ツール:
- **VitaSDK** (`/usr/local/vitasdk`, `kubridge` インストール済み)
- **Clang 21 / LLD 21** (`clang-21`, `clang++-21`, `ld.lld-21`, `llvm-ar-21`, `llvm-ranlib-21`)
- *(任意・ハードウェア GXM シェーダ有効化時)* Sony `psp2cgc.exe` と Docker (`docker build -f docker/psp2cgc-wine.Dockerfile -t psp2cgc-wine:latest .`) または Wine

```bash
# psp2cgc.exe を使用する場合:
export PSP2CGC=/path/to/psp2cgc.exe

# VPK ビルド (Clang-21 + LLD-21 + ThinLTO)
./scripts/build-vita.sh
```

成功すると `build/vita/baldrforce-vita.vpk`（Title ID: `BFEV00001`）が生成されます。

---

## 操作説明・取扱説明書

PS Vita / Linux でのゲーム本体操作（タイトル・ADV・バトル）・ADV 拡張機能（`×` 巻き戻し / `L` バックログ開閉 / `□` バックログジャンプ / 前面タッチ操作）・オーバーレイ設定メニュー（`L + R + SELECT`）・表示モード切替の詳細は、以下の取扱説明書を参照してください。

- **[取扱説明書・操作一覧 (docs/manual.md)](docs/manual.md)**

---

## ドキュメント

- [取扱説明書・操作一覧](docs/manual.md)
- [解析レポート](docs/analysis_report.md)
- [キャラクターボイス形式解析](docs/voice_format.md)
- [開発進捗・HLE 実装一覧](docs/progress.md)

---

## ライセンス (License)

本プロジェクトのソースコードは [GNU General Public License v3.0 (GPL-3.0)](LICENSE) の下で公開されています。

## 謝辞・参考プロジェクト (Acknowledgements)

- **[Grarak/mh3-wii](https://github.com/Grarak/mh3-wii)**: PS Vita 向け Clang/LLD ビルド基盤、リンカスクリプト、GXM シェーダコンパイル構成およびパフォーマンス最適化手法の参考元
- **VitaSDK / kubridge / CapUnlocker**: PS Vita ネイティブ開発環境および拡張メモリ・高メモリマッピング基盤

## 免責事項 (Disclaimer)

- 本プロジェクトは非公式のファンメイド技術検証・移植プロジェクトであり、原作および関連製品の権利者・開発元・販売元とは一切関係ありません。
- 記載されている会社名・製品名・ゲームタイトル等は各社の商標または登録商標です。
