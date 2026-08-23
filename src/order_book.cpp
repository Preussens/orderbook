#include "ob/order_book.hpp"

#include <initializer_list>
#include <limits>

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

// ---------------------------------------------------------------------------
// The price ladder (step 3)
// ---------------------------------------------------------------------------

std::optional<std::size_t> OrderBook::level_index(Price price) const noexcept {
    if (price < cfg_.min_price || price > cfg_.max_price) return std::nullopt;
    return static_cast<std::size_t>(price.ticks - cfg_.min_price.ticks);
}

Price OrderBook::price_at(std::size_t index) const noexcept {
    return Price{cfg_.min_price.ticks + static_cast<std::int64_t>(index)};
}

std::vector<OrderBook::PriceLevel>& OrderBook::levels(Side side) noexcept {
    return side == Side::Buy ? bid_levels_ : ask_levels_;
}

const std::vector<OrderBook::PriceLevel>& OrderBook::levels(Side side) const noexcept {
    return side == Side::Buy ? bid_levels_ : ask_levels_;
}

std::int64_t& OrderBook::best_index(Side side) noexcept {
    return side == Side::Buy ? best_bid_idx_ : best_ask_idx_;
}

const std::int64_t& OrderBook::best_index(Side side) const noexcept {
    return side == Side::Buy ? best_bid_idx_ : best_ask_idx_;
}

void OrderBook::enqueue(std::uint32_t slot) noexcept {
    Order& o = pool_[slot];
    const std::optional<std::size_t> idx = level_index(o.price);
    if (!idx) return;  // unreachable: add_limit validated the price first

    PriceLevel& level = levels(o.side)[*idx];

    // Time priority: the newest order joins the BACK of the queue.
    o.next = kNoSlot;
    o.prev = level.tail;
    if (level.tail == kNoSlot) {
        level.head = slot;                 // first order at this price
    } else {
        pool_[level.tail].next = slot;
    }
    level.tail = slot;

    level.total_qty += o.quantity.units;
    ++orders_in_book_;

    // Buy wants the highest occupied level, Sell the lowest. -1 means empty.
    std::int64_t& best = best_index(o.side);
    const std::int64_t here = static_cast<std::int64_t>(*idx);
    if (best < 0) {
        best = here;
    } else if (o.side == Side::Buy) {
        if (here > best) best = here;
    } else {
        if (here < best) best = here;
    }
}

void OrderBook::unlink(std::uint32_t slot) noexcept {
    Order& o = pool_[slot];
    const std::optional<std::size_t> idx = level_index(o.price);
    if (!idx) return;

    PriceLevel& level = levels(o.side)[*idx];

    // The four cases (head / tail / both / neither) fall out of two
    // independent questions, not four branches: "who points at me from the
    // left?" and "who points at me from the right?"
    if (o.prev == kNoSlot) {
        level.head = o.next;               // I was the head
    } else {
        pool_[o.prev].next = o.next;
    }

    if (o.next == kNoSlot) {
        level.tail = o.prev;               // I was the tail
    } else {
        pool_[o.next].prev = o.prev;
    }

    o.next = kNoSlot;
    o.prev = kNoSlot;

    level.total_qty -= o.quantity.units;
    --orders_in_book_;

    // Rescan only if this level just emptied AND it was the best. A level
    // emptying in the middle of the book changes nothing about the top.
    if (level.head == kNoSlot) {
        if (best_index(o.side) == static_cast<std::int64_t>(*idx)) rescan_best(o.side);
    }
}

