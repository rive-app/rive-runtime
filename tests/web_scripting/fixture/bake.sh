#!/bin/bash
# Rebakes <name>.riv from each <name>/main.as, or only the names given. The
# other files in a fixture's folder join its project, and a rive.yaml there
# adds keys to the generated one, so a main.as linking to another fixture's
# bakes that script with other keys. A signed file there bakes the fixture
# signed, which a shader needs to run and a login to make. RIVE_BAKE_DIR bakes
# another folder's fixtures, RIVE_BAKE_FLAGS adds rive-cli flags. Needs
# rive-cli built with packages/rive-cli/build.sh, release if there is one,
# else debug, or the one RIVE_CLI names. It compiles against this checkout's
# std, or the one RIVE_RASC_STD names, so a std change needs no rive-cli
# rebuild. RIVE_BAKE_OUT keeps each staged project there and writes the .riv
# beside it, leaving the committed one alone.
set -e
HERE="$(cd "${RIVE_BAKE_DIR:-$(dirname "$0")}" && pwd)"
PACKAGES="$(cd "$(dirname "$0")/../../../.." && pwd)"
CLI="$PACKAGES/rive-cli/out/release/rive"
[[ -x "$CLI" ]] || CLI="$PACKAGES/rive-cli/out/debug/rive"
CLI="${RIVE_CLI:-$CLI}"
export RIVE_RASC_STD="${RIVE_RASC_STD:-$PACKAGES/rasc/animascript/std}"
if [[ -n "$RIVE_BAKE_OUT" ]]; then
    mkdir -p "$RIVE_BAKE_OUT"
    WORK="$(cd "$RIVE_BAKE_OUT" && pwd)"
    DEST="$WORK"
else
    WORK="$(mktemp -d)"
    trap 'rm -rf "$WORK"' EXIT
    DEST="$HERE"
fi

FAILED=()
NAMES=("$@")
if [[ ${#NAMES[@]} -eq 0 ]]; then
    # One that carries another's .riv, by a link, bakes after them all.
    CARRIERS=()
    for SOURCE in "$HERE"/*/main.as; do
        NAME="$(basename "$(dirname "$SOURCE")")"
        if [[ -n "$(find "$HERE/$NAME" -lname '../*.riv')" ]]; then
            CARRIERS+=("$NAME")
        else
            NAMES+=("$NAME")
        fi
    done
    NAMES+=("${CARRIERS[@]}")
fi
bake() {
    if [[ -e "$HERE/$NAME/signed" ]]; then
        (unset RIVE_DEV_SKIP_AUTH; "$CLI" "$WORK/$NAME" --publish "$@")
    else
        RIVE_DEV_SKIP_AUTH=1 "$CLI" "$WORK/$NAME" --unsigned-riv "$@"
    fi
}
for NAME in "${NAMES[@]}"; do
    rm -rf "$WORK/$NAME"
    cp -RL "$HERE/$NAME" "$WORK/$NAME"
    # A flags file adds rive-cli flags instead of joining the project, and
    # a signed file asks for a signed bake.
    rm -f "$WORK/$NAME/flags" "$WORK/$NAME/signed"
    {
        printf 'name: app\nscripting: wasm\n'
        cat "$HERE/$NAME/rive.yaml" 2>/dev/null || true
    } > "$WORK/$NAME/rive.yaml"
    if bake $RIVE_BAKE_FLAGS $(cat "$HERE/$NAME/flags" 2>/dev/null); then
        cp "$WORK/$NAME/build/app.riv" "$DEST/$NAME.riv"
    else
        FAILED+=("$NAME")
    fi
done
if [[ ${#FAILED[@]} -gt 0 ]]; then
    echo "failed to bake: ${FAILED[*]}" >&2
    exit 1
fi
