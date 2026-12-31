# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

CC ?= cc
AR ?= ar
CFLAGS ?= -O2

# A project header that sets the build masks (see include/tabby/config.h).
TABBY_CONFIG ?=

# The song code's and BASS player's logarithms and powers, and the player's sin, come from samebits'
# f64 module, so that they're the same on every system (samebits 1.0.0,
# github.com/sandboxmo-de/samebits), found through SAMEBITS_DIR or a samebits folder next to this one.
# SB_F64_REVISION names the module's results, bit for bit, so another revision is refused.
ifeq ($(SAMEBITS_DIR),)
ifneq ($(GEOM_DIR),)
$(error libtabby needs samebits, not geom: set SAMEBITS_DIR to samebits 1.0.0's folder instead of GEOM_DIR)
endif
endif
SAMEBITS_DIR ?= $(firstword $(wildcard ../samebits))
ifeq ($(SAMEBITS_DIR),)
$(error libtabby needs samebits 1.0.0: set SAMEBITS_DIR, or put samebits next to libtabby)
endif
ifeq ($(shell grep -c '^.define SB_F64_REVISION 2$$' $(SAMEBITS_DIR)/include/samebits/f64.h 2>/dev/null),1)
else
$(error SAMEBITS_DIR=$(SAMEBITS_DIR) isn't samebits 1.0.0 (its f64 module isn't revision 2))
endif
SAMEBITS_CFLAGS = -I$(SAMEBITS_DIR)/include
SAMEBITS_SRCS = $(SAMEBITS_DIR)/src/f64/f64_exp.c $(SAMEBITS_DIR)/src/f64/f64_trig.c

TABBY_CFLAGS = -std=c99 -Wall -Wextra -pedantic -ffp-contract=off -Iinclude
ifneq ($(TABBY_CONFIG),)
TABBY_CFLAGS += -DTABBY_USER_CONFIG='"$(abspath $(TABBY_CONFIG))"'
endif

DECODE_SRCS = src/decode/decode.c src/decode/decode-pcm.c src/decode/decode-libc.c src/decode/decode-src.c src/decode/decode-step.c \
	src/decode/decode-wav.c src/decode/decode-au.c src/decode/decode-mp3.c \
	src/decode/decode-vorbis.c src/decode/decode-flac.c
SFX_SRCS = src/sfx/sfx.c src/sfx/sfx-libc.c src/sfx/sfx-bass.c src/sfx/events.c
STREAM_SRCS = src/stream/stream.c src/stream/music.c src/stream/ring.c
SONG_SRCS = src/song/song.c src/song/song-libc.c src/song/reader.c src/song/text.c src/song/samples.c \
	src/song/edges.c src/song/load-669.c src/song/load-it.c src/song/load-xm.c src/song/load-s3m.c src/song/load-mod.c src/song/load-mtm.c src/song/load-stm.c src/song/load-okt.c src/song/load-ult.c src/song/load-far.c src/song/load-mdl.c src/song/load-psm.c src/song/load-mo3.c src/song/derive-bass.c src/song/derive-it.c src/song/edit.c src/song/edit-it-cell.c src/song/edit-samples.c src/song/edit-instruments.c src/song/edit-settings.c
PLAYER_SRCS = src/player/player.c src/player/bass/bass.c src/player/bass/bass-voice.c \
	src/player/bass/bass-mix.c src/player/bass/bass-model.c \
	src/player/it/it-control.c src/player/it/it-voice.c src/player/it/it-mix.c src/player/it/it-player.c \
	src/player/it/it-state.c src/player/it/it-edit.c src/player/it/it-preview.c src/player/it/it-snapshot.c \
	src/player/bass/bass-preview.c src/player/bass/bass-snapshot.c \
	src/player/preview.c
SRCS = src/version.c ports/wii/ax.c ports/wii/ax-coefs.c $(DECODE_SRCS) $(SFX_SRCS) $(STREAM_SRCS) $(SONG_SRCS) \
	$(PLAYER_SRCS)
SAMEBITS_OBJS = src/player/samebits-f64_exp.o src/player/samebits-f64_trig.o
OBJS = $(SRCS:.c=.o) $(SAMEBITS_OBJS)
# the song files that work out a pitch or a level
SAMEBITS_SONG_OBJS = $(foreach f,derive-bass derive-it edit-it-cell edit-samples load-mo3 load-mod load-psm load-ult load-xm,src/song/$(f).o)
HEADERS = include/tabby/config.h include/tabby/version.h include/tabby/ax.h \
	include/tabby/decode.h include/tabby/sfx.h include/tabby/stream.h include/tabby/asset.h \
	include/tabby/song.h include/tabby/edit.h include/tabby/player.h include/tabby/preview.h src/decode/decode-internal.h src/sfx/sfx-internal.h \
	src/stream/stream-internal.h src/song/song-internal.h src/tabby-internal.h src/tabby-atomic.h \
	src/player/bass/bass.h src/player/bass/bass-engine.h src/player/bass/bass-port.h src/player/player-internal.h src/player/preview-internal.h \
	src/player/it/it.h

all: libtabby.a

libtabby.a: $(OBJS)
	rm -f $@
	$(AR) rcs $@ $(OBJS)

%.o: %.c $(HEADERS) $(TABBY_CONFIG)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -c -o $@ $<

# stb_vorbis has a few helpers that only its pull API uses.
src/decode/decode-vorbis.o: TABBY_CFLAGS += -Wno-unused-function
src/decode/decode-flac.o: TABBY_CFLAGS += -Wno-unused-function
src/decode/decode-flac.o: src/bundled/dr_flac/dr_flac.h
src/decode/decode-mp3.o: src/bundled/minimp3/minimp3.h
src/decode/decode-vorbis.o: src/bundled/stb_vorbis/stb_vorbis.c
src/sfx/sfx.o: src/sfx/sfx-tables.h
src/sfx/sfx-bass.o: src/sfx/sfx-bass-tables.h
src/song/text.o: src/song/codepage-tables.h
src/player/player.o src/player/preview.o src/player/it/it-preview.o src/player/it/it-snapshot.o src/player/bass/bass-preview.o src/player/bass/bass-snapshot.o src/player/bass/bass.o src/player/bass/bass-voice.o src/player/bass/bass-mix.o src/player/bass/bass-model.o: TABBY_CFLAGS += -Isrc
src/player/it/it-control.o src/player/it/it-voice.o src/player/it/it-mix.o src/player/it/it-player.o src/player/it/it-state.o src/player/it/it-edit.o: TABBY_CFLAGS += -Isrc
src/player/it/it-voice.o src/player/it/it-mix.o: src/player/it/it_tables.h
src/player/it/it-mix.o: src/player/it/it-interp.h
src/player/bass/bass-voice.o $(SAMEBITS_SONG_OBJS): TABBY_CFLAGS += $(SAMEBITS_CFLAGS)
$(SAMEBITS_SONG_OBJS): build/samebits-config
src/player/bass/bass-voice.o: src/player/bass/bass_tables.h build/samebits-config
src/player/bass/bass.o: src/player/bass/bass_tables.h

# samebits' f64 module, compiled into libtabby.a. build/samebits-config holds the folder it came from, so
# a new SAMEBITS_DIR rebuilds what depends on it.
build/samebits-config: FORCE
	@mkdir -p build
	@echo "$(abspath $(SAMEBITS_DIR)) $(SAMEBITS_CFLAGS)" | cmp -s - $@ || echo "$(abspath $(SAMEBITS_DIR)) $(SAMEBITS_CFLAGS)" > $@
