#!/usr/bin/env python3
"""
PS2 -> PS Vita Static Recompilation Project Scaffolder

本リポジトリ（BALDR-FORCE-EXE-Vita）の汎用基盤（MIPS R5900 静的リコンパイラ、
EE/GS/VIF1/VU1/GXM 3コア並列ランタイム、ISO 9660 直接マウント、Clang+ThinLTO
Vita ビルド基盤）をコピーし、新規 PS2 作品向けのクリーンなひな形リポジトリを
自動生成します。

著作権保護のため、assets/・generated/・symbols.txt・build/・logs/・saves/・
ref/・.git/ などのゲームデータおよびビルド成果物は一切コピーしません。

Usage:
    python3 scripts/create_new_port.py \\
        --dest ../MyGame-Vita \\
        --title "My PS2 Game" \\
        --product-id SLPM_123.45 \\
        --slug mygame \\
        --title-id MYGV00001
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path
from typing import Iterable


# コピー対象となる汎用基盤（ソースリポジトリからの相対パス）
COPY_FILES = [
    "CMakeLists.txt",
    ".gitattributes",
    "LICENSE",
    "scripts/translate.sh",
    "scripts/build-linux.sh",
    "scripts/build-vita.sh",
    "scripts/compile-vita-shaders.sh",
    "tests/cpu_tests.cpp",
    "docs/performance_optimization_guide.md",
    "docs/ps2_to_vita_porting_template.md",
]

COPY_DIRS = [
    "cmake",
    "docker",
    "tools/recompiler",
    "runtime",
]

# ディレクトリコピー時に除外するファイル・ディレクトリ
IGNORE_NAMES = {
    "__pycache__",
    ".DS_Store",
    "Thumbs.db",
}

IGNORE_SUFFIXES = {
    ".pyc",
    ".pyo",
    ".iso",
    ".elf",
    ".vpk",
    ".tmp",
}

# 自動文字列置換を適用するテキストファイル（相対パス）
PATCH_TARGETS = [
    "CMakeLists.txt",
    "scripts/translate.sh",
    "scripts/build-linux.sh",
    "scripts/build-vita.sh",
    "tools/recompiler/recompile.py",
    "runtime/vita/vita_platform.cpp",
    "runtime/src/main.cpp",
    "runtime/src/hle_ps2sdk.cpp",
    "runtime/src/app_config.cpp",
    "runtime/renderer/gl_renderer.cpp",
    "runtime/renderer/overlay_ui.cpp",
    "tests/cpu_tests.cpp",
]


def derive_slug(title: str) -> str:
    slug = re.sub(r"[^a-zA-Z0-9]+", "", title).lower()
    return slug or "ps2port"


def derive_pascal_name(slug: str) -> str:
    parts = re.split(r"[^a-zA-Z0-9]+", slug)
    pascal = "".join(p.capitalize() for p in parts if p)
    return pascal or "Ps2Port"


def derive_title_id(slug: str) -> str:
    letters = re.sub(r"[^A-Za-z0-9]", "", slug).upper()
    prefix = (letters[:4] if len(letters) >= 4 else (letters + "XXXX")[:4])
    return f"{prefix}00001"


def validate_title_id(title_id: str) -> bool:
    return bool(re.fullmatch(r"[A-Z0-9]{4}[0-9]{5}", title_id))


def should_ignore(path: Path) -> bool:
    if path.name in IGNORE_NAMES:
        return True
    if path.suffix.lower() in IGNORE_SUFFIXES:
        return True
    return False


def write_text_lf(path: Path, content: str, executable: bool = False) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)
    if executable and os.name != "nt":
        st = path.stat()
        path.chmod(st.st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def copy_file_preserve(src: Path, dst: Path, dry_run: bool) -> None:
    if dry_run:
        print(f"  [COPY] {src} -> {dst}")
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    if src.suffix == ".sh":
        # シェルスクリプトは Windows 環境からのコピーでも必ず LF を維持
        text = src.read_text(encoding="utf-8").replace("\r\n", "\n")
        write_text_lf(dst, text, executable=True)
    else:
        shutil.copy2(src, dst)


def iter_dir_files(root: Path) -> Iterable[Path]:
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in sorted(dirnames) if d not in IGNORE_NAMES]
        for fname in sorted(filenames):
            p = Path(dirpath) / fname
            if not should_ignore(p):
                yield p


def build_gitignore() -> str:
    return """# Game assets & generated C++ code (copyright protection)