void OrderBook::rescan_best(Side side) noexcept {
    std::int64_t& best = best_index(side);
    if (best < 0) return;

    const std::vector<PriceLevel>& ladder = levels(side);
    const std::int64_t count = static_cast<std::int64_t>(ladder.size());

    if (side == Side::Buy) {
        // Bids: the next-best bid is the next occupied level BELOW.
        for (std::int64_t i = best - 1; i >= 0; --i) {
            if (ladder[static_cast<std::size_t>(i)].head != kNoSlot) { best = i; return; }
        }
    } else {
        // Asks: the next-best ask is the next occupied level ABOVE.
        for (std::int64_t i = best + 1; i < count; ++i) {
            if (ladder[static_cast<std::size_t>(i)].head != kNoSlot) { best = i; return; }
        }
    }
    best = -1;  // nothing left on this side
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

Status OrderBook::add_limit(Side side, Price price, Quantity qty, OrderId& out_id) {
    out_id = OrderId{};

    // SPEC 4.1: checked in this order, before anything is mutated.
    if (qty.units == 0)         return Status::ZeroQuantity;
    if (price < cfg_.min_price) return Status::PriceOutOfRange;
    if (price > cfg_.max_price) return Status::PriceOutOfRange;
    if (!pool_.has_free_slot()) return Status::PoolExhausted;

    const std::uint32_t slot = pool_.alloc();
    if (slot == kNoSlot) return Status::PoolExhausted;  // unreachable; cheap insurance

    Order& o = pool_[slot];
    o.price    = price;
    o.quantity = qty;
    o.side     = side;

    // Step 4 puts the matching loop here, before the residual rests. Until then
    // every order rests, so a crossing order produces a crossed book — which is
    // exactly why invariant I1 stays switched off this step.
    enqueue(slot);

    out_id = pool_.id_of(slot);
    return Status::Ok;
}

Status OrderBook::cancel(OrderId id) {
    if (pool_.resolve(id) == nullptr) return Status::UnknownOrder;

    unlink(id.slot());          // out of the book...
    pool_.release(id.slot());   // ...then out of the pool. Never the reverse:
                                // release() clears the quantity unlink() needs.
    return Status::Ok;
}

std::optional<Price> OrderBook::best_bid() const noexcept {
    if (best_bid_idx_ < 0) return std::nullopt;
    return price_at(static_cast<std::size_t>(best_bid_idx_));
}

std::optional<Price> OrderBook::best_ask() const noexcept {
    if (best_ask_idx_ < 0) return std::nullopt;
    return price_at(static_cast<std::size_t>(best_ask_idx_));
}

Quantity OrderBook::quantity_at(Side side, Price price) const noexcept {
    const std::optional<std::size_t> idx = level_index(price);
    if (!idx) return Quantity{0};  // SPEC 4.3: a query, not an assertion

    // total_qty is 64-bit so a deep level cannot silently wrap; Quantity is
    // 32-bit. -Wconversion forces the narrowing to be a decision, so: saturate.
    constexpr std::uint64_t kMaxQty = std::numeric_limits<std::uint32_t>::max();
    const std::uint64_t total = levels(side)[*idx].total_qty;
    return Quantity{static_cast<std::uint32_t>(total > kMaxQty ? kMaxQty : total)};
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
    // The pool proves its own half.
    if (!pool_.check_invariants()) return false;

    // I5 — pool accounting.
    if (orders_in_book_ + pool_.free_count() != pool_.capacity()) return false;

    std::uint32_t counted = 0;

    for (const Side side : {Side::Buy, Side::Sell}) {
        const std::vector<PriceLevel>& ladder = levels(side);
        std::int64_t observed_best = -1;

        for (std::size_t i = 0; i < ladder.size(); ++i) {
            const PriceLevel& level = ladder[i];

            // I2 — an unoccupied level carries nothing at all.
            if (level.head == kNoSlot) {
                if (level.tail != kNoSlot) return false;
                if (level.total_qty != 0) return false;
                continue;
            }
            if (level.tail == kNoSlot) return false;
            if (level.total_qty == 0) return false;

            // I6 — walk the queue forward, checking every backward link as we
            // go. I4 — accumulate the quantities to compare with the cache.
            std::uint64_t sum  = 0;
            std::uint32_t n    = 0;
            std::uint32_t prev = kNoSlot;
            std::uint32_t s    = level.head;
            while (s != kNoSlot) {
                if (s >= pool_.capacity()) return false;
                const Order& o = pool_[s];
                if (!o.in_use) return false;
                if (o.side != side) return false;
                if (o.prev != prev) return false;

                const std::optional<std::size_t> oi = level_index(o.price);
                if (!oi || *oi != i) return false;  // order filed at the wrong price

                sum += o.quantity.units;
                if (++n > pool_.capacity()) return false;  // cycle guard
                prev = s;
                s    = o.next;
            }
            if (prev != level.tail) return false;      // I6 — forward reached the tail
            if (sum != level.total_qty) return false;  // I4

            counted += n;

            const std::int64_t here = static_cast<std::int64_t>(i);
            if (side == Side::Buy) {
                if (here > observed_best) observed_best = here;
            } else if (observed_best < 0 || here < observed_best) {
                observed_best = here;
            }
        }

        // I3 — the cached best is the true extreme, and absent iff empty.
        if (best_index(side) != observed_best) return false;
    }

    if (counted != orders_in_book_) return false;

    // I1 (no crossed book) lands in step 4. With no matching, a crossed book is
    // legitimately reachable, so asserting it here would be asserting a bug.

    return sequence_ >= trades_.size();
}
}