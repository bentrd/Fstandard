CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O3 -std=c11 -Wall -Wextra -Wpedantic -Werror
ZSTD_CFLAGS := $(shell $(PKG_CONFIG) --cflags libzstd)
ZSTD_LIBS := $(shell $(PKG_CONFIG) --libs libzstd)

.PHONY: all clean
all: framez

framez: framez.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ZSTD_CFLAGS) $(LDFLAGS) -o $@ $< $(ZSTD_LIBS) $(LDLIBS)

clean:
	$(RM) framez
