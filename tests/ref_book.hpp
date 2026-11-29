#pragma once

// The reference model for differential testing (step 5b).
//
// Deliberately slow and deliberately obvious: std::map of std::list, linear
// scans, no caching, no pool, no indices, no derived state. It shares NO
// matching code with OrderBook — not even crosses() — because a model that
// reuses the code it is checking can only ever agree with it. Every rule here
// is transcribed from SPEC.md section 4, in the order the spec states it.
//
// It takes OrderIds from the real book as opaque labels: the real book mints
// them, the model only stores and compares them. That is enough to check FIFO
// order (through the ids on each trade) and stale-id rejection (a cancel
// succeeds only if that exact 64-bit value is resting here).

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <list>
#include <map>
#include <optional>
#include <vector>

#include "ob/types.hpp"

namespace ref {

using ob::OrderId;
using ob::Price;
using ob::Quantity;
using ob::Side;
using ob::Status;
using ob::Trade;

class RefBook {
public:
    RefBook(Price min_price, Price max_price, std::uint32_t capacity)
        : min_(min_price), max_(max_price), capacity_(capacity) {}

    // SPEC 4.1, transcribed.
    Status add_limit(Side side, Price price, Quantity qty, OrderId id) {
        if (qty.units == 0) return Status::ZeroQuantity;
        if (price < min_ || price > max_) return Status::PriceOutOfRange;
        // The incoming order needs a slot of its own before it matches, so a
        // pool full of resting orders rejects even an order that would only
        // take liquidity.
        if (resting_count() >= capacity_) return Status::PoolExhausted;

        std::uint64_t remaining = qty.units;
        Levels& opposing = (side == Side::Buy) ? asks_ : bids_;

        while (remaining > 0 && !opposing.empty()) {
            // Best opposing level: the lowest ask, or the highest bid.
            const auto level = (side == Side::Buy) ? opposing.begin()
                                                   : std::prev(opposing.end());
            const Price level_price = level->first;

            const bool crosses = (side == Side::Buy) ? (price >= level_price)
                                                     : (price <= level_price);
            if (!crosses) break;

            std::list<Resting>& queue = level->second;
            while (remaining > 0 && !queue.empty()) {
                Resting& maker = queue.front();  // earliest arrival
                const std::uint64_t fill = (remaining < maker.qty) ? remaining : maker.qty;

                Trade t;
                t.buy_id   = (side == Side::Buy) ? id : maker.id;
                t.sell_id  = (side == Side::Buy) ? maker.id : id;
                t.price    = level_price;  // the resting price
                t.quantity = Quantity{static_cast<std::uint32_t>(fill)};
                t.sequence = ++sequence_;
                trades_.push_back(t);

                remaining -= fill;
                maker.qty -= fill;
                if (maker.qty == 0) queue.pop_front();
            }
            if (queue.empty()) opposing.erase(level);
        }

        if (remaining > 0) {
            Levels& own = (side == Side::Buy) ? bids_ : asks_;
            own[price].push_back(Resting{id, remaining});
        }
        return Status::Ok;
    }

    // SPEC 4.2: Ok if and only if this exact id is resting here.
    Status cancel(OrderId id) {
        for (Levels* book_side : {&bids_, &asks_}) {
            for (auto level = book_side->begin(); level != book_side->end(); ++level) {
                std::list<Resting>& queue = level->second;
                for (auto it = queue.begin(); it != queue.end(); ++it) {
                    if (it->id == id) {
                        queue.erase(it);
                        if (queue.empty()) book_side->erase(level);
                        return Status::Ok;
                    }
                }
            }
        }
        return Status::UnknownOrder;
    }

    // --- queries, each computed from scratch, every time -------------------

    std::optional<Price> best_bid() const {
        if (bids_.empty()) return std::nullopt;
        return std::prev(bids_.end())->first;
    }

    std::optional<Price> best_ask() const {
        if (asks_.empty()) return std::nullopt;
        return asks_.begin()->first;
    }

    std::uint64_t quantity_at(Side side, Price price) const {
        const Levels& levels = (side == Side::Buy) ? bids_ : asks_;
        const auto level = levels.find(price);
        if (level == levels.end()) return 0;
        std::uint64_t sum = 0;
        for (const Resting& r : level->second) sum += r.qty;
        return sum;
    }

    std::uint32_t resting_count() const {
        std::uint32_t n = 0;
        for (const Levels* book_side : {&bids_, &asks_}) {
            for (const auto& level : *book_side) {
                n += static_cast<std::uint32_t>(level.second.size());
            }
        }
        return n;
    }

    bool is_resting(OrderId id) const {
        for (const Levels* book_side : {&bids_, &asks_}) {
            for (const auto& level : *book_side) {
                for (const Resting& r : level.second) {
                    if (r.id == id) return true;
                }
            }
        }
        return false;
    }

    const std::vector<Trade>& trades() const { return trades_; }
    void clear_trades() { trades_.clear(); }

private:
    struct Resting {
        OrderId       id{};
        std::uint64_t qty{0};
    };
    using Levels = std::map<Price, std::list<Resting>>;

    Price         min_;
    Price         max_;
    std::uint32_t capacity_;

    Levels bids_;
    Levels asks_;

    std::vector<Trade> trades_;
    std::uint64_t      sequence_{0};
};

}  // namespace ref
