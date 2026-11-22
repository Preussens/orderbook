#pragma once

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
    NotImplemented,  // scaffolding only — removed once step 2 lands
};

[[nodiscard]] constexpr const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok:              return "Ok";
        case Status::ZeroQuantity:    return "ZeroQuantity";
        case Status::PriceOutOfRange: return "PriceOutOfRange";
        case Status::PoolExhausted:   return "PoolExhausted";
        case Status::UnknownOrder:    return "UnknownOrder";
        case Status::TradeBufferFull: return "TradeBufferFull";
        case Status::NotImplemented:  return "NotImplemented";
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

}  // namespace ob
