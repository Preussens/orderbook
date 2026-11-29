// Step 6 — order types and time in force.
//
// Limit and Market orders, each GTC, IOC or FOK (Market GTC is refused: a
// market order never rests). Written against SPEC 4.1 before the behaviour
// existed. Two properties recur:
//
//   * An immediate order that cannot meet its fill condition is rejected
//     before it touches anything. "Touches nothing" is checked two ways: a
//     snapshot of everything the public API can see, and a twin book — the same
//     orders minus the rejected one — which must then issue the identical next
//     id. A rejection must be indistinguishable from an order never sent.
//   * FOK is all-or-nothing, and that includes room in the trade buffer.

#include "ob/order_book.hpp"
#include "ob/types.hpp"
#include "suites.hpp"
#include "test_framework.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

using namespace ob;

namespace {

OrderBook make_book(std::uint32_t band = 0, std::size_t trade_capacity = 64,
                    std::uint32_t max_orders = 64) {
    OrderBook::Config cfg;
    cfg.min_price         = Price{100};
    cfg.max_price         = Price{200};
    cfg.max_orders        = max_orders;
    cfg.trade_capacity    = trade_capacity;
    cfg.market_band_ticks = band;
    return OrderBook{cfg};
}

OrderRequest order(Side side, OrderType type, TimeInForce tif, std::int64_t price,
                   std::uint32_t qty) {
    return OrderRequest{.side     = side,
                        .type     = type,
                        .tif      = tif,
                        .price    = Price{price},
                        .quantity = Quantity{qty}};
}

// Rest a plain limit order; the id is not needed.
Status rest(OrderBook& book, Side side, std::int64_t price, std::uint32_t qty) {
    OrderId id;
    return book.add_limit(side, Price{price}, Quantity{qty}, id);
}

// Everything the public API can observe. Step 7's checksum will replace this;
// until then "the book is byte-identical" is checked field by field.
struct Snapshot {
    std::vector<std::uint32_t> bids;
    std::vector<std::uint32_t> asks;
    std::optional<Price>       best_bid;
    std::optional<Price>       best_ask;
    std::uint32_t              resting{0};
    std::size_t                trades{0};

    bool operator==(const Snapshot&) const = default;
};

Snapshot snapshot(const OrderBook& book) {
    Snapshot s;
    for (std::int64_t p = 100; p <= 200; ++p) {
        s.bids.push_back(book.quantity_at(Side::Buy, Price{p}).units);
        s.asks.push_back(book.quantity_at(Side::Sell, Price{p}).units);
    }
    s.best_bid = book.best_bid();
    s.best_ask = book.best_ask();
    s.resting  = book.resting_order_count();
    s.trades   = book.trades().size();
    return s;
}

// The id the book would issue next, found by resting a far-away order.
OrderId next_id(OrderBook& book) {
    OrderId id;
    const Status s = book.add_limit(Side::Buy, Price{100}, Quantity{1}, id);
    return s == Status::Ok ? id : OrderId{};
}

// --- the refactor ------------------------------------------------------------

void test_add_limit_is_submit_limit_gtc() {
    const char* CTX = "order types: add_limit() is exactly submit(Limit, GTC)";
    OrderBook a = make_book();
    OrderBook b = make_book();
    OrderId   ida, idb;

    CHECK(rest(a, Side::Sell, 160, 5) == Status::Ok);
    CHECK(b.submit(order(Side::Sell, OrderType::Limit, TimeInForce::GTC, 160, 5), idb) ==
          Status::Ok);
    CHECK(a.add_limit(Side::Buy, Price{160}, Quantity{8}, ida) == Status::Ok);
    CHECK(b.submit(order(Side::Buy, OrderType::Limit, TimeInForce::GTC, 160, 8), idb) ==
          Status::Ok);

    CHECK(ida == idb);
    CHECK(snapshot(a) == snapshot(b));
    CHECK(a.trades().size() == 1 && b.trades().size() == 1);
    if (a.trades().size() == 1 && b.trades().size() == 1) CHECK(a.trades()[0] == b.trades()[0]);
    CHECK(a.best_bid() == Price{160});  // GTC: the residual 3 rests
    CHECK(a.check_invariants() && b.check_invariants());
}

// --- IOC ---------------------------------------------------------------------

void test_ioc_buy_fills_what_it_can_and_cancels_the_rest() {
    const char* CTX = "IOC: a buy fills what crosses, the rest is cancelled, nothing rests";
    OrderBook book = make_book();
    OrderId   taker;

    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);
    CHECK(rest(book, Side::Sell, 161, 5) == Status::Ok);
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::IOC, 160, 8), taker) ==
          Status::Ok);

    CHECK(book.trades().size() == 1);  // only 160 crosses a 160 limit
    if (book.trades().size() == 1) {
        CHECK(book.trades()[0].quantity == Quantity{5});
        CHECK(book.trades()[0].buy_id == taker);
    }
    CHECK(!book.best_bid().has_value());  // the residual 3 did NOT rest
    CHECK(book.best_ask() == Price{161});
    CHECK(book.resting_order_count() == 1);
    CHECK(book.cancel(taker) == Status::UnknownOrder);  // its slot is already released
    CHECK(book.check_invariants());
}

