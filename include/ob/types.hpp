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
    InvalidOrder,  // a combination that means nothing, e.g. a Market order that would rest
    Unfillable,    // an immediate order that cannot meet its fill condition; book unchanged
};

[[nodiscard]] constexpr const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok:              return "Ok";
        case Status::ZeroQuantity:    return "ZeroQuantity";
        case Status::PriceOutOfRange: return "PriceOutOfRange";
        case Status::PoolExhausted:   return "PoolExhausted";
        case Status::UnknownOrder:    return "UnknownOrder";
        case Status::TradeBufferFull: return "TradeBufferFull";
        case Status::InvalidOrder:    return "InvalidOrder";
        case Status::Unfillable:      return "Unfillable";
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
// Order requests (step 6)
//
// Two independent axes. The order TYPE says what price an order may trade at:
// a Limit order at its limit or better, a Market order at whatever the book
// offers, within a protective band. TIME IN FORCE says what happens to the
// part that does not fill at once: GTC rests it, IOC cancels it, and FOK
// refuses the whole order unless all of it can fill immediately.
// ---------------------------------------------------------------------------

enum class OrderType : std::uint8_t { Limit, Market };
enum class TimeInForce : std::uint8_t { GTC, IOC, FOK };

[[nodiscard]] constexpr const char* to_string(OrderType t) noexcept {
    switch (t) {
        case OrderType::Limit:  return "Limit";
        case OrderType::Market: return "Market";
    }
    return "Unknown";
}

[[nodiscard]] constexpr const char* to_string(TimeInForce t) noexcept {
    switch (t) {
        case TimeInForce::GTC: return "GTC";
        case TimeInForce::IOC: return "IOC";
        case TimeInForce::FOK: return "FOK";
    }
    return "Unknown";
}

struct OrderRequest {
    Side        side{Side::Buy};
    OrderType   type{OrderType::Limit};
    TimeInForce tif{TimeInForce::GTC};
    Price       price{};     // the limit price; ignored for a Market order
    Quantity    quantity{};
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
