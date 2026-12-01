# The Playbook — How to Actually Finish This

*`SPEC.md` says what to build. `docs/GUIDE.md` explains why. This file is the
operating procedure: what you do, in what order, on what schedule, and how you
know a step is finished.*

---

## 0. Day zero — get the environment right once

Do this in one sitting. Every hour spent on toolchain friction later comes out
of your build time.

### 0.1 Toolchain

Pick your platform. Run the verification line at the end of each block before
moving on.

**macOS (Apple Silicon)**

`apt` is Debian/Ubuntu's package manager and does not exist on macOS. Homebrew
is the equivalent. You already have a working C++20 compiler — Apple clang
ships with the Command Line Tools — so the only things missing are a second
compiler and the profiling tools.

```sh
# 1. Command Line Tools (you already have these if clang++ answered)
xcode-select --install          # harmless if already installed

# 2. Homebrew, if `brew --version` fails. See https://brew.sh
/bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
# then follow the "Next steps" it prints to put brew on your PATH

# 3. A real GNU compiler, for the two-compiler cross-check
brew install gcc                # gives g++-14 (or similar), NOT plain `g++`

# verify
clang++ --version               # Apple clang 15+ is fine for C++20
g++-14 --version                # the Homebrew GNU one
make --version
git --version
```

Three macOS facts that matter, and that the Linux instructions get wrong:

- **`g++` on macOS is Apple clang**, not GCC. `g++ --version` printing "Apple
  clang" is correct and expected, not a misconfiguration. Homebrew's real GCC
  is deliberately named `g++-14` so it does not shadow it.
- **Valgrind does not work on Apple Silicon.** Not "is awkward" — there is no
  working arm64 port. See 0.1a below for what replaces it.
- **`gdb` does not work well on Apple Silicon** either. Use `lldb`, which ships
  with the Command Line Tools and is the better debugger on this platform
  anyway.

**Linux / WSL2**

```sh
sudo apt update
sudo apt install -y build-essential g++ clang gdb valgrind git make
g++ --version                   # need 11+ for full C++20
valgrind --version
```

**Windows** — use WSL2 with Ubuntu and follow the Linux block. Do not use MSVC
for this project; the warning flags, the sanitizers, and every reference you
will read assume GCC/Clang.

### 0.1a Memory tooling without Valgrind (macOS)

This is a real gap, not a formality — but it is smaller than it looks, and the
replacement is arguably better for this project.

| Bug class | Valgrind | ASan/UBSan | macOS `leaks` |
|---|---|---|---|
| Out-of-bounds read/write | yes | **yes, better** | no |
| Use-after-free | yes | **yes, better** | no |
| Memory leak | yes | yes (LeakSanitizer, x86 only) | **yes** |
| Uninitialised read | **yes, uniquely good** | partial (MSan, not on macOS) | no |
| Signed overflow, misalignment, bad enum | no | **yes (UBSan)** | no |
| Speed | 20–50× slower | ~2× slower | negligible |

So on Apple Silicon:

```sh
make asan      # your primary tool — run it on every change, not just at gates
make leaks     # native leak detection, uses macOS's own `leaks` utility
```

`make valgrind` now detects that Valgrind is absent and tells you this rather
than failing cryptically.

**The one genuine gap is uninitialised-memory reads** — the exact bug class
that bit the earlier C version of this project via `memcmp` over padding
bytes. Two mitigations, in order of effort:

1. **Default member initialisers everywhere.** Every member of `Order`,
   `PriceLevel`, `Trade` already has one (`= kNoSlot`, `{0}`, `{false}`). Keep
   it that way and the bug class largely cannot arise. Never add a member
   without an initialiser.
