#!/bin/bash
# Fuzzes File::import under ASan for a number of seconds (default 60), seeded
# with the unit tests' smaller .riv files. 0 seconds only replays the seeds.
# A crashing input is left in a folder of its run under out/artifacts; land it
# in ../unit_tests/assets with its fix and a test.
#
# Needs a clang with libFuzzer. On Mac that's Homebrew LLVM, first in PATH.
set -e
cd "$(dirname "$0")"
SECONDS_TO_FUZZ=${1:-60}

../../build/build_rive.sh release --with-asan -- import_fuzz

MAX_BYTES=32768
ARTIFACTS=out/artifacts/$(date +%Y%m%d-%H%M%S)
rm -fr out/corpus
mkdir -p out/corpus "$ARTIFACTS"
find ../unit_tests/assets -name '*.riv' -size -${MAX_BYTES}c \
    -exec cp {} out/corpus \;

FUZZ=(out/release/import_fuzz out/corpus -max_len=$MAX_BYTES -timeout=30
      -artifact_prefix="$ARTIFACTS/")
if [[ $SECONDS_TO_FUZZ = 0 ]]; then
    "${FUZZ[@]}" -runs=0
else
    if [[ "$(uname -s)" = Darwin ]]; then
        JOBS=$(sysctl -n hw.ncpu)
    else
        JOBS=$(nproc)
    fi
    # Forked workers go on past a hang or a memory blowup unless told to stop.
    "${FUZZ[@]}" -fork=$JOBS -max_total_time=$SECONDS_TO_FUZZ \
        -ignore_timeouts=0 -ignore_ooms=0
fi

# libFuzzer can exit 0 from a forked run that found something.
if ! rmdir "$ARTIFACTS" 2>/dev/null; then
    echo "Failing inputs are in $ARTIFACTS"
    exit 1
fi