/assets/
/generated/
/symbols.txt

# Reference repositories
/ref/

# Build & logs
/build/
/logs/
/saves/
*.iso
*.bin
*.elf
*.vpk

# Python / IDE
__pycache__/
*.pyc
.vscode/
.vs/
CMakeUserPresets.json
"""


def build_agents_md(title: str, product_id: str, slug: str, title_id: str) -> str:
    return f"""# Project Rules: {title} (PS2) Static Recompilation for PS Vita

## プロジェクト方針
- ターゲット: PS2版『{title}』（`{product_id}`）の MIPS R5900 バイナリを C++17 へ静的リコンパイルし、PS Vita ネイティブ（ARMv7 / GXM）および Linux ホスト（x86_64 / OpenGL）で動作させる。
- Vita Title ID: `{title_id}` / Vita データディレクトリ: `ux0:/data/{slug}/`
- ビルド基盤・メモリ拡張（kubridge / CapUnlocker）・GXMシェーダパイプライン・3コア並列ランタイムは先行成功モデル（BALDR-FORCE-EXE-Vita）の構成を踏襲する。
- エミュレータやJITは使用せず、静的変換C++コード + HLEランタイムで実装する。

## 開発・検証の鉄則
1. **Linuxホスト優先**: Vita実機ビルドの前に、必ず Linux ホスト上でビルド・実行・単体テストが通る状態を維持する。
2. **著作権保護**: `assets/` 配下のゲームデータおよび `generated/` 配下の変換済みC++コードは `.gitignore` に登録し、リポジトリに含めない。
3. **段階的検証**: 機能実装時は必ず「テストコマンド」と「ログ／PNG／WAVによる客観的動作確認」を行い、推測で完了報告をしない。
4. **進捗記録**: 解析結果や実装済みのPS2システムコール・ライブラリ関数アドレス一覧は `docs/progress.md` に随時記録する。
5. **Vita実機固有の制約遵守**:
   - VitaSDK newlib は `%zu` 非対応のため、ログ出力には必ず `%lu` + `static_cast<unsigned long>` を使用する。
   - 2 GiB を超える DVD ISO 読込のため、ファイル I/O は必ず 64-bit (`HostFile64` / `sceIoLseek`) を使用する。
   - `icon0.png` は 8-bit インデックス PNG (`color_type=3`) を使用する。
"""


def build_readme_md(title: str, product_id: str, slug: str, title_id: str) -> str:
    return f"""# {title} (PS2) Static Recompilation for PS Vita & Linux

PS2版『{title}』（`{product_id}`）の MIPS R5900 バイナリを C++17 へ静的リコンパイルし、HLE ランタイムによって **Linux ホスト（x86_64 / OpenGL）** および **PS Vita ネイティブ（ARMv7 / GXM）** で動作させるプロジェクトです。

> [!IMPORTANT]
> 本リポジトリにはゲームデータ（`assets/`）および変換済み C++ コード（`generated/`）は含まれていません。ご自身で所有する PS2 ディスクから抽出したデータをご利用ください。

---

## クイックスタート

### 1. ゲームデータの配置と静的リコンパイル

所有する PS2 版『{title}』の `.iso` イメージを `assets/` に配置し、リコンパイラを実行します。

```bash
./scripts/translate.sh
```

### 2. Linux ホスト向けビルド & テスト

```bash
./scripts/build-linux.sh
./build/linux-x86_64/cpu_tests
./build/linux-x86_64/{slug} --run --window
```

### 3. PS Vita 向け VPK ビルド

```bash
export PSP2CGC=/path/to/psp2cgc.exe   # 任意（GXM ハードウェアシェーダ有効化時）
./scripts/build-vita.sh
```

成功すると `build/vita/{slug}-vita.vpk`（Title ID: `{title_id}`）が生成されます。
実機では `ux0:/data/{slug}/` に `.iso` ファイルを配置してください。

---

## 移植ガイド・進捗ドキュメント