2. **A Linux container, when you want the real thing.** Worth setting up around
   step 5, not before:
   ```sh
   brew install colima docker
   colima start
   docker run --rm -it -v "$PWD":/work -w /work ubuntu:24.04 bash
   # inside: apt update && apt install -y build-essential valgrind clang
   #         make clean && make valgrind
   ```
   This also gives you real GCC, `perf` for step 12, and a second standard
   library (libstdc++ vs Apple's libc++) — a genuinely useful portability check.

Adjust the definition-of-done checklist below accordingly: on macOS,
`make asan` + `make leaks` + `make crosscheck ALT_CXX=g++-14` is the gate, with
a container Valgrind run at each milestone rather than each step.

### 0.2 Verify the starting point

```sh
cd orderbook
make clean && make test
```

Expected output: **`30 passed, 61 failed`**, and zero compiler warnings. If you
see warnings, stop and fix them before writing a line of new code — `-Werror`
is on, so warnings are already build failures, and if the build is dirty on day
zero it will never be clean again.

### 0.3 Editor

Get `clangd` working with a compilation database. It gives you
go-to-definition, real-time errors, and inline documentation, and it is the
difference between fluent and painful C++.

```sh
# macOS:   brew install bear      (clangd ships with the Command Line Tools)
# Linux:   sudo apt install -y bear clangd
bear -- make clean all      # produces compile_commands.json
```

Then install the clangd extension in VS Code (or `:LspInstall clangd` in Neovim).
`compile_commands.json` is already in `.gitignore`.

### 0.4 Confirm the tooling actually works

Before you trust a tool, watch it catch something. Temporarily add this to a
test, run `make asan`, confirm it fires, then delete it:

```cpp
std::vector<int> v{1,2,3};
volatile int x = v[10];   // ASan should report heap-buffer-overflow
```

A sanitizer you have never seen fire is a sanitizer you do not know is enabled.

---

## 1. The loop

Every step, without exception, runs the same seven moves. This is the engine of
the whole project; internalise it and the rest is bookkeeping.

```
  1. READ      the relevant section of SPEC.md. Out loud if it is subtle.
  2. TEST      write or extend tests for this step. Run them. They must FAIL.
  3. BUILD     implement the smallest thing that could make them pass.
  4. RUN       make test. Iterate until green.
  5. ATTACK    ask "what input breaks this?" Write those tests. Fix what breaks.
  6. VERIFY    make asan, then make valgrind. Zero errors, zero leaks.
  7. CLOSE     update SPEC.md if behaviour changed, commit, tag, tick the README.
```

Two rules about this loop that are easy to violate and expensive to violate:

- **Never write implementation before the failing test.** A test written
  afterward tests what the code does, not what it should do. You already know
  this; the temptation arrives around step 4 when the loop feels obvious.
- **Never skip move 5.** Move 4 tells you the code handles the cases you
  thought of. Move 5 is where the actual bugs are.

### The definition of done

A step is finished when **all seven** of these are true. Copy this into your
commit message template if it helps.

```
[ ] Every test for this step passes; no previously-passing test regressed
[ ] check_invariants() passes after every mutation in every test
[ ] Zero compiler warnings under the full flag set, GCC and Clang
[ ] make asan  -> clean
[ ] make valgrind -> 0 errors, 0 leaks   (macOS: make leaks, + container run at milestones)
[ ] SPEC.md describes what the code actually does
[ ] I can explain every design decision in this step out loud, unaided
```

That last box is not decoration. It is the only one that measures whether you
learned anything, and it is the one that gets skipped.

### Session shape

A working session should be **90 minutes to 3 hours**. Shorter than 90 and you
spend it reloading context; longer than 3 and you start committing things you
would not commit rested.

Start every session by running `make test` before touching anything, so you
know the state you inherited. End every session at a **green or deliberately
red** point, with a commit and a one-line note in the commit message about
where you are going next. Never end mid-refactor — you will not remember.

---

## 2. Step-by-step task breakdown

Time estimates assume you are learning the C++ as you go, not just typing.
Halve them if a concept is already fluent; do not be alarmed if you double
them on step 4.

---

### Step 2 — The order pool  *(2–3 hours)*

**Goal:** allocate, release, and validate order slots. No book, no matching.

**Prerequisites from the guide:** Part III A.1–A.5, and Part II.2.

**Implement, in this order:**

1. `std::uint32_t alloc_slot()` — pop `free_head_`, advance it to that slot's
   `next`, mark `in_use = true`, return the slot. Return `kNoSlot` if the free
   list is empty.
2. `void release_slot(std::uint32_t slot)` — clear `in_use`, **increment
   `generation`**, push onto `free_head_` via `next`.
3. `Order* resolve(OrderId id)` — return `nullptr` unless *all* of: the id is
   valid, `slot < pool_.size()`, `pool_[slot].in_use`, and
   `pool_[slot].generation == id.generation()`.
4. In `add_limit`, replace the stub with the **validation block only**: zero
   quantity, price range, pool exhaustion. Still return `NotImplemented` after
   validation passes.
5. In `cancel`, use `resolve` to return `UnknownOrder` for bad ids. A
   successful resolve can still return `NotImplemented` — unlinking needs step 3.

**Tests to add** (a new `tests/test_pool.cpp`, or a section in the existing file):

- Allocating N slots from an N-capacity pool succeeds; the N+1st fails.
- Every allocated id is distinct.
- Release then allocate reuses the slot but yields a **different** id.
- The pre-release id fails to resolve after release. *(This is the ABA test —
  the single most important test in this step.)*
- A default-constructed `OrderId` never resolves.
- After any sequence of alloc/release, `in_use count + free list length ==
  capacity`. *(Invariant I5.)*

**Tests that turn green:** `cancel_of_never_issued_id_is_rejected`, and the
rejection assertions inside `pool_exhaustion`.

**The trap:** incrementing the generation on *allocate* instead of *release*.
Both "work" in a naive test; only release-time increment invalidates the ids
that were already handed out. Write the ABA test first and it cannot go wrong.

**Done when:** you can explain, unprompted, why the generation lives on the
slot rather than in the id alone.

---

### Step 3 — The price ladder  *(4–6 hours)*

**Goal:** orders rest, best prices track correctly, cancel unlinks properly,
and `check_invariants()` becomes real. Still **no matching** — this step's
tests deliberately use non-crossing prices only.

**Prerequisites:** Guide Part II.3–II.4 and II.6, Part III A.7 and A.11.

**Implement:**

1. `std::optional<std::size_t> level_index(Price p) const` — returns
   `p.ticks - min.ticks` as a `size_t`, or `nullopt` if out of range. **This is
   the only place price-to-index arithmetic is allowed to happen.** One place
   means one possible off-by-one.
2. `enqueue(Side, std::uint32_t slot)` — append at the **tail**, fix
   `head`/`tail`/`prev`/`next`, add to `total_qty`, then update the best index:
   for `Buy`, `best_bid_idx_ = max(best_bid_idx_, idx)`; for `Sell`,
   `best_ask_idx_ = min(...)` treating -1 as empty.
3. `unlink(Side, std::uint32_t slot)` — the four-case dance: order is head,
   tail, both, or neither. Subtract from `total_qty`. If the level is now empty
   **and** was the best, rescan.
4. `rescan_best(Side)` — walk down from the old bid index, or up from the old
   ask index, to the next occupied level; set -1 if none.
5. `add_limit` — after validation, allocate, write the order, enqueue. Return
   `Ok`.
6. `cancel` — resolve, unlink, release. Return `Ok`.
7. `best_bid` / `best_ask` / `quantity_at` — trivial once the indices are right.
8. **`check_invariants()` for real** — I2 through I6. Leave I1 until step 4
   (with no matching, a crossed book is legitimately reachable).

**Tests that turn green:** `resting_order_sets_top_of_book`,
`best_price_tracks_multiple_levels`, `no_match_when_prices_do_not_cross`,
`cancel_removes_order_and_rescans_best`, `double_cancel_is_rejected`,
`pool_exhaustion` in full.

**Tests to add:**

- Cancel the **head** of a three-order level; the remaining two keep order.
- Cancel the **tail**. Cancel the **middle**. All three cases separately —
  this is where linked-list bugs live.
- Cancel the only order at the only level: side becomes empty, best index is -1.
- Rest at exactly `min_price` and exactly `max_price`; both must work.
  *(Boundary — `max_price` is inclusive.)*
- Rest, cancel everything, rest again: the ladder must be reusable.

**The traps, in order of likelihood:**

- The max/min flip between sides. Test both sides symmetrically, always.
- Off-by-one on the inclusive `max_price` (the ladder needs `max - min + 1`
  entries).
- Rescanning in the wrong direction.
- Forgetting to update `total_qty` on unlink — invariant I4 catches it, which
  is exactly why you write the invariant checker in *this* step and not later.

**Done when:** `check_invariants()` is called after every mutation in every
test and never fires.

---

### Step 4 — The matching loop  *(4–6 hours)*

**Goal:** the heart of the project.

**Prerequisites:** Guide Part II.5 — read the worked trace, then re-read the
list of where bugs live.

**Implement:**

1. A crossing predicate, isolated as its own tiny function so it can be unit
   tested on its own:
   ```cpp
   constexpr bool crosses(Side incoming, Price limit, Price resting) noexcept {
       return incoming == Side::Buy ? limit >= resting : limit <= resting;
   }
   ```
2. The outer loop over opposing levels, best-first.
3. The inner loop over the FIFO at each level: `fill = min(remaining, resting_qty)`,
   **emit the trade first**, then decrement both, then unlink and release the
   resting order if it hit zero.
4. Advance to the next level when one empties. **This is where infinite loops
   come from** — if the level empties but the best index does not move, the
   outer loop spins forever. Put a hard iteration cap in debug builds while
   developing.
5. The residual: rest what is left, or release the slot if nothing is left.
6. Trade buffer full → stop matching, return `TradeBufferFull`, leave the book
   consistent.
7. Enable **invariant I1** in `check_invariants()`.

**Tests that turn green:** all remaining ones.

**Tests to add:**

- An order that sweeps **three** levels and still has residual to rest.
- An order that exactly exhausts the opposing side, leaving it empty.
- Both directions of everything. Every buy-side test needs a sell-side mirror.
- Trade buffer capacity 1, with an order that would produce two trades.
- A sweep that consumes an order which is simultaneously the head and tail of
  its level.

**Done when:** you can pick any test, trace it by hand on paper, and predict
every trade before running it.

---

### Step 5 — Harden  *(6–10 hours, the highest-value step in the project)*

**Goal:** turn "it passes my tests" into "I have evidence it is correct." This
is the step that most portfolio projects skip and the one that most
differentiates yours.

**Five distinct activities, all worth doing:**

**5a. Adversarial tests.** Sit down and deliberately try to break it:
boundary ticks, quantity 1, quantity `UINT32_MAX`, pool capacity 1, every
order at the same price, alternating add/cancel of the same slot a thousand
times, cancel during a sweep, an order crossing the entire book.

**5b. A model-based differential test.** Write a deliberately slow, obviously
correct reference implementation — `std::map<Price, std::list<Order>>`, no
cleverness at all, maybe 80 lines. Then run identical operation sequences
through both and assert the trade streams match exactly.

This technique is worth learning far beyond this project. The fast
implementation is hard to verify by inspection; the slow one is easy. Comparing
them turns "is my clever code right?" into "do these two disagree?", which is a
question a computer can answer millions of times.

**5c. A fuzzer.** Seeded RNG, a loop generating random valid operations
(weighted realistically: ~60% cancels, ~30% passive adds, ~10% aggressive —
real feeds are cancel-dominated), `check_invariants()` after every single one,
plus the model comparison from 5b. Run a million operations. Print the seed on
failure so any crash is reproducible.

When it does fail, **shrink**: replay the seed and binary-search for the
shortest prefix that still fails. A 12-operation reproduction is debuggable; a
900,000-operation one is not.

**5d. Full tooling sweep.** ASan+UBSan, Valgrind, and a build under **both**
GCC and Clang. They warn about different things.

**5e. `static_assert` the layout.** `static_assert(sizeof(Order) == 32)` and
similar. Locks in the assumptions you reasoned about, and tells you loudly if a
future change silently doubles your memory traffic.

**Done when:** the fuzzer runs a million operations clean, under ASan, on both
compilers.

**This is the natural stopping point if time runs short.** Steps 1–5 are a
complete, defensible, genuinely impressive project. Everything after is
extension. Tag it `v1.0`, write the README properly, and treat steps 6–12 as
optional.

---

### Step 6 — Order types  *(4–6 hours)*

**The API refactor comes first.** Four positional arguments is already at the
limit; adding type and time-in-force pushes it over. Introduce a request
struct:

```cpp
struct OrderRequest {
    Side         side{};
    OrderType    type{OrderType::Limit};   // Limit | Market
    TimeInForce  tif{TimeInForce::GTC};    // GTC | IOC | FOK
    Price        price{};
    Quantity     quantity{};
};
[[nodiscard]] Status submit(const OrderRequest& req, OrderId& out_id);
```

Keep `add_limit` as a thin wrapper so every existing test keeps working
unchanged. A refactor that breaks your test suite has removed the thing that
would have told you the refactor was wrong.

**Implement:** IOC (match, then discard the residual instead of resting).
Market (treat as a limit at the extreme tick, plus a price-band guard so a
market order into a thin book cannot print an absurd trade). FOK as
**check-then-commit**: pass one walks the opposing side read-only accumulating
available quantity and stops early once it has enough; pass two executes only
if pass one succeeded.

**The trap:** letting pass one mutate anything. Make it take a `const` book
reference or a `const` method — let the compiler enforce it rather than your
discipline.

**Tests:** FOK that exactly fits; FOK one unit short (must produce **zero**
trades and leave the book byte-identical — checksum it); IOC with residual; a
market order into an empty book; a market order that would breach the band.

---

### Step 7 — Depth API and checksum  *(2–3 hours)*

```cpp
struct DepthLevel { Price price; Quantity qty; std::uint32_t order_count; };
std::size_t depth(Side, std::span<DepthLevel> out) const noexcept;  // fills, returns count
std::uint64_t checksum() const noexcept;                            // FNV-1a over book state
```

`depth` writes into a caller-supplied buffer — no allocation, and the caller
controls how many levels they want. Walk from the best index outward.

**Note:** `PriceLevel` does not store an order count today, and its size is
locked at 16 bytes by a `static_assert`. Decide in `SPEC.md` whether to add a
counter (and update the assert) or count by walking the queue.

`checksum` hashes every occupied level's price, aggregate quantity, and order
count, in a deterministic order. Two books with the same checksum are (with
overwhelming probability) the same book. This is the tool that makes steps 6
and 9 testable, which is why it comes before them in usefulness even though it
is small.

**Tests:** depth with a buffer smaller than the number of levels; depth on an
empty side; checksum stability (same operations, different order of unrelated
operations, same result); checksum sensitivity (one unit of quantity different
→ different hash).

A level-only checksum cannot see FIFO order within a level. For the
queue-aware backtester, also add a per-order (L3) checksum — see `ROADMAP.md`
Phase 0.

---

### Step 8 — Pre-trade risk  *(4–6 hours)*

**Build it as a separate class that wraps the book, not as methods on the
book.** The separation is the point — risk is a distinct concern with a
distinct failure mode, and in a real system it is often a distinct process.

```cpp
class RiskGate {
public:
    RiskGate(OrderBook& book, Limits limits);
    Status submit(const OrderRequest&, Timestamp now, OrderId& out);
    void   trip_kill_switch() noexcept;
private:
    OrderBook& book_;
    // position, notional exposure, rate-limit ring, kill flag
};
```

**Implement:** max order size; max position (long and short); max notional
exposure; a **sliding-window rate limiter** (a ring buffer of the last N
timestamps — reject if the Nth-oldest is within the window); and a kill switch
that overrides everything else, checked first.

**Timestamps are caller-supplied.** Never read a clock inside the gate. That
single decision is what makes rate-limit behaviour deterministically testable,
and it is a design habit worth carrying everywhere.

**Tests:** each limit at the boundary and one past it; the rate limiter across
a window boundary with injected times; kill switch blocking an order that would
otherwise pass every check; and — importantly — that a rejected order left the
*book* completely unmodified.

Read the Knight Capital 2012 incident before this step. It is forty-five
minutes of reading and it is the reason this layer exists.

---

### Step 9 — Deterministic replay  *(3–4 hours)*

**Implement:** a `Recorder` that appends every accepted request plus its
timestamp to a buffer; serialisation to a file (a plain packed binary format is
fine, and gives you a warm-up for step 10); a `replay(path)` that feeds a fresh
book; and a comparison that diffs both the full trade sequence and the final
`checksum()`.

**Tests:** record a fuzzer run, replay it, assert identical trades and identical
checksum. Then corrupt one byte of the recording and assert the comparison
*fails* — a test that never fails is not testing anything.

---

### Step 10 — ITCH 5.0 parser  *(10–15 hours; the biggest single step)*

**Split it into four sub-steps and do not attempt them at once.**

**10a — Get the data and read the spec.** Download NASDAQ's published
TotalView-ITCH 5.0 specification and a sample file. Read the spec properly.
Reading a real protocol document is itself a skill worth practising.

**10b — Framing.** `mmap` the file. Each message is preceded by a 2-byte
big-endian length. Walk the buffer, decode lengths, and count messages by type.
Stop here and verify: your message-type histogram should look sane, and the
final offset should land exactly at end-of-file. If it does not, your framing
is wrong and nothing downstream will work.

**10c — Decoding.** Packed structs for the message types you care about, in
this priority order: `A` (add), `F` (add with MPID), `E` (execute), `C`
(execute with price), `X` (cancel), `D` (delete), `U` (replace). Extract fields
with `memcpy` into properly typed locals, then byte-swap. Also decode `R`
(stock directory: symbol → locate code, reassigned every day), `H` (trading
action: halts), `P` (trades against non-displayed orders) and `Q` (cross
trades); they do not change the visible book but the backtester needs them.
Whatever the type, **never**
`reinterpret_cast` a struct pointer into the buffer and dereference members.
That is a strict-aliasing and alignment violation, and it is the single most
common bug in homemade parsers.

**10d — Book reconstruction.** Maintain a side table mapping ITCH order
reference numbers to your `OrderId`s. A binary ITCH file carries no sequence
numbers (those live in MoldUDP64 packet headers), so instead check that
timestamps are monotonic and that no `E`/`C`/`X`/`D`/`U` refers to an unknown
reference after the opening; report violations rather than silently
continuing. ITCH is post-match: do not feed adds or executions through the
matching loop (`ROADMAP.md` Phase 2 lists the engine changes). Then validate: reconstruct one symbol for one
trading day and compare your closing book against published data.

**The trap that costs a whole evening:** ITCH prices are 4-byte integers scaled
by 10,000. Get the scaling wrong and everything parses fine and every price is
absurd.

---

### Step 11 — SPSC ring buffer  *(6–8 hours)*

Parser thread produces decoded messages; book thread consumes them.

**Implement:** a fixed-capacity `RingBuffer<T, N>` with `N` a power of two so
the modulo becomes a bitmask. `alignas(64)` on the head and tail atomics to
avoid false sharing. Producer: relaxed-load own index, acquire-load the other,
write the slot, **release-store** own index. Consumer: mirror image.

**Verify:** ThreadSanitizer (`-fsanitize=thread`, built separately from ASan —
they are incompatible). Then a stress test: push ten million items, pop ten
million, assert every value arrived exactly once and in order.

**The trap:** a full/empty ambiguity when head equals tail. Either keep one
slot permanently empty, or use monotonically increasing counters and mask only
on indexing. The second is cleaner.

---

### Step 12 — Benchmarks  *(4–6 hours)*

**Implement:** a fixed-bucket latency histogram (no allocation during
measurement); `rdtscp` or `steady_clock` timing; a warm-up phase excluded from
results; a realistic, cancel-heavy message mix; and results reported as p50,
p99, p99.9, p99.99, and max — **never** a mean.

Run `perf stat -e cache-misses,branch-misses,instructions,cycles` and read the
output. Put the numbers, the machine specification, and the message mix in the
README. Numbers without the conditions that produced them are not results.

**Re-scoped:** in the backtesting direction (`ROADMAP.md` §5) this step
measures replay throughput — events per second and time to replay a full
trading day — rather than per-order tail latency. The methodology above
(warm-up, no allocation during measurement, conditions stated) still applies.

---

## 3. Scheduling and milestones

**Total: roughly 50–75 hours** of focused work for all twelve steps.

| Milestone | Steps | Hours | What you can say |
|---|---|---|---|
| **M1 — It works** | 2–4 | ~12 | "I built a price-time-priority matching engine." |
| **M2 — It's trustworthy** | 5 | ~8 | "…verified by a model-based fuzzer and clean under Valgrind and ASan." ← **ship here** |
| **M3 — It's an exchange** | 6–9 | ~15 | "…with IOC/FOK, pre-trade risk, and deterministic replay." |
| **M4 — It's a system** | 10–12 | ~25 | "…fed by a real ITCH parser over a lock-free queue, with measured tail latency." |

At **6 hours a week** — two three-hour sessions — that is M2 in about four
weeks and M4 in about twelve. At 12 hours a week, halve it.

**Superseded after M2.** M1 and M2 are shipped (`v1.0`; step 6 is `v1.1`).
M3 and M4 are replaced by the phases in `ROADMAP.md`, whose milestones are
"first synthetic backtest" (end of Phase 1) and "naive-vs-queue-aware result
on real data" (end of Phase 4). The table is kept for the original plan.

**M2 is the real target.** Steps 1–5 make a complete project you can put on a
CV and defend in an interview. Everything after is upside, and treating it as
mandatory is how projects die at 70%.

### If time compresses

Cut in this order, and cut deliberately rather than by drift:

1. **Step 12** → keep one crude throughput number rather than a full histogram.
2. **Step 11** → keep it single-threaded; say in the README that the SPSC split
   is the designed next step and explain how it would work. A well-explained
   deliberate omission reads better than a half-built one.
3. **Step 10** → parse only `A`/`E`/`X`/`D` and one symbol.
4. **Steps 8–9** → drop.
5. **Never cut step 5.** A verified small project beats an unverified large
   one, every time, in every interview.

---

## 4. When you get stuck

**The 20-minute rule.** Twenty minutes of no progress means your approach is
wrong, not that you need more of it. Stop and switch tactics.

**The escalation ladder, in order:**

1. **Reduce.** Write the smallest failing test that reproduces it. Most bugs
   become obvious during this step alone, and you end up with a permanent
   regression test either way.
2. **Check invariants earlier.** Call `check_invariants()` after every
   individual operation, not just at the end. It converts "the answer is wrong"
   into "operation 7 corrupted the book," which is a different and much easier
   problem.
3. **Watch it.** `gdb`, then `watch level.total_qty`. Run. The debugger stops
   at the exact instruction that broke the invariant.
4. **Sanitize.** `make asan`. Memory bugs produce symptoms far from their
   cause; ASan reports the cause with a stack trace.
5. **Bisect the sequence.** If a fuzzer run fails, binary-search for the
   shortest failing prefix.
6. **Explain it to something.** Write out, in prose, what the code is supposed
   to do at the failing line. The mismatch with what it does usually surfaces
   mid-sentence.
7. **Sleep.** Genuinely. A bug you have stared at for three hours takes ten
   minutes in the morning.

**A specific pattern for this project:** if a test fails in a way that seems
impossible, suspect the linked list first. `head`/`tail`/`next`/`prev`
maintenance has four cases and it is very easy to handle three of them.

---

## 5. Finishing

"Complete" is not "step 12 passes." It is "someone else can find this, read it,
and be impressed in five minutes." Budget **three or four hours** for this; it
has a higher return per hour than any code you will write.

**The README is the deliverable.** Whoever evaluates this reads the README and
maybe two source files. It needs, in this order:

1. One sentence on what it is.
2. The headline result — throughput and p99 latency, with the machine spec and
   message mix.
3. A short architecture section with the ladder/pool/FIFO diagram.
4. Three or four **design decisions with their trade-offs** — generational
   indices vs hash map, flat ladder vs tree, check-then-commit FOK. This is the
   section that demonstrates judgement, and judgement is what is being assessed.
5. How it is verified: the fuzzer, the model comparison, Valgrind, ASan, the
   invariants.
6. `git clone && make test`, and nothing else required.

**Also do:**

- `git tag step-N` at each milestone, so the progression is visible.
- A `make demo` target that builds a book, runs a scripted scenario, and prints
  the resulting book and trades. Someone evaluating you will run exactly one
  command; make sure there is one worth running.
- Answer all 29 questions in `docs/GUIDE.md` Part VII, in writing, for
  yourself. Not for the repo — for the interview. The ones you struggle to
  answer tell you which code you have not actually understood yet.
- Delete dead code, stale TODOs, and commented-out experiments. They read as
  carelessness.

**Then talk about it deliberately.** A project nobody knows about does nothing
for you. Write it up — the design decisions, what the fuzzer caught, the
latency numbers. Reference it by name in applications rather than leaving it as
a link at the bottom of a CV.

---

## 6. Right now — the next thirty minutes

1. `cd orderbook && make clean && make test` — confirm 30 passed, 61 failed,
   zero warnings.
2. Read `SPEC.md` §2.3 (order identifiers) and `docs/GUIDE.md` §II.2, together.
   Ten minutes.
3. Create `tests/test_pool.cpp` and write **one** test: the ABA test. Allocate
   a slot, keep the id, release it, allocate again, assert the old id no longer
   resolves.
4. Watch it fail.
5. Then start step 2.
