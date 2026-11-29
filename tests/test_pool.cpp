// Step 2 — the order pool.
//
// Pure unit tests against OrderPool's public API. No friend declarations, no
// access to the book: the pool is a component with its own contract, so it gets
// tested like one.

#include "ob/order_pool.hpp"
#include "suites.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace ob;

namespace {

// --- construction ------------------------------------------------------------

void test_pool_starts_empty_and_consistent() {
    const char* CTX = "pool: a fresh pool is entirely free";
    OrderPool pool{4};

    CHECK(pool.capacity() == 4);
    CHECK(pool.in_use_count() == 0);
    CHECK(pool.free_count() == 4);
    CHECK(pool.has_free_slot());
    CHECK(pool.check_invariants());
}

void test_pool_zero_capacity_degrades_cleanly() {
    const char* CTX = "pool: capacity 0 refuses rather than crashes";
    OrderPool pool{0};

    CHECK(pool.capacity() == 0);
    CHECK(!pool.has_free_slot());
    CHECK(pool.alloc() == kNoSlot);
    CHECK(!pool.id_of(0).valid());
    CHECK(pool.resolve(OrderId::make(0, 0)) == nullptr);
    pool.release(0);  // must be a no-op, not a crash
    CHECK(pool.check_invariants());
}

// --- allocation --------------------------------------------------------------

void test_pool_hands_out_exactly_capacity_slots() {
    const char* CTX = "pool: an N-slot pool hands out N slots, then refuses";
    OrderPool pool{4};

    std::vector<std::uint32_t> slots;
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t s = pool.alloc();
        CHECK(s != kNoSlot);
        slots.push_back(s);
        CHECK(pool.check_invariants());
    }

    CHECK(pool.alloc() == kNoSlot);  // the N+1st fails
    CHECK(!pool.has_free_slot());
    CHECK(pool.in_use_count() == 4);
    CHECK(pool.free_count() == 0);

    // Every slot handed out is a distinct slot.
    std::sort(slots.begin(), slots.end());
    CHECK(std::adjacent_find(slots.begin(), slots.end()) == slots.end());
    CHECK(pool.check_invariants());
}

void test_pool_hands_back_a_clean_node() {
    const char* CTX = "pool: an allocated slot arrives unlinked";
    OrderPool pool{4};

    const std::uint32_t slot = pool.alloc();
    CHECK(slot != kNoSlot);
    if (slot == kNoSlot) return;  // unchecked indexing follows; bail rather than crash

    const Order& o = pool[slot];
    CHECK(o.in_use);
    CHECK(o.next == kNoSlot);  // the free-list link must not leak into the FIFO
    CHECK(o.prev == kNoSlot);
    CHECK(o.quantity == Quantity{0});
}

void test_pool_live_id_resolves_and_foreign_ids_do_not() {
    const char* CTX = "pool: resolve accepts only a live, current handle";
    OrderPool pool{4};

    const std::uint32_t slot = pool.alloc();
    const OrderId id = pool.id_of(slot);
    CHECK(id.valid());
    CHECK(id.slot() == slot);
    CHECK(pool.resolve(id) != nullptr);

    CHECK(pool.resolve(OrderId{}) == nullptr);                    // never issued
    CHECK(pool.resolve(OrderId::make(9999, 0)) == nullptr);       // slot out of range
    CHECK(pool.resolve(OrderId::make(slot, id.generation() + 1)) == nullptr);  // wrong gen

    // A slot that exists but was never allocated has no live order in it.
    const std::uint32_t untouched = (slot == 0u) ? 1u : 0u;
    CHECK(pool.resolve(pool.id_of(untouched)) == nullptr);
}

// --- the ABA test: the reason this step exists -------------------------------

