# 開発進捗記録 (`docs/progress.md`)

## 完了済みフェーズ

### Phase 1: PS2版『BALDR FORCE EXE』バイナリ・アセット解析 (完了)
- 詳細レポート: [analysis_report.md](analysis_report.md)
- 対象バイナリ: `SLPM_659.04` (ELF32 MIPS R5900, エントリーポイント `0x00100134`, `main` = `0x00100590`)
- 確認事項:
  - `assets/disc/` 全ファイル構成（`ALLPAC` / `VOICE` / `VOICE2` / `BGM.AFS` / `VSE.AFS` / `SE.MSH+MSB` / `*.PSS` / `MODULES/**/*.IRX`）を特定。
  - `.text` (348,456 命令) の命令セット分布を計測：MMI 659 命令 (0.19%)、VU0/COP2 538 命令 (0.15%)、`.vutext` 4,224 B (VU1 マイクロコード 3 ブロック、参照 1 箇所のみ)。
  - 自己書き換えコードおよび EE コードオーバーレイが存在しないことを確認。

### Phase 2: プロジェクト骨格と MIPS R5900 静的リコンパイラの最小構築 (完了)
- ビルド基盤: `CMakeLists.txt`, `scripts/translate.sh`, `scripts/build-linux.sh`, `.gitignore` (`assets/`, `generated/` を除外)
- ランタイム基盤 (`runtime/`):
  - `CpuContext` (128-bit GPR × 32, HI/LO/HI1/LO1, SA, COP0, FPU/COP1, VU0/COP2)
  - `EeMemory` (32 MB Main RAM + 16 KB Scratchpad + KSEG0/KSEG1 ミラー + 非アライン読書き + ELF ローダ + MMIO ハンドラ)
  - `recomp_runtime` (関数ディスパッチテーブル、高速 HLE フック、`UNIMPLEMENTED_OP` トラップ、VU0 マクロ実行器)
- 静的リコンパイラ (`tools/recompiler/`):
  - 相対分岐スパンによる関数境界マージ、テールコール・vtable リーフ関数検出、`.rodata` ジャンプテーブル (`switch`) 解決、隣接関数フォールスルー対応。
  - `SLPM_659.04` から **7,170 関数**を検出し `symbols.txt` および `generated/` (30 翻訳ユニット) を生成。
  - 命令カバレッジ: **348,412 実装 / 44 スタブ (99.99%)**。

### Phase 3: HLE ランタイム実装と Linux 上でのヘッドレス起動 (完了)
- 高速フラット配列 HLE フック機構 (`register_hle_hook` / `try_invoke_hle`) を `recomp_runtime` に実装。
- `runtime/src/hle_syscalls.cpp` に EE Kernel Syscall 群 (`SetupThread`, `SetupHeap`, `EndOfHeap`, `CreateSema`/`WaitSema`/`SignalSema`/`PollSema`, `CreateThread`/`GetThreadId`/`ReferThreadStatus`, `AddIntcHandler`/`AddDmacHandler`, `FlushCache`, `Sif*` 等) を実装。
- `runtime/src/hle_ps2sdk.cpp` に `printf`/`scePrintf`, `_init` (`.ctors` 実行), `libcdvd`, `sceOpen`/`sceRead`/`sceLseek`/`sceClose`, CRI `ADXF_*` (実ファイルマッピング), `libpad`, `libmc`, `libmpeg`, `libsdr`, `sceSifBindRpc`, `sceGsSyncV` / `ADXM_WaitVsync` を実装。
- **検証結果 (Linux x86_64 ヘッドレス起動)**:
  - `_start` (`0x00100134`) → `.ctors` 3 件 → `main` (`0x00100590`) → H3D エンジン初期化 → CD/DVD Ready → `CStream` 初期化 → `RR_UserInit` → 初期アーカイブ 16 ファイル (`JYOCHU/MEMDAT.BIN`, `SE.MSH`, `SE.MSB`, `BGM.AFS`, `VSE.AFS`, `ALLPAC.NAM`, `ALLPAC.HED`, `VOICE.NAM`, `VOICE.HED`, `VOICE2.NAM`, `VOICE2.HED`, `GOTF.MRG`, `PARTS.HED`, `PARTS.MRG`, `SE_NAM.MRG`, `ALLPAC.MRG`) の読み込みを完了し、メインループの VSync 待機にクラッシュなしで到達。

### Phase 4: VU1/VIF1・GS パケットパーサーと Linux 描画バックエンドの実装 (完了)
- **静的リコンパイラ強化 (`tools/recompiler/`)**:
  - `func_finder.py` に無条件分岐 `b` 直後の 2 命令リーフ関数 (`jr $ra; <delay>`) 検出を追加（検出関数数: **7,565 関数** / 32 翻訳ユニット）。
  - `r5900_emitter.py` に残りの MMI 命令 (`PADDW`/`PSUBW`/`PCGT*`/`PCEQ*`/`PMAXH`/`PMINH`/`PMULTH`/`PMFHL.LW`/`PSLLW`/`PSRLW`/`PSRAW`) を追加し、命令カバレッジ **100.00% (348,452 / 348,456 命令)** を達成。
- **VU1 / VIF1 / DMAC 実装 (`runtime/vu/vif1_vu1.cpp`, `runtime/src/memory.cpp`)**:
  - `EeMemory::translate()` に Uncached Accelerated RAM (`0x30000000..0x31FFFFFF`) マッピングを追加。
  - DMA Ch.1 (VIF1), Ch.2 (GIF), Ch.8 (`fromSPR`), Ch.9 (`toSPR`) の Normal / Chain 転送エンジンを実装（CNT+REF 跨ぎを壊さない連続ストリーム結合対応）。
  - `.vutext` (`0x002544a0`, 4,224 B, 3 チャンク計 524 命令) で使用される全 VU1 Upper/Lower/EFU 命令 (`MINIi`, `ILW`/`ISW`, `ILWR`/`ISWR`, `ERCPR`/`WAITP`/`MFP`, `XTOP`/`XITOP`/`XGKICK` 等) を実装。
- **GS パケットパーサー & 4MB 仮想 VRAM (`runtime/gs/gs_state.cpp`)**:
  - `GIF PACKED` / `REGLIST` / `IMAGE`（複数 `VIF_DIRECT`・DMA キック跨ぎのステートフル転送対応）を実装。
  - 4MB 仮想 VRAM（64×32 ピクセルページレイアウト）、`BITBLTBUF`/`TRXPOS`/`TRXREG`/`TRXDIR`/`HWREG`、H3D 固有の **Render-to-CLUT (`PRIM=POINT` → VRAM 書き込み)**、CSM1 CLUT デコード (`PSMT8H`/`PSMT8`/`PSMT4`/`PSMCT32` 等) および RGBA8 テクスチャキャッシュを実装。
- **抽象レンダラ (`IRenderer`) & Linux バックエンド (`runtime/include/renderer.h`, `runtime/renderer/`)**:
  - 次フェーズで PS Vita GXM バックエンド (`GxmRenderer`) を差し込める `IRenderer` インターフェースを定義。
  - SDL2 + OpenGL 3.3 Core (`gl_renderer.cpp`)、ヘッドレス検証用 CPU ソフトウェアレンダラ (`sw_renderer.cpp`)、および zlib PNG ライタ (`png_writer.cpp`) を実装。
  - CLI オプション `--renderer auto|gl|sw`, `--window`, `--dump-png <dir>`, `--dump-every <N>` を追加。
- **視覚検証結果 (850 フレーム PNG キャプチャ)**:
  - メモリーカード警告 (`frame_0100.png`) → CRI ADX ロゴ (`frame_0200.png`) → Alchemist ロゴ (`frame_0350.png`) → 戯画 (GIGA) ロゴ (`frame_0500.png`) → OP ムービー (`game_play_movie` `0x001039f8`) スキップ → **『BALDR FORCE EXE』タイトル画面 (`frame_0650.png`, `frame_0700.png`, PRESS START BUTTON 点滅含む)** の正常描画を PNG キャプチャで視覚確認済み。
  - 850 フレーム統計: `DMA VIF1/GIF = 849 / 829 kicks`, `VU1 MSCAL/XGKICK = 194,031 / 321,889`, `GS Draws / Tris / Tex = 141,529 / 149,806 / 62,909`。

### Phase 5A: 入力・セーブ・3系統サウンドの HLE 実装（Linux でのプレイアブル化） (完了)
- **抽象入力 (`IInput`) & `libpad` HLE (`runtime/include/input.h`, `runtime/input/sdl_input.cpp`)**:
  - SDL2 キーボード (`WASD`/矢印, `Z/Enter`=○, `X/BS`=×, `C/J`=□, `V/K`=△, `Q/E`=L1/R1, `1/3`=L2/R2, `Space`=Start, `Tab`=Select) および SDL2 GameController を PS2 DualShock 2 のアクティブロー 16-bit ボタンマスク＆アナログスティックへマッピング。
  - 次フェーズで PS Vita `sceCtrl` へ差し替え可能な `IInput` 抽象インターフェースを導入（ヘッドレス自動検証用 `--auto-input` も追加）。
- **仮想メモリーカード `libmc` (`runtime/include/mc_hle.h`, `runtime/src/hle_mc.cpp`)**:
  - 全 `libmc` RPC 関数アドレス（`sceMcInit` `0x001fdea8`, `sceMcOpen` `0x001fe290`, `sceMcMkdir` `0x001fe3b8`, `sceMcClose` `0x001fe3f0`, `sceMcRead` `0x001fe628`, `sceMcWrite` `0x001fe740`, `sceMcSync` `0x001fe8b8`, `sceMcGetInfo` `0x001fe9d8`, `sceMcGetDir` `0x001febc8`, `sceMcFormat` `0x001feee8`, `sceMcDelete` `0x001fefb8`）を特定し、`saves/` 配下への実ファイル I/O として実装。
  - 起動時のメモリーカード未挿入警告を解消し、`cpu_tests` の `libmc_save_load_roundtrip` で作成・書込・列挙・読込の往復一致を確認済み。
- **3系統サウンド & 44.1 kHz ミキサ (`runtime/include/audio_mixer.h`, `runtime/audio/audio_mixer.cpp`)**:
  - SDL2 Audio 出力およびヘッドレス検証用 WAV キャプチャ (`--dump-wav`) を備えた 44.1 kHz ステレオ 16-bit ソフトウェアミキサを実装。
  - **系統 1 (BGM / VSE)**: CRI AFS パーティションローダ (`BGM.AFS` 53曲, `VSE.AFS` 1,421曲) + CRI ADX v3/v4 ソフトウェアデコーダ（2次 IIR 予測 + 線形補間リサンプリング + ループ対応）を実装し、`ADXT_StartAfs`/`StartFname`/`Stop`/`GetStat`/`SetOutVol`/`SetOutPan`/`Pause` をフック。
  - **系統 2 (SE)**: `SE.MSH` (180 音) + `SE.MSB` (1,791,328 B) ローダ + PS2 SPU2 VAG ADPCM デコーダ（16B/28サンプル）を実装し、`CStream::PlaySe` (`0x00119690`) をフック。
  - **系統 3 (キャラボイス)**: `VOICE.MRG`/`VOICE2.MRG` が **Lip-Sync (`LV7\0`/`LV,\0`) + `MZX0` 圧縮 CRI ADX** であることを特定し、[voice_format.md](voice_format.md) にまとめた上で、EE 側解凍後の `ADXT_StartMem` (`0x00211840`) をフックして再生経路を接続。
- **結合検証結果**:
  - `--auto-input --max-vsync 1600 --dump-wav logs/gameplay.wav`: タイトル画面 → `Start` → `NEW GAME` → プロローグ〜ADV パート本編（サイバー都市「ワイヤード」背景・メッセージウィンドウ・顔アイコン）への遷移と、`VSE.AFS` (`fid=694`) の実デコード再生（497,958 非ゼロ PCM サンプル、4.5 MB WAV 出力）を確認。
  - `./scripts/build-linux.sh`: `cpu_tests` 全 7 スイート（`audio_adx_and_vag_decoders`, `libmc_save_load_roundtrip` 含む）PASS。

---

## 解析済み PS2 システムコール・ライブラリ関数一覧

| アドレス | 関数名 / 役割 | 所属モジュール | HLE 実装状況 |
| :---: | :--- | :--- | :---: |
| `0x00100134` | `_start` (`crt0`) | CRT0 | リコンパイル実行済み |
| `0x00100590` | `main` | Game | リコンパイル実行済み |
| `0x001039f8` | `game_play_movie` (OP 等ムービー再生) | Game | 実装済み (スキップスタブ) |
| `0x001e6010` | IOP/IRX ロード (`ioprp280.img`) | H3D | 実装済み (スタブ) |
| `0x001f0bc8` | `.vutext` VU1 マイクロコード転送 | H3D | 実 DMA/VIF1 実行済み |
| `0x001f7d90` | `sceGsPutDrawEnv` | `libgraph` | 実 DMA/GIF 実行済み |
| `0x001f7e78` | `sceGsSyncV` | `libgraph` | 実装済み (VSync カウント) |
| `0x001f7f10` | `sceGsSyncPath` | `libgraph` | 実装済み (スタブ) |
| `0x001f8368` | `sceGsExecStoreImage` | `libgraph` | 実装済み (スタブ) |
| `0x001f8a98` / `0x001f8b08` | `sceDmaSync` | `libdma` | 実装済み (スタブ) |
| `0x001fb030` / `0x001fb348` | `sceCdSearchFile` | `libcdvd` | 実装済み (実ファイル LSN 解決) |
| `0x001fb8a0` | `sceCdInit` | `libcdvd` | 実装済み |
| `0x001fbb80` / `0x001fbd78` | `sceCdDiskReady` | `libcdvd` | 実装済み |
| `0x001fc380` | `sceCdMmode` | `libcdvd` | 実装済み |
| `0x001fc450` | `sceCdReadClock` | `libcdvd` | 実装済み |
| `0x001fc548`–`0x001fc87c` | `sceCdStInit`/`Start`/`Stop`/`Read`/`Pause`/`Resume`/`Stat` | `libcdvd` | 実装済み (実ファイル読込) |
| `0x001fca28`–`0x001fdb88` | `scePadInit`/`PortOpen`/`Read`/`GetState` 等 | `libpad` | 実装済み (未入力 DualShock2) |
| `0x001fdea8`–`0x001ff4c8` | `sceMcInit`/`Sync`/`GetInfo` 等 | `libmc` | 実装済み (カード未挿入スタブ) |
| `0x00200c10` | `sceMpegGetPicture` | `libmpeg` | 実装済み (スキップスタブ) |
| `0x00207ca8` / `0x00207d58` | `sceSdRemoteInit` / `sceSdRemote` | `libsdr` | 実装済み (スタブ) |
| `0x00208df8` / `0x00209250` | `ADXF_LoadPartitionNw` / `ADXF_GetPtStat` | CRI ADX | 実装済み (AFS パーティション) |
| `0x00209750`–`0x0020a458` | `ADXF_Open`/`Close`/`Seek`/`Tell`/`ReadNw`/`GetFsizeSct`/`GetStat` | CRI ADX | 実装済み (実ファイル I/O) |
| `0x0020c240` | `ADXM_WaitVsync` | CRI ADX | 実装済み (VSync カウント) |
| `0x0020f0b4` / `0x0020f580` / `0x00213028` | `ADXT_Init` / `ADXT_Create` / `ADXT_ExecServer` | CRI ADX | 実装済み (スタブ) |
| `0x0023b998` / `0x0024fa50` | `printf` / `scePrintf` | `libc` | 実装済み (ゲストログ出力) |
| `0x00243100`–`0x002439a0` | EE Kernel Syscall スタブ群 (`0x02`–`0x7A`) | `libkernl` | 実装済み (`hle_syscalls.cpp`) |
| `0x002455e8` / `0x00245d48` / `0x002464e0` | `sceSifInitCmd` / `sceSifInitRpc` / `sceSifBindRpc` | `libkernl` | 実装済み |
| `0x00247738`–`0x00247d78` | `sceOpen` / `sceClose` / `sceLseek` / `sceRead` | `libkernl` | 実装済み (実ファイル I/O) |
| `0x0024b7a0`–`0x0024bad8` | `sceSifResetIop` / `sceSifSyncIop` / `DIntr` / `EIntr` | `libkernl` | 実装済み |
| `0x0024bd28` | `_InitSys` | `libkernl` | 実装済み (no-op) |
| `0x00254458` / `0x0025447c` | `_init` (`.ctors` 実行) / `_fini` | CRT0 | 実装済み |


---

## Phase 5B: PS Vita 向け移植と VPK ビルド (完了)

- **GXM シェーダ & レンダラ (`IRenderer`)**:
  - `runtime/renderer/shaders/{gs_v.cg, gs_f.cg, clear_v.cg, clear_f.cg}` を作成（PS2 GS 640×448 → 960×544 投影・2x MODULATE・アルファテスト対応）。
  - `docker/psp2cgc-wine.Dockerfile` および `scripts/compile-vita-shaders.sh` を整備し、`PSP2CGC` 設定時は Docker/Wine 経由で `.cg` → `.gxp` → `runtime/vita/generated_shaders.h` を生成、`psp2cgc.exe` 未配置時も安全にビルドできるフォールバック構成を実装。
  - `runtime/vita/gxm_renderer.cpp` (`GxmRenderer : public IRenderer`) を実装（`sceGxmInitialize`, ダブルバッファ 960×544 CDRAM レンダーターゲット, 深度バッファ, `sceDisplaySetFrameBuf` VSync 表示, テクスチャキャッシュ）。
- **Vita プラットフォーム・入力・音声・メモリ拡張**:
  - `runtime/vita/vita_platform.cpp`: `_newlib_heap_size_user = 96 MiB`、最大クロック設定 (ARM 444 / Bus 222 / GPU 222 / Xbar 166 MHz)、`ux0:/data/baldrforce/`・`saves/` 初期化、`EeMemory` の 32 MiB PS2 Main RAM を専用 `SceKernelAllocMemBlock`（フォールバック `kuKernelAllocMemBlock`）で確保。
  - `runtime/vita/vita_input.cpp`: `VitaInput : public IInput`（`sceCtrlPeekBufferPositive2` + 背面タッチ上部 L2/R2 マッピング）。
  - `runtime/audio/audio_mixer.cpp`: `#if defined(__vita__)` 時に `sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, 1024, 44100, STEREO)` の専用出力スレッドを起動。
- **Vita ビルド基盤 & VPK パッケージング**:
  - `cmake/toolchains/vita-clang.cmake`（`clang-21` / `ld.lld-21` + ThinLTO + VitaSDK sysroot）、`runtime/vita/ldscript.ld`、`scripts/build-vita.sh`、LiveArea 資産 (`runtime/vita/sce_sys/`) を整備。
  - `VITA_MAKE_FSELF_FLAGS="-a 0x2800000000000001"`（UNSAFE / NOASLR）、`VITA_MKSFOEX_FLAGS="-d ATTRIBUTE2=12"`（拡張メモリモード）、Title ID `BFEV00001`。
  - `./scripts/build-vita.sh` により `psp2cgc.exe`（SDK 3.5.0）で全 4 シェーダ（`gs_v.gxp` 396B, `gs_f.gxp` 1.2KB, `clear_v.gxp` 248B, `clear_f.gxp` 236B）をコンパイルし、`BFE_HAS_COMPILED_GXM_SHADERS=1` の完全ハードウェア GXM パイプライン版 `build/vita/baldrforce-vita.vpk` (4.6 MiB, `eboot.bin` 4,843,512 bytes + `param.sfo` + LiveArea 資産) の生成を確認。
  - `README.md` に実機インストール手順・必要プラグイン・配置ディスクファイル一覧を記載。Linux ホストビルドおよび `cpu_tests` (7 / 7 PASS) の回帰確認済み。
- **ISO 9660 直接マウント (`DiscFs`) 対応**:
  - `runtime/include/disc_fs.h`, `runtime/src/disc_fs.cpp`: ISO 9660 パーサー兼仮想ファイルシステムを実装。`.iso` ファイルをそのまま配置するだけで、展開不要・待ち時間ゼロで `SLPM_659.04` / `ALLPAC.MRG` / `BGM.AFS` / `VSE.AFS` / `SE.MSH` / `SE.MSB` / `VOICE*.MRG` 等を直接読み込み可能（展開済みフォルダ構成とも共存）。
  - `EeMemory::load_elf_memory`, `AudioMixer` (`base_offset` 対応), `hle_ps2sdk.cpp`, `main.cpp`, `scripts/translate.sh` を `DiscFs` / ISO 直接入力に対応。
  - `tests/cpu_tests.cpp` に `disc_fs_iso9660` 単体テストを追加し、全 8 テスト PASS・Linux 起動回帰・Vita VPK 再ビルド（`build/vita/baldrforce-vita.vpk`, 4.7 MiB）を確認。
- **Vita 実機クラッシュ解析・修正**:
  - コアダンプ (`psp2core-1795699903-0x0004a12b31-eboot.bin.psp2dmp.tmp`) を解析し、`strlen` (`0x8108642a`) ← `_vfprintf_r` (`0x81087c57`) にて `r0=0x27` (39) を `%s` として参照してクラッシュしていたことを特定。
  - VitaSDK newlib (`newlib.h`) では `_WANT_IO_C99_FORMATS` が未定義のため `%zu` が未対応であり、`disc_fs.cpp` の `"[DISC] Total indexed files under %s: %zu (iso=%s)\n"` で引数が 1 つズレたことが直接原因。
  - `runtime/` 内の全 `%zu`（`disc_fs.cpp`, `main.cpp`, `hle_ps2sdk.cpp`, `audio_mixer.cpp` 計 7 箇所）を `%lu` + `static_cast<unsigned long>` へ置換。
  - 類似見直しとして、`gxm_renderer.cpp` のリニアテクスチャ更新パスの 8 ピクセルアライン stride 統一および 16-bit インデックスバッファ上限 (65,535 頂点) チャンク分割を追加。
- **Vita 実機黒画面（描画停止）修正**:
  - `gxm_renderer.cpp` の `init_hardware_shaders()` で `SceGxmShaderPatcherParams` に `vertexUsseMem` / `fragmentUsseMem`（各 64 KiB + `sceGxmMapVertexUsseMemory`/`sceGxmMapFragmentUsseMemory`）が未設定だったため `sceGxmShaderPatcherCreate` が失敗し、`SoftwareRenderer` へフォールバックして画面出力されなかった問題を修正。
  - 初回 `end_frame()` が `in_scene_ == false` のまま未シグナルの `fb_sync_` を `sceGxmDisplayQueueAddEntry` に渡してデッドロックする問題を修正（`init()` 末尾で `begin_frame()` を開始、`end_frame()` で `if (!in_scene_) return;` ガード）。
  - `begin_frame()` / `draw_triangles()` に `sceGxmSetViewport`, `sceGxmSetRegionClip`, `sceGxmSetCullMode(NONE)`, 逆 Z 深度テスト (`GREATER_EQUAL`/`GREATER`, 背景深度 `0.0f`), フルスクリーン黒クリア (`clear_v`/`clear_f`), 未テクスチャ描画用ダミーテクスチャ, ダブルバッファ頂点リング, `sceDisplayWaitSetFrameBuf` を実装。
  - 実機診断用に `vita_platform.cpp` で `ux0:/data/baldrforce/boot.log` および `boot_err.log` へ `stdout`/`stderr` を出力するよう追加。
- **Vita 4.1 GB ISO の 2 GiB 超シーク失敗修正 (`HostFile64`)**:
  - 実機 `boot.log` で `SE_NAM.MRG` (1.95 GB) の直後に `ALLPAC.MRG` が一度も開かれず、また `BGM.AFS`/`VSE.AFS` のロードログも出ていないことを特定。
  - 4.1 GB の PS2 DVD ISO 内では `ALLPAC.*` (3.50〜3.83 GB), `BGM.AFS` (3.25 GB), `VSE.AFS` (3.44 GB), `VOICE*.MRG` (2.85〜4.29 GB) がすべて 2 GiB 超に配置されており、VitaSDK newlib の 32-bit `off_t` (`std::ifstream::seekg`) がオーバーフローして読み込めなかったことが原因。
  - `disc_fs.h`/`disc_fs.cpp` に PS Vita ネイティブ 64-bit I/O (`sceIoOpen`/`sceIoLseek`(`SceOff`=64-bit)/`sceIoRead`/`sceIoClose`) を用いる `HostFile64` を実装し、`DiscFs`・`hle_ps2sdk.cpp` (`sceOpen`/`ADXF_*`)・`audio_mixer.cpp` (AFS/ADX) の全ファイル読込を 64-bit 化。
- **Vita 実機 1 FPS (900 ms/frame) ボトルネック解消 (`AddIntcHandler` VBlank & `func_001071c8`)**:
  - 実機 `boot.log` のタイムスタンプ計測で 1 フレームあたりきっちり `~905 ms` かかっており、起動暗転 100 フレームの通過に約 90 秒を要していたことを特定。
  - Linux 上の 1000 Hz `SIGPROF` プロファイリングにより、ゲーム本体の VBlank 待機関数 `func_001071c8` が VBlank 割り込みハンドラ `func_00106f00` 未発火のため毎フレーム `0x00989680`（1,000 万回）のタイムアウト空ループを回し切っていたことを突き止めた。
  - `hle_syscalls.cpp` に `AddIntcHandler` / `RemoveIntcHandler` 管理と `hle_fire_vblank_intc()` を実装し、`hle_ps2sdk.cpp` に `0x001071c8` (`game_wait_vblank`) HLE フックを追加して 1,000 万回ビジーループを完全解消。
  - あわせて `icon0.png` を PS Vita 必須仕様の 8-bit インデックス PNG (`color_type=3`) に変換し、VPK インストール時の `Error 0x8010113D` を解消。
