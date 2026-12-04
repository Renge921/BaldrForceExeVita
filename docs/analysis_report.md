# Phase 1: PS2版『BALDR FORCE EXE』バイナリ・アセット解析レポート

- **対象タイトル**: BALDR FORCE EXE (PS2 / NTSC-J)
- **プロダクトID / 実行ファイル**: `SLPM_659.04` (`VER = 1.03`, `VMODE = NTSC`)
- **開発基盤**: HuneX PS2 共通エンジン (`H3D` / `HCS`) + PS2 SDK 2.8.0 + CRI Middleware (ADX / AFS, Apr 2004 ビルド)

---

## 1. ディスク内アセット構成 (`assets/disc/`)

### 1.1 ルート・システム・アーカイブファイル一覧

| パス | サイズ (Bytes) | サイズ (目安) | フォーマット / マジック | 推測される用途・構造 |
| :--- | ---: | ---: | :--- | :--- |
| `SYSTEM.CNF` | 54 | 54 B | テキスト | `BOOT2 = cdrom0:\SLPM_659.04;1`, `VER = 1.03`, `VMODE = NTSC` |
| `SLPM_659.04` | 2,923,776 | 2.79 MB | ELF32 (MIPS R5900) | メイン EE 実行ファイル |
| `0FLISTDV.DIR` | 202 | 202 B | テキスト (18行) | ディスク上の常駐・アーカイブ対象ファイルリスト |
| `ALLPAC.HED` | 84,528 | 82.5 KB | 8B/エントリ (10,566件) | `ALLPAC.MRG` 用セクタオフセット・サイズ索引（末尾2件は `0xFFFFFFFF` 終端） |
| `ALLPAC.NAM` | 250,208 | 244.3 KB | 32B固定長 (7,819件) | `ALLPAC.MRG` 内のファイル名テーブル（有効 7,818件） |
| `ALLPAC.MRG` | 326,199,296 | 311.1 MB | `mrgd00` (セクタ単位) | メインゲームデータアーカイブ（画像・スクリプト・マップ・アニメ等） |
| `PARTS.HED` | 120 | 120 B | 8B/エントリ (15件) | `PARTS.MRG` 用索引 |
| `PARTS.MRG` | 217,088 | 212.0 KB | `mrgd00` (`count=5`) | パーツ・UI系データアーカイブ |
| `GOTF.MRG` | 589,720 | 575.9 KB | `mrgd00` (`count=16`) | ゴシックフォント（ビットマップグリフ）データ |
| `SE_NAM.MRG` | 51,384 | 50.2 KB | `mrgd00` (`count=3`) | 効果音名テーブル / マッピングデータ |
| `SE.MSH` | 2,944 | 2.9 KB | 独自ヘッダ | 効果音バンクヘッダ（波形オフセット・サンプルレート等） |
| `SE.MSB` | 1,791,328 | 1.71 MB | PS2 ADPCM (VAG波形) | SPU2 転送用オンメモリ効果音波形データ |
| `VOICE.HED` | 80,000 | 78.1 KB | 8B/エントリ (10,000件) | `VOICE.MRG` 用索引 |
| `VOICE.NAM` | 79,986 | 78.1 KB | 8B固定長 (`TR0001` 等) | `VOICE.MRG` 音声ID名テーブル |
| `VOICE.MRG` | 399,701,688 | 381.2 MB | 先頭 `LV7\0` | キャラクター音声アーカイブ 1（ストリーム再生用圧縮音声） |
| `VOICE2.HED` | 90,744 | 88.6 KB | 8B/エントリ (11,343件) | `VOICE2.MRG` 用索引 |
| `VOICE2.NAM` | 90,730 | 88.6 KB | 8B固定長 (`105039` 等) | `VOICE2.MRG` 音声ID名テーブル |
| `VOICE2.MRG` | 460,362,864 | 439.0 MB | 先頭 `LV,\0` | キャラクター音声アーカイブ 2（ストリーム再生用圧縮音声） |
| `BGM.AFS` | 192,509,952 | 183.6 MB | `AFS\0` (53ファイル) | CRI ADX 形式の BGM コンテナ (`01long.adx`, `02.adx`, ...) |
| `VSE.AFS` | 56,600,576 | 54.0 MB | `AFS\0` (1,421ファイル) | CRI ADX 形式のボイスSE / システム音声 (`Abort.adx`, `Chapter01.adx`, ...) |
| `BALD_OP.PSS` | 183,664,644 | 175.2 MB | MPEG-2 PS (`00 00 01 ba`) | オープニングムービー 1 |
| `OPENING2.PSS` | 183,631,876 | 175.1 MB | MPEG-2 PS | オープニングムービー 2 |
| `BALD_NEK.PSS` | 181,043,204 | 172.7 MB | MPEG-2 PS | ムービー (NEK) |
| `BALD_HKK.PSS` | 140,853,252 | 134.3 MB | MPEG-2 PS | ムービー (HKK) |
| `BALD_ADV.PSS` | 115,097,604 | 109.8 MB | MPEG-2 PS | アドベンチャーパート関連ムービー |
| `PLAYDEMO.PSS` | 98,746,372 | 94.2 MB | MPEG-2 PS | プレイデモムービー |
| `JYOCHU/MEMDAT.BIN` | 10,240 | 10.0 KB | 先頭 `HFU2` | メモリーカードセーブ用常駐データ（アイコン・メタデータ等） |

