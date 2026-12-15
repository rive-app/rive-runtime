#!/bin/bash
# Builds the distributable wamrc: static against a trimmed LLVM (AArch64, ARM
# and X86 backends only), no dylib dependencies, shippable beside the editor.
# Usage: build_wamrc_dist.sh [--android=<abi>] <work_dir> [wamr_source_dir]
# On Windows run it from Git Bash inside an x64 MSVC developer environment.
# --android builds <work_dir>/<abi>/libwamrc.so instead, the compiler as a
# library an app loads, with that ABI's backend alone. Needs NDK_PATH.
set -e

ANDROID_ABI=
case "$1" in
--android=*)
    ANDROID_ABI="${1#--android=}"
    shift
    ;;
esac

WINDOWS=
case "$(uname -s)" in
MINGW* | MSYS*) WINDOWS=1 ;;
esac
# Windows has no system zlib, and the CRT links statically so wamrc.exe ships
# alone. wamr-compiler predates CMP0091, which the runtime library needs.
ZLIB=ON
PLATFORM_FLAGS=()
LLVM_TARGETS="AArch64;ARM;X86"
LLVM_FLAGS=()
WAMRC_FLAGS=()
if [[ -n $WINDOWS ]]; then
    ZLIB=OFF
    PLATFORM_FLAGS=(
        -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
        -DCMAKE_POLICY_DEFAULT_CMP0091=NEW
    )
fi
if [[ -n $ANDROID_ABI ]]; then
    # The oldest Android our apps install on.
    API=24
    case "$ANDROID_ABI" in
    arm64-v8a)
        LLVM_TARGETS=AArch64
        TRIPLE=aarch64-linux-android$API
        WAMR_TARGET=AARCH64
        ;;
    armeabi-v7a)
        LLVM_TARGETS=ARM
        TRIPLE=armv7a-linux-androideabi$API
        WAMR_TARGET=ARMV7
        ;;
    *)
        echo "unknown Android ABI: $ANDROID_ABI" >&2
        exit 1
        ;;
    esac
    ZLIB=OFF
    PLATFORM_FLAGS=(
        -DCMAKE_TOOLCHAIN_FILE="${NDK_PATH:?}/build/cmake/android.toolchain.cmake"
        -DANDROID_ABI="$ANDROID_ABI"
        -DANDROID_PLATFORM=android-$API
        # Play wants libraries laid out for 16 KB pages.
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
    )
    LLVM_FLAGS=(
        -DLLVM_HOST_TRIPLE=$TRIPLE
        -DLLVM_DEFAULT_TARGET_TRIPLE=$TRIPLE
        -DLLVM_BUILD_TOOLS=OFF
        -DLLVM_BUILD_UTILS=OFF
        # A plugin has no tool of LLVM's to link against.
        -DLLVM_ENABLE_PLUGINS=OFF
    )
    # wamr-compiler picks its platform before the toolchain file is read.
    WAMRC_FLAGS=(
        -DWAMR_BUILD_PLATFORM=android
        -DWAMR_BUILD_TARGET=$WAMR_TARGET
        -DWAMRC_LIBRARY=1
    )
fi
# One work dir holds the host build and each Android ABI's.
LLVM_BUILD="llvm-build${ANDROID_ABI:+-$ANDROID_ABI}"
WAMRC_BUILD="wamrc-build${ANDROID_ABI:+-$ANDROID_ABI}"

WORK="${1:?work dir required}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# Default to the vendored, patched clone two packages over; CI passes its own.
WAMR_SRC="${2:-$(ls -d "$SCRIPT_DIR"/../../rive-cli/dependencies/bytecodealliance_wasm-micro-runtime_WAMR-* 2>/dev/null | head -1)}"
[ -d "$WAMR_SRC/wamr-compiler" ] || {
    echo "wamr source not found: $WAMR_SRC" >&2
    exit 1
}

mkdir -p "$WORK"
cd "$WORK"

# WAMR 2.4.x builds against LLVM release/18.x.
if [ ! -d llvm ]; then
    git clone --depth 1 --branch release/18.x \
        https://github.com/llvm/llvm-project.git llvm
