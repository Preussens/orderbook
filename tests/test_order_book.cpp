// Tests are written against SPEC.md, not against the implementation. They are
// expected to fail until steps 2-4 land. Each test names the spec section it
// encodes so a failure points at a requirement, not just a line of code.

#include "ob/order_book.hpp"
#include "test_framework.hpp"

using namespace ob;
// Defined in tests/test_pool.cpp (step 2).
void run_pool_tests();
// Defined in tests/test_ladder.cpp (step 3).
void run_ladder_tests();
// Defined in tests/test_matching.cpp (step 4).
void run_matching_tests();

namespace {

OrderBook make_book() {
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{200};
    cfg.max_orders     = 64;
    cfg.trade_capacity = 256;
    return OrderBook{cfg};
}

// --- SPEC 4.1: rejection paths leave the book untouched ---------------------

void test_rejects_zero_quantity() {
    const char* CTX = "reject: zero quantity";
    OrderBook book = make_book();
    OrderId id;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{0}, id) == Status::ZeroQuantity);
    CHECK(!id.valid());
    CHECK(!book.best_bid().has_value());
    CHECK(book.check_invariants());
}

void test_rejects_price_out_of_range() {
    const char* CTX = "reject: price out of range";
    OrderBook book = make_book();
    OrderId id;

    CHECK(book.add_limit(Side::Buy, Price{99}, Quantity{10}, id) == Status::PriceOutOfRange);
    CHECK(book.add_limit(Side::Sell, Price{201}, Quantity{10}, id) == Status::PriceOutOfRange);
    CHECK(!id.valid());
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

// --- SPEC 4.1: a non-crossing order rests -----------------------------------

void test_resting_order_sets_top_of_book() {
    const char* CTX = "rest: single bid becomes best bid";
    OrderBook book = make_book();
    OrderId id;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, id) == Status::Ok);
    CHECK(id.valid());
    CHECK(book.best_bid() == Price{150});
    CHECK(!book.best_ask().has_value());
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{10});
    CHECK(book.resting_order_count() == 1);
    CHECK(book.trades().empty());
    CHECK(book.check_invariants());
}

void test_best_price_tracks_multiple_levels() {
    const char* CTX = "rest: best price across levels";
    OrderBook book = make_book();
    OrderId a, b, c;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{155}, Quantity{10}, b) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{145}, Quantity{10}, c) == Status::Ok);

    CHECK(book.best_bid() == Price{155});  // highest bid, not most recent

    OrderId x, y;
    CHECK(book.add_limit(Side::Sell, Price{180}, Quantity{10}, x) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{170}, Quantity{10}, y) == Status::Ok);

    CHECK(book.best_ask() == Price{170});  // lowest ask
    CHECK(book.check_invariants());
}

// --- SPEC 4.1: the matching loop --------------------------------------------

void test_full_fill_against_one_resting_order() {
    const char* CTX = "match: exact full fill";
    OrderBook book = make_book();
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{10}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{10}, taker) == Status::Ok);

    CHECK(book.trades().size() == 1);
    if (book.trades().size() == 1) {
        const Trade& t = book.trades()[0];
        CHECK(t.price == Price{160});
        CHECK(t.quantity == Quantity{10});
        CHECK(t.buy_id == taker);
        CHECK(t.sell_id == maker);
        CHECK(t.sequence == 1);
    }
    CHECK(!book.best_bid().has_value());
    CHECK(!book.best_ask().has_value());
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

void test_trade_executes_at_resting_price() {
    const char* CTX = "match: price improvement goes to the passive side";
    OrderBook book = make_book();
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{10}, maker) == Status::Ok);
    // Aggressive buy willing to pay 170, but the resting ask is at 160.
    CHECK(book.add_limit(Side::Buy, Price{170}, Quantity{10}, taker) == Status::Ok);

    CHECK(book.trades().size() == 1);
    if (book.trades().size() == 1) {
        CHECK(book.trades()[0].price == Price{160});  // resting price, not 170
    }
    CHECK(book.check_invariants());
}

void test_partial_fill_leaves_residual_resting() {
    const char* CTX = "match: incoming larger than resting";
    OrderBook book = make_book();
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{4}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{10}, taker) == Status::Ok);

    CHECK(book.trades().size() == 1);
    CHECK(!book.best_ask().has_value());          // maker fully consumed
    CHECK(book.best_bid() == Price{160});         // residual 6 rests
    CHECK(book.quantity_at(Side::Buy, Price{160}) == Quantity{6});
    CHECK(book.resting_order_count() == 1);
    CHECK(book.check_invariants());
}

