# orderbook

A price-time-priority limit order book and matching engine in C++20, built from
zero, one step at a time.

Design constraints, in priority order: **correct**, then **allocation-free on
the hot path**, then **fast**. Nothing is considered done until it compiles
clean under `-Werror` with the full warning set, passes the test suite, and
passes Valgrind with zero errors and zero leaks.

## Build

```sh
make test       # build + run the suite
make valgrind   # same, under Valgrind (must be zero errors, zero leaks)
make asan       # same, under AddressSanitizer + UBSan — faster feedback loop
make release    # -O2 build
make clean
```

No external dependencies. `git clone && make test` is the whole setup.

## Layout

```
SPEC.md                     the contract — behaviour, invariants, trade-offs
docs/GUIDE.md               textbook companion: domain, architecture, C++ curriculum
docs/PLAYBOOK.md            operating procedure: setup, the per-step loop, schedule
include/ob/types.hpp        Price, Quantity, Side, OrderId, Status, Trade
include/ob/order_book.hpp   public API + internal data layout
src/order_book.cpp          implementation
tests/test_framework.hpp    ~60-line assertion harness, no dependencies
tests/test_order_book.cpp   suite, written against SPEC.md
```

## Start here

`docs/PLAYBOOK.md` is the operating procedure — start there, it tells you what
to do in the next thirty minutes.

Read `docs/GUIDE.md` Parts I and II before writing any code. Part III is the
C++ prerequisite list, organised by which step needs it. Part VII is a
self-assessment — if you cannot answer its questions, the corresponding code is
not yet yours.

## The ladder

Each step is one sitting. A step is finished when the tests for it are green,
Valgrind is clean, and `SPEC.md` describes what the code actually does.

| # | Step | Status |
|---|---|---|
| 1 | Spec, API, build system, failing test suite | **done** |
| 2 | Order pool: slot allocation, generational ids, cancel | **done** |
| 3 | Price ladder: resting orders, best-price tracking, invariant checker | **done** |
| 4 | The matching loop: crossing, partial fills, FIFO, multi-level sweeps | |
| 5 | Adversarial tests, Valgrind, ASan, a randomised invariant fuzzer | |
| 6 | Order types: market, IOC, FOK (two-pass check-then-commit) | |
| 7 | Depth API (L1/L2) and a book-state checksum | |
| 8 | Pre-trade risk: position limits, rate limiter, kill switch | |
| 9 | Deterministic replay harness: record, replay, diff | |
| 10 | NASDAQ ITCH 5.0 parser feeding the book | |
| 11 | SPSC ring buffer: parser thread produces, book thread consumes | |
| 12 | Benchmark harness: latency histogram, p50/p99/p99.9 | |

## Method

Every step follows the same five moves, in order:

1. **Write the spec first.** If you cannot state the behaviour in prose, you do
   not yet know what to build.
2. **Write the tests second.** They should fail. A test that passes the moment
   you write it tested nothing.
3. **Implement.**
4. **Attack your own code.** Ask what input breaks it, then write that test.
5. **Verify with tools** — Valgrind and ASan see what review does not.

Step 1 is the first two moves. The suite currently fails by design.
