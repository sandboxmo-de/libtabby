#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Gate 0 of SPEC-ax (14.2): checks a 4096-byte big-endian polyphase table against the hashes in
# SPEC-ax 10.1, as a whole and set by set.
#
#   check-table.sh <table.bin> [label]

set -e

file=$1
label=${2:-$1}

if command -v sha256sum >/dev/null 2>&1; then
	sha() { sha256sum | cut -d' ' -f1; }
else
	sha() { shasum -a 256 | cut -d' ' -f1; }
fi

fail=0
check() {
	got=$1
	want=$2
	what=$3
	if [ "$got" = "$want" ]; then
		echo "ok   $label $what"
	else
		echo "FAIL $label $what: got $got, want $want"
		fail=1
	fi
}

size=$(wc -c < "$file" | tr -d ' ')
if [ "$size" != 4096 ]; then
	echo "FAIL $label: $size bytes, want 4096"
	exit 1
fi

check "$(sha < "$file")" f416bf149beef220fef63baea1c778585d6b917f6cb48e170cf2ee8019f17ce3 "whole table"
check "$(dd if="$file" bs=1024 skip=0 count=1 2>/dev/null | sha)" 305a959252b530cffb3b6f3b5905468a7f1f6d39044d1ae8792c0e83071c14dc "set 0"
check "$(dd if="$file" bs=1024 skip=1 count=1 2>/dev/null | sha)" 846fcbc8c64235c29a93812ecd547b628aa2136fc37037cd29ad035423c52f23 "set 1"
check "$(dd if="$file" bs=1024 skip=2 count=1 2>/dev/null | sha)" ce18313c89bcc03e737c4b27de289b8fa03511d83283ef2e746fa71714d1599a "set 2"
check "$(dd if="$file" bs=1024 skip=3 count=1 2>/dev/null | sha)" 5f70bf18a086007016e948b04aed3b82103a36bea41755b6cddfaf10ace3c6ef "set 3"

exit $fail