void test_fifo_priority_within_a_level() {
    const char* CTX = "match: time priority at one price";
    OrderBook book = make_book();
    OrderId first, second, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, first) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, second) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{7}, taker) == Status::Ok);

    CHECK(book.trades().size() == 2);
    if (book.trades().size() == 2) {
        CHECK(book.trades()[0].sell_id == first);   // earliest arrival first
        CHECK(book.trades()[0].quantity == Quantity{5});
        CHECK(book.trades()[1].sell_id == second);
        CHECK(book.trades()[1].quantity == Quantity{2});
    }
    CHECK(book.quantity_at(Side::Sell, Price{160}) == Quantity{3});
    CHECK(book.check_invariants());
}

void test_walks_multiple_levels() {
    const char* CTX = "match: sweeping several price levels";
    OrderBook book = make_book();
    OrderId a, b, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{165}, Quantity{5}, b) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{165}, Quantity{8}, taker) == Status::Ok);

    CHECK(book.trades().size() == 2);
    if (book.trades().size() == 2) {
        CHECK(book.trades()[0].price == Price{160});  // best level consumed first
        CHECK(book.trades()[1].price == Price{165});
        CHECK(book.trades()[1].quantity == Quantity{3});
    }
    CHECK(book.quantity_at(Side::Sell, Price{165}) == Quantity{2});
    CHECK(book.check_invariants());
}

void test_no_match_when_prices_do_not_cross() {
    const char* CTX = "match: non-crossing prices rest on both sides";
    OrderBook book = make_book();
    OrderId bid, ask;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, bid) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{10}, ask) == Status::Ok);

    CHECK(book.trades().empty());
    CHECK(book.best_bid() == Price{150});
    CHECK(book.best_ask() == Price{160});
    CHECK(book.check_invariants());  // I1: book is not crossed
}

// --- SPEC 4.2: cancellation --------------------------------------------------

void test_cancel_removes_order_and_rescans_best() {
    const char* CTX = "cancel: best level empties, best price rescans";
    OrderBook book = make_book();
    OrderId top, next;

    CHECK(book.add_limit(Side::Buy, Price{155}, Quantity{10}, top) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, next) == Status::Ok);
    CHECK(book.best_bid() == Price{155});

    CHECK(book.cancel(top) == Status::Ok);
    CHECK(book.best_bid() == Price{150});
    CHECK(book.quantity_at(Side::Buy, Price{155}) == Quantity{0});
    CHECK(book.resting_order_count() == 1);
    CHECK(book.trades().empty());
    CHECK(book.check_invariants());
}

void test_double_cancel_is_rejected() {
    const char* CTX = "cancel: stale id detected by generation";
    OrderBook book = make_book();
    OrderId id;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{10}, id) == Status::Ok);
    CHECK(book.cancel(id) == Status::Ok);
    CHECK(book.cancel(id) == Status::UnknownOrder);
    CHECK(book.check_invariants());
}

void test_cancel_of_filled_order_is_rejected() {
    const char* CTX = "cancel: filled order is no longer cancellable";
    OrderBook book = make_book();
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{10}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{10}, taker) == Status::Ok);
    CHECK(book.cancel(maker) == Status::UnknownOrder);
    CHECK(book.cancel(taker) == Status::UnknownOrder);
    CHECK(book.check_invariants());
}

void test_cancel_of_never_issued_id_is_rejected() {
    const char* CTX = "cancel: default-constructed id";
    OrderBook book = make_book();
    CHECK(book.cancel(OrderId{}) == Status::UnknownOrder);
    CHECK(book.check_invariants());
}

// --- SPEC 4.1: pool exhaustion ----------------------------------------------

void test_pool_exhaustion() {
    const char* CTX = "pool: exhaustion is reported, not crashed on";
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{200};
    cfg.max_orders     = 2;
    cfg.trade_capacity = 16;
    OrderBook book{cfg};

    OrderId a, b, c;
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{151}, Quantity{1}, b) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{152}, Quantity{1}, c) == Status::PoolExhausted);
    CHECK(!c.valid());
    CHECK(book.resting_order_count() == 2);
    CHECK(book.check_invariants());

    // Freeing a slot must make it reusable.
    CHECK(book.cancel(a) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{152}, Quantity{1}, c) == Status::Ok);
    CHECK(book.check_invariants());
}

}  // namespace

int main() {
    run_pool_tests();
    run_ladder_tests();
    run_matching_tests();
    test_rejects_zero_quantity();
    test_rejects_price_out_of_range();
    test_resting_order_sets_top_of_book();
    test_best_price_tracks_multiple_levels();
    test_full_fill_against_one_resting_order();
    test_trade_executes_at_resting_price();
    test_partial_fill_leaves_residual_resting();
    test_fifo_priority_within_a_level();
    test_walks_multiple_levels();
    test_no_match_when_prices_do_not_cross();
    test_cancel_removes_order_and_rescans_best();
    test_double_cancel_is_rejected();
    test_cancel_of_filled_order_is_rejected();
    test_cancel_of_never_issued_id_is_rejected();
    test_pool_exhaustion();
    return tf::report();
}