- **タイトル画面低 FPS (1〜10 FPS) & 表示不正の解消**:
  - 実機 `boot.log` にてロゴ画面で毎フレーム 20 回・タイトル画面で毎フレーム 248 回（計 17,705 回）のテクスチャ再デコード＆再アップロードが発生していたことを特定（VRAM 全体の単一 `vram_gen_` が `HWREG` / `PRIM=POINT` 毎に全キャッシュを無効化していたため）。
  - `gs_state.h`/`gs_state.cpp` に 8 KB ページ単位（512 ページ）の VRAM dirty 世代追跡 (`page_gen_`)＋**64-bit コンテンツハッシュテクスチャキャッシュ**（H3D が単一 VRAM スロット `tbp0=0x1180` で毎フレーム 248 枚の短冊タイルをストリーミングする挙動に対応、2 フレーム目以降のデコード・GPU アップロードをゼロ化）＋`PSMT8H` 高速パスを実装。
  - `gxm_renderer.cpp` に 32 MiB 単一 GPU テクスチャアリーナ（CDRAM 優先、O(1) バンプ確保）を導入し、遅延レンダラ（GXM）における同一フレーム内テクスチャ上書き破壊（表示不正）と `sceKernelAllocMemBlock` 頻発を完全解消。
  - `gs_f.cg` のテクスチャ付き描画時のアルファ 2 重スケーリングバグを修正（`gl_renderer.cpp` と統一）し、シェーダを再コンパイル。
- **フレームレート最適化 & Vita 音声出力改善**:
  - `gs_state.cpp`: `write_hwreg_data()` の `PSMT8H` / `PSMCT32` / `PSMT8` を水平スパン単位の高速バッチ書き込みへ展開（毎フレーム 400 万回の `write_vram_pixel` 関数呼び出し＆ページ更新を解消）。また `ensure_texture_uploaded()` のハッシュ計算を ARMv7 向け 32-bit 2 並列ストライドハッシュへ高速化。
  - `gxm_renderer.cpp`: `draw_triangles()` の頂点プログラム・フラグメントプログラム・深度設定・テクスチャバインドの冗長な再設定をキャッシュにより削減。
  - `audio_mixer.cpp`: Vita `sceAudioOutOpenPort` 後に `sceAudioOutSetVolume(SCE_AUDIO_VOLUME_0DB)` を明示設定。
- **`PSMT4HH`/`PSMT4HL` 文字・UI 描画欠落修正 ＆ タイトル画面 VU1 ボトルネック解消**:
  - **メニュー文字欠け・NEW GAME 後の画面崩れ修正 (`gs_state.cpp`)**: メニュー項目 (`NEW GAME` 等) や ADV テキスト・UI 枠で使用される `PSMT4HH` (`0x2C`) / `PSMT4HL` (`0x24`) が `write_hwreg_data()` および `write_vram_pixel()` に未実装で破棄されていた問題を修正（他方ニブルを破壊しない水平スパン書き込み、高速ハッシュ／デコード追加、`expected_bytes` の 4-bit 対応、および `TEX0` の `CSA` [bits 56..60] を `slot_key` と CLUT 読出しに反映）。
  - **タイトル画面低 FPS 修正 (`vif1_vu1.cpp`, `gs_state.cpp`)**: 実機 `boot.log`（タイトル 486 ms/frame = 約 2 FPS）と Linux プロファイリングにより、H3D Render-to-CLUT マイクロコード (`pc=0x024`/`0x026`/`0x028`) が毎フレーム 384,539 ステップの VU1 インタプリタ実行（毎サイクル 544 B `memcpy` 計 ~198 MB/frame）と 63,488 回の `PRIM=POINT` 頂点処理を行っていたことを特定。`execute_vu1` の 544 B `memcpy` 撤廃、H3D Render-to-CLUT ネイティブ高速パス (`write_clut_points_from_vu1`)、および `process_gif_packet()` の `PRIM=POINT` バッチ書き込みを実装。
  - **類似見直し (`gxm_renderer.cpp`, `cpu_tests.cpp`)**: GXM テクスチャアリーナ満杯リセット時の `cur_tex_key_ = 0` クリア漏れを修正し、`cpu_tests` に `gs_psmt4_and_clut_points` テストを追加（9 / 9 スイート PASS）。Linux 実ゲーム PNG（タイトル・メニュー・プロローグ ADV）で文字・UI 正常描画を確認後、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) を再ビルド済み。
- **タイトル/メニュー高速化・会話テキスト非表示解消・CRI AHX ボイス/Vita 音声出力修正**:
  - **タイトル/メニューの残存 VU1 ボトルネック解消 (`gs_state.cpp`)**: H3D Render-to-CLUT マイクロコード (`pc=0x024`/`0x026`/`0x028`) が生成する GIFtag のレジスタ列が `0x51` (`RGBAQ`+`XYZ2`) ではなく **`0x41` (`RGBAQ`+`XYZF2`)** であったため、高速パス `write_clut_points_from_vu1()` と `process_gif_packet()` の POINT バッチが毎フレーム全 496 回失敗して汎用 VU1 インタプリタへフォールバックしていた問題を修正（両関数で `0x41` を許可）。Linux `SoftwareRenderer` 込みの実測でもタイトル区間 (`VSync #600→#650`) 13.5 ms/frame・メニュー区間 (`#700→#740`) 12.3 ms/frame まで高速化。
  - **Vita GXM 描画バッチング & テクスチャアリーナ改善 (`gxm_renderer.cpp`, `gs_state.cpp`, `renderer.h`, `gl_renderer.cpp`, `sw_renderer.cpp`)**:
    - 会話画面でテキスト・枠が緑グラデ帯や灰色四角になる不具合の原因が、シーン遷移等の巨大テクスチャ蓄積による 32 MiB `tex_arena_` 満杯リセット時に `GsState` 側のキャッシュ (`tex_slot_cache_` / `uploaded_content_keys_`) が同期されずフォント・枠が再アップロードされなかったこと、およびシーン途中リセット時の `clear_scene_bg()` による途中消去にあると特定。
    - `IRenderer::has_texture()` を導入して `GsState::ensure_texture_uploaded()` の両キャッシュがレンダラ実在性を検証するよう修正し、`GxmRenderer` では 48 MiB アリーナ（32 MiB フォールバック）・フレーム境界クリア・`clear_scene_bg()` を伴わない再開 (`begin_scene_internal(false)`) を実装。さらに同一ステート・同一テクスチャの連続三角形を結合する頂点バッチング (`flush_batch()`) と `vp_uni_` フレーム内キャッシュでドローコール数を削減。
  - **Vita 音声出力修復 & CRI AHX キャラボイス対応 (`audio_mixer.h`, `audio_mixer.cpp`, `ahx_decoder.cpp`, `CMakeLists.txt`)**:
    - `AudioMixer::step_headless_frame()` が `vita_audio_running_` を考慮せず毎 VSync ごとに PCM を空読み・破棄していた不具合を修正し、Vita 出力ポートを `SCE_AUDIO_OUT_PORT_TYPE_BGM` から標準の `SCE_AUDIO_OUT_PORT_TYPE_MAIN` (48,000 Hz) へ変更。
    - `VOICE.MRG` / `VOICE2.MRG` 展開後の `ADXT_StartMem` データが **CRI AHX (`encoding = 0x10`, ISO/IEC 13818-3 MPEG-2 LSF Layer II Mono, 24,000 Hz)** であり従来全件拒否されていた問題を解決するため、外部依存なしのソフトウェア AHX デコーダ (`runtime/audio/ahx_decoder.cpp`) を新規実装。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `0x41` CLUT バッチ、キャッシュ退避後再アップロード回復、合成 AHX デコード + `AudioMixer` 再生テスト (`audio_ahx_decoder`) を追加し、`./scripts/build-linux.sh` にて全単体テスト (`cpu_tests`) PASS。
    - Linux 実ゲーム 1,400 フレーム実行にて、タイトル/メニュー高速化、会話画面 (`frame_1200.png` / `frame_1300.png`) の文字・枠正常描画、`VOICE=9 plays`・48 kHz WAV 非無音出力（806,958 非ゼロサンプル, `peak=19549`, `rms=1186.4`）を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認。
- **プレイ中クラッシュ (`0x001BDFB8`) 修正 ＆ Start メニュー低 FPS (7.4 FPS) 解消**:
  - **プレイ中クラッシュ修正 (`tools/recompiler/func_finder.py`)**:
    - `boot_err.log` の `[FATAL] Unresolved indirect call to 0x001BDFB8 (ra=0x00194BF0, sp=0x01FEC030)` を解析し、`0x001BDFB8` が無条件分岐 `b; <delay>; nop` 直後に配置されたリーフ関数（プロローグなし）であり、`lui`+`addiu` で動的取得されて間接呼び出しされていたため未検出だったことを特定。バトルパートを中心に同種の未検出コールバックが 55 件・リーフ関数計約 500 件存在していた。
    - `func_finder.py` のステップ 5 を拡張し、`jr $ra` / 無条件 `b` / `j` + 遅延スロット + `nop` パディング直後の全命令（`.rodata` ジャンプテーブルターゲットおよびステップ 6 の相対分岐スパン内を除外）および `lui`+`addiu`/`ori` で参照される境界直後アドレスを関数先頭として検出するよう修正。`scripts/translate.sh` 再実行で検出関数数 **7,565 → 8,067 関数** (`0x001BDFB8` 含む全コールバック登録済み、命令カバレッジ 100.00% 維持) を達成。
  - **Start メニュー画面低 FPS (135.4 ms/frame = 7.4 FPS) 解消 (`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`)**:
    - 実機 `boot.log` (`VSync #1630..#1770`) と Linux 実ゲームプロファイリングにより、以下の 2 大ボトルネックを特定・解消：
      1. **`PSMCT24` プレーン分離＆24-bit マスク＋高速デコード**: Start メニューでは背景 `PSMCT24 (1024×512)` と UI/フォント `PSMT8H`/`PSMT4HH` が同一 VRAM (`tbp=0x1180`) の下位 24-bit と上位 8-bit に共存するため、単一 `page_gen_` と上位 8-bit 未マスクハッシュにより毎フレーム 524,288 ピクセルの全スキャンハッシュ・`read_vram_pixel` 524,288 回デコード・2 MB CDRAM アップロードが発生していた。`page_gen_lo_`（下位 24-bit / 通常）と `page_gen_hi_`（上位 8-bit: `PSMT8H`/`4HH`/`4HL`）を分離し、`PSMCT24` 書き込み時の上位 8-bit 保護・24-bit マスクハッシュ・直接ページ走査デコードを実装し、2 フレーム目以降の背景再ハッシュ・再アップロードを完全ゼロ化。
      2. **Lazy HWREG Writeback**: H3D が毎フレーム約 2.08 MB（タイトル 1.94 MB）の `PSMT8H`/`PSMT4HH`/`PSMT4HL` タイルを `tbp=0x1180` へストリーミング転送し、キャッシュ済みにもかかわらず毎回 4 バイトストライドで VRAM へ書き込んでいた処理を遅延バッファリング化。GPU キャッシュヒット時は VRAM 書き込み・デコードを完全スキップし、別領域・部分参照・サイズ縮小上書き時のみ安全にフラッシュする仕組みを実装。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `PSMCT24` プレーン分離と Lazy HWREG Writeback キャッシュヒットの単体テストを追加し、`./scripts/build-linux.sh` にて全テスト (`cpu_tests`) PASS、Linux 実ゲーム Start メニュー画面 (`frame_1140.png`) の正常描画および `PSMCT24` 再アップロードゼロを確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` を再ビルド。
- **全体フレームレート最適化（`ref/mh3-wii` 最適化手法の適用）**:
  - **インライン平坦メモリアクセス (`runtime/include/memory.h`, `runtime/src/memory.cpp`)**: `mh3-wii/cpu/flat-guest-memory.md` を参考に、`read8/16/32/64/128`・`write8/16/32/64/128` の Cached Main RAM (`< 32 MiB`) 高速パスをヘッダへインライン展開し、全 348,452 命令の load/store からアウトオブライン呼び出し・6 分岐 `translate()` を撤廃（Scratchpad / Uncached / MMIO のみ `*_slow()` へフォールバック）。
  - **HLE 呼び出し境界の削減 ＆ O(1) 間接呼び出しディスパッチ (`tools/recompiler/r5900_emitter.py`, `runtime/src/recomp_runtime.cpp`)**: `mh3-wii/recompilation/translator-call-boundary.md` および `cpu/memory-barriers.md` を参考に、純粋なゲームロジック関数（約 6,000 関数）の先頭から不要な `try_invoke_hle()` 呼び出しを除去（SDK 領域 `>= 0x001E0000` と明示 3 関数のみ維持）。さらに `lookup_recomp_func()` にバリアなし初回構築の O(1) フラットテーブルを導入し、`dispatch_indirect_call` の二分探索を廃止。
  - **GS CLUT 1 エントリキャッシュ (`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`)**: `ensure_texture_uploaded()` で毎 draw ごとに実行していた 256 エントリ CSM1 CLUT 読み込み＆ハッシュ計算をページ世代追跡付き 1 エントリキャッシュで O(1) 化。
  - **GXM トリプルバッファリング・共有 Vertex Uniform・テクスチャポインタ直接キャッシュ (`runtime/vita/gxm_renderer.cpp`)**: `mh3-wii/rendering/presentation.md`・`precomputed-draws.md` を参考に、`kDisplayBuffers = 3` (`displayQueueMaxPendingCount = 2`, 3 面 65,536 頂点リング) へ拡張し VBlank 待ちストールを軽減。さらに `begin_scene_internal()` でのフレーム単位共有 `u_viewport_` 設定、`draw_triangles()`→`flush_batch()` 間の `const SceGxmTexture*` 直接引き渡し（`unordered_map::find` 二重検索の廃止）、および 16 頂点ローカルバッファ経由のバースト `memcpy` による uncached 頂点書き込みのライトコンバイニング最適化を実装。
  - **VU1 レーンアクセス分岐撤廃 ＆ Vita ビルド `-O3` 化 (`runtime/vu/vif1_vu1.cpp`, `CMakeLists.txt`)**: `vlane`/`vset` の分岐チェーンを配列アクセスへ置換し、PS Vita ビルドのコンパイルオプションを `-O2` から `-O3 -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math` (+ ThinLTO) へ引き上げ。
  - **検証結果**: `./scripts/translate.sh` → `./scripts/build-linux.sh` (`cpu_tests` PASS, 8,067 関数) → Linux 実ゲーム 1,100 フレーム回帰確認 → `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **第 2 弾フレームレート最適化（GXM 専用レンダースレッド・VU1 2D スプライトネイティブ化・HWREG ゼロコピー＆4 並列ハッシュ）**:
  - **PS Vita GXM 専用レンダースレッド化 (`runtime/vita/gxm_renderer.cpp`)**: `ref/mh3-wii/docs/optimizations/threading/render-thread.md` を参考に、`GxmRenderer` 内部へ 3 スロットフレームパケットリング (`GxmFramePacket`) と Vita 専用レンダースレッド（`sceKernelCreateThread`, `SCE_KERNEL_CPU_MASK_USER_1` = Core 1 専有, カーネルセマフォ 2 本でロックフリー同期）を導入。`sceGxmBeginScene`・テクスチャ CDRAM コピー・頂点一括バーストコピー・全 `sceGxmDraw`・`sceGxmEndScene`・`sceGxmDisplayQueueAddEntry` をゲームスレッド (Core 0) から Core 1 へ完全オフロードし、Core 0 (ゲーム) / Core 1 (GXM レンダー) / SGX543 GPU の 3 段パイプライン並列実行を実現。
  - **VU1 2D スプライトマイクロコードのネイティブ化 (`runtime/vu/vif1_vu1.cpp`)**: タイトル画面・Start メニュー・会話・バトルの UI/2D 描画で毎フレーム 200〜400 回（約 15,000〜25,000 ステップ）実行されていた H3D 2D スプライトマイクロコード（`0x00E`/`0x016` テクスチャ付き、`0x012`/`0x01A` テクスチャなし）を逆アセンブル解析し、ネイティブ C++ 高速パスを実装。
  - **Lazy HWREG ゼロコピー ＆ 4 並列ハッシュ (`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`, `runtime/vu/vif1_vu1.cpp`)**: 単一チャンクの `HWREG` 転送で `pending_hwreg_buf_` への 2.08 MB/frame コピーを廃止（DMA バッファへのポインタ直接参照、DMA キック終了時または非所有呼び出し時のみ安全にマテリアライズ）。さらに `write_hwreg_data()` のハッシュ計算を 4 並列 32-bit アンロール（16 バイト/イテレーション）へ高速化し Cortex-A9 の乗算レイテンシを隠蔽。
  - **検証結果**: `./scripts/build-linux.sh` (`cpu_tests` 全テスト PASS)、Linux 実ゲーム 1,100 フレーム実行でタイトル (`frame_0600.png`)・会話 (`frame_1000.png`) の正常描画および頂点・描画数完全一致 (`Draws=129,316`, `Tris=139,904`) を確認後、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` を再ビルド。
- **第 3 弾フレームレート最適化（VU1 2D 高速パス修復・DMA 真ゼロコピー化・HWREG NEON ハッシュ・GXM シェーダ特化分割）**:
  - **原因特定（最新実機 `boot.log` ＋ Linux ホットパスプロファイル）**:
    - 会話立ち絵 (`16.7 ms/f = 60 FPS`) に対し、タイトル画面 (`73.8 ms/f`)・タイトルメニュー (`41.6 ms/f`)・2D バトル (`53〜75 ms/f`)・Start メニュー (`69.5 ms/f`) でのみ極端に遅い原因を実測し、以下の 4 大ボトルネックを特定：
      1. 前回実装した VU1 2D スプライト高速パス (`0x016`/`0x01A`) が `code_eq(0x13Fu, ...)` の誤シグネチャにより **0 回ヒット** し、毎フレーム **226 回・17,127 ステップ** が汎用インタプリタへフォールバックしていた。
      2. `Vif1Vu1::execute_dma_channel()` がタイトル・メニュー・バトルで毎フレーム **約 2.0〜2.5 MB** の DMA チェーンを `dma_stream_` へ `memcpy` していた（会話画面の約 7 倍）。
      3. `GsState::write_hwreg_data()` の毎フレーム約 1.7〜2.1 MB ハッシュ計算がスカラー実装だった。
      4. テクスチャ付きドローのほぼ 100% がアルファテスト不要であるにもかかわらず、`gs_f.cg` が単一汎用シェーダ（`if` 内の依存 `tex2D`、`discard` 混入による SGX543 HSR 無効化、`float4` 精度、毎ドロー uniform 予約、`psp2cgc` 最適化フラグなし）だった。
  - **実装内容**:
    - **VU1 2D 高速パス修復 (`runtime/vu/vif1_vu1.cpp`)**: シグネチャ判定を実命令 (`0x016`/`0x01A`/`0x017`) に修正し、タイトル〜メニュー区間の VU1 汎用インタプリタ実行を **17,127 → 83 steps/frame (-99.5%)** へ削減。
    - **DMA Ch.1/Ch.2 真のゼロコピー・ストリーミング化 (`runtime/include/vif1_vu1.h`, `runtime/vu/vif1_vu1.cpp`)**: `dma_stream_` への連結 `memcpy` を完全廃止し、ストリーミング VIF1 パーサにより PS2 Main RAM ポインタを直接処理（DMA コピー **1.98 MB/f → 0 B/f**）。
    - **ARMv7 NEON 128-bit HWREG ハッシュ (`runtime/gs/gs_state.cpp`)**: Vita (ARMv7 NEON) ビルド向けに 32 バイト/イテレーションの 2 並列 `uint32x4_t` NEON ハッシュを実装。
    - **GXM フラグメントシェーダ特化分割 ＆ `psp2cgc -O3` (`runtime/renderer/shaders/gs_f_tex_mod.cg`, `gs_f_tex_decal.cg`, `gs_f_col.cg`, `gs_f.cg`, `scripts/compile-vita-shaders.sh`, `runtime/vita/gxm_renderer.cpp`)**: `mh3-wii/rendering/shader-specializations.md` および `libgxm-for-wii-ports.md` に準拠し、`discard` なし・non-dependent `tex2D`・`half4` 演算・fragment uniform ゼロの特化シェーダ 3 本＋アルファテスト汎用シェーダへ分割（各 3 ブレンド事前パッチ）。`psp2cgc` へ `-O3 -fastmath -nofastprecision -fastint` を付与し、通常ドローから `sceGxmReserveFragmentDefaultUniformBuffer` を完全撤廃。
    - **Vita 実機ステージ別計測ログ (`runtime/include/renderer.h`, `runtime/vita/gxm_renderer.cpp`, `runtime/src/hle_ps2sdk.cpp`)**: 初期化時の `tex_arena` 種別 (CDRAM / LPDDR) 出力と、`VSync #N` ログへの `wait` (Core 0 のレンダー待ち) / `ren` (Core 1 の GXM 処理) / `cmds` (バッチ後ドローコマンド数) の軽量出力を追加。
  - **検証結果**: `./scripts/build-linux.sh` (`cpu_tests` 全 10 スイート PASS)、Linux 実ゲーム 900 フレーム検証にて描画・テクスチャ数完全一致 (`Draws=113,348`, `Tris=121,936`, `Tex=95`) を確認後、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.5M) を再ビルド済み。
- **第 4 弾フレームレート最適化（Core 0 徹底高速化：VIF UNPACK 除算撤廃・CLUT ページ直接書き込み・NEON 乗算レスハッシュ・VU1 2D 直接バッチ描画）**:
  - **実機 `boot.log` 計測結果の分析**:
    - 第 3 弾最適化により全シーンが約 1.6〜1.8 倍に改善（タイトル `73.8 → 44.0 ms/f`, タイトルメニュー `41.6 → 26.3 ms/f`, 2Dバトル `75.3 → 50.9 ms/f`, Startメニュー `69.5 → 40.0 ms/f`）。
    - さらに新設したステージ別ログにより、**Core 1 (GXM) + SGX543 GPU は `0.6〜0.9 ms/f`、`wait=0.0 ms`、`Texture arena: 48 MiB (CDRAM)`** であり、残りの 40〜50 ms が **100% Core 0（CPU 側）** に起因することを確定。
    - Linux 上での Core 0 細粒度プロファイルにより、DMA/VIF/VU1/GS 側（Core 0 全体の 66%）の主要ホットスポットが `finish_vif_unpack()` (25.7%・ARMv7 ソフトウェア整数除算 `__aeabi_uidivmod` が毎フレーム約 70,000 回発生)、`write_hwreg_data()` (12.4%)、`write_clut_points_from_vu1()` (10.2%)、`vu1_fast_2d` の GIF 往復再パース＆3 重ハッシュ検索 (15.3%) であることを特定。
  - **実装内容**:
    - **VIF1 `UNPACK` 高速化 (`runtime/vu/vif1_vu1.cpp`)**: `V4-32` (`std::memcpy` 一括転送)・`V4-8`・`V4-16` の連続高速パスを追加し、一般パスからも `(q / wl)` / `(q % wl)` の 32-bit 整数除算を完全撤廃（Linux 実測で `unpack` 時間 **-84.8% / 6.6 倍高速化**）。
    - **VU1 Render-to-CLUT 高速化 (`runtime/gs/gs_state.cpp`)**: ループ内浮動小数点演算と `std::memcpy` を撤廃し、単一ページ内行単位の `uint32_t*` 直接アクセス＆ページ世代更新を行単位へ集約（Linux 実測で `clut` 時間 **-57.0% / 2.3 倍高速化**）。
    - **NEON 乗算レス 64 B/iter HWREG ハッシュ (`runtime/gs/gs_state.cpp`)**: Cortex-A9 で高レイテンシな `vmulq_u32` をループ内から排除し、4 並列 `vaddq_u32`/`veorq_u32`/シフト＋`__builtin_prefetch` による 64 B/iter ハッシュへ刷新。
    - **VU1 2D スプライト直接バッチ描画パス ＆ テクスチャ 1 エントリキャッシュ (`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`, `runtime/vu/vif1_vu1.cpp`, `runtime/vita/gxm_renderer.cpp`)**: `submit_vu1_2d_strip()` により `vu1_mem_` への GIF シリアライズ・再パース・三角形単位のステート再設定をスキップして 1 スプライトを一括送信。さらに `GxmRenderer` に `last_known_tex_key_` 1 エントリキャッシュを追加。
    - **Vita `boot.log` 向け超軽量 `dma=` 計測 (`runtime/include/vif1_vu1.h`, `runtime/vu/vif1_vu1.cpp`, `runtime/src/hle_ps2sdk.cpp`)**: 1 フレーム 1〜2 回の `sceKernelGetProcessTimeWide()` で `VSync #N` ログに `dma=` 時間を出力し、残存コストの DMA/GS vs ゲーム本体 (EE) の内訳を即判別可能にした。
  - **検証結果**: `./scripts/build-linux.sh` (`cpu_tests` 全 10 スイート PASS)、Linux 実ゲーム 900 フレーム回帰検証 (`Draws=113,348`, `Tris=121,936`, `Tex=95` 完全一致) を確認後、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.5M) を再ビルド済み。
