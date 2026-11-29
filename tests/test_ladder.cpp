// Step 3 — the price ladder.
//
// These use NON-CROSSING prices only. Matching is step 4; a crossing order here
// would legitimately produce a crossed book and the tests would be asserting
// behaviour that does not exist yet.
//
// The oracle for FIFO integrity is check_invariants() (I6), not the trade
// stream — there are no trades yet. That is precisely why the invariant checker
// is built in this step: it is the only thing that can see a corrupted queue.

#include "ob/order_book.hpp"
#include "suites.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <vector>

using namespace ob;

namespace {

OrderBook make_ladder_book() {
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{200};
    cfg.max_orders     = 64;
    cfg.trade_capacity = 256;
    return OrderBook{cfg};
}

// Rest `count` orders of 1 unit each at one price, returning their ids.
std::vector<OrderId> rest_many(OrderBook& book, Side side, Price price,
                               std::uint32_t count, const char* ctx) {
    const char* CTX = ctx;
    std::vector<OrderId> ids;
    for (std::uint32_t i = 0; i < count; ++i) {
        OrderId id;
        CHECK(book.add_limit(side, price, Quantity{1}, id) == Status::Ok);
        ids.push_back(id);
    }
    return ids;
}

// --- SPEC 4.2: the four unlink cases, each on its own ------------------------

void test_ladder_cancel_head_of_a_level() {
    const char* CTX = "ladder: cancel the head of a three-order level";
    OrderBook book = make_ladder_book();

    const std::vector<OrderId> ids = rest_many(book, Side::Buy, Price{150}, 3, CTX);
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{3});

    CHECK(book.cancel(ids[0]) == Status::Ok);
    CHECK(book.check_invariants());  // I6: the survivors are still a valid list
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{2});
    CHECK(book.resting_order_count() == 2);
    CHECK(book.best_bid() == Price{150});  // level is not empty, top unchanged
}

void test_ladder_cancel_tail_of_a_level() {
    const char* CTX = "ladder: cancel the tail of a three-order level";
    OrderBook book = make_ladder_book();

    const std::vector<OrderId> ids = rest_many(book, Side::Buy, Price{150}, 3, CTX);

    CHECK(book.cancel(ids[2]) == Status::Ok);
    CHECK(book.check_invariants());
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{2});
    CHECK(book.resting_order_count() == 2);
}

void test_ladder_cancel_middle_of_a_level() {
    const char* CTX = "ladder: cancel the middle of a three-order level";
    OrderBook book = make_ladder_book();

    const std::vector<OrderId> ids = rest_many(book, Side::Buy, Price{150}, 3, CTX);

    CHECK(book.cancel(ids[1]) == Status::Ok);
    CHECK(book.check_invariants());  // head->tail must now skip the hole
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{2});

    // ...and the survivors are still individually cancellable, in either order.
    CHECK(book.cancel(ids[2]) == Status::Ok);
    CHECK(book.check_invariants());
    CHECK(book.cancel(ids[0]) == Status::Ok);
    CHECK(book.check_invariants());
    CHECK(book.resting_order_count() == 0);
    CHECK(!book.best_bid().has_value());
}

void test_ladder_cancel_sole_order_empties_the_side() {
    const char* CTX = "ladder: the last order out leaves the side empty";
    OrderBook book = make_ladder_book();
    OrderId bid, ask;

    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{7}, bid) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{7}, ask) == Status::Ok);
    CHECK(book.best_bid() == Price{150});
    CHECK(book.best_ask() == Price{160});

    CHECK(book.cancel(bid) == Status::Ok);
    CHECK(!book.best_bid().has_value());  // I3: absent iff the side is empty
    CHECK(book.best_ask() == Price{160}); // the other side is untouched
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{0});
    CHECK(book.check_invariants());

    CHECK(book.cancel(ask) == Status::Ok);
    CHECK(!book.best_ask().has_value());
    CHECK(book.resting_order_count() == 0);
    CHECK(book.check_invariants());
}

// --- SPEC 4.2: rescan direction, both sides ---------------------------------

