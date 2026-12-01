# The Order Book Project — A Complete Guide

*A textbook companion to the twelve-step build. Read Part I and Part II before
writing any code. Read Part III as a checklist you return to before each step,
not as something to finish first.*

---

## Part 0 — How to use this guide

This document exists because the order book project is not really a project
about order books. It is a vehicle for learning three things that are hard to
learn any other way:

1. **Systems-level C++** — the subset that matters when abstraction has a
   measurable cost.
2. **Correctness engineering** — specifications, invariants, adversarial
   testing, and tooling that finds bugs review misses.
3. **A real financial-market domain** — enough that you can hold a technical
   conversation with someone who trades for a living.

The book itself is a data structure you could describe in ten minutes. What
takes months is developing the judgement to say *why this layout and not that
one*, and being able to defend it against someone who has built one before.

**How to read it.** Part I is domain background — read once, completely, before
step 2. Part II is the architecture — read it alongside `SPEC.md`; they cover
the same ground from different angles, spec as contract and this as
explanation. Part III is the C++ curriculum, organised by *when you need it*
rather than by language feature taxonomy; treat it as a gate before each step.
Parts IV and V are systems and tooling knowledge that is not C++ but is
inseparable from doing C++ well at this level. Part VI states what each step
actually teaches, so you can tell whether you learned it. Part VII is
self-assessment. Part VIII is where to read more.

**A warning about the failure mode.** The characteristic way this project goes
wrong is not that the code doesn't work. It is that the code works and you
cannot explain it — you followed steps, the tests went green, and six weeks
later in an interview you cannot say why generational indices beat a hash map.
The defence against that is Part VII. Use it early and often. If you cannot
answer a question in Part VII, the corresponding code is not yet yours.

---

## Part I — The domain

### I.1 What a market actually is

Strip away the institutions and a financial market is a mechanism for matching
people who want to buy with people who want to sell, at a price they both
accept. The dominant mechanism in modern equity and futures markets is the
**continuous double auction**, implemented as a **central limit order book**
(CLOB).

"Double auction" means both sides bid: buyers post prices they are willing to
pay, sellers post prices they are willing to accept. "Continuous" means
matching happens the instant two orders are compatible, not in periodic
batches. "Central limit order book" means all of those posted intentions live
in one shared, ordered data structure that the exchange maintains.

Your project is that data structure, plus the matching rule that operates on
it.

### I.2 The two things an order says

Every limit order carries a direction and a price limit:

- A **buy order** (a **bid**) at price P says: *I will buy, at P or lower.*
- A **sell order** (an **ask** or **offer**) at price P says: *I will sell, at
  P or higher.*

That asymmetry — buyers want low, sellers want high — is the source of nearly
every off-by-one and sign error you will write in the matching loop. Internalise
it now: **the direction of the inequality flips with the side.**

### I.3 The shape of the book

Orders that cannot execute immediately **rest** in the book. Picture them
sorted by price:

```
        ASKS (sellers)              <- want high prices
  105 |  ####                          worst ask (furthest from mid)
  104 |  ##
  103 |  #####                      <- BEST ASK  (lowest ask)  = 103
  ------------------------------       the SPREAD = 103 - 101 = 2
  101 |  ###                        <- BEST BID  (highest bid) = 101
  100 |  #######
   99 |  ##                            worst bid
        BIDS (buyers)               <- want low prices
```

Vocabulary that follows directly from this picture:

- **Best bid** — the highest price any buyer is currently willing to pay.
- **Best ask** — the lowest price any seller is currently willing to accept.
- **Top of book / L1** — the best bid and best ask, with their quantities.
- **Spread** — best ask minus best bid. Always positive in a healthy book.
- **Mid price** — the average of the two. Not a price anyone traded at; a
  convention.
- **Depth / L2** — aggregate quantity at each price level.
- **L3** — every individual order, not just aggregates. Your book has L3
  information internally; whether you expose it is a design choice.

**The central invariant of any book falls straight out of this picture:
`best_bid < best_ask` at all times.** If the best bid were greater than or
equal to the best ask, those two orders would be mutually acceptable and should
already have traded. A crossed book means your matching loop exited early. This
is invariant **I1** in `SPEC.md`, and it is the single most valuable assertion
in the entire codebase.

### I.4 What "crossing" means

An incoming order **crosses** the opposing side when the two limits are
mutually acceptable:

```
incoming BUY  at price P crosses a resting ASK at price A   iff   P >= A
incoming SELL at price P crosses a resting BID at price B   iff   P <= B
```

Read those aloud until they feel obvious. A buyer willing to pay 105 is happy
to buy from someone asking 103. A seller willing to accept 99 is happy to sell
to someone bidding 101.

An order that crosses on arrival is **aggressive** or **marketable** — it takes
liquidity. An order that does not cross rests in the book and provides
liquidity. This is the **taker / maker** distinction, and it is not merely
descriptive: exchanges charge takers and often rebate makers, so the
distinction has direct economic consequences and appears in every fee schedule.

### I.5 Price-time priority

When several resting orders could fill an incoming order, which goes first?
The near-universal rule in equity markets is **price-time priority**, applied
in that order:

1. **Price first.** Better prices execute first. For a buyer sweeping the ask
   side, "better" means lower. For a seller, higher bids first.
2. **Time second.** Among orders at the *same* price, the one that arrived
   earliest fills first — first in, first out.

This is why each price level is a **FIFO queue** and not a set or a heap.
Queue position at a price level is a real, valuable asset: being early in the
queue at the best bid means you get filled before everyone else at that price,
which is why so much low-latency engineering effort goes into *getting there
first*.

Alternatives exist and are worth knowing by name: **pro-rata** allocation
(common in some futures and options markets) splits a fill proportionally to
resting size instead of by arrival time, which changes strategic behaviour
completely — under pro-rata, quoting large size buys you allocation, so
participants over-quote. Some markets use hybrids with a size-priority
component. Your project implements price-time; knowing that pro-rata exists and
why it changes incentives is the kind of detail that signals you understand the
domain rather than just the data structure.

### I.6 At what price does a trade happen?

If a buyer bids 105 and a resting seller asks 103, the trade happens at **103**
— the resting order's price. The resting order set the terms and had been
publicly displaying them; the incoming order accepted those terms. The buyer
gets **price improvement** of 2 relative to their limit.