src/player/samebits-%.o: $(SAMEBITS_DIR)/src/f64/%.c $(wildcard $(SAMEBITS_DIR)/src/f64/*.h) $(SAMEBITS_DIR)/include/samebits/f64.h build/samebits-config
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) $(CFLAGS) -c -o $@ $<
FORCE:

# The structural dump of a module (TESTPLAN-song-loaders section 3), for comparing an import
# with the reference's. Not part of all, since a cross build of the library needn't run it.
DUMP_SRCS = tools/dump/song-dump.c tools/dump/sha256.c
DUMP_HEADERS = tools/dump/song-dump.h tools/dump/sha256.h

build/tabby-dump: tools/tabby-dump.c $(DUMP_SRCS) $(DUMP_HEADERS) $(HEADERS) libtabby.a
	mkdir -p build
	$(CC) $(TABBY_CFLAGS) -Isrc/song -Itools/dump $(CFLAGS) -o $@ tools/tabby-dump.c $(DUMP_SRCS) libtabby.a -lm

tabby-dump: build/tabby-dump

build/tabby-play: tools/tabby-play.c tools/tabby-play-args.c tools/tabby-play-args.h $(HEADERS) libtabby.a
	mkdir -p build
	$(CC) $(TABBY_CFLAGS) -Isrc $(CFLAGS) -o $@ tools/tabby-play.c tools/tabby-play-args.c libtabby.a -lm

tabby-play: build/tabby-play

# The IT-rules player's tick dump, MIDI log and render hashes (a test tool)
build/it-tick-dump: tools/it-tick-dump.c tools/dump/sha256.c $(HEADERS) libtabby.a
	@mkdir -p build
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -Isrc -Itools/dump -o $@ tools/it-tick-dump.c tools/dump/sha256.c libtabby.a -lm

# The seek, saved-state and duration gates of the IT-rules player (a test tool)
build/it-gates: tools/it-gates.c $(HEADERS) libtabby.a
	@mkdir -p build
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -Isrc -o $@ tools/it-gates.c libtabby.a -lm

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
	sh tests/ax/gate0.sh $(TESTDIR)/gen-ax-coefs $(TESTDIR)/ax-probe $(TESTDIR)/ax-coefs-load $(TESTDIR)

check-ax-probe: $(TESTDIR)/ax-probe
	$(TESTDIR)/ax-probe facts > $(TESTDIR)/ax-probe-facts.txt
	diff tests/ax/ax-probe-facts-576c976d.txt $(TESTDIR)/ax-probe-facts.txt
	@echo "ok   probe facts match 576c976d"

# The decode tests. "malformed" (every cut of the test files and 4800 random mutations) runs
# on its own as the fuzz-lite check; the hashes must equal the fork's decoder at 3977be19.
$(TESTDIR)/decode-test: tests/decode/decode-test.c tests/decode/decode-vectors.h tests/decode/flac-vectors.h \
		tests/decode/floor0-vectors.h include/tabby/decode.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -o $@ $< libtabby.a -lm

DECODE_CASES = wav_encodings au_encodings g711 rounding wav_structure wav_no_pad arguments mp3 vorbis vorbis_floor0 flac error_string allocator

# stb_vorbis's setup tables, made with its own value of pi. It includes the decoder's source.
$(TESTDIR)/vorbis-tables-test: tests/decode/vorbis-tables-test.c src/bundled/stb_vorbis/stb_vorbis.c | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Wno-unused-function $(CFLAGS) -o $@ $< -lm

check-decode: $(TESTDIR)/decode-test $(TESTDIR)/vorbis-tables-test
	$(TESTDIR)/decode-test $(DECODE_CASES)
	$(TESTDIR)/vorbis-tables-test
	sh tests/decode/check-hashes.sh $(TESTDIR)/decode-test $(TESTDIR)/decode-hashes.txt

# Regenerates the Vorbis floor 0 vectors and compares them with the committed ones. Needs
# Python 3, so it isn't part of check.
check-floor0-generated: | $(TESTDIR)
	$(PYTHON) tools/gen-vorbis-floor0-vectors.py $(TESTDIR)/floor0-vectors.h
	cmp $(TESTDIR)/floor0-vectors.h tests/decode/floor0-vectors.h
	@echo "ok   floor 0 vectors match their generator"

check-decode-fuzz: $(TESTDIR)/decode-test
	$(TESTDIR)/decode-test malformed

# Budgeted decoding, the MP3 length scan, the WAV cache header and formats
# behind an ID3v2 tag
$(TESTDIR)/step-test: tests/decode/step-test.c tests/decode/decode-vectors.h tests/decode/flac-vectors.h \
		tests/decode/floor0-vectors.h tests/stream/stream-vectors.h include/tabby/decode.h include/tabby/stream.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -o $@ $< libtabby.a -lm

STEP_CASES = step_equal step_budget step_dest step_arguments scan_mp3 wav_cache id3_flac

check-step: $(TESTDIR)/step-test
	$(TESTDIR)/step-test $(STEP_CASES)

# The effects pool: its unit cases, and sfx-check, whose output (three mix hashes and the
# voices' status lines) must equal tests/sfx/sfx-check-expected.txt.
$(TESTDIR)/sfx-test: tests/sfx/sfx-test.c src/sfx/sfx-tables.h include/tabby/sfx.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc $(CFLAGS) -o $@ $< libtabby.a -lm

$(TESTDIR)/sfx-check: tests/sfx/sfx-check.c include/tabby/sfx.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -o $@ $< libtabby.a

# Effects banks and the event ring
$(TESTDIR)/asset-test: tests/sfx/asset-test.c src/sfx/sfx-tables.h include/tabby/sfx.h include/tabby/asset.h \
		libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc $(CFLAGS) -o $@ $< libtabby.a -lm

check-sfx: $(TESTDIR)/sfx-test $(TESTDIR)/sfx-check $(TESTDIR)/asset-test
	$(TESTDIR)/sfx-test
	$(TESTDIR)/asset-test
	sh tests/sfx/check-sfx.sh $(TESTDIR)/sfx-check $(TESTDIR)/sfx-check.txt

# Streams and the music player. "fuzz" (cut and damaged files) runs on its own as the
# fuzz-lite check.
$(TESTDIR)/stream-test: tests/stream/stream-test.c tests/stream/stream-vectors.h tests/decode/decode-vectors.h tests/decode/flac-vectors.h \
		tests/decode/floor0-vectors.h include/tabby/stream.h src/stream/stream-internal.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc $(CFLAGS) -o $@ $< libtabby.a -lm

STREAM_CASES = arguments equal seek window loop music_voice music_fade music_pause music_api allocator

check-stream: $(TESTDIR)/stream-test
	$(TESTDIR)/stream-test $(STREAM_CASES)

check-stream-fuzz: $(TESTDIR)/stream-test
	$(TESTDIR)/stream-test fuzz

# Streams on PCM and byte rings, with a producer thread in the stress case (pthreads)
$(TESTDIR)/ring-test: tests/stream/ring-test.c tests/stream/stream-vectors.h tests/decode/decode-vectors.h \
		tests/decode/flac-vectors.h include/tabby/stream.h include/tabby/asset.h libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc -DRT_THREADS $(CFLAGS) -pthread -o $@ $< libtabby.a -lm

RING_CASES = arguments pcm_stream byte_stream music_equal underrun stress

check-ring: $(TESTDIR)/ring-test
	$(TESTDIR)/ring-test $(RING_CASES)

# The stress case again with the library and the test built under ThreadSanitizer. Needs a
# compiler and platform with TSan, so it isn't part of check.
TSAN_CFLAGS = -O1 -g -fsanitize=thread
$(TESTDIR)/ring-test-tsan: tests/stream/ring-test.c $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Wno-unused-function -Isrc -DRT_THREADS $(TSAN_CFLAGS) -pthread -o $@ \
		tests/stream/ring-test.c $(SRCS) $(SAMEBITS_SRCS) -lm

check-ring-tsan: $(TESTDIR)/ring-test-tsan
	TSAN_OPTIONS=halt_on_error=1 $(TESTDIR)/ring-test-tsan stress arguments

# The song model and its importers: unit cases, the synthetic files of TESTPLAN-song-loaders
# 5.3 (IT), 6.2 (XM), 7.2 (S3M), 8.2 (MOD) and 9.2 (MO3), and SPEC-load-669, -mtm, -stm, -okt, -ult, -far, -mdl and -psm, with their expected dump lines, the
# allocation-failure sweep over them, and cut and damaged copies of them (fuzz-lite).
$(TESTDIR)/song-test: tests/song/song-test.c tests/lend.h $(DUMP_SRCS) $(DUMP_HEADERS) $(HEADERS) libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc/song -Itools/dump $(CFLAGS) -o $@ tests/song/song-test.c $(DUMP_SRCS) \
		libtabby.a -lm

SONG_CASES = reader codepage compat_table sha256 tune top_speed loop_tick macro_parse counting api vectors
BORROW_CASES = borrow borrow-edit borrow-fuzz
SONG_VECTORS = it xm s3m mod mo3 669 mtm stm okt ult far mdl psm
# Fuzzed in full by check-song-fuzz-long, and with fewer cuts and damaged copies by check
SONG_FUZZ_LONG = 669 mtm stm okt ult far mdl psm
# tests/song/given has files that no generator here makes, with lines that came with them
SONG_GIVEN = mdl psm

check-song: $(TESTDIR)/song-test build/tabby-dump
	for c in $(SONG_CASES); do $(TESTDIR)/song-test $$c tests/song/vectors/it || exit 1; done
	for v in $(filter-out it,$(SONG_VECTORS)); do $(TESTDIR)/song-test vectors tests/song/vectors/$$v || exit 1; done
	for v in $(SONG_GIVEN); do $(TESTDIR)/song-test vectors tests/song/given/$$v || exit 1; done

check-song-oom: $(TESTDIR)/song-test
	for v in $(SONG_VECTORS); do $(TESTDIR)/song-test oom tests/song/vectors/$$v || exit 1; done

check-song-fuzz: $(TESTDIR)/song-test
	for v in $(filter-out $(SONG_FUZZ_LONG),$(SONG_VECTORS)); do $(TESTDIR)/song-test fuzz tests/song/vectors/$$v || exit 1; done
	for v in $(SONG_FUZZ_LONG); do $(TESTDIR)/song-test fuzz-short tests/song/vectors/$$v || exit 1; done
	$(TESTDIR)/song-test fuzz-short $(S3M_FUZZ_FILES)

# The player tests' S3Ms, for the import cases. The slow ones get every file whose name ends in
# 1, and the kinds that have few.
S3M_IMPORT_FILES = $(sort $(wildcard tests/player/vectors/p-s3m-*.s3m))
S3M_FUZZ_FILES = $(sort $(wildcard tests/player/vectors/p-s3m-*1.s3m) \
	$(foreach k,add break cut- pan s9i special volume,$(wildcard tests/player/vectors/p-s3m-$(k)*.s3m)))

# Imports that borrow their sample points from the host, and edits of them. The points are
# in pages that can only be read, with none beside them. Then both players and the edits
# with borrowed points in every song (TABBY_TEST_BORROW), against the same expected renders.
check-song-borrow: $(TESTDIR)/song-test
	for c in $(BORROW_CASES); do for v in $(SONG_VECTORS); do \
		$(TESTDIR)/song-test $$c tests/song/vectors/$$v || exit 1; done; done
	for c in borrow borrow-edit; do $(TESTDIR)/song-test $$c $(S3M_IMPORT_FILES) || exit 1; done
	$(TESTDIR)/song-test borrow-fuzz $(S3M_FUZZ_FILES)

check-player-borrow: $(TESTDIR)/player-test $(TESTDIR)/it-player-test $(TESTDIR)/edit-test
	TABBY_TEST_BORROW=1 $(TESTDIR)/player-test renders tests/player/vectors tests/player/renders.txt
	TABBY_TEST_BORROW=1 $(TESTDIR)/player-test rules tests/player/mtm-renders.txt $(MTM_PLAYER_FILES)
	TABBY_TEST_BORROW=1 $(TESTDIR)/player-test rules tests/player/xm-mod-renders.txt $(XM_MOD_PLAYER_FILES)
	TABBY_TEST_BORROW=1 $(TESTDIR)/player-test rules tests/player/s3m-renders.txt $(S3M_PLAYER_FILES)
	TABBY_TEST_BORROW=1 $(TESTDIR)/player-test rules tests/player/it-rules-renders.txt $(IT_RULE_FILES)
	TABBY_TEST_BORROW=1 $(TESTDIR)/player-test rebind $(PLAYER_FILES)
	TABBY_TEST_BORROW=1 $(TESTDIR)/it-player-test renders tests/player/it-renders.txt $(wildcard tests/player/vectors/*.it)
	TABBY_TEST_BORROW=1 $(TESTDIR)/it-player-test reference tests/player/edit-renders.txt $(EDIT_VECTORS)
	TABBY_TEST_BORROW=1 $(TESTDIR)/it-player-test stops tests/player/it-stop-renders.txt $(wildcard tests/player/it-stop/*.it)
	for c in forms seeks states; do TABBY_TEST_BORROW=1 $(TESTDIR)/it-player-test $$c $(PLAYER_FILES) || exit 1; done
	for c in same samples voices moves previews oom fuzz; do \
		TABBY_TEST_BORROW=1 $(TESTDIR)/edit-test $$c $(PLAYER_FILES) $(S3M_FUZZ_FILES) $(EDIT_VECTORS) || exit 1; done

# Every cut length up to 4000 bytes and 300 damaged copies of each file. Takes a few minutes,
# so it isn't part of check.
check-song-fuzz-long: $(TESTDIR)/song-test
	for v in $(SONG_FUZZ_LONG); do $(TESTDIR)/song-test fuzz tests/song/vectors/$$v || exit 1; done
	for v in $(SONG_GIVEN); do $(TESTDIR)/song-test fuzz tests/song/given/$$v || exit 1; done
	$(TESTDIR)/song-test fuzz $(S3M_FUZZ_FILES)

# Every song case under AddressSanitizer and UndefinedBehaviorSanitizer. Not part of check: the
# fuzz case alone takes a minute or two this way.
SAN_CFLAGS = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
$(TESTDIR)/song-test-asan: tests/song/song-test.c tests/lend.h $(SONG_SRCS) $(DECODE_SRCS) $(DUMP_SRCS) $(DUMP_HEADERS) \
		$(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -Isrc/song -Itools/dump $(SAN_CFLAGS) -o $@ tests/song/song-test.c \
		$(SONG_SRCS) $(DECODE_SRCS) src/version.c $(DUMP_SRCS) $(SAMEBITS_SRCS) -lm

check-song-asan: $(TESTDIR)/song-test-asan
	for c in $(SONG_CASES) oom fuzz $(BORROW_CASES); do $(TESTDIR)/song-test-asan $$c tests/song/vectors/it || exit 1; done
	for v in $(filter-out it,$(SONG_VECTORS)); do for c in vectors oom fuzz $(BORROW_CASES); do \
		$(TESTDIR)/song-test-asan $$c tests/song/vectors/$$v || exit 1; done; done
	for v in $(SONG_GIVEN); do for c in vectors oom fuzz $(BORROW_CASES); do \
		$(TESTDIR)/song-test-asan $$c tests/song/given/$$v || exit 1; done; done
	for c in oom fuzz-short $(BORROW_CASES); do $(TESTDIR)/song-test-asan $$c $(S3M_FUZZ_FILES) || exit 1; done

# Regenerates the song model's code page tables and vectors and compares them with the
# committed ones. Needs Python 3, so it isn't part of check.
check-song-generated: | $(TESTDIR)
	$(PYTHON) tools/gen-codepage-tables.py > $(TESTDIR)/codepage-tables.h
	cmp $(TESTDIR)/codepage-tables.h src/song/codepage-tables.h
	rm -rf $(TESTDIR)/it-vectors
	$(PYTHON) tools/gen-it-vectors.py $(TESTDIR)/it-vectors > /dev/null
	diff -r $(TESTDIR)/it-vectors tests/song/vectors/it
	rm -rf $(TESTDIR)/xm-vectors
	$(PYTHON) tools/gen-xm-vectors.py $(TESTDIR)/xm-vectors > /dev/null
	diff -r $(TESTDIR)/xm-vectors tests/song/vectors/xm
	rm -rf $(TESTDIR)/s3m-vectors
	$(PYTHON) tools/gen-s3m-vectors.py $(TESTDIR)/s3m-vectors > /dev/null
	diff -r $(TESTDIR)/s3m-vectors tests/song/vectors/s3m
	rm -rf $(TESTDIR)/mod-vectors
	$(PYTHON) tools/gen-mod-vectors.py $(TESTDIR)/mod-vectors > /dev/null
	diff -r $(TESTDIR)/mod-vectors tests/song/vectors/mod
	rm -rf $(TESTDIR)/mo3-vectors
	$(PYTHON) tools/gen-mo3-vectors.py $(TESTDIR)/mo3-vectors > /dev/null
	diff -r $(TESTDIR)/mo3-vectors tests/song/vectors/mo3
	rm -rf $(TESTDIR)/669-vectors
	$(PYTHON) tools/gen-669-vectors.py $(TESTDIR)/669-vectors > /dev/null
	diff -r $(TESTDIR)/669-vectors tests/song/vectors/669
	rm -rf $(TESTDIR)/mtm-vectors
	$(PYTHON) tools/gen-mtm-vectors.py $(TESTDIR)/mtm-vectors > /dev/null
	diff -r $(TESTDIR)/mtm-vectors tests/song/vectors/mtm
	rm -rf $(TESTDIR)/stm-vectors
	$(PYTHON) tools/gen-stm-vectors.py $(TESTDIR)/stm-vectors > /dev/null
	diff -r $(TESTDIR)/stm-vectors tests/song/vectors/stm
	rm -rf $(TESTDIR)/okt-vectors
	$(PYTHON) tools/gen-okt-vectors.py $(TESTDIR)/okt-vectors > /dev/null
	diff -r $(TESTDIR)/okt-vectors tests/song/vectors/okt
	rm -rf $(TESTDIR)/ult-vectors
	$(PYTHON) tools/gen-ult-vectors.py $(TESTDIR)/ult-vectors > /dev/null
	diff -r $(TESTDIR)/ult-vectors tests/song/vectors/ult
	rm -rf $(TESTDIR)/far-vectors
	$(PYTHON) tools/gen-far-vectors.py $(TESTDIR)/far-vectors > /dev/null
	diff -r $(TESTDIR)/far-vectors tests/song/vectors/far
	rm -rf $(TESTDIR)/mdl-vectors
	$(PYTHON) tools/gen-mdl-vectors.py $(TESTDIR)/mdl-vectors > /dev/null
	diff -r $(TESTDIR)/mdl-vectors tests/song/vectors/mdl
	rm -rf $(TESTDIR)/psm-vectors
	$(PYTHON) tools/gen-psm-vectors.py $(TESTDIR)/psm-vectors > /dev/null
	diff -r $(TESTDIR)/psm-vectors tests/song/vectors/psm
	@echo "ok   song tables and vectors match their generators"

# Reruns the table generator and compares with the committed tables. Needs Python 3, so it
# isn't part of check.
PYTHON ?= python3
check-sfx-tables: | $(TESTDIR)
	$(PYTHON) tools/gen-sfx-tables.py gain > $(TESTDIR)/sfx-tables.h
	cmp $(TESTDIR)/sfx-tables.h src/sfx/sfx-tables.h
	$(PYTHON) tools/gen-sfx-tables.py bass > $(TESTDIR)/sfx-bass-tables.h
	cmp $(TESTDIR)/sfx-bass-tables.h src/sfx/sfx-bass-tables.h
	@echo "ok   src/sfx tables match their generator"

$(TESTDIR)/player-test: tests/player/player-test.c tests/lend.h tools/dump/sha256.c $(HEADERS) libtabby.a build/samebits-config | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) $(CFLAGS) -Isrc -Itools/dump -o $@ tests/player/player-test.c tools/dump/sha256.c \
		libtabby.a -lm

$(TESTDIR)/play-args-test: tests/player/play-args-test.c tools/tabby-play-args.c tools/tabby-play-args.h $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc -Itools $(CFLAGS) -o $@ tests/player/play-args-test.c tools/tabby-play-args.c

# modules to rebind in at many places: ITs in instrument mode with carry, numbers alone, and key offs, some
# of them in MO3s, and a few of the others
REBIND_FILES = $(sort $(wildcard $(addprefix tests/player/it-rules/,p-it-r-car*-lc*.it p-it-r-gh-a-*.it p-it-r-it-number-*.it \
	p-it-r2-c4-*.it p-it-r2-cw-pitch-*.it p-it-susoff-fn-off-q-*.it p-it-gap-next18-*q*.it p-it-offqe-*-0-1.it \
	p-it-ppmap-*.it) $(addprefix tests/player/mo3-rules/,p-mo3-it-base-2-*.mo3 p-mo3-it-ppmap-*.mo3 p-mo3-past-it*.mo3 \
	p-mo3-mtm-top-loop-1*.mo3 p-mo3-xm-vcv4-A*.mo3) $(addprefix tests/player/case-rules/,p-xm-offe9-*.xm p-mod-miss-2*.mod)))

# The modules the player's behavior tests run over: its own synthetic modules and the loader
# vectors (the play-through check, the slowest, skips the MOD and MO3 ones). The results in
# the lists for the MTM, XM and MOD ones are retail BASS's.
MTM_PLAYER_FILES = $(sort $(wildcard tests/player/vectors/p-mtm-*.mtm) $(wildcard tests/player/vectors/p-mtm-*.mo3))
XM_MOD_PLAYER_FILES = $(sort $(wildcard tests/player/vectors/p-mod-*.mod) $(wildcard tests/player/vectors/p-xm-*.xm) \
	$(wildcard tests/player/vectors/p-xma-*.xm) $(wildcard tests/player/vectors/p-mo3-z-*.mo3))
# p-s3m-add-volumes is only for the edit test
S3M_PLAYER_FILES = $(filter-out %/p-s3m-add-volumes.s3m,$(sort \
	$(foreach k,add again cutnum cutnum2 held numg numlast pansur r rows s00 s60 s9f s9i scutg sur169 sur26 tempo ticks time vibmiss vibnum volpan vw,$(wildcard tests/player/vectors/p-s3m-$(k)-*.s3m)) \
	$(wildcard tests/player/vectors/p-mo3-s3m-*.mo3) $(wildcard tests/player/vectors/p-mo3s3m-*.mo3) \
	$(wildcard tests/player/vectors/p-mo3s-off*-*.mo3)))
# ITs, and MO3s made from ITs, for the rules that BASS plays them by, with retail's results in
# it-rules-renders.txt. They aren't among PLAYER_FILES.
IT_RULE_FILES = $(sort $(wildcard tests/player/it-rules/*.it) $(wildcard tests/player/it-rules/*.mo3))
# MO3s made from ITs, S3Ms, XMs and MODs, in the forms of versions 3 and 5
MO3_RULE_FILES = $(sort $(wildcard tests/player/mo3-rules/*.mo3))
# modules of the other formats that only this check plays, for rules with many cases
CASE_RULE_FILES = $(sort $(wildcard tests/player/case-rules/*))
# MO3s with the note values 120 to 255 in their tracks, with retail BASS's results in
# note-value-renders.txt
NOTE_VALUE_FILES = $(sort $(wildcard tests/player/vectors/p-mo3-nv*-*.mo3))
PLAYER_FILES = $(wildcard tests/player/vectors/*.it) $(MTM_PLAYER_FILES) $(XM_MOD_PLAYER_FILES) $(NOTE_VALUE_FILES) \
	$(wildcard tests/song/vectors/it/*.it) \
	$(wildcard tests/song/vectors/xm/*.xm) $(wildcard tests/song/vectors/s3m/*.s3m) \
	$(wildcard tests/song/vectors/mod/*.mod) $(wildcard tests/song/vectors/mo3/*.mo3) \
	$(wildcard tests/song/vectors/669/*.669) $(wildcard tests/song/vectors/mtm/*.mtm) \
	$(wildcard tests/song/vectors/stm/*.stm) $(wildcard tests/song/vectors/ult/*.ult) $(wildcard tests/song/vectors/okt/*.okt) \
	$(wildcard tests/song/vectors/far/*.far) $(wildcard tests/song/vectors/mdl/*.mdl) $(wildcard tests/song/vectors/psm/*.psm)
PLAYER_SEEK_FILES = $(wildcard tests/player/vectors/*.it) $(wildcard tests/song/vectors/it/*.it) \
	$(wildcard tests/song/vectors/xm/*.xm) $(wildcard tests/song/vectors/s3m/*.s3m) \
	$(sort $(wildcard tests/player/vectors/p-xm-e-*.xm) $(wildcard tests/player/vectors/p-xm-c-never-*.xm) \
	$(wildcard tests/player/vectors/p-s3m-rows-*-sb*.s3m) \
	$(wildcard tests/player/vectors/p-*-rows-next-rand*) $(wildcard tests/player/vectors/p-*-z-*))

# The BASS player against its own earlier renders of the synthetic modules, the out-of-memory
# sweep of create, the option errors, tabby-play's command line, the seek modes, events,
# mute and solo, and rebinding
check-player: $(TESTDIR)/player-test $(TESTDIR)/play-args-test
	$(TESTDIR)/play-args-test
	$(TESTDIR)/player-test math
	$(TESTDIR)/player-test stopback tests/player/vectors
	$(TESTDIR)/player-test delay-repeat tests/player/vectors
	$(TESTDIR)/player-test gslide-delay tests/player/vectors
	$(TESTDIR)/player-test tremor-note tests/player/vectors
	$(TESTDIR)/player-test s3m-effects tests/player/vectors
	$(TESTDIR)/player-test loud-ramps tests/player/vectors
	$(TESTDIR)/player-test wild-filter tests/player/vectors
	$(TESTDIR)/player-test xm-loop tests/player/vectors
	$(TESTDIR)/player-test rates tests/player/e00-renders.txt tests/player/vectors
	$(TESTDIR)/player-test left-loop tests/player/vectors
	$(TESTDIR)/player-test note-cut tests/player/vectors
	$(TESTDIR)/player-test blank-patterns tests/player/vectors
	$(TESTDIR)/player-test import-rules tests/player/vectors
	$(TESTDIR)/player-test posloop tests/player/vectors
	$(TESTDIR)/player-test restarts tests/player/vectors
	$(TESTDIR)/player-test s6x-row tests/player/vectors
	$(TESTDIR)/player-test renders tests/player/vectors tests/player/renders.txt
	$(TESTDIR)/player-test rules tests/player/mtm-renders.txt $(MTM_PLAYER_FILES)
	$(TESTDIR)/player-test rules tests/player/xm-mod-renders.txt $(XM_MOD_PLAYER_FILES)
	$(TESTDIR)/player-test rules tests/player/s3m-renders.txt $(S3M_PLAYER_FILES)
	$(TESTDIR)/player-test rules tests/player/it-rules-renders.txt $(IT_RULE_FILES)
	$(TESTDIR)/player-test rules tests/player/mo3-rules-renders.txt $(MO3_RULE_FILES)
	$(TESTDIR)/player-test rules tests/player/case-rules-renders.txt $(CASE_RULE_FILES)
	$(TESTDIR)/player-test rules tests/player/note-value-renders.txt $(NOTE_VALUE_FILES)
	$(TESTDIR)/player-test oom tests/player/vectors
	$(TESTDIR)/player-test options tests/player/vectors
	$(TESTDIR)/player-test formats tests/player/vectors
	$(TESTDIR)/player-test seeks $(PLAYER_SEEK_FILES)
	$(TESTDIR)/player-test mono $(PLAYER_FILES)
	$(TESTDIR)/player-test fuzz $(PLAYER_FILES)
	$(TESTDIR)/player-test events $(PLAYER_FILES)
	$(TESTDIR)/player-test mute $(PLAYER_FILES)
	$(TESTDIR)/player-test rebind $(PLAYER_FILES)
	$(TESTDIR)/player-test rebind-points $(REBIND_FILES)
	$(TESTDIR)/player-test max-rate $(PLAYER_FILES)

# The IT-rules player: its own earlier renders, the output forms, seeks, events, mute, rebinding,
# options, saved states (exactness, refusals, edited songs), the out-of-memory sweep and
# damaged songs and states
# Songs for the edit tests, with the reference player's renders in edit-renders.txt
EDIT_VECTORS = $(sort $(wildcard tests/player/edit-vectors/*))
ADD_CHANNEL_FILES = $(sort $(wildcard tests/player/vectors/p-*-add-*))
IT_PLAYER_CASES = forms seeks durations speed-0 events mute rebind empty-envelope gaussian options states edits oom fuzz fuzz-states \
	tracker-mute mute-tail mute-mark voice-limit past-count restored-pan tracker-compat pitch-range idle tracker-key rebind-numbers snapshot-units key-midi
$(TESTDIR)/it-player-test: tests/player/it-player-test.c tests/lend.h tools/dump/sha256.c $(HEADERS) libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -Isrc -Itools/dump -o $@ tests/player/it-player-test.c tools/dump/sha256.c \
		libtabby.a -lm

check-it-player: $(TESTDIR)/it-player-test
	$(TESTDIR)/it-player-test renders tests/player/it-renders.txt $(wildcard tests/player/vectors/*.it)
	$(TESTDIR)/it-player-test reference tests/player/edit-renders.txt $(EDIT_VECTORS)
	$(TESTDIR)/it-player-test stops tests/player/it-stop-renders.txt $(wildcard tests/player/it-stop/*.it)
	for c in $(IT_PLAYER_CASES); do $(TESTDIR)/it-player-test $$c $(PLAYER_FILES) || exit 1; done

$(TESTDIR)/it-player-test-asan: tests/player/it-player-test.c tests/lend.h tools/dump/sha256.c $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -Itools/dump $(SAN_CFLAGS) -Wno-unused-function -o $@ \
		tests/player/it-player-test.c tools/dump/sha256.c $(SRCS) $(SAMEBITS_SRCS) -lm

check-it-player-asan: $(TESTDIR)/it-player-test-asan
	$(TESTDIR)/it-player-test-asan renders tests/player/it-renders.txt $(wildcard tests/player/vectors/*.it)
	$(TESTDIR)/it-player-test-asan reference tests/player/edit-renders.txt $(EDIT_VECTORS)
	$(TESTDIR)/it-player-test-asan stops tests/player/it-stop-renders.txt $(wildcard tests/player/it-stop/*.it)
	for c in $(IT_PLAYER_CASES); do $(TESTDIR)/it-player-test-asan $$c $(PLAYER_FILES) || exit 1; done

# Edits (tabby/edit.h) with both players playing: errors, positions, edits that change nothing,
# an edited song against an import of it, the IT form, the out-of-memory sweep, random edits, and
# edits beside two rendering threads (pthreads)
# The MO3s with notes above the IT form's highest one
HIGH_NOTE_FILES = $(sort $(wildcard tests/song/vectors/mo3/o13-notes-*.mo3) \
	$(wildcard tests/player/vectors/p-mo3-s3m-*-notes-60.mo3))
# MO3s with three samples, for the case that leaves one in the bank
PAST_BANK_FILES = tests/player/mo3-rules/p-mo3-v3-it-gap-heldoff-off1-g-tremor-s-it.mo3 \
	tests/player/mo3-rules/p-mo3-v3-it-gap-tremor18-g1-15-io-it.mo3
# a file or two for each rule of the BASS player's that only the player tests' songs show
EDIT_S3M_FILES = $(patsubst %,tests/player/vectors/p-s3m-%.s3m,held-i0a-3-0-g held-r48-4-2-note s00-2-num-alone s00-4-note-alone scutg-cut-2g-1 \
	scutg-note-l-noteg vw-down vw-wv-ff-10)
RULE_FILES = $(EDIT_S3M_FILES) \
	$(patsubst %,tests/player/vectors/p-mod-%.mod,first-none-num-c-bare miss9-20-twice prepan-840-num range-25-gxx \
		range-28-num rwave-43-1-two rwave-77-6) \
	$(patsubst %,tests/player/vectors/p-mtm-%.mtm,miss9-01-noloop miss9-20-twice rwave-43-1-two rwave-77-6) \
	$(patsubst %,tests/player/vectors/p-xm-%.xm,ami--110-ft56 ami-sweep-100 arp-l-48-84-f0 arp2-n91-11 fail-first-num7u-d \
		fail-offset-p8-u first-none-num-c-bare gh-i0d-w0f-left-0 gh3-v8-04-g-12 \
		ghn-notenum-40-40-01 gliss-31-a-300 gliss-off-b hold-7a4-r12-bare-0 \
		left2-gliss-30-300-arr-note left2-trem-21-13-num-2 low-ff-10-vib \
		miss-missfirst-5-40-7-100 miss9-20-twice mk-note97n-97-notenum \
		prepan-off-c4-numa range--60-gxx range-200-bare rwave-77-6 vcs-64-104-x-300 \
		vcs-f3-500-x-300) \
	$(addprefix tests/player/case-rules/,p-mod-e9-3-e91.mod p-mod-e9-7-slid.mod p-mod-gliss-3-top1.mod p-mod-miss-5-a.mod \
		p-mtm-e9-3-e91.mtm p-mtm-smp3-746-old.mtm p-s3m-qrep-3-cutrow-q01.s3m p-s3m-qrep-q02.s3m \
		p-xm-smp-mem-X-s2.xm p-xm-smp2-cnt-offA-R2.xm p-xm-smp2-rep-G.xm) \
	tests/player/mo3-rules/p-mo3-xm-vcv2-gap-e8.mo3 tests/song/vectors/it/h23-old-layout.it
# These compare a player after a reset seek with a new one, so they go without the songs with random
# waveforms: BASS's random numbers go on after a reset.
EDIT_RESET_CASES = form-back settings
EDIT_RESET_FILES = $(filter-out tests/player/vectors/p-mod-rwave-% tests/player/vectors/p-mtm-rwave-% \
	tests/player/vectors/p-xm-rwave-%,$(PLAYER_FILES)) $(EDIT_S3M_FILES) $(EDIT_VECTORS)
# Songs in which a note goes on with an envelope that isn't its instrument's
RUNNING_ENVELOPE_FILES = $(sort $(wildcard tests/player/it-rules/p-it-envsw-*.it tests/player/it-rules/p-it-gap-stopqe-*-ioc.it \
	tests/player/case-rules/p-xm-swenv-*.xm tests/player/case-rules/p-xm-swvib-*.xm \
	tests/player/mo3-rules/p-mo3-xm-swenv-*.mo3))
ENVELOPE_SLOT_FILES = $(sort $(filter-out %zero-off2.xm %zero-off2.mo3,$(wildcard \
	tests/player/case-rules/p-xm-koff3-sus-j?*-off2.xm tests/player/mo3-rules/p-mo3-xm-koff6-sus-j?*-off2.mo3 \
	tests/player/case-rules/p-xm-eneg-*-x-[36]*[85].xm tests/player/mo3-rules/p-mo3-xm-eneg-*-x-[36]*[85].mo3)))
MO3_TUNING_FILES = $(sort $(wildcard tests/player/vectors/p-mo3-s3m-*-notes-60.mo3 tests/player/mo3-rules/p-mo3-mtm-dir-50-57-45-miss3-50?.mo3))
# ITs whose filter grows without end, or whose state isn't a number from its first frame on
BROKEN_FILTER_FILES = $(addprefix tests/player/it-rules/p-it-swdeep-,d0-14-127-40.it d0-30-127-127.it d2-9-127-127-x.it d2-14-60-60-x.it)
# MO3s whose tracks end in different places, some past their last filled cells
TRACK_END_FILES = $(sort $(wildcard tests/player/mo3-rules/p-mo3-past-*.mo3 tests/player/mo3-rules/p-mo3-xm-vcv[23]-*.mo3 \
	tests/player/vectors/p-mo3-s3m-*-notes-60.mo3))
EDIT_CASES = api position same fresh it-form slides it-cell it-cell-sound restart samples voices moves instruments envelopes tuning previews let-go held rebind-others oom fuzz threads
# the formats whose samples can be louder than IT's loudest, MDLs, and a few MODs and MTMs for BASS
VOLUME_FILES = $(sort $(wildcard tests/song/vectors/mod/m01-t-*.mod) $(wildcard tests/song/vectors/mtm/t02-*.mtm) \
	$(foreach f,far mdl psm,$(wildcard tests/song/vectors/$(f)/*.$(f)) $(wildcard tests/song/given/$(f)/*.$(f))))
# what an import gives, sent back in edits
RESEND_FILES = $(sort $(foreach f,it xm s3m mod mtm mo3,$(wildcard tests/song/vectors/$(f)/*.$(f)))) \
	$(wildcard tests/player/it-rules/p-it-load-used-*.it tests/player/vectors/p-mo3-z-m*-orders-0-25?-0.mo3) $(RULE_FILES)
# without the ones with SA1, which the IT form of an S3M's cell has no place for
S3M_PAN_FILES = $(wildcard tests/player/vectors/p-s3m-volpan-???.s3m) \
	$(filter-out %-v169-sa1-none.s3m %-v169-sa1-note.s3m %-v169-sa1-v.s3m %-v169-sa1-x.s3m,$(wildcard tests/player/vectors/p-s3m-sur169-v169-*.s3m))
# S3Ms with volume bytes that ST3 doesn't have. The IT rules empty a cell with an SD0, so not those.
S3M_VOLUME_FILES = $(sort $(foreach k,alone before cut,$(wildcard tests/player/case-rules/p-s3m-vol-*-$(k).s3m)) \
	$(wildcard tests/player/case-rules/p-s3m-vol-none-*.s3m) \
	$(filter-out %-5-0-0.s3m,$(wildcard tests/player/case-rules/p-s3m-gsd-on-n-*.s3m)))
# A note that belongs to an instrument with other envelopes than it runs, and MO3s with C5 speeds of any size
OTHER_ENVELOPE_FILES = $(sort $(wildcard tests/player/it-rules/p-it-offqb-*-none-1-2.it tests/player/it-rules/p-it-offqe-*-none-?-0-1.it))
WILD_SPEED_FILES = $(sort $(wildcard tests/player/mo3-rules/p-mo3-s3m-c2s-*-fast.mo3))
# Instruments and mixing volumes between songs with the same cells
NEXT_INSTRUMENTS_FILES = $(foreach k,vol pan,$(sort $(wildcard tests/player/case-rules/p-xm-tick*-$(k).xm))) \
	$(foreach k,swenv-hi-* swenv-pan-hi-* swvib-*-e92,$(sort $(wildcard tests/player/case-rules/p-xm-$(k).xm))) \
	$(foreach k,f p,$(sort $(wildcard tests/player/it-rules/p-it-left2-filt-*-$(k).it))) \
	$(foreach k,left-old left2-old,$(sort $(wildcard tests/player/it-rules/p-it-$(k)-*.it))) \
	$(foreach k,1 8,$(sort $(wildcard tests/player/it-rules/p-it-plev-*-$(k)-n.it)))
# S3Ms with channels that have nothing but volume bytes, before and after the ones with notes
UNUSED_CHANNEL_FILES = $(sort $(wildcard tests/player/case-rules/p-s3m-unch-*-both-hold.s3m \
	tests/player/case-rules/p-s3m-unch2-own-*-before.s3m tests/player/case-rules/p-s3m-unch2-two-*.s3m))
$(TESTDIR)/edit-test: tests/player/edit-test.c tests/lend.h $(HEADERS) libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc -DRT_THREADS $(CFLAGS) -pthread -o $@ tests/player/edit-test.c libtabby.a -lm

check-edit: $(TESTDIR)/edit-test
	for c in $(EDIT_CASES); do $(TESTDIR)/edit-test $$c $(PLAYER_FILES) $(EDIT_S3M_FILES) $(EDIT_VECTORS) || exit 1; done
	for c in $(EDIT_RESET_CASES); do $(TESTDIR)/edit-test $$c $(EDIT_RESET_FILES) || exit 1; done
	$(TESTDIR)/edit-test add-channel $(ADD_CHANNEL_FILES)
	$(TESTDIR)/edit-test high-notes $(HIGH_NOTE_FILES)
	$(TESTDIR)/edit-test past-bank $(PAST_BANK_FILES)
	$(TESTDIR)/edit-test volumes $(VOLUME_FILES)
	$(TESTDIR)/edit-test resend $(RESEND_FILES)
	$(TESTDIR)/edit-test ignored-notes $(wildcard tests/song/vectors/mo3/o13-held-*.mo3) $(NOTE_VALUE_FILES)
	$(TESTDIR)/edit-test s3m-pans $(S3M_PAN_FILES)
	$(TESTDIR)/edit-test s3m-volumes $(S3M_VOLUME_FILES)
	$(TESTDIR)/edit-test unused-channels $(UNUSED_CHANNEL_FILES)
	$(TESTDIR)/edit-test next-instruments $(NEXT_INSTRUMENTS_FILES)
	for c in moves instruments; do $(TESTDIR)/edit-test $$c $(OTHER_ENVELOPE_FILES) || exit 1; done
	$(TESTDIR)/edit-test settings $(WILD_SPEED_FILES)
	$(TESTDIR)/edit-test mod-periods $(wildcard tests/player/vectors/p-mod-range-*.mod)
	$(TESTDIR)/edit-test missing-e9 tests/player/case-rules/p-mtm-e9-3-e91.mtm
	$(TESTDIR)/edit-test track-ends $(TRACK_END_FILES)
	$(TESTDIR)/edit-test running-envelopes $(RUNNING_ENVELOPE_FILES)
	$(TESTDIR)/edit-test envelope-slots $(ENVELOPE_SLOT_FILES)
	$(TESTDIR)/edit-test mo3-tunings $(MO3_TUNING_FILES)
	$(TESTDIR)/edit-test long-periods tests/player/mo3-rules/p-mo3-mp-itia-hi-n-m1.mo3

# The build that notices borrowed points the host changed, with every point borrowed
$(TESTDIR)/edit-test-checked: tests/player/edit-test.c tests/lend.h $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -DTABBY_CHECK_BORROWED=1 $(CFLAGS) -Wno-unused-function -o $@ \
		tests/player/edit-test.c $(SRCS) $(SAMEBITS_SRCS) -lm

check-edit-checked: $(TESTDIR)/edit-test-checked
	for c in same samples moves previews let-go oom fuzz; do \
		TABBY_TEST_BORROW=1 $(TESTDIR)/edit-test-checked $$c $(PLAYER_FILES) $(EDIT_VECTORS) || exit 1; done

$(TESTDIR)/edit-test-asan: tests/player/edit-test.c tests/lend.h $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -DRT_THREADS $(SAN_CFLAGS) -Wno-unused-function -pthread -o $@ \
		tests/player/edit-test.c $(SRCS) $(SAMEBITS_SRCS) -lm

check-edit-asan: $(TESTDIR)/edit-test-asan
	for c in $(EDIT_CASES); do $(TESTDIR)/edit-test-asan $$c $(PLAYER_FILES) $(EDIT_S3M_FILES) $(EDIT_VECTORS) || exit 1; done
	for c in $(EDIT_RESET_CASES); do $(TESTDIR)/edit-test-asan $$c $(EDIT_RESET_FILES) || exit 1; done
	$(TESTDIR)/edit-test-asan add-channel $(ADD_CHANNEL_FILES)
	$(TESTDIR)/edit-test-asan high-notes $(HIGH_NOTE_FILES)
	$(TESTDIR)/edit-test-asan past-bank $(PAST_BANK_FILES)
	$(TESTDIR)/edit-test-asan volumes $(VOLUME_FILES)
	$(TESTDIR)/edit-test-asan resend $(RESEND_FILES)
	$(TESTDIR)/edit-test-asan ignored-notes $(wildcard tests/song/vectors/mo3/o13-held-*.mo3) $(NOTE_VALUE_FILES)
	$(TESTDIR)/edit-test-asan s3m-pans $(S3M_PAN_FILES)
	$(TESTDIR)/edit-test-asan s3m-volumes $(S3M_VOLUME_FILES)
	$(TESTDIR)/edit-test-asan unused-channels $(UNUSED_CHANNEL_FILES)
	$(TESTDIR)/edit-test-asan next-instruments $(NEXT_INSTRUMENTS_FILES)
	for c in moves instruments; do $(TESTDIR)/edit-test-asan $$c $(OTHER_ENVELOPE_FILES) || exit 1; done
	$(TESTDIR)/edit-test-asan settings $(WILD_SPEED_FILES)
	$(TESTDIR)/edit-test-asan mod-periods $(wildcard tests/player/vectors/p-mod-range-*.mod)
	$(TESTDIR)/edit-test-asan missing-e9 tests/player/case-rules/p-mtm-e9-3-e91.mtm
	$(TESTDIR)/edit-test-asan track-ends $(TRACK_END_FILES)
	$(TESTDIR)/edit-test-asan running-envelopes $(RUNNING_ENVELOPE_FILES)
	$(TESTDIR)/edit-test-asan envelope-slots $(ENVELOPE_SLOT_FILES)
	$(TESTDIR)/edit-test-asan mo3-tunings $(MO3_TUNING_FILES)
	$(TESTDIR)/edit-test-asan long-periods tests/player/mo3-rules/p-mo3-mp-itia-hi-n-m1.mo3

$(TESTDIR)/edit-test-tsan: tests/player/edit-test.c tests/lend.h $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -DRT_THREADS $(TSAN_CFLAGS) -Wno-unused-function -pthread -o $@ \
		tests/player/edit-test.c $(SRCS) $(SAMEBITS_SRCS) -lm

# The songs for the thread tests, each of which plays for a while. Making a player takes minutes on
# some of the others with TSan. The large groups of XMs that go through one rule's values add
# nothing for the threads, so only the ones in RULE_FILES are here. All of them run with
#   make check-edit-tsan THREAD_FILES='$(ALL_THREAD_FILES)'
# and check-live, check-live-tsan and check-live-tsan-long take the same.
ALL_THREAD_FILES = $(wildcard tests/player/vectors/*.it) $(wildcard tests/player/vectors/*.xm) \
	$(wildcard tests/song/vectors/mod/m02*.mod) $(wildcard tests/song/vectors/s3m/s1*.s3m)
XM_VALUE_GROUPS = ami arp arp2 fail first gh gh3 ghn gliss hold left2 low miss miss9 mk prepan range rwave vcs
THREAD_FILES = $(filter-out $(addsuffix -%,$(addprefix tests/player/vectors/p-xm-,$(XM_VALUE_GROUPS))),$(ALL_THREAD_FILES)) \
	$(filter %.xm,$(RULE_FILES))
LET_GO_THREAD_FILES = $(RULE_FILES) $(EDIT_VECTORS)
check-edit-tsan: $(TESTDIR)/edit-test-tsan
	TSAN_OPTIONS=halt_on_error=1 $(TESTDIR)/edit-test-tsan threads $(THREAD_FILES)
	TSAN_OPTIONS=halt_on_error=1 $(TESTDIR)/edit-test-tsan let-go-threads $(LET_GO_THREAD_FILES)

# Transport, recorded notes and the preview pool (tabby/player.h, tabby/preview.h) with every
# player: the rows of each mode, a looped pattern against orders of it, rows played one by one
# against the song, saved states, notes and previews against a song that holds only that cell, a
# song with previews beside it against the song alone, random calls, and renders on another thread
LIVE_CASES = transport loop rows states record notes note-fuzz preview beside pool snapshot formats played oom pool-fuzz
$(TESTDIR)/live-test: tests/player/live-test.c $(HEADERS) libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -Isrc -DRT_THREADS $(CFLAGS) -pthread -o $@ tests/player/live-test.c libtabby.a -lm

check-live: $(TESTDIR)/live-test
	for c in $(LIVE_CASES); do $(TESTDIR)/live-test $$c $(PLAYER_FILES) || exit 1; done
	$(TESTDIR)/live-test broken-filters $(BROKEN_FILTER_FILES)
	$(TESTDIR)/live-test restarts $(wildcard tests/player/restarts/*) tests/player/vectors/p-xm-f00.xm tests/player/vectors/p-xm-f00-first.xm
	$(TESTDIR)/live-test threads $(THREAD_FILES)

# Memory of a pool and what its render calls cost
bench-live: $(TESTDIR)/live-test
	$(TESTDIR)/live-test bench $(firstword $(wildcard tests/player/vectors/p16-stereo.it))

$(TESTDIR)/live-test-asan: tests/player/live-test.c $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc $(SAN_CFLAGS) -Wno-unused-function -o $@ \
		tests/player/live-test.c $(SRCS) $(SAMEBITS_SRCS) -lm

check-live-asan: $(TESTDIR)/live-test-asan
	for c in $(LIVE_CASES); do $(TESTDIR)/live-test-asan $$c $(PLAYER_FILES) || exit 1; done
	$(TESTDIR)/live-test-asan broken-filters $(BROKEN_FILTER_FILES)
	$(TESTDIR)/live-test-asan restarts $(wildcard tests/player/restarts/*) tests/player/vectors/p-xm-f00.xm tests/player/vectors/p-xm-f00-first.xm

$(TESTDIR)/live-test-tsan: tests/player/live-test.c $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -DRT_THREADS $(TSAN_CFLAGS) -Wno-unused-function -pthread -o $@ \
		tests/player/live-test.c $(SRCS) $(SAMEBITS_SRCS) -lm

# Both make the same calls in the same songs, with every player. In the first the threads take
# turns at the lock, which takes about half an hour. In the second the rendering thread keeps the
# lock for as long as the system lets it, so the songs play about ten times as far. That takes
# most of a day.
check-live-tsan: $(TESTDIR)/live-test-tsan
	TSAN_OPTIONS=halt_on_error=1 $(TESTDIR)/live-test-tsan turns $(THREAD_FILES)

check-live-tsan-long: $(TESTDIR)/live-test-tsan
	TSAN_OPTIONS=halt_on_error=1 $(TESTDIR)/live-test-tsan threads $(THREAD_FILES)

# The player's checks under AddressSanitizer and UndefinedBehaviorSanitizer. Not part of check,
# for the time it takes.
$(TESTDIR)/player-test-asan: tests/player/player-test.c tests/lend.h tools/dump/sha256.c $(SRCS) $(HEADERS) | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SAMEBITS_CFLAGS) -Isrc -Itools/dump $(SAN_CFLAGS) -Wno-unused-function -o $@ \
		tests/player/player-test.c tools/dump/sha256.c $(SRCS) $(SAMEBITS_SRCS) -lm

check-player-asan: $(TESTDIR)/player-test-asan
	$(TESTDIR)/player-test-asan math
	$(TESTDIR)/player-test-asan stopback tests/player/vectors
	$(TESTDIR)/player-test-asan delay-repeat tests/player/vectors
	$(TESTDIR)/player-test-asan gslide-delay tests/player/vectors
	$(TESTDIR)/player-test-asan tremor-note tests/player/vectors
	$(TESTDIR)/player-test-asan s3m-effects tests/player/vectors
	$(TESTDIR)/player-test-asan loud-ramps tests/player/vectors
	$(TESTDIR)/player-test-asan wild-filter tests/player/vectors
	$(TESTDIR)/player-test-asan xm-loop tests/player/vectors
	$(TESTDIR)/player-test-asan rates tests/player/e00-renders.txt tests/player/vectors
	$(TESTDIR)/player-test-asan left-loop tests/player/vectors
	$(TESTDIR)/player-test-asan note-cut tests/player/vectors
	$(TESTDIR)/player-test-asan blank-patterns tests/player/vectors
	$(TESTDIR)/player-test-asan import-rules tests/player/vectors
	$(TESTDIR)/player-test-asan posloop tests/player/vectors
	$(TESTDIR)/player-test-asan restarts tests/player/vectors
	$(TESTDIR)/player-test-asan s6x-row tests/player/vectors
	$(TESTDIR)/player-test-asan renders tests/player/vectors tests/player/renders.txt
	$(TESTDIR)/player-test-asan rules tests/player/it-rules-renders.txt $(IT_RULE_FILES)
	$(TESTDIR)/player-test-asan rules tests/player/mo3-rules-renders.txt $(MO3_RULE_FILES)
	$(TESTDIR)/player-test-asan rules tests/player/case-rules-renders.txt $(CASE_RULE_FILES)
	$(TESTDIR)/player-test-asan rules tests/player/note-value-renders.txt $(NOTE_VALUE_FILES)
	$(TESTDIR)/player-test-asan oom tests/player/vectors
	$(TESTDIR)/player-test-asan options tests/player/vectors
	$(TESTDIR)/player-test-asan formats tests/player/vectors
	$(TESTDIR)/player-test-asan seeks $(PLAYER_SEEK_FILES)
	$(TESTDIR)/player-test-asan mono $(PLAYER_FILES)
	$(TESTDIR)/player-test-asan fuzz $(PLAYER_FILES)
	$(TESTDIR)/player-test-asan events $(PLAYER_FILES)
	$(TESTDIR)/player-test-asan mute $(PLAYER_FILES)
	$(TESTDIR)/player-test-asan rebind $(PLAYER_FILES)
	$(TESTDIR)/player-test-asan max-rate $(PLAYER_FILES)

# Rebuilds the BASS player's pitch and waveform tables and compares with the committed ones.
# The generator checks its anchor values and fails if this machine's arithmetic gives others.
check-bass-tables: | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) -o $(TESTDIR)/gen-bass-tables tools/gen-bass-tables.c -lm
	$(TESTDIR)/gen-bass-tables > $(TESTDIR)/bass_tables.h
	cmp $(TESTDIR)/bass_tables.h src/player/bass/bass_tables.h
	@echo "ok   src/player/bass tables match their generator"

# Links a small program against libtabby.a and checks it pulls in nothing but libtabby, libc
# and libm.
check-reach: libtabby.a | $(TESTDIR)
	CC="$(CC)" sh tools/check-reach.sh libtabby.a $(TESTDIR)/reach -DTABBY_REACH_AX \
		-DTABBY_REACH_DECODE -DTABBY_REACH_SFX -DTABBY_REACH_STREAM -DTABBY_REACH_SONG

check: check-ax-table check-ax-probe check-decode check-decode-fuzz check-step check-sfx check-stream \
	check-stream-fuzz check-ring check-song check-song-oom check-song-fuzz check-song-borrow check-bass-tables check-player check-it-player check-edit check-player-borrow check-edit-checked check-live check-reach

# The sound back end for the Sandbox app framework (ports/sandbox/README.md), a library of its own beside
# libtabby.a. It needs the framework's headers: SANDBOX_DIR is the folder that holds include/sbx. The app's
# SBX_PROFILE goes in CFLAGS.
SBX_LIB = libtabby-sbx.a
SBX_HEADERS = ports/sandbox/tabby-sbx.h ports/sandbox/tabby-sbx-internal.h
SBX_CFLAGS = -Isrc -Iports/sandbox -I$(SANDBOX_DIR)/include
SBX_OBJS = ports/sandbox/tabby-sbx.o ports/sandbox/tabby-sbx-files.o ports/sandbox/tabby-sbx-songs.o
SBX_TEST_SRCS = tests/sbx/sbx-test.c $(SBX_OBJS:.o=.c) $(SRCS) $(SAMEBITS_SRCS)
SBX_TEST_CFLAGS = $(SBX_CFLAGS) $(SAMEBITS_CFLAGS) -Wno-unused-function
ifneq ($(SANDBOX_DIR),)
sbx: $(SBX_LIB)

$(SBX_OBJS): %.o: %.c $(SBX_HEADERS) $(HEADERS) $(TABBY_CONFIG) \
		$(wildcard $(SANDBOX_DIR)/include/sbx/*.h) build/sandbox-config
	$(CC) $(TABBY_CFLAGS) $(SBX_CFLAGS) $(CFLAGS) -c -o $@ $<

$(SBX_LIB): $(SBX_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

build/sandbox-config: FORCE
	@mkdir -p build
	@echo "$(abspath $(SANDBOX_DIR)) $(CFLAGS)" | cmp -s - $@ || echo "$(abspath $(SANDBOX_DIR)) $(CFLAGS)" > $@

$(TESTDIR)/sbx-test: tests/sbx/sbx-test.c tests/decode/decode-vectors.h $(SBX_LIB) libtabby.a | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SBX_CFLAGS) $(CFLAGS) -o $@ $< $(SBX_LIB) libtabby.a -lm

# render() called in the middle of the app's calls, at every access to the queues between them
$(TESTDIR)/sbx-test-hook: $(SBX_TEST_SRCS) $(SBX_HEADERS) $(HEADERS) build/sandbox-config | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SBX_TEST_CFLAGS) -DTABBY_ATOMIC_HOOK $(SAN_CFLAGS) -o $@ $(SBX_TEST_SRCS) -lm

check-sbx-hook: $(TESTDIR)/sbx-test-hook
	$(TESTDIR)/sbx-test-hook interrupts

check-sbx: $(TESTDIR)/sbx-test check-sbx-hook
	$(TESTDIR)/sbx-test

# Its random calls again beside a rendering thread, under AddressSanitizer and under ThreadSanitizer
$(TESTDIR)/sbx-test-asan: $(SBX_TEST_SRCS) $(SBX_HEADERS) $(HEADERS) build/sandbox-config | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SBX_TEST_CFLAGS) -DSBT_THREADS $(SAN_CFLAGS) -pthread -o $@ $(SBX_TEST_SRCS) -lm

$(TESTDIR)/sbx-test-tsan: $(SBX_TEST_SRCS) $(SBX_HEADERS) $(HEADERS) build/sandbox-config | $(TESTDIR)
	$(CC) $(TABBY_CFLAGS) $(SBX_TEST_CFLAGS) -DSBT_THREADS $(TSAN_CFLAGS) -pthread -o $@ $(SBX_TEST_SRCS) -lm

check-sbx-asan: $(TESTDIR)/sbx-test-asan
	$(TESTDIR)/sbx-test-asan

check-sbx-tsan: $(TESTDIR)/sbx-test-tsan
	TSAN_OPTIONS=halt_on_error=1 $(TESTDIR)/sbx-test-tsan threads

check: check-sbx
else
sbx check-sbx check-sbx-hook check-sbx-asan check-sbx-tsan:
	$(error the Sandbox back end needs the framework's headers: set SANDBOX_DIR to the folder that holds include/sbx)
endif

clean:
	rm -f $(OBJS) libtabby.a $(SBX_OBJS) $(SBX_LIB)
	rm -rf $(TESTDIR)

.PHONY: FORCE all clean tabby-dump tabby-play check check-song check-song-oom check-song-fuzz check-song-borrow check-player-borrow check-song-fuzz-long check-song-generated \
	check-song-asan \
	check-ax-table check-ax-probe check-decode check-decode-fuzz check-floor0-generated check-step check-sfx \
	check-stream check-stream-fuzz check-ring check-ring-tsan check-sfx-tables check-bass-tables check-player check-player-asan \
	check-it-player check-it-player-asan check-edit check-edit-asan check-edit-checked check-edit-tsan check-live check-live-asan check-live-tsan check-live-tsan-long bench-live \
	check-reach sbx check-sbx check-sbx-hook check-sbx-asan check-sbx-tsan