void test_ladder_rescan_walks_the_right_way_for_bids() {
    const char* CTX = "ladder: bid rescan walks DOWN to the next occupied level";
    OrderBook book = make_ladder_book();
    OrderId top, mid, low;

    CHECK(book.add_limit(Side::Buy, Price{140}, Quantity{1}, low) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, mid) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{1}, top) == Status::Ok);
    CHECK(book.best_bid() == Price{160});

    CHECK(book.cancel(top) == Status::Ok);
    CHECK(book.best_bid() == Price{150});  // down, not up
    CHECK(book.check_invariants());

    CHECK(book.cancel(mid) == Status::Ok);
    CHECK(book.best_bid() == Price{140});  // and skips nothing on the way
    CHECK(book.check_invariants());
}

void test_ladder_rescan_walks_the_right_way_for_asks() {
    const char* CTX = "ladder: ask rescan walks UP to the next occupied level";
    OrderBook book = make_ladder_book();
    OrderId low, mid, high;

    CHECK(book.add_limit(Side::Sell, Price{180}, Quantity{1}, high) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{170}, Quantity{1}, mid) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{160}, Quantity{1}, low) == Status::Ok);
    CHECK(book.best_ask() == Price{160});

    CHECK(book.cancel(low) == Status::Ok);
    CHECK(book.best_ask() == Price{170});  // up, not down
    CHECK(book.check_invariants());

    CHECK(book.cancel(mid) == Status::Ok);
    CHECK(book.best_ask() == Price{180});
    CHECK(book.check_invariants());
}

void test_ladder_rescan_skips_a_wide_gap() {
    const char* CTX = "ladder: rescan crosses many empty levels";
    OrderBook book = make_ladder_book();
    OrderId far, near;

    CHECK(book.add_limit(Side::Buy, Price{101}, Quantity{1}, far) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{199}, Quantity{1}, near) == Status::Ok);
    CHECK(book.best_bid() == Price{199});

    CHECK(book.cancel(near) == Status::Ok);
    CHECK(book.best_bid() == Price{101});  // 97 empty levels in between
    CHECK(book.check_invariants());
}

void test_ladder_cancelling_a_non_best_level_leaves_the_top_alone() {
    const char* CTX = "ladder: emptying a mid-book level does not move the top";
    OrderBook book = make_ladder_book();
    OrderId top, mid;

    CHECK(book.add_limit(Side::Buy, Price{160}, Quantity{1}, top) == Status::Ok);
    CHECK(book.add_limit(Side::Buy, Price{150}, Quantity{1}, mid) == Status::Ok);

    CHECK(book.cancel(mid) == Status::Ok);
    CHECK(book.best_bid() == Price{160});
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{0});
    CHECK(book.check_invariants());
}

// --- boundaries --------------------------------------------------------------

void test_ladder_boundary_prices_are_usable() {
    const char* CTX = "ladder: min_price and max_price both rest (max is inclusive)";
    OrderBook book = make_ladder_book();
    OrderId at_min, at_max;

    CHECK(book.add_limit(Side::Buy, Price{100}, Quantity{3}, at_min) == Status::Ok);
    CHECK(book.add_limit(Side::Sell, Price{200}, Quantity{3}, at_max) == Status::Ok);

    CHECK(book.best_bid() == Price{100});
    CHECK(book.best_ask() == Price{200});
    CHECK(book.quantity_at(Side::Buy, Price{100}) == Quantity{3});
    CHECK(book.quantity_at(Side::Sell, Price{200}) == Quantity{3});
    CHECK(book.check_invariants());

    // One tick outside either end is still a rejection, not a wrap.
    OrderId reject;
    CHECK(book.add_limit(Side::Buy, Price{99}, Quantity{1}, reject) == Status::PriceOutOfRange);
    CHECK(book.add_limit(Side::Sell, Price{201}, Quantity{1}, reject) == Status::PriceOutOfRange);
    CHECK(book.check_invariants());
}

