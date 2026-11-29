// Step 5a — adversarial tests.
//
// Written by asking "what input breaks this?" rather than "does the feature
// work?". Extreme quantities, a pool of one, one slot churned a thousand times,
// a single order sweeping every level of the book, everything at one price, and
// both boundary ticks crossing. check_invariants() after every mutation.

#include "ob/order_book.hpp"
#include "ob/types.hpp"
#include "suites.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

using namespace ob;

namespace {

constexpr std::uint32_t kMaxQty = std::numeric_limits<std::uint32_t>::max();

OrderBook make_book(std::uint32_t max_orders, std::size_t trade_capacity) {
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{200};
    cfg.max_orders     = max_orders;
    cfg.trade_capacity = trade_capacity;
    return OrderBook{cfg};
}

// --- extreme quantities ------------------------------------------------------

void test_uint32_max_quantities_fill_and_saturate() {
    const char* CTX = "adversarial: UINT32_MAX quantities fill exactly; the level total saturates";
    OrderBook book = make_book(8, 8);
    OrderId a, b, taker;

    CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{kMaxQty}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{kMaxQty}, b) == Status::Ok);

    // 2 * (2^32 - 1) does not fit in a Quantity. The level's 64-bit total is
    // exact (check_invariants sums it), and quantity_at saturates.
    CHECK(book.quantity_at(Side::Sell, Price{150}) == Quantity{kMaxQty});
    CHECK(book.check_invariants());

    // A taker of UINT32_MAX consumes exactly the first maker and nothing more.
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{kMaxQty}, taker) == Status::Ok);
    CHECK(book.trades().size() == 1);
    if (book.trades().size() == 1) {
        CHECK(book.trades()[0].quantity == Quantity{kMaxQty});
        CHECK(book.trades()[0].sell_id == a);
    }
    CHECK(book.quantity_at(Side::Sell, Price{150}) == Quantity{kMaxQty});  // b, exactly
    CHECK(book.resting_order_count() == 1);
    CHECK(!book.best_bid().has_value());
    CHECK(book.check_invariants());
}

void test_quantity_one_everywhere() {
    const char* CTX = "adversarial: a storm of quantity-1 orders";
    OrderBook book = make_book(64, 64);

    std::vector<OrderId> makers;
    for (int i = 0; i < 40; ++i) {
        OrderId id;
        CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{1}, id) == Status::Ok);
        makers.push_back(id);
    }
    for (int i = 0; i < 40; ++i) {
        OrderId id;
        CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, id) == Status::Ok);
        CHECK(book.check_invariants());
    }
    CHECK(book.trades().size() == 40);
    if (book.trades().size() == 40) {
        for (std::size_t i = 0; i < 40; ++i) {
            CHECK(book.trades()[i].sell_id == makers[i]);  // strict arrival order
            CHECK(book.trades()[i].sequence == i + 1);
        }
    }
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

// --- a pool of one -----------------------------------------------------------

void test_pool_of_one_rejects_even_a_pure_taker() {
    const char* CTX = "adversarial: max_orders = 1 — the aggressor needs a slot of its own";
    OrderBook book = make_book(1, 4);
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{10}, maker) == Status::Ok);

    // This order would only take liquidity — it would never rest. It is still
    // rejected, because the incoming order is given a slot before it matches.
    // SPEC 4.1 states this explicitly as of step 5.
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, taker) == Status::PoolExhausted);
    CHECK(!taker.valid());
    CHECK(book.trades().empty());                                    // nothing traded
    CHECK(book.quantity_at(Side::Sell, Price{150}) == Quantity{10}); // book untouched
    CHECK(book.check_invariants());

    // Free the slot and the same order is accepted — and rests, since the ask
    // it would have hit is gone.
    CHECK(book.cancel(maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, taker) == Status::Ok);
    CHECK(book.best_bid() == Price{150});
    CHECK(book.check_invariants());
}

void test_aba_through_the_public_api() {
    const char* CTX = "adversarial: a stale id cannot touch the order now in its slot";
    OrderBook book = make_book(1, 4);
    OrderId old_id, new_id;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, old_id) == Status::Ok);
    CHECK(book.cancel(old_id) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{140}, Quantity{7}, new_id) == Status::Ok);

    CHECK(new_id.slot() == old_id.slot());   // the only slot, reused
    CHECK(new_id != old_id);                 // under a new identity
    CHECK(book.cancel(old_id) == Status::UnknownOrder);
    CHECK(book.quantity_at(Side::Buy, Price{140}) == Quantity{7});  // victim untouched
    CHECK(book.check_invariants());
}