Stated generally: **execution occurs at the passive (resting) order's price.**
This is section 4.1 step 3 of your spec, and it is worth being able to justify
in one sentence, because the alternative (executing at the aggressor's price)
is what a naive implementation does and it is wrong.

### I.7 The lifecycle of an order

```
  submitted
      |
      +--> rejected            (validation failure: bad price, zero qty, risk limit)
      |
      +--> accepted
             |
             +--> fully filled immediately          (aggressive, enough liquidity)
             +--> partially filled, residual rests   (aggressive, insufficient liquidity)
             +--> rests entirely                     (passive, no cross)
                       |
                       +--> filled later by an incoming aggressor
                       +--> cancelled by the owner
                       +--> expired / cancelled at end of session
```

Two consequences for your implementation:

- A single incoming order can produce **many** trades — one per resting order it
  consumes. Your trade buffer must handle a burst.
- An order can be **fully consumed during its own submission** and never rest.
  It still gets an `OrderId` (the caller needs it to reconcile against the
  emitted trades) but that ID is dead the moment `add_limit` returns. This is
  precisely the scenario generational IDs exist to handle safely.

### I.8 Order types beyond the plain limit order

Your v0.1 implements only limit orders. Step 6 adds these; know what they mean
now, because they shape the API you are building toward.

| Type | Meaning | Implementation consequence |
|---|---|---|
| **Limit** | Execute at my limit or better; rest the remainder. | The baseline. |
| **Market** | Execute at any price; never rest. | Needs a guard — an unbounded market order into a thin book is how you print an absurd trade. Real exchanges apply price bands. |
| **IOC** (immediate-or-cancel) | Execute what you can right now; cancel the rest. | Same matching loop as limit, but skip the "rest the residual" step. |
| **FOK** (fill-or-kill) | Execute *completely* right now, or do nothing at all. | Requires a **two-pass** design: pass 1 walks the book read-only to check whether full fill is possible; pass 2 executes only if pass 1 said yes. |
| **GTC / DAY** | Time-in-force: how long a resting order survives. | Session lifecycle, not matching logic. |
| **Stop / stop-limit** | Dormant until a trigger price trades, then becomes live. | A separate trigger structure watched on every trade. |
| **Iceberg** | Displays only part of its true size; refreshes on fill. | Splits "visible quantity" from "total quantity" and re-queues on refresh, losing time priority. |

**Why FOK needs two passes** is a genuinely instructive design question. The
alternative — execute optimistically, then roll back if you fall short —
requires an undo path through partially mutated book state. Undo paths are
where the nastiest bugs live, because they are rarely exercised and any error
leaves the book permanently corrupt. Check-then-commit costs an extra read pass
and is almost impossible to get wrong. Choosing the slower, structurally safer
design is the correct call here, and being able to explain *that reasoning* is
worth more than the code.

### I.9 Where a matching engine sits in a real system

```
   participants
        |
        v
  [ gateway / protocol decode ]      order entry: FIX, OUCH, proprietary binary
        |
        v
  [ pre-trade risk ]                 limits, rate limits, kill switch   <- step 8
        |
        v
  [ MATCHING ENGINE ]                the book + the matching rule       <- steps 2-7
        |         \
        |          \--> [ market data publisher ] --> ITCH feed --> subscribers
        v                                                              ^
  [ clearing / settlement ]                                            |
                                                            your step 10 parser
                                                            consumes this side
```

Notice that steps 8 and 10 of your ladder are not arbitrary extras — they are
the two components immediately adjacent to a matching engine in every real
trading system. Step 8 is what sits in front of it; step 10 is what comes out
of it. Building the book and then those two neighbours is what turns a data
structure into a credible system.

### I.10 Why anyone cares about latency here

A matching engine is a shared resource under contention. When news moves a
price, every participant wants to act on the same stale quote simultaneously —
some to take it, some to cancel it. Ordering is determined by arrival time, so
microseconds decide who gets filled and who gets adverse selection.

The engineering consequences are specific and they explain nearly every design
choice in this project:

- **Tail latency dominates the mean.** A p50 of 500ns with a p99.9 of 400µs is
  a bad engine, because the tail events cluster exactly when the market is
  moving and the fill matters most. This is why you measure percentiles, never
  averages (Part V.5), and why you ban heap allocation — `malloc` is usually
  fast but occasionally takes a lock, walks a free list, or faults in a page.
- **Determinism is a feature.** Exchanges must be able to replay a session and
  reproduce every trade exactly, for regulatory and dispute purposes. This is
  why step 9 exists, and why timestamps in your rate limiter are *caller
  supplied* rather than read from a clock.
- **A crash is catastrophic, not annoying.** A matching engine holds
  authoritative state about who owns what. This is why the invariant checker
  and Valgrind cleanliness are non-negotiable rather than nice-to-have.

---

## Part II — How this project works

### II.1 The three structures, and the one idea behind them

The whole design is three cooperating structures:

```
   PRICE LADDER (per side)              ORDER POOL (shared)
   flat array, one slot per tick        flat array, fixed capacity

   idx  head tail  total_qty
   ...                                   slot   price qty  next prev gen in_use
   50 |  7    9      300  ---------->      7 |   150   100   9   -    3   true
   51 |  -    -        0                   8 |   ---   ---   -   -    5   false  (free)
   52 |  4    4       50  ------\          9 |   150   200   -   7    1   true
   ...                           \-----> 4 |   152    50   -    -   2   true

                     the FIFO queue at a level is threaded
                     through the pool via next/prev indices
```

The single unifying idea: **everything is an index into a flat array, and
nothing is a pointer.** Indices are 4 bytes instead of 8, they survive
reallocation, they make the whole structure trivially serialisable, and they
keep every order in one contiguous block that the CPU's prefetcher can
predict. This is not a micro-optimisation — it is the structural decision that
everything else follows from.

### II.2 The order pool and generational indices

**The problem.** You need to look up an order by ID to cancel it. The obvious
answer is a hash map from ID to order. The obvious answer is wrong here, for
three reasons: hashing costs cycles on every cancel; rehashing produces a
latency spike at an unpredictable moment; and the nodes are scattered across
the heap, so every lookup is a probable cache miss.

**The solution.** Pre-allocate a fixed array of order slots. The `OrderId`
*contains* the slot index, so lookup is `pool_[id.slot()]` — one array index,
no hashing, no indirection.

**The problem that creates.** Slots get reused. If order A occupies slot 7,
gets filled, and order B is then allocated into slot 7, a stale `OrderId`
pointing at slot 7 would happily cancel B — an order the caller has never
heard of. This is the ABA problem, and it is a genuine, exploitable correctness
bug, not a theoretical one.

**The fix: a generation counter.**

```cpp
OrderId = (generation << 32) | slot
```

Each slot carries its own generation counter, incremented every time the slot
is released. An `OrderId` is valid only if `id.generation() == pool_[id.slot()].generation`.
Order A held generation 3; when its slot was freed the counter became 4; order
B holds generation 4. A's stale ID now fails the comparison and is rejected.

What this buys you, all at once:

- O(1) cancel with a single array index.
- Stale-ID detection **for free**, as a side effect of the same comparison.
- No hash map, no rehash pause, no allocation.
- The ID is a plain 64-bit trivially copyable value — cheap to pass, store, log,
  and put on the wire.

The cost: pool capacity is fixed at construction. For an exchange with a known
participant limit that is a fine trade. Say so explicitly when you describe it;
naming the cost is what distinguishes an engineer from someone reciting a
pattern.

**The free list.** Free slots are chained together through the `next` field of
the unused `Order` structs themselves — an **intrusive** free list. No separate
allocation, no separate array. `free_head_` is the head; allocating pops it;
releasing pushes onto it. Allocation and release are each three or four
instructions with no branching worth mentioning.

### II.3 The price ladder

**The problem.** Given a side, find the best price, and find the queue at any
given price.

**The textbook answer** is an ordered map — a red-black tree keyed by price,
`std::map<Price, PriceLevel>`. Always O(log n), handles unbounded price ranges.

**The answer this project uses** is a flat array indexed by tick offset:

```cpp
index = price.ticks - min_price.ticks
```

Level lookup becomes a single subtraction and an array index — O(1) with
perfect cache behaviour and zero pointer chasing. Best-price tracking is a
cached index (`best_bid_idx_`, `best_ask_idx_`), updated on insert in O(1) and
rescanned only when the best level empties.

**The honest trade-off table:**

| | Flat ladder | Ordered tree |
|---|---|---|
| Level lookup | O(1), one cache line | O(log n), pointer chase per level |
| Best price, steady state | O(1) cached | O(log n) or O(1) with a cached iterator |
| Best price after the top empties | O(levels) rescan, worst case | O(log n) guaranteed |
| Memory | Proportional to the *tick range*, occupied or not | Proportional to *occupied* levels |
| Sparse book over a huge range | Terrible | Fine |
| Dense book, bounded range | Excellent | Wasteful indirection |

Real equity books are dense near the touch and bounded in practice by exchange
price bands, which is why real matching engines overwhelmingly use array-based
ladders — often a small dense array near the touch with a fallback structure
for far-out prices. Your version is the pure form.

**The rescan is the interesting part**, because it is the one place where the
array design has a genuinely bad worst case. When the best bid level empties,
you scan downward for the next occupied level. In a dense book that is one or
two steps. In a pathological book — one order at tick 0, one at tick 999,999 —
it is a million steps. Know this; it is the first question a good interviewer
asks about this design. Mitigations worth being able to name: a bitmap of
occupied levels scanned with hardware bit-scan instructions
(`__builtin_ctzll`), or a hierarchical two-level bitmap, both of which turn the
rescan into O(levels / 64) or O(1) at the cost of maintaining the bitmap on
every insert and remove.

### II.4 The intrusive FIFO queue

Each price level holds `head` and `tail` slot indices. Each order holds `next`
and `prev` slot indices. Together they form a doubly linked list threaded
through the pool.

- **Enqueue** (a new resting order) goes at the **tail** — newest, worst time
  priority.
- **Dequeue** (matching) takes from the **head** — oldest, best time priority.
- **Cancel** unlinks from the **middle**, which is why the list is doubly
  linked: you have the slot index, and you need O(1) removal without traversal.

Why not `std::list<Order>`? Because it allocates a node per element on the hot
path, scatters nodes across the heap, and stores two 8-byte pointers per node
where you need two 4-byte indices. Every one of those is a direct violation of
a project constraint.

The cached `total_qty` on each level exists so that L2 depth queries do not
require walking the queue. That cache is a *duplicated fact*, and duplicated
facts drift — which is exactly why invariant **I4** asserts that the cache
equals the sum of the queue. Any bug in link maintenance shows up there.

### II.5 The matching loop, traced

This is the heart of the project. Here is the algorithm in full, followed by a
concrete trace.

```
add_limit(side, price, qty):

  # --- validation: reject before mutating anything ---
  if qty == 0                        -> ZeroQuantity
  if price outside [min, max]        -> PriceOutOfRange
  if no free pool slot               -> PoolExhausted

  remaining = qty
  opposing  = (side == Buy) ? ask_side : bid_side

  # --- the crossing loop ---
  while remaining > 0 and opposing has a best level:
      best = opposing.best_level
      crosses = (side == Buy) ? (price >= best.price) : (price <= best.price)
      if not crosses: break

      while remaining > 0 and best.queue is not empty:
          resting = best.queue.head
          fill    = min(remaining, resting.qty)

          emit Trade(price = best.price, qty = fill, seq = ++sequence)

          remaining    -= fill
          resting.qty  -= fill
          best.total_qty -= fill

          if resting.qty == 0:
              unlink resting from best.queue
              release resting's pool slot   # generation++
      # level exhausted -> advance best pointer to the next level

  # --- residual ---
  if remaining > 0:
      allocate a slot, write the order, append to the tail of the
      queue at `price` on our own side, update best-price index
  else:
      release the slot we reserved   # fully filled, never rested

  return Ok, order_id
```

**A trace.** Book state: asks are `160 x [A:5, B:5]` (A arrived first) and
`165 x [C:5]`. An aggressive buy arrives: `Buy 165, quantity 8`.

| Step | State | Action |
|---|---|---|
| 0 | remaining = 8, best ask = 160 | 165 >= 160 → crosses |
| 1 | head of 160 is A (qty 5) | fill = min(8,5) = 5. Trade #1 @ **160** × 5. remaining = 3. A hits zero → unlink, release slot, generation++ |
| 2 | head of 160 is now B (qty 5) | fill = min(3,5) = 3. Trade #2 @ **160** × 3. remaining = 0. B has 2 left → stays resting at the head |
| 3 | remaining = 0 | loop exits. No residual. Release the reserved slot |
| End | Book: asks `160 x [B:2]`, `165 x [C:5]` | Two trades, both at 160 |

Four things to extract from that trace:

1. **Both trades printed at 160**, the resting price — even though the buyer
   was willing to pay 165. Price improvement to the aggressor, terms set by the
   passive side.
2. **A filled entirely before B got anything**, despite identical price and
   size. That is time priority, and it is why the queue is FIFO.
3. **The level at 165 was never touched**, because the order was satisfied
   first. Had the incoming quantity been 12, the loop would have advanced to
   165 and printed a third trade at that price.
4. **B remains at the head of its level with reduced quantity.** A partial fill
   does *not* lose queue position. That is a rule with real economic
   significance, and it falls out naturally here — but only because you
   decrement in place rather than removing and re-adding.

**Where the bugs live in this loop**, in rough order of likelihood:

- Flipping the crossing comparison for one side. Test both directions
  explicitly and symmetrically.
- Forgetting to advance the best-price index when a level empties, causing an
  infinite loop on an empty level.
- Updating `resting.qty` but not `level.total_qty` — caught by invariant I4.
- Releasing a slot while the linked list still points at it — a use-after-free
  that ASan catches instantly and code review rarely does.
- Emitting the trade *after* decrementing, so the recorded quantity is wrong.
  Emit first, or capture `fill` before mutating.
- Off-by-one at the ladder boundary: `max_price` is **inclusive**, so the array
  needs `max - min + 1` elements. Test at both boundary ticks.

### II.6 Invariants: the spine of the project

The six invariants in `SPEC.md` §3 are not documentation. They are an
executable oracle — `check_invariants()` is called after every mutation in the
test suite, so a bug in step 4 is caught at the operation that caused it rather
than three operations later when a query returns something absurd.

| | Invariant | The bug it catches |
|---|---|---|
| I1 | Book is never crossed | Matching loop exited early |
| I2 | No occupied level is empty | Level bookkeeping not cleared on removal |
| I3 | Best price is accurate | Rescan missing or wrong direction |
| I4 | Level total = sum of its queue | Cache drift; decrement in one place only |
| I5 | orders_in_book + free_slots = capacity | Slot leak or double release |
| I6 | Each queue is a well-formed doubly linked list | Link maintenance error on unlink |

This technique generalises far beyond order books. Any stateful system with
redundant derived state — caches, indices, aggregates — benefits enormously
from a `check_invariants()` that is O(state) and called constantly in tests
and never in production. When you get to step 5, the payoff compounds: a random
operation generator plus an invariant check after every operation is a fuzzer,
and it will find sequences you would never have thought to write by hand.

---

## Part III — The C++ you need

Organised by **when you need it**, not by language taxonomy. Each item states
the concept, why this project forces you to care, and the mistake people
actually make.

### Tier A — Required before step 2

These are non-negotiable. Without them you will be copying code rather than
writing it.

#### A.1 Translation units, headers, and linking

C++ compiles each `.cpp` file independently into an object file; the linker
then stitches them together. A header is textually pasted into every `.cpp`
that includes it.

```cpp
// order_book.hpp — DECLARES: "a function with this signature exists somewhere"
Status add_limit(Side, Price, Quantity, OrderId&);

// order_book.cpp — DEFINES: here is the body, compiled exactly once
Status OrderBook::add_limit(...) { ... }
```

The **One Definition Rule** says each entity may be defined exactly once across
the whole program. Put a non-inline function body in a header, include it
twice, and you get a duplicate-symbol link error. `#pragma once` prevents a
header being pasted twice into the *same* translation unit; it does nothing
about the same definition arriving from *different* ones.

Things that may live in headers: class definitions, templates, `inline`
functions, `constexpr` variables. Things that may not: ordinary function
definitions, non-inline non-const globals.

*Common mistake:* seeing "undefined reference to `OrderBook::cancel`" and
adding another `#include`. That error means the *definition* is missing or
wasn't linked — an include cannot fix it. Learn to read the difference between
a **compiler** error (syntax, types) and a **linker** error (missing or
duplicate definitions); they are produced by different programs and demand
different fixes.

#### A.2 Value semantics, struct layout, alignment, padding

C++ objects are values with a concrete memory layout, and the layout is
observable.

```cpp
struct Order {
    Price         price;       // 8 bytes
    Quantity      quantity;    // 4
    std::uint32_t next;        // 4
    std::uint32_t prev;        // 4
    std::uint32_t generation;  // 4
    Side          side;        // 1
    bool          in_use;      // 1
};                             // sizeof == 32, not 26 — six bytes of padding
```

The compiler inserts **padding** so each member sits at an address that is a
multiple of its alignment. Members are laid out in declaration order, so
declaration order changes `sizeof`. Ordering members largest-first minimises
padding.

Why this matters here: `sizeof(Order)` determines how many orders fit in a
64-byte cache line, which determines how many memory accesses a queue traversal
costs. It is a direct performance lever, not trivia.

*Common mistake, and it is a real bug you have hit before:* comparing structs
with `memcmp`. Padding bytes are **uninitialised**, so two logically identical
structs can compare unequal, non-deterministically. Use `operator==` — and in
C++20, `= default` generates a correct member-wise one for you.

```cpp
struct Trade { ...; constexpr bool operator==(const Trade&) const = default; };
```

Check your assumptions with `static_assert(sizeof(Order) == 32);` — a
compile-time test that costs nothing at runtime.

#### A.3 References, pointers, and `const`

- `T&` — an alias for an existing object. Cannot be null, cannot be reseated.
- `T*` — an address. Can be null, can be reassigned, needs explicit `*`/`->`.
- `const T&` — read-only alias. The default for passing anything larger than a
  couple of words.

```cpp
Status add_limit(Side, Price, Quantity, OrderId& out_id);
//                                      ^ out-parameter: the caller's object
//                                        is written directly, no copy
```

`const` on a member function means it does not modify the object, which is what
lets you call it on a `const OrderBook&`. Get this right from the start;
retrofitting const-correctness onto a finished class is miserable.

*Common mistake:* passing `std::vector<Trade>` by value to a function that only
reads it — a full copy, silently. Pass `const&`, or a `std::span` (A.9).

#### A.4 `enum class`

```cpp
enum class Side : std::uint8_t { Buy, Sell };
```

Scoped (`Side::Buy`, never bare `Buy`), strongly typed (no implicit conversion
to `int`), and with an explicit underlying type so the size is what you say it
is. Plain `enum` gives you none of that, and its implicit int conversion means
`if (side == status)` compiles and does something meaningless.

The payoff shows up in your `to_string(Status)`: a `switch` over an `enum
class` with no `default` produces a **compiler warning** when you add a new
enumerator and forget a case. That turns "I added a status code and forgot to
handle it" from a runtime mystery into a build failure. Deliberately omit the
`default` in exhaustive switches for exactly this reason.

#### A.5 Constructors, `explicit`, and strong types

This is the single highest-value C++ idiom in the whole project.

```cpp
struct Price {
    std::int64_t ticks{0};
    constexpr explicit Price(std::int64_t t) noexcept : ticks(t) {}
};
```

`explicit` blocks implicit conversion. Without it:

```cpp
Status add_limit(Side, Price, Quantity, OrderId&);
add_limit(Side::Buy, 10, 150, id);   // compiles! quantity and price SWAPPED
```

With `explicit`, that line does not compile. You have converted an entire class
of silent runtime bug into a build error, at zero runtime cost — `Price` is
still just an `int64_t` in the generated code.

Note the member initialiser list (`: ticks(t)`) rather than assignment in the
body: it *initialises* rather than default-constructing then overwriting. For
`const` members and references it is the only option, and it is the habit to
form.

The mirror-image feature is `explicit operator bool()`, which is how
`std::optional` lets you write `if (opt)` while refusing `int x = opt;`.

#### A.6 RAII and the rules of zero / three / five

**RAII** — Resource Acquisition Is Initialisation — means a resource's lifetime
is tied to an object's lifetime. Constructor acquires, destructor releases,
and the destructor runs automatically at end of scope including on early return
and on exception. It is the reason C++ can be memory-safe without a garbage
collector, and the single most important idea in the language.

```cpp
class OrderBook {
    OrderBook(const OrderBook&)            = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&)                 = delete;
    OrderBook& operator=(OrderBook&&)      = delete;
};
```

Deleting all four says: this object has identity, not value. Copying a book
would be meaningless and expensive; moving one would leave dangling
`std::span`s handed out earlier. Deleting them makes the mistake a compile
error.

- **Rule of zero** — if your class manages no raw resource, declare none of the
  five special members. `std::vector` members handle themselves. This is the
  target state and where your `OrderBook` lands.
- **Rule of three/five** — if you must write a destructor, you almost certainly
  must also write (or delete) copy and move constructors and assignments,
  because the compiler-generated ones will do the wrong thing with your
  resource.

#### A.7 `std::vector`: reserve, resize, and invalidation

```cpp
trades_.reserve(cfg.trade_capacity);   // allocate capacity, size stays 0
bid_levels_.assign(num_levels, PriceLevel{});  // size AND value-initialise
```

`reserve` allocates without constructing; `resize`/`assign` change the size.
The distinction matters here because the project's rule is **allocate
everything in the constructor and never again**. A `push_back` past capacity
reallocates — that is a heap call, a copy of everything, and a latency spike at
an unpredictable moment.

Reallocation also **invalidates every pointer, reference, and iterator** into
the vector. This is precisely why the design threads its linked lists through
*indices* rather than pointers: an index remains correct across reallocation.

*Common mistake:* `std::vector<T> v; v.reserve(10); v[0] = x;` — reserve does
not create elements, so `v[0]` is out of bounds and undefined. Only `resize`
or `assign` give you valid elements.

#### A.8 `noexcept`, `constexpr`, `[[nodiscard]]`

```cpp
[[nodiscard]] constexpr std::uint32_t slot() const noexcept;
```

- **`noexcept`** — promises no exception escapes. Enables optimisations
  (notably, `std::vector` will only *move* elements on reallocation if the move
  constructor is `noexcept`, otherwise it copies) and documents intent. If one
  escapes anyway, the program calls `std::terminate`.
- **`constexpr`** — *may* be evaluated at compile time when the inputs are
  constant. `OrderId::make(3, 7)` on constants costs zero instructions.
- **`[[nodiscard]]`** — discarding the return value is a warning, and with
  `-Werror` an error. On `add_limit` this makes the classic "forgot to check the
  status code" bug unwriteable.

#### A.9 `std::optional` and `std::span`

```cpp
std::optional<Price> best_bid() const noexcept;   // "a price, or nothing"
std::span<const Trade> trades() const noexcept;   // non-owning view
```

`std::optional<T>` expresses absence in the type system instead of via a
sentinel value like `-1` or `0`. An empty book has *no* best bid, and that is
different from a best bid of zero. Access with `.has_value()` then `*opt` /
`.value()`; `*opt` on an empty optional is undefined behaviour.

`std::span<const T>` is a pointer-and-length pair — a view over contiguous
memory that costs nothing to create and copies nothing. It also **does not own**
what it points at, which means it dangles the moment the underlying vector
reallocates or dies. Handing out a span is a contract: *valid until you next
mutate the book*. Document that; it is the kind of API subtlety that separates
a library from a pile of functions.

#### A.10 The spaceship operator and defaulted comparisons

```cpp
constexpr auto operator<=>(const Price&) const noexcept = default;
```

One line generates `<`, `<=`, `>`, `>=`, and (via the defaulted `==`) equality,
comparing members in declaration order. Before C++20 that was six hand-written
operators, each an opportunity to typo a `<` into a `>`.

For `Price`, member-wise comparison is exactly right. Note that for a type
where it is *not* right, you must write it yourself — defaulting is a
convenience, not a semantic decision made for you.

#### A.11 Integer types, conversion, and `-Wconversion`

The flag that will annoy you most and save you most.

```cpp
std::uint32_t qty  = 10;
std::int64_t  tick = 150;
auto idx = tick - min_tick;        // int64_t
levels_[idx];                      // WARNING: int64_t -> size_t conversion
levels_[static_cast<std::size_t>(idx)];   // explicit: you asserted it is safe
```

Three specific traps:

- **Signed/unsigned comparison.** `if (i < v.size())` with `int i` compares
  signed to unsigned; the signed value converts to unsigned, so `-1` becomes an
  enormous number. `-Wsign-compare` catches it.
- **Unsigned wraparound.** `uint32_t{0} - 1` is `4294967295`, defined and
  disastrous. A quantity decremented past zero does not go negative — it becomes
  four billion. Guard before subtracting, always.
- **Signed overflow is undefined behaviour**, not wraparound. The compiler is
  entitled to assume it never happens and optimise on that basis, which is how
  you get code that works at `-O0` and breaks at `-O2`.

*Never silence a `-Wconversion` warning with a cast you have not thought about.*
The cast is you signing a statement that the value fits. If you have not
checked, you are lying to the compiler, and it will believe you.

Prefer `static_cast<T>` over C-style `(T)` — it is greppable, and it refuses to
do the dangerous conversions that a C-style cast performs silently.

### Tier B — Required by steps 4 through 7

#### B.1 Move semantics and value categories

An **lvalue** has a name and an address; an **rvalue** is a temporary about to
expire. `T&&` binds to rvalues, which lets you *steal* their guts instead of
copying:

```cpp
std::vector<Trade> a = makeTrades();
std::vector<Trade> b = std::move(a);   // steals a's buffer; no element copies
// a is now valid but unspecified — assign to it before reading it
```

`std::move` does not move anything. It is a cast to `T&&` that makes the object
*eligible* to be moved from.

This project deliberately avoids move semantics on the hot path — everything is
a fixed buffer written in place. You still need to understand it, because it is
asked in every interview, and because knowing *when* moves happen is how you
recognise a hidden copy in code that looks innocent.

#### B.2 Templates, enough to be dangerous

Templates are compile-time code generation. You will want them for a generic
pool and, in step 11, a ring buffer parameterised on element type and capacity.

```cpp
template <typename T, std::size_t Capacity>
class RingBuffer { std::array<T, Capacity> buf_; ... };
```

Key facts: a template must be **visible where it is instantiated**, so
definitions go in headers. Non-type template parameters (`std::size_t
Capacity`) are compile-time constants, so the compiler knows the size and can
turn `% Capacity` into a bitmask when it is a power of two. Error messages are
notoriously bad — build up in small steps.

C++20 **concepts** make the constraints and the errors readable:

```cpp
template <typename T>
    requires std::is_trivially_copyable_v<T>
class RingBuffer { ... };
```

#### B.3 Why exceptions are banned on the hot path

Exceptions are near-zero cost when not thrown ("zero-cost EH"), but throwing
costs microseconds — stack unwinding, table lookups, possible allocation — and
that cost is unbounded and unpredictable. In a system judged on p99.9 latency,
an unbounded operation on a code path that runs under stress is disqualifying.

Hence `Status` return codes plus `[[nodiscard]]`. This is also why the codebase
avoids anything that throws on the hot path: `vector::at`, `std::stoi`,
allocation.

Understand the trade-off honestly rather than as dogma: return codes are easy
to ignore (mitigated by `[[nodiscard]]`), they clutter signatures, and they do
not compose through constructors. In application code, exceptions are usually
the right default. In a matching loop, they are not.

#### B.4 `assert`, `static_assert`, and contracts

```cpp
static_assert(sizeof(Order) == 32, "Order grew — check padding");
assert(level.head != kNoSlot && "occupied level must have a head");
```

`static_assert` fires at compile time and costs nothing ever. `assert` fires at
runtime in debug builds and compiles away under `NDEBUG` — use it for
*internal* invariants that a correct program can never violate. Use `Status`
return codes for things a *caller* can legitimately get wrong. Confusing the
two is a real design error: never `assert` on user input.

#### B.5 Undefined behaviour: the categories that will bite you

UB means the standard imposes no requirements. The program may work, crash, or
work until you enable optimisation. The categories relevant here:

1. **Out-of-bounds access.** `vector::operator[]` does not check. Your ladder
   indexing is derived arithmetic — validate the price *before* indexing, which
   is exactly why the spec orders validation before mutation.
2. **Use after free.** Releasing a pool slot while a linked list still points
   at it. ASan finds these immediately.
3. **Reading uninitialised memory.** `Order` members are initialised with
   default member initialisers (`= kNoSlot`, `{0}`) precisely so a freshly
   allocated slot is never garbage.
4. **Signed integer overflow.**
5. **Strict aliasing violations.** Reading memory through a pointer of an
   unrelated type. This becomes acute in step 10, where you want to
   `reinterpret_cast` a byte buffer to a packed message struct. The technically
   correct tool is `std::memcpy` into a properly typed local (compilers
   optimise it to nothing) or C++20 `std::bit_cast`.
6. **Misaligned access.** Packed structs can place a `uint64_t` at an odd
   address. `memcpy` again.

### Tier C — Required by steps 8 through 12

#### C.1 The C++ memory model and `std::atomic`

Needed for step 11's SPSC ring buffer.

Without synchronisation, two threads touching the same non-atomic object is a
**data race** — undefined behaviour, not merely a wrong answer. The compiler and
the CPU both reorder memory operations, so "obviously ordered" code is not.

```cpp
std::atomic<std::size_t> head_{0};
head_.store(next, std::memory_order_release);   // writer publishes
auto h = head_.load(std::memory_order_acquire); // reader observes
```

The orderings you need:

- **`seq_cst`** — the default, strongest, easiest to reason about, most
  expensive. Start here; relax only with a measurement in hand.
- **`acquire` / `release`** — the workhorse pair. A release store publishes
  everything written *before* it; a matching acquire load sees all of it. This
  is exactly the SPSC handoff: writer fills a slot, then release-stores the new
  head; reader acquire-loads the head, then safely reads the slot.
- **`relaxed`** — atomicity with no ordering guarantee. Correct only for things
  like statistics counters.

#### C.2 False sharing and `alignas`

Two atomics on the same 64-byte cache line cause the line to ping-pong between
cores even though the threads touch different variables — **false sharing**,
and it can cost an order of magnitude.

```cpp
alignas(64) std::atomic<std::size_t> head_;
alignas(64) std::atomic<std::size_t> tail_;
```

This is the single most common performance bug in hand-written lock-free
queues, and being able to name it and its fix is a reliable interview signal.

#### C.3 `pybind11` and the FFI boundary (`ROADMAP.md` Phase 3)

If you expose the book to Python for backtesting, the concepts to understand
are the GIL (release it around long C++ work), object lifetime across the
boundary, and the cost of crossing it — batch calls rather than calling per
message.

### III.x The C++ features to deliberately NOT use here

Knowing what to leave out is half of systems C++, and it is what an interviewer
probes when they ask "would you use `std::function` here?"

| Feature | Why it is wrong on this hot path |
|---|---|
| `std::shared_ptr` | Atomic refcount on every copy; scattered allocation. The pool *is* your ownership model. |
| `std::function` | Type-erased, may heap-allocate, indirect call the compiler cannot inline. Use a raw function pointer or a template parameter for the trade callback. |
| `std::map` / `unordered_map` in the loop | Node allocation, pointer chasing, rehash pauses. |
| Virtual dispatch in matching | An indirect call the compiler cannot inline. If you need genericity, use templates or CRTP — resolved at compile time. |
| Exceptions on the hot path | Unbounded cost exactly under stress. |
| RTTI / `dynamic_cast` | Same category; usually disabled alongside exceptions. |
| `iostream` in matching | Formatting cost plus potential blocking I/O. Real systems log through a ring buffer drained by another thread. |
| `std::string` for symbols | Heap allocation. ITCH symbols are fixed 8-byte fields — use `char[8]`. |

The nuance worth stating aloud: none of these are *bad*. They are excellent
defaults for application code. They are wrong **here**, for reasons specific to
this workload. An engineer who says "never use `shared_ptr`" is reciting; one
who says "not in a matching loop, because the atomic refcount is a contended
write on the hot path" is thinking.

---

## Part IV — Systems knowledge that is not C++

The C++ tells the compiler what to do. This part is about what the *machine*
does, and it is where the actual performance reasoning happens.

### IV.1 The memory hierarchy

Approximate latencies on a modern server CPU. Memorise the shape, not the
digits.

| Access | Latency | Relative |
|---|---|---|
| Register | ~0 | 1 |
| L1 cache | ~1 ns (4 cycles) | ~4 |
| L2 cache | ~4 ns | ~15 |
| L3 cache | ~15 ns (shared) | ~50 |
| Main memory (DRAM) | ~80–100 ns | ~300 |
| SSD read | ~50–100 µs | ~300,000 |
| Network round trip, same datacentre | ~100–500 µs | ~1,000,000 |

The gap between L1 and DRAM is roughly a factor of a hundred. **This single
fact explains almost every design decision in this project.** A tree traversal
that costs five cache misses is 500ns of doing nothing; an array index into a
line already in cache is effectively free. You are not optimising instruction
count — you are optimising *memory access patterns*.

### IV.2 Cache lines

Memory moves between DRAM and cache in **64-byte lines**, never individual
bytes. Touch one byte, pay for sixty-four.

Consequences that show up directly in your code:

- `sizeof(Order) == 32` means **two orders per cache line**. Traversing a FIFO
  queue whose orders happen to be adjacent in the pool costs one miss per two
  orders instead of one per order.
- The **hardware prefetcher** detects sequential access patterns and fetches
  ahead. Sequential array scans get this for free; pointer chasing does not,
  because the next address is unknown until the current load completes. This is
  the deep reason arrays beat linked structures far beyond what
  big-O suggests.
- **Struct-of-arrays vs array-of-structs.** If a hot loop only reads `price`
  from every order, an array-of-structs drags `quantity`, `next`, `prev`,
  `generation` into cache alongside it — wasted bandwidth. A struct-of-arrays
  layout (one array per field) packs sixteen prices per line. Your book uses
  AoS because most operations touch several fields of one order; know that SoA
  exists and when it wins.

### IV.3 Branch prediction

Modern CPUs speculate past branches. A correct prediction is nearly free; a
misprediction flushes the pipeline and costs roughly 15–20 cycles.

In the matching loop, the crossing test runs once per level. Predictable
branches (a loop that usually continues) cost nothing. Unpredictable ones —
data-dependent tests on random input — are expensive. Techniques worth knowing
by name: branchless selection via arithmetic or `std::min`, and `[[likely]]` /
`[[unlikely]]` attributes for genuinely lopsided branches.

Do not guess at this. Measure with `perf stat` and look at
`branch-misses`. Most "obvious" branch optimisations make things worse.

### IV.4 Why heap allocation is banned

`malloc`/`new` in the steady state usually returns in tens of nanoseconds. The
problem is the tail:

- It may take a lock (multi-threaded allocators contend).
- It may walk a free list of unpredictable length.
- It may call `mmap`/`brk` — a **syscall**, microseconds.
- A fresh page triggers a **page fault** on first touch — microseconds.
- Over time the heap fragments, and behaviour degrades unpredictably.

Every one of those is a rare event that lands, by bad luck, during a burst.
That is why the project's rule is not "allocate less" but "allocate **once, in
the constructor**, and never again." The rule is testable: run under a
`malloc` hook, or simply assert that no vector's capacity ever changes.

Related, and worth knowing for step 12: **huge pages** reduce TLB pressure for
large fixed arrays, and `mlock` prevents the OS paging your book out. Both are
standard practice in production trading systems.

### IV.5 Endianness and wire formats (step 10)

Network protocols including ITCH use **big-endian** ("network byte order"); x86
is **little-endian**. Every multi-byte integer read off the wire must be
byte-swapped.

```cpp
std::uint32_t v;
std::memcpy(&v, ptr, sizeof v);      // safe: no aliasing, no alignment issue
v = __builtin_bswap32(v);            // or std::byteswap in C++23
```

Also relevant there: `#pragma pack(1)` / `__attribute__((packed))` removes
padding so a struct matches the wire layout exactly — at the cost of
potentially misaligned members, which is why you `memcpy` fields out rather
than dereferencing them in place.

### IV.6 Concurrency concepts (step 11)

- **Data race** — two threads, same location, at least one write, no
  synchronisation. Undefined behaviour.
- **SPSC** — single producer, single consumer. The easiest lock-free case:
  exactly one thread writes `head`, exactly one writes `tail`, so no
  compare-and-swap is needed at all. This is why the parser/book split uses
  SPSC and not a general MPMC queue.
- **Lock-free vs wait-free** — lock-free guarantees *some* thread progresses;
  wait-free guarantees *every* thread progresses in bounded steps. An SPSC ring
  buffer is wait-free, which is stronger than most people assume.
- **Core pinning** — binding a thread to a core (`sched_setaffinity`) avoids
  migration, which would cost a cold cache on the new core.

---

## Part V — Tooling and engineering practice

### V.1 The compiler flags, and what each one actually catches

| Flag | Catches |
|---|---|
| `-Wall -Wextra` | The baseline. Unused variables, missing initialisers, suspicious comparisons. |
| `-Werror` | Turns every warning into a build failure. Without it, warnings accumulate and get ignored. |
| `-Wconversion` | Implicit narrowing — the silent-quantity-truncation bug. |
| `-Wshadow` | An inner declaration hiding an outer one. The classic source of "I updated the wrong variable." |
| `-Wold-style-cast` | C-style casts, which hide `const_cast` and `reinterpret_cast` behind innocuous syntax. |
| `-Wcast-align` | Casts that increase alignment requirements — the step-10 packed-struct trap. |
| `-Wpedantic` | Non-standard extensions, so the code stays portable. |
| `-Wnon-virtual-dtor` | A polymorphic base class without a virtual destructor. |

Build under **both** GCC and Clang when you can. They warn about different
things, and the union catches materially more.

### V.2 Sanitizers vs Valgrind

Not interchangeable — use both.

**AddressSanitizer + UBSan** (`-fsanitize=address,undefined`) instrument at
compile time. ~2× slowdown. Catches out-of-bounds, use-after-free, and
undefined behaviour that Valgrind cannot see (signed overflow, misaligned
access, invalid enum values). This is your fast feedback loop — run it on every
change.

**Valgrind/Memcheck** runs the unmodified binary under emulation. ~20–50×
slowdown. Catches uninitialised *reads* better than anything else, and needs no
recompilation. This is your gate before declaring a step done.

**ThreadSanitizer** (`-fsanitize=thread`) arrives at step 11 and finds data
races. It cannot be combined with ASan; build separately.

The project rule: **ASan on every change, Valgrind before every commit that
closes a step.** Zero errors, zero leaks, no exceptions.

### V.3 Debugging

**Linux (gdb)**
```sh
gdb ./build/run_tests
(gdb) run
(gdb) bt                      # backtrace at the crash
(gdb) frame 2                 # move up the stack
(gdb) p book.pool_[7]         # print an object
(gdb) watch level.total_qty   # break when this changes
```

**macOS (lldb — gdb does not work on Apple Silicon)**
```sh
lldb ./build/run_tests
(lldb) run
(lldb) bt                                        # backtrace
(lldb) frame select 2                            # move up the stack
(lldb) p book.pool_[7]                           # print an object
(lldb) watchpoint set variable level.total_qty   # break when this changes
(lldb) b test_order_book.cpp:133                 # breakpoint at a line
(lldb) c / n / s                                 # continue / next / step
```

A **watchpoint** on a variable that is drifting from its invariant is the
fastest way to find a bookkeeping bug — the debugger stops at the exact
instruction that broke it. Learn it now rather than adding print statements for
three hours.

Note for step 12: `perf` is Linux-only. On macOS use Instruments (Xcode), the
`sample` command, or run the benchmark inside a Linux container.

### V.4 Git hygiene for a portfolio project

Someone will read this repo. Commit history is part of what they read.

- One commit per logical change, with a message saying **why**, not what.
- Never commit a build directory or a binary — that is what `.gitignore` is for.
- Tag each completed step (`git tag step-2`), so a reader can see the
  progression.
- Keep `SPEC.md` in the same commit as the code that implements it. A spec that
  drifts from the code is worse than no spec.

### V.5 Benchmarking, done correctly (step 12)

Nearly every homemade benchmark is wrong. The specific ways:

1. **Reporting the mean.** Report p50, p99, p99.9, p99.99 and max. The mean of
   a heavy-tailed distribution tells you nothing about the behaviour that
   matters.
2. **The optimiser deleting your code.** If the result is unused, the
   computation is removed. Use `benchmark::DoNotOptimize` or a volatile sink.
3. **Timing with a clock too coarse or too expensive.** `std::chrono::steady_clock`
   is right for microseconds; for nanosecond-scale work use `rdtscp`, and know
   that it counts cycles, not time, and needs the invariant-TSC guarantee.
4. **Measuring a cold cache, or an unrealistically hot one.** Warm up, then
   measure — but be honest that a benchmark looping over the same 100 orders
   has a cache hit rate no production system will ever see.
5. **Ignoring the machine.** Frequency scaling, turbo, hyperthreading,
   background processes, and the OS scheduler all inject noise. Pin the thread,
   disable turbo if you can, run many iterations, and report the distribution.

A credible benchmark for this project reports: throughput (orders/sec) and the
latency distribution of `add_limit`, split by outcome (rests / partial / full
sweep), under a realistic mix — because a book where 90% of messages are
cancels behaves nothing like one where 90% are aggressive fills. Real equity
feeds are cancel-dominated; mention that when you present numbers.

---

## Part VI — Learning outcomes, step by step

For each step: what you build, what you learn, and what you can *legitimately
claim* afterward. That last column is what you say in an interview; if you
cannot say it honestly, the step is not finished.

### Step 1 — Spec, API, build, failing tests
**Learn:** specification-first design; separating interface from
implementation; strong types via `explicit`; the full warning set; writing tests
that encode requirements rather than implementation.
**Claim:** "I write the spec and the tests before the implementation, so the
tests encode requirements rather than restating what the code happens to do."

### Step 2 — Order pool, generational IDs, cancel
**Learn:** intrusive free lists; the ABA problem; how to detect stale handles
without extra storage; O(1) lookup without hashing.
**Claim:** "I used generational indices instead of a hash map, which gives O(1)
cancel with no hashing and no rehash pauses, and gets stale-ID detection for
free from the same comparison."

### Step 3 — Price ladder, best-price tracking, invariant checker
**Learn:** array-indexed structures vs trees; cache locality as a design
driver; the rescan worst case and its mitigations; invariants as an executable
oracle.
**Claim:** "I made a deliberate trade — O(1) level access and contiguous memory
in exchange for memory proportional to the tick range and an O(levels) worst-case
rescan. Here is when that is the wrong choice, and here is how a bitmap fixes
the rescan."

### Step 4 — The matching loop
**Learn:** price-time priority in code; where the sign errors live; why trades
print at the resting price; how partial fills preserve queue position.
**Claim:** "I implemented price-time priority matching with multi-level sweeps
and partial fills, and I can trace an aggressive order through the book and
tell you the price and quantity of every resulting trade."

### Step 5 — Adversarial tests, Valgrind, ASan, fuzzer
**Learn:** the difference between tests that confirm and tests that attack;
random operation generation against an invariant oracle; reading sanitizer
output.
**Claim:** "The suite is a randomised operation fuzzer checking six structural
invariants after every mutation, and the whole thing is clean under Valgrind
and ASan+UBSan." *(This is the single most differentiating claim on the list —
almost nobody does it.)*

