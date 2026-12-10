#!/usr/bin/env bash
# ==============================================================================
#  build_linux.sh - envy-ast on Linux: the analyser, its rule corpus and the
#  viewer, the counterpart of build_win.bat.
#
#      ./build_linux.sh             everything: analyser, rule corpus, viewer
#      ./build_linux.sh cli         the analyser and its rule corpus
#      ./build_linux.sh gui         the viewer
#      ./build_linux.sh clean       remove both Linux build trees and outputs
#      ./build_linux.sh deps        apt-install the build's packages (sudo)
#      ./build_linux.sh llvm        download and unpack the prebuilt Clang/LLVM
#
#  Options, in any order after the target:
#      Release                      instead of the default RelWithDebInfo
#      notest                       skip the rule corpus (ctest)
#
#  Tried on Ubuntu 24.04. Needs GCC 13 or later (Ubuntu 22.04's GCC 12 lacks
#  C++23 library parts the sources use), CMake 3.28 or later, and for the
#  analyser the prebuilt Clang/LLVM 22.1.8 for Linux (LLVM-22.1.8-Linux-X64)
#  in Development/third_party/clang/, which "llvm" puts there. Everything else
#  comes from Release/third_party.zip, which the first configure unpacks.
#
#  The viewer builds against the X11 headers ("deps" installs them). To run it
#  wants an X server (XWayland will do), a Vulkan driver, the DejaVu fonts, and
#  zenity or kdialog for the folder dialog.
#
#  The build trees are out-linux/ rather than the out/ Windows uses, so one
#  checkout can be built from both sides of WSL.
#
#  Results:
#      Development/cli/build/linux/envy-ast
#      Development/gui/build/linux/envy-ast-ui
# ------------------------------------------------------------------------------
#  Change history:
#  Date        | Author             | Description            | Issue, PR |
#  09.12.2026    Iaroslav Zaikin      Draft
#  10.12.2026    Iaroslav Zaikin      No more compile jobs
#                                     than memory holds
# ==============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

LLVM_VERSION="22.1.8"
LLVM_NAME="LLVM-${LLVM_VERSION}-Linux-X64"
LLVM_URL="https://github.com/llvm/llvm-project/releases/download/llvmorg-${LLVM_VERSION}/${LLVM_NAME}.tar.xz"
THIRD_PARTY="$ROOT/Development/third_party"
CLANG_DIR="$THIRD_PARTY/clang"
CLANG_CONFIG="$CLANG_DIR/lib/cmake/clang/ClangConfig.cmake"

TARGET="all"
CONFIG="RelWithDebInfo"
TESTS=1

usage() {
    echo "Usage: ./build_linux.sh [all | cli | gui | clean | deps | llvm] [Release | RelWithDebInfo] [notest]"
}

for arg in "$@"; do
    case "$arg" in
        all | cli | gui | clean | deps | llvm) TARGET="$arg" ;;
        Release | RelWithDebInfo) CONFIG="$arg" ;;
        notest) TESTS=0 ;;
        help | -h | --help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown argument '$arg'" >&2
            usage >&2
            exit 2
            ;;
    esac
done

# One compile job per CPU, but no more than one per 2 GiB of memory: under GCC
# a translation unit that includes Clang's AST headers takes 1 to 2 GiB, and
# sixteen of them at once drive a 12 GiB machine into swap until it stops
# answering. JOBS=n in the environment overrides both.
if [[ -z "${JOBS:-}" ]]; then
    JOBS="$(nproc 2>/dev/null || echo 4)"
    MEM_KIB="$(awk '/^MemTotal:/ { print $2 }' /proc/meminfo 2>/dev/null || echo 0)"
    BY_MEMORY=$((MEM_KIB / (2 * 1024 * 1024)))
    if ((BY_MEMORY < 1)); then
        BY_MEMORY=1
    fi
    if ((JOBS > BY_MEMORY)); then
        JOBS=$BY_MEMORY
    fi
fi

# ------------------------------------------------------------------------------
install_deps() {
    echo "=== Installing the build's packages (sudo apt-get) ==="
    sudo apt-get update
    sudo apt-get install -y \
        build-essential cmake ninja-build pkg-config curl xz-utils \
        libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev \
        libvulkan1 mesa-vulkan-drivers fonts-dejavu-core zenity xdg-utils
}