void test_single_slot_churned_a_thousand_times() {
    const char* CTX = "adversarial: one slot, 1000 add/cancel cycles, 1000 distinct ids";
    OrderBook book = make_book(1, 4);

    std::vector<OrderId> ids;
    for (std::uint32_t i = 0; i < 1000; ++i) {
        OrderId id;
        CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, id) == Status::Ok);
        CHECK(id.slot() == 0);
        CHECK(id.generation() == i);  // bumped exactly once per release
        CHECK(book.cancel(id) == Status::Ok);
        ids.push_back(id);
    }
    CHECK(book.check_invariants());

    std::sort(ids.begin(), ids.end());
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());

    for (const OrderId id : ids) CHECK(book.cancel(id) == Status::UnknownOrder);
    CHECK(book.check_invariants());
}

// --- one order across the whole book ----------------------------------------

void test_buy_sweeps_every_level_of_the_book() {
    const char* CTX = "adversarial: one buy consumes an ask at every tick, 100 through 200";
    OrderBook book = make_book(128, 128);

    for (std::int64_t p = 100; p <= 200; ++p) {
        OrderId id;
        CHECK(book.add_limit(Side::Sell, Price{p}, Quantity{1}, id) == Status::Ok);
    }
    CHECK(book.resting_order_count() == 101);

    OrderId taker;
    CHECK(book.add_limit(Side::Buy, Price{200}, Quantity{101}, taker) == Status::Ok);
    CHECK(book.trades().size() == 101);
    if (book.trades().size() == 101) {
        for (std::size_t i = 0; i < 101; ++i) {
            CHECK(book.trades()[i].price == Price{100 + static_cast<std::int64_t>(i)});
        }
    }
    CHECK(book.resting_order_count() == 0);
    CHECK(!book.best_ask().has_value());
    CHECK(!book.best_bid().has_value());
    CHECK(book.check_invariants());
}

void test_sell_sweeps_every_level_of_the_book() {
    const char* CTX = "adversarial: one sell consumes a bid at every tick, 200 down to 100";
    OrderBook book = make_book(128, 128);

    for (std::int64_t p = 100; p <= 200; ++p) {
        OrderId id;
        CHECK(book.add_limit(Side::Buy, Price{p}, Quantity{1}, id) == Status::Ok);
    }

    OrderId taker;
    CHECK(book.add_limit(Side::Sell, Price{100}, Quantity{101}, taker) == Status::Ok);
    CHECK(book.trades().size() == 101);
    if (book.trades().size() == 101) {
        for (std::size_t i = 0; i < 101; ++i) {
            CHECK(book.trades()[i].price == Price{200 - static_cast<std::int64_t>(i)});
        }
    }
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

// --- everything at one price -------------------------------------------------

void test_fifo_holds_with_fifty_orders_at_one_price() {
    const char* CTX = "adversarial: fifty orders at one price fill in arrival order";
    OrderBook book = make_book(64, 64);

    std::vector<OrderId> makers;
    for (int i = 0; i < 50; ++i) {
        OrderId id;
        CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{2}, id) == Status::Ok);
        makers.push_back(id);
    }

    // 61 units: 30 makers in full, then 1 unit of the 31st.
    OrderId taker;
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{61}, taker) == Status::Ok);
    CHECK(book.trades().size() == 31);
    if (book.trades().size() == 31) {
        for (std::size_t i = 0; i < 31; ++i) CHECK(book.trades()[i].sell_id == makers[i]);
        CHECK(book.trades()[30].quantity == Quantity{1});
    }
    CHECK(book.quantity_at(Side::Sell, Price{150}) == Quantity{39});  // 1 + 19 * 2
    CHECK(book.check_invariants());

    // Unwind the rest from the back, checking the queue after every unlink.
    for (std::size_t i = makers.size(); i-- > 30;) {
        CHECK(book.cancel(makers[i]) == Status::Ok);
        CHECK(book.check_invariants());
    }
    CHECK(book.resting_order_count() == 0);
}

// --- crossing at the boundary ticks -----------------------------------------