### Step 6 — Market, IOC, FOK
**Learn:** check-then-commit vs execute-and-rollback; why atomicity forces the
two-pass design; time-in-force semantics.
**Claim:** "FOK is two-pass — a read-only feasibility scan, then execution —
because a rollback path through partially mutated book state is where the worst
bugs hide."

### Step 7 — Depth API and book checksum
**Learn:** L1/L2/L3 distinctions; designing a read API that does not expose
internals; state hashing for replay comparison.
**Claim:** "I can snapshot and checksum the entire book state, which is what
makes deterministic replay comparison possible."

### Step 8 — Pre-trade risk
**Learn:** why a control layer sits in front of the engine; sliding-window rate
limiting; kill-switch semantics; deterministic testing via injected time.
**Claim:** "I built the pre-trade risk layer separately from matching, with
position limits, a sliding-window rate limiter, and a kill switch — the layer
that exists to fail safe when the logic above it is wrong." *(Reference Knight
Capital 2012 here if asked why it matters.)*

### Step 9 — Deterministic replay
**Learn:** event sourcing; the record/replay/diff loop; why determinism is a
requirement and not a nicety.
**Claim:** "I can record a session, replay it, and diff both the trade sequence
and a checksum of final book state — the backtest-versus-production problem in
miniature."