void test_ladder_single_tick_book() {
    const char* CTX = "ladder: a one-tick book (min == max) works";
    OrderBook::Config cfg;
    cfg.min_price      = Price{100};
    cfg.max_price      = Price{100};
    cfg.max_orders     = 4;
    cfg.trade_capacity = 8;
    OrderBook book{cfg};

    OrderId id;
    CHECK(book.add_limit(Side::Buy, Price{100}, Quantity{5}, id) == Status::Ok);
    CHECK(book.best_bid() == Price{100});
    CHECK(book.check_invariants());

    CHECK(book.cancel(id) == Status::Ok);
    CHECK(!book.best_bid().has_value());
    CHECK(book.check_invariants());
}

void test_ladder_quantity_at_out_of_range_is_zero_not_an_error() {
    const char* CTX = "ladder: quantity_at is a query, not an assertion";
    OrderBook book = make_ladder_book();

    CHECK(book.quantity_at(Side::Buy, Price{99}) == Quantity{0});
    CHECK(book.quantity_at(Side::Sell, Price{201}) == Quantity{0});
    CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{0});  // in range, empty
    CHECK(book.check_invariants());
}

// --- reuse -------------------------------------------------------------------

void test_ladder_is_reusable_after_a_full_clear() {
    const char* CTX = "ladder: rest, clear everything, rest again";
    OrderBook book = make_ladder_book();

    for (int cycle = 0; cycle < 3; ++cycle) {
        const std::vector<OrderId> bids = rest_many(book, Side::Buy, Price{150}, 4, CTX);
        const std::vector<OrderId> asks = rest_many(book, Side::Sell, Price{160}, 4, CTX);
        CHECK(book.resting_order_count() == 8);
        CHECK(book.best_bid() == Price{150});
        CHECK(book.best_ask() == Price{160});
        CHECK(book.check_invariants());

        for (const OrderId id : bids) CHECK(book.cancel(id) == Status::Ok);
        for (const OrderId id : asks) CHECK(book.cancel(id) == Status::Ok);

        CHECK(book.resting_order_count() == 0);
        CHECK(!book.best_bid().has_value());
        CHECK(!book.best_ask().has_value());
        CHECK(book.quantity_at(Side::Buy, Price{150}) == Quantity{0});
        CHECK(book.check_invariants());
    }
}

void test_ladder_cancel_in_reverse_arrival_order() {
    const char* CTX = "ladder: unlinking from the back forwards";
    OrderBook book = make_ladder_book();

    std::vector<OrderId> ids = rest_many(book, Side::Sell, Price{170}, 6, CTX);
    for (std::size_t i = ids.size(); i-- > 0;) {
        CHECK(book.cancel(ids[i]) == Status::Ok);
        CHECK(book.check_invariants());
    }
    CHECK(!book.best_ask().has_value());
    CHECK(book.resting_order_count() == 0);
}

void test_ladder_stale_ids_after_cancel_stay_dead() {
    const char* CTX = "ladder: cancel releases the slot, so the id goes stale";
    OrderBook book = make_ladder_book();

    std::vector<OrderId> ids = rest_many(book, Side::Buy, Price{150}, 3, CTX);
    for (const OrderId id : ids) CHECK(book.cancel(id) == Status::Ok);
    for (const OrderId id : ids) CHECK(book.cancel(id) == Status::UnknownOrder);
    CHECK(book.check_invariants());
}

}  // namespace

void run_ladder_tests() {
    test_ladder_cancel_head_of_a_level();
    test_ladder_cancel_tail_of_a_level();
    test_ladder_cancel_middle_of_a_level();
    test_ladder_cancel_sole_order_empties_the_side();
    test_ladder_rescan_walks_the_right_way_for_bids();
    test_ladder_rescan_walks_the_right_way_for_asks();
    test_ladder_rescan_skips_a_wide_gap();
    test_ladder_cancelling_a_non_best_level_leaves_the_top_alone();
    test_ladder_boundary_prices_are_usable();
    test_ladder_single_tick_book();
    test_ladder_quantity_at_out_of_range_is_zero_not_an_error();
    test_ladder_is_reusable_after_a_full_clear();
    test_ladder_cancel_in_reverse_arrival_order();
    test_ladder_stale_ids_after_cancel_stay_dead();
}
