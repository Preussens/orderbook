#include "ob/order_book.hpp"

#include <algorithm>  // std::min
#include <cassert>
#include <initializer_list>
#include <limits>

namespace ob {
// ===========================================================================
// STEP 4: the matching engine is live.
//
// The constructor reserves every byte the book will ever use; nothing after it
// allocates. Slot lifetime lives in OrderPool, the price ladder and its
// invariants live below, and add_limit now crosses an incoming order against
// the opposing side before resting any residual. All six invariants are armed.
// ===========================================================================
OrderBook::OrderBook(const Config& cfg) : cfg_(cfg), pool_(cfg.max_orders) {
    // The ladder width, in unsigned arithmetic: for extreme ranges the signed
    // difference max - min overflows, which is undefined behaviour. A range that
    // is inverted, or too wide to hold as a flat ladder, gets zero levels, and
    // then rejects every price — level_index() checks the ladder, not the config.
    std::size_t num_levels = 0;
    if (cfg.max_price >= cfg.min_price) {
        const std::uint64_t width = static_cast<std::uint64_t>(cfg.max_price.ticks) -
                                    static_cast<std::uint64_t>(cfg.min_price.ticks);
        if (width < kMaxLadderWidth) num_levels = static_cast<std::size_t>(width) + 1u;
    }

    bid_levels_.assign(num_levels, PriceLevel{});
    ask_levels_.assign(num_levels, PriceLevel{});

    trades_.reserve(cfg.trade_capacity);
}

// ---------------------------------------------------------------------------
// The price ladder (step 3)
// ---------------------------------------------------------------------------

std::optional<std::size_t> OrderBook::level_index(Price price) const noexcept {
    if (price < cfg_.min_price) return std::nullopt;
    // Unsigned, so this cannot overflow however far apart the two prices are.
    const std::uint64_t offset = static_cast<std::uint64_t>(price.ticks) -
                                 static_cast<std::uint64_t>(cfg_.min_price.ticks);
    // Checked against the ladder actually allocated, not against max_price: if
    // the constructor refused the range, nothing can index past the end.
    if (offset >= bid_levels_.size()) return std::nullopt;
    return static_cast<std::size_t>(offset);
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
    OrderRequest req;
    req.side     = side;
    req.price    = price;
    req.quantity = qty;  // type and tif default to Limit / GTC
    return submit(req, out_id);
}

Status OrderBook::submit(const OrderRequest& req, OrderId& out_id) {
    out_id = OrderId{};
    const Side     side = req.side;
    const Side     opp  = opposite(side);
    const Quantity qty  = req.quantity;

    // --- validation (SPEC 4.1): in this order, before anything is mutated ---
    if (qty.units == 0) return Status::ZeroQuantity;
    if (req.type == OrderType::Market && req.tif == TimeInForce::GTC) {
        return Status::InvalidOrder;  // a market order never rests
    }
    if (req.type == OrderType::Limit && !level_index(req.price)) {
        return Status::PriceOutOfRange;  // the one range check
    }
    if (!pool_.has_free_slot()) return Status::PoolExhausted;

    // --- how far this order may trade: up to `limit` (buy), down to it (sell)
    // A Limit order's own price. A Market order's comes from the book at the
    // moment it arrives, and stays put: re-anchoring the band as the sweep goes
    // deeper would let the order creep away one band at a time.
    const std::int64_t top   = best_index(opp);  // best opposing level, -1 if none
    Price              limit = req.price;
    if (req.type == OrderType::Market) {
        if (top < 0) return Status::Unfillable;  // nothing to trade against
        limit = market_limit(side, price_at(static_cast<std::size_t>(top)));
    }
    const bool crosses_now =
        top >= 0 && crosses(side, limit, price_at(static_cast<std::size_t>(top)));

    // --- fill conditions, decided before a slot is taken ---------------------
    // An immediate order that cannot meet its condition is refused here, with
    // nothing changed: no trade, no slot, no generation spent.
    if (req.tif == TimeInForce::IOC && !crosses_now) return Status::Unfillable;
    if (req.tif == TimeInForce::FOK) {
        // Pass one of two: a read-only walk of the opposing side. Pass two is
        // the ordinary matching loop below, and it runs only if this says the
        // whole order fits. Check-then-commit means there is never a partial
        // fill to roll back — an undo path is where the worst bugs hide.
        const Liquidity liq = available_liquidity(side, limit, qty.units);
        if (liq.available < qty.units) return Status::Unfillable;
        // All-or-nothing includes the trade buffer: a fill that would not fit
        // is refused now, rather than stopped half way through.
        if (trades_.size() + liq.trades > cfg_.trade_capacity) return Status::TradeBufferFull;
    }
    // Any crossing order needs room for at least its first trade. (A buffer
    // that fills part-way through a sweep is the other TradeBufferFull, below.)
    if (crosses_now && trades_.size() >= cfg_.trade_capacity) return Status::TradeBufferFull;

    // The incoming order gets a slot up front, even if it fully fills and never
    // rests: that is what mints its OrderId, which the emitted trades carry and
    // the caller gets back. It is NOT enqueued yet — an aggressor is not in the
    // book while it is crossing. (This is the window where a slot is in use but
    // orders_in_book_ does not count it, which is why the two counters differ.)
    const std::uint32_t slot = pool_.alloc();
    if (slot == kNoSlot) return Status::PoolExhausted;  // unreachable; cheap insurance

    Order& incoming = pool_[slot];
    incoming.price    = limit;
    incoming.quantity = qty;
    incoming.side     = side;

    const OrderId incoming_id = pool_.id_of(slot);
    std::uint32_t remaining   = qty.units;

    // --- the crossing loop (SPEC 4.1) --------------------------------------
    while (remaining > 0) {
        const std::int64_t best = best_index(opp);
        if (best < 0) break;  // opposing side empty

        const Price resting_price = price_at(static_cast<std::size_t>(best));
        if (!crosses(side, limit, resting_price)) break;  // no longer crossing

        PriceLevel& level = levels(opp)[static_cast<std::size_t>(best)];

        // Consume this level's FIFO, head first — earliest arrival, time
        // priority. A partial fill of the head leaves it AT the head with
        // reduced quantity: queue position is not lost.
        while (remaining > 0 && level.head != kNoSlot) {
            const std::uint32_t resting_slot = level.head;
            Order& resting = pool_[resting_slot];

            // SPEC 5: a full trade buffer stops matching. The fills already
            // emitted stand; the residual is dropped rather than rested, because
            // resting it here would cross the book (we stopped mid-cross, not
            // because the prices stopped crossing) and violate I1. Book stays
            // consistent; incoming slot is released; out_id left invalid.
            if (trades_.size() >= cfg_.trade_capacity) {
                pool_.release(slot);
                return Status::TradeBufferFull;
            }

            const std::uint32_t fill = std::min(remaining, resting.quantity.units);

            // Emit FIRST, capturing `fill` before any decrement, so the recorded
            // quantity cannot be the post-decrement value. Trade prints at the
            // RESTING price: the passive side set the terms.
            Trade t;
            if (side == Side::Buy) {
                t.buy_id  = incoming_id;
                t.sell_id = pool_.id_of(resting_slot);
            } else {
                t.buy_id  = pool_.id_of(resting_slot);
                t.sell_id = incoming_id;
            }
            t.price    = resting_price;
            t.quantity = Quantity{fill};
            t.sequence = ++sequence_;
            trades_.push_back(t);

            remaining            -= fill;
            resting.quantity.units -= fill;
            level.total_qty      -= fill;

            if (resting.quantity.units == 0) {
                // Out of the book first, then out of the pool — the same order
                // cancel uses. unlink() subtracts the resting order's remaining
                // quantity (now 0, already taken off above) and, if this empties
                // the best level, advances the best index so the outer loop
                // picks up the next level on its next turn.
                unlink(resting_slot);
                pool_.release(resting_slot);
            }
        }
        // If the level did not empty, `remaining` hit 0 and the outer loop will
        // exit. If it emptied, unlink() already advanced best; we re-read it.
        // Either way the loop makes progress, so it cannot spin.
        assert((remaining == 0 || best_index(opp) != best) &&
               "matching loop failed to make progress");
    }

    // --- residual (SPEC 4.1): GTC rests it, IOC cancels it, FOK has none ----
    assert((req.tif != TimeInForce::FOK || remaining == 0) &&
           "FOK pass one promised a complete fill");
    if (remaining > 0 && req.tif == TimeInForce::GTC) {
        incoming.quantity = Quantity{remaining};  // what is left rests
        enqueue(slot);
    } else {
        pool_.release(slot);  // fully filled, or immediate: never rests
    }
    out_id = incoming_id;  // the caller gets the id the trades carry
    return Status::Ok;
}

// ---------------------------------------------------------------------------
// Order types (step 6)
// ---------------------------------------------------------------------------

OrderBook::Liquidity OrderBook::available_liquidity(Side side, Price limit,
                                                    std::uint32_t want) const noexcept {
    Liquidity          out;
    const Side         opp    = opposite(side);
    const auto&        ladder = levels(opp);
    const std::int64_t count  = static_cast<std::int64_t>(ladder.size());
    const std::int64_t step   = (side == Side::Buy) ? 1 : -1;  // asks worsen upward, bids downward

    for (std::int64_t i = best_index(opp); i >= 0 && i < count && out.available < want; i += step) {
        if (!crosses(side, limit, price_at(static_cast<std::size_t>(i)))) break;
        // Walk the orders rather than reading total_qty: the quantity alone
        // would answer "is there enough?", but not "how many trades will it
        // print?", and the trade buffer needs the second answer too.
        const PriceLevel& level = ladder[static_cast<std::size_t>(i)];
        for (std::uint32_t s = level.head; s != kNoSlot && out.available < want;
             s = pool_[s].next) {
            out.available += pool_[s].quantity.units;
            ++out.trades;  // every resting order touched prints one trade
        }
    }
    return out;
}

Price OrderBook::market_limit(Side side, Price best_opposing) const noexcept {
    // best_opposing is a live level, so it lies inside [min_price, max_price]
    // and the distance to either edge fits easily: the ladder is < 2^24 ticks.
    const std::uint64_t band = cfg_.market_band_ticks;
    if (side == Side::Buy) {
        const auto room = static_cast<std::uint64_t>(cfg_.max_price.ticks - best_opposing.ticks);
        return band >= room ? cfg_.max_price
                            : Price{best_opposing.ticks + static_cast<std::int64_t>(band)};
    }
    const auto room = static_cast<std::uint64_t>(best_opposing.ticks - cfg_.min_price.ticks);
    return band >= room ? cfg_.min_price
                        : Price{best_opposing.ticks - static_cast<std::int64_t>(band)};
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

    // I1 — no crossed book. Both sides map to price via the same offset, so the
    // price comparison is just the index comparison. If matching ever exits
    // early and leaves a bid at or above the best ask, this fires.
    if (best_bid_idx_ >= 0 && best_ask_idx_ >= 0 && best_bid_idx_ >= best_ask_idx_) {
        return false;
    }

    return sequence_ >= trades_.size();
}

} // namespace ob