### 1.2 IOP モジュール一覧 (`assets/disc/MODULES/`)

| パス | サイズ (Bytes) | モジュール識別子 / 役割 |
| :--- | ---: | :--- |
| `MODULES/HCS/CRI_ADXI.IRX` | 58,021 | `CRI_ADX_Driver` (CRI ADX 用 IOP 音声ドライバ、`libsd` 依存) |
| `MODULES/HCS/STREAM.IRX` | 113,685 | `multi_streamer` (HuneX 独自ストリーム音声ドライバ、`libsd` / `cdvdman` 依存、`VOICE*.MRG` 再生用と推測) |
| `MODULES/SCE/IOPRP280.IMG` | 269,889 | SCE PS2 SDK 2.8.0 IOP イメージ (`CDVDMAN`, `CDVDFSV` 等) |
| `MODULES/SCE/CDVDSTM.IRX` | 34,705 | `cdvd_st_driver` (CD/DVD ストリーミングドライバ) |
| `MODULES/SCE/LIBSD.IRX` | 28,605 | `PsIIlibsd 2800` (SPU2 低レベルサウンドドライバ) |
| `MODULES/SCE/SDRDRV.IRX` | 9,161 | `sdr_driver` (EE からの `sceSdRemote` RPC 受付ドライバ) |
| `MODULES/SCE/SIO2MAN.IRX` | 6,641 | `sio2man` (SIO2 バスドライバ) |
| `MODULES/SCE/PADMAN.IRX` | 43,813 | `padman` (コントローラドライバ) |
| `MODULES/SCE/MCMAN.IRX` | 95,909 | `mcman` (メモリーカードマネージャ) |
| `MODULES/SCE/MCSERV.IRX` | 7,417 | `mcserv` (メモリーカード SIF RPC サーバ) |
| `MODULES/SCE/USBD.IRX` | 34,969 | `USB_driver` v1.1.0 (ELF 内からのロード文字列なし、標準同梱と推測) |
| `MODULES/SCE/USBPRT.IRX` | 19,706 | USB プリンタドライバ (同上) |

### 1.3 主要アーカイブの内部構造

1. **`ALLPAC.HED` / `ALLPAC.NAM` / `ALLPAC.MRG` (HuneX `mrgd00` 形式)**
   - `ALLPAC.NAM` は 32 バイト固定長レコード（ファイル名 ASCII + `\0` パディング + 末尾 `\r\n`）で **7,818 件** の有効ファイル名を格納。
   - 拡張子内訳: `.BMP` (4,077), `.GRP` (2,264), `.ANI` (318), `.BIN` (283), `.MAP` (155), `.SPR` (152), `.MZX` (146, 圧縮スクリプト/データ), `.MPS` (127), `.CPU` (110, AIデータ), `.WAZ` (108, 武装・技データ), `.DAT` (75), `.LST` (2), `.NON` (1)。
   - `ALLPAC.HED` は 8 バイト/エントリ（計 10,566 件: 通常 6,279 件 + 上位ビットフラグ付き `0x20000000` 4,285 件 + 終端 `0xFFFFFFFF` 2 件）。`ALLPAC.MRG` は 2,048 バイト（CD/DVD セクタ）境界にアラインされた `mrgd00` チャンクを連結した構造。
