# SPDX-License-Identifier: Zlib
# Sandbox Mode
#
# Part of libtabby, under the zlib licence. The full text is in LICENSE.

CC ?= cc
AR ?= ar
CFLAGS ?= -O2

# A project header that sets the build masks (see include/tabby/config.h).
TABBY_CONFIG ?=

TABBY_CFLAGS = -std=c99 -Wall -Wextra -pedantic -ffp-contract=off -Iinclude
ifneq ($(TABBY_CONFIG),)
TABBY_CFLAGS += -DTABBY_USER_CONFIG='"$(abspath $(TABBY_CONFIG))"'
endif

SRCS = src/version.c
OBJS = $(SRCS:.c=.o)

all: libtabby.a

libtabby.a: $(OBJS)
	rm -f $@
	$(AR) rcs $@ $(OBJS)

%.o: %.c include/tabby/config.h include/tabby/version.h $(TABBY_CONFIG)
	$(CC) $(TABBY_CFLAGS) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) libtabby.a

.PHONY: all clean
