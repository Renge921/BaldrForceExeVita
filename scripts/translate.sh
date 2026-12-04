#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

INPUT_PATH="${1:-}"
OUT_DIR="${2:-generated}"
SYMBOLS_PATH="${3:-symbols.txt}"

# Auto-detect input: explicit arg -> assets/disc/SLPM_659.04 -> first .iso under assets/ or assets/disc/
if [[ -z "$INPUT_PATH" ]]; then
    if [[ -f "assets/disc/SLPM_659.04" ]]; then
        INPUT_PATH="assets/disc/SLPM_659.04"
    else
        shopt -s nullglob nocaseglob
        isos=(assets/*.iso assets/disc/*.iso)
        shopt -u nullglob nocaseglob
        if [[ ${#isos[@]} -gt 0 ]]; then
            INPUT_PATH="${isos[0]}"
        fi
    fi
fi

if [[ -z "$INPUT_PATH" || ! -f "$INPUT_PATH" ]]; then
    echo "[ERROR] Neither SLPM_659.04 nor a PS2 .iso image was found under assets/." >&2
    echo "        Usage: $0 [path/to/SLPM_659.04_or_disc.iso] [out_dir] [symbols.txt]" >&2
    exit 1
fi

TMP_ELF=""
cleanup() {
    if [[ -n "$TMP_ELF" && -f "$TMP_ELF" ]]; then
        rm -f "$TMP_ELF"
    fi
}
trap cleanup EXIT

ELF_PATH="$INPUT_PATH"
if [[ "${INPUT_PATH,,}" == *.iso ]]; then
    TMP_ELF="$(mktemp /tmp/bfe_slpm_XXXXXX.elf)"
    echo "[translate] Extracting SLPM_659.04 from ISO: $INPUT_PATH"
    python3 - "$INPUT_PATH" "$TMP_ELF" <<'PYEOF'
import struct, sys

iso_path, out_path = sys.argv[1], sys.argv[2]
with open(iso_path, "rb") as f:
    root_lba = root_size = 0
    for s in range(16, 64):
        f.seek(s * 2048)
        sec = f.read(2048)
        if len(sec) < 2048 or sec[1:6] != b"CD001":
            break
        if sec[0] == 1:
            root_lba  = struct.unpack_from("<I", sec, 156 + 2)[0]
            root_size = struct.unpack_from("<I", sec, 156 + 10)[0]
            break
        if sec[0] == 255:
            break
    if not root_lba:
        sys.exit("[ERROR] ISO 9660 Primary Volume Descriptor not found.")

    f.seek(root_lba * 2048)
    data = f.read(root_size)
    pos = 0
    found = None
    while pos < len(data):
        rec_len = data[pos]
        if rec_len == 0:
            pos = ((pos // 2048) + 1) * 2048
            continue
        lba = struct.unpack_from("<I", data, pos + 2)[0]
        size = struct.unpack_from("<I", data, pos + 10)[0]
        nlen = data[pos + 32]
        name = data[pos + 33:pos + 33 + nlen].decode("ascii", errors="ignore").split(";")[0].upper()
        if name == "SLPM_659.04":
            found = (lba, size)
            break
        pos += rec_len

    if not found:
        sys.exit("[ERROR] SLPM_659.04 not found in ISO root directory.")

    f.seek(found[0] * 2048)
    elf = f.read(found[1])
    with open(out_path, "wb") as out:
        out.write(elf)
    print(f"[translate] Extracted SLPM_659.04 ({len(elf)} bytes, LBA={found[0]})")
PYEOF
    ELF_PATH="$TMP_ELF"
fi

python3 tools/recompiler/recompile.py \
    --elf "$ELF_PATH" \
    --out "$OUT_DIR" \
    --symbols "$SYMBOLS_PATH"
