// Step 4 — the matching loop.
//
// The original suite (test_order_book.cpp) already covers the headline cases.
// These are the adversarial ones the playbook calls for: both directions
// symmetrically, multi-level sweeps with and without residual, exact exhaustion,
// a head==tail sweep, the trade-buffer-full path, and the I1 (no crossed book)
// guarantee. check_invariants() is the oracle after every mutation.

#include "ob/order_book.hpp"
#include "suites.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <vector>

using namespace ob;

namespace {

OrderBook make_book() {
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{200};
    cfg.max_orders     = 64;
    cfg.trade_capacity = 256;
    return OrderBook{cfg};
}

// --- crosses(): the one comparison that flips between sides ------------------

void test_crosses_predicate_both_directions() {
    const char* CTX = "crosses: buy pays up, sell accepts down";
    // A buy at 165 crosses an ask at or below 165; not one above.
    CHECK(crosses(Side::Buy, Price{165}, Price{160}));
    CHECK(crosses(Side::Buy, Price{165}, Price{165}));
    CHECK(!crosses(Side::Buy, Price{165}, Price{170}));
    // A sell at 165 crosses a bid at or above 165; not one below.
    CHECK(crosses(Side::Sell, Price{165}, Price{170}));
    CHECK(crosses(Side::Sell, Price{165}, Price{165}));
    CHECK(!crosses(Side::Sell, Price{165}, Price{160}));
}

// --- multi-level sweeps, both directions ------------------------------------

void test_sweep_three_levels_with_residual_buy() {
    const char* CTX = "match: buy sweeps three ask levels and rests the remainder";
    OrderBook book = make_book();
    OrderId a, b, c, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{161}, Quantity{5}, b) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{162}, Quantity{5}, c) == Status::Ok);

    // Wants 18; the book holds 15. Three full fills, residual 3 rests as a bid.
    CHECK(book.add_limit(Side::Buy, Price{162}, Quantity{18}, taker) == Status::Ok);

    CHECK(book.trades().size() == 3);
    if (book.trades().size() == 3) {
        CHECK(book.trades()[0].price == Price{160});
        CHECK(book.trades()[1].price == Price{161});
        CHECK(book.trades()[2].price == Price{162});
        CHECK(book.trades()[0].sequence == 1);
        CHECK(book.trades()[2].sequence == 3);
    }
    CHECK(!book.best_ask().has_value());        // asks fully consumed
    CHECK(book.best_bid() == Price{162});       // residual rests at the limit
    CHECK(book.quantity_at(Side::Buy, Price{162}) == Quantity{3});
    CHECK(book.resting_order_count() == 1);
    CHECK(book.check_invariants());
}

void test_sweep_three_levels_with_residual_sell() {
    const char* CTX = "match: sell sweeps three bid levels and rests the remainder";
    OrderBook book = make_book();
    OrderId a, b, c, taker;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{5}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{149}, Quantity{5}, b) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{148}, Quantity{5}, c) == Status::Ok);

    // Best bid is consumed first: 150, then 149, then 148.
    CHECK(book.add_limit(Side::Sell, Price{148}, Quantity{18}, taker) == Status::Ok);

    CHECK(book.trades().size() == 3);
    if (book.trades().size() == 3) {
        CHECK(book.trades()[0].price == Price{150});  // best bid first
        CHECK(book.trades()[1].price == Price{149});
        CHECK(book.trades()[2].price == Price{148});
    }
    CHECK(!book.best_bid().has_value());
    CHECK(book.best_ask() == Price{148});
    CHECK(book.quantity_at(Side::Sell, Price{148}) == Quantity{3});
    CHECK(book.check_invariants());
}

void test_exact_exhaustion_leaves_side_empty() {
    const char* CTX = "match: an order that exactly exhausts the book leaves nothing";
    OrderBook book = make_book();
    OrderId a, b, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{161}, Quantity{5}, b) == Status::Ok);

    CHECK(book.add_limit(Side::Buy, Price{161}, Quantity{10}, taker) == Status::Ok);

    CHECK(book.trades().size() == 2);
    CHECK(!book.best_ask().has_value());   // consumed exactly
    CHECK(!book.best_bid().has_value());   // nothing left to rest
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

void test_sweep_consumes_a_sole_order_head_equals_tail() {
    const char* CTX = "match: a level whose head is also its tail is consumed cleanly";
    OrderBook book = make_book();
    OrderId lonely, next, taker;

    // 160 holds exactly one order (head == tail). 161 holds another.
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{4}, lonely) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{161}, Quantity{4}, next) == Status::Ok);

    CHECK(book.add_limit(Side::Buy, Price{161}, Quantity{6}, taker) == Status::Ok);

    CHECK(book.trades().size() == 2);
    CHECK(book.best_ask() == Price{161});
    CHECK(book.quantity_at(Side::Sell, Price{161}) == Quantity{2});  // 4 - 2
    CHECK(!book.best_bid().has_value());  // taker fully filled, no residual
    CHECK(book.check_invariants());
}

