# The library, its tests and the installation.
CC ?= cc
CFLAGS ?= -O3 -g
OUT ?= build
PREFIX ?= $(HOME)/.local
BINDIR ?= $(PREFIX)/bin
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
VERSION := $(shell cat VERSION)

# macOS hides the number of processors from programs that ask for POSIX alone.
STRICT = -std=c11 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
         -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 \
         -Wimplicit-fallthrough
# Compilers that join a product and a sum round once and not twice, and the files would depend on that.
FLAGS = $(STRICT) $(CFLAGS) $(WERROR) -ffp-contract=off -Iinclude -Isrc -fvisibility=hidden -pthread -MMD -MP
SANITIZERS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
OBJECTS = $(patsubst src/%.c,$(OUT)/src/%.o,$(wildcard src/*.c))
LIBRARY = $(OUT)/libpagella.a

all: $(LIBRARY)

$(LIBRARY): $(OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

$(OUT)/src/%.o: src/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -fPIC -c $< -o $@

# The same library for programs that find it when they start. Other names than the public ones stay inside, and the file
# is named after the first two numbers of the version, which say when programs have to be built again.
SHARED = libpagella.so.$(VERSION)
SONAME = libpagella.so.$(word 1,$(subst ., ,$(VERSION))).$(word 2,$(subst ., ,$(VERSION)))
shared: $(OUT)/$(SHARED)
$(OUT)/$(SHARED): $(patsubst src/%.c,$(OUT)/shared/%.o,$(wildcard src/*.c))
	$(CC) $(CFLAGS) -shared -pthread -Wl,-soname,$(SONAME) -Wl,-z,defs $(LDFLAGS) $^ -lm -o $@
$(OUT)/shared/%.o: src/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -include src/shared.h -fPIC -c $< -o $@

# The command line tool, which the library does not need.
tool: $(OUT)/pagella
$(OUT)/pagella: $(wildcard tools/*.[ch]) $(LIBRARY) Makefile
	$(CC) $(filter-out -MMD -MP,$(FLAGS)) $(filter %.c,$^) $(LIBRARY) -lm -o $@

# These compare with libpng, which the library does not need.
$(OUT)/tests/%: tests/%.c $(LIBRARY) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) $< $(LIBRARY) -o $@ -lpng -lz -lm

# These are with a library that reads small files and blank ones on several threads, too.
$(OUT)/tests/odd: tests/odd.c $(wildcard tests/*.h src/*.c src/*.h) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -DPAG_SMALL_ZONES tests/odd.c $(wildcard src/*.c) -o $@ -lpng -lz -lm
$(OUT)/tests/small_zones: tests/zones.c $(wildcard src/*.c src/*.h) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -DPAG_SMALL_ZONES tests/zones.c $(wildcard src/*.c) -o $@ -lpng -lz -lm
$(OUT)/tests/no_memory: tests/no_memory.c $(LIBRARY) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) $< $(LIBRARY) -o $@ -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc -lm

$(OUT)/tests/limits: tests/limits.c $(LIBRARY) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) $< $(LIBRARY) -o $@ -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free -lm

$(OUT)/tests/pieces: tests/pieces.c $(LIBRARY) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) $< $(LIBRARY) -o $@ -Wl,--wrap=pthread_create -lpng -lz -lm

try: $(OUT)/tests/try $(OUT)/tests/time_read

# RUNNER starts programs for another processor, such as qemu-aarch64 for CC=aarch64-linux-gnu-gcc.
RUNNER ?=
# Each test takes the number of its first case and how many follow. Another FIRST gives other cases.
FIRST ?= 0
RANDOM_COUNT ?= 2500
DAMAGE_COUNT ?= 2000
KINDS_COUNT ?= 5000
EXTRAS_COUNT ?= 1000
DEEP_COUNT ?= 1000
ROWS_COUNT ?= 60
# Each sample that may differ at the very end takes a long picture of its own. With 8, only each eighth one does.
ROWS_STEP ?= 1
MOVING_COUNT ?= 300
LEFTOVERS_COUNT ?= 600
ZONES_COUNT ?= 24
ODD_COUNT ?= 500
# Each request for memory that fails takes a run of its own. With 4, only each fourth one fails.
NO_MEMORY_STEP ?= 1
# Of eight ways to write a long picture, 3 takes three that have each layout, number of threads and setting.
LIMITS_STEP ?= 1
# The linker of macOS cannot put itself between a program and malloc, or what starts threads.
TESTS = kinds random damage calls rules numbers extras deep rows moving leftovers traps odd zones small_zones \
    $(if $(filter Darwin,$(shell uname)),,no_memory limits pieces)
test-programs: $(TESTS:%=$(OUT)/tests/%)
test: $(TESTS:%=$(OUT)/%.txt)
$(OUT)/kinds.txt: RUN = $(FIRST) $(KINDS_COUNT)
$(OUT)/random.txt: RUN = $(FIRST) $(RANDOM_COUNT)
$(OUT)/damage.txt: RUN = $(FIRST) $(DAMAGE_COUNT)
$(OUT)/extras.txt: RUN = $(FIRST) $(EXTRAS_COUNT)
$(OUT)/deep.txt: RUN = $(FIRST) $(DEEP_COUNT)
$(OUT)/rows.txt: RUN = $(FIRST) $(ROWS_COUNT) $(ROWS_STEP)
$(OUT)/moving.txt: RUN = $(FIRST) $(MOVING_COUNT)
$(OUT)/leftovers.txt: RUN = $(FIRST) $(LEFTOVERS_COUNT)
$(OUT)/odd.txt: RUN = $(FIRST) $(ODD_COUNT)
$(OUT)/zones.txt $(OUT)/small_zones.txt: RUN = $(FIRST) $(ZONES_COUNT)
$(OUT)/no_memory.txt: RUN = $(NO_MEMORY_STEP)
$(OUT)/limits.txt: RUN = $(LIMITS_STEP)
$(OUT)/%.txt: $(OUT)/tests/% always
	@$(RUNNER) $< $(RUN) > $@.part || { cat $@.part; exit 1; }
	@mv $@.part $@
	@tail -n 1 $@

# gcc 13 on ARM leaves places taken where the sanitizer keeps the variables of functions that have returned. Once all are
# taken it looks at every one of them in every call, and tests seem to hang. Elsewhere this check stays.
RETURNED = $(if $(filter aarch64,$(shell uname -m)),$(if $(shell $(CC) --version | grep "Free Software"),\
    detect_stack_use_after_return=0))

# All builds have to pass, and to write the same files. Use it with -j.
check: check-strict check-sanitized check-plain check-threads check-header
	cmp $(OUT)/strict/random.txt $(OUT)/sanitized/random.txt
	cmp $(OUT)/strict/random.txt $(OUT)/plain/random.txt
	cmp $(OUT)/strict/deep.txt $(OUT)/sanitized/deep.txt
	cmp $(OUT)/strict/deep.txt $(OUT)/plain/deep.txt
	cmp $(OUT)/strict/moving.txt $(OUT)/sanitized/moving.txt
	cmp $(OUT)/strict/moving.txt $(OUT)/plain/moving.txt
	cmp $(OUT)/strict/rows.txt $(OUT)/sanitized/rows.txt
	cmp $(OUT)/strict/rows.txt $(OUT)/plain/rows.txt
	@echo "all checks passed"
check-strict:
	$(MAKE) --no-print-directory OUT=$(OUT)/strict WERROR=-Werror test
check-sanitized:
	ASAN_OPTIONS='$(ASAN_OPTIONS):$(strip $(RETURNED))' \
	    $(MAKE) --no-print-directory OUT=$(OUT)/sanitized WERROR=-Werror CFLAGS='-O1 -g $(SANITIZERS)' test
check-plain:
	$(MAKE) --no-print-directory OUT=$(OUT)/plain WERROR=-Werror CFLAGS='-O2 -DPAG_PLAIN' test
check-threads:
	$(MAKE) --no-print-directory OUT=$(OUT)/thread WERROR=-Werror CFLAGS='-O1 -g -fsanitize=thread' \
	    RANDOM_COUNT=300 DEEP_COUNT=200 ROWS_COUNT=12 MOVING_COUNT=40 ZONES_COUNT=8 \
	    $(OUT)/thread/random.txt $(OUT)/thread/deep.txt $(OUT)/thread/zones.txt \
	    $(OUT)/thread/small_zones.txt $(OUT)/thread/rows.txt $(OUT)/thread/moving.txt
check-header:
	$(CXX) -std=c++20 -Wall -Wextra -Wpedantic -Werror -fsyntax-only -x c++ include/pagella.h

# What every landing has to pass: all test programs in one build with both sanitizers, the longest ones with fewer cases
# than in `check`. check-build compiles them without running any.
LANDING = --no-print-directory OUT=$(OUT)/landing WERROR=-Werror CFLAGS='-O1 -g $(SANITIZERS)'
check-build:
	$(MAKE) $(LANDING) test-programs
check-landing: check-header check-build
	ASAN_OPTIONS='$(ASAN_OPTIONS):$(strip $(RETURNED))' $(MAKE) $(LANDING) \
	    KINDS_COUNT=500 RANDOM_COUNT=100 DAMAGE_COUNT=150 EXTRAS_COUNT=500 DEEP_COUNT=200 ROWS_COUNT=4 ROWS_STEP=8 \
	    MOVING_COUNT=50 LEFTOVERS_COUNT=100 ODD_COUNT=60 ZONES_COUNT=4 NO_MEMORY_STEP=4 LIMITS_STEP=3 test
	@echo "the check of a landing passed"

# Makes small pictures smaller with the tool, and gives it some that it has to leave alone or refuse.
check-tool: tool
	ASAN_OPTIONS=allocator_may_return_null=1 python3 tests/check_tool.py $(OUT)/pagella

# Installs all into a folder of its own, and builds a program against each library there.
check-install:
	tests/check_install.sh $(OUT)/installed "$(MAKE)" "$(CC)"

# Lets clang's libFuzzer look for files that reach new code, for this many seconds.
FUZZ_SECONDS ?= 600
fuzz:
	@mkdir -p $(OUT)/fuzz/corpus
	$(MAKE) --no-print-directory $(OUT)/tests/kinds $(OUT)/tests/moving
	$(OUT)/tests/kinds 0 300 $(OUT)/fuzz/corpus
	$(OUT)/tests/moving 0 100 $(OUT)/fuzz/corpus
	clang -std=c11 -D_POSIX_C_SOURCE=200809L -O1 -g -Iinclude -Isrc -pthread -fsanitize=fuzzer $(SANITIZERS) \
	    -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION \
	    tests/fuzz_read.c $(wildcard src/*.c) -o $(OUT)/fuzz/fuzz_read
	$(OUT)/fuzz/fuzz_read -max_len=20000 -timeout=20 -max_total_time=$(FUZZ_SECONDS) \
	    -artifact_prefix=$(OUT)/fuzz/ $(OUT)/fuzz/corpus

# Needs the plug-ins that titellus's benchmark builds.
TITELLUS ?= ../titellus
race: $(OUT)/tests/race
$(OUT)/tests/race: tests/race.c $(LIBRARY) Makefile
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -D_GNU_SOURCE -I$(TITELLUS)/bench $< $(LIBRARY) -o $@ -lpng -lm

install: $(LIBRARY) $(OUT)/pagella.pc
	install -d $(DESTDIR)$(INCLUDEDIR) $(DESTDIR)$(LIBDIR) $(DESTDIR)$(PKGCONFIGDIR)
	install -m 644 include/pagella.h $(DESTDIR)$(INCLUDEDIR)/
	install -m 644 $(LIBRARY) $(DESTDIR)$(LIBDIR)/
	install -m 644 $(OUT)/pagella.pc $(DESTDIR)$(PKGCONFIGDIR)/

install-shared: shared
	install -d $(DESTDIR)$(LIBDIR)
	install -m 755 $(OUT)/$(SHARED) $(DESTDIR)$(LIBDIR)/
	ln -sf $(SHARED) $(DESTDIR)$(LIBDIR)/$(SONAME)
	ln -sf $(SONAME) $(DESTDIR)$(LIBDIR)/libpagella.so

install-tool: tool
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(OUT)/pagella $(DESTDIR)$(BINDIR)/

$(OUT)/pagella.pc: pagella.pc.in VERSION Makefile always
	@mkdir -p $(@D)
	sed -e 's|@PREFIX@|$(PREFIX)|' -e 's|@LIBDIR@|$(LIBDIR)|' -e 's|@INCLUDEDIR@|$(INCLUDEDIR)|' \
	    -e 's|@VERSION@|$(VERSION)|' $< > $@

format:
	clang-format -i $(wildcard include/*.h src/*.[ch] tests/*.[ch] tools/*.[ch])

clean:
	rm -rf $(OUT)

-include $(OBJECTS:.o=.d) $(wildcard $(OUT)/shared/*.d) $(wildcard $(OUT)/tests/*.d)
.SECONDARY:

.PHONY: all shared tool check-tool check-install install-shared install-tool try test test-programs check \
    check-strict check-sanitized check-plain check-threads check-header check-build check-landing \
    fuzz race install format clean always
