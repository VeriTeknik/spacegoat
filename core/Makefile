# SPDX-License-Identifier: AGPL-3.0-or-later
# Host build of the portable core and its tests: `make test` (plain) and `make test-san` (address and UB sanitizers).
CC ?= cc
CFLAGS ?= -O2
WARN = -std=c99 -Wall -Wextra -Werror -pedantic -Wshadow -Wconversion -Wstrict-prototypes
INC = -Iinclude -Ithird_party/monocypher
SRC = $(wildcard src/*.c)
# Third-party code is compiled with its own warnings: it is vendored unmodified.
VENDOR = third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c
TESTS = $(wildcard tests/*.c)
BUILD = build
VECTORS = ../spec/vectors/device-signing.json

.PHONY: test test-san clean
test: $(BUILD)/tests
	$(BUILD)/tests
test-san: $(BUILD)/tests-san
	$(BUILD)/tests-san

$(BUILD)/vendor.o: $(VENDOR)
	@mkdir -p $(BUILD)
	$(CC) -std=c99 $(CFLAGS) $(INC) -c third_party/monocypher/monocypher.c -o $(BUILD)/mono.o
	$(CC) -std=c99 $(CFLAGS) $(INC) -c third_party/monocypher/monocypher-ed25519.c -o $(BUILD)/mono-ed.o
	$(LD) -r $(BUILD)/mono.o $(BUILD)/mono-ed.o -o $@

$(BUILD)/vectors.h: $(VECTORS) tests/gen_vectors.py
	@mkdir -p $(BUILD)
	python3 tests/gen_vectors.py $(VECTORS) $@

$(BUILD)/tests: $(SRC) $(TESTS) $(BUILD)/vendor.o $(BUILD)/vectors.h $(wildcard include/sg/*.h) $(wildcard tests/*.h)
	$(CC) $(WARN) $(CFLAGS) $(INC) -Itests -I$(BUILD) $(SRC) $(TESTS) $(BUILD)/vendor.o -o $@
$(BUILD)/tests-san: $(SRC) $(TESTS) $(BUILD)/vendor.o $(BUILD)/vectors.h $(wildcard include/sg/*.h) $(wildcard tests/*.h)
	$(CC) $(WARN) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined $(INC) -Itests -I$(BUILD) $(SRC) $(TESTS) $(BUILD)/vendor.o -o $@

clean:
	rm -rf $(BUILD)
