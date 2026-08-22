#include "ob/order_pool.hpp"

#include <utility>  // std::as_const

namespace ob {

OrderPool::OrderPool(std::uint32_t capacity) {
    slots_.assign(capacity, Order{});

    // Thread every slot onto the free list. Ascending order is not required for
    // correctness — it is chosen so a fresh pool hands out 0, 1, 2, ... which
    // makes test failures readable and early allocations cache-friendly.
    for (std::uint32_t i = 0; i < capacity; ++i) {
        slots_[i].next = (i + 1u < capacity) ? (i + 1u) : kNoSlot;
    }
    free_head_ = (capacity > 0u) ? 0u : kNoSlot;
}

std::uint32_t OrderPool::alloc() noexcept {
    const std::uint32_t slot = free_head_;
    if (slot == kNoSlot) return kNoSlot;  // exhausted

    Order& o = slots_[slot];
    free_head_ = o.next;  // unchain: while free, `next` was the free list

    o.next   = kNoSlot;   // hand the book a clean node
    o.prev   = kNoSlot;
    o.in_use = true;
    ++in_use_;
    // generation is NOT touched here. See release().
    return slot;
}

void OrderPool::release(std::uint32_t slot) noexcept {
    if (slot >= capacity()) return;
    Order& o = slots_[slot];
    if (!o.in_use) return;  // releasing twice must not put a cycle in the list

    // THE line of this step. Bumping the generation on *release* is what makes
    // every OrderId already handed out for this slot stop resolving. Bumping it
    // on allocate instead would also produce distinct ids and would also pass a
    // naive test — but a stale id would still match, and the caller would
    // cancel an order it has never heard of. (Wraps after 2^32 releases of one
    // slot; noted and accepted rather than unnoticed.)
    ++o.generation;

    o.in_use   = false;
    o.prev     = kNoSlot;
    o.quantity = Quantity{0};

    o.next     = free_head_;
    free_head_ = slot;
    --in_use_;
}

OrderId OrderPool::id_of(std::uint32_t slot) const noexcept {
    if (slot >= capacity()) return OrderId{};
    return OrderId::make(slot, slots_[slot].generation);
}

const Order* OrderPool::resolve(OrderId id) const noexcept {
    if (!id.valid()) return nullptr;

    const std::uint32_t slot = id.slot();
    if (slot >= capacity()) return nullptr;

    const Order& o = slots_[slot];
    if (!o.in_use) return nullptr;
    if (o.generation != id.generation()) return nullptr;  // stale handle (ABA)

    return &o;
}

Order* OrderPool::resolve(OrderId id) noexcept {
    // The const overload holds the logic; this one adds back the mutability the
    // caller already had. Safe by construction — *this is non-const here.
    return const_cast<Order*>(std::as_const(*this).resolve(id));
}

bool OrderPool::check_invariants() const noexcept {
    // 1. The cached counter agrees with a real scan. A cached count that can
    //    drift is exactly the bug this catches.
    std::uint32_t counted = 0;
    for (const Order& o : slots_) {
        if (o.in_use) ++counted;
    }
    if (counted != in_use_) return false;

    // 2. The free list is well formed: every node in range, every node free,
    //    and no cycle (the length bound is what makes this terminate).
    std::uint32_t walked = 0;
    std::uint32_t s = free_head_;
    while (s != kNoSlot) {
        if (s >= capacity()) return false;        // dangling index
        if (slots_[s].in_use) return false;       // a live order on the free list
        if (++walked > capacity()) return false;  // cycle
        s = slots_[s].next;
    }

    // 3. Nothing lost, nothing double-counted — SPEC I5 at the pool's level.
    return walked == free_count();
}
}  // namespace ob