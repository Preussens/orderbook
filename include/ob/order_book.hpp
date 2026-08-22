#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "ob/types.hpp"

namespace ob {

class OrderBook {
public:
    struct Config {
        Price         min_price{0};
        Price         max_price{0};      // inclusive
        std::uint32_t max_orders{0};     // order pool capacity
        std::size_t   trade_capacity{0}; // trades buffered before clear_trades()
    };

    explicit OrderBook(const Config& cfg);

    OrderBook(const OrderBook&)            = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&)                 = delete;
    OrderBook& operator=(OrderBook&&)      = delete;
    ~OrderBook()                           = default;

    // --- mutation -----------------------------------------------------------

    // Submit a limit order. Matches against the opposing side, then rests any
    // residual. `out_id` is set on success and left invalid on rejection.
    [[nodiscard]] Status add_limit(Side side, Price price, Quantity qty, OrderId& out_id);

    // Cancel a resting order. Returns UnknownOrder for stale, already-filled,
    // or already-cancelled ids.
    [[nodiscard]] Status cancel(OrderId id);

    // --- queries ------------------------------------------------------------

    [[nodiscard]] std::optional<Price> best_bid() const noexcept;
    [[nodiscard]] std::optional<Price> best_ask() const noexcept;

    // Aggregate resting quantity at one price. Zero for an empty or
    // out-of-range price — a query, not an assertion.
    [[nodiscard]] Quantity quantity_at(Side side, Price price) const noexcept;

    [[nodiscard]] std::uint32_t resting_order_count() const noexcept;

    [[nodiscard]] std::span<const Trade> trades() const noexcept;
    void clear_trades() noexcept;

    // Verifies every invariant in SPEC.md section 3. Test-only; O(book size).
    [[nodiscard]] bool check_invariants() const noexcept;

private:
    static constexpr std::uint32_t kNoSlot = std::numeric_limits<std::uint32_t>::max();

    // One entry per pool slot. `next`/`prev` are slot indices, not pointers:
    // 4 bytes instead of 8, and they stay valid across any reallocation.
    struct Order {
        Price         price{};
        Quantity      quantity{};
        std::uint32_t next{kNoSlot};
        std::uint32_t prev{kNoSlot};
        std::uint32_t generation{0};
        Side          side{Side::Buy};
        bool          in_use{false};
    };

    // One entry per tick in [min_price, max_price], per side. Empty levels cost
    // memory but nothing else; that is the trade-off the flat ladder makes.
    struct PriceLevel {
        std::uint32_t head{kNoSlot};   // oldest resting order — matched first
        std::uint32_t tail{kNoSlot};   // newest resting order
        std::uint64_t total_qty{0};    // cached sum; invariant I4
    };

    Config cfg_{};

    std::vector<PriceLevel> bid_levels_;
    std::vector<PriceLevel> ask_levels_;

    // -1 means "this side is empty". Indices into the ladders above.
    std::int64_t best_bid_idx_{-1};
    std::int64_t best_ask_idx_{-1};

    std::vector<Order> pool_;
    std::uint32_t      free_head_{kNoSlot};  // intrusive free list via Order::next
    std::uint32_t      orders_in_book_{0};

    std::vector<Trade> trades_;
    std::uint64_t      sequence_{0};
};

}  // namespace ob
