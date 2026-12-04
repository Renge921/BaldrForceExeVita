# 音声・ボイスフォーマット解析レポート (`docs/voice_format.md`)

PS2版『BALDR FORCE EXE』(`SLPM_659.04`) で使用されている 3 系統のサウンドデータおよび IOP モジュール `MODULES/HCS/STREAM.IRX` の解析結果をまとめます。

---

## 1. 3 系統サウンドの全体構成

| 系統 | 用途 | データファイル | 実フォーマット | EE 側再生経路 (HLE フック対象) |
| :---: | :--- | :--- | :--- | :--- |
| **系統 1** | BGM / ボイスSE | `BGM.AFS` (53 曲, 192.5 MB)<br>`VSE.AFS` (1,421 曲, 56.6 MB) | CRI AFS コンテナ + **CRI ADX v3/v4**<br>(`24000 Hz`, Stereo/Mono, 18B/32samples) | `ADXF_LoadPartitionNw` (`0x00208df8`)<br>`ADXT_StartAfs` (`0x002116a8`)<br>`ADXT_StartFname` (`0x002117a0`) |
| **系統 2** | 効果音 (SE) | `SE.MSH` (2,944 B, 180 音)<br>`SE.MSB` (1,791,328 B) | **PS2 SPU2 VAG ADPCM**<br>(`11025`/`22050 Hz`, 16B/28samples) | `CStream` (`0x001193b0` / `0x00119690`)<br>→ `STREAM.IRX` (`multi_streamer`, SID `0x00012345`) |
| **系統 3** | キャラボイス | `VOICE.HED`/`NAM`/`MRG` (399.7 MB)<br>`VOICE2.HED`/`NAM`/`MRG` (460.4 MB) | **Lip-Sync (`LV7\0`/`LV,\0`) + `MZX0` 圧縮 CRI ADX**<br>(`24000 Hz`, Mono, `"(c)CRI"`) | EE 側リコンパイル済み `MZX0` 展開<br>→ `ADXT_StartMem` (`0x00211840`) |

---

## 2. 系統 3: `VOICE.MRG` / `VOICE2.MRG` の詳細構造

`VOICE.NAM` / `VOICE2.NAM` は 8 バイト固定長 ASCII 名（`TR0001\0\0`, `TR0002\0\0`, ...）、`VOICE.HED` / `VOICE2.HED` は各エントリのセクタ位置・サイズテーブルを保持します。

`VOICE.MRG` 先頭エントリ（`TR0001`）のバイナリダンプ:
```
0x0000: 4c 56 37 00 00 00 00 00 00 01 00 0e 00 12 15 16  | LV7.............
...
0x0038: 00 00 00 4d 5a 58 30 25 bb 00 00 1f 80 00 00 20  | ...MZX0%....... 
0x0048: 10 00 00 01 00 00 5d c0 00 02 0c 5f 12 03 06 00  | ......]...._....
0x0058: 12 0c 2b 28 63 29 43 52 49 ...                   | ..+(c)CRI...
```

1. **Lip-Sync ヘッダ (`0x00..0x3A`)**:
   - 先頭 4 バイトが `"LV7\0"` (`4c 56 37 00`) または `"LV,\0"` (`4c 56 2c 00`)（`LV` + エンベロープ長文字 + NUL）。
   - 続くバイト列は ADV パートのキャラクター立ち絵の口パク制御用フレーム音量エンベロープ（`0x00..0x1F`）。
2. **`MZX0` 圧縮ブロック (`0x3B..`)**:
   - 戯画 / HuneX 共通の LZ 圧縮フォーマット `"MZX0"`（マジック 4B + 展開後サイズ 4B リトルエンディアン）。
   - 展開後の先頭は `80 00 00 20 03 12 04 01 00 00 5d c0 ... "(c)CRI"` であり、**標準 CRI ADX（24,000 Hz モノラル）** です。
3. **再生フロー**:
   - ゲーム本体（静的リコンパイル済み EE コード）が `ADXF_Open` / `ADXF_Seek` / `ADXF_ReadNw` で `VOICE.MRG` / `VOICE2.MRG` から該当エントリを読み込み、`LV*` 口パクデータを取り出した上で `MZX0` を EE RAM へ展開します。
   - 展開完了後、ボイス専用 ADXT ハンドル（`0x002590E8`）に対して **`ADXT_StartMem(handle, adx_mem_addr)` (`0x00211840`)** を呼び出します。
   - したがって、`ADXT_StartMem` を HLE フックして `AudioMixer::adxt_start_mem()` へ渡すことで、口パク同期を保ったまま `VOICE.MRG` / `VOICE2.MRG` の全キャラボイスを CRI ADX ソフトウェアデコーダでネイティブ再生できます。

---

## 3. 系統 2: `SE.MSH` + `SE.MSB` と `MODULES/HCS/STREAM.IRX`

- **`STREAM.IRX`** (113,685 B, MIPS R3000 IOP ELF):
  - モジュール名: `multi_streamer` (`"Fujii Stream IRX Thread Start."`)、インポート: `libsd`, `cdvdman`。
  - EE 側の `CStream` クラス（`0x001193b0` 初期化, SID `0x00012345`）から SIF RPC (`0x001194b8`) 経由で SPU2 波形転送・発音コマンドを受信します。
- **`SE.MSH`** (2,944 B):
  - `+0x00`: ファイル全体サイズ (`0x0B80` = 2,944 B)
  - `+0x08`: 登録 SE 数 (`0x00B4` = 180 音)
  - `+0x0C` 以降: 16 バイト/エントリ × 180 の配列:
    - `+0x00` (`uint32_t`): `size`（`SE.MSB` 内の VAG データバイト長）
    - `+0x04` (`uint32_t`): `flags`
    - `+0x08` (`uint32_t`): `offset`（`SE.MSB` 内のバイトオフセット）
    - `+0x0C` (`uint32_t`): `sample_rate`（`0x2B11` = 11,025 Hz または `0x5622` = 22,050 Hz）
- **`SE.MSB`** (1,791,328 B):
  - 標準 PS2 SPU2 VAG ADPCM（16 バイトブロック → 28 サンプル、予測フィルタ 5 種 + 4-bit ニブル + 終了フラグ `1`/`7`）。
- **再生フック**:
  - `CStream::PlaySe` (`0x00119690`, 引数: `$a1 = se_id`, `$a2 = ch`, `$t0 = volL`, `$t1 = volR`) を HLE フックし、`AudioMixer::play_se()` で VAG ADPCM をソフトウェアデコードして 44.1 kHz ステレオミキサへ出力します。