void test_ioc_sell_fills_what_it_can_and_cancels_the_rest() {
    const char* CTX = "IOC: the sell-side mirror";
    OrderBook book = make_book();
    OrderId   taker;

    CHECK(rest(book, Side::Buy, 150, 4) == Status::Ok);
    CHECK(rest(book, Side::Buy, 149, 4) == Status::Ok);
    CHECK(book.submit(order(Side::Sell, OrderType::Limit, TimeInForce::IOC, 149, 10), taker) ==
          Status::Ok);

    CHECK(book.trades().size() == 2);
    if (book.trades().size() == 2) {
        CHECK(book.trades()[0].price == Price{150});  // best bid first
        CHECK(book.trades()[1].price == Price{149});
        CHECK(book.trades()[0].sell_id == taker);
    }
    CHECK(!book.best_bid().has_value());
    CHECK(!book.best_ask().has_value());  // the residual 2 did NOT rest
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

void test_ioc_that_crosses_nothing_is_unfillable_and_leaves_no_trace() {
    const char* CTX = "IOC: crossing nothing is Unfillable, indistinguishable from never sent";
    OrderBook book = make_book();
    OrderBook twin = make_book();
    for (OrderBook* b : {&book, &twin}) {
        CHECK(rest(*b, Side::Sell, 160, 5) == Status::Ok);
        CHECK(rest(*b, Side::Buy, 150, 5) == Status::Ok);
    }
    const Snapshot before = snapshot(book);

    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::IOC, 159, 5), taker) ==
          Status::Unfillable);
    CHECK(!taker.valid());
    CHECK(snapshot(book) == before);
    CHECK(next_id(book) == next_id(twin));  // no slot taken, no generation spent

    // An empty opposing side is the same case.
    OrderBook empty = make_book();
    CHECK(empty.submit(order(Side::Sell, OrderType::Limit, TimeInForce::IOC, 150, 5), taker) ==
          Status::Unfillable);
    CHECK(empty.resting_order_count() == 0);
    CHECK(book.check_invariants() && empty.check_invariants());
}

// --- FOK ---------------------------------------------------------------------

void test_fok_that_exactly_fits_fills_completely() {
    const char* CTX = "FOK: exactly enough liquidity across two levels fills in full";
    OrderBook book = make_book();
    OrderId   taker;

    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);
    CHECK(rest(book, Side::Sell, 161, 5) == Status::Ok);
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 161, 10), taker) ==
          Status::Ok);

    CHECK(book.trades().size() == 2);
    CHECK(book.resting_order_count() == 0);
    CHECK(!book.best_ask().has_value());
    CHECK(!book.best_bid().has_value());
    CHECK(book.check_invariants());
}

void test_fok_one_unit_short_changes_nothing() {
    const char* CTX = "FOK: one unit short is Unfillable — zero trades, book untouched";
    OrderBook book = make_book();
    OrderBook twin = make_book();
    for (OrderBook* b : {&book, &twin}) {
        CHECK(rest(*b, Side::Sell, 160, 5) == Status::Ok);
        CHECK(rest(*b, Side::Sell, 161, 5) == Status::Ok);
    }
    const Snapshot before = snapshot(book);

    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 161, 11), taker) ==
          Status::Unfillable);
    CHECK(!taker.valid());
    CHECK(book.trades().empty());
    CHECK(snapshot(book) == before);
    CHECK(next_id(book) == next_id(twin));
    CHECK(book.check_invariants());
}

void test_fok_counts_only_liquidity_within_its_limit() {
    const char* CTX = "FOK: liquidity beyond the limit price does not count";
    OrderBook book = make_book();
    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);
    CHECK(rest(book, Side::Sell, 162, 10) == Status::Ok);
    const Snapshot before = snapshot(book);

    // 15 units are resting, but only 5 at or below a 161 limit.
    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 161, 8), taker) ==
          Status::Unfillable);
    CHECK(snapshot(book) == before);

    // At a 162 limit all 15 count, so 8 fills.
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 162, 8), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 2);
    CHECK(book.quantity_at(Side::Sell, Price{162}) == Quantity{7});
    CHECK(book.check_invariants());
}

