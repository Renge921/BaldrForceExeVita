#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/vita"
VITASDK="${VITASDK:-/usr/local/vitasdk}"
JOBS="${JOBS:-$(nproc)}"

export VITASDK
export PATH="${VITASDK}/bin:${PATH}"

if [[ ! -d "${VITASDK}" ]]; then
    echo "[build-vita] ERROR: VITASDK not found at ${VITASDK}" >&2
    exit 1
fi

if [[ ! -f "${ROOT_DIR}/generated/sources.cmake" ]]; then
    echo "[build-vita] generated/sources.cmake not found; running scripts/translate.sh..."
    "${ROOT_DIR}/scripts/translate.sh"
fi

# Step 1: Compile GXM shaders if psp2cgc.exe is available
if [[ -x "${ROOT_DIR}/scripts/compile-vita-shaders.sh" ]]; then
    "${ROOT_DIR}/scripts/compile-vita-shaders.sh"
fi

# Step 2: Configure CMake with Clang-21 + LLD-21 Vita toolchain
GENERATOR="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
    GENERATOR="Ninja"
fi

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    -G "${GENERATOR}" \
    -DCMAKE_TOOLCHAIN_FILE="${ROOT_DIR}/cmake/toolchains/vita-clang.cmake" \
    -DVITASDK="${VITASDK}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBFE_VITA_THINLTO="${BFE_VITA_THINLTO:-ON}"

# Step 3: Build eboot.bin and baldrforce-vita.vpk
cmake --build "${BUILD_DIR}" -j "${JOBS}" --target baldrforce-vita.vpk

VPK_PATH="${BUILD_DIR}/baldrforce-vita.vpk"
if [[ ! -f "${VPK_PATH}" ]]; then
    echo "[build-vita] ERROR: VPK was not created at ${VPK_PATH}" >&2
    exit 1
fi

echo "[build-vita] SUCCESS: ${VPK_PATH} ($(du -h "${VPK_PATH}" | cut -f1))"