2. **`BGM.AFS` / `VSE.AFS` (CRI AFS コンテナ)**
   - 標準 `AFS\0` ヘッダ + 8 バイト/エントリの `(offset, size)` テーブル + 末尾ファイル名ディレクトリ（48 バイト/エントリ）。
   - `BGM.AFS`: 53 ファイル（先頭 `01long.adx`, `0x8000` ADX ヘッダ確認済み）。
   - `VSE.AFS`: 1,421 ファイル（先頭 `Abort.adx`, `0x8000` ADX ヘッダ確認済み）。
3. **`VOICE*.HED` / `VOICE*.NAM` / `VOICE*.MRG`**
   - 20,000 件超の音声データを格納。`MRG` 先頭が `LV7\0` / `LV,\0` であり、`STREAM.IRX` (`multi_streamer`) でストリームデコードされる独自圧縮音声フォーマットと推測される。

---

## 2. メイン ELF (`SLPM_659.04`) 解析

### 2.1 ELF 基本情報

- **フォーマット**: `ELF32`, Little-Endian, MIPS R5900 (`Flags: 0x20920001, noreorder, 5900, mips3`)
- **エントリーポイント**: `0x00100134` (`crt0`)
- **メイン関数 (`main`)**: `0x00100590` (`crt0` の `0x00100364: jal 0x00100590` より特定)
- **`$gp` 初期値**: `0x003cf470`
- **ヒープ開始 (`_end`)**: `0x005c612c`
- **プログラムヘッダ**: `LOAD` セグメント 1 つのみ
  - `Offset: 0x001000`, `VAddr/PAddr: 0x00100000`, `FileSiz: 0x2c76a4` (2,913,956 B), `MemSiz: 0x4c612c` (5,005,612 B ≒ 4.77 MB), `Flags: RWE`
- **シンボルテーブル**: ストリップ済み（`.symtab` なし）。ただし C++ RTTI（Itanium ABI / GCC 3.x 形式）のクラス名文字列が `.rodata` に約 208 個残存（例: `CGameMgr`, `CStreamCore`, `CMemCardMgr`, `CPadMgr`, `CAnimeManager`, `CBitmap` 等）。

### 2.2 セクション・メモリマップ

