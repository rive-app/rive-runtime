#!/bin/bash
# Fails when our wasm interpreter's dispatch was merged: without an indirect
# branch of its own per handler (premake5_wamr.lua), prediction collapses.
set -euo pipefail

BINARY="${1:?usage: check_dispatch_sites.sh <binary or archive>}"
MIN_SITES=500

SITES=$(objdump -d "$BINARY" | awk '
    /<_?wasm_interp_call_func_bytecode>:/ { found = 1; inside = 1; next }
    /^[0-9a-f]+ <.*>:/ { inside = 0 }
    inside && /[ \t](br[ \t]+x[0-9]+|jmpq?[ \t]+\*)/ { sites++ }
    END { print (found ? sites + 0 : "none") }')

if [ "$SITES" = none ]; then
    echo "FAIL: no interpreter loop to disassemble in $BINARY" >&2
    exit 1
fi
echo "dispatch sites in $(basename "$BINARY"): $SITES"
if [ "$SITES" -lt "$MIN_SITES" ]; then
    echo "FAIL: the interpreter's dispatch was merged, under $MIN_SITES sites" >&2
    exit 1
fi
