#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Runs sfx-check and compares everything it prints with sfx-check-expected.txt. Its three
# hash lines are the ones docs/sfx-api.md gives, which the fork's pool printed at 3977be19.
#
#   check-sfx.sh <sfx-check> [output file]

set -e

prog=$1
out=${2:-sfx-check-got.txt}
here=$(cd "$(dirname "$0")" && pwd)

"$prog" > "$out"
if diff "$here/sfx-check-expected.txt" "$out"; then
	echo "ok   sfx-check output matches ($(grep -c hash "$out") hashes)"
else
	echo "FAIL sfx-check output differs"
	exit 1
fi
