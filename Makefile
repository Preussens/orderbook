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

# -MMD writes a .d file next to each .o listing every header it included; -MP
# adds a dummy rule per header so deleting one does not break the build. Without
# these, editing a header rebuilds nothing and `make test` tests stale objects.
DEPFLAGS  = -MMD -MP

UNAME_S  := $(shell uname -s)
BUILD     = build
SRCS      = src/order_book.cpp src/order_pool.cpp
TEST_SRCS = tests/test_order_book.cpp tests/test_pool.cpp tests/test_ladder.cpp tests/test_matching.cpp \
            tests/test_adversarial.cpp tests/test_order_types.cpp tests/test_fuzz.cpp tests/fuzz.cpp
OBJS      = $(patsubst %.cpp,$(BUILD)/%.o,$(SRCS))
TEST_OBJS = $(patsubst %.cpp,$(BUILD)/%.o,$(TEST_SRCS))
TEST_BIN  = $(BUILD)/run_tests

.PHONY: all test clean valgrind asan leaks crosscheck check release fuzz fuzz-asan

all: $(TEST_BIN)

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

-include $(OBJS:.o=.d) $(TEST_OBJS:.o=.d)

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
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(INCLUDES) $(DEBUG) \
	       -fsanitize=address,undefined -fno-sanitize-recover=all \
	       $(SRCS) $(TEST_SRCS) -o $(BUILD)/run_tests_asan
	./$(BUILD)/run_tests_asan

# Build under a second compiler. GCC and Clang warn about different things and
# the union catches materially more. On macOS: brew install gcc, then
#     make crosscheck ALT_CXX=g++-16
# Builds into its own directory, so its objects never mix with the default
# compiler's (libc++ and libstdc++ objects must not be linked together), and a
# failure fails the target instead of being swallowed.
ALT_CXX ?= clang++
crosscheck:
	@command -v $(ALT_CXX) >/dev/null 2>&1 || { \
	  echo "$(ALT_CXX) not found. Set ALT_CXX=<compiler>, e.g. ALT_CXX=g++-16"; exit 1; }
	@echo "=== building and testing with $(ALT_CXX) in build-alt/ ==="
	$(MAKE) BUILD=build-alt CXX=$(ALT_CXX) test

# Differential fuzzer (step 5). Default: seeds 1..100 x 10,000 ops = one million
# operations, each checked against the reference model. -O2 so a million ops
# takes seconds; asserts stay on (no -DNDEBUG). Override, e.g.
#     make fuzz FUZZ_SEED=4242 FUZZ_SEEDS=1 FUZZ_OPS=500000
FUZZ_SEED  ?= 1
FUZZ_SEEDS ?= 100
FUZZ_OPS   ?= 10000
FUZZ_SRCS   = $(SRCS) tests/fuzz.cpp tests/fuzz_main.cpp

fuzz:
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(INCLUDES) -O2 -g $(FUZZ_SRCS) -o $(BUILD)/fuzz
	./$(BUILD)/fuzz $(FUZZ_SEED) $(FUZZ_SEEDS) $(FUZZ_OPS)

# The same million operations under ASan + UBSan: the step-5 gate.
fuzz-asan:
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(INCLUDES) -O1 -g -fno-omit-frame-pointer \
	       -fsanitize=address,undefined -fno-sanitize-recover=all \
	       $(FUZZ_SRCS) -o $(BUILD)/fuzz_asan
	./$(BUILD)/fuzz_asan $(FUZZ_SEED) $(FUZZ_SEEDS) $(FUZZ_OPS)

# The full gate for closing a step. Stops at the first failure.
check:
	$(MAKE) clean
	$(MAKE) test
	$(MAKE) asan
	$(MAKE) fuzz-asan
	$(MAKE) crosscheck
	@echo ""
	@echo "All gates passed. Now 'make leaks' (macOS) or 'make valgrind' (Linux)."

# Optimised build, isolated from debug objects.
release:
	$(MAKE) BUILD=build-release DEBUG="$(RELEASE)" all

clean:
	rm -rf $(BUILD) build-alt build-release
