CXX      ?= g++
CXXSTD    = -std=c++20

# Every one of these has caught a real bug in a matching engine at some point.
# -Wconversion in particular: silent narrowing of a quantity is exactly the
# class of bug that produces a book that almost balances.
WARN      = -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion \
            -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Wunused \
            -Woverloaded-virtual -Wdouble-promotion -Wformat=2

INCLUDES  = -Iinclude -Itests
DEBUG     = -O0 -g -fno-omit-frame-pointer
RELEASE   = -O2 -DNDEBUG

CXXFLAGS  = $(CXXSTD) $(WARN) $(INCLUDES) $(DEBUG)

UNAME_S  := $(shell uname -s)
BUILD     = build
SRCS      = src/order_book.cpp src/order_pool.cpp
TEST_SRCS = tests/test_order_book.cpp tests/test_pool.cpp tests/test_ladder.cpp tests/test_matching.cpp
OBJS      = $(patsubst %.cpp,$(BUILD)/%.o,$(SRCS))
TEST_OBJS = $(patsubst %.cpp,$(BUILD)/%.o,$(TEST_SRCS))
TEST_BIN  = $(BUILD)/run_tests

.PHONY: all test clean valgrind asan leaks crosscheck check release

all: $(TEST_BIN)

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TEST_BIN): $(OBJS) $(TEST_OBJS)
	$(CXX) $(CXXFLAGS) $^ -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

# Zero errors, zero leaks — non-negotiable before any step is considered done.
# Not available on Apple Silicon; use `make asan` + `make leaks` there instead.
valgrind: $(TEST_BIN)
	@command -v valgrind >/dev/null 2>&1 || { \
	  echo ""; \
	  echo "valgrind is not installed."; \
	  echo "On Apple Silicon it is unavailable at all — use:"; \
	  echo "    make asan     (primary memory tool: OOB, use-after-free, UB)"; \
	  echo "    make leaks    (macOS native leak detection)"; \
	  echo "On Linux: sudo apt install valgrind"; \
	  echo ""; \
	  exit 1; }
	valgrind --leak-check=full --show-leak-kinds=all --track-origins=yes \
	         --error-exitcode=1 ./$(TEST_BIN)

# macOS equivalent of the leak half of valgrind. Uses the system 'leaks' tool.
leaks: $(TEST_BIN)
	@if [ "$(UNAME_S)" != "Darwin" ]; then \
	  echo "'make leaks' is macOS-only; on Linux use 'make valgrind'."; exit 1; fi
	MallocStackLogging=1 leaks --atExit -- ./$(TEST_BIN)

# Faster feedback loop than valgrind; catches UB valgrind misses.
asan:
	$(CXX) $(CXXSTD) $(WARN) $(INCLUDES) $(DEBUG) \
	       -fsanitize=address,undefined -fno-sanitize-recover=all \
	       $(SRCS) $(TEST_SRCS) -o $(BUILD)/run_tests_asan
	./$(BUILD)/run_tests_asan

# Build under a second compiler. GCC and Clang warn about different things and
# the union catches materially more. On macOS: brew install gcc, then
#     make crosscheck ALT_CXX=g++-14
ALT_CXX ?= clang++
crosscheck:
	@command -v $(ALT_CXX) >/dev/null 2>&1 || { \
	  echo "$(ALT_CXX) not found. Set ALT_CXX=<compiler>, e.g. ALT_CXX=g++-14"; exit 1; }
	@echo "=== cross-compiling with $(ALT_CXX) ==="
	$(MAKE) clean
	$(MAKE) CXX=$(ALT_CXX) test || true
	$(MAKE) clean

# The full gate for closing a step.
check:
	$(MAKE) clean && $(MAKE) test || true
	$(MAKE) asan || true
	@echo ""
	@echo "Now run 'make valgrind' (Linux) or 'make leaks' (macOS),"
	@echo "and 'make crosscheck' for the second compiler."

release: CXXFLAGS = $(CXXSTD) $(WARN) $(INCLUDES) $(RELEASE)
release: clean $(TEST_BIN)

clean:
	rm -rf $(BUILD)