void test_pool_stale_id_dies_on_release() {
    const char* CTX = "pool: a released id never resolves again (ABA)";
    OrderPool pool{1};  // one slot, so reuse is forced

    const std::uint32_t slot = pool.alloc();
    CHECK(slot != kNoSlot);
    const OrderId old_id = pool.id_of(slot);
    CHECK(pool.resolve(old_id) != nullptr);

    pool.release(slot);
    CHECK(pool.resolve(old_id) == nullptr);  // nothing lives there now
    CHECK(pool.check_invariants());

    // The same slot comes back — it is the only one — under a new identity.
    const std::uint32_t again = pool.alloc();
    CHECK(again == slot);

    const OrderId new_id = pool.id_of(again);
    CHECK(new_id.slot() == old_id.slot());  // same storage
    CHECK(new_id != old_id);                // different identity
    CHECK(new_id.generation() == old_id.generation() + 1);
    CHECK(pool.resolve(new_id) != nullptr);
    CHECK(pool.resolve(old_id) == nullptr);  // and the stale id stays dead
    CHECK(pool.check_invariants());
}

void test_pool_double_release_is_harmless() {
    const char* CTX = "pool: releasing twice does not corrupt the free list";
    OrderPool pool{2};

    const std::uint32_t slot = pool.alloc();
    CHECK(slot != kNoSlot);
    if (slot == kNoSlot) return;

    const std::uint32_t gen_after_first = pool[slot].generation + 1u;

    pool.release(slot);
    pool.release(slot);  // no-op: no cycle, no second decrement

    CHECK(pool.free_count() == 2);
    CHECK(pool.in_use_count() == 0);
    CHECK(pool[slot].generation == gen_after_first);  // and only bumped once
    CHECK(pool.check_invariants());
}

void test_pool_release_out_of_range_is_harmless() {
    const char* CTX = "pool: releasing a bogus slot is ignored";
    OrderPool pool{2};

    pool.release(2);
    pool.release(kNoSlot);
    CHECK(pool.free_count() == 2);
    CHECK(pool.check_invariants());
}

// --- accounting (SPEC invariant I5, at the pool's level) ---------------------

void test_pool_accounting_holds_under_churn() {
    const char* CTX = "pool: in_use + free == capacity, after every operation";
    OrderPool pool{8};

    std::vector<std::uint32_t> live;
    for (int round = 0; round < 25; ++round) {
        for (int i = 0; i < 3; ++i) {
            const std::uint32_t s = pool.alloc();
            if (s != kNoSlot) live.push_back(s);
            CHECK(pool.check_invariants());
        }
        if (!live.empty()) {
            const std::size_t victim = live.size() / 2;  // not head, not tail
            pool.release(live[victim]);
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(victim));
            CHECK(pool.check_invariants());
        }
        CHECK(pool.in_use_count() + pool.free_count() == pool.capacity());
    }

    for (const std::uint32_t s : live) pool.release(s);
    CHECK(pool.in_use_count() == 0);
    CHECK(pool.free_count() == pool.capacity());
    CHECK(pool.check_invariants());
}

void test_pool_survives_full_drain_and_refill() {
    const char* CTX = "pool: drained and refilled, every slot comes back";
    OrderPool pool{4};

    std::vector<OrderId> ids;
    for (int i = 0; i < 4; ++i) ids.push_back(pool.id_of(pool.alloc()));
    for (const OrderId id : ids) {
        const Order* o = pool.resolve(id);
        CHECK(o != nullptr);
    }

    for (const OrderId id : ids) pool.release(id.slot());
    CHECK(pool.free_count() == 4);

    // Second generation of orders: all four slots available, none of the old
    // handles resolving.
    for (int i = 0; i < 4; ++i) CHECK(pool.alloc() != kNoSlot);
    for (const OrderId id : ids) CHECK(pool.resolve(id) == nullptr);
    CHECK(pool.check_invariants());
}

}  // namespace

void run_pool_tests() {
    test_pool_starts_empty_and_consistent();
    test_pool_zero_capacity_degrades_cleanly();
    test_pool_hands_out_exactly_capacity_slots();
    test_pool_hands_back_a_clean_node();
    test_pool_live_id_resolves_and_foreign_ids_do_not();
    test_pool_stale_id_dies_on_release();
    test_pool_double_release_is_harmless();
    test_pool_release_out_of_range_is_harmless();
    test_pool_accounting_holds_under_churn();
    test_pool_survives_full_drain_and_refill();
}