- [PS2 → PS Vita 移植設計テンプレート & プロンプト集](docs/ps2_to_vita_porting_template.md)
- [パフォーマンス最適化ガイド (1fps → 60fps)](docs/performance_optimization_guide.md)
- [開発進捗・HLE 実装一覧](docs/progress.md)
"""


def build_progress_md(title: str, product_id: str, slug: str, title_id: str) -> str:
    return f"""# 開発進捗記録 (`docs/progress.md`)

- **対象タイトル**: {title} (PS2)
- **プロダクト ID / ELF**: `{product_id}`
- **PS Vita Title ID**: `{title_id}`
- **データディレクトリ**: `ux0:/data/{slug}/`

---

## フェーズ別チェックリスト

- [ ] **Phase 1**: PS2 バイナリ・アセット解析 (`docs/analysis_report.md` 作成)
- [ ] **Phase 2**: プロジェクト骨格調整 & 静的リコンパイル完走 (`cpu_tests` PASS)
- [ ] **Phase 3**: HLE ランタイム実装 & Linux ヘッドレス起動（VSync メインループ到達）
- [ ] **Phase 4**: DMA / VIF1 / VU1 / GS 描画接続 & PNG 視覚確認
- [ ] **Phase 5**: 入力 (`libpad`)・セーブ (`libmc`)・サウンド・動画（Linux プレイアブル化）
- [ ] **Phase 6**: PS Vita VPK ビルド & 実機動作デバッグ
- [ ] **Phase 7**: 60fps パフォーマンス最適化 & Vita 向け UX 拡張

---

## 解析済み PS2 システムコール・ライブラリ関数一覧