### Step 10 — ITCH 5.0 parser
**Learn:** binary wire formats; endianness; packed structs and alignment
hazards; `memcpy`/`bit_cast` vs strict aliasing; sequence-gap detection;
zero-copy parsing.
**Claim:** "I parse a real exchange protocol against its published
specification, with gap detection on the sequence numbers, and reconstruct book
state from a live feed rather than synthetic input."

### Step 11 — SPSC ring buffer
**Learn:** the C++ memory model; acquire/release; false sharing and `alignas`;
why SPSC needs no CAS; ThreadSanitizer.
**Claim:** "The parser and the book run on separate threads over a wait-free
SPSC ring buffer with acquire/release ordering and cache-line-padded indices to
avoid false sharing."

### Step 12 — Benchmarks
**Learn:** percentile thinking; benchmark methodology and its failure modes;
`perf`; interpreting cache-miss and branch-miss counters.
**Claim:** "Here is the latency distribution — p50, p99, p99.9 — under a
cancel-heavy message mix, and here is the `perf` output showing where the time
goes." In the backtesting direction (`ROADMAP.md` §5) the claim becomes replay
throughput: events per second and time to replay a full trading day.

---

## Part VII — Self-assessment

If you cannot answer these without looking, that part of the project is not yet
yours. Revisit them after each step.

