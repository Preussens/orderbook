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
// ===========================================================================
// STEP 2: the order pool is live.
//
// The constructor reserves every byte the book will ever use; nothing after it
// allocates. Slot lifetime and stale-id detection now live in OrderPool
// (include/ob/order_pool.hpp), so this file owns only book-level concerns.
//
// add_limit validates and stops; cancel resolves and stops. Step 3 fills in the
// price ladder (resting, best-price tracking, invariants I2-I6); step 4 fills
// in the matching loop and invariant I1.
// ===========================================================================

OrderBook::OrderBook(const Config& cfg) : cfg_(cfg), pool_(cfg.max_orders) {
    const std::size_t num_levels =
        cfg.max_price.ticks >= cfg.min_price.ticks
            ? static_cast<std::size_t>(cfg.max_price.ticks - cfg.min_price.ticks) + 1u
            : 0u;

    bid_levels_.assign(num_levels, PriceLevel{});
    ask_levels_.assign(num_levels, PriceLevel{});

    trades_.reserve(cfg.trade_capacity);
}

Status OrderBook::add_limit(Side side, Price price, Quantity qty, OrderId& out_id) {
    out_id = OrderId{};
    static_cast<void>(side);  // used from step 3, when the order actually rests

    // SPEC 4.1: these run in this order, before anything is mutated, so that a
    // rejection leaves the book byte-identical.
    if (qty.units == 0)         return Status::ZeroQuantity;
    if (price < cfg_.min_price) return Status::PriceOutOfRange;
    if (price > cfg_.max_price) return Status::PriceOutOfRange;
    if (!pool_.has_free_slot()) return Status::PoolExhausted;

    // Resting and matching land in steps 3 and 4. Deliberately nothing is
    // allocated yet — an alloc() here would leak a slot on every call.
    return Status::NotImplemented;
}

Status OrderBook::cancel(OrderId id) {
    const Order* order = pool_.resolve(id);
    if (order == nullptr) return Status::UnknownOrder;

    // Unlinking from the level FIFO and releasing the slot need the ladder,
    // which is step 3. A live id is recognised; it just cannot be removed yet.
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
    // The pool proves its own half. Composition, not duplication: the book does
    // not re-derive facts a component already guarantees about itself.
    if (!pool_.check_invariants()) return false;

    // I5 — pool accounting, at the book's level. Between operations every slot
    // is either resting in the book or free. (Mid-match this is legitimately
    // false, which is why it is checked here and not inside the matching loop.)
    if (orders_in_book_ + pool_.free_count() != pool_.capacity()) return false;

    // I2, I3, I4, I6 land in step 3, once there is a ladder to check.
    // I1 lands in step 4 — with no matching, a crossed book is reachable and legal.

    // Holds from day one: the sequence counter is monotonic and never rewinds,
    // so it cannot lag the number of buffered trades.
    return sequence_ >= trades_.size();
}

}  // namespace ob
