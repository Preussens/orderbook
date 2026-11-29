# Order Book — Behavioural Specification

Version 1.1. This document is the contract. Code that disagrees with this
document is wrong; if the document is wrong, change the document first, then
the code.

---

## 1. Scope

A single-instrument, single-threaded, price-time-priority limit order book with
an integrated matching engine.

**In scope for v1.1:** limit and market orders; GTC, IOC and FOK time in
force; cancellation, matching, trade reporting, top-of-book queries.

**Explicitly out of scope for v1.1** (later steps): order modification, stop
orders, iceberg orders, self-trade prevention, pre-trade risk, persistence,
multithreading, market-data parsing.

---

## 2. Value model

### 2.1 Prices

Prices are **integer tick counts**, never floating point. The book is
constructed with an inclusive tick range `[min_price, max_price]`. A price
outside that range is rejected, never clamped.

The range must satisfy `min_price <= max_price` and `max_price - min_price < 2^24`
— the flat ladder allocates per tick, so a wider range is the wrong structure
(see §7). A book constructed with any other range has no price levels and
rejects every price with `PriceOutOfRange`.

Rationale: floating-point price arithmetic silently breaks equality
comparison, and price equality is the thing a book is built on.

### 2.2 Quantities

Quantities are unsigned 32-bit integers. A quantity of zero is invalid on
submission. A resting order's quantity is strictly positive at all times; an
order whose quantity reaches zero is removed from the book in the same
operation that decremented it.

### 2.3 Order identifiers

An `OrderId` is an opaque 64-bit value composed of a 32-bit **slot index** into
the order pool and a 32-bit **generation counter**:

```
OrderId = (generation << 32) | slot
```

The generation for a slot increments every time that slot is released. This
gives two properties:

1. Cancel is O(1) — the slot index is a direct array index, no hash map.
2. A stale `OrderId` (referring to an order already filled or cancelled) is
   detected by generation mismatch, and rejected rather than silently acting
   on whichever order now occupies that slot.

A default-constructed `OrderId` is invalid and refers to nothing.

---

## 3. Invariants

These must hold after **every** public operation. The test suite asserts them
after every mutation.

- **I1 — No crossed book.** If both sides are non-empty,
  `best_bid < best_ask`. A book where the best bid is greater than or equal to
  the best ask means the matching loop exited early and is a hard bug.
- **I2 — No empty levels.** A price level marked occupied has at least one
  resting order and a strictly positive aggregate quantity.
- **I3 — Best-price accuracy.** `best_bid` is the highest occupied bid level;
  `best_ask` is the lowest occupied ask level. Both are absent iff that side is
  empty.
- **I4 — Level quantity consistency.** A level's cached aggregate quantity
  equals the sum of the quantities of the orders resting at it.
- **I5 — Pool accounting.** `orders_in_book + free_slots == pool_capacity`.
- **I6 — FIFO integrity.** Each level's queue is a well-formed doubly linked
  list: traversing forward from head reaches tail, backward from tail reaches
  head, and both traversals visit the same orders in reverse order of each
  other.

---

## 4. Operations

### 4.1 `submit(request) -> (Status, OrderId)`

A request carries a side, an order type, a time in force, a price and a
quantity. The **order type** says what price the order may trade at; the
**time in force** says what happens to the part that does not fill at once.

| Order type | May trade at |
|---|---|
| `Limit` | its own price or better |
| `Market` | any price within `market_band_ticks` of the best opposing price at the moment it arrives, clamped to `[min_price, max_price]`. Its `price` field is ignored. |

| Time in force | The part that does not fill at once |
|---|---|
| `GTC` | rests at the order's limit price. Limit orders only. |
| `IOC` | is cancelled. If nothing at all would fill, the order is refused. |
| `FOK` | does not exist: unless the whole quantity can fill at once, the order is refused. |

`add_limit(side, price, quantity)` is exactly `submit` with `Limit` and `GTC`.

**Checked in this order:**

| Condition | Status returned |
|---|---|
| `quantity == 0` | `ZeroQuantity` |
| `Market` with `GTC` — a market order never rests | `InvalidOrder` |
| `Limit` with `price` outside `[min_price, max_price]` | `PriceOutOfRange` |
| order pool has no free slot | `PoolExhausted` |
| `Market` with an empty opposing side | `Unfillable` |
| `IOC` whose limit crosses nothing | `Unfillable` |
| `FOK` whose full quantity is not available within its limit | `Unfillable` |
| `FOK` whose fill would not fit in the trade buffer | `TradeBufferFull` |
| a crossing order arriving at a full trade buffer | `TradeBufferFull` |

On any rejection the book is **completely unmodified** and the returned
`OrderId` is invalid. A rejected order is indistinguishable from one that was
never sent: it takes no slot and spends no generation, so the next id issued is
the same either way.

The pool check applies to every incoming order, including one that would fully
fill and never rest: the incoming order is assigned its slot — and therefore its
`OrderId` — before it matches, because the trades it produces must carry that id.
A pool whose every slot holds a resting order therefore rejects even an order
that would only remove liquidity.

**FOK is check-then-commit.** A read-only first pass walks the opposing side,
best level first, adding up the quantity available within the order's limit and
counting the trades that taking it would print. The order executes only if that
pass says the whole quantity fits — in the book and in the trade buffer — and
the execution is then the ordinary crossing loop. There is never a partial fill
to roll back.

