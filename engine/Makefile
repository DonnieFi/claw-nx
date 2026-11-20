CC ?= cc
CFLAGS ?= -std=c99 -Wall -Wextra -Werror -pedantic -O2
CPPFLAGS = -Iinclude
LDFLAGS ?=
LDLIBS =

BUILD_DIR = build
TEST_BIN = $(BUILD_DIR)/test_clawx_engine

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_BIN): src/clawx_engine.c tests/test_clawx_engine.c include/clawx_engine.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) src/clawx_engine.c tests/test_clawx_engine.c -o $(TEST_BIN) $(LDFLAGS) $(LDLIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