| # | セクション名 | タイプ | 仮想アドレス (VMA) | ファイルオフセット | サイズ (Hex) | サイズ (Bytes) | フラグ | 備考 |
| :-: | :--- | :--- | :---: | :---: | :---: | ---: | :-: | :--- |
| 1 | `.text` | PROGBITS | `0x00100000` | `0x001000` | `0x1544a0` | 1,393,824 | AX | EE 機械語 (348,456 命令) |
| 2 | `.vutext` | PROGBITS | `0x002544a0` | `0x1554a0` | `0x001080` | 4,224 | AX | VU1 マイクロコード (3 ブロック) |
| 3 | `.ctors` | PROGBITS | `0x00255520` | `0x156520` | `0x000014` | 20 | WA | C++ 静的コンストラクタ 3 件 (`0x14bfc8`, `0x1874a8`, `0x1f3000`) |
| 4 | `.dtors` | PROGBITS | `0x00255534` | `0x156534` | `0x000010` | 16 | WA | C++ 静的デストラクタ 2 件 (`0x14bfe8`, `0x1874c8`) |
| 5 | `.reginfo` | MIPS_REGINFO | `0x00255544` | `0x2c873c` | `0x000018` | 24 | - | MIPS レジスタ情報 |
| 6 | `.data` | PROGBITS | `0x00255580` | `0x156580` | `0x153588` | 1,389,960 | WA | 初期化済みデータ・vtable 等 |
| 7 | `.eh_frame` | PROGBITS | `0x003a8b08` | `0x2a9b08` | `0x000ef4` | 3,828 | WA | C++ 例外アンワインド情報 |
| 8 | `.jcr` | PROGBITS | `0x003a99fc` | `0x2aa9fc` | `0x000004` | 4 | WA | Java クラス登録 (未使用) |
| 9 | `.vudata` | PROGBITS | `0x003a9a00` | `0x2aaa00` | `0x000000` | 0 | WA | 空 |
| 10 | `.rodata` | PROGBITS | `0x003a9a00` | `0x2aaa00` | `0x01d990` | 121,232 | A | 定数・文字列・RTTI・ジャンプテーブル |
| 11 | `.gcc_except_table` | PROGBITS | `0x003c7400` | `0x2c8400` | `0x000060` | 96 | WA | C++ 例外テーブル |
| 12 | `.sdata` | PROGBITS | `0x003c7480` | `0x2c8480` | `0x000224` | 548 | WAp | `$gp` 相対スモールデータ |
| 13 | `.sbss` | NOBITS | `0x003c7700` | `0x2c8700` | `0x000044` | 68 | WAp | `$gp` 相対ゼロ初期化データ |
| 14 | `.bss` | NOBITS | `0x003c7780` | `0x2c873c` | `0x1fe9ac` | 2,091,436 | WA | 未初期化データ (約 2.0 MB) |
| 15 | `.vubss` | NOBITS | `0x005c612c` | `0x2c873c` | `0x000000` | 0 | WA | 空 |
| 17–21 | `.DVP.ovly*` | LOPROC | `0x00000000` | `0x2c8754` | `0x0010f6` | 4,342 | W/WX | VU1 マイクロコードの DVP オーバーレイ情報（非ロード） |

### 2.3 `.text` 領域のモジュール配置マップと主要関数アドレス候補

文字列参照および `crt0` 解析により、`.text` (`0x00100000`–`0x002544a0`) は明確な層構造でリンクされていることが判明した。

| アドレス範囲 (概算) | モジュール / ライブラリ | 特定された主要関数・エントリ候補 |
| :--- | :--- | :--- |
| `0x00100000` – `0x0010058f` | `crt0` | `_start` = `0x00100134` |
| `0x00100590` – `0x001e5fff` | **ゲーム本体 (C++)** | `main` = `0x00100590`, `bgm.afs` オープン付近 = `0x00111898`, `vse.afs` オープン付近 = `0x00112090`, `allpac.nam` 読込付近 = `0x00121b40` |
| `0x001e6000` – `0x001f7d8f` | **H3D エンジン (HuneX)** | IOP/IRX 初期化 (`ioprp280.img`) = `0x001e6010`, ヒープ初期化 = `0x001e6488`, `.vutext` 転送 = `0x001f0bc8` (`ref@0x001f0c78 -> 0x002544a0`), `H3D` CD オープン = `0x001f6e58`, `H3D` `sceOpen` = `0x001f6fbc` |
| `0x001f7d90` – `0x001f8a97` | **PS2 SDK: `libgraph`** | `sceGsPutDrawEnv` = `0x001f7d90`, `sceGsSyncPath` = `0x001f7f10`, `sceGsExecStoreImage` = `0x001f8368` |
| `0x001f8a98` – `0x001fb02f` | **PS2 SDK: `libdma`** | `sceDmaSync` = `0x001f8a98` / `0x001f8b08` |
| `0x001fb030` – `0x001fca27` | **PS2 SDK: `libcdvd`** | `sceCdSearchFile` = `0x001fb030`, `sceCdInit` = `0x001fb8a0`, `sceCdDiskReady` = `0x001fbb80`, `sceCdStRead` = `0x001fc648`, `sceCdStPause` = `0x001fc7d4`, `sceCdStResume` = `0x001fc824`, `sceCdStStat` = `0x001fc87c` |
| `0x001fca28` – `0x001feb57` | **PS2 SDK: `libpad`** | `scePad` SIF DMA 処理 = `0x001fca28`, モジュールバージョンチェック = `0x001fcb40` |
| `0x001feb58` – `0x00200c0f` | **PS2 SDK: `libmc`** | `sceMcUdCheckNewCard` = `0x001feb58` |
| `0x00200c10` – `0x00207ca7` | **PS2 SDK: `libmpeg` / `libipu`** | `sceMpegGetPicture` = `0x00200c10` |
| `0x00207ca8` – `0x0020926b` | **PS2 SDK: `libsdr`** | `sceSdRemoteInit` = `0x00207ca8` |
| `0x0020926c` – `0x0023a31f` | **CRI ADX ミドルウェア** | `ADXF_GetPtStat` = `0x0020926c`, `ADXF_Open` = `0x00209750`, `dvCiOpen` = `0x00216b98`, `PS2RNA_Init` = `0x0021aacc` / `0x0021b288`, `SRD` エラー処理 = `0x00226d50`, `htCiOpen` = `0x00228878` |
| `0x0023a320` – `0x0025449f` | **`libc` / `libm` / `libkernl`** | `atexit` = `0x0023a320`, `exit` = `0x0023a3e0`, EE Syscall スタブ群 = `0x00243100`–`0x002439a0` (`FlushCache` = `0x002437a0`), `_init` = `0x00254458`, `_fini` = `0x0025447c` |

