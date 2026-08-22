#include "ob/order_book.hpp"

namespace ob {

// ===========================================================================
// STEP 1: scaffolding only.
//
// The constructor is real — it reserves every byte the book will ever use, so
// that no later operation allocates. Everything below it is a stub returning
// Status::NotImplemented. The test suite is therefore expected to FAIL right
// now, and that is the point: the tests encode the spec before the code does.
//
// Step 2 fills in the order pool (alloc/release slots + generational ids).
// Step 3 fills in the price ladder (resting, best-price tracking).
// Step 4 fills in the matching loop.
// ===========================================================================

OrderBook::OrderBook(const Config& cfg) : cfg_(cfg) {
    const std::size_t num_levels =
        cfg.max_price.ticks >= cfg.min_price.ticks
            ? static_cast<std::size_t>(cfg.max_price.ticks - cfg.min_price.ticks) + 1u
            : 0u;

    bid_levels_.assign(num_levels, PriceLevel{});
    ask_levels_.assign(num_levels, PriceLevel{});

    pool_.assign(cfg.max_orders, Order{});
    for (std::uint32_t i = 0; i < cfg.max_orders; ++i) {
        pool_[i].next = (i + 1u < cfg.max_orders) ? (i + 1u) : kNoSlot;
    }
    free_head_ = cfg.max_orders > 0 ? 0u : kNoSlot;

    trades_.reserve(cfg.trade_capacity);
}

Status OrderBook::add_limit(Side, Price, Quantity, OrderId& out_id) {
    out_id = OrderId{};
    return Status::NotImplemented;
}

Status OrderBook::cancel(OrderId) {
    return Status::NotImplemented;
}

std::optional<Price> OrderBook::best_bid() const noexcept {
    if (best_bid_idx_ < 0) return std::nullopt;
    return Price{cfg_.min_price.ticks + best_bid_idx_};
}

std::optional<Price> OrderBook::best_ask() const noexcept {
    if (best_ask_idx_ < 0) return std::nullopt;
    return Price{cfg_.min_price.ticks + best_ask_idx_};
}

Quantity OrderBook::quantity_at(Side, Price) const noexcept {
    return Quantity{0};
}

std::uint32_t OrderBook::resting_order_count() const noexcept {
    return orders_in_book_;
}

std::span<const Trade> OrderBook::trades() const noexcept {
    return std::span<const Trade>{trades_};
}

void OrderBook::clear_trades() noexcept {
    trades_.clear();
}

bool OrderBook::check_invariants() const noexcept {
    // Real structural checks (I1-I6) land in step 3, once there is state to
    // check. This one holds from day one: the sequence counter is monotonic and
    // never rewinds, so it can never lag the number of buffered trades.
    return sequence_ >= trades_.size();
}

}  // namespace ob
