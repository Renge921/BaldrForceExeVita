# BALDR FORCE EXE (PS2) Static Recompilation for PS Vita & Linux

PS2版『BALDR FORCE EXE』(`SLPM_659.04`) の MIPS R5900 バイナリを C++17 へ静的リコンパイルし、HLE ランタイムによって **Linux ホスト（x86_64 / OpenGL）** および **PS Vita ネイティブ（ARMv7 / GXM）** で動作させるプロジェクトです。

> [!IMPORTANT]
> 本リポジトリにはゲームデータ（`assets/`）および変換済み C++ コード（`generated/`）は含まれていません。ご自身で所有する PS2 版『BALDR FORCE EXE』ディスクからファイルを抽出してご利用ください。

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
- **入力 (`IInput`)・ADV タッチ操作 & セーブ (`libmc`)**:
  - Linux: SDL2 キーボード / ゲームパッド / マウス（ADV タッチ操作エミュレーション対応）、セーブ先は `saves/`、設定ファイルは `saves/config.ini`
  - PS Vita: `sceCtrlPeekBufferPositive2` + 前面タッチ（ADV パート専用ジェスチャー対応、背面タッチは無効）、セーブ先は `ux0:/data/baldrforce/saves/`、設定ファイルは `ux0:/data/baldrforce/config.ini`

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

## PS Vita 実機インストール手順

### 1. 必要なカーネルプラグイン

`ur0:tai/config.txt` の `*KERNEL` セクションに以下のプラグインを導入してください（拡張メモリおよび高メモリマッピングの確保に必要です）。

```ini
*KERNEL
ur0:tai/kubridge.skprx
ur0:tai/CapUnlocker.skprx
```

プラグイン導入後、PS Vita を再起動してください。

### 2. VPK のインストール

`build/vita/baldrforce-vita.vpk` を PS Vita へ転送し、VitaShell からインストールします。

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

## 表示モード・オーバーレイ設定メニュー

### オーバーレイ設定メニュー (`L + R + SELECT`)

ゲーム中いつでも **`L + R + SELECT` を同時押し** すると、軽量なオーバーレイ設定メニューを開閉できます（`×` または `START` でも閉じられます）。設定変更は自動的に `config.ini` へ保存されます。

- **操作**: 方向キー上下で項目選択、左右または `○` で切替

| メニュー項目 | 内容 |
| --- | --- |
| `ADV DISPLAY MODE` | ADV パートの表示切替（`4:3 FIT`：壁紙付き 4:3 フィット / `16:9 WIDE`：背景・立ち絵のみ 16:9 拡大＋メッセージウィンドウ位置固定） |
| `ADV TOUCH CONTROLS` | ADV パートの前面タッチ操作の有効 / 無効（`ON` / `OFF`） |
| `4:3 WALLPAPER` | 4:3 表示時の左右壁紙の表示 / 非表示（`ON` / `OFF`） |
| `CLOSE MENU` | 設定メニューを閉じる |

### 表示モードのショートカットと仕様

- **ADV 表示モードの即時切替**: ADV パート中に **2 本指同時タップ** または **`SELECT` 長押し（約 0.5 秒）** で `4:3 FIT ⇔ 16:9 WIDE` を即座に切り替えられます（切替時に画面上部へ通知が表示されます）。
- **ADV 16:9 表示時の上下スクロール**: `16:9 WIDE` 設定時、**通常テキスト表示中のみ方向キー上下で背景・立ち絵を上下スクロール**できます。選択肢・メニュー・バックログ表示中は方向キーがゲーム側へ渡されます。
- **メニュー・セーブロード・バックログ画面**: `ADV DISPLAY MODE` が `16:9 WIDE` の場合でも、レイアウト崩れを防ぐため常に従来の 4:3 フィット表示を維持します。
- **バトルパート**: ADV の表示設定に関係なく、常に従来の大きさ・アスペクト比のまま横方向の視野を拡張した 16:9 全画面で表示されます。

---

## PS Vita 操作方法

### 基本操作（コントローラ）

| PS Vita 入力 | PS2 DualShock 2 対応 |
| --- | --- |
| 方向キー / 左スティック | 十字キー / 左アナログスティック（ADV 16:9 通常表示中は上下で背景スクロール） |
| 右スティック | 右アナログスティック |
| `○` / `×` / `△` / `□` | `○` / `×` / `△` / `□` |
| `L` / `R` | `L1` / `R1` |
| PS TV コントローラ `L2` / `R2` | `L2` / `R2`（※PS Vita 本体の背面タッチは無効） |
| `START` / `SELECT` | `START` / `SELECT` |
| `L + R + SELECT` | オーバーレイ設定メニューの開閉 |
| `SELECT` 長押し（約 0.5 秒・ADV 中） | ADV 表示モード切替（`4:3 ⇔ 16:9`） |

### ADV パート タッチ操作（前面タッチ）

オーバーレイメニューの `ADV TOUCH CONTROLS` が `ON` のときに利用できます（Linux ホストのウィンドウ実行時は、マウス左クリック／ドラッグ＝1 本指、左右同時クリック＝2 本指としてテスト可能です）。

| 状態 | タッチ操作 | 動作 |
| --- | --- | --- |
| 通常 ADV 表示中 | **画面タップ** | テキスト送り（`○`） |
| 通常 ADV 表示中 | **上スワイプ** | バックログ表示（メニューの「バックログ」と同等） |
| 通常 ADV 表示中 | **右スワイプ** | オートモード切替（`△`） |
| 通常 ADV 表示中 | **左スワイプ** | スキップモード切替（`R1` 保持トグル、画面タップまたは通常 ADV 離脱で自動解除） |
| 通常 ADV 表示中 | **下スワイプ** | メッセージウィンドウ非表示 |
| ADV 中全般 | **2 本指同時タップ** | ADV 表示モード切替（`4:3 ⇔ 16:9`） |
| ウィンドウ非表示中 | **画面タップ** | メッセージウィンドウ非表示を解除 |
| バックログ表示中 | **画面タップ** | バックログを閉じる（`×`） |

---

## ドキュメント

- [解析レポート](docs/analysis_report.md)
- [キャラクターボイス形式解析](docs/voice_format.md)
- [開発進捗・HLE 実装一覧](docs/progress.md)

---

## ライセンス (License)

本プロジェクトのソースコードは [GNU General Public License v3.0 (GPL-3.0)](LICENSE) の下で公開されています。

## 謝辞・参考プロジェクト (Acknowledgements)

- **mh3-wii**: PS Vita 向け Clang/LLD ビルド基盤、リンカスクリプト、GXM シェーダコンパイル構成およびパフォーマンス最適化手法の参考元
- **VitaSDK / kubridge / CapUnlocker**: PS Vita ネイティブ開発環境および拡張メモリ・高メモリマッピング基盤

## 免責事項 (Disclaimer)

- 本プロジェクトは非公式のファンメイド技術検証・移植プロジェクトであり、原作および関連製品の権利者・開発元・販売元とは一切関係ありません。
- 記載されている会社名・製品名・ゲームタイトル等は各社の商標または登録商標です。
- 本リポジトリにはゲームデータ、実行バイナリ、および変換済み C++ コードは一切含まれていません。実行にはご自身で正規に所有している PS2 版『BALDR FORCE EXE』ディスクが必要です。
