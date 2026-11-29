step 5: reference model, fuzzer, review fixes

Steps 1-5 are complete: milestone M2, tagged v1.0.

Differential fuzzing (5b, 5c). tests/ref_book.hpp is a deliberately
naive std::map/std::list book that shares no code with OrderBook. The
fuzzer drives both with a cancel-heavy mix (about 60% cancels, 30%
passive adds, 10% aggressive adds, plus malformed and stale requests)
and compares status, trades, top of book, every price level, the
resting count and check_invariants() after every operation. Each seed
selects its own configuration, and SplitMix64 keeps seeds reproducible
across libc++ and libstdc++. A failure is cut at the failing op, then
shrunk by deleting chunks of ops down to single ones. A planted buy/sell
id swap passed every hand-written test and was caught at op 10 of seed
1, shrunk to two ops; that reproduction is now a regression test.

Adversarial tests (5a). UINT32_MAX fills and quantity_at saturation, a
pool of one, 1000x single-slot churn with exact generations, full-book
sweeps in both directions, fifty orders at one price, crosses at both
boundary ticks, price ranges that overflow int64, a full trade buffer,
and clear_trades() keeping the sequence monotonic.

Layout locks (5e). static_asserts on the sizes of Price, Quantity,
OrderId, Trade, Order and PriceLevel, and on the trivial copyability of
OrderId and Trade.

Review fixes:
- Price ranges that overflow int64, are inverted, or exceed 2^24 ticks
  are refused instead of reaching undefined behaviour. level_index() is
  the single range gate and checks the allocated ladder, not the config.
- A crossing order against an already-full trade buffer is rejected
  before it takes a pool slot, so the rejection leaves no trace.
- Test entry points are declared once, in tests/suites.hpp. Hand-copied
  declarations could drift and still link: undefined behaviour with no
  diagnostic.
- Status::NotImplemented retired; stale step banners removed.

Build (5d):
- Header dependency tracking (-MMD -MP). Before this, editing a header
  rebuilt nothing and make test ran stale objects.
- crosscheck builds in build-alt/ and a failure fails it; make check
  stops at the first failing gate; release builds in build-release/, so
  NDEBUG objects never reach make test; new fuzz and fuzz-asan targets.

Docs. README rewritten: architecture, design trade-offs, verification.
SPEC 1.0: pool-before-match, quantity_at saturation, the ladder-width
limit, and both TradeBufferFull paths.

6468 passed, 0 failed. make check passes with GCC and Clang; one million
fuzz ops clean under ASan + UBSan on both; Valgrind 0 errors, 0 leaks.

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
Claude-Session: https://claude.ai/code/session_0125ww2J3hJ2Ee6QZCC7ugQF