- **第 5 弾フレームレート最適化（バトルパート＆全体高速化：VU1 全マイクロコードネイティブ化・64px カラム分割合体・GS/GXM フラットキャッシュ化・EE `__restrict` メモリアクセス最適化）**:
  - **実機 `boot.log` ＆ `.vutext` 全 524 命令解析**:
    - 実機 `boot.log` で GPU/Core 1 (`ren=0.5〜1.5ms`, `wait=0.0ms`) に対し、Core 0 がタイトル (`30.3ms/f`: `dma=17.0ms`, EE `13.3ms`)・バトル本編 (`#8530..#9070`, 最大 `60.8ms/f`: `dma=33.8ms`, EE `27.0ms`)・重負荷画面 (`#1590..#1660`, 最大 `127.7ms/f`: `dma=97.5ms`, `draws=1,689/f`, `cmds=145`) で支配的であることを特定。
    - `.vutext` 全 524 命令・25 エントリーを完全逆アセンブルし、(1) `0x002`（64px×10 カラムシザーテーブル設定）、`0x004`/`0x006`/`0x008`/`0x00A`（4 頂点クアッド）、`0x00C`/`0x010`/`0x014`/`0x018`（`vi5=1` カラム分割ストリップ）、`0x01C`/`0x01E`/`0x020`/`0x022`（2 頂点 SPRITE）が汎用 VU1 インタプリタへフォールバックしていたこと、(2) `vi5=1` 共通テール (`0x1D3..0x20A`) が 1 スプライトを最大 10 カラムに分割して `XGKICK`・描画を最大 10 回繰り返していたこと、(3) ARMv7 リコンパイル関数が毎 load/store で `ctx.mem` と `ram_ptr_` をリロードし `uint8_t*` エイリアシングでレジスタをスピルしていたことを突き止めた。
  - **実装内容**:
    - **VU1 全マイクロコードネイティブ化 ＆ 64px カラム分割合体 (`runtime/include/vif1_vu1.h`, `runtime/vu/vif1_vu1.cpp`, `runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`)**: マイクロコード署名検証を `MPG` 単位の 1 回キャッシュに変更し、`0x000`/`0x030`/`0x002`/`0x004..0x00A`/`0x00C..0x01A`/`0x01C..0x022` の全描画エントリーをネイティブ化（`submit_vu1_sprite()` 新設）。さらに `vi5=1` の 64px カラム分割ループについて、全カラムパケットが連続 `SCISSOR_1`/`SCISSOR_2` のみである場合に 1 回の合体シザー＋1 回の描画へ圧縮（範囲外は完全カリング、特殊パケット時は安全に個別実行へフォールバック）。
    - **GS ＆ GXM Core 0 パイプライン最適化 (`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`, `runtime/vita/gxm_renderer.cpp`)**: `GsState` にレンダラステートキャッシュ (`sync_renderer_state`)・`tex_slot_cache_` 1 エントリキャッシュ・8,192 スロットフラットオープンアドレッシングハッシュ表（`std::unordered_set` 撤廃）・`PSMT8H`/`PSMT4H` デコード 4 並列アンロールを導入。`GxmRenderer` の `GxmFramePacket::verts` を固定配列化し毎ドローの `vector::resize()` ゼロ埋めを撤廃、`known_tex_table_` フラットハッシュ化および `u8→float` LUT を導入。
    - **静的リコンパイラの `__restrict` ゲスト RAM アクセス最適化 (`runtime/include/memory.h`, `runtime/include/recomp_runtime.h`, `tools/recompiler/r5900_emitter.py`)**: 全 8,067 関数の先頭で `_mem = ctx.mem` と `uint8_t* const __restrict _ram = _mem->main_ram()` を束縛し、全 load/store を `bfe::ee_r*`/`bfe::ee_w*` 経由に統一。`arm-vita-eabi-objdump` にて `ram_ptr_`・`ctx.mem` の毎命令リロード完全消滅を確認。
  - **検証結果**: `tests/cpu_tests.cpp` に `vu1_column_strip_merge_and_sprite`（10 カラム→1 回合体描画・シザー合体検証）を追加し、`./scripts/translate.sh` → `./scripts/build-linux.sh` にて全 11 スイート PASS、Linux 実ゲーム 1,200 フレーム回帰確認 (`VU1 interp = 0/0 steps`, `Draws=139,620`, `Tris=151,208`, `Tex=109` 完全一致) の後、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.5M) を再ビルド済み。
- **第 6 弾フレームレート最適化（バトル 60 FPS 化向け：Uncached RAM インライン化・HLE ガード 3,472 関数削減・HWREG 1/4 ストライド NEON ハッシュ・CLUT/UNPACK NEON 並列化）**:
  - **実機 `boot.log` ＆ Linux 2,000 Hz `SIGPROF` プロファイル分析**:
    - 第 5 弾最適化でタイトル `30.3 → 27.2 ms/f`（EE `13.3 → 10.6 ms`）・メニュー `18.9 → 16.9 ms/f`（ほぼ 60 FPS）へ改善した一方、バトル本編 (`#4630..#5490`) は通常 `27〜41 ms/f`・激戦時 `55〜79 ms/f` (`dma=34〜51ms`, EE `23〜30ms`) が残存。
    - `--renderer null` (`NullRenderer`) を追加して純粋な Core 0 プロファイル (2,000 Hz `SIGPROF`) を計測し、(1) `GsState::write_hwreg_data()` (`21.5%`・毎フレーム 2〜6 MB のフルスキャンハッシュ)、(2) `write_clut_points_from_vu1()` (`6.9%`)、(3) `EeMemory::write32_slow()` (`4.9%`・H3D の DMA パケット構築が `0x20xxxxxx`/`0x30xxxxxx` Uncached/UCA RAM へ書き込むたびにスローパスへ落下)、(4) `try_invoke_hle()`（実フック 103 関数に対し 3,575 関数へ出力され ThinLTO インライン化を阻害）を特定。
  - **実装内容**:
    - **Uncached (`0x20xxxxxx`) / UCA (`0x30xxxxxx`) RAM インライン高速化 (`runtime/include/recomp_runtime.h`)**: `ee_is_fast_ram()` で Cached/Uncached/UCA を一括インライン処理（MMIO `0x10xxxxxx` と Scratchpad `0x70xxxxxx` のみ `*_slow()` へ分岐）。
    - **HLE ガードを実フック 103 関数へ限定 (`tools/recompiler/r5900_emitter.py`)**: `hle_ps2sdk.cpp`/`hle_mc.cpp` から `register_hle_hook` アドレスを自動抽出し、H3D・libc・libgcc の 3,472 関数から `try_invoke_hle()` を撤廃して ThinLTO インライン展開を解放。
    - **`write_hwreg_data()` の 4 KB 以上 1/4 ストライド NEON ハッシュ (`runtime/gs/gs_state.cpp`)**: 4 KB 未満（フォント・UI 等）は全バイトハッシュを維持しつつ、4 KB 以上は先頭 256 B＋末尾 256 B＋中間 256 B ごと 64 B の NEON ハッシュにより LPDDR2 リード帯域を 75% 削減。
    - **CLUT パック ＆ VIF `V4-8` UNPACK の ARMv7 NEON 化 (`runtime/gs/gs_state.cpp`, `runtime/vu/vif1_vu1.cpp`)**: `write_clut_points_from_vu1()` に `vld4q_u32` 4 ピクセル並列パック、`finish_vif_unpack()` の `V4-8` に `vmovl_u8`/`vmovl_u16` 4 並列展開を実装。
    - **実機 `boot.log` 向け `fl=`/`sc=` 診断出力追加 (`runtime/src/hle_ps2sdk.cpp`)**: バトル時のスパイク要因（`hwreg_flushes` / `tex_vram_scans`）を即判別可能にした。
  - **検証結果**: `./scripts/translate.sh` → `./scripts/build-linux.sh` (`cpu_tests` 全 11 スイート PASS)、Linux 2,500 フレーム `SIGPROF` 比較で `write_hwreg_data` (`21.5% → 6.6%`)、`write32_slow` (`4.9% → 0%`)、`try_invoke_hle` (`1.4% → 0%`) の激減を確認。`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (5.0M) を再ビルド済み。
- **バトルパート 60 FPS 向け高速化（第7弾：マルチスロット遅延 HWREG + VFP `double`/libc HLE + Vita Core 2 非同期 DMA Ch.1 並列化）**
  - Round 6 実機 `boot.log` の解析結果：タイトルメニューで **16.7 ms/f (60 FPS)** を達成した一方、バトル重負荷時は `58–65 ms/f` (`dma=30–39ms`, `EE=23–26ms`) で、特に `fl=220–316`（1フレームあたり最大 31.6 回の `flush_pending_hwreg()` 発生）にもかかわらず `sc=0`（VRAM スキャンゼロ）という致命的な無駄を特定。また、H3D フレームループ（`func_001edf74..001ee078` / `func_001ef4e8`）が PS2 本来のダブルバッファ非同期 DMA Ch.1 パイプライン（`sceGsSyncPath` → `sceGsSyncV` → バッファトグル → DMA Ch.1 キック → 次フレーム EE）であることを確認。
  - **16スロット遅延 HWREG キャッシュ（`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`）**: 単一 `pending_hwreg` を最大 16 スロットの `PendingHwregSlot` テーブルへ拡張し、ページ範囲＆ビットプレーン重なり判定（`PSMCT24` ⇔ `PSMT8H`/`4H`、および `PSMT4HH` ⇔ `PSMT4HL` の独立プレーン考慮）を導入。他スロット描画時や消費済み同スロットへの縮小サイズ上書き時の不要な VRAM 書き戻しを完全に撤廃。Linux 1,200 フレーム回帰で `hwreg_flushes` が **2,634 → 122 (-95.4%)** に激減（`Draws=139,620 / Tris=151,208 / Tex=106` 完全一致）。
  - **ネイティブ VFP `double`/`float` & `libc` HLE フック（`runtime/src/hle_ps2sdk.cpp`）**: PS2 `libgcc` のソフトウェア浮動小数点関数 8 種（`__extendsfdf2` `0x00235488`, `__fixunssfsi` `0x002354c8`, `__adddf3` `0x00235788`, `__subdf3` `0x002357e0`, `__muldf3` `0x00235848`, `__divdf3` `0x00235a98`, `__floatsidf` `0x00235c38`, `__fixdfsi` `0x00235ce8`）を Cortex-A9 VFPv3-D32 ハードウェア命令で直接実行する HLE に置換（`SIGPROF` で `func_002354c8`+`func_00239fe8` の 9.3% が完全消滅）。併せて `memcpy` (`0x0023b564`), `memmove` (`0x0023b614`), `memset` (`0x0023b718`) も高速 Main RAM パス付きネイティブ HLE 化。
  - **Vita Core 2 (`SCE_KERNEL_CPU_MASK_USER_2`) 非同期 DMA Ch.1 ワーカー（`runtime/include/vif1_vu1.h`, `runtime/vu/vif1_vu1.cpp`, `runtime/src/hle_ps2sdk.cpp`, `runtime/src/main.cpp`）**: 完全未使用だった Vita Core 2 に専用 DMA Ch.1 ワーカーを起動し、Chain モード VIF1 DMA を非同期実行。`sceGsSyncPath` / `sceDmaSync` / `hle_notify_vsync` / 次回 DMA レジスタアクセスで `wait_dma_idle()` 同期することで、**Core 0 (EE) ・ Core 2 (DMA/VIF1/VU1/GS) ・ Core 1 (GXM RenderThread) の 3 コア完全並列パイプライン** を実現。`VSync #N` ログに `dw=`（Core 0 の DMA 完了待ち時間）を追加。
  - **検証結果**: `./scripts/translate.sh` → `./scripts/build-linux.sh` (`cpu_tests` 全 12 スイート PASS、マルチスロット Lazy HWREG テスト追加)、Linux 非同期 DMA 有効での 1,200 フレーム回帰（`--renderer null` / `--renderer sw --dump-png`）で描画一致・レースなしを確認し、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` を再ビルド。
- **バトルパート 60 FPS 向け高速化（第8弾：64スロット遅延 HWREG 完全ゼロフラッシュ化 + EE メモリアクセス 1分岐化 & `$sp`/`$gp` 無分岐化）**
  - Round 7 実機 `boot.log` の解析結果：タイトル画面 (`#620..#730`) および ADV・装備画面で **16.7 ms/f (60 FPS)** を達成し、バトルシーン (`#5440..#6240`) も `58–65 ms/f → 14–28 ms/f` へ大幅改善。残る 60 FPS 割れの原因として、(1) バトル重負荷時にまだ `fl=60〜182`（`sc=0` のまま不要フラッシュ発生、`dma=20〜27.4ms`）が残存していること、(2) `llvm-objdump` で Vita ARMv7 バイナリを逆アセンブルした結果、全 8,067 関数のメモリアクセス 1 回ごとに **3重分岐＋14命令＋`$sp` 毎回リロード** が生成されておりバトル時の EE が `21〜23.9ms` かかっていることを特定。
  - **64スロット＋ビットマスク遅延 HWREG（`runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`）**: `kMaxPendingSlots` を `16 → 64` へ拡大し、`uint64_t pending_active_mask_` (`__builtin_ctzll`) による O(popcount) 走査と O(1) 空きスロット確保を実装。`TRXDIR` 上書き時に、別 `dbp`/別 `dpsm` であってもページ重なりする既存スロットが `consumed == true`（描画済み）であればフラッシュせずに破棄・再利用するように改善。Linux 1,200 フレーム回帰で `hwreg_flushes` が **`122 → 0`（完全ゼロ）** へ到達。
  - **EE メモリアクセスの 1分岐化＆`$sp`/`$gp` 無分岐化（`runtime/src/memory.cpp`, `runtime/include/recomp_runtime.h`, `tools/recompiler/r5900_emitter.py`）**:
    - `EeMemory` の Main RAM 末尾にガードパディング（Vita +4096 B / Linux +64 B）を確保し、全メモリアクセスから末尾境界チェック分岐を撤廃。
    - `ee_r*`/`ee_w*` のホットパスを Cached RAM `[0x00..0x02)` 専用の **単一チェック `(addr & 0xFE000000u) == 0u`（アドレスマスク不要）** に圧縮し、コールドパスで Uncached / Uncached Accelerated `[0x20..0x32)` を `(addr & 0xEE000000u) == 0x20000000u` の 1 チェックでインライン処理。
    - `$sp` (`r29`) および `$gp` (`r28`) ベースのロード・ストアを無分岐の `ee_r*_ram`/`ee_w*_ram` に変更し、全 8,067 関数のプロローグ・エピローグ・ローカル変数アクセスから分岐・`_slow` 呼び出し・`$sp` リロードを完全撤廃。
  - **検証結果**: `./scripts/translate.sh` → `./scripts/build-linux.sh` (`cpu_tests` 全 12 スイート PASS)、Linux 1,200 フレーム回帰で **`+855ms → +552ms` (-35.4% 高速化)**、`Draws=139,620 / Tris=151,208 / Tex=106` 完全一致、**`flush=0`** を確認。`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` を再ビルド。
- **セーブ時のメモリーカード未フォーマット誤判定・セーブ不可不具合の修正 (`runtime/src/hle_mc.cpp`, `tests/cpu_tests.cpp`)**:
  - **原因特定**:
    - PS2 EE GCC は EABI（第 1〜4 引数が `$a0`–`$a3`=`r4`–`r7`、第 5〜8 引数が `$t0`–`$t3`=`r8`–`r11`）を採用しており、実バイナリ (`func_001e86d4`→`sceMcGetInfo`, `func_001e87e4`→`sceMcGetDir`) でも第 5 引数以降を `r8`/`r9` で渡していたにもかかわらず、`hle_sceMcGetInfo` の `*format`（第 5 引数）および `hle_sceMcGetDir` の `maxent`/`*table`（第 5・第 6 引数）を o32 スタック (`$sp+16`, `$sp+20`) から読み取っていた。
    - このため `sceMcGetInfo` でゲーム側の `*format` 変数へ `1` が書き込まれず常に `0`（未フォーマット）のままとなり、セーブ時にフォーマット確認メッセージが表示され、フォーマット実行後の再 `sceMcGetInfo` でも未フォーマット扱いのまま失敗していた。また `sceMcGetDir` のディレクトリ列挙も正常に機能していなかった。
  - **実装内容**:
    - `hle_sceMcGetInfo` の `p_format` を `ctx.u32(8)` (`$t0`) へ、`hle_sceMcGetDir` の `maxent`/`table` を `ctx.s32(8)` (`$t0`) / `ctx.u32(9)` (`$t1`) へ修正。
    - 存在しないサブディレクトリに対する `sceMcGetDir` で PS2 仕様通りの `-4` (`sceMcResNoEntry`) を返すよう修正し、バックグラウンド監視による冗長な `GetDir` ログ出力を状態変化時のみに抑制。
    - PS Vita (`__vita__`) 環境で `ux0:/data/baldrforce/saves/...` のサブディレクトリ作成が確実に通るよう、`sceIoMkdir` による再帰ディレクトリ作成ヘルパー (`ensure_host_dirs`) を追加。
    - `tests/cpu_tests.cpp` の `libmc_save_load_roundtrip` を PS2 EE EABI (`r8`/`r9`) 検証および未作成ディレクトリ `-4` 返却検証へ更新。
  - **検証結果**:
    - Linux ホストでの `./scripts/build-linux.sh` (`cpu_tests` 全スイート PASS) および実ゲームでの `SAVE GAME` 画面遷移・スロット 01 セーブ実行にて、フォーマット確認メッセージが一切表示されずに `BISLPM-65904_BFEXE/{BISLPM-65904_BFEXE, ICON.ICO, icon.sys}` が正常保存され、スロット表示・再起動時の認識 (`GetDir -> 3 entries`) まで完了することを確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **セーブデータロード時の破損エラー誤判定の修正 (`runtime/src/hle_mc.cpp`, `tests/cpu_tests.cpp`)**:
  - **原因特定**:
    - ゲーム側のセーブディレクトリ検証 (`func_00113ee8` / `func_00114488`) は、`sceMcGetDir("/BISLPM-65904_BFEXE/*", ...)` が返すエントリ数が `アイコン数(1) + 4 = 5` 件以上（`"."`, `".."`, `"icon.sys"`, `"ICON.ICO"`, `"BISLPM-65904_BFEXE"`）であることを前提としていた。
    - PS2 実機 MCFS の `sceMcGetDir` はサブディレクトリ列挙の先頭に `"."` と `".."` を含めて返すが、`std::filesystem::directory_iterator` はこれらを返さないため 3 件しか返らず、`CMemCard: Illegal entry`（「セーブデータが破損している可能性があります」）と誤判定されていた。
  - **実装内容**:
    - `hle_sceMcGetDir` でサブディレクトリ検索 (`has_subdir == true`) 時にパターンに一致する `"."` / `".."` エントリを先頭へ出力するよう修正。
    - `tests/cpu_tests.cpp` の `libmc_save_load_roundtrip` に `"."`, `".."`, `"sysdata"` の 3 件返却検証を追加。
  - **検証結果**:
    - Linux ホストでの `./scripts/build-linux.sh` (`cpu_tests` PASS) および実ゲームでの「セーブ → 再起動して起動時システムデータロード → タイトル `LOAD GAME` → スロット 01 ロード」にて、破損エラーなしで 212,996 バイト全読込・CRC32 検証通過・セーブ場面への正常復帰を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **OP ムービー再生 (`.PSS` MPEG-2 + PCM)・バトル 2 倍速修正 (30Hz 原作速度＋60fps モーション補間)・Vita 背面タッチ無効化**:
  - **原因特定**:
    1. **OP ムービー未再生**: `game_play_movie` (`0x001039f8`, ムービーテーブル `0x002561E8`: `BALD_OP.PSS` 等 7 件) が `hle_mpeg_skip` でスキップされていた。全 `.PSS` は MPEG-2 Program Stream（映像 `0xE0`: MPEG-2 Video 640×448 YUV420P Frame Picture I/P/B 29.97fps、音声 `0xBD`: `FF A0 00 00` + `SShd`/`SSbd` 48kHz 16-bit Stereo 512B インターリーブ PCM）であることを解析・特定。
    2. **バトル 2 倍速**: メインループ (`func_00103130`) が `func_00122280()` → `func_001071c8()` (`game_wait_vblank`: `0x00257EB4 >= 0x00257EBC` まで待機) → `func_00102490()` (`sceGsSyncV(0)`) → `func_00107228()` (`0x00257EB4 = 0` リセット) の順で実行される。PS2 実機ではデフォルト「通常」(`0x00257EBC = 1`) 時に `func_001071c8` で 1 VBlank ＋ `sceGsSyncV(0)` で 1 VBlank の計 2 VBlank (**30Hz ロジック**) で進行するが、従来の `hle_game_wait_vblank` が実 VSync を待たずに `hle_fire_vblank_intc` を即時実行していたため 1 VBlank (**60Hz = 2 倍速**) で動作していた。
    3. **背面タッチ誤作動**: `runtime/vita/vita_input.cpp` で `SCE_TOUCH_PORT_BACK` を L2/R2 へ割り当てていた。
  - **実装内容**:
    - **MPEG-2 `.PSS` ムービープレイヤー (`runtime/video/mpeg2_decoder.{h,cpp}`, `runtime/video/pss_player.cpp`, `runtime/include/pss_player.h`, `runtime/audio/audio_mixer.{h,cpp}`, `runtime/src/hle_ps2sdk.cpp`)**: 外部依存なしの MPEG-2 Video ソフトウェアデコーダ（ISO/IEC 13818-2 Table B.1〜B.15 完全実装、Frame/Field MC & DCT、高速整数 IDCT、ARMv7 NEON YUV420→RGBA8 変換）および `SShd`/`SSbd` 48kHz PCM ストリーミングミキシングを実装し、`hle_game_play_movie` (`0x001039f8`) に接続（START/○/× でスキップ可、ISO 内 2 GiB 超ファイルも `HostFile64` で対応）。`GxmRenderer` に専用ダブルバッファ動画テクスチャ描画パスを追加。
    - **原作速度ペーシング＋60fps モーション補間 (`runtime/src/hle_ps2sdk.cpp`, `runtime/include/renderer.h`, `runtime/gs/gs_state.{h,cpp}`, `runtime/vita/gxm_renderer.cpp`, `runtime/renderer/gl_renderer.cpp`)**: `hle_game_wait_vblank` が不足 VBlank 数 (`target=0`: 高速 60Hz, `target=1`: 通常 30Hz, `target=2`: 低速 20Hz, `target=3`: 超低速 15Hz) を記録し、`sceGsSyncV` 時の `end_frame_with_pacing(extra_vsyncs)` で `(1 + extra_vsyncs)` 回の 60Hz VSync 出力を実施。`GxmRenderer` Core 1 レンダースレッドにて前フレームと現フレームの 6 頂点クアッドをテクスチャキー・サイズ・距離閾値で照合し、中間フレーム (`alpha = 0.5` 等) を線形補間生成することで、ゲーム速度 1.0x を厳密に保ったまま 60fps 滑らか表示を実現。
    - **背面タッチ無効化 (`runtime/vita/vita_input.cpp`)**: `SCE_TOUCH_PORT_BACK` のサンプリング・L2/R2 マッピングを完全撤廃。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `vblank_pacing_extra_vsyncs` および実 `BALD_OP.PSS` 150 フレーム＋音声デコードテスト `pss_mpeg2_movie_decode` を追加し、`./scripts/build-linux.sh` にて全 14 スイート PASS、および `logs/op_movie_frame150.png`（`TEAM BALDRHEAD PRESENTS.` 画面）のブロックノイズ・色ズレなし正常描画を視覚確認。
    - 実機 `boot.log` 診断により、(1) ISO マウント時の `pss_player.cpp` が `DiscFs::read_at()` の戻り値 `bool`（`true`=1）をバイト数として受け取り 1 バイトずつシーク読込して 1fps 停止していた致命的不具合を `size_t* out_read` 受け取りへ修正、(2) `GxmRenderer::ensure_movie_textures()` を `CDRAM → USER_RW → UNCACHE` フォールバックへ改善、(3) 企業ロゴ等の短冊タイルが UV 未比較の 60fps 補間マッチングで隣接タイルと誤照合してちらついていた問題を UV 完全一致＋単色クアッド静止フェード専用化で解消。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ムービー再生 2 コア並列高速化 ＆ タイトル/メニュー効果音 (`SE.MSH`/`SE.MSB`) 無音不具合の修正**:
  - **原因特定**:
    1. **ムービーのカクカク (`17.5〜21.2 fps`)**: 実機 `boot.log` より `BALD_HKK.PSS` が Core 0 シングルスレッドのみで 28 スライス/フレームの MPEG-2 デコード＋YUV420→RGBA8 変換を行っており、444 MHz Cortex-A9 で ~55 ms/frame かかって 29.97fps (33.3 ms) に間に合っていなかった（ムービー再生中は DMA が停止しており Vita Core 2 が 100% 未使用）。また DC-only ブロックでもフル 2D IDCT を実行し、パケットごとに `std::vector::erase()` で `memmove` が発生していた。
    2. **タイトル画面スタートボタン効果音無音**: 静的リコンパイル済みコード (`func_00110ea0` → `func_001187a0` → `func_00119860`) を解析した結果、従来 `CStream_PlaySe` としてフックしていた `0x00119690` は `STREAM.IRX` コマンド 1（ストリーム再生）であり、ワンショット効果音 (`SE.MSH`/`SE.MSB`) を発音する本物の関数はコマンド 0 の **`0x00119860`** (`$a1=se_id`, `$a2=voice_ch 0..47`, `$a3=vol_l 0..16383`, `$t0=vol_r 0..16383`, `$t1=pitch 4096=48kHz`)、停止関数はコマンド 4 の **`0x00119b18`** (`$a1=voice_ch`) であることを特定。
  - **実装内容**:
    - **MPEG-2 2 コア並列デコード＆高速化 (`runtime/video/mpeg2_decoder.{h,cpp}`, `runtime/video/pss_player.cpp`)**:
      - 1 フレーム内のスライスをバッチ収集し、Vita では Core 0 と Core 2 常駐ワーカー (`SCE_KERNEL_CPU_MASK_USER_2` + カーネルセマフォ同期、Linux では `std::thread`) で上下半分のスライスを並列デコード＆並列 YUV420→RGBA8 変換する構成へ刷新。
      - `decode_slice()` に DC-only ブロック高速パス（`last_nz == 0` で 2D IDCT を完全スキップ）と `idct_row` の全ゼロ行スキップを追加。
      - ARMv7 NEON YUV420→RGBA8 変換のクロマ展開を `vzip_u8` レジスタ展開へ最適化し、`es_buf_` / `PssAudioDemux::buf_` を読込カーソル方式に変更して毎パケット `erase()` を撤廃。
    - **効果音フック修復 (`runtime/src/hle_ps2sdk.cpp`, `runtime/include/audio_mixer.h`, `runtime/audio/audio_mixer.cpp`)**:
      - `0x00119860` (`CStream_PlaySe`) と `0x00119b18` (`CStream_StopSe`) を新規 HLE フックとして登録し、`AudioMixer` の SE ボイス数を 48 スロットへ拡張して SPU2 ボイス ID・SPU2 音量 (`0..16383`)・ピッチ (`pitch * 48000 / 4096`) に対応。
  - **検証結果**:
    - `./scripts/translate.sh` → `./scripts/build-linux.sh` にて新規 `cstream_play_se_hook` を含む `cpu_tests` 全 15 スイート PASS (`0.19 sec`)、並列デコード後の `logs/op_movie_frame150.png` に上下分割の継ぎ目・ノイズがないことを視覚確認。
    - Linux 実ゲーム `--auto-input --max-vsync 760` にてタイトル画面スタートボタン〜メニュー操作で効果音再生 (`SE: 0 → 11 plays`) を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認。
