#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include "ob/types.hpp"

namespace ob {

// "No slot." Shared by the pool's free list and the book's FIFO links, so it
// lives at namespace scope rather than inside either one. `inline constexpr`
// gives every translation unit the same object, with no ODR violation.
inline constexpr std::uint32_t kNoSlot = std::numeric_limits<std::uint32_t>::max();

// One order slot.
//
// Note the double duty on `next`. While a slot is FREE it belongs to the pool
// and chains the free list; while it is IN USE it belongs to the book and
// chains that price level's FIFO queue. That overlap is what makes the free
// list *intrusive* — no side array, not one extra byte — and it is safe only
// because the two owners never hold the field at the same time.
struct Order {
    Price         price{};
    Quantity      quantity{};
    std::uint32_t next{kNoSlot};
    std::uint32_t prev{kNoSlot};
    std::uint32_t generation{0};
    Side          side{Side::Buy};
    bool          in_use{false};
};

// 8 + 4 + 4 + 4 + 4 + 1 + 1 = 26 bytes of members, padded to 32. Two orders per
// 64-byte cache line. If a future edit pushes this to 40, queue traversal costs
// materially more memory traffic — so fail the build and make it a decision.
static_assert(sizeof(Order) == 32, "Order changed size; re-check the layout before accepting it");

// ---------------------------------------------------------------------------
// OrderPool — fixed-capacity slot allocator with generational handles.
//
// Owns every Order that exists. Hands out slot indices; the book links them
// into price levels. Allocation and release are each a handful of instructions
// and neither allocates: all storage is reserved in the constructor.
// ---------------------------------------------------------------------------

class OrderPool {
public:
    explicit OrderPool(std::uint32_t capacity);

    OrderPool(const OrderPool&)            = delete;
    OrderPool& operator=(const OrderPool&) = delete;
    OrderPool(OrderPool&&)                 = delete;
    OrderPool& operator=(OrderPool&&)      = delete;
    ~OrderPool()                           = default;

    // --- capacity -----------------------------------------------------------

    [[nodiscard]] std::uint32_t capacity() const noexcept {
        return static_cast<std::uint32_t>(slots_.size());
    }

    [[nodiscard]] std::uint32_t in_use_count() const noexcept {
        return in_use_;
    }

    [[nodiscard]] std::uint32_t free_count() const noexcept {
        return capacity() - in_use_;
    }

    [[nodiscard]] bool has_free_slot() const noexcept {
        return free_head_ != kNoSlot;
    }

    // --- lifetime -----------------------------------------------------------

    // Pops the free list. Returns kNoSlot when the pool is exhausted. The
    // returned slot has clean links and is marked in use; its payload
    // (price/quantity/side) is the caller's to fill.
    [[nodiscard]] std::uint32_t alloc() noexcept;

    // Pushes the slot back and bumps its generation, which is what kills every
    // OrderId already handed out for it. Safe to call on a slot that is already
    // free, or out of range: both are no-ops.
    void release(std::uint32_t slot) noexcept;

    // --- lookup -------------------------------------------------------------

    // The handle for a slot as it stands right now. Invalid id for a slot index
    // outside the pool.
    [[nodiscard]] OrderId id_of(std::uint32_t slot) const noexcept;

    // nullptr unless the id is valid, its slot is in range, that slot is in
    // use, and its generation still matches. One comparison chain, no hashing.
    [[nodiscard]] Order*       resolve(OrderId id) noexcept;
    [[nodiscard]] const Order* resolve(OrderId id) const noexcept;

    // Unchecked, like std::vector::operator[]. For a slot the caller allocated
    // itself and therefore already knows is live — the book does not pay to
    // re-validate indices it never let out of its hands.
    [[nodiscard]] Order&       operator[](std::uint32_t slot) noexcept { return slots_[slot]; }
    [[nodiscard]] const Order& operator[](std::uint32_t slot) const noexcept { return slots_[slot]; }

    // The pool's own half of SPEC invariant I5. O(capacity); test-only.
    [[nodiscard]] bool check_invariants() const noexcept;

private:
    std::vector<Order> slots_;
    std::uint32_t      free_head_{kNoSlot};
    std::uint32_t      in_use_{0};
};

}  // namespace ob
