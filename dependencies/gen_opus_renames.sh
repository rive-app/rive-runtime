#!/bin/bash
set -e

# Rewrites rive_opus_renames.h from the symbols a built rive_opus library
# defines, so a host's own libopus never collides with ours. Call on a Mac.
#
# usage: gen_opus_renames.sh path/to/librive_opus.a

cd "$(dirname "$0")"
{
    echo '// clang-format off'
    nm -g "$1" |
        awk 'NF == 3 && $2 != "U" { print $3 }' |
        sed -e 's/^_//' -e 's/^rive_//' |
        sort -u |
        awk '{ print "#define " $1 " rive_" $1 }'
} >rive_opus_renames.h
