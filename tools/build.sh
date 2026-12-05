#!/usr/bin/env bash
# Unified build script for Sigil (Flipper Zero-style UI + CLI).
#   tools/build.sh sim      # macOS / Desktop SDL2 Flipper UI simulator
#   tools/build.sh device   # CardputerZero aarch64 UI (sigil_ui) + CLI (sigil)
#   tools/build.sh all      # Both desktop simulator and device cross-build
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SYSROOT="${SIGIL_SYSROOT:-${ROOT}/.cache/sdk_bsp-v0.0.4}"
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc)"

build_sim() {
    local cc_args=()
    if [[ -x "/Library/Developer/CommandLineTools/usr/bin/clang++" && -d "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk" ]]; then
        cc_args=(
            -DCMAKE_C_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang
            -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
            -DCMAKE_OSX_SYSROOT=/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk
        )
    fi
    cmake -S "${ROOT}/device-ui" -B "${ROOT}/device-ui/build/sim" -G Ninja \
        "${cc_args[@]}" \
        -DCMAKE_BUILD_TYPE=Debug \
        -DFETCHCONTENT_BASE_DIR="${ROOT}/device-ui/.cache/darwin-arm64-deps" \
        -DFETCHCONTENT_FULLY_DISCONNECTED=ON
    cmake --build "${ROOT}/device-ui/build/sim" -j"${JOBS}"
    echo "sim: ${ROOT}/device-ui/build/sim/sigil_ui"
}

build_device() {
    if [[ ! -d "${SYSROOT}" ]]; then
        echo "missing sysroot: ${SYSROOT}" >&2
        exit 1
    fi
    command -v aarch64-linux-gnu-g++ >/dev/null || {
        echo "missing cross compiler: aarch64-linux-gnu-g++" >&2
        exit 1
    }

    # 1) Streamlined hardware CLI -> dist/device/sigil
    cmake -S "${ROOT}" -B "${ROOT}/build/cp0" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="${ROOT}/cmake/aarch64-linux-gnu.cmake" \
        -DCMAKE_SYSROOT="${SYSROOT}" \
        -DCMAKE_BUILD_TYPE=Release
    cmake --build "${ROOT}/build/cp0" -j"${JOBS}"

    # 2) Flipper-style LVGL UI -> dist/device/sigil_ui
    cmake -S "${ROOT}/device-ui" -B "${ROOT}/device-ui/build/cp0-cross-local" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="${ROOT}/device-ui/cmake/toolchains/cp0-aarch64-linux-gnu.cmake" \
        -DCM0_SDK_ROOT="${SYSROOT}" -DCMAKE_SYSROOT="${SYSROOT}" \
        -DCMAKE_BUILD_TYPE=Release -DUSE_DESKTOP=OFF \
        -DAPP_USE_DRM=OFF -DAPP_ASSETS_ROOT="${SIGIL_ASSETS_ROOT:-/opt/sigil/ui/assets}" \
        -DAPP_INSTALL_SYSTEMD_SERVICE=OFF \
        -DFETCHCONTENT_BASE_DIR="${ROOT}/device-ui/.cache/cp0-deps" \
        -DFETCHCONTENT_FULLY_DISCONNECTED=ON
    cmake --build "${ROOT}/device-ui/build/cp0-cross-local" -j"${JOBS}"
    mkdir -p "${ROOT}/dist/device"
    cp "${ROOT}/device-ui/build/cp0-cross-local/sigil_ui" "${ROOT}/dist/device/sigil_ui"

    echo "device CLI: ${ROOT}/dist/device/sigil"
    echo "device UI:  ${ROOT}/dist/device/sigil_ui"
}

case "${1:-all}" in
    sim|sdl) build_sim ;;
    device)  build_device ;;
    all|both) build_sim; build_device ;;
    *) echo "usage: $0 [sim|device|all]" >&2; exit 2 ;;
esac