### 2.4 文字列テーブルから特定された PS2 SDK・ミドルウェア API

- **Graphics / DMA (`libgraph`, `libdma`)**: `sceGsPutDrawEnv`, `sceGsSyncPath`, `sceGsExecStoreImage`, `sceDmaSync` (VIF1/GIF/DMA Ch.1・Ch.2 使用)
- **CD/DVD & File I/O (`libcdvd`, `libkernl`)**: `sceCdInit`, `sceCdSearchFile`, `sceCdDiskReady`, `sceCdGetError`, `sceCdBreak`, `sceCdStRead`, `sceCdStPause`, `sceCdStResume`, `sceCdStStat`, `sceOpen`, `sceClose`, `sceRead`, `sceLseek`, `sceLseek64`, `sceIoctl`
- **SIF / IOP (`libkernl`, `libsif`)**: `sceSifSetDma`, `sceSifAllocIopHeap`
- **Input / Memory Card (`libpad`, `libmc`)**: `libpad` (SIF DMA 経由), `sceMcUdCheckNewCard`
- **Audio (`libsdr`, CRI ADX)**: `sceSdRemoteInit`, `ADXT/PS2EE Ver.9.19`, `ADXPS2 Ver.2.52`, `ADXF/PS2EE Ver.7.14`, `AHX/PS2EE Ver.1.36`, `PS2RNA Ver 1.26`, `CVFS/PS2EE Ver.2.35`, `DVCI/PS2EE Ver.2.70`, `SRD/PS2EE Ver.2.19`, `SJ/PS2EE Ver.6.23`
- **Movie (`libmpeg`, `libipu`)**: `sceMpegGetPicture` (`.PSS` MPEG-2 再生用)

---

## 3. 命令セット解析（MMI / VU0 / VU1 / ハードウェアアクセス）

`.text` 内の全 **348,456 命令** をスキャンした結果は以下の通り。

### 3.1 命令カテゴリ別集計

| 命令カテゴリ | 命令数 | 全体比 | 主な内訳・備考 |
| :--- | ---: | ---: | :--- |
| 総命令数 (`.text`) | 348,456 | 100.00% | `0x00100000` – `0x002544a0` |
| FPU (`COP1` / `LWC1` / `SWC1`) | 9,396 | 2.70% | 単精度浮動小数点演算 |
| MMI (opcode `0x1c`) | **659** | **0.19%** | `MULT1`(126), `PADDH`(74), `PSRLH`(50), `QFSRV`(48), `PCPYLD`(41), `PEXTLB`(36), `PNOR`(30), `PAND`(30), `PADDUW`(29), `PCPYUD`(27), `PEXTUB`(18), `POR`(15), `PADDW`(15), `PSUBB`(15), `PHMADH`(12), `MADD`(10) 等 |
| 128-bit Load/Store (`LQ` / `SQ`) | **481** | **0.14%** | `LQ`: 256 命令, `SQ`: 225 命令 |
| VU0 マクロ (`COP2` / `LQC2` / `SQC2`) | **538** | **0.15%** | `COP2`: 357 命令 (`QMTC2`: 29, `CFC2`: 12, `CTC2`: 10, ベクトル演算 306), `LQC2`: 126, `SQC2`: 55 |
| 間接呼び出し (`JALR`) | 1,129 | 0.32% | C++ vtable 呼び出し・関数ポインタ |
| 間接ジャンプ (`JR` != `$ra`) | 132 | 0.04% | `switch` ジャンプテーブル等 |
| システム制御 (`SYSCALL` / `CACHE` / `SYNC` / `COP0`) | 329 | 0.09% | `SYSCALL`: 167 箇所（大半は `libkernl` スタブ）, `CACHE`: 17 箇所, `SYNC`: 77 箇所, `COP0`: 68 箇所 |

