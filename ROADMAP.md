# Roadmap

Where this project is going: from a single-instrument matching engine to a
**market replay and queue-aware backtesting workbench** for market
microstructure research.

The step ladder in `README.md` and the per-step procedure in
`docs/PLAYBOOK.md` still apply to the engine itself. This document covers the
direction beyond that and how the original steps are re-scoped to serve it.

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
| 6 | Order types: market, IOC, FOK | done |
| 7 | Depth API (L1/L2) and a book-state checksum | **next** |

Milestone M2 ("it's trustworthy") is shipped as `v1.0`. Everything below
builds on a verified engine.

---

## 3. Phases

### Phase 0 — A trustworthy engine (steps 1–7)

Steps 1–6 are done: matching, a model-based differential fuzzer, sanitizers,
and market/IOC/FOK order types. Remaining:

- Step 7: depth API (L1/L2) and a book-state checksum. The snapshot export
  (Phase 3) and the UI (Phase 6) both depend on it.

Keep the fuzzer running against every engine change below — `reduce()`,
multi-symbol books and a sparse ladder all touch the invariants.

### Phase 1 — First backtest on synthetic flow

Get an end-to-end backtest working long before the ITCH parser exists.

- **Synthetic event source:** a zero-intelligence market — Poisson arrivals of
  limit orders near mid, random cancels, occasional marketable orders.
- **Simulator** (`src/backtest/`):
  - owns the clock and the `OrderBook`;
  - holds strategy orders in flight for a configurable latency before they
    reach the book;
  - recognises its own fills by matching `Trade` buy/sell ids against the set of
    ids it submitted;
  - tracks position, cash, fees.
- **Strategy interface:** `on_book(book, ts)`, `on_fill(fill)`,
  `on_timer(ts)`; strategies act only through `submit()` / `cancel()`.
- **Output:** `fills.csv`, `pnl.csv`, analysed in pandas.
- `make backtest` target.

In this mode every order — market and strategy — goes through the real
matching engine, so strategy orders sit in genuine FIFO queues.

**Exit criterion:** the execution benchmark strategy (Phase 5, #1) runs and
produces sane implementation-shortfall numbers.

### Phase 2 — Real market data: ITCH 5.0 replay (steps 9–10, now central)

Three layers, each testable on its own:

1. **Framer.** Memory-map the file; each message is prefixed by a 2-byte
   big-endian length. Count messages by type. The final offset must land
   exactly at end-of-file.
2. **Decoder.** Common header: type (1), stock locate (2), tracking (2),
   timestamp (6, ns since midnight). Priority message types:

   | Type | Meaning | Size |
   |---|---|---|
   | `R` | Stock directory (symbol → locate code) | 39 |
   | `A` | Add order | 36 |
   | `F` | Add order with MPID | 40 |
   | `E` | Order executed | 31 |
   | `C` | Order executed with price | 36 |
   | `X` | Order cancel (partial) | 23 |
   | `D` | Order delete | 19 |
   | `U` | Order replace | 35 |

   Read fields with `memcpy` + byte-swap. Never `reinterpret_cast` a struct
   onto the buffer.
3. **Book adapter.**
   - ITCH is a post-match feed: adds never cross; `E`/`C` mean a resting order
     was filled by the exchange. Do not route these through the matching loop.
   - Side table: ITCH order reference (u64) → `OrderId`, as a fixed-capacity
     open-addressing hash map.
   - `U` = delete old ref + add new ref (loses queue priority, correctly).
   - Filter to one symbol via its locate code.

**Engine changes this requires** (spec them in `SPEC.md` first):

- `reduce(OrderId, qty)` — partial reduction for `E`, `C`, `X`.
- Prices: ITCH uses 4 implied decimals ($150.25 → `1502500`). Divide by 100 to
  work in cents, and size the tick range per symbol.
- Multi-symbol: one book per locate code.
- Wider price ranges: a sparse or re-centring ladder for volatile names.

**Validation:**

- The binary file has no sequence numbers (those live in MoldUDP64 packet
  headers). Check monotonic timestamps and that no `E`/`X`/`D` refers to an
  unknown ref after the opening.
- Reconstruct one symbol for one day and compare the closing book against an
  independent reference.

**Data:** NASDAQ publishes free sample ITCH files (a few days). LOBSTER sells
academic data. Crypto exchange WebSocket feeds are free but price-level only
(L2), not order-level (L3).

### Phase 3 — Python bindings and microstructure features

- **pybind11** wrapper: `for snap in ob.replay(file, symbol="AAPL"): ...`
- Per-event snapshot export (top N levels) to Parquet/CSV.
- Features: mid, microprice, spread, depth, order flow imbalance (OFI), queue
  depletion rates, trade sign.
- Reproduce the OFI → short-horizon price change result
  (Cont, Kukanov & Stoikov, 2014) as a validation of the whole pipeline.

### Phase 4 — Queue-aware backtester on real data (shadow orders)

On replayed ITCH, the real market has already happened: an `E` names the
specific order the exchange filled, not yours. Strategy orders therefore become
**shadow orders**:

- On submission, record the volume queued ahead at that price.
- Executions and cancels at that price reduce the queue-ahead counter.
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
| Fees and rebates | Model them (roughly $0.003/share take, ~$0.002/share rebate on NASDAQ). For market making the rebate can be the whole edge. |
| Overfitting | Tune on some days, report on untouched days. Disclose how few days the free data covers. |
| One symbol | Test at least one liquid and one thinner name. |

Known limitation: even with order-level data, queue modelling assumes your
order does not change anyone else's behaviour. Say so explicitly.

---

## 5. Re-scoped original steps

| Original step | In the workbench direction |
|---|---|
| 6 Order types (market/IOC/FOK) | Done — strategies use them. |
| 7 Depth API + checksum | Next — the snapshot export and UI depend on it. |
| 8 Pre-trade risk | Becomes backtester position/inventory limits. |
| 9 Replay harness | Central (Phase 2). |
| 10 ITCH parser | Central (Phase 2). |
| 11 SPSC ring buffer | Optional. Offline replay does not need two threads. |
| 12 Latency benchmark | Measure replay throughput (events/s, time to replay a full day) instead of tail latency. |

---

## 6. Order of work

1. Step 7 (depth API + checksum). Steps 1–6 and M2 (`v1.0`) are done.
2. Synthetic flow generator → simulator → execution benchmark → first CSV
   results.
3. Market making on synthetic flow.
4. ITCH framer → decoder → adapter (+ `reduce()`) → one-day reconstruction
   validated.
5. pybind11 bindings → feature export → OFI reproduction.
6. Shadow-order fill mode → re-run strategies on real data → naive-vs-queue-aware
   comparison.
7. Workbench UI.
8. Finishing: README with headline result and assumptions, `make demo`,
   GUIDE.md Part VII answered, write-up.

If time compresses: never cut the naive-vs-queue-aware comparison.
Cut the UI, the OFI strategy, and multi-symbol support first.
