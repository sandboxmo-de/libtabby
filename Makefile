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

SRCS = src/version.c src/ax.c src/ax-coefs.c
OBJS = $(SRCS:.c=.o)

all: libtabby.a

libtabby.a: $(OBJS)
	rm -f $@
	$(AR) rcs $@ $(OBJS)

%.o: %.c include/tabby/config.h include/tabby/version.h include/tabby/ax.h $(TABBY_CONFIG)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -c -o $@ $<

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

check: check-ax-table check-ax-probe

clean:
	rm -f $(OBJS) libtabby.a
	rm -rf $(TESTDIR)

.PHONY: all clean check check-ax-table check-ax-probe