void test_fok_sell_side() {
    const char* CTX = "FOK: the sell-side mirror";
    OrderBook book = make_book();
    CHECK(rest(book, Side::Buy, 150, 3) == Status::Ok);
    CHECK(rest(book, Side::Buy, 148, 3) == Status::Ok);
    const Snapshot before = snapshot(book);

    OrderId taker;
    CHECK(book.submit(order(Side::Sell, OrderType::Limit, TimeInForce::FOK, 149, 4), taker) ==
          Status::Unfillable);  // only 3 at or above 149
    CHECK(snapshot(book) == before);

    CHECK(book.submit(order(Side::Sell, OrderType::Limit, TimeInForce::FOK, 148, 6), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 2);
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

void test_fok_is_all_or_nothing_including_the_trade_buffer() {
    const char* CTX = "FOK: a fill that would overflow the trade buffer is refused up front";
    OrderBook book = make_book(0, 2);  // room for two trades
    for (int i = 0; i < 3; ++i) CHECK(rest(book, Side::Sell, 160, 1) == Status::Ok);
    const Snapshot before = snapshot(book);

    // Enough liquidity (3), but filling it prints 3 trades into a buffer of 2.
    // Executing would stop half way — a partially filled fill-or-kill.
    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 160, 3), taker) ==
          Status::TradeBufferFull);
    CHECK(!taker.valid());
    CHECK(snapshot(book) == before);

    // Two trades fit.
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 160, 2), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 2);
    CHECK(book.check_invariants());
}

// --- Market ------------------------------------------------------------------

void test_market_order_into_an_empty_book_is_unfillable() {
    const char* CTX = "market: into an empty book, IOC and FOK are both Unfillable";
    OrderBook book = make_book(1000);
    OrderBook twin = make_book(1000);
    OrderId   taker;

    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::IOC, 0, 5), taker) ==
          Status::Unfillable);
    CHECK(book.submit(order(Side::Sell, OrderType::Market, TimeInForce::FOK, 0, 5), taker) ==
          Status::Unfillable);
    CHECK(!taker.valid());
    CHECK(book.resting_order_count() == 0);
    CHECK(next_id(book) == next_id(twin));
    CHECK(book.check_invariants());
}

void test_market_gtc_is_refused() {
    const char* CTX = "market: a market order never rests, so Market GTC is InvalidOrder";
    OrderBook book = make_book(1000);
    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);
    const Snapshot before = snapshot(book);

    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::GTC, 0, 5), taker) ==
          Status::InvalidOrder);
    CHECK(!taker.valid());
    CHECK(snapshot(book) == before);
    CHECK(book.check_invariants());
}

void test_market_order_ignores_its_price_field() {
    const char* CTX = "market: the price field is ignored, even far out of range";
    OrderBook book = make_book(1000);
    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);

    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::IOC, -999, 5), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 1);
    CHECK(book.check_invariants());
}

void test_market_band_zero_trades_only_at_the_touch() {
    const char* CTX = "market band: 0 ticks means the best level only";
    OrderBook book = make_book(0);
    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);
    CHECK(rest(book, Side::Sell, 161, 5) == Status::Ok);

    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::IOC, 0, 8), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 1);
    CHECK(book.quantity_at(Side::Sell, Price{161}) == Quantity{5});  // untouched
    CHECK(!book.best_bid().has_value());                             // residual cancelled
    CHECK(book.check_invariants());
}

void test_market_band_stops_the_sweep() {
    const char* CTX = "market band: a thin book cannot drag a market order to an absurd price";
    OrderBook book = make_book(5);
    CHECK(rest(book, Side::Sell, 100, 5) == Status::Ok);
    CHECK(rest(book, Side::Sell, 103, 5) == Status::Ok);
    CHECK(rest(book, Side::Sell, 110, 5) == Status::Ok);  // 10 ticks away: outside the band

    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::IOC, 0, 15), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 2);
    if (book.trades().size() == 2) {
        CHECK(book.trades()[0].price == Price{100});
        CHECK(book.trades()[1].price == Price{103});
    }
    CHECK(book.quantity_at(Side::Sell, Price{110}) == Quantity{5});
    CHECK(book.check_invariants());
}

