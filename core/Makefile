# SPDX-License-Identifier: AGPL-3.0-or-later
# Host build of the portable core and its tests: `make test` (plain) and `make test-san` (address and UB sanitizers).
CC ?= cc
CFLAGS ?= -O2
WARN = -std=c99 -Wall -Wextra -Werror -pedantic -Wshadow -Wconversion -Wstrict-prototypes
INC = -Iinclude -Ithird_party/monocypher
SRC = $(wildcard src/*.c)
# Third-party code is compiled with its own warnings: it is vendored unmodified.
TESTS = $(wildcard tests/*.c)
# The shapes and the face use libm.
LDLIBS = -lm
BUILD = build
VECTORS = ../spec/vectors/device-signing.json
CARD_VIEWS = ../spec/vectors/card-views.json
HUB_VIEWS = ../spec/vectors/hub-views.json
UPDATE = ../spec/vectors/update.json

.PHONY: test test-san clean
test: $(BUILD)/tests
	$(BUILD)/tests
test-san: $(BUILD)/tests-san
	$(BUILD)/tests-san

VENDOR_H = $(wildcard third_party/monocypher/*.h)
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined

$(BUILD)/%.o: third_party/monocypher/%.c $(VENDOR_H)
	@mkdir -p $(BUILD)
	$(CC) -std=c99 $(CFLAGS) $(INC) -c $< -o $@
$(BUILD)/san-%.o: third_party/monocypher/%.c $(VENDOR_H)
	@mkdir -p $(BUILD)
	$(CC) -std=c99 $(SAN) $(INC) -c $< -o $@

$(BUILD)/vectors.h: $(VECTORS) tests/gen_vectors.py
	@mkdir -p $(BUILD)
	python3 tests/gen_vectors.py $(VECTORS) $@
$(BUILD)/card_views.h: $(CARD_VIEWS) tests/gen_vectors.py
	@mkdir -p $(BUILD)
	python3 tests/gen_vectors.py $(CARD_VIEWS) $@
$(BUILD)/hub_views.h: $(HUB_VIEWS) tests/gen_vectors.py
	@mkdir -p $(BUILD)
	python3 tests/gen_vectors.py $(HUB_VIEWS) $@
$(BUILD)/update.h: $(UPDATE) tests/gen_vectors.py
	@mkdir -p $(BUILD)
	python3 tests/gen_vectors.py $(UPDATE) $@

DEPS = $(SRC) $(TESTS) $(BUILD)/vectors.h $(BUILD)/card_views.h $(BUILD)/hub_views.h $(BUILD)/update.h $(wildcard include/sg/*.h) $(wildcard src/*.h) $(wildcard tests/*.h)
$(BUILD)/tests: $(DEPS) $(BUILD)/monocypher.o $(BUILD)/monocypher-ed25519.o
	$(CC) $(WARN) $(CFLAGS) $(INC) -Itests -I$(BUILD) $(SRC) $(TESTS) $(BUILD)/monocypher.o $(BUILD)/monocypher-ed25519.o $(LDLIBS) -o $@
$(BUILD)/tests-san: $(DEPS) $(BUILD)/san-monocypher.o $(BUILD)/san-monocypher-ed25519.o
	$(CC) $(WARN) $(SAN) $(INC) -Itests -I$(BUILD) $(SRC) $(TESTS) $(BUILD)/san-monocypher.o $(BUILD)/san-monocypher-ed25519.o $(LDLIBS) -o $@

clean:
	rm -rf $(BUILD)
