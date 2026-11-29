// Standalone driver for the differential fuzzer: `make fuzz` / `make fuzz-asan`.
//
//   ./build/fuzz [first_seed] [num_seeds] [ops_per_seed]
//
// Defaults: seeds 1..100, 10,000 ops each — one million operations, every one
// checked against the reference model. Exits 0 if every seed agrees, 1 at the
// first that does not (after printing the shrunk reproduction).

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "fuzz.hpp"

namespace {

std::uint64_t arg_or(int argc, char** argv, int i, std::uint64_t fallback) {
    if (argc <= i) return fallback;
    return static_cast<std::uint64_t>(std::strtoull(argv[i], nullptr, 10));
}

}  // namespace

int main(int argc, char** argv) {
    const std::uint64_t first = arg_or(argc, argv, 1, 1);
    const std::uint64_t count = arg_or(argc, argv, 2, 100);
    const std::uint64_t ops   = arg_or(argc, argv, 3, 10000);

    for (std::uint64_t seed = first; seed < first + count; ++seed) {
        if (!fuzz::run_seed(seed, ops)) return 1;
    }
    std::printf("fuzz: seeds %" PRIu64 "..%" PRIu64 " x %" PRIu64 " ops = %" PRIu64
                " operations, every one agreed with the reference model\n",
                first, first + count - 1, ops, count * ops);
    return 0;
}