void test_market_band_is_anchored_at_arrival() {
    const char* CTX = "market band: measured from the best price at arrival, not re-anchored per level";
    OrderBook book = make_book(2);
    for (std::int64_t p = 100; p <= 104; ++p) CHECK(rest(book, Side::Sell, p, 1) == Status::Ok);

    // Band 2 from 100 is 102. Re-anchoring after each level would let the
    // order creep 100 -> 101 -> ... -> 104, one band at a time.
    OrderId taker;
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::IOC, 0, 5), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 3);
    CHECK(book.best_ask() == Price{103});
    CHECK(book.check_invariants());
}

void test_market_band_clamps_at_the_edge_of_the_book() {
    const char* CTX = "market band: a huge band clamps to the book's range without overflow";
    OrderBook book = make_book(std::numeric_limits<std::uint32_t>::max());
    CHECK(rest(book, Side::Buy, 101, 3) == Status::Ok);
    CHECK(rest(book, Side::Buy, 100, 3) == Status::Ok);  // at min_price

    OrderId taker;
    CHECK(book.submit(order(Side::Sell, OrderType::Market, TimeInForce::IOC, 0, 6), taker) ==
          Status::Ok);
    CHECK(book.trades().size() == 2);
    if (book.trades().size() == 2) {
        CHECK(book.trades()[0].price == Price{101});
        CHECK(book.trades()[1].price == Price{100});
    }
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

void test_market_fok_must_fill_within_the_band() {
    const char* CTX = "market FOK: all of it within the band, or nothing";
    OrderBook tight = make_book(3);
    OrderBook wide  = make_book(4);
    for (OrderBook* b : {&tight, &wide}) {
        CHECK(rest(*b, Side::Sell, 100, 5) == Status::Ok);
        CHECK(rest(*b, Side::Sell, 104, 5) == Status::Ok);
    }
    const Snapshot before = snapshot(tight);

    OrderId taker;
    CHECK(tight.submit(order(Side::Buy, OrderType::Market, TimeInForce::FOK, 0, 10), taker) ==
          Status::Unfillable);  // 104 is 4 ticks away; the band is 3
    CHECK(snapshot(tight) == before);

    CHECK(wide.submit(order(Side::Buy, OrderType::Market, TimeInForce::FOK, 0, 10), taker) ==
          Status::Ok);
    CHECK(wide.trades().size() == 2);
    CHECK(wide.resting_order_count() == 0);
    CHECK(tight.check_invariants() && wide.check_invariants());
}

// --- validation order (SPEC 4.1) --------------------------------------------

void test_validation_order() {
    const char* CTX = "validation: quantity, then type/tif, then price, then pool, then fill";
    OrderBook book = make_book(1000, 64, 1);  // a pool of one
    OrderId   id;

    // Wrong in several ways at once: the earliest check wins.
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::GTC, 999, 0), id) ==
          Status::ZeroQuantity);
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::GTC, 999, 1), id) ==
          Status::InvalidOrder);
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::IOC, 999, 1), id) ==
          Status::PriceOutOfRange);
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::FOK, 99, 1), id) ==
          Status::PriceOutOfRange);

    // Fill the only slot. An immediate order still needs a slot of its own, and
    // the pool is checked before the fill condition.
    CHECK(rest(book, Side::Sell, 160, 5) == Status::Ok);
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::IOC, 160, 1), id) ==
          Status::PoolExhausted);
    CHECK(book.submit(order(Side::Buy, OrderType::Limit, TimeInForce::IOC, 150, 1), id) ==
          Status::PoolExhausted);
    CHECK(book.submit(order(Side::Buy, OrderType::Market, TimeInForce::FOK, 0, 99), id) ==
          Status::PoolExhausted);
    CHECK(book.check_invariants());
}

}  // namespace

void run_order_type_tests() {
    test_add_limit_is_submit_limit_gtc();
    test_ioc_buy_fills_what_it_can_and_cancels_the_rest();
    test_ioc_sell_fills_what_it_can_and_cancels_the_rest();
    test_ioc_that_crosses_nothing_is_unfillable_and_leaves_no_trace();
    test_fok_that_exactly_fits_fills_completely();
    test_fok_one_unit_short_changes_nothing();
    test_fok_counts_only_liquidity_within_its_limit();
    test_fok_sell_side();
    test_fok_is_all_or_nothing_including_the_trade_buffer();
    test_market_order_into_an_empty_book_is_unfillable();
    test_market_gtc_is_refused();
    test_market_order_ignores_its_price_field();
    test_market_band_zero_trades_only_at_the_touch();
    test_market_band_stops_the_sweep();
    test_market_band_is_anchored_at_arrival();
    test_market_band_clamps_at_the_edge_of_the_book();
    test_market_fok_must_fill_within_the_band();
    test_validation_order();
}