void test_crossing_at_both_boundary_ticks() {
    const char* CTX = "adversarial: orders cross at min_price and at max_price";
    OrderBook book = make_book(8, 8);
    OrderId a, b, c, d;

    CHECK(book.add_limit(Side::Sell, Price{100}, Quantity{3}, a) == Status::Ok);  // ask at min
    CHECK(book.add_limit(Side::Buy, Price{100}, Quantity{3}, b) == Status::Ok);
    CHECK(book.trades().size() == 1);

    CHECK(book.add_limit(Side::Buy, Price{200}, Quantity{3}, c) == Status::Ok);   // bid at max
    CHECK(book.add_limit(Side::Sell, Price{200}, Quantity{3}, d) == Status::Ok);
    CHECK(book.trades().size() == 2);

    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

// --- degenerate configurations ----------------------------------------------

void test_degenerate_price_ranges_are_refused_not_undefined() {
    const char* CTX = "adversarial: impossible price ranges reject every price; extreme-but-narrow ones work";
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();

    struct Case { std::int64_t lo, hi, price; Status expect; };
    const Case cases[] = {
        {kMin, kMax, 0, Status::PriceOutOfRange},                  // max - min overflows int64
        {200, 100, 150, Status::PriceOutOfRange},                  // inverted
        {0, std::int64_t{1} << 30, 5, Status::PriceOutOfRange},    // too wide for a flat ladder
        {kMax - 5, kMax, kMax, Status::Ok},                        // top of the int64 range
        {kMin, kMin + 5, kMin, Status::Ok},                        // bottom of it
    };
    for (const Case& c : cases) {
        OrderBook::Config cfg;
        cfg.min_price      = Price{c.lo};
        cfg.max_price      = Price{c.hi};
        cfg.max_orders     = 4;
        cfg.trade_capacity = 4;
        OrderBook book{cfg};

        OrderId id;
        CHECK(book.add_limit(Side::Buy, Price{c.price}, Quantity{1}, id) == c.expect);
        if (c.expect == Status::Ok) CHECK(book.best_bid() == Price{c.price});
        CHECK(book.check_invariants());
    }
}

// --- a full trade buffer ----------------------------------------------------

void test_full_buffer_rejects_a_crossing_order_without_a_trace() {
    const char* CTX = "adversarial: an already-full trade buffer rejects a crossing order, changing nothing";
    OrderBook book = make_book(8, 1);  // room for one trade
    OrderId maker, first, rejected, next;

    CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{5}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, first) == Status::Ok);
    CHECK(book.trades().size() == 1);  // the buffer is now full

    // A second crossing order cannot produce its first trade: rejected outright.
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, rejected) == Status::TradeBufferFull);
    CHECK(!rejected.valid());
    CHECK(book.trades().size() == 1);
    CHECK(book.quantity_at(Side::Sell, Price{150}) == Quantity{4});

    // Nothing was spent: the next order gets exactly the id it would have got if
    // the rejected one had never been sent. `first` fully filled, so its slot was
    // released once (generation + 1) and is the next one handed out.
    CHECK(book.add_limit(Side::Buy, Price{140}, Quantity{1}, next) == Status::Ok);  // non-crossing: rests
    CHECK(next.slot() == first.slot());
    CHECK(next.generation() == first.generation() + 1);
    CHECK(book.check_invariants());
}

void test_clear_trades_frees_the_buffer_and_keeps_counting() {
    const char* CTX = "adversarial: clear_trades() frees buffer space; sequence numbers keep counting";
    OrderBook book = make_book(8, 1);  // room for one trade
    OrderId maker, first, second;

    CHECK(book.add_limit(Side::Sell, Price{150}, Quantity{5}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, first) == Status::Ok);
    CHECK(book.trades().size() == 1);

    book.clear_trades();
    CHECK(book.trades().empty());

    // The buffer has room again, and the next trade is #2, not #1: SPEC 5 makes
    // the sequence monotonic across the book's whole life, not per buffer.
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, second) == Status::Ok);
    CHECK(book.trades().size() == 1);
    if (book.trades().size() == 1) CHECK(book.trades()[0].sequence == 2);
    CHECK(book.check_invariants());
}

// --- regressions found by the fuzzer ---------------------------------------
//
// Each of these began life as a shrunk fuzz failure. The fuzzer found the bug;
// this test makes sure it can never come back quietly.

void test_sell_aggressor_is_recorded_as_the_seller() {
    const char* CTX = "regression (fuzz): a sell aggressor is the trade's seller, not its buyer";
    OrderBook book = make_book(8, 8);
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Buy, Price{100}, Quantity{5}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{100}, Quantity{1}, taker) == Status::Ok);

    CHECK(book.trades().size() == 1);
    if (book.trades().size() == 1) {
        CHECK(book.trades()[0].buy_id == maker);   // the resting bid bought
        CHECK(book.trades()[0].sell_id == taker);  // the incoming order sold
    }
    CHECK(book.check_invariants());
}

}  // namespace

void run_adversarial_tests() {
    test_degenerate_price_ranges_are_refused_not_undefined();
    test_uint32_max_quantities_fill_and_saturate();
    test_quantity_one_everywhere();
    test_pool_of_one_rejects_even_a_pure_taker();
    test_aba_through_the_public_api();
    test_single_slot_churned_a_thousand_times();
    test_buy_sweeps_every_level_of_the_book();
    test_sell_sweeps_every_level_of_the_book();
    test_fifo_holds_with_fifty_orders_at_one_price();
    test_crossing_at_both_boundary_ticks();
    test_full_buffer_rejects_a_crossing_order_without_a_trace();
    test_clear_trades_frees_the_buffer_and_keeps_counting();
    test_sell_aggressor_is_recorded_as_the_seller();
}