| アドレス | 関数名 / 役割 | 所属モジュール | HLE 実装状況 |
| :---: | :--- | :--- | :---: |
| *(Phase 1 / 3 で追記)* | `_start` (`crt0`) | CRT0 | 未着手 |
| *(Phase 1 / 3 で追記)* | `main` | Game | 未着手 |
"""


def patch_file(path: Path, replacements: list[tuple[str, str]], dry_run: bool) -> int:
    if not path.exists():
        return 0
    text = path.read_text(encoding="utf-8")
    new_text = text
    hits = 0
    for old, new in replacements:
        if old in new_text:
            hits += new_text.count(old)
            new_text = new_text.replace(old, new)
    if hits > 0:
        if dry_run:
            print(f"  [PATCH] {path} ({hits} replacements)")
        else:
            is_sh = path.suffix == ".sh"
            write_text_lf(path, new_text.replace("\r\n", "\n"), executable=is_sh)
    return hits


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="新規 PS2 作品向けの静的リコンパイル移植ひな形リポジトリを生成します。"
    )
    parser.add_argument("--dest", required=True, help="生成先ディレクトリパス（例: ../MyGame-Vita）")
    parser.add_argument("--title", required=True, help="ゲームタイトル（例: 'Persona 3 FES'）")
    parser.add_argument("--product-id", required=True, help="PS2 ELF ファイル名（例: SLPM_666.90）")
    parser.add_argument("--slug", default="", help="実行ファイル名・VPK名・データフォルダ名用の英小文字スラッグ（省略時はタイトルから自動生成）")
    parser.add_argument("--title-id", default="", help="PS Vita Title ID 9文字（例: P3FV00001、省略時は自動生成）")
    parser.add_argument("--force", action="store_true", help="生成先ディレクトリが既存でも上書き実行する")
    parser.add_argument("--init-git", action="store_true", help="生成後に git init を実行する")
    parser.add_argument("--dry-run", action="store_true", help="実際には書き込まず、処理内容のみ表示する")
    return parser.parse_args()


def main() -> int:
    args = parse_args()

    src_root = Path(__file__).resolve().parent.parent
    dst_root = Path(args.dest).resolve()

    if dst_root == src_root or src_root in dst_root.parents:
        print(f"[ERROR] 生成先にソースリポジトリ自身またはその配下は指定できません: {dst_root}", file=sys.stderr)
        return 1

    if dst_root.exists() and any(dst_root.iterdir()) and not args.force and not args.dry_run:
        print(f"[ERROR] 生成先が空ではありません: {dst_root}（上書きする場合は --force を指定してください）", file=sys.stderr)
        return 1

    title = args.title.strip()
    product_id = args.product_id.strip().upper()
    slug = (args.slug.strip().lower() if args.slug else derive_slug(title))
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]*", slug):
        print(f"[ERROR] --slug は英小文字・数字・ハイフン・アンダースコアのみ使用可能です: '{slug}'", file=sys.stderr)
        return 1

    exe_name = slug.replace("-", "_")
    pascal_name = derive_pascal_name(slug)
    title_id = (args.title_id.strip().upper() if args.title_id else derive_title_id(slug))
    if not validate_title_id(title_id):
        print(f"[WARN] Title ID '{title_id}' は標準形式 [A-Z0-9]{{4}}[0-9]{{5}}（例: GAME00001）と異なります。", file=sys.stderr)

    print("=== PS2 -> PS Vita Port Scaffolder ===")
    print(f"  Source     : {src_root}")
    print(f"  Dest       : {dst_root}")
    print(f"  Title      : {title}")
    print(f"  Product ID : {product_id}")
    print(f"  Slug / Exe : {slug} / {exe_name}")
    print(f"  Title ID   : {title_id}")
    if args.dry_run:
        print("  Mode       : DRY-RUN (no files will be modified)")
    print()

    # 1. 個別ファイルのコピー
    copied_count = 0
    for rel in COPY_FILES:
        s = src_root / rel
        if not s.exists():
            print(f"[WARN] スキップ（見つかりません）: {rel}")
            continue
        copy_file_preserve(s, dst_root / rel, args.dry_run)
        copied_count += 1

    # 2. ディレクトリのコピー
    for rel_dir in COPY_DIRS:
        s_dir = src_root / rel_dir
        if not s_dir.exists():
            print(f"[WARN] スキップ（ディレクトリが見つかりません）: {rel_dir}")
            continue
        for s_file in iter_dir_files(s_dir):
            rel = s_file.relative_to(src_root)
            copy_file_preserve(s_file, dst_root / rel, args.dry_run)
            copied_count += 1

    # 3. 作品固有識別子の自動置換
    replacements = [
        ("project(BaldrForceExeRecomp", f"project({pascal_name}Recomp"),
        ("baldrforce-vita.vpk", f"{slug}-vita.vpk"),
        ("baldr_force_exe", exe_name),
        ("ux0:/data/baldrforce", f"ux0:/data/{slug}"),
        ("SLPM_659.04", product_id),
        ("BFEV00001", title_id),
        ("BALDR FORCE EXE", title),
    ]
    patched_total = 0
    for rel in PATCH_TARGETS:
        target = (src_root / rel) if args.dry_run else (dst_root / rel)
        patched_total += patch_file(target, replacements, args.dry_run)

    # 4. 新規リポジトリ用の初期ファイル・空ディレクトリを生成
    generated_files = {
        ".gitignore": build_gitignore(),
        "AGENTS.md": build_agents_md(title, product_id, slug, title_id),
        "README.md": build_readme_md(title, product_id, slug, title_id),
        "docs/progress.md": build_progress_md(title, product_id, slug, title_id),
    }
    for rel, content in generated_files.items():
        dst_file = dst_root / rel
        if args.dry_run:
            print(f"  [GEN]  {dst_file}")
        else:
            write_text_lf(dst_file, content)

    for empty_dir in ("assets", "logs", "saves"):
        d = dst_root / empty_dir
        if args.dry_run:
            print(f"  [MKDIR] {d}")
        else:
            d.mkdir(parents=True, exist_ok=True)

    # 5. オプション: git init
    if args.init_git and not args.dry_run:
        try:
            subprocess.run(["git", "init"], cwd=dst_root, check=True)
        except Exception as e:
            print(f"[WARN] git init に失敗しました: {e}", file=sys.stderr)

    print()
    print(f"[DONE] {copied_count} ファイルをコピーし、{patched_total} 箇所の作品固有識別子を置換しました。")
    print()
    print("次のステップ:")
    print(f"  1. 所有する PS2 版『{title}』の .iso を以下に配置してください:")
    print(f"       {dst_root / 'assets'}")
    print("  2. Antigravity で新規リポジトリを開き、docs/ps2_to_vita_porting_template.md の")
    print("     「Phase 1 プロンプト」を投入してバイナリ・アセット解析を開始してください。")
    print("  3. Vita 向け LiveArea アイコン (runtime/vita/sce_sys/icon0.png) を作品用に差し替えてください")
    print("     （※必ず 128x128 の 8-bit インデックスカラー PNG にしてください）。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
