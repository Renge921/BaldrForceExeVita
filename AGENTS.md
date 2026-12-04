# Project Rules: BALDR FORCE EXE (PS2) Static Recompilation for PS Vita

## プロジェクト方針
- ターゲット: PS2版『BALDR FORCE EXE』の MIPS R5900 バイナリを C++ へ静的リコンパイルし、PS Vita ネイティブ（ARMv7 / GXM）および Linux ホスト（x86_64 / OpenGL）で動作させる。
- ビルド基盤・メモリ拡張（kubridge / CapUnlocker）・GXMシェーダパイプラインは `ref/mh3-wii` の構成を踏襲する。
- エミュレータやJITは使用せず、静的変換C++コード + HLEランタイムで実装する。

## 開発・検証の鉄則
1. **Linuxホスト優先**: Vita実機ビルドの前に、必ず Linux ホスト上でビルド・実行・単体テストが通る状態を維持する。
2. **著作権保護**: `assets/` 配下のゲームデータおよび `generated/` 配下の変換済みC++コードは `.gitignore` に登録し、リポジトリに含めない。
3. **段階的検証**: 機能実装時は必ず「テストコマンド」と「ログによる動作確認」を行い、推測で完了報告をしない。
4. **進捗記録**: 解析結果や実装済みのPS2システムコール/ライブラリ関数の一覧は `docs/progress.md` に随時記録する。