### 3.2 MMI・VU0 のアドレス分布と局所性

- **VU0 マクロ命令 (538 命令) の 98.7% は H3D / SDK 領域 (`0x001e0000`–`0x001fffff`) に集中**:
  - `0x001e0000`–`0x001effff`: 224 命令
  - `0x001f0000`–`0x001fffff`: 307 命令
  - `0x00230000`–`0x0023ffff`: 7 命令
  - **ゲーム本体 (`0x00100000`–`0x001dffff`) には VU0 命令が 0 命令**。
- **MMI / `LQ` / `SQ` (1,140 命令) の大半もライブラリ領域に集中**:
  - `0x00200000`–`0x0024ffff` (CRI ADX / `libc` / `libkernl`): 838 命令 (73.5%)
  - `0x001e0000`–`0x001fffff` (H3D / PS2 SDK): 163 命令 (14.3%)
  - `0x00100000`–`0x001dffff` (ゲーム本体 + `crt0`): 139 命令 (12.2%、うち 46 命令は `crt0` のレジスタ初期化)

### 3.3 VU1 マイクロコード (`.vutext` / `.DVP.overlay.*`)

`.vutext` (`0x002544a0`–`0x00255520`, 計 **4,224 バイト**) は `.DVP.ovlytab` により 3 ブロックに分割されている。

| オーバーレイ名 | EE ロードアドレス (LMA) | VU 仮想アドレス (VMA) | サイズ |
| :--- | :---: | :---: | :---: |
| `.DVP.overlay..0x0.2128841400.22.0` | `0x002544b0` | `0x00000000` | `0x0800` (2,048 B) |
| `.DVP.overlay..unknvma.1660198825.476.1` | `0x00254cb8` | `0x00000800` | `0x0800` (2,048 B) |
| `.DVP.overlay..unknvma.1660198825.1112.2` | `0x002554c0` | `0x00001000` | `0x0060` (96 B) |

- `.vutext` を参照する箇所は `.text` 内で **1 箇所のみ** (`0x001f0c78` in `func~0x001f0bc8`, H3D エンジン内)。総量が約 4KB と極めて小さく、静的解析による HLE 置換または C++ 変換が十分可能。

### 3.4 ハードウェアレジスタ / Scratchpad 参照 (`LUI` 集計)

- `0x10000000` (DMAC / タイマ / INTC / IPU / VIF / GIF): 434 箇所
- `0x10010000` (DMAC / FIFO 周辺): 6 箇所
- `0x11000000` (VU0/VU1 メモリ直接アクセス): 16 箇所
- `0x12000000` (GS 特権レジスタ): 34 箇所
- `0x70000000` (Scratchpad RAM 16KB): 18 箇所

---

## 4. 静的リコンパイル上のリスク評価と対策

