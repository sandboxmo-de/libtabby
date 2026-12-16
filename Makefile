# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT licence. The full text is in LICENSE.

CC ?= cc
AR ?= ar
CFLAGS ?= -O2

# A project header that sets the build masks (see include/tabby/config.h).
TABBY_CONFIG ?=

TABBY_CFLAGS = -std=c99 -Wall -Wextra -pedantic -ffp-contract=off -Iinclude
ifneq ($(TABBY_CONFIG),)
TABBY_CFLAGS += -DTABBY_USER_CONFIG='"$(abspath $(TABBY_CONFIG))"'
endif

DECODE_SRCS = src/decode/decode.c src/decode/decode-pcm.c src/decode/decode-libc.c \
	src/decode/decode-wav.c src/decode/decode-au.c src/decode/decode-mp3.c \
	src/decode/decode-vorbis.c
SRCS = src/version.c src/ax.c src/ax-coefs.c $(DECODE_SRCS)
OBJS = $(SRCS:.c=.o)
HEADERS = include/tabby/config.h include/tabby/version.h include/tabby/ax.h \
	include/tabby/decode.h src/decode/decode-internal.h

all: libtabby.a

libtabby.a: $(OBJS)
	rm -f $@
	$(AR) rcs $@ $(OBJS)

%.o: %.c $(HEADERS) $(TABBY_CONFIG)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -c -o $@ $<

# stb_vorbis has a few helpers that only its pull API uses.
src/decode/decode-vorbis.o: TABBY_CFLAGS += -Wno-unused-function
src/decode/decode-mp3.o: src/bundled/minimp3/minimp3.h
src/decode/decode-vorbis.o: src/bundled/stb_vorbis/stb_vorbis.c

# Tests. The AX checks are gates 0 and 1 of SPEC-ax: the built-in polyphase table must match
# its generator and the spec's hashes, and the probe's facts must equal the reference's.
TESTDIR = build/test

$(TESTDIR):
	mkdir -p $@

$(TESTDIR)/gen-ax-coefs: tools/gen-ax-coefs.c | $(TESTDIR)
	$(CC) -std=c99 -Wall -Wextra -ffp-contract=off $(CFLAGS) -o $@ $< -lm

$(TESTDIR)/ax-probe: tests/ax/ax-probe.c tests/ax/tabby-ax.h include/tabby/ax.h libtabby.a | $(TESTDIR)
	$(CC) -std=c99 -ffp-contract=off -DTABBY -Itests/ax -Iinclude $(CFLAGS) -o $@ $< libtabby.a

$(TESTDIR)/ax-coefs-load: tests/ax/coefs-load.c include/tabby/ax.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -o $@ $< libtabby.a

check-ax-table: $(TESTDIR)/gen-ax-coefs $(TESTDIR)/ax-probe $(TESTDIR)/ax-coefs-load
	$(TESTDIR)/gen-ax-coefs > $(TESTDIR)/ax-coefs.c
	cmp $(TESTDIR)/ax-coefs.c src/ax-coefs.c
	@echo "ok   src/ax-coefs.c matches its generator"
	$(TESTDIR)/gen-ax-coefs -be > $(TESTDIR)/ax-table-gen.bin
	sh tests/ax/check-table.sh $(TESTDIR)/ax-table-gen.bin generator
	$(TESTDIR)/ax-probe table > $(TESTDIR)/ax-table-lib.bin
	sh tests/ax/check-table.sh $(TESTDIR)/ax-table-lib.bin library
	$(TESTDIR)/ax-coefs-load $(TESTDIR)/ax-table-lib.bin

check-ax-probe: $(TESTDIR)/ax-probe
	$(TESTDIR)/ax-probe facts > $(TESTDIR)/ax-probe-facts.txt
	diff tests/ax/ax-probe-facts-576c976d.txt $(TESTDIR)/ax-probe-facts.txt
	@echo "ok   probe facts match 576c976d"

# The decode tests. "malformed" (every cut of the test files and 3600 random mutations) runs
# on its own as the fuzz-lite check; the hashes must equal the fork's decoder at 3977be19.
$(TESTDIR)/decode-test: tests/decode/decode-test.c tests/decode/decode-vectors.h include/tabby/decode.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -o $@ $< libtabby.a -lm

DECODE_CASES = wav_encodings au_encodings g711 rounding wav_structure arguments mp3 vorbis allocator

check-decode: $(TESTDIR)/decode-test
	$(TESTDIR)/decode-test $(DECODE_CASES)
	sh tests/decode/check-hashes.sh $(TESTDIR)/decode-test $(TESTDIR)/decode-hashes.txt

check-decode-fuzz: $(TESTDIR)/decode-test
	$(TESTDIR)/decode-test malformed

# Links a small program against libtabby.a and checks it pulls in nothing but libtabby, libc
# and libm.
check-reach: libtabby.a | $(TESTDIR)
	CC="$(CC)" sh tools/check-reach.sh libtabby.a $(TESTDIR)/reach -DTABBY_REACH_AX -DTABBY_REACH_DECODE

check: check-ax-table check-ax-probe check-decode check-decode-fuzz check-reach

clean:
	rm -f $(OBJS) libtabby.a
	rm -rf $(TESTDIR)

.PHONY: all clean check check-ax-table check-ax-probe check-decode check-decode-fuzz check-reach