### Domain
1. Why must `best_bid < best_ask` always hold, and what has gone wrong if it
   does not?
2. A buy at 105 hits a resting ask at 103. What price does the trade print at,
   and why that one?
3. Two orders rest at the same price, sizes 5 and 5, and an aggressive order
   for 7 arrives. Exactly what happens, and why is it not 3.5 each?
4. When would price-time priority give a worse market outcome than pro-rata?
5. Why does a partial fill not lose queue position, and why does that matter
   economically?

### Design
6. Why generational indices instead of a hash map? What does it cost you?
7. When is the flat price ladder the *wrong* structure, and what would you use
   instead?
8. Your best bid level empties. What is the worst-case cost of finding the new
   best bid, and how would you make it O(1)?
9. Why is the FIFO doubly linked rather than singly?
10. Why does the cached `total_qty` exist if it can be computed by traversal,
    and what protects it from drifting?
11. Why must FOK use two passes? What breaks with execute-and-rollback?
12. Why are `next`/`prev` indices instead of pointers? Give two distinct
    reasons.

### C++
13. What is the difference between a compiler error and a linker error, and
    what does "undefined reference" mean?
14. Why is `explicit` on `Price`'s constructor load-bearing? Show the bug it
    prevents.
15. Why can `memcmp` on two structs return non-zero for logically identical
    values?
