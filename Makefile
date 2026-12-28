# The library, its tool, the tests and the installation. The benchmark has a Makefile of its own in bench/.
CC ?= cc
CFLAGS ?= -O3 -g
OUT ?= build
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
VERSION := $(shell cat VERSION)

IS_CLANG := $(findstring clang,$(shell $(CC) --version 2>/dev/null | head -n 1))
STRICT = -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes -Wmissing-prototypes \
         -Wmissing-variable-declarations -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
ifneq ($(IS_CLANG),)
STRICT += -Wcomma
endif
FLAGS = $(STRICT) $(CFLAGS) $(WERROR) -Iinclude -Isrc -fvisibility=hidden -pthread -MMD -MP

SOURCES = $(wildcard src/*.c)
OBJECTS = $(SOURCES:src/%.c=$(OUT)/src/%.o)
TESTS = $(patsubst tests/%.c,$(OUT)/tests/%,$(wildcard tests/test_*.c))
SANITIZERS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

all: $(OUT)/libtitellus.a $(OUT)/titellus.pc

$(OUT)/libtitellus.a: $(OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

$(OUT)/src/%.o: src/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -fPIC -c $< -o $@

$(OUT)/tests/%: tests/%.c $(OUT)/libtitellus.a Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) $< $(OUT)/libtitellus.a -o $@

PC_LIBDIR = $(patsubst $(PREFIX)/%,$${prefix}/%,$(LIBDIR))
PC_INCLUDEDIR = $(patsubst $(PREFIX)/%,$${prefix}/%,$(INCLUDEDIR))
$(OUT)/titellus.pc: titellus.pc.in VERSION FORCE
	@mkdir -p $(@D)
	@sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@LIBDIR@|$(PC_LIBDIR)|g' -e 's|@INCLUDEDIR@|$(PC_INCLUDEDIR)|g' \
	    -e 's|@VERSION@|$(VERSION)|g' $< > $@

# Runs every test program; each says what failed and ends with a status that is not zero.
test: $(TESTS)
	@for t in $(TESTS); do $$t || exit 1; done

check:
	$(MAKE) --no-print-directory OUT=$(OUT)/strict WERROR=-Werror test
	$(MAKE) --no-print-directory OUT=$(OUT)/sanitized WERROR=-Werror CFLAGS='-O1 -g $(SANITIZERS)' test

format:
	clang-format -i $(wildcard include/*.h src/*.[ch] tests/*.[ch] tools/*.[ch])

install: all
	install -d $(DESTDIR)$(INCLUDEDIR) $(DESTDIR)$(LIBDIR) $(DESTDIR)$(PKGCONFIGDIR)
	install -m 644 include/titellus.h $(DESTDIR)$(INCLUDEDIR)/
	install -m 644 $(OUT)/libtitellus.a $(DESTDIR)$(LIBDIR)/
	install -m 644 $(OUT)/titellus.pc $(DESTDIR)$(PKGCONFIGDIR)/

clean:
	rm -rf $(OUT)

-include $(OBJECTS:.o=.d) $(TESTS:=.d)

.PHONY: all test check format install clean FORCE