- **ムービー再生 第 2 弾最適化（3 コア完全パイプライン化＋NEON 動き補償・ブロック書き戻し）**:
  - **実機 `boot.log` ＆ `.PSS` ヘッダ詳細解析**:
    - 2 コア並列化により `BALD_HKK.PSS` は `17.5 → 25.7〜30.0 fps` まで向上したものの、29.97 fps（33.3 ms/frame）に対し約 4 fps（~5.5 ms/frame）不足してジャダーが残存していた。
    - `BALD_HKK.PSS` の MPEG-2 ヘッダ (`000001b3 2801c014`, `000001b5 8ffff31c0000`) を解析し、映像自体は `640×448`・`frame_rate_code=4`（**29.97 fps**）・`progressive_frame=0`（NTSC インターレース 59.94 fields/sec、PCSX2 がテレビ出力の 59.94Hz フィールドレートを 60fps として表示する仕様）であることを確認。
  - **実装内容**:
    - **3 コア完全パイプライン化 (`runtime/include/renderer.h`, `runtime/video/mpeg2_decoder.{h,cpp}`, `runtime/video/pss_player.cpp`, `runtime/vita/gxm_renderer.cpp`)**: `IRenderer::present_yuv420_frame()` および `Mpeg2Decoder::decode_es_yuv()` を追加。Core 0 + Core 2 が MPEG-2 スライスデコードのみを担当して 430 KB の YUV420 を Core 1（GXM レンダースレッド）へ渡し、Core 1 が NEON `yuv420_to_rgba8_rows` で直接 CDRAM テクスチャメモリへ書き込む構成へ変更。毎フレーム 2.3 MB の RGBA8 二重コピーと Core 0+2 での色変換待ちを完全撤廃。
    - **ARMv7 NEON 動き補償 (`mc_block`) ＆ 8×8 ブロック書き戻し (`runtime/video/mpeg2_decoder.cpp`)**: `bw == 16` / `bw == 8` の全半画素補間・双方向平均パターンを `vrhaddq_u8`/`vrhadd_u8`/`vaddl_u8`+`vrshrn_n_u16` で NEON 化し、IDCT 後の 8×8 ブロック書き戻し・加算飽和を `vqmovun_s16` で NEON 化。
    - **I/O チャンク拡大 (`runtime/video/pss_player.cpp`)**: `kChunkSize` を `128 KB → 256 KB` へ拡大し、ISO 読み込みシステムコール回数を半減。
  - **検証結果**: `./scripts/build-linux.sh` (`cpu_tests` 全 15 スイート PASS, `0.21 sec`)、および `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認。
- **ムービー再生 インターレース 60 フィールド/秒表示（Bob デインターレース）対応**:
  - **実装内容**:
    - **インターレース属性のフレーム単位保持 (`runtime/video/mpeg2_decoder.{h,cpp}`, `runtime/include/renderer.h`, `runtime/video/pss_player.cpp`)**: `PlaneBuf` ごとに `interlaced` (`!progressive_seq_ && !progressive_frame_`) および `top_field_first` を保持して表示順に正確に伝播させ、さらに Top（偶数行）と Bottom（奇数行）をそれぞれ連続メモリへ NEON 変換する `Mpeg2Decoder::yuv420_to_rgba8_fields()` を追加。
    - **GXM Core 1 60 フィールド/秒 Bob デインターレース描画 (`runtime/vita/gxm_renderer.cpp`)**: 既存のダブルバッファ動画テクスチャ (`640×448` CDRAM) の前半/後半をそのまま 2 枚の `640×224` フィールドテクスチャ (`movie_field_tex_[2][2]`, `LINEAR` + `CLAMP`) として共有（追加 CDRAM 消費ゼロ）。インターレースフレーム受信時、Core 1 が `yuv420_to_rgba8_fields` で Top/Bottom フィールドへ直接 NEON 変換し、`top_field_first` 順で 1 フレームあたり 2 VSync（60 フィールド/秒）出力を実施。Top へ `+0.25/field_h`・Bottom へ `-0.25/field_h` の垂直サブピクセル位置補正を加えることで、コーミング（横縞）と Bob 上下振動を同時に抑制。
  - **検証結果**: `tests/cpu_tests.cpp` に `mpeg2_yuv420_field_separation`（フルフレーム変換と Top/Bottom フィールド変換の全ピクセル一致、および実 `BALD_HKK.PSS` の `interlaced=true` 検出）を追加し、`./scripts/build-linux.sh` にて全 16 スイート PASS (`0.21 sec`)、および `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認。
