#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Gate 0 of SPEC-ax: the built-in polyphase table must match its generator and the spec's
# hashes, and the library's copy must load back.
#
#   gate0.sh <gen-ax-coefs> <ax-probe> <ax-coefs-load> <work dir>

set -e

gen=$1
probe=$2
load=$3
work=$4
top=$(cd "$(dirname "$0")/../.." && pwd)

mkdir -p "$work"
"$gen" > "$work/ax-coefs.c"
cmp "$work/ax-coefs.c" "$top/ports/wii/ax-coefs.c"
echo "ok   ports/wii/ax-coefs.c matches its generator"
"$gen" -be > "$work/ax-table-gen.bin"
sh "$top/tests/ax/check-table.sh" "$work/ax-table-gen.bin" generator
"$probe" table > "$work/ax-table-lib.bin"
sh "$top/tests/ax/check-table.sh" "$work/ax-table-lib.bin" library
"$load" "$work/ax-table-lib.bin"
