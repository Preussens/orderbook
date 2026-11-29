#pragma once

// The differential fuzzer (step 5c).
//
// A seed generates a stream of random operations. Each one is applied to the
// real OrderBook and to the reference model (ref_book.hpp), and the two are
// compared after every single operation: status, trades, top of book, every
// price level, resting count, plus the real book's own check_invariants().
// The first disagreement is a bug in one of them. It is shrunk to a minimal
// sequence and printed with the seed that reproduces it.

#include <cstdint>
#include <vector>

#include "ob/types.hpp"

namespace fuzz {

// SplitMix64: a tiny PRNG whose output is fully specified by this code. Not
// std::mt19937 + std::uniform_int_distribution, because the standard does not
// specify the distributions' algorithms: libc++ (macOS) and libstdc++ (Linux)
// turn the same seed into different numbers. A seed that reproduces a failure
// on only one machine is not a reproduction.
class Rng {
public:
    explicit Rng(std::uint64_t seed) noexcept : state_(seed) {}

    std::uint64_t next() noexcept {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    // In [0, n). The modulo bias is irrelevant at these sizes.
    std::uint64_t below(std::uint64_t n) noexcept { return next() % n; }

    // In [lo, hi], inclusive.
    std::int64_t between(std::int64_t lo, std::int64_t hi) noexcept {
        return lo + static_cast<std::int64_t>(below(static_cast<std::uint64_t>(hi - lo) + 1u));
    }

    bool percent(std::uint64_t p) noexcept { return below(100) < p; }

private:
    std::uint64_t state_;
};

struct Config {
    std::int64_t  min_price{100};
    std::int64_t  max_price{200};
    std::uint32_t max_orders{64};
    std::uint32_t max_qty{10};
    std::uint32_t market_band{0};
};

// One operation, recorded in a form that survives deleting other operations: a
// cancel names "the k-th order this run issued", not a raw OrderId, because raw
// ids change as soon as an earlier operation is removed during shrinking.
struct Op {
    enum class Kind : std::uint8_t { Add, Cancel };

    Kind          kind{Kind::Add};
    ob::Side        side{ob::Side::Buy};             // Add
    ob::OrderType   type{ob::OrderType::Limit};      // Add
    ob::TimeInForce tif{ob::TimeInForce::GTC};       // Add
    std::int64_t  price{0};             // Add
    std::uint32_t qty{0};               // Add
    std::int64_t  target{-1};           // Cancel: index into issued ids; -1 = never issued
};

// The configuration a seed runs under. Derived from the seed, so the seed alone
// reproduces a failure.
Config config_for_seed(std::uint64_t seed);

// Runs `ops` through both books, comparing after every one. Returns the index of
// the first op after which they disagree, or -1 if they never do. With `report`
// set, prints every op and what disagreed.
std::int64_t replay(const Config& cfg, const std::vector<Op>& ops, bool report);

// Generates `n_ops` operations from `seed` and runs them. On disagreement,
// shrinks to a minimal failing sequence, prints it, and returns false.
bool run_seed(std::uint64_t seed, std::uint64_t n_ops);

}  // namespace fuzz
