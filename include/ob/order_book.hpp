#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ob/order_pool.hpp"
#include "ob/types.hpp"

namespace ob {

class OrderBook {
public:
    struct Config {
        Price         min_price{0};
        Price         max_price{0};      // inclusive
        std::uint32_t max_orders{0};     // order pool capacity
        std::size_t   trade_capacity{0}; // trades buffered before clear_trades()
        // How far a Market order may trade from the best opposing price at
        // its arrival, in ticks (step 6). 0 means it trades only at the touch.
        std::uint32_t market_band_ticks{0};
    };

    explicit OrderBook(const Config& cfg);

    OrderBook(const OrderBook&)            = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&)                 = delete;
    OrderBook& operator=(OrderBook&&)      = delete;
    ~OrderBook()                           = default;

    // --- mutation -----------------------------------------------------------

    // Submit an order of any type and time in force (SPEC 4.1). Matches
    // against the opposing side, then rests, cancels or refuses the residual as
    // the time in force says. `out_id` is set on Ok and left invalid otherwise.
    [[nodiscard]] Status submit(const OrderRequest& req, OrderId& out_id);

    // A Limit / GTC order: shorthand for submit(), kept so every caller written
    // before step 6 compiles and behaves exactly as it did.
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
    // The widest tick range the flat ladder will allocate: 2^24 ticks is
    // 2 sides x 16 bytes x 16.7M levels = 512 MiB. Wider than that and a flat
    // array is the wrong structure (SPEC 7), so the book refuses the range.
    static constexpr std::uint64_t kMaxLadderWidth = std::uint64_t{1} << 24;
    // One entry per tick in [min_price, max_price], per side. Empty levels cost
    // memory but nothing else; that is the trade-off the flat ladder makes.
    struct PriceLevel {
        std::uint32_t head{kNoSlot};   // oldest resting order — matched first
        std::uint32_t tail{kNoSlot};   // newest resting order
        std::uint64_t total_qty{0};    // cached sum; invariant I4
    };

    // 4 + 4 + 8: four levels per 64-byte cache line, no padding (step 5e).
    static_assert(sizeof(PriceLevel) == 16, "PriceLevel changed size; re-check the layout");

    // --- price ladder (step 3) ----------------------------------------------

    // The ONLY place price <-> index arithmetic is allowed to happen. One
    // place means one possible off-by-one.
    [[nodiscard]] std::optional<std::size_t> level_index(Price price) const noexcept;
    [[nodiscard]] Price price_at(std::size_t index) const noexcept;

    [[nodiscard]] std::vector<PriceLevel>&       levels(Side side) noexcept;
    [[nodiscard]] const std::vector<PriceLevel>& levels(Side side) const noexcept;

    [[nodiscard]] std::int64_t&       best_index(Side side) noexcept;
    [[nodiscard]] const std::int64_t& best_index(Side side) const noexcept;

    // Append a live slot to the back of its level's FIFO and refresh the best
    // index. The order's price, quantity and side must already be written.
    void enqueue(std::uint32_t slot) noexcept;

    // Remove a live slot from its level's FIFO, fix the level's cached
    // quantity, and rescan the best index if that emptied the best level.
    void unlink(std::uint32_t slot) noexcept;

    // Walk outward from the current best index to the next occupied level.
    void rescan_best(Side side) noexcept;

    // --- order types (step 6) -----------------------------------------------

    // What an order limited at `limit` could take from the opposing side right
    // now, stopping as soon as `want` is reached: how much, and how many trades
    // taking it would print. FOK's first pass. It is const, so the compiler —
    // not discipline — guarantees the feasibility check cannot change the book.
    struct Liquidity {
        std::uint64_t available{0};
        std::size_t   trades{0};
    };
    [[nodiscard]] Liquidity available_liquidity(Side side, Price limit,
                                                std::uint32_t want) const noexcept;

    // The furthest price a Market order may trade at: market_band_ticks from
    // the best opposing price at its arrival, clamped to the book's range.
    [[nodiscard]] Price market_limit(Side side, Price best_opposing) const noexcept;

    Config cfg_{};

    std::vector<PriceLevel> bid_levels_;
    std::vector<PriceLevel> ask_levels_;

    // -1 means "this side is empty". Indices into the ladders above.
    std::int64_t best_bid_idx_{-1};
    std::int64_t best_ask_idx_{-1};

    OrderPool     pool_;
    std::uint32_t orders_in_book_{0};

    std::vector<Trade> trades_;
    std::uint64_t      sequence_{0};
};

}  // namespace ob
