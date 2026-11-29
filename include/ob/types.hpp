#pragma once

#include <type_traits>
#include <compare>
#include <cstdint>
#include <limits>

namespace ob {

// ---------------------------------------------------------------------------
// Side
// ---------------------------------------------------------------------------

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

// ---------------------------------------------------------------------------
// Price — an integer tick count, never a float.
//
// The explicit constructor is the whole point: it makes `add_limit(book, 100,
// 50)` a compile error, so you can never silently swap a price and a quantity.
// ---------------------------------------------------------------------------

struct Price {
    std::int64_t ticks{0};

    constexpr Price() noexcept = default;
    constexpr explicit Price(std::int64_t t) noexcept : ticks(t) {}

    constexpr auto operator<=>(const Price&) const noexcept = default;
};

// Does an incoming order at `limit` cross a resting order at `resting`?
// A buy crosses when it is willing to pay at least the ask; a sell crosses when
// it is willing to accept at most the bid. Isolated here so it can be unit
// tested on its own and so the one comparison that flips between sides lives in
// exactly one place.
[[nodiscard]] constexpr bool crosses(Side incoming, Price limit, Price resting) noexcept {
    return incoming == Side::Buy ? limit >= resting : limit <= resting;
}


// ---------------------------------------------------------------------------
// Quantity
// ---------------------------------------------------------------------------

struct Quantity {
    std::uint32_t units{0};

    constexpr Quantity() noexcept = default;
    constexpr explicit Quantity(std::uint32_t u) noexcept : units(u) {}

    constexpr auto operator<=>(const Quantity&) const noexcept = default;
};

// ---------------------------------------------------------------------------
// OrderId — generation | slot, packed into 64 bits.
//
// slot       : direct index into the order pool, so cancel is O(1).
// generation : bumped every time the slot is released, so an ID referring to a
//              dead order is detected instead of aliasing whatever now lives
//              in that slot.
// ---------------------------------------------------------------------------

class OrderId {
public:
    constexpr OrderId() noexcept = default;  // invalid

    [[nodiscard]] static constexpr OrderId make(std::uint32_t slot,
                                                std::uint32_t generation) noexcept {
        return OrderId{(static_cast<std::uint64_t>(generation) << 32) |
                       static_cast<std::uint64_t>(slot)};
    }

    [[nodiscard]] constexpr std::uint32_t slot() const noexcept {
        return static_cast<std::uint32_t>(raw_ & 0xFFFF'FFFFull);
    }

    [[nodiscard]] constexpr std::uint32_t generation() const noexcept {
        return static_cast<std::uint32_t>(raw_ >> 32);
    }

    [[nodiscard]] constexpr bool valid() const noexcept { return raw_ != kInvalid; }

    [[nodiscard]] constexpr std::uint64_t raw() const noexcept { return raw_; }

    constexpr auto operator<=>(const OrderId&) const noexcept = default;

private:
    static constexpr std::uint64_t kInvalid = std::numeric_limits<std::uint64_t>::max();

    constexpr explicit OrderId(std::uint64_t r) noexcept : raw_(r) {}

    std::uint64_t raw_{kInvalid};
};

// ---------------------------------------------------------------------------
// Status — every fallible operation returns one of these. No exceptions.
// ---------------------------------------------------------------------------

enum class Status : std::uint8_t {
    Ok = 0,
    ZeroQuantity,
    PriceOutOfRange,
    PoolExhausted,
    UnknownOrder,
    TradeBufferFull,
};

[[nodiscard]] constexpr const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok:              return "Ok";
        case Status::ZeroQuantity:    return "ZeroQuantity";
        case Status::PriceOutOfRange: return "PriceOutOfRange";
        case Status::PoolExhausted:   return "PoolExhausted";
        case Status::UnknownOrder:    return "UnknownOrder";
        case Status::TradeBufferFull: return "TradeBufferFull";
    }
    return "Unknown";
}

// ---------------------------------------------------------------------------
// Trade
// ---------------------------------------------------------------------------

struct Trade {
    OrderId       buy_id{};
    OrderId       sell_id{};
    Price         price{};
    Quantity      quantity{};
    std::uint64_t sequence{0};

    constexpr bool operator==(const Trade&) const noexcept = default;
};


// ---------------------------------------------------------------------------
// Layout locks (step 5e) — compile-time tests of assumptions the design leans
// on. Ids and prices are 8 bytes and trivially copyable: cheap to pass, store,
// log and put on the wire. A Trade is 40 bytes: 8 + 8 + 8 + 4, then 4 bytes of
// padding so `sequence` lands 8-aligned. (Reordering the members cannot win
// those 4 bytes back: 36 rounds up to 40 at 8-byte alignment.) If an edit
// changes any of these, the build fails and the change becomes a decision.
// ---------------------------------------------------------------------------

static_assert(sizeof(Price) == 8);
static_assert(sizeof(Quantity) == 4);
static_assert(sizeof(OrderId) == 8);
static_assert(sizeof(Trade) == 40);
static_assert(std::is_trivially_copyable_v<OrderId>);
static_assert(std::is_trivially_copyable_v<Trade>);

}  // namespace ob