fi

cmake -S llvm/llvm -B "$LLVM_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_TARGETS_TO_BUILD="$LLVM_TARGETS" \
    -DLLVM_BUILD_LLVM_DYLIB=OFF \
    -DLLVM_ENABLE_BINDINGS=OFF \
    -DLLVM_ENABLE_LIBEDIT=OFF \
    -DLLVM_ENABLE_TERMINFO=OFF \
    -DLLVM_ENABLE_ZSTD=OFF \
    -DLLVM_ENABLE_ZLIB=$ZLIB \
    -DLLVM_INCLUDE_BENCHMARKS=OFF \
    -DLLVM_INCLUDE_DOCS=OFF \
    -DLLVM_INCLUDE_EXAMPLES=OFF \
    -DLLVM_INCLUDE_TESTS=OFF \
    -DLLVM_INCLUDE_UTILS=OFF \
    -DLLVM_APPEND_VC_REV=OFF \
    -DLLVM_TOOL_LTO_BUILD=OFF \
    -DLLVM_TOOL_REMARKS_SHLIB_BUILD=OFF \
    -DLLVM_OPTIMIZED_TABLEGEN=ON \
    "${LLVM_FLAGS[@]}" \
    "${PLATFORM_FLAGS[@]}"
cmake --build "$LLVM_BUILD"

cmake -S "$WAMR_SRC/wamr-compiler" -B "$WAMRC_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DWAMR_BUILD_WITH_CUSTOM_LLVM=1 \
    -DLLVM_DIR="$PWD/$LLVM_BUILD/lib/cmake/llvm" \
    "${WAMRC_FLAGS[@]}" \
    "${PLATFORM_FLAGS[@]}"
cmake --build "$WAMRC_BUILD"

if [[ -n $ANDROID_ABI ]]; then
    TOOLS=$(echo "$NDK_PATH"/toolchains/llvm/prebuilt/*/bin)
    mkdir -p "$ANDROID_ABI"
    LIBRARY="$ANDROID_ABI/libwamrc.so"
    "$TOOLS/llvm-strip" --strip-unneeded -o "$LIBRARY" "$WAMRC_BUILD/libwamrc.so"
    # The dist contract: an app that loads it sees the one entry, and ships
    # nothing else for it.
    if "$TOOLS/llvm-readelf" -d "$LIBRARY" | grep NEEDED |
        grep -vE "\[lib(c|m|dl|log)\.so\]"; then
        echo "libwamrc.so needs libraries Android does not have" >&2
        exit 1
    fi
    EXPORTS=$("$TOOLS/llvm-readelf" --dyn-syms "$LIBRARY" |
        awk '$5 ~ /GLOBAL|WEAK/ && $7 != "UND" { print $8 }')
    if [[ $EXPORTS != wamrc_compile ]]; then
        echo "libwamrc.so exports more than wamrc_compile:" $EXPORTS >&2
        exit 1
    fi
    ls -la "$LIBRARY" | awk '{print "dist libwamrc.so size:", $5, "bytes"}'
    exit 0
fi

if [[ -n $WINDOWS ]]; then
    cp "$WAMRC_BUILD/wamrc.exe" wamrc.exe
    # The dist contract: only system DLLs, no CRT redistributable or LLVM.
    if dumpbin -nologo -dependents wamrc.exe |
        grep -iE "vcruntime|msvcp|api-ms-win-crt|llvm|zlib"; then
        echo "wamrc.exe links non-system DLLs" >&2
        exit 1
    fi
    ./wamrc.exe --version
    ls -la wamrc.exe | awk '{print "dist wamrc size:", $5, "bytes"}'
    exit 0
fi

strip -x "$WAMRC_BUILD/wamrc" -o wamrc
# The dist contract: no non-system dylibs, or it cannot ship in a bundle.
if otool -L wamrc | grep -vE "wamrc:|/usr/lib/" | grep -q .; then
    echo "wamrc links non-system dylibs:" >&2
    otool -L wamrc >&2
    exit 1
fi
./wamrc --version
ls -la wamrc | awk '{print "dist wamrc size:", $5, "bytes"}'
