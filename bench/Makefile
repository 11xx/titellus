CC = gcc
CXX = g++
CLANG = clang
TITELLUS_SRC ?= $(abspath ..)
ROTULUS ?= $(HOME)/code/rotulus
CACHE_HOME := $(or $(XDG_CACHE_HOME),$(HOME)/.cache)
CACHE := $(CACHE_HOME)/titellus
BIN := $(CACHE)/bin
BUILD := $(CACHE)/build
JOBS ?= 4

# Make splits names at spaces, so no path may hold one.
$(foreach name,CURDIR CACHE_HOME BIN BUILD ROTULUS TITELLUS_SRC,$(if $(word 2,$($(name))),\
    $(error $(name) is "$($(name))", and the build cannot use a path with a space)))

WARNINGS = -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes -Wmissing-prototypes \
    -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
# GCC knows this one from version 14 on.
WARNINGS += $(shell $(CC) -Werror -Wmissing-variable-declarations -E -x c /dev/null >/dev/null 2>&1 && \
                    echo -Wmissing-variable-declarations)
CFLAGS_OWN = -std=c11 -D_GNU_SOURCE -O2 -g $(WARNINGS)
JXL_FLAGS := $(shell pkg-config --cflags --libs libjxl libjxl_threads)

.PHONY: all graph fetch rivals bench readers check-readers check-bench titellus-version FORCE
all: rivals bench readers

fetch:
	./fetch.sh

readers: $(BIN)/read_libjxl $(BIN)/read_jxl_oxide $(BIN)/read_jxl_rs
	printf '%s\n' $^ > $(BIN)/READY

$(BIN) $(BUILD):
	mkdir -p $@

$(BIN)/read_libjxl: readers/read_libjxl.c raw.c raw.h boxes.c boxes.h | $(BIN)
	$(CC) $(CFLAGS_OWN) readers/read_libjxl.c raw.c boxes.c -o $@ $(JXL_FLAGS)

