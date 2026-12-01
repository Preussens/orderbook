# Roadmap

Where this project is going: from a single-instrument matching engine to a
**market replay and queue-aware backtesting workbench** for market
microstructure research.

The step ladder in `README.md` and the per-step procedure in
`docs/PLAYBOOK.md` still apply to the engine itself. This document covers the
direction beyond that and how the original steps are re-scoped to serve it.
Where this document and the playbook disagree, this document wins (see §7).

*Last reviewed: 2026-12-02, against the engine at `v1.1`.*

---

## 1. Vision

Most backtesters assume a limit order fills the moment price touches it. In
reality it joins the back of a queue. This engine already models exact FIFO
priority at every price level, so it can answer questions naive backtests get
wrong:

- Would my passive order actually have filled, or did price touch and leave?
- How much of a strategy's apparent edge is adverse selection — getting filled
  precisely when price is about to move against you?
- What survives once latency, fees and rebates are included?

**Target pitch:**

> A C++ order-book engine that reconstructs NASDAQ ITCH data, exposed to
> Python, with a queue-position-aware backtester. Used to show that a naive
> backtest of strategy X overstates P&L by N% once queue position and adverse
> selection are modelled.

---

## 2. Current status

| # | Step | Status |
|---|---|---|
| 1 | Spec, API, build system, failing test suite | done |
| 2 | Order pool: slot allocation, generational IDs, cancel | done |
| 3 | Price ladder: resting orders, best-price tracking, invariant checker | done |
| 4 | Matching loop: crossing, partial fills, FIFO, multi-level sweeps | done |
| 5 | Adversarial tests, sanitizers, model-based differential fuzzer | done (`v1.0`) |
| 6 | Order types: market, IOC, FOK | done (`v1.1`) |
| 7 | Depth API (L1/L2) and a book-state checksum | **next** |

Milestone M2 ("it's trustworthy") is shipped as `v1.0`; step 6 brought the
engine and `SPEC.md` to `v1.1`. Everything below builds on a verified engine.

What the engine offers today (`include/ob/order_book.hpp`): `submit`,
`add_limit`, `cancel`, `best_bid`/`best_ask`, `quantity_at`,
`resting_order_count`, `trades`/`clear_trades`, `check_invariants`. No depth
walk, no checksum, no `reduce`, no timestamps, and no way to insert an order
without matching it.

---

## 3. Phases

### Phase 0 — A trustworthy engine (steps 1–7)

Steps 1–6 are done: matching, a model-based differential fuzzer, sanitizers,
and market/IOC/FOK order types. Remaining:

- Step 7: depth API (L1/L2) and a book-state checksum, as specified in
  `docs/PLAYBOOK.md`. Phase 1 strategies, the snapshot export (Phase 3) and
  the UI (Phase 6) all depend on it. Two decisions to make in `SPEC.md` first:
  - **`order_count` per level.** `PriceLevel` does not store one, and its size
    is locked at 16 bytes by a `static_assert`. Either add a counter (24 bytes
    with padding, so update the assert, the README memory figures and
    GUIDE II.3) or count by walking the queue (O(orders) per level).
  - **What the checksum covers.** The playbook's checksum hashes levels only
    (price, quantity, count). That cannot tell two books with the same levels
    but a different FIFO order apart, and FIFO order is exactly what a
    queue-aware backtester relies on. Add a second, per-order (L3) checksum
    that hashes each queue in order, for replay validation.

Keep the fuzzer running against every engine change below — `reduce()`,
the non-matching insert, multi-symbol books and a sparse ladder all touch the
invariants. Each needs a matching operation in `tests/ref_book.hpp`.

### Phase 1 — First backtest on synthetic flow (absorbs steps 8 and 9)

Get an end-to-end backtest working long before the ITCH parser exists.

- **Synthetic event source:** a zero-intelligence market — Poisson arrivals of
  limit orders near mid, random cancels, occasional marketable orders. Seeded
  with the fuzzer's SplitMix64 so every run reproduces on every machine.
- **Simulator** (`src/backtest/`):
  - owns the clock and the `OrderBook` (the engine has no notion of time;
    timestamps live entirely in the simulator);
  - holds strategy orders *and cancels* in flight for a configurable latency
    before they reach the book;
  - recognises its own fills by matching `Trade` `buy_id`/`sell_id` against the
    set of ids it submitted;
  - tracks position, cash, fees;
  - enforces position and inventory limits before an order enters the latency
    queue (re-scoped step 8: the playbook's `RiskGate` with caller-supplied
    timestamps; a kill switch is still useful for runaway strategies).
- **Strategy interface:** `on_book(const OrderBook&, ts)`, `on_fill(fill)`,
  `on_timer(ts)`; strategies act only through the simulator's `submit()` /
  `cancel()`. Pass the book by `const&` so a strategy cannot bypass the
  latency queue by calling the book directly.
- **Deterministic replay** (re-scoped step 9): record the event stream and
  strategy actions, replay them into a fresh simulator, and assert identical
  fills and an identical final checksum. This is the backtester's regression
  test.
- **Output:** `fills.csv`, `pnl.csv`, analysed in pandas.
- `make backtest` target.