fetch_llvm() {
    if [ -f "$CLANG_CONFIG" ]; then
        echo "Clang/LLVM is already in Development/third_party/clang/."
        return 0
    fi

    local archive="$THIRD_PARTY/$LLVM_NAME.tar.xz"

    mkdir -p "$THIRD_PARTY"

    echo "=== Downloading $LLVM_NAME (about 1.9 GB) ==="
    echo "    $LLVM_URL"
    curl --location --fail --output "$archive.part" "$LLVM_URL"
    mv "$archive.part" "$archive"

    echo "=== Unpacking into Development/third_party/clang/ ==="
    rm -rf "$CLANG_DIR"
    mkdir -p "$CLANG_DIR"
    tar -xJf "$archive" -C "$CLANG_DIR" --strip-components=1
    rm -f "$archive"

    if [ ! -f "$CLANG_CONFIG" ]; then
        echo "error: the archive did not unpack to the expected layout:" >&2
        echo "       $CLANG_CONFIG is missing." >&2
        exit 1
    fi
}

clean() {
    echo "=== Cleaning ==="
    rm -rf "$ROOT/Development/cli/out-linux" "$ROOT/Development/cli/build/linux" \
           "$ROOT/Development/gui/out-linux" "$ROOT/Development/gui/build/linux"
    echo "Done."
}

# GCC 13 or later: the plain g++ when it is new enough, else a versioned one.
# A CXX already set is the caller's choice and is left alone.
pick_compiler() {
    if [ -n "${CXX:-}" ]; then
        return 0
    fi

    local major
    major="$(g++ -dumpversion 2>/dev/null | cut -d. -f1 || true)"

    if [ -n "$major" ] && [ "$major" -ge 13 ]; then
        return 0
    fi

    for version in 15 14 13; do
        if command -v "g++-$version" >/dev/null 2>&1; then
            export CC="gcc-$version"
            export CXX="g++-$version"
            echo "Using $CXX (g++ is ${major:-missing})."
            return 0
        fi
    done

    echo "error: GCC 13 or later is needed; g++ is ${major:-missing}." >&2
    echo "       On Ubuntu 24.04: ./build_linux.sh deps" >&2
    exit 1
}

# Ninja when it is installed; CMake's default generator otherwise. A tree keeps
# the generator it was first configured with: after installing Ninja, clean.
GENERATOR=()

if command -v ninja >/dev/null 2>&1; then
    GENERATOR=(-G Ninja)
fi

configure_and_build() {
    local source="$1"
    local tree="$2"

    cmake -S "$source" -B "$tree" ${GENERATOR[@]+"${GENERATOR[@]}"} -DCMAKE_BUILD_TYPE="$CONFIG"
    cmake --build "$tree" --parallel "$JOBS"
}

build_cli() {
    if [ ! -f "$CLANG_CONFIG" ]; then
        echo "error: the prebuilt Clang/LLVM $LLVM_VERSION is not in Development/third_party/clang/." >&2
        echo "       ./build_linux.sh llvm downloads and unpacks it." >&2
        exit 1
    fi

    echo "=== Analyser: configure and build ($CONFIG) ==="
    configure_and_build "$ROOT/Development/cli" "$ROOT/Development/cli/out-linux"

    if [ "$TESTS" = 1 ]; then
        echo
        echo "=== Analyser: rule corpus ==="
        ctest --test-dir "$ROOT/Development/cli/out-linux" --output-on-failure --parallel "$JOBS"
    fi
}

build_gui() {
    echo
    echo "=== Viewer: configure and build ($CONFIG) ==="
    configure_and_build "$ROOT/Development/gui" "$ROOT/Development/gui/out-linux"
}

# ------------------------------------------------------------------------------
case "$TARGET" in
    deps)
        install_deps
        exit 0
        ;;
    llvm)
        fetch_llvm
        exit 0
        ;;
    clean)
        clean
        exit 0
        ;;
esac

pick_compiler

if [ "$TARGET" != "gui" ]; then
    build_cli
fi

if [ "$TARGET" != "cli" ]; then
    build_gui
fi

echo
echo "=== Success ($CONFIG) ==="

if [ "$TARGET" != "gui" ]; then
    echo "  Development/cli/build/linux/envy-ast"
fi

if [ "$TARGET" != "cli" ]; then
    echo "  Development/gui/build/linux/envy-ast-ui"
fi
