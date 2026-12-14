# SPDX-License-Identifier: MIT
CC      := clang
CFLAGS  := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -O2 -g
SANFLAGS := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
FUZZFLAGS := -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

LIB_SRC  := $(wildcard src/lib/*.c)
LIB_OBJ  := $(LIB_SRC:src/lib/%.c=build/obj/%.o)
ASAN_OBJ := $(LIB_SRC:src/lib/%.c=build/asan/obj/%.o)
FUZZ_OBJ := $(LIB_SRC:src/lib/%.c=build/fuzz/obj/%.o)

UNIT_SRC := $(wildcard tests/unit/test_*.c)
UNIT_BIN := $(UNIT_SRC:tests/unit/%.c=build/test/%)
FUZZ_SRC := $(wildcard tests/fuzz/fuzz_*.c)
FUZZ_BIN := $(FUZZ_SRC:tests/fuzz/%.c=build/fuzz/%)

.PHONY: all test-unit fuzz fuzz-run clean
.SECONDARY:

all: build/libpkos.a

build/obj/%.o: src/lib/%.c src/lib/*.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/libpkos.a: $(LIB_OBJ)
	@mkdir -p $(dir $@)
	rm -f $@ && ar rcs $@ $^

build/asan/obj/%.o: src/lib/%.c src/lib/*.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SANFLAGS) -c $< -o $@

build/asan/libpkos.a: $(ASAN_OBJ)
	@mkdir -p $(dir $@)
	rm -f $@ && ar rcs $@ $^

# Per-test link flags, e.g. symbol wrapping for fault injection.
LDFLAGS_test_graph := -Wl,--wrap=readdir
LDFLAGS_test_generation := -Wl,--wrap=write,--wrap=fsync,--wrap=renameat,--wrap=readdir,--wrap=read,--wrap=openat,--wrap=readlinkat,--wrap=fstatat

build/test/%: tests/unit/%.c tests/unit/check.h build/asan/libpkos.a
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SANFLAGS) $< build/asan/libpkos.a $(LDFLAGS_$*) -o $@

test-unit: $(UNIT_BIN)
	@fail=0; for t in $(UNIT_BIN); do echo "== $$t"; ./$$t || fail=1; done; \
	if [ $$fail -ne 0 ]; then echo "UNIT TESTS FAILED"; exit 1; fi; echo "UNIT TESTS PASSED"

build/fuzz/obj/%.o: src/lib/%.c src/lib/*.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(FUZZFLAGS) -c $< -o $@

build/fuzz/%: tests/fuzz/%.c $(FUZZ_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(FUZZFLAGS) $< $(FUZZ_OBJ) -o $@

fuzz: $(FUZZ_BIN)

# Runs every fuzzer for FUZZ_TIME seconds from the committed seeds plus the
# corpus accumulated under build/ (fuzz_<x> uses tests/fuzz/seeds/<x>).
FUZZ_TIME ?= 60
fuzz-run: $(FUZZ_BIN)
	@for f in $(FUZZ_BIN); do n=$${f##*/fuzz_}; mkdir -p build/fuzz/corpus-$$n; \
	  echo "== $$f ($(FUZZ_TIME)s)"; \
	  if ! $$f build/fuzz/corpus-$$n tests/fuzz/seeds/$$n -max_total_time=$(FUZZ_TIME) \
	    -artifact_prefix=build/fuzz/ > build/fuzz/$$n.log 2>&1; then \
	    tail -30 build/fuzz/$$n.log; echo "FUZZ FAILED: $$f"; exit 1; fi; \
	  grep -E '^Done' build/fuzz/$$n.log; done

clean:
	rm -rf build