In this mode every order — market and strategy — goes through the real
matching engine, so strategy orders sit in genuine FIFO queues.

**Exit criterion:** the execution benchmark strategy (Phase 5, #1) runs and
produces sane implementation-shortfall numbers, and a recorded run replays
bit-identically.

### Phase 2 — Real market data: ITCH 5.0 replay (step 10, now central)

Three layers, each testable on its own:

1. **Framer.** Memory-map the file; each message is prefixed by a 2-byte
   big-endian length. Count messages by type. The final offset must land
   exactly at end-of-file.
2. **Decoder.** Common header: type (1), stock locate (2), tracking (2),
   timestamp (6, ns since midnight). Priority message types (sizes include the
   type byte, exclude the length prefix):

   | Type | Meaning | Size |
   |---|---|---|
   | `R` | Stock directory (symbol → locate code) | 39 |
   | `H` | Stock trading action (halt / resume) | 25 |
   | `A` | Add order | 36 |
   | `F` | Add order with MPID | 40 |
   | `E` | Order executed | 31 |
   | `C` | Order executed with price | 36 |
   | `X` | Order cancel (partial) | 23 |
   | `D` | Order delete | 19 |
   | `U` | Order replace | 35 |
   | `P` | Trade, non-displayed order | 44 |
   | `Q` | Cross trade (open / close) | 40 |

   `P` and `Q` do not touch the visible book, but Phase 3 needs them for trade
   sign and volume, and Phase 4 needs to know they did *not* deplete a visible
   queue. Read fields with `memcpy` + byte-swap. Never `reinterpret_cast` a
   struct onto the buffer.
3. **Book adapter.**
   - ITCH is a post-match feed: `E`/`C` mean a resting order was filled by the
     exchange. Do not route these through the matching loop.
   - Adds must not go through the matching loop either. Today every add path
     (`submit`, `add_limit`) matches, so an add that appears to cross —
     possible around halts and the opening/closing cross — would print
     phantom trades. See the non-matching insert below.
   - Side table: ITCH order reference (u64) → `OrderId`, as a fixed-capacity
     open-addressing hash map.
   - `U` = delete old ref + add new ref (loses queue priority, correctly).
   - Filter to one symbol via its locate code. Locate codes are assigned per
     day, so rebuild the symbol → locate map from each file's `R` messages.

**Engine changes this requires** (spec them in `SPEC.md` first; each is a
`v1.x` bump):

- `reduce(OrderId, qty)` — partial reduction for `E`, `C`, `X`, keeping queue
  position; reducing to zero removes the order. `D` is the existing `cancel()`.
- A non-matching insert (e.g. `rest(side, price, qty, out_id)`) that appends
  to the queue without crossing. Decide in the spec what happens to invariant
  I1 (no crossed book) when the feed itself is crossed: reject and count, or
  allow it in a flagged "feed mode".
- Prices: ITCH uses 4 implied decimals ($150.25 → `1502500`). Divide by 100 to
  work in cents, and size the tick range per symbol. Check the remainder:
  stocks under $1 quote in sub-pennies, so a non-zero remainder must be
  rejected and counted, not silently truncated.
- Multi-symbol: one book per locate code. `OrderBook` is neither copyable nor
  movable, so hold the books by `std::unique_ptr`.
- Wider price ranges: a sparse or re-centring ladder for volatile names.

**Validation:**

- The binary file has no sequence numbers (those live in MoldUDP64 packet
  headers), so the playbook's "detect sequence gaps" (10d) does not apply to
  file replay. Instead, check monotonic timestamps and that no `E`/`C`/`X`/`D`/`U`
  refers to an unknown ref after the opening.
- Reconstruct one symbol for one day and compare the closing book against an
  independent reference.

**Data:** NASDAQ publishes free sample ITCH files (a few days). LOBSTER sells
academic data. Crypto exchange WebSocket feeds are free but price-level only
(L2), not order-level (L3).

### Phase 3 — Python bindings and microstructure features

- **pybind11** wrapper: `for snap in ob.replay(file, symbol="AAPL"): ...`
  Release the GIL during replay and batch across the boundary (GUIDE C.3).
- Per-event snapshot export (top N levels) to Parquet/CSV.
- Features: mid, microprice, spread, depth, order flow imbalance (OFI), queue
  depletion rates, trade sign.
- Reproduce the OFI → short-horizon price change result
  (Cont, Kukanov & Stoikov, 2014) as a validation of the whole pipeline.

**Dependency policy:** the C++ engine stays dependency-free (`git clone &&
make test` remains the whole setup). pybind11, Parquet and pandas live only in
the Python layer, behind their own build target.

### Phase 4 — Queue-aware backtester on real data (shadow orders)

On replayed ITCH, the real market has already happened: an `E` names the
specific order the exchange filled, not yours. Strategy orders therefore become
**shadow orders**:

- On submission, record the volume queued ahead at that price
  (`quantity_at()` at the moment the order arrives, after latency).
- Executions and cancels at that price reduce the queue-ahead counter.
  Cancels of orders that joined *behind* the shadow order must not; that needs
  the L3 view, not just the level total. `P` executions (hidden liquidity)
  never reduce it.
- Fill when queue-ahead reaches zero and further executions occur.
- Marketable shadow orders fill against the visible book at the time they
  arrive (after latency).

The simulator gains a second fill mode; the `EventSource` and `Strategy`
interfaces stay the same as in Phase 1. Also run every strategy with a naive
touch-fill model and **report the gap** — that gap is the headline result.

### Phase 5 — Strategies

In order of difficulty:

1. **Execution benchmark** — buy N shares over T minutes: aggressive vs passive
   vs hybrid. Metric: implementation shortfall vs arrival mid. No signal
   required; tests the fill model in isolation. *Build first.*
2. **Market making** — quote both sides, inventory limits, then
   Avellaneda–Stoikov-style skew. Metrics: spread captured − adverse selection
   (mid move at 1s/10s/60s after each fill) − fees; inventory distribution.
   *The headline demo.*
3. **OFI signal** — trade on order flow imbalance. Likely result: real signal,
   smaller than the spread. That is a legitimate finding.
4. **Queue-position strategy** — join early, cancel when queue-ahead or adverse
   flow is unfavourable. Only testable with this engine.

### Phase 6 — Research workbench UI

A browser front end over the Python layer for exploring runs. Proof of concept
views:

- **Replay view** — L2 ladder, price chart with strategy fills, event stream,
  scrubbable timeline.
- **Backtest results** — equity curve (queue-aware vs naive), P&L
  attribution, fill rate, inventory, adverse-selection markouts.
- **Run comparison** — the same strategy across latency settings and symbols.

---

## 4. Backtesting rules

| Pitfall | Rule |
|---|---|
| Look-ahead | Strategies see events only up to the current timestamp, via callback. Never the whole day. |
| Zero latency | Configurable submission latency. Report results at 0, 50 µs and 1 ms. An edge that exists only at zero is not real. |
| Touch = fill | Queue-aware fills by default; naive mode only for comparison. |
| Own market impact | In replay mode, aggressive shadow orders take liquidity that real traders took. State this approximation in the README. |
| Fees and rebates | Model them using the NASDAQ fee schedule in force on the data's date, not today's. Historically roughly $0.003/share take and ~$0.002/share rebate; the SEC's 2024 Rule 610 amendments lower the access-fee cap for stocks ≥ $1, so check which regime applies. For market making the rebate can be the whole edge. |
| Overfitting | Tune on some days, report on untouched days. Disclose how few days the free data covers. |
| One symbol | Test at least one liquid and one thinner name. |

Known limitation: even with order-level data, queue modelling assumes your
order does not change anyone else's behaviour. Say so explicitly.

---

## 5. Re-scoped original steps

| Original step | In the workbench direction | Where |
|---|---|---|
| 6 Order types (market/IOC/FOK) | Done (`v1.1`) — strategies use them. | — |
| 7 Depth API + checksum | Next — strategies, snapshot export and UI depend on it. Add an L3 checksum. | Phase 0 |
| 8 Pre-trade risk | Becomes backtester position/inventory limits. | Phase 1 |
| 9 Replay harness | Becomes the simulator's record/replay regression test; ITCH file replay is step 10. | Phase 1 |
| 10 ITCH parser | Central. | Phase 2 |
| 11 SPSC ring buffer | Optional. Offline replay does not need two threads. | — |
| 12 Latency benchmark | Measure replay throughput (events/s, time to replay a full day) instead of tail latency. | After Phase 2 |

Milestones change with it. The playbook's M3 ("it's an exchange", steps 6–9)
and M4 ("it's a system", steps 10–12) are replaced by the phases above; the
equivalent claims are "first synthetic backtest" (end of Phase 1) and
"naive-vs-queue-aware result on real data" (end of Phase 4).

---

## 6. Order of work

1. Step 7 (depth API + L2/L3 checksum). Steps 1–6 are done (`v1.0`, `v1.1`).
2. Synthetic flow generator → simulator (with risk limits) → execution
   benchmark → first CSV results → record/replay regression test.
3. Market making on synthetic flow.
4. `reduce()` + non-matching insert in the engine and the reference model →
   ITCH framer → decoder → adapter → one-day reconstruction validated.
5. Replay throughput benchmark (re-scoped step 12), so the README can carry a
   measured number.
6. pybind11 bindings → feature export → OFI reproduction.
7. Shadow-order fill mode → re-run strategies on real data → naive-vs-queue-aware
   comparison.
8. Workbench UI.
9. Finishing: README with headline result and assumptions, `make demo`,
   GUIDE.md Part VII (29 questions) answered, write-up.

If time compresses: never cut the naive-vs-queue-aware comparison.
Cut the UI, the OFI strategy, and multi-symbol support first.

---

## 7. Consistency with other documents

As of the 2026-12-02 review, `README.md`, `docs/PLAYBOOK.md` and
`docs/GUIDE.md` point here for the re-scoped steps 8–12 and the post-M2
milestones; the playbook's step 7, 10c, 10d and 12 carry notes matching this
document. When a phase changes the plan, update those pointers in the same
change.