- **ADV タッチ操作・960×544 ネイティブ解像度・表示モード切替・バトル 16:9 視野拡張の実装**:
  - **ゲーム内部状態の解析 (`SLPM_659.04`)**:
    - バトル中フラグ: `0x00299c44` (`uint32_t`, 非ゼロでバトル中)。
    - ADV ステート: `0x002e2ba8` (`main_st`: `0`=通常ADV / `2`=バックログ等サブ画面 / `5`=VIEW SCREEN ウィンドウ非表示)、`0x002e2bac` (`sub_st`: `2`=通常テキスト表示 / `9`=選択肢等)、`0x002e2bc0` (`uint8_t`, トグル式スキップモードフラグ)、`0x002e2910` (選択肢コントローラポインタ)、`0x002e2940` (モーダルウィンドウポインタ)。
    - ADV 操作対応: テキスト送り=`○`、スキップトグル=`□` (`0x002e2beb` -> `0x002e2bc0 = 1`)、オートトグル=`△` (`0x002e2bff`)、スキップ押下=`R1` (`0x002e2bea`)、キャンセル/バックログ閉=`×`。ADV メニューコントローラ (`*(uint32_t*)0x002e2908`, 状態 `+34`: `0`=閉 / `1..3`=メニュー開 / `4`=VIEW SCREEN ウィンドウ非表示 / `7`=バックログ表示, `+108`=メニュー経由フラグ, ボタン配列 `+40 + i*4` の `+28` が機能 ID: `0`=VIEW SCREEN / `1`=MESSAGE SKIP / `3`=BACK LOG / `8`=MENU CLOSE) の `func_0015d8a0` を `menu_obj+108 = 0`（直接起動扱い）で呼び出すことで、上スワイプ＝メニューからのバックログ起動 (`id=3`)、下スワイプ＝メッセージウィンドウ非表示 (`id=0`, タップ時は `○` 注入でゲームの正規復帰経路 `L_0015d1a8` 経由で直接再表示) をゲーム本体と完全同一の挙動で実現。
    - バトルビューポート構造体: `mgr = *(uint32_t*)0x00343420`, `vp = *(uint32_t*)(mgr + 56)`。本番バトル (`vp+20 == 480`) の幅フィールド (`+16/+32/+48`, `+24/+40`, `+28/+44`) を常時 `848`（`53` タイル × 16px）へ拡張し、さらに背景タイルマップ描画関数 `func_001c2038` のハードコード 42 列 (`672px`) 制限を 64 列 (`1024px`) へ拡張する HLE (`runtime/src/hle_battle_wide.cpp`: `hle_battle_draw_map`) を実装することで、従来の 4:3 と同じ表示サイズ (`sx ≈ 1.132 vs 1.133`, `sy = 1.214`) のまま横方向の表示領域を拡張する真のワイドスクリーンハックを実現（装備画面の `304px` プレビューは除外）。
  - **設定管理・オーバーレイ UI・壁紙 (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/renderer/overlay_ui.h/.cpp`, `runtime/renderer/png_writer.h/.cpp`)**:
    - `ux0:/data/baldrforce/config.ini`（Linux: `saves/config.ini`）への自動保存・読み込みを実装。
    - 案C の表示切替 UI を実装: 即時トグル（ADV 中の **2本指タップ** または **`SELECT` 0.5 秒長押し** ＋上部トースト通知）と、**`L1 + R1 + SELECT`** で開閉する軽量オーバーレイ設定メニュー（ADV 表示 4:3/16:9・ADV タッチ ON/OFF・壁紙 ON/OFF・閉じる）を併用。
    - 壁紙読み込み (`read_rgba8_png`, zlib インフレート対応) を追加し、`ux0:/data/baldrforce/wallpaper.png`（Linux: `assets/wallpaper.png`）を優先読み込み、未配置時は内蔵のサイバーグリッド壁紙（960×544）を自動生成。
  - **ADV タッチ操作 (`runtime/include/touch_controller.h`, `runtime/input/touch_controller.cpp`, `runtime/vita/vita_input.cpp`, `runtime/input/sdl_input.cpp`)**:
    - PS Vita 前面タッチ (`SCE_TOUCH_PORT_FRONT`、背面は無効維持) および Linux SDL2 マウスエミュレーション（左ドラッグ=1本指、左右同時=2本指）に対応。
    - 通常 ADV 中: タップ=テキスト送り (`○`)、上スワイプ=バックログ起動 (メニュー項目 `id=3`: `BACK LOG`)、右スワイプ=オート切替 (`△`)、左スワイプ=スキップ切替 (`R1` トグル、タップまたは通常ADV離脱で自動解除)、下スワイプ=メッセージウィンドウ非表示 (メニュー項目 `id=0`: `VIEW SCREEN`)、2本指タップ=4:3/16:9 即時切替。
    - 補助割り当て: ウィンドウ非表示中 (`menu_st == 4`) のタップ=非表示解除 (`○` 注入で直接復帰)、バックログ表示中 (`menu_st == 7`) のタップ=閉じる (`×` 注入で直接復帰)。
  - **960×544 ネイティブ解像度＆レイヤー別座標変換 (`runtime/renderer/display_transform.h`, `gxm_renderer.cpp`, `gl_renderer.cpp`, `sw_renderer.cpp`, `vif1_vu1.cpp`, `gs_state.cpp`)**:
    - GXM / OpenGL / Software (`--native-res`) の全バックエンドを 960×544 ネイティブ出力に対応。
    - **ADV 4:3 フィットモード**: 中央 `725.33×544` に 4:3 表示し、左右ピラーボックス (`117.33px`×2) に壁紙を表示・マスク。メニュー画面・セーブロード画面・バックログ画面・モーダル画面は ADV 16:9 が ON でも常にこの 4:3 従来表示を維持。
    - **ADV 16:9 モード**: 通常 ADV (`SceneMode::AdvNormal` / `AdvHideWindow`) のみ、ペインターズアルゴリズム描画順に基づく `is_adv_wide_bg_layer`（メッセージウィンドウ装飾枠先頭 `x=[31..141], y=[317.3..335.1]` または半透明背景 `x=[38..602], y=[337.8..438.6]` の描画開始までを背景層と判定、画面外黒帯マスク・全画面フェードも 16:9 維持）により、通常背景・イベント絵下部・ADV 内イベントバトルの画面下部タイルを含め背景・立ち絵層のみ中央基準 `960×672` へ拡大（通常テキスト表示中の十字キー上下で `±64px` 相当をスクロール可能）、メッセージウィンドウ・顔アイコン・テキストは現状位置を維持。
    - **バトル真のワイドスクリーンハック（常時 ON）**: ADV の 16:9 オプションに関係なく常時有効。ビューポート幅 `848×448`・`hle_battle_draw_map` (64 列タイル拡張)・H3D 2D 描画関数群の CPU 側 X カリング定数 (`0x003AADB0..0x003AAE8C`: `640.0f -> 848.0f`)・フレーム末尾の右端黒帯マスク (`0x003AAD74/78`: `[640..740] -> [848..948]`)・`Vif1Vu1` 64px カラムシザーバイパス・`GsState` `SCISSOR` (`x1 >= 639 -> 847`) を連動させて 960×544 へ描画。実ゲームバトル画面 (VSync #4298) にて右端黒帯なし・元アスペクト比維持での全画面描画を視覚確認済み。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `app_config_and_ui_controller` / `adv_touch_gestures` / `display_transform_and_wallpaper` の 3 スイートを追加し、`./scripts/build-linux.sh` にて全 19 スイート PASS (`0.22 sec`)。
    - Linux 実ゲーム (`--native-res --renderer sw --auto-input`) にて 960×544 のタイトル画面・ADV 4:3（壁紙付き）・ADV 16:9（背景拡大＋UI 固定）の PNG 出力を視覚確認済み。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` のビルド成功を確認。
- **ADV 16:9 モード中に一瞬だけ 4:3 に戻る不具合の修正**:
  - **原因特定**:
    1. **ADV スクリプト一時遷移ステートでの `SceneMode::Other` 落下 (`runtime/src/hle_ps2sdk.cpp`)**: `SLPM_659.04` の `func_0013c640` (`0x002e2bac` `sub_st` 49 エントリジャンプテーブル) の解析および Linux 5,000〜15,000 フレーム実測により、従来の `detect_game_scene()` が `main_st == 0 && sub_st == 2`（テキスト入力待ち）のみを `SceneMode::AdvNormal` と判定していたため、行送り (`sub_st=5 → 4 → 2`)、フェード/ワイプ (`sub_st=3, 10, 11`)、立ち絵演出 (`sub_st=6, 7, 8`)、タイマーウェイト (`sub_st=13, 14`)、スクリプトコマンド実行 (`sub_st=1`)、イベント切替 (`sub_st=0`)、およびバトル直後の ADV フェードインのたびに毎回 `SceneMode::Other` (4:3＋壁紙) へ落ちていたことを特定。
    2. **フレーム境界での `DisplayConfig` 1 フレームズレ (`gxm_renderer.cpp`, `sw_renderer.cpp`, `gl_renderer.cpp`)**: `hle_vsync()` が現フレームの `end_frame()` 完了前に `set_display_config()` を更新するため、`draw_triangles()`（前フレーム設定）と `end_frame()` の壁紙マスク（新フレーム設定）が 1 フレーム食い違うケースが存在した。
  - **実装内容**:
    - **`detect_game_scene()` の ADV 本編継続トラッキング (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`)**: タイトル画面 (`sub_st=19`) や OP ムービー (`sub_st=17`)・起動ロゴ (`menu_obj == 0`) を確実に 4:3 固定に保ちつつ、ADV 本編アンカー状態 (`sub_st=2, 4, 5, 6, 7, 8, 45` / `menu_st=4`) に入った後は、一時的な ADV 進行・演出ステート (`sub_st=0, 1, 3, 10, 11, 12, 13, 14, 25, 40`)、モーダル復帰、およびバトル直後の ADV フェードインを通して `SceneMode::AdvNormal` (16:9) を維持するよう修正。
    - **フレーム内 `DisplayConfig` スナップショット (`runtime/vita/gxm_renderer.cpp`, `runtime/renderer/sw_renderer.cpp`, `runtime/renderer/gl_renderer.cpp`)**: `frame_disp_cfg_` を導入し、同一フレーム内の頂点変換とピラーボックス壁紙判定が常に一致するよう統一。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `adv_scene_detection_continuity`（ロゴ→OP→タイトル→ADV 開始→全一時ステート継続→メニュー/バックログ/選択肢→バトル→ADV 復帰→タイトル戻り）を追加し、`./scripts/build-linux.sh` にて全 20 スイート PASS (`0.24 sec`)。
    - Linux 実ゲーム 15,000 フレーム状態遷移トレースにて、ADV 本編開始 (`VSync #764`) 以降、バトル区間を除き `SceneMode::Other` (4:3) への落下が 0 回であることを確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認。
- **ADV 16:9 時のキャラクター立ち絵 4:3 維持 ＆ ADV 内イベントバトルの真のワイドスクリーン化**:
  - **ゲーム内部構造の解析 (`SLPM_659.04`)**:
    - **キャラクター立ち絵クラス**: vtable `0x003a7c28`（`Init=0x0017e340` → `func_0017ead8`: 左右 `-161`/`+159`・レイヤー `2`/`5` 設定、`Draw=0x0017e670`: 立ち絵本体 `func_00132ae8`・表情差分 `func_00187af8`・画面揺れ処理）が立ち絵専用クラスであり、背景・イベント CG とは完全に独立して描画されること、また H3D 2D 描画 (`func_0011cf30` / `func_0011c958` → `func_0010e18c`) がカレント Z グローバル `0x00518948` をそのまま DMA 頂点の `pos[2]` に書き込んでいることを特定。
    - **ADV 内イベントバトル**: ADV スクリプト (`func_0013bd20`) から起動されるイベントバトル (`func_001b1aa8` / `func_001b1ca0`) が本番バトルと同じバトルエンジン（`0x00343420` のマネージャ、`vp+20 == 480` のビューポート、`func_001c2038` タイルマップ描画）を使用しつつ、本番バトルフラグ `0x00299c44` (`in_battle`) が `0` のまま動作していることを特定。
  - **実装内容**:
    - **立ち絵 4:3 維持 (`runtime/src/hle_ps2sdk.cpp`, `runtime/gs/gs_state.cpp`, `runtime/renderer/display_transform.h`, `sw_renderer.cpp`, `gl_renderer.cpp`)**: `0x0017e670` (`hle_adv_draw_stand`) を HLE ラップして描画中のみ `0x00518948` に `+256.0f` タグを付与（終了時に H3D 自動増分を保ったまま `-256.0f` 復元）。`GsState::submit_vu1_2d_strip()` / `submit_vu1_sprite()` で `pos[2] >= 128.0f` を検出して負のセンチネル Z (`-1.0f`) を設定し、`is_adv_wide_bg_layer()` が `verts[0].z < 0.0f` を常に 4:3 レイヤーへ分類（`AdvNormal` / `AdvHideWindow`・縦スクロール中も立ち絵は 4:3 固定、背景・イベント CG のみ 16:9 拡大＆スクロール）。
    - **ADV 内イベントバトル真のワイドスクリーン（常時 16:9・案 A） (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/include/hle.h`, `runtime/src/hle_battle_wide.cpp`, `runtime/src/hle_ps2sdk.cpp`, `runtime/renderer/display_transform.h`)**: `hle_battle_draw_map` (`0x001c2038`) から `hle_notify_event_battle_map_drawn()` を呼び出し、`in_battle == 0 && vp+20 == 480`（304px 装備プレビュー除外）を検知した第 1 フレーム目から `vp` 幅 `848`・H3D カリング定数 `848.0f`・VIF1/GS シザーを即座に拡張。`DisplayConfig::event_battle_active` を導入し、ADV 表示モードが `4:3` でもイベントバトル層は `848×448 → 960×544` の真のワイドスクリーン（壁紙なし・D-Pad 縦スクロール無効）、上に重なる ADV メッセージウィンドウ・顔アイコン・立ち絵は 4:3 中央フィットで合成するよう実装。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `adv_stand_4_3_and_event_battle_wide`（立ち絵 Z タグ伝播・`AdvNormal`/`AdvHideWindow` での 4:3 維持・背景 16:9 縦スクロール分離・4:3 設定下でのイベントバトル真のワイドスクリーン＆UI 4:3 合成・304px プレビュー除外）を追加し、`./scripts/build-linux.sh` にて全 21 スイート PASS (`0.27 sec`)。
    - Linux 実ゲーム (`adv_display_mode=0` 4:3 設定, `--native-res --renderer sw --auto-input`) にて、通常 ADV (`VSync #2000`: 4:3＋壁紙) からイベントバトル (`VSync #4750`: 848×448 → 960×544 真のワイドスクリーン＋4:3 メッセージウィンドウ合成、右端切れなし) への正常描画を PNG キャプチャで視覚確認済み。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルドを実施。
- **ADV 16:9 復帰時の一瞬 4:3 化・立ち絵変化時の一瞬暗転・Vita 実機 OOM クラッシュの修正**:
  - **原因特定**:
    1. **バックログ／START メニュー復帰時の一瞬 4:3 化 (`runtime/src/hle_ps2sdk.cpp`, `runtime/vu/vif1_vu1.cpp`)**:
       - START メニューを閉じた直後、`menu_st` (`menu_obj+34`) は `0` になる一方、`main_st` (`0x002e2ba8`) が約 9 フレーム間 `4`（メニュー閉じ〜ADV 復帰状態）を経由するが、`detect_game_scene()` が `main_st == 4` を `else` 節 (`SceneMode::Other` = 4:3＋壁紙) へ落としていた。
       - また、バックログ (`menu_st == 7 -> 0`, `main_st == 0`) やメニューを閉じた際、`set_display_config()` が描画完了後の `hle_vsync()` でしか呼ばれないため、復帰直後の 1 フレームが常に旧 `frame_disp_cfg_` (`AdvModal` = 4:3) で変換・描画されていた。
    2. **立ち絵の表情・ポーズ変化時の一瞬暗転 (`runtime/vita/gxm_renderer.cpp`, `runtime/renderer/sw_renderer.cpp`, `runtime/renderer/gl_renderer.cpp`)**:
       - 実ゲームトレースにより、立ち絵の登場・表情変化・ポーズ変化 (`sub_st = 6, 7, 8`) やメニュー起動 (`vsync=1803..1804`) における `ALLPAC.MRG` 読み込み時に、ゲーム本体が描画コマンド 0 件 (`ddraws == 0`) のまま `sceGsSyncV(0)` / `ADXM_WaitVsync()` を 1〜2 フレーム呼んでいることを特定。
       - PS2 実機では描画なし VSync で画面はクリアされず直前フレームが維持されるが、各レンダラが無条件に黒クリア＋スワップを行っていたため毎回 1〜2 フレーム暗転していた。
    3. **Vita 実機途中クラッシュ (`psp2core-1795964032-0x00007331e7-eboot.bin.psp2dmp`, `runtime/vita/gxm_renderer.cpp`)**:
       - コアダンプのメモリ・レジスタ解析により、`bfe_dma_worker` (Core 2) 上の `GsState::ensure_texture_uploaded()` → `GxmRenderer::upload_texture()` 内の `pkt.upload_pixels.resize()` が `std::bad_alloc` (`abort()`) で終了していたことを特定。
       - 48 MiB テクスチャアリーナ満杯リセット直後のフレーム (`packets[1]`, 129 枚・7.85 MiB) で `upload_pixels` が倍増再確保 (`15.7 MiB` 連続確保) を試みた際、他 2 スロット (`packets[0].cap = 12.64 MiB`, `packets[2].cap = 10.50 MiB`) が過去ピーク容量を `clear()` のみで保持し続けていたため 96 MiB newlib ヒープが枯渇・断片化していた。
  - **実装内容**:
    - **16:9 復帰の一瞬 4:3 化解消 (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `runtime/vu/vif1_vu1.cpp`)**: `detect_game_scene()` に `main_st == 4` の ADV 継続判定を追加。さらに `hle_sync_display_config_before_draw()` を導入し、フレーム最初の DMA Ch.1/Ch.2 キック直前（Core 0 上・ゲームロジック更新直後）に `DisplayConfig` を同期することで 0 フレーム遅延で最新シーンへ切替。
    - **空 VSync フレーム暗転防止 (`runtime/vita/gxm_renderer.cpp`, `runtime/renderer/sw_renderer.cpp`, `runtime/renderer/gl_renderer.cpp`)**: `GxmFramePacket::has_game_draws` と全 3 バックエンドでの遅延クリア・直前フレーム維持を導入し、描画 0 件の VSync フレームではテクスチャアップロードのみ処理して黒クリア＆スワップを行わず表示を維持（`prev_valid_` も保護）。
    - **チャンク式テクスチャステージング (`runtime/vita/gxm_renderer.cpp`)**: `GxmFramePacket::upload_pixels` の巨大単一 `std::vector<uint32_t>` を `GxmPixelStaging`（256 KiB 固定チャンク＋大型テクスチャ用一時ブロック、`new (std::nothrow)` で例外クラッシュ完全防止、フレーム終了時に 1 MiB 超の余剰チャンクおよび大型ブロック・動画終了後の `movie_yuv`/`movie_rgba`・肥大 `uploads` を即解放）へ刷新。
  - **検証結果**:
    - `tests/cpu_tests.cpp` の `adv_scene_detection_continuity` に `main_st == 4` 復帰検証を追加し、新規 `empty_vsync_frame_preserves_display` を追加。`./scripts/build-linux.sh` にて全 22 スイート PASS (`0.32 sec`)、Linux 実ゲーム 1,200 フレーム回帰確認を通過。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **立ち絵変化時の暗転（根本原因）・立ち絵 4:3 維持の伝播欠落・バトル PAUSE ＆敵 HP ゲージ配置の修正**:
  - **原因特定**:
    1. **立ち絵の表情・ポーズ変化時の画面全体暗転 (`SLPM_659.04`: `func_0017e960` → `func_00139f58` → `func_0016d230`)**:
       - 立ち絵の表情・ポーズ変更関数 (`func_0017e960`) が、クロスフェード演出用関数 `func_00139f58(30)`（ゲーム全体でここ 1 箇所のみから呼ばれる）を呼び出していた。
       - `func_00139f58` は `func_0016d230` で現在の画面を H3D オフスクリーンターゲット 4 (`func_0010b558(4)`) へレンダリングし、その VRAM テクスチャを新立ち絵の上から `alpha=255 → 0` でフェードアウトさせていたが、オフスクリーン Render-to-VRAM-Texture が未実装のためターゲット 4 は常に真っ黒 (`0x00000000`) であり、表情・ポーズ変化のたびに真っ黒な全画面テクスチャが被さって暗転していた（なおゲーム本体自身もスキップ中 `0x002e2904 != 0` は `func_00139f58` の先頭で即 `return` してスキップする仕様）。
    2. **ADV 16:9 時に立ち絵が 16:9 拡大されて見切れる不具合 (`SLPM_659.04`: `func_001042a0` / `func_00104aa8`)**:
       - `hle_adv_draw_stand` (`0x0017e670`) は正しく `0x00518948` (`kH3dCurZAddr`) に `+256.0f` を設定し H3D レンダーキューの `verts[i].z` にも `256.5f` が格納されていたが、キューから VU1 DMA 頂点を構築する `func_001042a0`（およびズーム版 `func_00104aa8`）が `sp+8` (`pos[2]`) へ毎回ハードコード `0.0f` を書き込んで `verts[i].z` を潰していたため、`GsState` へ立ち絵タグが一度も到達していなかった。
    3. **バトル PAUSE フィルタの左寄り ＆ `PAUSE` 文字位置**:
       - バトル真のワイドスクリーン (`848×448`) に対し、PAUSE の半透明黒フィルタが `[0..640] × [0..448]` のまま描画され、`PAUSE` テクスチャ (`100×40`) も 640 幅中央の `[270..370] × [220..260]` に固定されていた。
    4. **バトル敵 HP ゲージの位置 (`SLPM_659.04`: `func_0019fd90` / `func_0019fb30`)**:
       - ゲージ初期化 (`func_0019fd90`) および位置更新 (`func_0019fb30`) が味方側を `X=4`、敵側を 640 幅右端基準の `X=452`（幅 `184`、右端 `636`、右マージン `4px`）に固定していたため、848 幅では画面中央寄りに浮いていた。
  - **実装内容**:
    - **立ち絵変化時の暗転解消 (`runtime/src/hle_ps2sdk.cpp`, `runtime/vita/gxm_renderer.cpp`)**: `0x00139f58` (`hle_adv_stand_crossfade_noop`) をゲーム自身のスキップ時と同一の即 `return` にフックし、真っ黒なオフスクリーン全画面クロスフェードの生成を防止。併せて `GxmRenderer` のテクスチャアリーナ自動リセット閾値を 75% → 65% に引き下げてフレーム途中の満杯リセットを予防。
    - **立ち絵 4:3 維持タグ伝播の修復 (`runtime/src/hle_ps2sdk.cpp`)**: `0x001042a0` (`hle_h3d_submit_quad`) および `0x00104aa8` (`hle_h3d_submit_quad_zoom`) で `verts[0].z >= 128.0f` を検出した場合のみ `0x001f22f0` (`hle_h3d_emit_vtx`) を一時フックし、VU1 DMA 頂点の `pos[2]` に `256.0f` を伝播（立ち絵以外の描画では `0x001f22f0` オーバーヘッドゼロ）。
    - **バトル PAUSE フィルタ全画面化 ＆ 中央配置 (`runtime/gs/gs_state.cpp`, `runtime/src/hle_ps2sdk.cpp`)**: `GsState` に `expand_battle_fullscreen_quad()` を追加し、バトルワイド有効時の非テクスチャ全画面矩形 `[0..640] × [0..448]`（PAUSE 暗転フィルタおよび類似の全画面フェード・フラッシュ・クリア）を自動的に `848px` 全幅へ拡張。`hle_h3d_submit_quad` にてバトルワイド有効時の `PAUSE` スプライト `[270..370] × [220..260]` を `+104.0f`（`[374..474]`, 848 中央 `424`）へシフト。
    - **敵 HP/HG/FC ゲージ右寄せ (`runtime/src/hle_ps2sdk.cpp`)**: `0x0019fd90` (`hle_battle_init_gauge_pos`) および `0x0019fb30` (`hle_battle_set_gauge_pos`) をフックし、敵ゲージ基準 `X=452` を `660` (`452 + 208`) へシフトすることで、全敵ゲージ（枠・アイコン・機体名・HP/HG バー・FC ランプ一体）を画面右端 `[660..844]`（右マージン `4px`、味方ゲージと完全左右対称）に配置。
  - **検証結果**:
    - Linux 実ゲーム 960×544 PNG キャプチャにて、ADV 16:9 立ち絵シーン (`VSync #2760`) で背景のみ 16:9・立ち絵 4:3（頭見切れなし）、バトル PAUSE 画面 (`VSync #7215`) で暗転フィルタ全画面適用・`PAUSE` 中央配置・敵 HP ゲージ右端整列を視覚確認済み。
    - `tests/cpu_tests.cpp` に `battle_pause_filter_widescreen_expansion` を追加し、`./scripts/translate.sh` → `./scripts/build-linux.sh` にて全 23 スイート PASS (`0.33 sec`)。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認。
  - **追補修正（立ち絵 Z タグ参照先および ADV クロスフェード残存経路の修正）**:
    - **立ち絵 4:3 維持 (`hle_h3d_emit_vtx` @ `0x001f22f0`)**: `func_001f22f0` が DMA 頂点 `pos[2]` に書き込む値がスタック頂点 `vtx_ptr+8` ではなく DMA ビルダー構造体 **`dma_obj+36` (`$a0+36`)** であったことを逆アセンブル解析で特定し、`dma_obj+36` を一時的に `256.0f` へ書き換えて復元するよう修正。Linux 実画面 (`VSync #4950`, 960×544, ADV 16:9) にて背景のみ 16:9・立ち絵 4:3（頭見切れなし・メッセージウィンドウと同スケール）を視覚確認。
    - **立ち絵変化時の暗転 (`0x00139d58`, `0x00139e58`, `0x00139f58`)**: vtable `0x003a6428` の `Draw` (`func_0014e500`) のジャンプテーブル (`0x003AF340`) を解析し、前回抑止した `func_00139f58` (`mode 9`) と同一のオフスクリーン黒クロスフェード (`L_0014e944`: `tex_id=1` を `alpha=256→0` で全画面描画) を実行する `func_00139e58` (`mode 9`, `func_0013cf18` ADV スクリプト直結) および `func_00139d58` (`mode 1`) も同様に `hle_adv_stand_crossfade_noop` で抑止。
    - `./scripts/translate.sh` → `./scripts/build-linux.sh` (全 23 スイート PASS) → `./scripts/build-vita.sh` (`build/vita/baldrforce-vita.vpk`, 4.6M) を確認済み。
- **デグレード修正（セーブデータロード不可・バトル後武器成長画面の 16:9 化）**:
  - **原因特定**:
    1. **セーブデータをロードできない (`0x00139d58`)**: 直前の修正で `0x00139d58` / `0x00139e58` / `0x00139f58` を丸ごと no-op 化していたが、`func_00139d58` は先頭にスキップ判定を持たず内部で `*(uint32_t*)(0x002e2904)`（遷移管理オブジェクト）の仮想メソッド `+40`（完了コールバック）を呼び出していたため、セーブデータロード時の画面遷移コールバックが発火しなくなっていた。
    2. **バトル終了後の武器の成長画面が 16:9 化して見切れる (`detect_game_scene`)**: バトル終了直後の武器成長画面 (`func_0013bd20` → `vtable 0x003a6950`) は `main_st = 0` (`0x002e2ba8`), `sub_st = 1` (`0x002e2bac`) で動作するが、`detect_game_scene()` がバトル中 (`in_battle != 0`) も `g_in_adv_story = true` を保持し続けていたため、バトル終了直後の `sub_st = 1` が ADV 過渡状態 (`is_adv_story_transient_sub`) と誤判定され `SceneMode::AdvNormal` (16:9) になっていた。
  - **修正内容**:
    - **ロード復旧 ＆ 立ち絵暗転抑止の両立 (`runtime/src/hle_ps2sdk.cpp`)**: `0x00139d58` / `0x00139e58` / `0x00139f58` の no-op フックをすべて撤廃し、代わりにトランジション描画メソッド `0x0014e500` (`hle_adv_transition_draw`) のみをフック。未実装の黒オフスクリーンテクスチャ (`tex_id=1`) を描く `state == 0 && (mode == 1u || mode == 9u)` のときだけ、ゲーム自身の演出スキップ経路 (`L_0014e57c`) と同一の `obj+20 = 256u; obj+34 = 1u;` を書き込んで即 `return` することで、ロード遷移やコールバックを一切壊さず立ち絵変化時の暗転のみを抑止。
    - **武器成長画面の 4:3 維持 (`runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**: `detect_game_scene()` で `in_battle != 0u` のときに `g_in_adv_story = false` へリセットするよう修正。バトル終了直後の `main_st = 0, sub_st = 1`（武器成長・リザルト画面）は確実に `SceneMode::Other` (4:3 固定) を維持し、次の ADV 会話アンカー (`sub_st = 2/4/5/6/7/8`) で自動的に 16:9 へ復帰する。
  - **検証結果**:
    - `tests/cpu_tests.cpp` の `adv_scene_detection_continuity` にバトル終了後の武器成長画面 (`main_st=0, sub_st=1` → `Other`) および ADV 復帰 (`sub_st=4` → `AdvNormal`) の検証を追加。
    - `./scripts/translate.sh` → `./scripts/build-linux.sh` にて全 23 スイート PASS (`0.32 sec`)、Linux 起動確認を通過。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認。
  - **追補修正（立ち絵の表情・ポーズ変化時の 1 フレームちらつき解消）**:
    - **原因特定**: 実機 `boot.log`（立ち絵変化タイミングの `VSync #1150, #1360, #1500` で `cmds` が急減）および `func_00139e58` / `func_00139f58` の解析により、`0x00139e58`（立ち絵出現・消去）と `0x00139f58`（表情・ポーズ変更）の末尾で呼ばれる `func_0011d670() -> func_0016cf68(mgr) -> func_0011d760()` が「トランジション (`mgr+48`) とメッセージウィンドウ等の UI レイヤーのみ（背景・立ち絵なし）」で 1 フレーム出力していたことを特定。`hle_adv_transition_draw` (`0x0014e500`) が `mgr+48` の黒キャプチャ描画をスキップした結果、背景・立ち絵が抜けた 1 フレームが画面に出てちらついていた。
    - **修正内容 (`runtime/src/hle_ps2sdk.cpp`)**: セーブデータロード遷移とは無関係で先頭に `*(0x002e2904) != 0` の早期リターンを持つ **`0x00139e58` と `0x00139f58` のみ** `hle_adv_stand_crossfade_noop` でスキップし、`func_0011d670() -> func_0016cf68() -> func_0011d760()` の欠落 1 フレーム出力を完全防止。ロード遷移コールバック (`vtable[+40]`) を担う **`0x00139d58` はフックせず維持**し、併せて `0x0014e500` (`hle_adv_transition_draw`) も維持。
    - **検証結果**: `./scripts/translate.sh`（`0x00139e58`/`0x00139f58` のみに `try_invoke_hle` 注入、`0x00139d58` は未注入を確認）→ `./scripts/build-linux.sh`（全 23 スイート PASS, `0.30 sec`）→ `./scripts/build-vita.sh`（`build/vita/baldrforce-vita.vpk` 再ビルド成功）を確認。
  - **追補修正（立ち絵の表情・ポーズ変化時の 1 フレーム暗転ちらつきの根本解消：`*(mgr + 60)` 抑止）**:
    - **原因特定**: 実機 `[FLICKER]` 調査ログにて、すべての `stand_change (0x0017e960)` 実行のちょうど 2 フレーム後 (`F#1130`, `F#1159`, `F#1391`) に描画数が 150〜240 件激減していることを捕捉。`generated/funcs_009.cpp:13937-13954` (`L_0016ce6c`) の逆アセンブル解析により、`func_0017e960`（および `func_00139d58`）が立てる **`*(mgr + 60) = 1`**（`mgr = *(0x00299c8c)`）が次フレームのメイン描画パスで `func_0011d670()` を発火させ、H3D キュー 0 に積んだ背景・立ち絵を全消去 (`func_0010b638(0)`) したうえで未実装オフスクリーンテクスチャ (`tex_id=1`＝真っ黒) 1 枚に差し替えていたことを特定。
    - **修正内容 (`runtime/src/hle_ps2sdk.cpp`)**: `clear_adv_capture_swap_flag()` を追加し、`hle_adv_stand_change` (`0x0017e960`) および `hle_adv_trans_d58` (`0x00139d58`) が元の処理（セーブデータロード遷移コールバック等を含む）を完了した直後に `*(mgr + 60) = 0` へクリアするよう修正。あわせて `[FLICKER]` 調査用ログを撤去。
    - **検証結果**: `./scripts/translate.sh` → `./scripts/build-linux.sh`（全 23 スイート PASS, `0.31 sec`）→ `./scripts/build-vita.sh`（`build/vita/baldrforce-vita.vpk` 再ビルド成功）を確認。
- **バトル開始演出「OPEN COMBAT」の中央寄せ修正 (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **原因特定 (`SLPM_659.04`: `func_001a2210` / `func_001a0f28`)**:
    - バトル開始演出の生成関数 `func_001a2210`（`Bmp\BatParts\OpenCombat.grp` をロード）が、`func_001a0f28(tex, prio, x, y, rect)` を 3 回呼び出して、メインバナー (`640×116`, `x=0, y=182`)・上スクロールテロップ (`1052×12`, `x=320, y=100`)・下スクロールテロップ (`1052×12`, `x=-732, y=380`) を 640px 幅基準（中心 `320`）で生成していたため、848px 真のワイドスクリーンでは全体が 104px 左寄せになっていた。
  - **修正内容**:
    - `0x001a2210` (`hle_battle_open_combat_create`) をフックし、実行中のみ `0x001a0f28` (`hle_battle_open_combat_sprite`) を一時フックして第 3 引数 `x` (`$a2`) に `+104px` (`(848 - 640) / 2`, 符号拡張) を加算（メインバナー `[104..744]`・上テロップ `424`・下テロップ `-628`、中心 `424` = `848 / 2` に整列）。
    - `tests/cpu_tests.cpp` に `battle_open_combat_centering` を追加。
  - **検証結果**:
    - `./scripts/translate.sh`（`0x001a2210`/`0x001a0f28` への HLE ガード注入確認）→ `./scripts/build-linux.sh`（全 24 スイート PASS）→ Linux 実ゲーム 960×544 PNG キャプチャ (`VSync #7905`, `#7920`) にて「OPEN COMBAT」メインバナーおよび上下スクロールテロップが左右対称の中央配置でクリッピングなく描画されることを視覚確認済み。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **プレイ中クラッシュ (`psp2core-1796308802-0x000007256b-eboot.bin.psp2dmp`) 解析 ＆ 類似ヒープ肥大化防止ハードニング (`runtime/gs/gs_state.cpp`, `runtime/vita/gxm_renderer.cpp`)**:
  - **原因特定**:
    - コアダンプのレジスタ・スタック・`GxmFramePacket` メモリダンプ (`0x81c08b94`/`0x81c08be0`/`0x81c08c2c`) を解析し、メインスレッド (`BFEV00001`) の `GxmRenderer::end_frame()` → `emit_wallpaper_and_overlay_to_packet()` → `upload_texture(wp_tex_key_=0xBEEF000000010001, 960×544)` で旧 `std::vector<uint32_t> upload_pixels` (`size=6.02 MiB`, `cap=8.00 MiB`) が倍増再確保 (`0x00c08000` = `12.03 MiB`) を試みて `std::bad_alloc` (`abort()`) で終了していたことを特定。
    - 実機で実行されていた `ux0:/app/BFEV00001/eboot.bin` は `GxmPixelStaging` 導入前の旧ビルドであり、3 スロット合計 `36.22 MiB` (`15.20 + 8.00 + 13.02 MiB`) の `upload_pixels` と `movie_yuv` 3 スロット分が未解放のまま 96 MiB newlib ヒープを圧迫・断片化していた（直接原因自体は現行の `GxmPixelStaging` で解消済み）。
  - **類似見直し・修正内容**:
    - **`GsState::PendingHwregSlot::buf` の高水位保持防止 (`runtime/gs/gs_state.cpp`)**: 64 スロットの `PendingHwregSlot::buf` が `clear()` のみで capacity を解放していなかったため、`release_slot_buf()` を導入してスロット破棄・フラッシュ時に 64 KiB 超のバッファをヒープへ返却するよう改善。
    - **`GxmFramePacket::cmds` の肥大化ガード (`runtime/vita/gxm_renderer.cpp`)**: `end_frame()` での次パケット初期化時に `cmds.capacity() > 4096u` であれば解放して `reserve(1024u)` へ戻すガードを追加。
  - **検証結果**:
    - `./scripts/build-linux.sh` にて全単体テスト (`cpu_tests`) PASS (`0.34 sec`)、および `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ADV パート機能追加（×ボタン巻き戻し・Lボタンバックログ開閉・□ボタンバックログジャンプ＋確認ダイアログ）**:
  - **ゲーム内部構造の解析 (`SLPM_659.04`)**:
    - バックログ UI クラス (`*(0x002e2914)`, vtable `0x003a6dc8`, `func_00165890`) にて総件数が `+1092`、選択中行オブジェクトが `+1072`、選択中行インデックスが `*(+1072) + 28` (`0`=最新 〜 `count-1`=最古、`256`=「戻る」ボタン) であり、バックログ画面内で `□` および `L1` が未使用であることを特定。
    - ゲーム本体のインメモリ・スナップショットスロット `998`（`func_00183308` でシリアライズされる `0x00560450` 10,136 B ＋ スクリプト変数 `0x002f3e70 -> 0x00562be8` 51,124 B ＋ バトル/ステータス `0x0025a088 -> 0x0056f3a0` 10,668 B = 計 71,928 B）および正規復元関数 `func_0013b7b8(998)`・セリフ追加関数 `func_0013ae90`・バックログ全クリア関数 `func_0013af58` / `func_0013b150` を特定。
  - **実装内容**:
    - **スナップショット履歴管理 (`runtime/include/adv_rewind.h`, `runtime/src/adv_rewind.cpp`, `CMakeLists.txt`)**: `AdvRewindManager`（最大 100 件リングバッファ ≒ 約 7 MiB）を実装。`0x0013ae90` フックでフレーム境界での遅延スナップショット取得 (`schedule_capture` / `flush_pending_capture`) を行い、`0x0013af58` / `0x0013b150` フックおよびバトル遷移で安全に履歴クリア。復元時はバックログ UI (`0x002e2914`)・選択肢 UI (`0x002e2910`)・トランジション (`0x002e2904`) を `vtable[+20]`/`[+40]` で正規クローズした上でスロット `998` へ展開して `func_0013b7b8(998)` を呼び出し、復元先までのバックログ履歴を再構築して連続巻き戻し・再ジャンプに対応。
    - **ジャンプ確認ダイアログ UI (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/renderer/overlay_ui.h/.cpp`, `sw_renderer.cpp`, `gl_renderer.cpp`, `gxm_renderer.cpp`)**: 十字キーで `OK` / `CANCEL` を選択し `○` で確定・`×` でキャンセルする確認ダイアログ (`OverlayUiCanvas::render_confirm`) を全 3 レンダラ共通で実装。
    - **ボタン入力連携 (`runtime/src/hle_ps2sdk.cpp`)**: 通常 ADV 中の `×`（オート/スキップ解除＋1 行巻き戻し）、選択肢表示中の `×`（1 行巻き戻し、`L` は無効）、通常 ADV 中の `L1`（ネイティブバックログ直接起動）、バックログ表示中の `L1`（トグル閉じ）および `□`（選択中シーンへのジャンプ確認ダイアログ起動）を実装。復元遷移 (`main_st == 8 / 9`) 中の 16:9 継続と入力ガードも追加。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `adv_rewind_and_backlog_jump`（リングバッファ上限・選択インデックス取得・選択肢検出・スロット `998` 復元＆バックログ再構築・確認ダイアログ操作＆描画・`main_st == 8/9` 継続）を追加し、`./scripts/translate.sh` → `./scripts/build-linux.sh` にて全 25 スイート PASS。
    - Linux 実ゲーム 960×544 PNG キャプチャにて、`×` 巻き戻し・`L` バックログ開閉・`□` 確認ダイアログ表示・`○` バックログジャンプ（該当セリフ＋ボイス再生＋バックログ件数完全一致）を視覚確認済み。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ADV ボイス継続再生機能（次のボイスが再生されるまで継続）＆オーバーレイメニュー設定対応**:
  - **ゲーム内部構造の解析 (`SLPM_659.04`)**:
    - キャラボイス専用 ADXT ハンドル `*(0x002590E8)` の制御経路を解析し、外部向けボイス停止関数 `func_0011c3f8`（→ `func_00111608` → `func_00111350` → `ADXT_Stop` ＋ `*(uint16_t*)0x00515B60 = 0`）の全 5 箇所の呼び出し元を特定：
      - メッセージウィンドウのテキスト送り・クリア: `0x0018550c` (`func_001854b8`), `0x00185584` (`func_00185530`), `0x00186810` (`func_001867e0`)
      - シーン終了・ロード・タイトル戻り・バトル遷移: `0x00138be0`
      - バックログ画面クローズ: `0x00166274`
    - 次のボイスが開始される際は `func_00111480`（先頭で直接 `func_00111350` / `ADXT_Stop` 実行）および `func_001115a0`（`ADXT_StartMem`）を経由して確実に新ボイスへ切り替わり、再生終了時は `func_00111640` が `ADXT_GetStat == 5 (PLAYEND)` を検知して `*(uint16_t*)0x00515B60` を自動で `0` に戻すことを確認。
  - **実装内容**:
    - **設定永続化・オーバーレイメニュー (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/renderer/overlay_ui.h/.cpp`, `runtime/vita/gxm_renderer.cpp`)**: `AppConfig::voice_continue`（デフォルト `false`, `config.ini` キー `voice_continue=0|1`）を追加。オーバーレイ設定メニュー（`L + R + SELECT`）を 5 項目（`kMenuH = 276`）に拡張し、`VOICE CONTINUE`（`< ON >` / `< OFF >`）の切替・トースト通知・`GxmRenderer` キャッシュキー反映を実装。
    - **ボイス停止抑止 HLE (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`)**: `0x0011c3f8` (`hle_adv_stop_voice`) をフックし、`voice_continue == true` かつ呼び出し元 `$ra` がメッセージウィンドウのテキスト送り・クリア（`0x0018550c` / `0x00185584` / `0x00186810`）のときのみボイス停止を抑止。シーン終了 (`0x00138be0`)・バックログ閉じ (`0x00166274`)・次のボイス再生時は通常通り停止・切替を実行。
  - **検証結果**:
    - `tests/cpu_tests.cpp` の `app_config_and_ui_controller` に `voice_continue` の永続化・オーバーレイメニュー操作検証を追加し、新規 `adv_voice_continue`（全呼び出し元判定・ON 時のテキスト送り継続・次ボイス切替・シーン終了/バックログ閉じ停止・OFF 時の通常停止）を追加。
    - `./scripts/translate.sh`（`0x0011c3f8` への HLE ガード注入確認）→ `./scripts/build-linux.sh`（`cpu_tests` 全 **26 / 26 スイート PASS**, `0.39 sec`）→ `./scripts/build-vita.sh`（`build/vita/baldrforce-vita.vpk`, 4.6M 再ビルド成功）を確認済み。
- **ADV 立ち絵表情変化時の顔パーツ境界線解消 ＆ バトル背景移動時ちらつき・ブロックノイズ解消**:
  - **原因特定**:
    1. **ADV 立ち絵・顔パーツの四角い境界線 (`SLPM_659.04`: `func_0017e670` / `func_00187b38`, `runtime/vita/gxm_renderer.cpp`)**:
       - 立ち絵本体および顔パーツ (`func_00187b38`) は 2 パス合成（パス 1: `PSMT4HH` マスク、`rgba=(0,0,0,127)`、`ALPHA_1(a=0,b=1,c=0,d=1)` で背景を `(1-As)` 倍し `fb.a = As` 書込 → パス 2: `PSMT8H` カラー、`rgba=(127,127,127,127)`、**`ALPHA_1(a=0,b=2,c=1,d=1)` = `Cs * DST_ALPHA + Cd`**）で描画されている。
       - しかし `GxmRenderer::select_fragment_program()` は `blend.c == 1` (`DST_ALPHA`) を区別せず `SRC_ALPHA` 加算 (`add_bi`) を使っていたため、マスク外の顔パーツ矩形余白まで加算されて四角い枠が出現していた（`can_merge` も `blend.a/c` 未比較）。
       - さらに全テクスチャで PS2 側が `CLAMP_1 = 0x5` (`WMS=CLAMP, WMT=CLAMP`) を指定し、立ち絵・顔パーツの UV が `(0.009, 0.006)–(1.006, 1.003)` と `1.0` を超えるにもかかわらず、`GxmRenderer::upload_texture_gxm()` に `SCE_GXM_TEXTURE_ADDR_CLAMP` が未設定（デフォルト `REPEAT`）だったため、端で反対側テクセルがバイリニア補間され四角い線が生じていた。
    2. **バトル移動時の背景ちらつき（線・ブロックノイズ） (`runtime/vita/gxm_renderer.cpp`, `runtime/src/hle_battle_wide.cpp`)**:
       - バトル背景床マップ (`hle_battle_draw_map` @ `0x001c2038`) は 128×128 タイルを敷き詰め、カメラ移動時に画面上下左右の端タイルが毎フレーム動的に分割・結合されて UV とサイズが変化する。
       - 30Hz→60fps 中間フレーム生成 (`GxmRenderer::build_interpolated_verts()`) がクアッド単位で UV 完全一致マッチングを行っていたため、中央タイルのみ補間移動して端タイル・新登場タイルが動かず、30Hz 周期でタイル間に隙間（線）と重なり（ブロックノイズ）が発生していた。加えて GXM の `REPEAT` モードにより 128×128 タイル境界でも線が出ていた。
  - **実装内容**:
    - **GXM / GL の `DST_ALPHA` ブレンド対応 ＆ `CLAMP` 統一 (`runtime/vita/gxm_renderer.cpp`, `runtime/renderer/gl_renderer.cpp`)**: `GxmRenderer` に 4 番目の事前パッチ済みブレンドモード `dst_alpha_add_bi` (`SCE_GXM_BLEND_FACTOR_DST_ALPHA`, `SCE_GXM_BLEND_FACTOR_ONE`) を追加し、`blend.b == 2 && blend.d == 1 && blend.c == 1` で選択するよう修正（`can_merge` の `blend.a/b/c/d` 比較も修正）。`upload_texture_gxm()` に U/V 両方の `SCE_GXM_TEXTURE_ADDR_CLAMP` を設定。`GlRenderer::set_blend()` も `glBlendFuncSeparate` で 3 ブレンドモードに統一。
    - **バトル背景床タイルの統一カメラ差分 60fps 補間 (`runtime/include/app_config.h`, `runtime/include/hle.h`, `runtime/src/hle_battle_wide.cpp`, `runtime/src/hle_ps2sdk.cpp`, `runtime/gs/gs_state.cpp`, `runtime/renderer/display_transform.h`, `runtime/vita/gxm_renderer.cpp`)**: `hle_battle_draw_map` から毎フレームのワールドカメラ座標（揺れオフセット込み）を `DisplayConfig` 経由で `GxmFramePacket` へ連携し、床タイル描画ループのみ `+512.0f` Z タグ（`GsVertex::z = -2.0f`, 立ち絵 `-1.0f` と分離）を付与。`GxmRenderer::build_interpolated_verts()` では床タイル群 (`is_battle_bg`) を個別 UV マッチングから除外し、前フレーム背景を `(alpha * bg_dx, alpha * bg_dy)`・現フレーム背景を `(-(1 - alpha) * bg_dx, -(1 - alpha) * bg_dy)` シフトして重ねることで、端タイル分割時も隙間・ブロックノイズゼロの滑らかな 60fps 背景スクロールを実現。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `adv_face_dst_alpha_and_battle_bg_tag`（2 パス `DST_ALPHA` 合成の余白漏れゼロ検証・バトル背景 `-2.0f` と立ち絵 `-1.0f` のタグ分離検証）を追加し、`./scripts/build-linux.sh` にて全 **27 / 27 スイート PASS** (`0.37 sec`)、Linux 実ゲーム 5,000 フレーム回帰 (`Draws=1,442,409 / Tris=1,491,926 / flush=0`) を通過。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.6M) の再ビルド成功を確認済み。
- **オーバーレイメニュー「兵装開発チャート」機能の実装（日本語ツリービュー・接続線・残使用回数表示）**:
  - **ゲーム内部構造の解析 (`SLPM_659.04`, `ALLPAC.MRG`, `GOTF.MRG`)**:
    - 兵装開発条件判定関数 `func_001d7054` および静的開発テーブル **`0x003BC2A0`**（全 63 兵装 × 最大 3 条件 `{ int32_t prereq_id, int32_t req_base }`、実判定は `state >= 5` かつ `usage_count >= req_base + 25`）を特定。
    - 実行時メモリ上の兵装状態配列 **`0x0025A194 + id * 72`**（`+0`: 状態 `1`=未解放/`2`=開発可能/`5`=所持済、`+1`: レベル `0..2`、`+8`: 累計使用回数）および開発中兵装 ID (`*(0x00299CD8) + 10076 == id * 3`) を特定。
    - `ALLPAC.HED` のセクタ配置式 (`((off >> 28) << 16) | (off & 0xFFFF)`) と `TOORU.WAZ` (`func_001e07a0`) の可変長レコード構造を特定し、全 63 兵装の Shift-JIS 名・近接/射撃区分 (`hdr[41]`)・消費ヒートを実行時取得。
    - `GOTF.MRG` エントリ 14 (`512×512`) / 15 (`256×256`) の `mrgd00` + `MZX0` 圧縮 4bpp テクスチャ＋16 色 CLUT パレット（黒縁取り＋アンチエイリアス本体）および `0x003B31B0` (`*(0x002E50E0)`) の 1,292 文字 Shift-JIS テーブル (`func_00163228`) を特定。
  - **実装内容**:
    - **実行時日本語フォント (`runtime/renderer/gotf_font.{h,cpp}`)**: `MZX0` デコーダと `GOTF.MRG` 小フォント（半角 `10×15`・全角 `15×15`・CLUT 縁取り付きアルファ合成）を実装（著作権データのリポジトリ同梱なし）。
    - **兵装開発チャートデータ・レイアウト管理 (`runtime/include/weapon_chart.h`, `runtime/src/weapon_chart.cpp`)**: 63 兵装の静的開発ツリー・逆引き開発先リスト・トポロジカル＆重心法 DAG 2D レイアウト（`全体`/`近接`/`射撃` タブ、他カテゴリ開発元の参照ノード対応）・ライブ EE メモリ進捗スナップショット・十字キー空間ナビゲーションを実装。
    - **オーバーレイメニュー連携・日本語ツリー描画 (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/renderer/overlay_ui.{h,cpp}`)**: オーバーレイ設定メニュー (`L1 + R1 + SELECT`) を 6 項目 (`WEAPON DEV CHART` 追加) に拡張。`920×504` フル画面級チャートにて、開発元→開発先を矢印付き直交線で接続（選択ノードの入力線を達成=緑/未達=オレンジ・出力線をシアンで太線ハイライト）、各ノードに状態・使用回数/残回数を表示し、下部詳細パネルに開発元ごとの `現在/必要回 (あと〇回)` および開発先一覧を表示。
    - **全レンダラ・HLE 統合 (`runtime/renderer/sw_renderer.cpp`, `gl_renderer.cpp`, `runtime/vita/gxm_renderer.cpp`, `runtime/src/hle_ps2sdk.cpp`, `runtime/src/main.cpp`, `CMakeLists.txt`)**: `GxmRenderer` ではハッシュキャッシュにより変更フレームのみ再描画＆閉じ時にステージングバッファを即解放。
  - **検証結果**:
    - `tests/cpu_tests.cpp` の `app_config_and_ui_controller` を 6 項目メニュー＋チャート開閉・タブ切替検証へ更新し、新規 `weapon_dev_chart_and_gotf_font`（合成 DAG 検証＋実ディスク `GOTF.MRG`/`TOORU.WAZ`/`SLPM_659.04` 読み込み＆プレビュー PNG 生成）を追加。
    - `./scripts/build-linux.sh` および `./build/linux-x86_64/cpu_tests` にて全 **28 / 28 スイート PASS**、`logs/weapon_chart_preview.png` にて日本語フォント・接続線・残回数表示・詳細パネルの正常描画を視覚確認済み。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) のビルド成功を確認済み。
- **ADV 巻き戻し／バックログジャンプ後のウィンドウ非表示 (`□` / `VIEW SCREEN` / 下スワイプ) 不具合修正**:
  - **原因特定**:
    - `AdvRewindManager::restore_by_backlog_index()` (`runtime/src/adv_rewind.cpp`) が通常のメニューロード (`L_0013c010`) と異なり `func_001398b0()` による既存シーンオブジェクト破棄を行わずに直接 `func_0013b7b8(998)` を呼んでいたため、既存の `CMessageWindow` (`0x002df8e0[0..15]`)・`CMessageBox` (`0x002df920[0..15]`)・`CMiniCharWindow` (`0x002e28b0[0..15]`)・`CMessageCursor` (`0x002df960`) がシーンマネージャに破棄されず残存したまま `main_st == 9` (`L_0013c144`) で新規インスタンスが生成され配列が上書きされていた。
    - その結果、巻き戻しまたはバックログジャンプを 1 回でも実行すると古い `CMessageWindow` が幽霊オブジェクトとして生き残り、`□` ボタン／START メニュー「画面を見る」／下スワイプで `func_0015dfb0` (`Hide`) を呼んでも新しい枠とテキストしか消えず、幽霊枠が残り続けた上に ADV 16:9 モードの `SceneMode::AdvHideWindow` 判定で 1.5 倍拡大されて画面に残る症状を引き起こしていた。
    - 加えて `detect_game_scene()` (`runtime/src/hle_ps2sdk.cpp`) が `menu_st == 4` になった直後から即座に `SceneMode::AdvHideWindow` へ切り替えていたため、非表示アニメーション中の 8 フレーム (`CMessageWindow+60 == 4`) の間も消えゆく枠が一瞬 16:9 拡大されていた。
  - **修正内容**:
    - **既存メッセージウィンドウ系の正規破棄 (`runtime/include/adv_rewind.h`, `runtime/src/adv_rewind.cpp`)**: `adv_addr` に `kMsgWinArray` / `kMsgBoxArray` / `kMsgCursorPtr` / `kMiniCharArray` を追加し、`restore_by_backlog_index()` で `func_0013b7b8(998)` を呼ぶ前に既存インスタンスの `vtable[+20]`（`CMessageWindow` は続けて `vtable[+40]` `func_0015fce8` も実行）を呼んでシーンマネージャから確実に破棄・配列を 0 クリアするよう修正。
    - **`AdvHideWindow` 遷移タイミング補正 (`runtime/src/hle_ps2sdk.cpp`)**: `detect_game_scene()` で `menu_st == 4` のとき、`kMsgWinArray[0..15]` に非表示アニメーション中 (`*(win_obj + 60) == 4`) のウィンドウが存在する間は `SceneMode::AdvNormal` を維持し、縮小完了 (`state == 5`) 後に `SceneMode::AdvHideWindow` へ遷移するよう修正。
  - **検証結果**:
    - Linux 実ゲーム（16:9 モード＋`×` 巻き戻し後に `□` ボタン押下）の PNG キャプチャにて、修正前は幽霊枠が拡大残存していた症状が、修正後は枠・テキストとも完全に非表示となり背景のみ 16:9 表示されることを視覚確認。
    - `tests/cpu_tests.cpp` の `adv_rewind_and_backlog_jump` に、復元時のメッセージウィンドウ 4 種破棄・0 クリア検証および `AdvHideWindow` アニメーション待機検証を追加。
    - `./scripts/build-linux.sh` にて全 `cpu_tests` PASS (`0.42 sec`)、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認済み。
- **バトルパート移動時の背景端の線（縦線・横線）不具合の根本修正**:
  - **原因特定**:
    1. **床タイルの `is_battle_bg` Z タグ未到達 (`runtime/src/hle_battle_wide.cpp`)**: `hle_battle_draw_map()` が 183 行で `func_0011ce28()` から読み出した Z 値を `ctx.f[20]` に退避した**後**で `kH3dCurZAddr` (`0x00518948`) に `+512.0f` を加算していたが、床タイル描画関数 `func_0010e188` / `func_0010f028` は引数 `$f14`（＝`ctx.f[20]`）を直接参照するため、床タイルの `verts[0].z` に `+512.0f` が一切付与されていなかった（実ゲーム実測で全バトルフレーム `bg_draws = 0`）。その結果、床タイルが依然として個別クアッド UV マッチングに落ち、左移動時は右端・下移動時は上端のクリップ/リサイズされるタイルのみ補間から外れて隣接タイルとの間に縦線・横線が生じていた。
    2. **カメラ座標の欠落および H3D ダブルバッファ 1 フレーム遅延 (`runtime/vita/gxm_renderer.cpp`)**: `GxmRenderer::end_frame()` が `disp_cfg_` ではなく描画開始前スナップショット `frame_disp_cfg_` から `battle_cam_*` を参照していたため `battle_cam_valid` が毎フレーム `false` になっていた。さらに実測により、H3D のダブルバッファ描画キューにより `hle_battle_draw_map()` で記録したカメラ座標は 1 フレーム後の描画に対応し、ズーム演出中はカメラ差分とスクリーン上タイル移動量が一致しないことも判明。
  - **修正内容**:
    - **床タイル Z タグ修正 (`runtime/src/hle_battle_wide.cpp`)**: `kH3dCurZAddr` ではなく `ctx.f[20].f` に直接 `+512.0f` を付与するよう修正（`func_0010e188` / `func_0010f028` へ確実に伝播し、実ゲームバトルフレームで `bg_draws = 35..48` を確認）。
    - **実頂点コンセンサスによる 60fps 背景スクロール算出 (`runtime/renderer/battle_bg_interp.h`, `runtime/vita/gxm_renderer.cpp`)**: 描画済み前/現フレームの `is_battle_bg` 床クアッド群の `(tex_key, UV, size)` 一致ペアから多数決で厳密なスクリーン空間移動量 `(bg_dx, bg_dy)` を算出する `compute_battle_bg_scroll_delta()`（`kMaxDelta = 64.0f`、ヒープ確保ゼロ）を新規実装し、`GxmRenderer::build_interpolated_verts()` に組み込んだ。H3D 1 フレーム遅延を構造的に解消し、カメラカットやズーム演出時は自動で安全にスキップする。あわせて `GxmRenderer::end_frame()` の `battle_cam_*` 参照も `disp_cfg_` 優先へ修正。
  - **検証結果**:
    - Linux 実ゲームイベントバトル区間（`VSync #4631..#4675`）の実測にて、通常スクロール全 18 フレームで `18/18`・`24/24`・`35/35` の全票一致・誤差 `0.000 px` で移動量を検出、ズーム・カメラカット区間 (`f=23..35`) は全フレーム安全に自動拒否されることを確認。
    - `tests/cpu_tests.cpp` の `adv_face_dst_alpha_and_battle_bg_tag` に左移動（右端クリップ）・下移動（上端クリップ）・ズーム拒否・カメラカット拒否の単体テストを追加し、全 **28 / 28 スイート PASS** を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ADV 顔パーツ横の黒い縦線（端数タイル UV オーバーラン）＆ イベントバトル中 L ボタンバックログ不具合の修正**:
  - **原因特定**:
    1. **ADV キャラクター顔パーツ横の黒い縦線 (`runtime/gs/gs_state.cpp`, `ALLPAC.MRG` 顔パーツ `*_00.BMP`)**:
       - `ALLPAC.MRG` の全 1,297 顔パーツを解析し、64×64 タイル分割された端数タイル（例：`GOND1-1_00.BMP` `80×112` の `rem_w=16, rem_h=48`）のうち **1,226 件** で、有効領域外 (`x >= rem_w`, `y >= rem_h`) の `PSMT4HH` マスクに不透明 (`As=1.0`) パディングデータが残存していることを特定（カラーは黒 `(0,0,0)`）。
       - H3D は PS2 GS の整数座標ラスタライズ前提で `u = [0.5625 .. W + 0.375]`, `v = [0.375 .. H + 0.1875]` を送信しているが、現代 GPU（GXM/OpenGL）の半整数座標ラスタライズ＋960×544 拡大では右端・下端ピクセルの UV がテクセル `W-1` 中心 (`W-0.5`) を約 `+0.375` 超過し、ハードウェア `CLAMP` の効かない `W < 64` の端数タイルで隣接パディング `x=W` (`As=1.0`) を約 37.5% バイリニア補間して背景を `0.625` 倍に暗くする黒い縦線（添付画像 `x=352` の実測比率 `0.614..0.644` と一致）が生じていた。
    2. **ADV イベントバトルシーンでの L ボタン非バックログ挙動 (`runtime/src/hle_ps2sdk.cpp`)**:
       - イベントバトル中でも `scene == SceneMode::AdvNormal` かつバックログボタン (`menu_obj` id=3) が有効であるにもかかわらず、`hle_scePadRead()` の L1 バックログ起動ブロック全体が `scene == SceneMode::AdvNormal && !ev_battle` でガードされていたため、L1 がネイティブバックログを起動せずゲーム本来の L1 処理へ素通りしていた。
  - **修正内容**:
    - **立ち絵・顔パーツ端数タイル UV クランプ (`runtime/gs/gs_state.cpp`)**: `clamp_stand_fractional_uvs()` を追加し、`submit_vu1_2d_strip()` / `submit_vu1_sprite()` の `tme && fst && is_stand_tag` 描画において端数タイル (`1 <= floor(max_u_px + 0.5) < tw` または `th`) の右端・下端 UV 上限を `(edge - 0.5) / tw`（有効最端テクセル中心）へクランプ。フルタイル (`64×64`) や非立ち絵描画には一切影響させずに全バックエンドでパディング滲みを完全に遮断。
    - **イベントバトル中 L1 バックログ有効化 (`runtime/src/hle_ps2sdk.cpp`)**: `hle_scePadRead()` の `SceneMode::AdvNormal` 判定から `!ev_battle` を外し、イベントバトル中でも `L1` で `trigger_adv_menu_item(ctx, 3)`（バックログ）を起動・生 `L1` を押下中含め抑止するよう修正（`CROSS` 巻き戻しはバトル状態保護のため `!ev_battle` 限定を維持）。
  - **検証結果**:
    - `tests/cpu_tests.cpp` の `adv_face_dst_alpha_and_battle_bg_tag` に、端数顔タイル UV クランプ（`16.375/64 -> 15.5/64`, `48.1875/64 -> 47.5/64`, フルタイル/非立ち絵無変更）およびイベントバトル中 `L1` バックログ起動・押下中抑止の単体テストを追加し、`./scripts/build-linux.sh` および実ディスク資産込み `./build/linux-x86_64/cpu_tests` にて全 **28 / 28 スイート PASS**、Linux 実ゲーム 5,500 フレーム回帰を通過。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認。
- **ADV 同一場面での巻き戻し暗転解消 ＆ ウィンドウ即時切替（シームレス巻き戻し）**:
  - **原因特定 (`SLPM_659.04`: `func_0013b7b8`, `func_0013bca8`, `func_00139c70`, `func_0015fd20`)**:
    - 従来の `AdvRewindManager::restore_by_backlog_index()` は常にゲーム本体のフルロード関数 `func_0013b7b8(998)` を呼び出していたため、同一場面内の 1 行巻き戻しでも毎回 (1) `func_0013bca8()` による 2 フレーム VSync / NOW LOADING フリップ、(2) `func_0013b220()` による背景の破棄・再ロード、(3) `func_00139c70(20)` による約 20 フレームの黒暗転トランジション (`vtable 0x003a6428`, `mode=0`) と `main_st == 8` 待機、(4) `L_0013c144` (`main_st == 9`) で新規生成される `CMessageWindow` の開きアニメーション (`state == 0`, 約 8 フレーム) が発生していた。
  - **実装内容**:
    - **同一場面判定 (`AdvRewindManager::can_seamless_restore`, `runtime/include/adv_rewind.h`, `runtime/src/adv_rewind.cpp`)**: ライブ `save_obj` (`*(0x00299cd8)`) とターゲットスナップショット `main_data` 間で背景 ID (`+9056` / `>= 0` かつ `kBgObjPtr != 0`)・背景サブ (`+9052`)・スクリプト名 (`+8628`, 32 B)・画面フェード／色オーバーレイフラグ (`+9044 == 0`, `+9045`, `+9046`, `+9050`) が一致するかを判定。場面が変わる場合のみ従来通り `func_0013b7b8(998)` の通常場面転換ロードを実行。
    - **同一場面シームレス復元 (`AdvRewindManager::restore_seamless_same_scene`)**: 場面が変わらない場合は `func_0013bca8()`・背景再ロード・`func_00139c70(20)` 黒暗転をすべて省略し、前ボイス停止 (`0x0011c3f8`) → スロット 998 デシリアライズ (`0x00183a70`/`0x001837f8`) → スクリプト/バトル/BGM/ループ SE 同期 → 立ち絵 0..4 の差分同期（同一立ち絵維持・消失立ち絵の即時破棄・変更立ち絵のみ再生成＋`func_0013ac88` 即表示）を実行し、`main_st = 9` へ直接遷移。
    - **メッセージウィンドウ即時全開 (`snap_open_windows_if_needed`, `hle_adv_msg_win_update` @ `0x0015fd20` in `runtime/src/hle_ps2sdk.cpp`)**: シームレス巻き戻し直後に生成された `CMessageWindow` の初回 `Update` 前にゲーム自身の即時全開経路 (`L_0015fda0`: `win+56=0, win+52=win+64, vtable[+80], win+60=1`) を適用し、1 フレームのウィンドウ枠抜け・開き直しアニメーションも完全解消。
  - **検証結果**:
    - Linux 実ゲーム 960×544 連続フレーム PNG キャプチャにて、場面転換を伴う行 (`VSync #1310`, `bg=641 -> -1`) は通常ロードへ分岐し、同一場面内 (`VSync #1420`, `bg=641 -> 641`) では暗転 0 フレーム・ウィンドウ枠抜け 0 フレームで即座に前のテキストへ巻き戻ることを視覚確認。
    - `tests/cpu_tests.cpp` の `adv_rewind_and_backlog_jump` に同一場面判定・シームレス復元・立ち絵差分同期・ウィンドウ即時全開の単体テストを追加し、`./scripts/translate.sh` → `./scripts/build-linux.sh` にて全 **28 / 28 スイート PASS** (`0.42 sec`) を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ADV イベントバトル「ログアウト（離脱）」等 `CVoiceMessageControler` 演出の中央寄せ・帯幅拡張修正 (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **原因特定 (`SLPM_659.04`: `CVoiceMessageControler` `0x0018a920`/`0x0018af90`, `CVoiceMessage` `0x0018a150`/`0x0018a5c0`, `CFlashLine` `0x0015ec28`)**:
    - ログイン／ログアウト（離脱）／アボート／フリップ・フロップ／ドレイン／ムーブの共通演出クラス `CVoiceMessageControler`（`VoiceMessage.ani`）が 640px 幅基準（中心 `320`）で以下を描画していたため、848px 真のワイドスクリーン（イベントバトル／バトル中）ではロゴ全体が `104px` 左寄りになり、半透明の黒帯・上下フラッシュラインも画面右端手前 (`640px`) で途切れていた：
      1. 緑の六角形パーツ 5 個 (`CVoiceMessage::Init` @ `0x0018a150`): `this+12 = (640 - 192)/2 + local_x - 32`
      2. 「ログアウト / 離脱」テキストテクスチャ (`id=80`, `CVoiceMessageControler::Draw` @ `0x0018af90`): `.rodata` `0x003b5a84` (`220.0f`)
      3. 上下の緑装飾パーツ (`func_00132ae8`, `part=1/2`): `x = 320`
      4. 半透明の黒い横帯 (`func_00188090`): `x0 = 0, x1 = 640`
      5. 上下の白いフラッシュライン 2 本 (`CFlashLine::Init` @ `0x0015ec28`): `(0,176)->(640,176)` / `(640,240)->(0,240)`
  - **修正内容**:
    - `g_battle_wide_active == true`（848px 真のワイドスクリーン有効時）にのみ、以下を適用（通常 640px 座標系シーンには影響させない）：
      - `0x0018a5c0` (`hle_voice_msg_draw`): `CVoiceMessage::Draw` 実行中のみ `this+12` に `+104px` を一時加算して復元（登場・表示・消滅の 3 方向アニメすべてに追従）。
      - `0x0018af90` (`hle_voice_msg_ctrl_draw`): `CVoiceMessageControler::Draw` 実行中のみ `0x003b5a84` を `+104.0f` (`220.0f -> 324.0f`) に一時更新、`0x00132ae8` (`hle_voice_msg_ani_draw`) で `x` に `+104px` (`320 -> 424`)、`0x00188090` (`hle_voice_msg_bar_rect`) で `x1 == 640 -> 848` へ拡張し、終了後に全復元・フック解除。
      - `0x0018a920` (`hle_voice_msg_ctrl_init`): `CVoiceMessageControler::Init` 実行中のみ `0x0015ec28` (`hle_voice_msg_flash_line_init`) で `x == 640` 頂点を `848` へ一時拡張して復元。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `adv_logout_voice_message_centering` を追加し、`./scripts/translate.sh`（全 6 関数への HLE ガード注入確認）→ `./scripts/build-linux.sh` にて全 **29 / 29 スイート PASS** (`0.50 sec`) を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認済み。
- **ADV イベントバトルシーンでの巻き戻し／バックログジャンプ無効化 ＆ バトルコンボ上限エラーSE 再生 (`runtime/include/adv_rewind.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **方針**: 2D マップ・機体演出を含むイベントバトルシーンでは巻き戻し (`×`)・バックログジャンプ (`□`) を無効化し（純粋な ADV パートのみ有効、`L1` バックログ閲覧自体は継続可能）、無効シーンで該当ボタンが押された際にバトルパートのコンボ上限エラーと同じ SE とトースト通知を出す。
  - **SE 特定 (`SLPM_659.04`)**: バトル自機コンボ判定 (`func_001bb870` / `func_001bdee0`) が次コンボ不可 (`func_001bac68 < 0`) 時に呼び出す `func_0012efe0(5, 0)`（バトル SE テーブル `0x00299218[5]` → `SE.MSH` `se_id = 12` `BEEP`）を `adv_addr::kFuncPlayBatSe` / `kBatSeComboLimit` として定義し、ゲスト関数経由で再生することでゲーム本体の SE 音量・ピッチ設定をそのまま反映。
  - **実装内容**:
    - `hle_notify_event_battle_map_drawn()` でイベントバトル突入時に `g_adv_rewind.clear()` を実行し、`g_event_battle_active == true` の間は `hle_adv_push_backlog()` および `hle_scePadRead()` のスナップショット記録を抑止（通常バトル突入時と同一ポリシー）。
    - `hle_vsync()` で `scene == SceneMode::AdvModal`（バックログ／メニュー／選択肢表示中）の間は `g_event_battle_miss_frames` を進めずに `g_event_battle_active` を維持し、イベントバトル中に開いたバックログ画面でも確実にイベントバトル判定を保持（シーンクリア／ロード時の `hle_adv_clear_backlog_1/2` や `Battle`/`Other` 遷移時は即座に解除）。
    - イベントバトル中の `AdvNormal`・`adv_choice` での `×` 押下、およびバックログ画面での `□` 押下時に、`play_event_battle_disabled_se(ctx)` (`func_0012efe0(5, 0)`) とトースト `"NOT AVAILABLE IN EVENT BATTLE"` を出し、該当ボタン入力を抑制。純粋 ADV パートの履歴なし／100 件上限超過時は現状どおりトーストのみ。
  - **検証結果**:
    - `tests/cpu_tests.cpp` にイベントバトル中の `×` 巻き戻し無効＋エラー SE＋トースト、バックログ中 3 VSync でのイベントバトル状態維持、`□` ジャンプ無効＋エラー SE＋トースト、および純粋 ADV 復帰後の非エラー SE 挙動の単体テストを追加。
    - `./scripts/build-linux.sh` にて全 **29 / 29 スイート PASS** (`0.42 sec`)、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) のビルド成功を確認。
- **ADV `R + SELECT` スキップモードトグル（左スワイプ同等挙動）の実装 (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/include/touch_controller.h`, `runtime/input/touch_controller.cpp`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **実装内容**:
    - `R1` 単体押し（押している間のみスキップ）の従来挙動を維持したまま、通常 ADV テキスト表示中（`SceneMode::AdvNormal && !backlog_open`）に **`R + SELECT`** でスキップモード（`PS2_BTN_R1` 保持トグル＋`"SKIP MODE: ON"` / `"SKIP MODE: OFF"` トースト）を切り替えられるよう `AppUiController::process_pad_input()` を拡張。
    - `ADV TOUCH CONTROLS` が `OFF` の場合でも有効とし、タッチ `ON` 時は `TouchController` の左スワイプ／画面タップとスキップ状態を相互同期（`hle_scePadRead()` で双方向同期）。
    - スキップモード ON 中の解除経路として、再度の `R + SELECT` に加え、`○`（画面タップ同様に `CIRCLE` を離すまで消費して 1 行余計に送らず解除）、`△`（オート切替として `TRIANGLE` はゲームへ透過）、`L`（バックログ）、`×`（巻き戻し）、通常 ADV 離脱時の自動解除を実装。
    - 競合対策として、`R + SELECT` コンボ中は `SELECT` 長押し（4:3 ⇔ 16:9 切替）を抑制し、`L + R + SELECT`（オーバーレイメニュー開閉）で `R + SELECT` が 1〜数フレーム先行した場合は直前のトグルを自動取り消し、解放時に `L` が先に離れても誤発火しないラッチ制御を実装。またスキップ OFF 直後は `R1` を離すまで物理 `R1` を抑止し即座に停止するよう制御。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `R1` 単体ホールド、`R1 + SELECT` トグル ON/OFF、`SELECT` 長押し非誤爆、`○`/`△` 解除、`L1 + R1 + SELECT` 先行／解放ズレ競合対策、非 ADV シーン自動解除、タッチ設定 `OFF` 時の保持およびタッチタップとの状態共有テストを追加。
    - `./scripts/build-linux.sh` にて全単体テスト (`cpu_tests`) PASS (`0.44 sec`)、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) のビルド成功を確認。`docs/manual.md` に操作説明を追記。
- **クロスルート既読テキスト管理・既読スキップ拡張 (`runtime/include/adv_read_text.h`, `runtime/src/adv_read_text.cpp`, `runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/renderer/overlay_ui.{h,cpp}`, `runtime/vita/gxm_renderer.cpp`, `runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **ゲーム内部仕様の解析 (`SLPM_659.04`, `ALLPAC.MRG`)**:
    - ゲーム本体の既読管理はシステムセーブデータ `0x0029cb44` (`0x00299d30 + 11796`, `int16_t[583]`) のシナリオ ID 別最大到達コマンド番号のみで判定され、既読スキップ許可 (`func_0013c640`) および既読マーク描画 (`CMessageWindow::Draw` @ `0x001601e0`) の双方が `cmd_idx < max_cmd[scenario_id]` を参照していることを確認（全スキップ設定は `0x0029cfe0 == 0`）。
    - 全 259 シナリオ `.BIN`（591 シナリオ・22,755 セリフ）を解析し、別ルート間で同一セリフが `@v`（ボイス ID 6 文字）・`@f`（顔アイコン ID 最大 6 文字）のみ異なるケースが 476 件存在することを特定。
  - **実装内容**:
    - **ハイブリッド既読判定 DB (`AdvReadTextManager`, `saves/read_texts.dat` / `ux0:/data/baldrforce/saves/read_texts.dat`)**: Shift-JIS 2 バイト境界を保護しつつ `@v`/`@f`（最大 6 文字）を除去した正規化テキストについて、通常セリフ (`> 16` バイト) は単体ハッシュ一致、短いセリフ (`<= 16` バイト) は「直前も既読の流れ」かつ「前後ペアハッシュ一致」のハイブリッド判定を実装。
    - **既存システムセーブ自動取り込み**: `0x0029cb44` のチェックサム変化時のみ、`DiscFs` (`ALLPAC.NAM`/`HED`/`MRG`) から対象 `.BIN` シナリオバイトコード（`cmd_id 83/84`）をパースして `cmd_idx <= max_cmd[sid]` のセリフを自動取り込み、`synced_max_cmd_[583]` を DB に永続化して次回以降の再読込を回避。
    - **設定・オーバーレイ UI**: `AppConfig::cross_route_read_skip`（デフォルト `true`, `config.ini` キー `cross_route_read_skip`）を追加し、オーバーレイメニュー (`L + R + SELECT`) を 7 項目 (`kMenuH = 348`, インデックス 4: `CROSS-ROUTE SKIP`) へ拡張。
    - **HLE フック統合・未読時自動停止**: `hle_adv_push_backlog` (`0x0013ae90`) で評価・記録（復元中 `main_st == 8/9` は記録・解除抑止）し、全スキップ以外で未読テキストに到達した際は UI / タッチ / ゲーム本体 (`0x002e2bc0`) のスキップトグルを自動解除して `"UNREAD TEXT - SKIP STOPPED"` を表示。`hle_adv_frame_step` (`0x0013c640`) および `hle_adv_msg_win_draw` (`0x001601e0`) でクロスルート既読時のみ `0x0029cb44` を一時的に満たし、終了後に元値（または実進行値）へ復元してシステムセーブ汚染を防止。
  - **検証結果**:
    - `./scripts/translate.sh` にて `func_0013c640` / `func_001601e0` への `try_invoke_hle` 注入を確認。
    - `tests/cpu_tests.cpp` に `adv_cross_route_read_skip`（`@v`/`@f` 正規化と Shift-JIS 保護、ハイブリッド判定、保存・読込、合成バイトコード上限、未読スキップ停止、非汚染オーバーライド、実ディスク `sid=164` (`AYANE01.BIN`) 自動取り込み 29 件）を追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **30 / 30 スイート PASS** を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認。`docs/manual.md` を更新。
  - **追補修正（初見テキストがスキップされる不具合の修正）**:
    - **原因特定**: ゲーム本体の `func_0013cf18` がテキスト表示コマンド実行直前に `max_cmd[sid] = cmd_idx` を更新した直後に `hle_adv_push_backlog` が `sync_from_system_save()` を呼び出し、さらに `import_scenario_bytecode()` が `cmd_idx <= max_cmd_limit` で取り込んでいたため、今まさに初回表示される未読テキスト自身が `on_dialogue_shown()` の直前に既読 DB へ事前登録され、クロスルート既読と誤判定されてスキップされていた。
    - **修正内容 (`runtime/include/adv_read_text.h`, `runtime/src/adv_read_text.cpp`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
      - `import_scenario_bytecode()` の境界条件をゲーム本体の既読判定と同一の厳密未満 (`cmd_idx < max_cmd_limit`) へ修正。
      - `hle_adv_push_backlog` から `sync_from_system_save()` 呼び出しを削除し、`hle_adv_frame_step` ではタイトル画面 (`sub_st == 19`) 以外の ADV プレイ中に現在進行中の `scenario_id` を `exclude_sid` として `.BIN` 自動取り込みから除外。
      - 未読テキスト到達時にゲーム本体の当フレームスキップフラグ (`0x002e2bc1`) および `R1` ホールドフラグ (`0x002e2bea`) も即時クリアするよう強化。
      - 既読 DB フォーマットバージョンを `kDbVersion = 2` に引き上げ、旧 v1 で誤登録された `read_texts.dat` を自動破棄してシステムセーブからクリーンに再構築するよう対応。
    - **検証結果**: リグレッションテストを追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests`（全 30 / 30 スイート PASS）および `./scripts/build-vita.sh` での VPK 再ビルドを確認。
- **起動企業ロゴ 1 枚ずつスキップ・セーブ画面 2 倍速オプション・イベントバトルダイブ直後 16:9 対応**:
  - **実装内容**:
    - **起動企業ロゴの〇/×スキップ (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`)**: 起動シーケンス `func_00120700`（ステート `0x005194C8`, 白背景 `0x005194CA`, フェード `0x005194D0`）を HLE フック (`hle_boot_logo_step`) し、企業ロゴ表示中（CRI ADX: `7..9`, Alchemist: `10..12`, 戯画: `13..15`）に `〇` / `×` が押された際、ゲーム自身のフェードアウト終了経路 (`9`/`12`/`15`, `alpha=0`) へ遷移させることで 1 回押すごとに 1 枚ずつ安全にスキップできるよう実装（オーバーレイ表示中は無効）。
    - **セーブ関係画面 2 倍速オプション (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/renderer/overlay_ui.{h,cpp}`, `runtime/vita/gxm_renderer.cpp`, `runtime/src/hle_ps2sdk.cpp`)**: `AppConfig::fast_save_screen`（デフォルト `true`, `config.ini` キー `fast_save_screen`）を追加し、オーバーレイメニュー (`L1 + R1 + SELECT`) を 8 項目 (`kMenuH = 384`, インデックス 5: `FAST SAVE SCREEN`) へ拡張。`CSaveMenuControler` ポインタ `*(uint32_t*)0x002e290c != 0` の間、`hle_vsync()` で追加 VSync 待ち (`extra`) を `0` にして 30Hz → 60Hz（2 倍速）で動作するよう実装。
    - **イベントバトルのダイブ直後からの 16:9 真のワイドスクリーン化 (`runtime/src/hle_ps2sdk.cpp`)**: ダイブ開始 (`func_001b1ca0`)〜降下・着地待ち (`func_001b1d38`) 中の `main_st` (`0x002e2ba8` = `11, 13, 14, 15` およびイベントバトル継続中の `12`) を `detect_game_scene()` で `SceneMode::AdvNormal` として扱うよう修正し、さらに `hle_notify_event_battle_map_drawn()` で初回フレームから `DisplayConfig` を即時再同期することで、着地前（ダイブ直後）から 16:9 真のワイドスクリーン表示を維持するよう改善。
  - **検証結果**:
    - `./scripts/translate.sh` にて `func_00120700` への `try_invoke_hle` 注入を確認。
    - `tests/cpu_tests.cpp` の `app_config_and_ui_controller` を 8 項目メニューへ更新し、新規 `boot_logo_skip_fast_save_and_dive_wide` を追加。`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **31 / 31 スイート PASS**、Linux 実ゲーム 700 フレーム回帰を通過。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認。`docs/manual.md` を更新。
  - **追補修正（ダイブ直後が `SceneMode::Other` 時に 4:3 へ落ちる不具合の解消）**:
    - **原因**: ダイブ直後のスクリプト演出待ち（`sub_st == 39` 等、または `g_in_adv_story == false` 状態での `sub_st == 0/1/3`）で `detect_game_scene()` が `SceneMode::Other` を返した際、`hle_vsync()` が `g_event_battle_active = false` に強制クリアし、`ev_battle` 判定・`AppUiController::set_scene_state()`・`is_adv_wide_bg_layer()` も `SceneMode::Other` を除外していたため、着地して ADV 会話へ移るまで 4:3（壁紙付き）のままになっていた。
    - **修正内容 (`runtime/src/hle_ps2sdk.cpp`, `runtime/src/app_config.cpp`, `runtime/renderer/display_transform.h`, `tests/cpu_tests.cpp`)**: `hle_vsync()` での `SceneMode::Other` 強制クリアを撤廃し、`g_event_battle_active` が有効な間は `SceneMode::Battle` / `SceneMode::AdvModal` 以外（`SceneMode::Other` を含む）でイベントバトル真のワイドスクリーンを維持するよう統一。`tests/cpu_tests.cpp` に `SceneMode::Other` 下でのダイブ直後 16:9 変換テストを追加し、全 31 / 31 スイート PASS および `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルドを確認。
  - **追補拡張（セーブデータチェック処理・単独セーブ処理の 2 倍速対象追加 ＆ MC 通信ループ VSync 待機省略）**:
    - **実装内容 (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
      - `hle_is_save_screen_active()` の対象に、単独セーブ／MC 確認ダイアログ (`0x002e2950 != 0`) および起動直後のメモリーカードチェック・システムデータ読込区間（`*(0x00256180) == 0` かつ `0x005194C8` が `0..5` または `16..33`、企業ロゴ `6..15` は除外）を追加し、`FAST SAVE SCREEN` ON 時に 2 倍速（60Hz）化。
      - メモリーカード非同期通信完了待ちループ `func_00122550` を `hle_mc_wait_loop` でラップし、`fast_save_screen == true` の実行中は `hle_vsync()` の実 VSync 待ち＆スワップを省略（最大 120 回の上限ガード付き、VBlank INTC 発火と `CMemCardMgr::Update()` は正規通り実行）することで、セーブデータチェック・セーブ処理そのものをさらに高速化。
    - **検証結果**: `./scripts/translate.sh` → `./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests`（全 31 / 31 スイート PASS）→ Linux 実ゲーム 700 フレーム起動回帰 → `./scripts/build-vita.sh`（`build/vita/baldrforce-vita.vpk`, 4.7M）を確認。
- **イベントバトル中の 1枚絵（イベント CG / 背景）表示時に左寄せ 4:3＋右側 2D マップ残存となる不具合の修正 (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **原因特定 (`SLPM_659.04`: `func_0016d41c` / `func_0013b220` / `func_0014dba8` / `func_0014de00`)**:
    - イベントバトルを終了せずにスクリプトが 1枚絵（`func_0013b220` → `kBgObjPtr` @ `0x002e2900`, `Draw` = `func_0014de00`）を表示するシーンでは、メイン描画パス `func_0016d41c` の先頭でバトル描画フラグ (`func_001d12e0(1)`) が毎フレーム有効化されるため、裏で 2D マップ描画 (`func_001c2038` = `hle_battle_draw_map`) が止まらず描画され続けていた。
    - その結果、`hle_notify_event_battle_map_drawn()` が毎フレーム呼ばれて `DisplayConfig::event_battle_active = true`・`battle_virt_w = 848.0f` が維持され、`compute_screen_transform()` が `use_battle_wide`（`848×448 → 960×544`, `sx = 960/848 ≈ 1.132, ox = 0`）を 1枚絵（`640×448`）にも適用してしまい、1枚絵が左寄せ 4:3 (`0..724.5px`) に表示され、右側 (`724.5..960px`) に裏の 2D マップが残ったままになっていた。
  - **修正内容**:
    - **`hle_has_active_adv_bg()` の導入 (`runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`)**: `*(0x002e2900)` (`kBgObjPtr`) が有効なオブジェクトを指し、かつメインテクスチャ `*(bg_obj + 4)` がロード済み（`bg_id < 0` の空プレースホルダを除外）であるとき `true` を返す判定を追加。
    - **イベントバトル中の 1枚絵表示時の座標系切替 (`runtime/src/hle_ps2sdk.cpp`)**: 巻き戻し無効化用の `g_event_battle_active` は維持したまま、表示用の `ev_battle` 判定（`hle_notify_event_battle_map_drawn` / `hle_sync_display_config_before_draw` / `hle_vsync` / `hle_scePadRead`）を `g_event_battle_active && !hle_has_active_adv_bg(mem) && scene != Battle && scene != AdvModal` へ統一。1枚絵表示中は H3D カリング定数・VIF/GS シザーを `640.0f` へ戻して通常 ADV 表示モード（16:9 オプション時は全画面 `960×672`・4:3 オプション時は中央 4:3＋壁紙）で描画し、1枚絵消去 (`kBgObjPtr = 0`) 後は次フレームから即座に `848px` 真のワイドスクリーン 2D マップへ復帰するよう修正。
    - **`detect_game_scene()` の過渡ステート対応**: イベントバトル進行中 (`g_event_battle_active == true`) に `main_st == 0` の過渡ステート (`sub_st = 0, 1, 3, 10, 11, 12, 13, 14, 25, 40`) で 1枚絵が表示された際も確実に `SceneMode::AdvNormal` を維持するよう修正。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `event_battle_cg_overlay_16_9` を追加し、`./scripts/build-linux.sh` にて全 **32 / 32 スイート PASS** (`0.59 sec`) を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ADV 次の選択肢／セットアップメニューまでの高速ジャンプ機能（未読停止付き）の実装 (`runtime/include/app_config.h`, `runtime/src/app_config.cpp`, `runtime/include/gs_state.h`, `runtime/gs/gs_state.cpp`, `runtime/include/hle.h`, `runtime/src/hle_ps2sdk.cpp`, `tests/cpu_tests.cpp`)**:
  - **実装内容**:
    - **トリガー＆キャンセル制御 (`AppUiController`)**: 通常 ADV 表示中（`SceneMode::AdvNormal && !backlog_open`）に **`R + 方向キー右`** (`PS2_BTN_R1 | PS2_BTN_RIGHT`) でターボジャンプを開始（初回 3 フレームは現在表示行を送るため `R1 | CIRCLE`、以降は `R1` を注入）。実行中は `○` / `×` / 再度 `R + 方向キー右` / 画面タップ（タッチ有効時） / `L + R + SELECT` で途中キャンセルでき、キャンセル時のボタンは離すまで抑止してテキスト送りや巻き戻し誤爆を防止。
    - **未読テキスト強制停止 (`hle_adv_push_backlog`)**: ターボジャンプ中はゲーム内コンフィグの「すべてスキップ (`kSysSkipAllConfig == 0`)」設定に関わらず、`AdvReadTextManager::on_dialogue_shown()` で未読判定 (`!eval.effective_read`) となった瞬間に即座にジャンプを停止し、当フレームのスキップフラグ（`0x002e2bc1` / `kSkipHoldFlag` / `kSkipToggleFlag`）を全クリア（`CROSS-ROUTE SKIP` が ON なら別ルート既読は通過）。既読行通過時は巻き戻し履歴とのインデックスズレ防止のため `g_adv_rewind.clear()` を実行し、停止した未読行から通常記録を再開。
    - **停止条件判定 (`hle_check_adv_jump_stop_reason`)**: 選択肢（`sel_ptr != 0` / `sub_st == 9`）、セットアップ／装備・ブリーフィング／武器入手系メニュー（`mod_ptr != 0`, `sub_st == 27..33, 20..22, 24, 41..43`）、単独セーブ画面（`sub_st == 38`）、通常バトル突入（`OPEN COMBAT`: `0x00299c44 != 0`）、ムービー再生（`sub_st == 17` / `hle_game_play_movie`）、タイトル・エンディング・ADV 離脱、および 360 フレーム停滞ガードで自動停止。ADV 内のイベントバトル（ダイブ演出 `main_st == 11..15`, `sub_st == 39` 等、`in_battle == 0`）では停止せず既読会話をスキップ継続。
    - **ターボ高速化 (`hle_vsync`, `GsState::set_skip_draw`, `hle_adxt_start_mem`, `hle_cstream_play_se`)**: ジャンプ中は 15/16 フレームで実 VSync 待ち・画面スワップと GPU 三角形描画・テクスチャアップロードを抑止（VRAM 転送・CLUT 更新は維持して停止直後の描画整合性を完全保証）し、16 フレームごとにトースト表示付きで画面更新。あわせてジャンプ中のキャラボイス・SE 再生を抑止。
  - **検証結果**:
    - `tests/cpu_tests.cpp` に `adv_turbo_jump`（`R + 方向キー右` 開始・`○`/`×`/再入力キャンセル・誤爆抑止、イベントバトル継続・選択肢／セットアップ／セーブ／ムービー／`OPEN COMBAT` 停止判定、`Skip-All` 設定下での未読テキスト強制停止、15/16 フレーム高速 VSync・`skip_draw` 制御）を追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **33 / 33 スイート PASS** (`0.60 sec`) を確認。
    - Linux 実ゲーム回帰実行および `./scripts/build-vita.sh` による `build/vita/baldrforce-vita.vpk` のビルド成功を確認。`docs/manual.md` を更新。
- **イベントバトル・通常バトル背景スクロール時の画面端ブロック乱れ対策 (`runtime/src/hle_battle_wide.cpp`, `runtime/renderer/battle_bg_interp.h`, `tests/cpu_tests.cpp`)**:
  - **原因特定**:
    1. バトルマップ描画 (`hle_battle_draw_map` @ `0x001c2038`) は床タイル（パス 1: `is_battle_bg` タグ付き）とマップ配置オブジェクト（パス 2: 壁・建物・柱・床構造物, `L_001c2610`〜`L_001c28a8` → `func_0011d1c0`）の 2 層で構成されるが、パス 2 のクリップ矩形 (`sp+16..22`) が画面境界 `[r17 .. r17+848+16] x [r21 .. r21+480+16]` に密着していたため、スクロール時に画面端へ掛かった構造物ブロックの UV とサイズが毎フレーム変化し、`GxmRenderer::build_interpolated_verts()` の 60fps 個別クアッド補間から外れて画面端でブロックがズレる／チラつく症状の原因となっていた。
    2. `compute_battle_bg_scroll_delta()` (`runtime/renderer/battle_bg_interp.h`) において、同一テクスチャ・同一 UV の繰り返し小タイル（16px/32px 等）が探索半径 `kMaxDelta = 64.0f` 内に複数存在する場合、スクロール量がタイル幅の半分を超えると隣接する別タイルへ誤マッチして誤った移動量に投票するリスクがあった。
  - **実装内容**:
    - **マップ構造物クリップ矩形の ±128px 拡張 (`runtime/src/hle_battle_wide.cpp`)**: 描画原点アンカー (`r17`/`r21`) は維持したまま、パス 2 の `func_001c1c18` へ渡すクリップ矩形 (`sp+16..22`) のみ上下左右 ±128px 拡張（`int16_t` 範囲 `[-32768..32767]` に安全クランプ）。画面端を通過する構造物ブロックの UV・サイズ変化を解消し 60fps 補間に追従させつつ、画面外の余分なチャンクは `func_0010e8d4` の H3D カリングで自動除外される構成とした。
    - **繰り返しタイル誤投票の排除 (`runtime/renderer/battle_bg_interp.h`)**: `compute_battle_bg_scroll_delta()` で `kMaxDelta` 内に一意マッチ (`match_count == 1`) するタイルを優先集計し、複数候補が競合する繰り返し小タイルによる誤投票を除外（一意マッチが 2 票未満の完全繰り返しマップ時のみ全候補へフォールバック）。
  - **検証結果**:
    - `tests/cpu_tests.cpp` の `adv_face_dst_alpha_and_battle_bg_tag` に、繰り返し 32×32 小タイル 12 枚＋ユニーク 145×145 タイル 3 枚の混在マップで `+20px` スクロール時に誤投票 (`-12px`) を排し厳密な `+20.0px` を検出するテストを追加。
    - `./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **33 / 33 スイート PASS** (`0.53 sec`)、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認。
- **イベントバトル（リャンルート10章「代償」`RYAN11.BIN` 等）でのワイドスクリーン時カメラ待機ソフトロック修正**:
  - **原因**:
    - バトル／イベントバトルのワイドスクリーン表示では `sync_battle_widescreen_viewport()` が `vp+16/32/48 = 848`、`vp+24/40 = 424`（画面半幅、元の 4:3 は `320`）へ拡張している。
    - カメラ更新関数 `func_001c1830` は毎フレーム、カメラ中心 `*(vp+168)`, `*(vp+172)` をマップ境界 `[bounds[0] + half_w, bounds[2] - half_w]` へクランプするため、ワイドスクリーン時は左右端のカメラ中心移動範囲が 4:3 時より片側 `104px` 内側へ狭まる（`RYAN11.BIN` のマップ右端 `bounds[2] = 2928` では 4:3 時の最大 `2608` に対しワイド時は `2504` でクランプ）。
    - 一方、イベントバトルのカメラ移動完了待ち `CMD_198` (`func_0019d238`) は `func_001c15c8` が返すクランプ前の目標座標 `(target_x, target_y)` とクランプ後の現在カメラ中心 `*(vp+168)` の完全一致を待つため、マップ左右端から `320..424px` の帯域にある目標座標を指定された場面で永遠に一致せずソフトロックしていた。
  - **修正内容**:
    - [runtime/src/hle_battle_wide.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_battle_wide.cpp) / [runtime/include/hle.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/hle.h) に `clamp_battle_camera_target()` と `hle_event_wait_camera()` を追加し、[runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp) で `0x0019d238` (`CMD_198`) に登録。
    - `func_001c1830` と完全に同一のクランプ式（通常時およびズーム時 `vp+244/248 != 256`、さらに狭いマップ `min_x > max_x` を含む）で `(target_x, target_y)` をクランプした上で現在カメラ中心と比較するよう統一。
  - **検証結果**:
    - 実機提供セーブデータ (`ryan10.bin` → `DIVE` → `RYAN11.BIN`) による Linux ホスト再現検証にて、停止していたフレーム (`f=2360`, `wtype=4`, `cam=(2080,1010)`, `cxy=(2504,1250)`) を停止せず通過し、後続のカメラ移動・会話・通常バトル (`sub=16`) 突入まで正常進行することを確認。
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) に `event_battle_camera_clamp_widescreen` テストを追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` で全 **34 / 34 スイート PASS**、`./scripts/build-vita.sh` で `build/vita/baldrforce-vita.vpk` 再ビルド成功を確認。
- **プレイ中クラッシュ (`std::bad_alloc` / `psp2core-1798469836-0x0018e43093-eboot.bin.psp2dmp.tmp`) 原因特定 ＆ 修正**:
  - **原因特定**:
    - `boot_err.log` の `terminate called after throwing an instance of 'std::bad_alloc'` およびコアダンプ（先頭 64 KiB の gzip ストリームから展開した `PT_NOTE` 全 17 セクション・全 6 スレッドのレジスタ情報）を解析し、メインスレッド (`BFEV00001`, Core 0) が未捕捉の `std::bad_alloc` により `_kill_r` (`0x810977d2`, `SIGABRT`, `r7 = std::bad_alloc::~bad_alloc()`) で終了していたことを特定。
    - メインスレッド上の全ヒープ確保経路を精査した結果、以下の 2 つのメモリリーク／巨大連続確保を特定：
      1. **`ADXT_Destroy` (`0x0020f960`) のメモリリーク ＆ BGM 切替時 2 倍ピーク確保 (`runtime/src/hle_ps2sdk.cpp`, `runtime/audio/audio_mixer.cpp`)**: `ADXT_Destroy` が `hle_adxt_stop` にフックされており、`AudioMixer::adxt_stop()` は `active = false` にするだけで `adx_streams_` のエントリも `data` / `decoded_pcm` も解放していなかった。一方 `ADXT_Create` は毎回新ハンドル (`g_next_adxt_handle += 0x10`) を払い出すため、ムービー遷移・タイトル戻り等 (`func_00111838` → `func_00111898` / `func_00111c44`) のたびに `BGM.AFS` の全曲データ（最大 `10.29 MiB`/曲）や VSE・VOICE PCM が 96 MiB newlib ヒープへ蓄積リークしていた。さらに BGM 切替時は旧曲保持のまま新曲を連続確保するため最大 `20.58 MiB` の一時ピークが発生していた。
      2. **ファイル I/O HLE の巨大一時 `std::vector` 確保 (`runtime/src/hle_ps2sdk.cpp`, `runtime/src/hle_mc.cpp`) ＆ AHX 事前予約上限過大 (`runtime/audio/ahx_decoder.cpp`)**: `hle_adxf_read_nw` / `hle_sceRead` / `hle_sceMcRead` / `hle_sceMcWrite` が読込・書込サイズ全体の `std::vector<uint8_t> tmp` を一括確保しており、大型アーカイブ読込のたびにヒープを断片化・圧迫していた。また `decode_ahx()` の事前予約上限が `48,000,000` サンプル（最大 192 MiB）と過大だった。
  - **修正内容**:
    - [runtime/include/audio_mixer.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/audio_mixer.h) / [runtime/audio/audio_mixer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/audio/audio_mixer.cpp) / [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp): `AudioMixer::adxt_destroy()` および `hle_adxt_destroy` を追加して `0x0020f960` (`ADXT_Destroy`) で `adx_streams_.erase(handle)` を実行。`adxt_stop()` でも `release_buffers()` (`swap`) により即座にヒープ返却（`ADXT_GetStat == 5` は維持）。さらに `adxt_start_afs` / `adxt_start_file` / `adxt_start_mem` で新規確保前に旧バッファを解放し、AHX ボイス (`encoding == 0x10`) はコピーなしで直接デコードするよう改善。
    - [runtime/audio/ahx_decoder.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/audio/ahx_decoder.cpp): `total_samples` 事前予約上限を `2,400,000` サンプル（24 kHz 100 秒相当）へ引き締め。
    - [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp) / [runtime/src/hle_mc.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_mc.cpp): `hle_adxf_read_nw` / `hle_sceRead` / `hle_sceMcRead` / `hle_sceMcWrite` を 16 KiB 固定チャンクバッファのループ転送（ヒープ確保ゼロ・PS2 RAM 上限クランプ付き）へ置換。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) に `audio_adxt_stop_and_destroy_frees_memory` を追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` で全 **35 / 35 スイート PASS** (`0.59 sec`)、Linux 実ゲーム 700 フレーム起動回帰、および `./scripts/build-vita.sh` での `build/vita/baldrforce-vita.vpk` 再ビルド成功を確認。
- **兵装開発チャートの開発条件表記・残回数計算の正確化（開発 EXP と減衰ルールの反映）**:
  - **ゲーム内部ロジックの再解析 (`SLPM_659.04`: `func_001baa38`, `func_001d7054`, `func_0017f190`, `func_0017f4a8`)**:
    - 兵装状態配列 `0x0025A194 + id * 72` のオフセット `+4` (`+272`) が **累計使用回数**（セーブデータにも保存）、オフセット `+8` (`+276`) が **開発 EXP**（`func_001d7054` が `req_base + 25`＝`25/50/75/100/125/175` と比較する値）であることを特定。
    - 武器発動処理 `func_001baa38` (`funcs_015.cpp:9767-9788`) にて、1 回使用するごとに `dev_exp += max(1, 10 - use_count)`（1 回目 `+10`、2 回目 `+9`、…、9 回目 `+2`、10 回目以降 `+1`）および `use_count += 1` が実行されることを確認（なお 1 戦闘ごとにリセットされる減衰は武器レベル用 EXP 側の `player->sub + 212` であり、開発 EXP の減衰カウンタ `slot + 4` は戦闘をまたいで維持される）。
    - 旧実装では `slot + 8`（開発 EXP）をそのまま「使用回数（`～回`）」として表示していたため、例えば必要 EXP 50（実際は 8 回使用で到達）が「あと 50 回」と誤表示されていた。
  - **修正内容**:
    - [runtime/include/weapon_chart.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/weapon_chart.h) / [runtime/src/weapon_chart.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/weapon_chart.cpp): `WeaponPrereq::req_exp`・`WeaponRuntimeStatus::use_count` (`slot + 4`)・`dev_exp` (`slot + 8`) を分離して読み取り、`remaining_exp()` および `func_001baa38` の減衰式に基づく厳密な残り必要使用回数計算 `remaining_uses_for_exp()` / `remaining_uses()` を実装。
    - [runtime/renderer/overlay_ui.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/overlay_ui.cpp): 各ノードに `Lv%d  EXP:%d` / `あと%dEXP(%d回)` / `あと%dEXP 他%d` を表示し、下部詳細パネルに `開発EXP:%d  使用:%d回`、開発元ごとの `%d/%d 残%dEXP(%d回)`、開発先ごとの `残%d(%d回)` を表示するよう改修。
    - [docs/manual.md](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/docs/manual.md): 5-3 兵装開発チャートの説明を開発 EXP と減衰計算に基づく表記へ更新。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) の `weapon_dev_chart_and_gotf_font` に `remaining_uses_for_exp` の減衰境界テスト（25→3回, 50→8回, 75→30回, 100→55回, 175→130回 等）を追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` で全 **35 / 35 スイート PASS**、`logs/weapon_chart_preview.png` にて描画崩れがないことを視覚確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **ADV 各章タイトル演出時の低 FPS（約 10 FPS）解消（60fps 補間マッチャーの O(N) 2D 空間ハッシュ化）**:
  - **原因特定（実機 `boot_baldr.log` ＋ `SLPM_659.04` `CChapterControler` / `CChapterHex` 解析）**:
    - 実機ログ `VSync #780→#790`（`VSE.AFS fid=1` 再生直後の章タイトル演出区間）にて、`draws=+19,292`（1,929 draws/frame）・`tris=+19,392`（約 965 クアッド/frame）に対し、Core 0 の DMA は `14.5ms`（30Hz 論理バジェット `33.3ms` 以内）だった一方、Core 1 レンダースレッドの `ren` が **`97.0ms`**・メインスレッド待機 `wait` が **`77.1ms`** に跳ね上がり約 10 FPS へ低下していた（直後の `VSync #800` でも `ren=43.1ms`）。
    - `CChapterControler::Init` (`0x00135ac8`) および `CChapterHex::Draw` (`0x001368d0`) を解析し、章タイトル演出が画面全体へ 9px × 26px 間隔で最大約 600〜900 個の `CChapterHex` オブジェクトを生成し、**すべて同一テクスチャ・同一 UV・同一ブレンド設定**の六角形クアッドとして描画していることを特定。
    - `GxmRenderer::build_interpolated_verts()` は前フレームクアッドを `(tex_key, flags, UV)` のみで 256 バケットへハッシュしていたため、全 `CChapterHex` クアッドが単一バケットへ集中し、さらに完全一致 (`d2 == 0`) でも早期終了せず使用済みノードも残る構造だったため、毎フレーム約 80〜90 万回の $O(N^2)$ リンクリスト走査が Core 1 で発生していた。
  - **修正内容**:
    - [runtime/renderer/quad_interp.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/quad_interp.h): 探索半径（テクスチャあり `64px` / なし `1px`）と等価な **64×64px 2D 空間グリッドハッシュ（1,024 バケット）** を備えた `QuadSpatialMatcher` を新規実装。自セル最優先探索＋静止一致 (`d2 <= 1e-4`) 即時打ち切り＋マッチ時の O(1) リンクリストアンリンク＋セルあたりプローブ上限 (`kMaxProbePerCell = 64`) により、最悪計算量を厳密に $O(N)$ へ削減。
    - [runtime/vita/gxm_renderer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/vita/gxm_renderer.cpp): `GxmRenderer::build_interpolated_verts()` の非 BG クアッドマッチングを `QuadSpatialMatcher` へ置換。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) に `quad_spatial_matcher_chapter_title`（936 個の同一 UV `CChapterHex` 相当グリッド・64px セル境界跨ぎ移動・非テクスチャ 1px フェード・同一点 100 重なりパーティクル）を追加。936 クアッドの総プローブ回数が旧実装の約 876,000 回から **5,960 回（平均 6.37 回/クアッド、約 147 倍削減）** へ激減することを確認。
    - `./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **36 / 36 スイート PASS** (`0.63 sec`)、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) の再ビルド成功を確認。
- **セーブデータの日付・時刻が固定値になる不具合の修正 (`sceCdReadClock` / `GetOsdConfigParam` / `sceMcGetDir`)**:
  - **原因特定**:
    1. ゲーム本体のセーブ時刻取得関数 (`func_00100a70` / `func_001028c0`) が呼ぶ `hle_sceCdReadClock` (`0x001fc450`, [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp)) が固定値 `2005/04/07 12:15:30` (BCD) を返す仮実装のままだった。
    2. `hle_sceCdReadClock` 直後にゲーム側が呼ぶ `sceScfGetLocalTimefromRTC` (`func_00208bc0`) が内部で EE カーネルシステムコール `GetOsdConfigParam` (`0x4B`) を呼び出すが、[runtime/src/hle_syscalls.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_syscalls.cpp) に未実装だったため、未初期化スタックのゴミ値次第でタイムゾーンオフセットがずれるリスクがあった。
    3. メモリーカード列挙 `write_mc_dirent` (`sceMcGetDir`, [runtime/src/hle_mc.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_mc.cpp)) の `_Create` / `_Modify` タイムスタンプも固定値 `2026/01/01 12:00:00` にハードコードされていた。
  - **修正内容**:
    - [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp) / [CMakeLists.txt](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/CMakeLists.txt): `hle_sceCdReadClock()` で現在ローカル時刻（PS Vita は `sceRtcGetCurrentClockLocalTime` + `SceRtc_stub` リンク、Linux 等ホストは `std::time` + `localtime_r`/`localtime_s`）を取得し、BCD 形式で `sceCdCLOCK` へ書き込むよう実装。
    - [runtime/src/hle_syscalls.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_syscalls.cpp): `GetOsdConfigParam` (`0x4B`) および `GetOsdConfigParam2` (`0x6F`) を実装し、`version = 0`（`sceScfGetTimeZone() == 540`, `sceScfGetSummerTime() == 0`）を返すことで `sceScfGetLocalTimefromRTC()` の加算を常に 0 分に固定し、ローカル時刻がそのまま記録されるようにした。
    - [runtime/src/hle_mc.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_mc.cpp): `write_mc_dirent()` がホスト実ファイルのタイムスタンプ（PS Vita は `sceIoGetstat` の `st_ctime`/`st_mtime`、ホストは `stat()` の `st_ctime`/`st_mtime`、失敗時は現在ローカル時刻）を `_Create` / `_Modify` に反映するよう修正。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) に `rtc_clock_and_mc_timestamps` テストを追加し、`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **37 / 37 スイート PASS** (`0.60 sec`)、`./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) のビルド成功を確認。
- **オーバーレイメニューへのフォースクラッシュ一覧・解禁条件専用画面 (`FORCE CRASH LIST`) の追加**:
  - **ゲーム内部データ解析 (`SLPM_659.04` / `ALLPAC.MRG`)**:
    - 全 21 種のフォースクラッシュが `TOORU.WAZ` のインデックス `192..212`（近接 11 種 `0..10`・射撃 10 種 `11..20`、消費ヒート 130）および `ITEMINFO.DAT` の `item_id = 30..49`（初期所持のキャノンブレイカー除く 20 種）に対応することを確認。
    - 実行時の取得・解禁状況が EE RAM の `0x0025B394 + fc_id * 24`（`>= 5` 取得済、`== 2` 開発可能）、システムセーブ解禁フラグ `0x0029ABF5 + fc_id`（`fc_id = 1..20`）、開発中 ID `*(0x00299CD8) + 10076 == 192 + fc_id`（`func_00152f0c` 準拠）で管理されていることを特定。
    - 全シナリオ `.BIN` バイトコードのアイテム付与コマンド (`CMD_32`) と直前の判定コマンド (`CMD_208` 勝敗, `CMD_149` 経過フレーム 30fps 基準 2700=90秒 / 8100=4分30秒, `CMD_150` 撃破数, `TITLE.BIN` クリア判定) および `CHAPTERFLOWINFO.DAT` から、全 20 種の正確な発生ルート・章・解禁方法を抽出・検証。
  - **実装内容**:
    - [runtime/include/force_crash_list.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/force_crash_list.h) / [runtime/src/force_crash_list.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/force_crash_list.cpp): `ForceCrashListData`（`TOORU.WAZ` 読込、全 21 種条件テーブル、`read_runtime_snapshot()`、タブフィルタ、2 列グリッド移動）を新規実装。
    - [runtime/renderer/gotf_font.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/gotf_font.cpp): `kUiUtf8ToSjis` にフォースクラッシュ一覧・条件文で使用する全 116 文字を追加（すべて `0x003B31B0` の 1,292 文字テーブルに収録済みであることを検証）。
    - [runtime/include/app_config.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/app_config.h) / [runtime/src/app_config.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/app_config.cpp) / [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp) / [runtime/src/weapon_chart.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/weapon_chart.cpp): オーバーレイメニューを 9 項目 (`kMenuH = 420`, インデックス 7: `FORCE CRASH LIST`) へ拡張し、十字キー 2 列移動・L1/R1 タブ切替・EE RAM リアルタイム同期を接続。
    - [runtime/renderer/overlay_ui.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/overlay_ui.h) / [runtime/renderer/overlay_ui.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/overlay_ui.cpp) / [runtime/vita/gxm_renderer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/vita/gxm_renderer.cpp) / [runtime/renderer/gl_renderer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/gl_renderer.cpp) / [runtime/renderer/sw_renderer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/renderer/sw_renderer.cpp): 920×504 の 2 列スクロール一覧＋下部詳細パネル画面 `OverlayUiCanvas::render_force_crash_list()` を実装し全レンダラへ統合（GXM では既存のチャート用テクスチャバッファを排他共用しヒープ増加ゼロ）。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) の `app_config_and_ui_controller` を 9 項目メニューへ更新し、新規 `force_crash_list_and_overlay_ui` を追加。`./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **38 / 38 スイート PASS** (`0.60 sec`)、`logs/fc_list_preview.png` にて文字欠け・崩れがないことを視覚確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` (4.7M) のビルド成功を確認。`docs/manual.md` を更新。
- **バトルパート敵多数出現時の 60fps 維持向け最適化（3 コア横断高速化：SE PCM キャッシュ・H3D DMA ビルダー HLE・16 エントリ CLUT キャッシュ・4 頂点 VU1 高速パス・GXM フラットテクスチャ表＆補間キャッシュ）**:
  - **ボトルネック計測（バトル区間 `VSync #7889..#11000` 4,000 Hz `SIGPROF`）**:
    - Core 0（EE）の上位が敵・弾・エフェクトのスプライト数に比例して増大する H3D 頂点 DMA ビルダー＆描画リスト（`func_001f22f0` 7.08%, `func_001042a0` 5.08%, `func_001ef380` 3.98%, `func_00254270`/`00254400` 3.76%, `func_001f2010`/`001f2130` 2.88%, `hle_fixunssfsi` 1.11%）および毎 SE 発音時の `AudioMixer::decode_vag_adpcm` (3.10%) であることを特定。
    - Core 2（DMA/VIF1/VU1/GS）の上位が `GsState::write_hwreg_data` (15.81%), `submit_vu1_2d_strip` (14.52%), `Vif1Vu1::process_vif1_words` (11.29%), `write_clut_points_from_vu1` (9.03%), `execute_dma_channel` (7.42%), `ensure_texture_uploaded` (7.10%, 1 エントリ CLUT キャッシュのスラッシング) であることを特定。
    - Core 1（Vita GXM）側では `submit_scene_with_verts()`（毎論理フレーム 2 回実行）の `std::unordered_map` テクスチャ検索、毎スプライトの `compute_screen_transform()` 呼び出し、`build_interpolated_verts()` での前後フレーム二重 6 頂点 AABB 計算が残存していることを特定。
  - **実装内容**:
    - **Core 0 高速化 ([runtime/include/audio_mixer.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/audio_mixer.h), [runtime/audio/audio_mixer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/audio/audio_mixer.cpp), [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp))**:
      - `AudioMixer` に `se_id` 別オンデマンド PCM キャッシュ (`se_pcm_cache_`) とゼロコピー再生参照 (`PcmVoice::pcm_ptr`/`pcm_len`) を導入し、バトル激戦時の毎 SE デコード＆ヒープ確保を撤廃（`decode_vag_adpcm` 自体も単精度 `float` 化）。
      - H3D ホット関数 6 種（`0x001ef380` DMA パケット commit、`0x001f2010` 頂点パケット flush、`0x001f22f0`/`0x001f2130` テクスチャ有無別頂点出力、`0x00254270`/`0x00254400` 描画リスト push/pop）をネイティブ C++ HLE 化（Main RAM 直接ポインタ書き込み・`__fixunssfsi` 4 回/頂点呼び出し撤廃）。あわせて `hle_h3d_submit_quad_impl` の PAUSE 判定を頂点 0 の X 座標 1 比較で早期棄却し、`0x001f22f0` の毎スプライトフック着脱を撤廃。
    - **Core 2 高速化 ([runtime/include/gs_state.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/gs_state.h), [runtime/gs/gs_state.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/gs/gs_state.cpp), [runtime/vu/vif1_vu1.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/vu/vif1_vu1.cpp))**:
      - `GsState` に 16 エントリダイレクトマップ CLUT キャッシュ、直前 pending スロット 1 発チェック (`last_pending_slot_`)、4 頂点 `TRIANGLE_STRIP` 専用ファストパス（巨大スタック配列と 2 段コピー撤廃）、および 16 KB 以上テクスチャの 1/8 ストライドハッシュを実装。
      - `Vif1Vu1::execute_dma_channel()` で Main RAM / Scratchpad ポインタをループ外キャッシュして `mem_->translate()` 呼び出しを撤廃し、`process_vif1_words()` の先頭 6 条件を単一 `__builtin_expect(..., 0)` ガードへ統合。
    - **Core 1 (Vita GXM) 高速化 ([runtime/vita/gxm_renderer.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/vita/gxm_renderer.cpp))**:
      - `textures_` を `std::unordered_map` から 8,192 スロット固定長オープンアドレッシング配列 (`GxmTexTable`) へ置換。
      - `frame_disp_cfg_` 確定時に `cached_tr_bg_`/`cached_tr_ui_` を事前計算し、バトル時の毎スプライト `compute_screen_transform()` / `is_adv_wide_bg_layer()` を撤廃。
      - `build_interpolated_verts()` で現フレームのクアッド AABB を `cur_quads_cache_` へ保存し次フレームの `prev_quads_cache_` として再利用することで 6 頂点 AABB 計算を半減。あわせて `tex_arena_` リセット閾値を 65% → 75% へ引き上げ。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) に `battle_multi_enemy_perf_optimizations` を追加し、`./scripts/translate.sh` → `./scripts/build-linux.sh && ./build/linux-x86_64/cpu_tests` にて全 **39 / 39 スイート PASS** を確認。
    - バトル区間 `VSync #7889..#11000` の `SIGPROF` 比較で、`decode_vag_adpcm` (3.10% → 0%)、`submit_vu1_2d_strip` (14.52% → 4.79%, 約 3 倍高速化)、`execute_dma_channel` (7.42% → 3.42%, 約 2.2 倍高速化)、および H3D 頂点・リスト関数群の大幅削減と描画結果完全一致 (`Draws=4,852,823`, `Tris=4,962,148`, `flush=0`) を確認。
    - `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` の再ビルド成功を確認。
- **バトル UI の FC（フォースクラッシュ）ゲージ満タン時パルス発光エフェクトの実装**:
  - **ゲーム内部解析 (`SLPM_659.04`: `func_0019fea0`, `0x0030fe70`)**:
    - バトルゲージ描画関数は `func_0019fea0` の 1 箇所のみ（テーブル `0x0030fe70` = `[空, func_0019fea0]`）であり、`gdata = *(obj + 56)`（`+0: X`, `+4: Y`, `+40: unit_obj`）→ `udata = *(unit_obj + 56)` の `*(int16_t*)(udata + 58)` が FC ゲージ値（最大 `10000`）であることを特定。
    - FC ゲージの描画領域は仮想座標系上で `[gdata.x + 169 .. gdata.x + 180] × [gdata.y + 4 .. gdata.y + 36]`（満タン時 `11×32` px、味方・敵共通）であり、原作では満タン時にテクスチャ切り出し X (`228 → 244`) が切り替わるのみであることを確認。
  - **実装内容**:
    - [runtime/include/hle.h](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/include/hle.h) / [runtime/src/hle_ps2sdk.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/runtime/src/hle_ps2sdk.cpp): `compute_fc_gauge_glow_pulse()`（36 論理フレーム ≒ 1.2 秒周期・`[0.25 .. 1.0]` の滑らかなコサイン波）、`read_battle_gauge_fc_info()`、`read_battle_gauge_tex_id()`、および `0x0019fea0` ラップフック `hle_battle_draw_gauge()` を実装・登録。
    - 元の `func_0019fea0` 描画直後に `fc_val >= 10000` を検知した全機体（自機・味方・敵機すべて）の FC ゲージへ、FC ゲージ自身の満タン用スプライト（`u=[244..255], v=[336..368]`, 下が細く上に広がる実形状のアルファマスク付き）をゲーム本体の H3D 描画関数（`func_0010bfb0` スケール 1.0・`func_0010b6b8` カラー設定・`func_0011d078` `blend_mode=1` 加算合成・`func_0010b780` カラーリセット）で重ねてパルス発光させる構成とした（上下左右 ±1px のごく薄い輪郭グロー＋本体位置の明るいコア加算）。長方形はみ出しゼロで枠形状に厳密フィットし、PS Vita (GXM) / Linux (OpenGL / Software) の全バックエンドおよび 848×448 ワイドスクリーン・60fps 補間に完全整合。
  - **検証結果**:
    - [tests/cpu_tests.cpp](file:///G:/マイドライブ/Antigravity/PS2/BALDR-FORCE-EXE-Vita/tests/cpu_tests.cpp) に `battle_fc_gauge_full_glow`（パルス波形周期・範囲、ゲージテクスチャ ID・味方/敵ゲージ読取＆不正ポインタ耐性、未満タン非描画、満タン時 5 パス形状フィット加算スプライト座標・UV・アルファ・`$sp`/`$ra` 保存）を追加。
    - `./scripts/translate.sh`（`func_0019fea0` への HLE ガード注入確認）→ `./scripts/build-linux.sh` にて全 **40 / 40 スイート PASS**、Linux 実ゲーム 1,200 フレーム回帰、および `./scripts/build-vita.sh` にて `build/vita/baldrforce-vita.vpk` のビルド成功を確認。
