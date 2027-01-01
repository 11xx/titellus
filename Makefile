# The library, its tool, the tests and the installation. How the benchmark is built stands in bench/Makefile.
CC ?= cc
CFLAGS ?= -O3 -g
OUT ?= build
PREFIX ?= $(HOME)/.local
BINDIR ?= $(PREFIX)/bin
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
VERSION := $(shell cat VERSION)

IS_CLANG := $(findstring clang,$(shell $(CC) --version 2>/dev/null | head -n 1))
STRICT = -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes -Wmissing-prototypes \
         -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
ifneq ($(IS_CLANG),)
STRICT += -Wcomma
endif
# GCC knows this one from version 14 on.
STRICT += $(shell $(CC) -Werror -Wmissing-variable-declarations -E -x c /dev/null >/dev/null 2>&1 && \
                  echo -Wmissing-variable-declarations)
# Compilers that join a product and a sum round once and not twice, and the files would depend on that.
SAME_SUMS = -ffp-contract=off
FLAGS = $(STRICT) $(CFLAGS) $(WERROR) $(SAME_SUMS) -Iinclude -Isrc -fvisibility=hidden -pthread -MMD -MP

SOURCES = $(wildcard src/*.c)
OBJECTS = $(SOURCES:src/%.c=$(OUT)/src/%.o)
CONVERT_OBJECTS = $(patsubst convert/%.c,$(OUT)/convert/%.o,$(wildcard convert/*.c))
JPEG_OBJECTS = $(patsubst jpeg/%.c,$(OUT)/jpeg/%.o,$(wildcard jpeg/*.c))
TESTS = $(patsubst tests/%.c,$(OUT)/tests/%,$(wildcard tests/test_*.c))
TEST_PARTS = $(patsubst tests/%.c,$(OUT)/tests/%.o,$(wildcard tests/make_*.c) tests/damage_case.c tests/draw_page.c tests/deep_page.c)
SANITIZERS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

all: $(OUT)/libtitellus.a $(OUT)/titellus.pc $(OUT)/libtitellus-convert.a $(OUT)/titellus-convert.pc \
     $(OUT)/libtitellus-jpeg.a $(OUT)/titellus-jpeg.pc

# The command line tool needs libpng, which the library does not.
tool: $(OUT)/titellus

$(OUT)/titellus: $(wildcard tools/*.[ch]) $(OUT)/libtitellus.a Makefile
	$(CC) $(filter-out -MMD -MP,$(FLAGS)) $(shell pkg-config --cflags libpng) $(filter %.c,$^) $(OUT)/libtitellus.a \
	    $(shell pkg-config --libs libpng) -lm -o $@

$(OUT)/libtitellus.a: $(OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

# What gives JPEG XL files to other programs, beside the library and not part of it.
$(OUT)/libtitellus-convert.a: $(CONVERT_OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

# What turns JPEG files into JPEG XL files and back, beside the library and not part of it.
$(OUT)/libtitellus-jpeg.a: $(JPEG_OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

$(OUT)/jpeg/%.o: jpeg/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -fPIC -c $< -o $@

$(OUT)/convert/%.o: convert/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -fPIC -c $< -o $@

$(OUT)/src/%.o: src/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -fPIC -c $< -o $@

$(OUT)/tests/%.o: tests/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -c $< -o $@

# What several tests use, so that each takes only the parts that it needs.
$(OUT)/tests/parts.a: $(TEST_PARTS)
	rm -f $@
	$(AR) rcs $@ $^

$(OUT)/tests/%: tests/%.c $(OUT)/tests/parts.a $(OUT)/libtitellus-convert.a $(OUT)/libtitellus-jpeg.a \
                $(OUT)/libtitellus.a Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) $< $(OUT)/tests/parts.a $(OUT)/libtitellus-convert.a $(OUT)/libtitellus-jpeg.a \
	    $(OUT)/libtitellus.a -lm -o $@

# This test makes requests for memory fail. Linkers on macOS cannot put it in between.
WRAPPED = malloc calloc realloc aligned_alloc
$(OUT)/tests/test_no_memory: private FLAGS += $(WRAPPED:%=-Wl,--wrap=%)
ifeq ($(shell uname),Darwin)
TESTS := $(filter-out %/test_no_memory,$(TESTS))
endif

PC_LIBDIR = $(patsubst $(PREFIX)/%,$${prefix}/%,$(LIBDIR))
PC_INCLUDEDIR = $(patsubst $(PREFIX)/%,$${prefix}/%,$(INCLUDEDIR))
$(OUT)/%.pc: %.pc.in VERSION FORCE
	@mkdir -p $(@D)
	@sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@LIBDIR@|$(PC_LIBDIR)|g' -e 's|@INCLUDEDIR@|$(PC_INCLUDEDIR)|g' \
	    -e 's|@VERSION@|$(VERSION)|g' $< > $@

# Runs every test program, side by side with -j; each says what failed and ends with a status that is not zero. What a
# variable with the name of a test says is given to it as arguments.
test: $(TESTS:=.run)
test-programs: $(TESTS)

%.run: % FORCE
	@$< $($(notdir $<))

check:
	$(MAKE) --no-print-directory OUT=$(OUT)/strict WERROR=-Werror test
	$(MAKE) --no-print-directory OUT=$(OUT)/sanitized WERROR=-Werror CFLAGS='-O1 -g $(SANITIZERS)' test
	$(MAKE) --no-print-directory OUT=$(OUT)/plain WERROR=-Werror CFLAGS='-O2 -DTIT_PLAIN' test
	$(MAKE) --no-print-directory OUT=$(OUT)/weak WERROR=-Werror CFLAGS='-O2 -DTIT_WEAK_HASHES' $(OUT)/weak/tests/test_write.run \
	    $(OUT)/weak/tests/test_grid.run

# What every landing has to pass: all test programs in one build with both sanitizers, the longest ones with fewer cases
# than in `check`. check-build compiles them without running any. The start of each test says what its arguments mean.
FEWER = test_calls=3 test_convert=17 test_damage='0 6' test_deep=9 test_drawing=2 test_folds=4 test_grid='1 10' \
    test_jpeg=3 test_learned=5 test_letters=2 test_limit=7 test_long=61 test_made='0 12 3 2 1 1' test_no_memory=1 \
    test_page='1 15 900 2' test_photo=23 test_plan=5 test_pool=3 test_read=2 test_recording='1 4 10 20' test_runs=7 \
    test_steps=7 test_stop='1 1 4 5' test_store=7 test_turns=11 test_write=13
LANDING = --no-print-directory OUT=$(OUT)/landing WERROR=-Werror CFLAGS='-O1 -g $(SANITIZERS)'
check-build:
	$(MAKE) $(LANDING) test-programs
check-landing: check-build
	$(MAKE) $(LANDING) $(FEWER) test
	@echo "the check of a landing passed"

# Reads broken files with the sanitizers on, 24 from each made file. Other numbers in DAMAGE_FIRST give other files.
DAMAGE_FIRST ?= 1000
DAMAGE_FILES ?= 4000
damage:
	$(MAKE) --no-print-directory OUT=$(OUT)/damage CFLAGS='-O2 -g $(SANITIZERS)' $(OUT)/damage/tests/test_damage
	$(OUT)/damage/tests/test_damage $(DAMAGE_FIRST) $(DAMAGE_FILES)

# Writes random pages with the sanitizers on, for this many seconds, and compares what is read back.
SEARCH_FIRST ?= 1
SEARCH_SECONDS ?= 60
search:
	$(MAKE) --no-print-directory OUT=$(OUT)/damage CFLAGS='-O2 -g $(SANITIZERS)' $(OUT)/damage/tests/search_write
	$(OUT)/damage/tests/search_write $(SEARCH_FIRST) $(SEARCH_SECONDS)

# Lets clang's libFuzzer look for broken files that reach new code, for this many seconds. FUZZER=fuzz_play tries the
# player, for which a few recordings should be put into the corpus first, and FUZZER=fuzz_jpeg the library for JPEG.
FUZZ_SECONDS ?= 600
FUZZER ?= fuzz_read
fuzz:
	@mkdir -p $(OUT)/fuzz/corpus-$(FUZZER)
	clang -std=c11 -O1 -g -Iinclude -Isrc -pthread -fsanitize=fuzzer $(SANITIZERS) tests/$(FUZZER).c \
	    $(wildcard tests/make_*.c) tests/damage_case.c $(SOURCES) $(wildcard jpeg/*.c) -o $(OUT)/fuzz/$(FUZZER)
	$(OUT)/fuzz/$(FUZZER) -max_len=40000 -timeout=20 -max_total_time=$(FUZZ_SECONDS) \
	    -artifact_prefix=$(OUT)/fuzz/ $(OUT)/fuzz/corpus-$(FUZZER)

# Lets the readers that "make -C bench readers" builds compare 830 random pages. Another PAGES_FIRST gives other pages.
PAGES_FIRST ?= 1
READERS ?= $(or $(XDG_CACHE_HOME),$(HOME)/.cache)/titellus/bin/READY
check-readers: $(OUT)/tests/page_files
	tests/check_readers.sh $< $(READERS) $(PAGES_FIRST)

# Converts small pictures with the tool, and gives it some that it has to refuse.
check-tool: tool
	python3 tests/check_tool.py $(OUT)/titellus

# Fetches and builds the rivals once, then measures all on drawn pictures and prints the numbers of the graph.
bench:
	$(MAKE) -C bench graph

format:
	clang-format -i $(wildcard include/*.h src/*.[ch] convert/*.[ch] jpeg/*.[ch] tests/*.[ch] tools/*.[ch])

install: all
	install -d $(DESTDIR)$(INCLUDEDIR) $(DESTDIR)$(LIBDIR) $(DESTDIR)$(PKGCONFIGDIR)
	install -m 644 include/titellus.h include/titellus-recording.h include/titellus-convert.h include/titellus-jpeg.h \
		$(DESTDIR)$(INCLUDEDIR)/
	install -m 644 $(OUT)/libtitellus.a $(OUT)/libtitellus-convert.a $(OUT)/libtitellus-jpeg.a $(DESTDIR)$(LIBDIR)/
	install -m 644 $(OUT)/titellus.pc $(OUT)/titellus-convert.pc $(OUT)/titellus-jpeg.pc $(DESTDIR)$(PKGCONFIGDIR)/

install-tool: tool
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(OUT)/titellus $(DESTDIR)$(BINDIR)/

clean:
	rm -rf $(OUT)

-include $(OBJECTS:.o=.d) $(CONVERT_OBJECTS:.o=.d) $(JPEG_OBJECTS:.o=.d) $(TEST_PARTS:.o=.d) $(TESTS:=.d)

# Kept, although only named by patterns.
.SECONDARY: $(TEST_PARTS) $(TESTS)

.PHONY: all tool test test-programs check check-build check-landing \
    check-readers check-tool bench damage search fuzz format install install-tool clean FORCE