**The market band is anchored at arrival.** It is measured from the best
opposing price when the order arrives and does not move as the sweep goes
deeper, or a market order could creep away one band at a time.

**Matching (the crossing loop):**

An incoming buy crosses a resting ask when `limit >= ask_price`. An incoming
sell crosses a resting bid when `limit <= bid_price`. For a `Limit` order the
limit is its price; for a `Market` order it is the edge of its band.

While the incoming order has remaining quantity and the best opposing level
crosses:

1. Take the order at the **head** of that level's FIFO queue — earliest
   arrival, regardless of quantity.
2. `fill = min(incoming_remaining, resting_remaining)`.
3. Emit a trade at the **resting order's price**, not the incoming price. The
   resting order set the terms; the incoming order accepted them. Price
   improvement accrues to the aggressor.
4. Decrement both. If the resting order reaches zero, remove it from the queue
   and release its pool slot (incrementing its generation).
5. When a level empties, advance to the next-best opposing level and continue.

**Residual:** for `GTC`, any quantity remaining after the loop rests at the
incoming order's limit price and joins the **back** of that level's queue. For
`IOC` it is cancelled; for `FOK` there is none. An order that does not rest has
its slot released before returning — but the `OrderId` returned is still the one
it was assigned, so the caller can match it against the emitted trades.

### 4.2 `cancel(order_id) -> Status`

| Condition | Status returned |
|---|---|
| slot index out of range | `UnknownOrder` |
| slot not currently in use | `UnknownOrder` |
| generation mismatch | `UnknownOrder` |
| otherwise | `Ok` |

Cancelling removes the order from its level's FIFO queue, decrements the
level's aggregate quantity, releases the pool slot (incrementing generation),
and — if that level is now empty **and** was the best on its side — rescans for
the new best price on that side.

Cancelling never emits a trade. Cancelling an already-cancelled or fully-filled
order returns `UnknownOrder`, never `Ok`.

### 4.3 Queries

- `best_bid()` / `best_ask()` — absent when that side is empty.
- `quantity_at(side, price)` — aggregate resting quantity at one price; zero
  for an empty or out-of-range price rather than an error. A level's internal
  total is 64-bit and exact; if it exceeds the largest `Quantity`
  (2^32 − 1), `quantity_at` saturates at that value.
- `trades()` — trades emitted since the last `clear_trades()`, in emission
  order.

---

## 5. Trade records

Each trade carries: the buy-side `OrderId`, the sell-side `OrderId`, the
execution `Price`, the filled `Quantity`, and a monotonically increasing
sequence number starting at 1.

A single incoming order may produce many trades. The trade buffer has a fixed
capacity; if it fills mid-match — possible for `GTC` and `IOC`, never for
`FOK`, whose fit is decided before it executes — matching stops and
`TradeBufferFull` is returned, with the book left in a consistent state (the
fills already emitted stand — they really happened).

The unfilled remainder of the incoming order is discarded rather than rested —
resting it could cross the book, since matching stopped for lack of buffer space
rather than because prices stopped crossing — and the returned `OrderId` is
invalid. If the buffer is already full when a crossing order arrives, the order
is rejected with `TradeBufferFull` before anything is modified — no trade, no
slot, no change to any id that will be issued later.

---

## 6. Non-functional requirements

- **No heap allocation after construction.** All storage is reserved in the
  constructor. Nothing on the add/cancel/match path allocates.
- **No exceptions on the hot path.** Errors are returned as `Status` values.
  `submit`, `add_limit` and `cancel` are `[[nodiscard]]` so a dropped error is a
  compile error, not a silent bug.
- **Compiles clean** under `-std=c++20 -Wall -Wextra -Werror -Wpedantic
  -Wshadow -Wconversion -Wnon-virtual-dtor`.
- **Valgrind clean** — zero errors, zero leaks, zero uninitialised reads.

---

## 7. Deliberate design trade-offs

| Decision | Alternative | Why this one |
|---|---|---|
| Price levels as a flat array indexed by tick offset | Red-black tree / `std::map` | O(1) level access and contiguous memory. Cost: memory proportional to the tick range, and best-price rescan is O(levels) worst case. Correct choice for a dense book with a bounded range; wrong choice for a sparse book spanning millions of ticks. |
| Generational slot indices | Hash map from `OrderId` to order | O(1) with no hashing, no rehash pauses, no pointer chasing — and stale-ID detection comes free. Cost: pool capacity is fixed at construction. |
| Intrusive doubly linked FIFO via array indices | Pointers, or `std::list` per level | Indices are 4 bytes instead of 8, survive reallocation, and keep every order in one contiguous array. `std::list` would allocate per node on the hot path. |
| Trade at the resting price | Trade at the incoming price | Matches real exchange semantics: the passive order's price is the executed price. |
| FOK as check-then-commit | Execute, then roll back on a shortfall | An undo path through partially mutated book state is rarely exercised, and when it is wrong it corrupts the book for good. A read-only first pass costs one extra walk of the levels the order would consume and cannot leave the book half-changed. The pass is a `const` member function, so the compiler — not discipline — guarantees it mutates nothing. |
| Market band measured from the best price at arrival | Re-measured at every level | Re-anchoring lets a market order walk arbitrarily far, one band at a time, through a thin book. Anchoring once bounds the worst trade an order can print. |