| リスク項目 | 発生有無 / 深刻度 | 解析根拠 | 推奨対策 |
| :--- | :---: | :--- | :--- |
| **自己書き換えコード (SMC)** | **なし / 極低** | `CACHE` 命令は全 17 箇所すべて `libkernl` (`0x00243d70`, `0x00243e94`, `0x00245c98`) に限定。動的コード生成の痕跡なし。 | 特別な JIT 機構は不要。`FlushCache` は no-op HLE で対応可能。 |
| **EE コードオーバーレイ / 動的 ELF ロード** | **なし / 極低** | ディスク上の EE 実行ファイルは `SLPM_659.04` のみ。`ExecPS2`/`LoadElf` 呼び出しなし。`.DVP.overlay.*` は VU1 用 (4KB) のみ。 | 単一 ELF の静的リコンパイルで完結可能。 |
| **C++ 間接呼び出し・ジャンプテーブル** | **あり / 中** | `JALR` 1,129 箇所、`JR != $ra` 132 箇所。C++ 仮想関数 (vtable) および `switch` 文が多数存在。 | 全関数エントリアドレスを登録したディスパッチテーブルと、`.rodata` のジャンプテーブル解析をリコンパイラに実装。 |
| **VU0 マクロ & VU1 マイクロコード** | **あり / 中** | VU0 は 538 命令（H3D/SDK に集中）、VU1 は `.vutext` 4,224 B（参照 1 箇所のみ）。 | VU0 命令はリコンパイラで C++ (float4 / NEON) へ直接変換。VU1 は H3D 描画層または 3 ブロックを個別に HLE / 静的変換。 |
| **MMI 128-bit SIMD 命令** | **あり / 低〜中** | MMI 659 命令 + `LQ`/`SQ` 481 命令（全体の 0.33%）。CRI ADX デコーダと `libc` に集中。 | CRI ADX を HLE 置換すれば大部分を回避可能。残余の汎用 MMI/LQ/SQ は C++ 128-bit 構造体（Vita では NEON 最適化）で実装。 |
| **IOP モジュール依存 (`CRI_ADXI`, `STREAM.IRX` 等)** | **あり / 高** | IOP (R3000) はエミュレートしない方針。特に独自 `STREAM.IRX` (`VOICE*.MRG`) と `CRI_ADXI.IRX` (`BGM.AFS`/`VSE.AFS`) の再現が必要。 | PS2 SDK 層 (`libcdvd`, `libpad`, `libmc`, `libsdr`) および CRI ADX / `STREAM.IRX` の呼び出し境界を HLE 置換。`VOICE*.MRG` (`LV7`/`LV,`) のデコード仕様は別途解析が必要。 |
| **MPEG-2 動画再生 (`*.PSS` / `libmpeg`)** | **あり / 中** | 6 本の `.PSS` 動画（計約 861 MB）を `sceMpegGetPicture` / IPU 経由で再生。 | `libmpeg` 関数境界をフックし、Linux (FFmpeg/libmpeg2) および Vita (`SceAvPlayer` またはソフトウェアデコード) へ HLE マッピング。 |
| **ハードウェアレジスタ / Scratchpad 直接アクセス** | **あり / 中** | `0x1000xxxx` (434 箇所), `0x1200xxxx` (34 箇所), `0x7000xxxx` (18 箇所)。 | SDK (`libgraph`/`libdma`) 境界での HLE 化に加え、直接アクセス箇所は MMIO ディスパッチおよび 16KB Scratchpad 配列で対応。 |
| **C++ 例外 (`.eh_frame`)** | **あり / 低** | `.eh_frame` (3,828 B), `.gcc_except_table` (96 B) が存在。 | 実際に `throw` される箇所の有無を Phase 2 以降で確認。未使用であれば無視可能。 |

---

## 5. 次フェーズに向けた提言

1. **HLE 境界の設計**: `.text` のモジュール境界が極めて綺麗に分離しているため、`0x001f7d90` 以降の PS2 SDK (`libgraph`, `libdma`, `libcdvd`, `libpad`, `libmc`, `libmpeg`, `libsdr`)・CRI ADX・`libkernl` syscall を関数単位で HLE フックする構成が最も効率的。
2. **最優先の追加解析対象**:
   - `ALLPAC.HED` / `ALLPAC.MRG` (`mrgd00`) の展開アルゴリズム確認
   - `VOICE.MRG` / `VOICE2.MRG` (`LV7`/`LV,`) および `STREAM.IRX` の音声フォーマット解析
   - `.vutext` (`0x002544a0`, 4,224 B) の VU1 マイクロコード逆アセンブル
