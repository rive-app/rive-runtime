#!/bin/bash
# Regenerates the FFI conformance bindings and compiled modules from
# conformance.ffi.as and the conformance_*.as scripts. Run after changing
# rasc bindgen, rive/ffi.as or any file here, then commit the outputs.
#
#   sh packages/runtime/tests/ffi_conformance/regen.sh [path/to/rasc]
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../../.." && pwd)"
RASC="${1:-${RASC:-$ROOT/packages/rasc/animascript/out/debug/rasc}}"
STD="$ROOT/packages/rasc/animascript/std"

if [ ! -x "$RASC" ]; then
    echo "rasc not found at $RASC (build it or pass its path)" >&2
    exit 1
fi

cd "$HERE"
"$RASC" bindgen conformance.ffi.as --lang as -o conformance_binding.as
"$RASC" bindgen conformance.ffi.as --lang cpp -o conformance_ffi.h
"$RASC" bindgen conformance.ffi.as --lang js -o conformance_ffi.mjs

COMMON="--runtime frame --lib $STD/assembly --path $STD"
"$RASC" conformance_script.as -o conformance.wasm $COMMON
"$RASC" conformance_job.as -o conformance_job.wasm $COMMON --lane job \
    --main conformance_script.as
"$RASC" conformance_worker.as -o conformance_worker.wasm $COMMON \
    --lane worker --main conformance_script.as