16. What is the difference between `reserve` and `resize`, and why does the
    distinction matter in this project specifically?
17. What invalidates a `std::span` you handed out, and whose responsibility is
    that?
18. What does `noexcept` buy you beyond documentation?
19. Give three distinct undefined behaviours you could plausibly write in the
    matching loop.
20. Why is `std::function` the wrong choice for the trade callback?
21. What is the difference between `memory_order_acquire` and
    `memory_order_relaxed`, and which does the ring buffer need where?

### Systems
22. Roughly how much slower is DRAM than L1, and what does that ratio imply for
    tree-vs-array?
23. What is false sharing, how would it appear in your ring buffer, and what is
    the fix?
24. Why is heap allocation banned on the hot path, given that `malloc` is
    usually fast?
25. Why report p99.9 instead of the mean?
26. Why does ITCH need byte-swapping, and why `memcpy` rather than a cast?

### Judgement
27. If asked to make this 10× faster, what would you measure first?
28. What is the biggest weakness of this design, and how would you defend the
    choice anyway?
29. What did you deliberately *not* build, and why was that the right call?

Question 28 is the one that separates candidates. Every design has a weakness.
Someone who names theirs before you do has actually thought about it.

---

## Part VIII — Reading

**C++, in the order that helps here**
- Scott Meyers, *Effective Modern C++* — the single best return on time for
  C++11/14 idioms. Items on `noexcept`, move semantics, and `std::move` are
  directly relevant.