READERS_RUST := $(wildcard readers/*/src/*.rs readers/*/build.rs readers/*/Cargo.toml) boxes.c boxes.h readers/Cargo.toml readers/Cargo.lock

$(BUILD)/readers.stamp: $(READERS_RUST) | $(BUILD) $(BIN)
	cd readers && CARGO_TARGET_DIR=$(BUILD)/readers nice cargo build --release --locked -j$(JOBS)
	touch $@

$(BIN)/read_jxl_oxide $(BIN)/read_jxl_rs: $(BUILD)/readers.stamp
	install -m755 $(BUILD)/readers/release/$(@F) $@

$(BUILD)/make_files: readers/make_files.c | $(BUILD)
	$(CC) $(CFLAGS_OWN) $< -o $@ $(JXL_FLAGS)

check-readers: $(BUILD)/make_files readers
	python3 readers/check.py $< $(BIN)/read_libjxl $(BIN)/read_jxl_oxide $(BIN)/read_jxl_rs

# Every rival becomes a shared library of its own that shows nothing but the names starting with bench_, so the copies
# of zlib, zstd or a JPEG XL encoder inside do not meet each other or those of the system.
RIVALS := $(CACHE)/rivals
LIB := $(BUILD)/libraries
RIVALS_C = jxl webp png qoi qoir phf tcom l1c rotulus pngenc charls
RIVALS_CXX = fpnge fpng zpng palic nbli nbli_dense fjxl qb3 openjph
# titellus takes part when its sources are there.
HAS_TITELLUS := $(and $(wildcard $(TITELLUS_SRC)/include/titellus.h),$(wildcard $(TITELLUS_SRC)/src/write.c))
ifneq ($(HAS_TITELLUS),)
RIVALS_C += titellus
endif
RIVAL_LIBS = $(RIVALS_C:%=$(LIB)/libbench_%.so) $(RIVALS_CXX:%=$(LIB)/libbench_%.so) $(LIB)/libbench_rust.so
version_of = $(shell awk '$$1 == "$1" { print $$2 }' rivals.txt)
source_of = $(RIVALS)/$1-$(call version_of,$1)
$(foreach name,$(shell awk '/^[a-z]/ { print $$1 }' rivals.txt),$(eval $(name)_DIR := $(call source_of,$(name))))
ROTULUS_COMMIT = a4997c6
ROTULUS_DIR := $(RIVALS)/rotulus-$(ROTULUS_COMMIT)

SHARED = -fPIC -shared -pthread -Wl,-z,now -Wl,--version-script=rivals/exports.map -Wl,-Bsymbolic
OPT = -O3 -g1 -DNDEBUG
OWN = -std=c11 -D_GNU_SOURCE -Wall -Wextra

# Two states of a changed tree have the same commit, so the version also carries a hash of the sources. An export without
# a repository of its own may lie inside another one, whose commit says nothing about it.
titellus_COMMIT = $(if $(wildcard $(TITELLUS_SRC)/.git),$(shell git -C '$(TITELLUS_SRC)' describe --always --dirty),$(shell \
    cat '$(TITELLUS_SRC)/VERSION'))
titellus_HASH = $(shell cd '$(TITELLUS_SRC)' && sha256sum src/*.[ch] include/*.h | sha256sum | cut -c1-12)
titellus_VERSION := $(if $(HAS_TITELLUS),$(titellus_COMMIT)+$(titellus_HASH),none)

# The compiler and the options its authors advise, for each rival. The sources of others are built without warnings.
titellus_FLAGS = -I$(TITELLUS_SRC)/include -I$(TITELLUS_SRC)/src -DTITELLUS_BENCH_VERSION='"$(titellus_VERSION)"'
titellus_SOURCES = $(wildcard $(TITELLUS_SRC)/src/*.c)
titellus_LIBS = -lm
jxl_FLAGS = $(shell pkg-config --cflags libjxl libjxl_threads)
jxl_LIBS = $(shell pkg-config --libs libjxl libjxl_threads)
webp_LIBS = -lwebp
png_FLAGS = -I$(BUILD)/libpng -I$(libpng_DIR) -I$(libspng_DIR)/spng -I$(BUILD)/zlib-ng -DPNG_INTEL_SSE_OPT=1 -DSPNG_STATIC
png_SOURCES = $(filter-out %/example.c %/pngtest.c,$(wildcard $(libpng_DIR)/*.c)) $(wildcard $(libpng_DIR)/intel/*.c) \
    $(libspng_DIR)/spng/spng.c
png_LIBS = $(BUILD)/zlib-ng/libz.a -lm
fpnge_FLAGS = -I$(fpnge_DIR) -march=haswell
fpnge_CC = $(CLANG)++
fpnge_SOURCES = $(fpnge_DIR)/fpnge.cc
qoi_FLAGS = -I$(qoi_DIR)
qoir_FLAGS = -I$(qoir_DIR)/src -march=x86-64-v3
phf_FLAGS = -I$(phf_DIR)/libphf/include -fopenmp
phf_SOURCES = $(phf_DIR)/libphf/src/phf.c $(phf_DIR)/libphf/src/huff.c
tcom_FLAGS = -I$(tinycodec_DIR) -fno-vectorize -fno-slp-vectorize -fno-builtin
tcom_CC = $(CLANG)
tcom_SOURCES = $(tinycodec_DIR)/tcom.c
l1c_CC = $(CLANG)
l1c_FLAGS = -mavx2 -mlzcnt -include stddef.h -isystem $(l1codec_DIR)/l1c
l1c_LIBS = -lm
rotulus_FLAGS = -I$(ROTULUS_DIR)/include -I$(ROTULUS_DIR)/src -fno-trapping-math -Dsysconf=bench_rotulus_cores \
    $(shell pkg-config --cflags libpng liblz4 libjxl)
rotulus_SOURCES = $(wildcard $(ROTULUS_DIR)/src/engine/*.c) $(ROTULUS_DIR)/src/image.c
rotulus_LIBS = $(shell pkg-config --libs libpng liblz4 libjxl) -lm
pngenc_FLAGS = -I$(pngenc_DIR)/source/pngenc -fopenmp -march=native -fpermissive
pngenc_SOURCES = $(filter-out %/main.c,$(wildcard $(pngenc_DIR)/source/pngenc/*.c))
charls_FLAGS = -I$(charls_DIR)/include -DCHARLS_STATIC
charls_LIBS = $(BUILD)/charls/libcharls.a -lstdc++
fpng_FLAGS = -I$(fpng_DIR)/src -msse4.1 -mpclmul -fno-strict-aliasing
fpng_SOURCES = $(fpng_DIR)/src/fpng.cpp
zpng_FLAGS = -I$(zpng_DIR) -march=native
zpng_SOURCES = $(zpng_DIR)/zpng.cpp
zpng_LIBS = -lzstd
palic_FLAGS = -I$(palic_DIR)/src -march=native -Wno-psabi
nbli_FLAGS = -I$(nbli_DIR)/src/fNBLI -march=haswell
nbli_dense_FLAGS = -I$(nbli_DIR)/src/NBLI
nbli_dense_SOURCES = $(nbli_DIR)/src/NBLI/NBLI.cpp
nbli_SOURCES = $(nbli_DIR)/src/fNBLI/fNBLI.cpp
fjxl_CC = $(CLANG)++
fjxl_FLAGS = -I$(libjxl_DIR) -DFJXL_STANDALONE=1
fjxl_SOURCES = $(libjxl_DIR)/lib/jxl/enc_fast_lossless.cc
qb3_FLAGS = -I$(qb3_DIR)/QB3lib -I$(BUILD)/qb3 -march=native
qb3_SOURCES = $(wildcard $(qb3_DIR)/QB3lib/*.cpp)
openjph_LIBS = -lopenjph

rivals: $(RIVAL_LIBS)

$(LIB):
	mkdir -p $@

$(RIVAL_LIBS): bench.h raw.h rivals/exports.map rivals.txt | fetch $(LIB)

$(RIVALS_C:%=$(LIB)/libbench_%.so): $(LIB)/libbench_%.so: rivals/%.c rivals/shm.h
	nice $(or $($*_CC),$(CC)) $(OPT) -std=gnu11 -D_GNU_SOURCE $(SHARED) $($*_FLAGS) -Wall -Wextra rivals/$*.c \
	    -w $($*_SOURCES) -o $@ $($*_LIBS)

$(RIVALS_CXX:%=$(LIB)/libbench_%.so): $(LIB)/libbench_%.so: rivals/%.cc
	nice $(or $($*_CC),$(CXX)) $(OPT) -std=c++20 -D_GNU_SOURCE $(SHARED) $($*_FLAGS) rivals/$*.cc \
	    -w $($*_SOURCES) -o $@ $($*_LIBS)

$(LIB)/libbench_titellus.so: $(BUILD)/titellus.version $(wildcard $(TITELLUS_SRC)/src/*.[ch] $(TITELLUS_SRC)/include/*.h)
$(LIB)/libbench_png.so: $(BUILD)/zlib-ng/libz.a $(BUILD)/libpng/pnglibconf.h
$(LIB)/libbench_charls.so: $(BUILD)/charls/libcharls.a
$(LIB)/libbench_qb3.so: $(BUILD)/qb3/libqb3_export.h
$(LIB)/libbench_rotulus.so: $(ROTULUS_DIR)/.complete

$(LIB)/libbench_rust.so: $(wildcard rivals/rust/src/*.rs) rivals/rust/Cargo.toml rivals/rust/Cargo.lock
	cd rivals/rust && CARGO_TARGET_DIR=$(BUILD)/rust nice cargo build --release --locked -j$(JOBS)
	install $(BUILD)/rust/release/libbench_rust.so $@

# Says which sources of titellus the bench was built with, and changes only when they do.
$(BUILD)/titellus.version: FORCE | $(BUILD)
	echo '$(TITELLUS_SRC) $(titellus_VERSION)' | cmp -s - $@ || echo '$(TITELLUS_SRC) $(titellus_VERSION)' > $@

titellus-version:
	@echo '$(titellus_VERSION)'

$(BUILD)/libpng/pnglibconf.h: | fetch
	mkdir -p $(@D)
	cp $(libpng_DIR)/scripts/pnglibconf.h.prebuilt $@

# The build of QB3 makes this header for libraries that hide their names.
$(BUILD)/qb3/libqb3_export.h:
	mkdir -p $(@D)
	echo '#define LIBQB3_EXPORT' > $@

$(BUILD)/zlib-ng/libz.a: | fetch
	cmake -S $(zlib-ng_DIR) -B $(@D) -G Ninja -DCMAKE_BUILD_TYPE=Release -DZLIB_COMPAT=ON -DBUILD_TESTING=OFF \
	    -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON > $(@D).log
	nice cmake --build $(@D) -j$(JOBS) >> $(@D).log

$(BUILD)/charls/libcharls.a: | fetch
	cmake -S $(charls_DIR) -B $(@D) -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
	    -DCHARLS_BUILD_TESTS=OFF -DCHARLS_BUILD_FUZZ_TEST=OFF -DCHARLS_BUILD_SAMPLES=OFF \
	    -DCMAKE_POSITION_INDEPENDENT_CODE=ON > $(@D).log
	nice cmake --build $(@D) -j$(JOBS) >> $(@D).log

$(ROTULUS_DIR)/.complete:
	mkdir -p $(ROTULUS_DIR)
	git -C $(ROTULUS) archive $(ROTULUS_COMMIT) | tar x -C $(ROTULUS_DIR)
	touch $@

BENCH_SOURCES = main.c table.c turns.c kept.c place.c raw.c rivals/library.c

bench: $(BIN)/bench

$(BIN)/bench: $(BENCH_SOURCES) $(wildcard *.h) $(BUILD)/titellus.version $(RIVAL_LIBS) | $(BIN)
	$(CC) $(CFLAGS_OWN) $(if $(HAS_TITELLUS),-DBENCH_TITELLUS) -fopenmp $(BENCH_SOURCES) -o $@ $(RIVAL_LIBS) \
	    -Wl,-z,now -Wl,-rpath,$(LIB) -ldl -lm

$(BUILD)/libodd.so: tests/odd_library.c | $(BUILD)
	$(CC) -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -fPIC -shared $< -o $@

$(BUILD)/cut_files: tests/cut_files.c table.c raw.c bench.h raw.h $(BUILD)/titellus.version $(RIVAL_LIBS)
	$(CC) $(CFLAGS_OWN) $(if $(HAS_TITELLUS),-DBENCH_TITELLUS) tests/cut_files.c table.c raw.c -o $@ $(RIVAL_LIBS) \
	    -Wl,-rpath,$(LIB)

# The table and the graph of the drawn pictures. The slow entries of ONLY='*' take an hour once and are kept. A rival
# that fails on a picture is left out there, and make names the error and goes on. titellus itself has to do them all,
# and results of an earlier run are never taken for those of this one.
ONLY ?= titellus,fast-lossless*,fpnge-*,libjxl-e1,libjxl-e4,libjxl-e7@8,webp-z0,webp-z3,webp-z6@1,qoi,qoir,tcom,zpng,qb3-*,mtpng-1,rotulus-*
RESULTS := $(CACHE)/results
graph: $(BIN)/bench $(BIN)/draw
	mkdir -p $(CACHE)/drawn $(RESULTS)
	$(BIN)/draw $(CACHE)/drawn
	rm -f $(RESULTS)/drawn.tsv $(RESULTS)/drawn.svg
	-$(BIN)/bench --only '$(ONLY)' -o $(RESULTS)/drawn.tsv $(CACHE)/drawn/*.raw
	python3 summary.py $(RESULTS)/drawn.tsv --codec titellus@8 --svg $(RESULTS)/drawn.svg

$(BUILD)/count_threads: tests/count_threads.c table.c bench.h $(BUILD)/titellus.version $(RIVAL_LIBS)
	$(CC) $(CFLAGS_OWN) $(if $(HAS_TITELLUS),-DBENCH_TITELLUS) -rdynamic tests/count_threads.c table.c -o $@ \
	    $(RIVAL_LIBS) -Wl,-rpath,$(LIB) -ldl -pthread

check-bench: $(BIN)/bench $(BUILD)/libodd.so $(BUILD)/cut_files $(BUILD)/count_threads
	python3 tests/check.py $^

# Drawn pictures for trying things out, from the drawings of rotulus.
$(BIN)/draw: draw.c $(ROTULUS_DIR)/.complete | $(BIN)
	$(CC) -std=c11 -O2 -w -I$(ROTULUS_DIR)/tests/bench -I$(ROTULUS_DIR)/tests/scenes $(filter-out -Dsysconf=%,$(rotulus_FLAGS)) \
	    draw.c $(ROTULUS_DIR)/tests/bench/pictures.c \
	    $(addprefix $(ROTULUS_DIR)/tests/scenes/,content.c content_map.c content_grid.c glyphs.c draw_prim.c) \
	    $(rotulus_SOURCES) -o $@ $(rotulus_LIBS) -pthread
