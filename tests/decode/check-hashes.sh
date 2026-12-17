#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Runs the decode test's "hashes" case and compares its lines with decode-hashes.txt, which
# holds what the same case prints when it's built against the fork's decoder at 3977be19.
#
#   check-hashes.sh <decode-test> [output file]

set -e

prog=$1
out=${2:-decode-hashes-got.txt}
here=$(cd "$(dirname "$0")" && pwd)

"$prog" hashes | grep -v '^ok' > "$out"
if diff "$here/decode-hashes.txt" "$out"; then
	echo "ok   decode hashes match 3977be19 ($(wc -l < "$out" | tr -d ' ') lines)"
else
	echo "FAIL decode hashes differ from 3977be19"
	exit 1
fi