- Nicolai Josuttis, *C++17 - The Complete Guide* — for `optional`, structured
  bindings, and the library additions this project uses.
- cppreference.com — the reference. Not a tutorial; learn to read it anyway.
- The C++ Core Guidelines — argumentative in places, but the rationale sections
  are excellent.

**Systems**
- Bryant & O'Hallaron, *Computer Systems: A Programmer's Perspective* —
  chapters 3 (machine code), 6 (memory hierarchy), and 5 (optimisation) are
  the relevant ones.
- Ulrich Drepper, *What Every Programmer Should Know About Memory* — long,
  free, dated in details, still the best treatment of caches.
- Anthony Williams, *C++ Concurrency in Action* — the memory-model chapters are
  the clearest published explanation. Read before step 11.

**Domain**
- NASDAQ TotalView-ITCH 5.0 specification — the actual protocol document for
  step 10. Read it as an exercise in reading specs, which is a skill.
- Larry Harris, *Trading and Exchanges* — the standard reference on market
  microstructure. Chapters on order types and priority rules directly cover
  Part I here.
- Sinclair, *Volatility Trading*, or Aldridge, *High-Frequency Trading* — only
  if you want the trading side rather than the systems side.

**Practice**
- Read a real open-source matching engine after finishing step 4, not before.
  Reading one first robs you of the design decisions; reading one after lets
  you compare your choices against theirs, which is where the learning is.

