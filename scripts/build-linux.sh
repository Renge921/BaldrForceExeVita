#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD_DIR="${BUILD_DIR:-build/linux-x86_64}"
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"
JOBS="${BUILD_JOBS:-$(nproc)}"

mkdir -p logs

# Pick available C/C++ compiler (prefer clang++ if installed)
CXX_COMPILER=""
C_COMPILER=""
if command -v clang++ >/dev/null 2>&1; then
    C_COMPILER="clang"
    CXX_COMPILER="clang++"
elif command -v g++ >/dev/null 2>&1; then
    C_COMPILER="gcc"
    CXX_COMPILER="g++"
else
    echo "[ERROR] No C++ compiler (clang++ or g++) found." >&2
    exit 1
fi

GENERATOR="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
    GENERATOR="Ninja"
fi

echo "[build-linux] Configuring ($GENERATOR, $CXX_COMPILER, $BUILD_TYPE) -> $BUILD_DIR"
cmake -S . -B "$BUILD_DIR" -G "$GENERATOR" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_C_COMPILER="$C_COMPILER" \
    -DCMAKE_CXX_COMPILER="$CXX_COMPILER" \
    -DBFE_BUILD_TESTS=ON 2>&1 | tee logs/cmake-linux.log

echo "[build-linux] Building with $JOBS parallel jobs..."
cmake --build "$BUILD_DIR" --parallel "$JOBS" 2>&1 | tee logs/build-linux.log

echo "[build-linux] Running unit tests (cpu_tests)..."
ctest --test-dir "$BUILD_DIR" --output-on-failure 2>&1 | tee logs/test-linux.log

echo "[build-linux] Verifying runtime executable..."
"$BUILD_DIR/baldr_force_exe" --info
