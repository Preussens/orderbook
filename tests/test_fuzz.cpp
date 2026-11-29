// Step 5 — the differential fuzzer, as part of `make test`.
//
// A short run on every build, so a regression shows up in the normal loop and
// not only when someone remembers to run `make fuzz`. The million-op run lives
// in `make fuzz` / `make fuzz-asan`.

#include "fuzz.hpp"
#include "suites.hpp"
#include "test_framework.hpp"

#include <cstdint>

namespace {

void test_rng_matches_the_published_splitmix64_vector() {
    const char* CTX = "fuzz: the PRNG is bit-for-bit reproducible on every machine";
    // The reference outputs of SplitMix64 for seed 0. If these ever change,
    // every seed anyone has recorded stops reproducing — so pin them.
    fuzz::Rng rng(0);
    CHECK(rng.next() == 0xE220A8397B1DCDAFull);
    CHECK(rng.next() == 0x6E789E6AA1B965F4ull);
    CHECK(rng.next() == 0x06C45D188009454Full);
}

void test_seed_config_is_deterministic() {
    const char* CTX = "fuzz: a seed always selects the same configuration";
    for (std::uint64_t seed = 1; seed <= 16; ++seed) {
        const fuzz::Config a = fuzz::config_for_seed(seed);
        const fuzz::Config b = fuzz::config_for_seed(seed);
        CHECK(a.min_price == b.min_price && a.max_price == b.max_price &&
              a.max_orders == b.max_orders && a.max_qty == b.max_qty &&
              a.market_band == b.market_band);
    }
}

void test_short_fuzz_run_agrees_with_the_model() {
    const char* CTX = "fuzz: 40 seeds x 1,000 ops agree with the reference model";
    for (std::uint64_t seed = 1; seed <= 40; ++seed) {
        CHECK(fuzz::run_seed(seed, 1000));
    }
}

}  // namespace

void run_fuzz_tests() {
    test_rng_matches_the_published_splitmix64_vector();
    test_seed_config_is_deterministic();
    test_short_fuzz_run_agrees_with_the_model();
}