---

## Appendix — Glossary

| Term | Meaning |
|---|---|
| **ABA problem** | A value is read, changes to B and back to A; a naive check thinks nothing happened. Solved here by generation counters. |
| **Aggressive / marketable** | An order that crosses on arrival and takes liquidity. |
| **Ask / offer** | A sell order, or its price. |
| **Bid** | A buy order, or its price. |
| **CLOB** | Central limit order book. |
| **Crossed book** | best_bid >= best_ask. Always a bug. |
| **Depth** | Aggregate resting quantity, by price level. |
| **FOK** | Fill-or-kill: complete immediate execution, or nothing. |
| **IOC** | Immediate-or-cancel: execute what you can, cancel the rest. |
| **Intrusive** | A data structure whose links are stored inside the elements. |
| **ITCH** | NASDAQ's binary market-data protocol. |
| **L1 / L2 / L3 (market data)** | Top of book / per-price aggregates / every individual order. |
| **Maker / taker** | Provider of resting liquidity / consumer of it. |
| **Mid price** | (best_bid + best_ask) / 2. |
| **OUCH** | NASDAQ's binary order-entry protocol; the counterpart to ITCH. |
| **Passive** | An order that rests rather than crossing. |
| **Price improvement** | Executing better than your limit. |
| **Pro-rata** | Allocation proportional to resting size rather than by arrival time. |
| **Resting** | Sitting in the book, awaiting a counterparty. |
| **SPSC** | Single producer, single consumer. |
| **Spread** | best_ask - best_bid. |
| **Tick** | The minimum price increment; the unit prices are counted in. |
| **Time in force** | How long an order remains active (DAY, GTC, IOC, FOK). |
| **Top of book** | The best bid and best ask. |
