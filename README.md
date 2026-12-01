# orderbook

A price-time-priority limit order book and matching engine in C++20, with
limit and market orders and GTC, IOC and FOK time in force. It does no heap
allocation after construction, cancels in O(1), and every run of its fuzzer
checks a million randomised operations against an independent reference model.

Design constraints, in priority order: **correct**, then **allocation-free on
the hot path**, then **fast**.

| | |
|---|---|
| **Verification** | 6,621 assertions across 82 tests; 1,000,000 fuzzed operations per run, each diffed against a reference model |
| **Tooling** | Warning-free under `-Werror` with GCC and Clang; ASan + UBSan clean; Valgrind 0 errors, 0 leaks |
| **Hot path** | No heap allocation after the constructor, no exceptions; every error is a `[[nodiscard]] Status` |
| **Dependencies** | None. `git clone && make test` is the whole setup |

Performance has not been measured yet. The benchmark harness is step 12 of the
[roadmap](#roadmap), and until it exists this README makes no latency or
throughput claims.

Where the project is heading — a market replay and queue-aware backtesting
workbench — is in [`ROADMAP.md`](ROADMAP.md).

## Quick start

```sh
git clone https://github.com/Preussens/orderbook.git
cd orderbook
make test
```

Requires a C++20 compiler and `make`. Verified with GCC 13 and Clang 18 on
Linux; developed on macOS (Apple Silicon).

## Using it

```cpp
#include <cstdio>

#include "ob/order_book.hpp"

int main() {
    using namespace ob;

    OrderBook::Config cfg;
    cfg.min_price      = Price{9'900};   // integer ticks, inclusive range
    cfg.max_price      = Price{10'100};
    cfg.max_orders     = 1'024;          // pool capacity, fixed at construction
    cfg.trade_capacity = 1'024;          // trades buffered until clear_trades()
    OrderBook book{cfg};                 // every allocation happens here

    OrderId a, b, taker;
    if (book.add_limit(Side::Sell, Price{10'000}, Quantity{50}, a) != Status::Ok) return 1;
    if (book.add_limit(Side::Sell, Price{10'001}, Quantity{50}, b) != Status::Ok) return 1;

    // An aggressive buy for 70 sweeps both levels, best price first, and
    // trades at the resting prices, not at its own limit.
    if (book.add_limit(Side::Buy, Price{10'001}, Quantity{70}, taker) != Status::Ok) return 1;

    for (const Trade& t : book.trades()) {
        std::printf("trade #%llu: %u @ %lld\n", static_cast<unsigned long long>(t.sequence),
                    t.quantity.units, static_cast<long long>(t.price.ticks));
    }
    book.clear_trades();

    std::printf("best ask %lld, %u left there\n", static_cast<long long>(book.best_ask()->ticks),
                book.quantity_at(Side::Sell, Price{10'001}).units);

    // Cancel is O(1), and an id that has gone stale is rejected, never reused.
    std::printf("cancel b: %s\n", to_string(book.cancel(b)));
    std::printf("cancel b again: %s\n", to_string(book.cancel(b)));
    return 0;
}
```

```
trade #1: 50 @ 10000
trade #2: 20 @ 10001
best ask 10001, 30 left there
cancel b: Ok
cancel b again: UnknownOrder
```

### Order types

`add_limit` is shorthand. The general entry point is `submit`, which takes an
order type (`Limit` or `Market`) and a time in force (`GTC`, `IOC` or `FOK`):

```cpp
#include <cstdint>
#include <cstdio>

#include "ob/order_book.hpp"

int main() {
    using namespace ob;

    OrderBook::Config cfg;
    cfg.min_price         = Price{9'900};
    cfg.max_price         = Price{10'100};
    cfg.max_orders        = 1'024;
    cfg.trade_capacity    = 1'024;
    cfg.market_band_ticks = 1;  // a market order may trade 1 tick through the touch
    OrderBook book{cfg};

    OrderId id;
    for (std::int64_t p = 10'000; p <= 10'004; ++p) {  // 10 offered at each tick
        if (book.add_limit(Side::Sell, Price{p}, Quantity{10}, id) != Status::Ok) return 1;
    }

    const auto buy = [](OrderType type, TimeInForce tif, std::int64_t price, std::uint32_t qty) {
        return OrderRequest{.side = Side::Buy, .type = type, .tif = tif,
                            .price = Price{price}, .quantity = Quantity{qty}};
    };

    // FOK: only 20 are offered at or below 10'001, so it is refused untouched.
    Status s = book.submit(buy(OrderType::Limit, TimeInForce::FOK, 10'001, 25), id);
    std::printf("FOK    25 @ 10001 -> %s, %zu trades\n", to_string(s), book.trades().size());

    // IOC: takes the 20 within its limit and cancels the other 5.
    s = book.submit(buy(OrderType::Limit, TimeInForce::IOC, 10'001, 25), id);
    std::printf("IOC    25 @ 10001 -> %s, %zu trades\n", to_string(s), book.trades().size());
    book.clear_trades();

    // Market: the best ask is now 10'002, so a band of 1 reaches 10'003 and no
    // further, however much is asked for. The rest is cancelled.
    s = book.submit(buy(OrderType::Market, TimeInForce::IOC, 0, 100), id);
    std::printf("Market 100        -> %s, %zu trades, best ask now %lld\n", to_string(s),
                book.trades().size(), static_cast<long long>(book.best_ask()->ticks));
    return 0;
}
```

```
FOK    25 @ 10001 -> Unfillable, 0 trades
IOC    25 @ 10001 -> Ok, 2 trades
Market 100        -> Ok, 2 trades, best ask now 10004
```

An immediate order that cannot meet its fill condition — an IOC that crosses
nothing, a FOK that cannot fill in full — is refused with `Unfillable` before it
touches the book. A market order never rests, so `Market` with `GTC` is
`InvalidOrder`.

Prices and quantities are strong types. `Price` and `Quantity` have explicit
constructors, so a call with a price and a quantity in swapped positions is a
compile error, not a silent bug.

## Architecture

The book is three structures, all sized and allocated in the constructor.

```
 bid ladder   one PriceLevel per tick, index = price - min_price
   149 | empty
   150 | head -> #7 <-> #2 <-> #9 <- tail    total_qty 30    <- best_bid_idx_
   151 | empty
 ask ladder
   152 | head -> #4 <- tail                  total_qty 12    <- best_ask_idx_
   153 | head -> #1 <-> #5 <- tail           total_qty 40

 OrderPool    one std::vector<Order>, 32 bytes per order
   #1 #2 #4 #5 #7 #9   resting: FIFO links threaded through next / prev
   #0 -> #3 -> #6 -> … free:    the free list threaded through next

 OrderId = (generation << 32) | slot        lookup = pool[slot], then compare generation
```

- **`OrderPool`** owns every order. Free slots are chained through the orders'
  own `next` field (an intrusive free list), so allocation and release are a
  few instructions each and need no storage of their own.
- **The price ladder** is a flat array of `PriceLevel`s per side, 16 bytes
  each, indexed directly by tick. Each level holds the head and tail of a FIFO
  queue and a cached total quantity. `best_bid_idx_` and `best_ask_idx_` track
  the top of book.
- **The FIFO queues** are doubly linked through 32-bit slot indices, not
  pointers. An incoming order is matched against the head of the best opposing
  level, which is the earliest arrival. Whatever is left of it then joins the
  tail of its own level.

The full behavioural contract, including the six invariants and every rejection
path, is in [`SPEC.md`](SPEC.md).

## Design decisions

Each of these is a trade, and the cost is part of the decision.

**Generational slot ids instead of a hash map.** An `OrderId` packs a slot
index and a generation counter, and a slot's generation is bumped every time
the slot is released. Cancel is one array index plus one comparison: no
hashing, no rehash pauses, no pointer chasing. Detecting stale ids comes from
the same comparison, so an id for an order that has already filled or been
cancelled can never act on whichever order now occupies its slot (the ABA
problem). *Cost:* pool capacity is fixed at construction, and a slot's
generation wraps after 2^32 releases, at which point an id that old could alias.

**A flat price ladder instead of a tree.** Each level is reached in O(1) and
the whole ladder is contiguous in memory. *Cost:* memory grows with the tick
range rather than with the number of live levels, and when the best level
empties the rescan for the next one is O(levels) in the worst case. That suits
a dense, bounded book and would be wrong for a sparse one spanning millions of
ticks. The book refuses ranges wider than 2^24 ticks (512 MiB of levels).

**Intrusive FIFO links as 32-bit indices.** A link takes 4 bytes instead of 8,
stays valid if storage is ever moved, and needs no allocation per node, which
`std::list` would. All orders live in one contiguous array. *Cost:*
`Order::next` serves two owners: the pool's free list while a slot is free, and
the book's queue while it is in use. That is safe only because the `in_use`
flag says which owner holds the field, and both owners check it.

**The aggressor takes a pool slot before it matches.** That slot is what
gives the incoming order its id, and the trades it produces need that id at the
moment they are emitted. It also means nothing can fail after a trade has been
emitted, so there is never a half-executed order to roll back. *Cost:* a pool
whose every slot holds a resting order rejects even an order that would only
remove liquidity.

**FOK is check-then-commit.** A read-only first pass walks the opposing side
and adds up what the order could take within its limit, counting the trades
that would print; only if the whole quantity fits, in the book and in the trade
buffer, does the ordinary matching loop run. The alternative — execute, then
roll back on a shortfall — needs an undo path through partially mutated state,
and undo paths are rarely exercised and corrupt the book for good when they are
wrong. The first pass is a `const` member function, so the compiler refuses any
write to the book inside it. *Cost:* a FOK walks the levels it will consume
twice.

**The market band is anchored at arrival.** A market order trades no further
than `market_band_ticks` from the best opposing price as it stood when the
order arrived, so a thin book cannot drag it to an absurd price. Re-measuring
the band at each level would let it creep away one band at a time. *Cost:* a
market order can be left partly unfilled while liquidity sits just outside the
band; that is the point of a band.

**Errors are values, not exceptions.** Every fallible call returns a
`[[nodiscard]] Status`, so under `-Werror` ignoring an error is a compile error.
Each trade is priced at the resting order's price: the passive side set the
terms, and any price improvement goes to the aggressor.

## How it is verified

**Six invariants, checked after every mutation in every test.** No crossed
book; no empty level marked occupied; the best indices are accurate; each
level's cached total equals the sum of its queue; slots in the book plus free
slots equal the pool's capacity; every queue is a well-formed doubly linked
list. `check_invariants()` recomputes each one from scratch rather than
trusting the cached values it is checking.

**Differential fuzzing against a reference model.** `tests/ref_book.hpp` is a
deliberately naive book built from `std::map` and `std::list`. It uses linear
scans, keeps no cached state, and shares no code with the real book, because a
model that reused the code it checks could only ever agree with it. The fuzzer
runs both books on the same random operations, mostly cancels, as in real
order flow: about 60% cancels, 30% passive adds, 10% aggressive adds, plus
malformed and stale requests. The adds span every order type: mostly GTC limit
orders, with IOC, FOK and market orders throughout. After every single
operation it compares the status, the trades, the top of book, every price
level, the resting count, and `check_invariants()`. Each seed also picks its
own configuration: from a single-tick book where everything collides, through
pools of 1 to 64 orders, to quantities up to `UINT32_MAX` and market bands
from 0 to 1,000 ticks.

- **Failures shrink.** A disagreement is cut back to the shortest sequence of
  operations that still reproduces it, and printed together with its seed.
- **Seeds reproduce on every machine.** The generator is SplitMix64, written
  out in full, rather than `std::uniform_int_distribution`, whose algorithm
  differs between libc++ and libstdc++. A test pins its published reference
  outputs.
- **The fuzzer is mutation-tested.** A planted bug that records a sell-side
  aggressor as the trade's buyer passes all 6,403 hand-written assertions. The
  fuzzer catches it at operation 10 of seed 1 and shrinks it to a
  two-operation reproduction. That reproduction is now a permanent regression
  test. A planted off-by-one in the ask-side rescan is caught and shrunk from
  59 operations to 3. A FOK whose feasibility pass ignores its own limit price
  — so it promises fills the matching loop will not make — is caught three
  ways: by an assertion that the two passes agree, by three unit tests, and by
  the fuzzer, which shrinks it to two orders.

**Adversarial unit tests.** These cover `UINT32_MAX` quantities and
saturation, a pool of one, a single slot churned a thousand times (each id
distinct, each generation exact), one order sweeping every tick of the book in
both directions, fifty orders at one price, crosses at both boundary ticks,
price ranges that overflow `int64`, and a full trade buffer.

**Tooling.**

- Every warning in the set is an error: `-Wall -Wextra -Wpedantic -Wshadow
  -Wconversion -Wold-style-cast` and more.
- `static_assert`s lock the memory layout: `Order` is 32 bytes, `PriceLevel`
  16 and `Trade` 40.
- The test suite and the fuzzer both run under ASan and UBSan, on two
  compilers.
- Valgrind runs on Linux, and the macOS `leaks` tool on Mac.
- The build tracks header dependencies, so editing a header can never leave
  stale objects behind.

## Complexity and memory

| Operation | Cost |
|---|---|
| `add_limit` that does not cross | O(1) |
| `add_limit` that crosses | O(*f* + *g*): *f* resting orders filled, *g* ticks walked as levels empty |
| `submit` with FOK | O(*f* + *g*) twice: the feasibility pass, then the fill |
| `cancel` | O(1); O(*g*) when it empties the best level and the rescan walks to the next occupied tick |
| `best_bid`, `best_ask`, `quantity_at` | O(1) |
| `check_invariants` (test only) | O(ticks + orders) |

The constructor allocates everything up front: 32 bytes × `max_orders` for the
pool, 32 bytes per tick for the two ladders, and 40 bytes × `trade_capacity`
for the trade buffer. The example above uses about 78 KiB.

## Scope and limitations

This is version 1.1 of a deliberately narrow engine.

- One instrument, one thread.
- Limit and market orders; GTC, IOC and FOK. No order modification, stop or
  iceberg orders, and no self-trade prevention.
- Pool and trade-buffer capacities are fixed at construction. The caller must
  drain the trade buffer with `clear_trades()`. A crossing order that finds the
  buffer full is rejected with `TradeBufferFull`. If the buffer fills
  part-way through a GTC or IOC sweep, matching stops there and the unfilled
  remainder is discarded rather than rested. A FOK never stops part-way: its
  fit in the buffer is decided before it executes.
- The price range must be at most 2^24 ticks wide. A book constructed with a
  wider or inverted range rejects every price.

## Build targets

| Command | What it does |
|---|---|
| `make test` | Build and run the suite, including a short fuzz run |
| `make asan` | The suite under AddressSanitizer + UndefinedBehaviorSanitizer |
| `make fuzz` | One million operations against the reference model, at `-O2` |
| `make fuzz-asan` | The same million operations under ASan + UBSan |
| `make check` | Every gate in order, stopping at the first failure: clean, test, asan, fuzz-asan, crosscheck |
| `make crosscheck ALT_CXX=g++-16` | Build and test with a second compiler, in `build-alt/` |
| `make valgrind` / `make leaks` | Leak and memory checking: Valgrind on Linux, the `leaks` tool on macOS |
| `make release` | An `-O2 -DNDEBUG` build, in `build-release/` |
| `make clean` | Remove every build directory |

To reproduce a fuzz failure, run the command it prints, which has the form
`./build/fuzz <seed> 1 <ops>`. A different range of seeds:
`make fuzz FUZZ_SEED=5000`.

## Repository layout

```
SPEC.md                      the contract: behaviour, invariants, trade-offs
ROADMAP.md                   direction: from engine to queue-aware backtesting workbench
docs/GUIDE.md                textbook companion: domain, architecture, C++ curriculum
docs/PLAYBOOK.md             operating procedure: the per-step loop and schedule
include/ob/types.hpp         Price, Quantity, Side, OrderId, Status, Trade, OrderRequest, crosses()
include/ob/order_pool.hpp    Order and OrderPool: slot allocation, generational ids
include/ob/order_book.hpp    the public API and the internal data layout
src/order_pool.cpp           the pool
src/order_book.cpp           the price ladder, the matching loop, the invariant checker
tests/test_framework.hpp     an ~50-line assertion harness, no dependencies
tests/suites.hpp             each test file's entry point, declared once
tests/test_order_book.cpp    the suite written against SPEC.md, and main()
tests/test_pool.cpp          step 2: allocation, ABA, pool accounting
tests/test_ladder.cpp        step 3: resting, unlinking, rescans, boundaries
tests/test_matching.cpp      step 4: crossing, sweeps, FIFO, the trade buffer
tests/test_adversarial.cpp   step 5: extreme inputs and fuzzer-found regressions
tests/test_order_types.cpp   step 6: IOC, FOK, market orders and the band
tests/ref_book.hpp           the reference model the fuzzer checks against
tests/fuzz.hpp, fuzz.cpp     the differential fuzzer: harness, generator, shrinker
tests/test_fuzz.cpp          a short fuzz run inside make test
tests/fuzz_main.cpp          the driver behind make fuzz
```

## Roadmap

Each step is one sitting. A step is finished when its tests pass, every
sanitizer is clean, and `SPEC.md` describes what the code actually does.

| # | Step | Status |
|---|---|---|
| 1 | Spec, API, build system, failing test suite | **done** |
| 2 | Order pool: slot allocation, generational ids, cancel | **done** |
| 3 | Price ladder: resting orders, best-price tracking, invariant checker | **done** |
| 4 | The matching loop: crossing, partial fills, FIFO, multi-level sweeps | **done** |
| 5 | Adversarial tests, sanitizers, a model-based differential fuzzer | **done** |
| 6 | Order types: market, IOC, FOK (two-pass check-then-commit) | **done** |
| 7 | Depth API (L1/L2) and a book-state checksum | **next** |
| 8 | Pre-trade risk: position and inventory limits, kill switch, in the backtest simulator | |
| 9 | Deterministic replay harness: record, replay, diff | |
| 10 | NASDAQ ITCH 5.0 parser feeding the book | |
| 11 | SPSC ring buffer: parser thread produces, book thread consumes (optional) | |
| 12 | Benchmark harness: replay throughput (events/s, time to replay a full day) | |

Steps 8–12 are re-scoped to serve the backtesting workbench; see
[`ROADMAP.md`](ROADMAP.md) §5 for how and why.

## Method

Every step follows the same five moves, in order:

1. **Write the spec first.** If you cannot state the behaviour in prose, you do
   not yet know what to build.
2. **Write the tests second.** They should fail. A test that passes the moment
   you write it tested nothing.
3. **Implement.**
4. **Attack your own code.** Ask what input breaks it, then write that test.
5. **Verify with tools.** Sanitizers and a reference model see what review
   does not.

## Further reading

[`ROADMAP.md`](ROADMAP.md) is where the project is going.
[`docs/PLAYBOOK.md`](docs/PLAYBOOK.md) is the operating procedure.
[`docs/GUIDE.md`](docs/GUIDE.md) is the companion: Parts I and II cover the
domain and the architecture, Part III the C++ each step needs, and Part VII is
a self-assessment.