// --- SPEC 5: the trade buffer -----------------------------------------------

void test_trade_buffer_full_stops_matching() {
    const char* CTX = "match: a full trade buffer stops the sweep, book stays consistent";
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{200};
    cfg.max_orders     = 16;
    cfg.trade_capacity = 1;   // room for exactly one trade
    OrderBook book{cfg};

    OrderId a, b;
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, a) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{161}, Quantity{5}, b) == Status::Ok);

    // Would produce two trades; the buffer holds one.
    OrderId reject;
    CHECK(book.add_limit(Side::Buy, Price{161}, Quantity{10}, reject) == Status::TradeBufferFull);
    CHECK(!reject.valid());                 // rejected: no id handed back

    CHECK(book.trades().size() == 1);       // the first fill stands — it happened
    if (book.trades().size() == 1) {
        CHECK(book.trades()[0].price == Price{160});
    }
    // Book left consistent: the first ask was consumed, the second remains, no
    // crossed residual.
    CHECK(book.quantity_at(Side::Sell, Price{160}) == Quantity{0});
    CHECK(book.best_ask() == Price{161});
    CHECK(!book.best_bid().has_value());
    CHECK(book.check_invariants());         // I1 in particular
}

// --- a fully-filled order's id ----------------------------------------------

void test_fully_filled_taker_id_is_returned_then_stale() {
    const char* CTX = "match: the taker gets its id back, but the slot is already freed";
    OrderBook book = make_book();
    OrderId maker, taker;

    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{10}, maker) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{10}, taker) == Status::Ok);

    CHECK(taker.valid());                         // an id was assigned...
    if (book.trades().size() == 1) {
        CHECK(book.trades()[0].buy_id == taker);  // ...and the trade carries it
        CHECK(book.trades()[0].sell_id == maker);
    }
    // ...but a fully-filled order never rested, so cancelling it is UnknownOrder.
    CHECK(book.cancel(taker) == Status::UnknownOrder);
    CHECK(book.cancel(maker) == Status::UnknownOrder);
    CHECK(book.check_invariants());
}

// --- I1 under a near-miss ----------------------------------------------------

void test_resting_just_below_cross_does_not_trade() {
    const char* CTX = "match: a bid one tick under the ask rests, book not crossed";
    OrderBook book = make_book();
    OrderId ask, bid;

    CHECK(book.add_limit(Side::Sell, Price{161}, Quantity{5}, ask) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{5}, bid) == Status::Ok);

    CHECK(book.trades().empty());
    CHECK(book.best_bid() == Price{160});
    CHECK(book.best_ask() == Price{161});
    CHECK(book.check_invariants());  // I1: 160 < 161

    // One tick higher and it trades.
    OrderId cross;
    CHECK(book.add_limit(Side::Buy, Price{161}, Quantity{5}, cross) == Status::Ok);
    CHECK(book.trades().size() == 1);
    CHECK(!book.best_ask().has_value());
    CHECK(book.check_invariants());
}

void test_partial_fill_of_resting_keeps_queue_position() {
    const char* CTX = "match: a partially filled head keeps its place at the front";
    OrderBook book = make_book();
    OrderId first, second, taker;

    // Two orders at 160: `first` arrived earliest.
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, first) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{5}, second) == Status::Ok);

    // Take 3: `first` partially fills and must stay at the head with 2 left.
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{3}, taker) == Status::Ok);
    CHECK(book.quantity_at(Side::Sell, Price{160}) == Quantity{7});  // 2 + 5
    CHECK(book.check_invariants());

    // A second taker of 2 must finish `first` before touching `second`.
    OrderId taker2;
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{2}, taker2) == Status::Ok);
    CHECK(book.trades().size() == 2);
    if (book.trades().size() == 2) {
        CHECK(book.trades()[1].sell_id == first);  // still first in line
    }
    CHECK(book.quantity_at(Side::Sell, Price{160}) == Quantity{5});  // only `second` left
    CHECK(book.check_invariants());
}

}  // namespace

void run_matching_tests() {
    test_crosses_predicate_both_directions();
    test_sweep_three_levels_with_residual_buy();
    test_sweep_three_levels_with_residual_sell();
    test_exact_exhaustion_leaves_side_empty();
    test_sweep_consumes_a_sole_order_head_equals_tail();
    test_trade_buffer_full_stops_matching();
    test_fully_filled_taker_id_is_returned_then_stale();
    test_resting_just_below_cross_does_not_trade();
    test_partial_fill_of_resting_keeps_queue_position();
}
