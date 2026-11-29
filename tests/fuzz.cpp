#include "fuzz.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ob/order_book.hpp"
#include "ob/types.hpp"
#include "suites.hpp"
#include "ref_book.hpp"

namespace fuzz {
namespace {

using ob::OrderBook;
using ob::OrderId;
using ob::OrderRequest;
using ob::OrderType;
using ob::Price;
using ob::Quantity;
using ob::Side;
using ob::Status;
using ob::TimeInForce;
using ob::Trade;

OrderRequest request(const Op& op) {
    OrderRequest req;
    req.side     = op.side;
    req.type     = op.type;
    req.tif      = op.tif;
    req.price    = Price{op.price};
    req.quantity = Quantity{op.qty};
    return req;
}

const char* side_name(Side s) { return s == Side::Buy ? "Buy " : "Sell"; }

std::string fmt_price(const std::optional<Price>& p) {
    if (!p) return "none";
    return std::to_string(p->ticks);
}

std::string fmt_id(OrderId id) {
    if (!id.valid()) return "invalid";
    return "slot " + std::to_string(id.slot()) + " gen " + std::to_string(id.generation());
}

std::string fmt_trade(const Trade& t) {
    return "seq " + std::to_string(t.sequence) + " @" + std::to_string(t.price.ticks) +
           " x" + std::to_string(t.quantity.units) + " buy[" + fmt_id(t.buy_id) +
           "] sell[" + fmt_id(t.sell_id) + "]";
}

// ---------------------------------------------------------------------------
// Harness — both books, plus the bookkeeping that turns Op::target into an id.
// ---------------------------------------------------------------------------

class Harness {
public:
    explicit Harness(const Config& cfg)
        : cfg_(cfg),
          real_(book_config(cfg)),
          model_(Price{cfg.min_price}, Price{cfg.max_price}, cfg.max_orders, cfg.market_band) {}

    // Applies one op to both books and compares them. Returns false, with a
    // description in `why`, on the first disagreement.
    bool step(const Op& op, std::string& why, Status& real_status) {
        if (op.kind == Op::Kind::Add) {
            OrderId            id;
            const OrderRequest req = request(op);
            real_status            = real_.submit(req, id);

            if (real_status == Status::Ok) {
                if (!id.valid()) {
                    why = "real book returned Ok with an invalid id";
                    return false;
                }
                if (model_.is_resting(id)) {
                    why = "real book issued an id that is still live (" + fmt_id(id) +
                          ") -- the generation was not bumped on release";
                    return false;
                }
            }

            const Status model_status =
                model_.submit(req, real_status == Status::Ok ? id : OrderId{});
            if (real_status != model_status) {
                why = std::string("add status: real ") + ob::to_string(real_status) +
                      ", model " + ob::to_string(model_status);
                return false;
            }
            if (real_status == Status::Ok) issued_.push_back(id);
        } else {
            const OrderId id = target_id(op.target);
            real_status = real_.cancel(id);
            const Status model_status = model_.cancel(id);
            if (real_status != model_status) {
                why = std::string("cancel status: real ") + ob::to_string(real_status) +
                      ", model " + ob::to_string(model_status) + " (id " + fmt_id(id) + ")";
                return false;
            }
        }
        return compare(why);
    }

    const ref::RefBook&         model() const { return model_; }
    const std::vector<OrderId>& issued() const { return issued_; }

private:
    static OrderBook::Config book_config(const Config& c) {
        OrderBook::Config oc;
        oc.min_price  = Price{c.min_price};
        oc.max_price  = Price{c.max_price};
        oc.max_orders = c.max_orders;
        oc.market_band_ticks = c.market_band;
        // An accepted order can consume at most every resting order, and at
        // most max_orders - 1 can be resting beside it, so this buffer cannot
        // fill within one op — nor can a FOK need more room than that. The
        // TradeBufferFull paths are covered by unit tests; if one ever fired
        // here the model, which has no buffer, would disagree.
        oc.trade_capacity = c.max_orders;
        return oc;
    }

    OrderId target_id(std::int64_t target) const {
        if (target >= 0 && static_cast<std::uint64_t>(target) < issued_.size()) {
            return issued_[static_cast<std::size_t>(target)];
        }
        return OrderId{};  // never issued
    }

    // Everything observable through the public API, compared after every op.
    bool compare(std::string& why) {
        const std::span<const Trade> rt = real_.trades();
        const std::vector<Trade>&    mt = model_.trades();
        if (rt.size() != mt.size()) {
            why = "trade count: real " + std::to_string(rt.size()) + ", model " +
                  std::to_string(mt.size());
            return false;
        }
        for (std::size_t i = 0; i < rt.size(); ++i) {
            if (!(rt[i] == mt[i])) {
                why = "trade " + std::to_string(i) + ": real {" + fmt_trade(rt[i]) +
                      "}, model {" + fmt_trade(mt[i]) + "}";
                return false;
            }
        }
        real_.clear_trades();
        model_.clear_trades();

        if (real_.best_bid() != model_.best_bid()) {
            why = "best bid: real " + fmt_price(real_.best_bid()) + ", model " +
                  fmt_price(model_.best_bid());
            return false;
        }
        if (real_.best_ask() != model_.best_ask()) {
            why = "best ask: real " + fmt_price(real_.best_ask()) + ", model " +
                  fmt_price(model_.best_ask());
            return false;
        }
        if (real_.resting_order_count() != model_.resting_count()) {
            why = "resting orders: real " + std::to_string(real_.resting_order_count()) +
                  ", model " + std::to_string(model_.resting_count());
            return false;
        }

        constexpr std::uint64_t kMaxQty = std::numeric_limits<std::uint32_t>::max();
        for (std::int64_t p = cfg_.min_price; p <= cfg_.max_price; ++p) {
            for (const Side s : {Side::Buy, Side::Sell}) {
                // SPEC 4.3: quantity_at saturates, so compare saturated.
                const std::uint64_t m = std::min(model_.quantity_at(s, Price{p}), kMaxQty);
                const std::uint64_t r = real_.quantity_at(s, Price{p}).units;
                if (m != r) {
                    why = std::string("quantity at ") + (s == Side::Buy ? "bid " : "ask ") +
                          std::to_string(p) + ": real " + std::to_string(r) + ", model " +
                          std::to_string(m);
                    return false;
                }
            }
        }

        if (!real_.check_invariants()) {
            why = "real book failed check_invariants()";
            return false;
        }
        return true;
    }

    Config               cfg_;
    OrderBook            real_;
    ref::RefBook         model_;
    std::vector<OrderId> issued_;
};

// ---------------------------------------------------------------------------
// Generation
// ---------------------------------------------------------------------------

// The playbook's realistic mix: ~60% cancels, ~30% passive adds, ~10%
// aggressive adds. Plus a thin layer of junk — zero quantities, out-of-range
// prices, stale and never-issued ids — because the rejection paths are code too.
Op generate(Rng& rng, const Config& cfg, const Harness& h) {
    Op op;
    const std::vector<OrderId>& issued = h.issued();

    if (rng.percent(60)) {
        op.kind   = Op::Kind::Cancel;
        op.target = -1;  // default: an id that was never issued
        if (!issued.empty()) {
            if (rng.percent(85)) {
                // Prefer a live order. Recent ones are far more likely to still
                // be resting, so probe a few from the recent window.
                const std::uint64_t n      = issued.size();
                const std::uint64_t window = std::min<std::uint64_t>(n, 64);
                for (int attempt = 0; attempt < 8; ++attempt) {
                    const std::uint64_t k = n - 1 - rng.below(window);
                    op.target = static_cast<std::int64_t>(k);
                    if (h.model().is_resting(issued[static_cast<std::size_t>(k)])) break;
                }
            } else if (rng.percent(50)) {
                // Anything ever issued: usually filled or cancelled by now — a
                // stale id, which must be rejected.
                op.target = static_cast<std::int64_t>(rng.below(issued.size()));
            }
        }
        return op;
    }

    op.kind = Op::Kind::Add;
    op.side = rng.percent(50) ? Side::Buy : Side::Sell;
    // Order types (step 6): mostly resting limit orders, as in real flow, with
    // a steady stream of IOC, FOK and market orders — and the occasional
    // Market GTC, which must be refused.
    const std::uint64_t kind = rng.below(100);
    if (kind < 70) {
        op.type = OrderType::Limit;  op.tif = TimeInForce::GTC;
    } else if (kind < 80) {
        op.type = OrderType::Limit;  op.tif = TimeInForce::IOC;
    } else if (kind < 88) {
        op.type = OrderType::Limit;  op.tif = TimeInForce::FOK;
    } else if (kind < 93) {
        op.type = OrderType::Market; op.tif = TimeInForce::IOC;
    } else if (kind < 98) {
        op.type = OrderType::Market; op.tif = TimeInForce::FOK;
    } else {
        op.type = OrderType::Market; op.tif = TimeInForce::GTC;  // invalid
    }
    op.qty  = static_cast<std::uint32_t>(rng.between(1, cfg.max_qty));
    if (rng.percent(1)) op.qty = std::numeric_limits<std::uint32_t>::max();  // saturation
    if (rng.percent(2)) op.qty = 0;                                          // rejection

    // Place orders around the current middle of the book, so "passive" and
    // "aggressive" mean what they say as the book drifts.
    const std::int64_t lo = cfg.min_price;
    const std::int64_t hi = cfg.max_price;
    std::int64_t centre   = (lo + hi) / 2;
    const std::optional<Price> bid = h.model().best_bid();
    const std::optional<Price> ask = h.model().best_ask();
    if (bid && ask) {
        centre = (bid->ticks + ask->ticks) / 2;
    } else if (bid) {
        centre = bid->ticks;
    } else if (ask) {
        centre = ask->ticks;
    }
    const std::int64_t reach      = 1 + (hi - lo) / 10;
    const bool         aggressive = rng.percent(25);  // 10 of every 40 adds

    if (op.side == Side::Buy) {
        op.price = aggressive ? rng.between(centre, std::min(hi, centre + reach))
                              : rng.between(std::max(lo, centre - reach), std::max(lo, centre - 1));
    } else {
        op.price = aggressive ? rng.between(std::max(lo, centre - reach), centre)
                              : rng.between(std::min(hi, centre + 1), std::min(hi, centre + reach));
    }
    if (rng.percent(2)) op.price = rng.percent(50) ? lo - 1 : hi + 1;  // rejection
    return op;
}

// ---------------------------------------------------------------------------
// Shrinking
// ---------------------------------------------------------------------------

std::vector<Op> without(const std::vector<Op>& ops, std::size_t start, std::size_t count) {
    std::vector<Op> out;
    out.reserve(ops.size());
    const std::size_t end = std::min(ops.size(), start + count);
    out.insert(out.end(), ops.begin(), ops.begin() + static_cast<std::ptrdiff_t>(start));
    out.insert(out.end(), ops.begin() + static_cast<std::ptrdiff_t>(end), ops.end());
    return out;
}

// 1. Cut everything after the failing op. Because the books are compared after
//    every op, the failing index is exact — the playbook's "shortest failing
//    prefix" comes for free, with no binary search.
// 2. Delete chunks from the middle — halves, then quarters, down to single ops —
//    keeping any deletion after which the books still disagree. Repeat the
//    single-op pass until nothing more can go.
std::vector<Op> shrink(const Config& cfg, std::vector<Op> ops) {
    const std::int64_t first = replay(cfg, ops, false);
    if (first < 0) return ops;  // does not reproduce; nothing to shrink
    ops.resize(static_cast<std::size_t>(first) + 1);

    auto pass = [&](std::size_t chunk) {
        bool removed = false;
        std::size_t start = 0;
        while (start < ops.size() && ops.size() > 1) {
            std::vector<Op> candidate = without(ops, start, chunk);
            const std::int64_t fail = replay(cfg, candidate, false);
            if (fail >= 0) {
                candidate.resize(static_cast<std::size_t>(fail) + 1);
                ops     = std::move(candidate);
                removed = true;  // retry the same position
            } else {
                start += chunk;
            }
        }
        return removed;
    };

    for (std::size_t chunk = ops.size() / 2; chunk > 1; chunk /= 2) pass(chunk);
    while (pass(1)) {}
    return ops;
}

void print_op(std::size_t i, const Op& op, Status status) {
    if (op.kind == Op::Kind::Add) {
        std::printf("    [%3zu] add    %s %-6s %-3s @%-6" PRId64 " x%-10u -> %s\n", i,
                    side_name(op.side), ob::to_string(op.type), ob::to_string(op.tif), op.price,
                    op.qty, ob::to_string(status));
    } else if (op.target >= 0) {
        std::printf("    [%3zu] cancel order #%-15" PRId64 " -> %s\n", i, op.target,
                    ob::to_string(status));
    } else {
        std::printf("    [%3zu] cancel never-issued id      -> %s\n", i, ob::to_string(status));
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------

Config config_for_seed(std::uint64_t seed) {
    // Every shape the bugs hide in: a single-tick book where everything
    // collides, narrow and wide ladders; a pool of 1 (nothing can ever trade),
    // 2, 8 and 64; quantities that are always 1 or vary widely.
    static constexpr std::int64_t  kWidths[]     = {0, 2, 10, 100};
    static constexpr std::uint32_t kCapacities[] = {1, 2, 8, 64};
    static constexpr std::uint32_t kQtys[]       = {1, 5, 100};
    static constexpr std::uint32_t kBands[] = {0, 1, 3, 1000};  // step 6

    Rng rng(seed ^ 0xC0FFEEull);  // decorrelated from the op stream
    Config c;
    c.min_price  = 100;
    c.max_price  = 100 + kWidths[rng.below(4)];
    c.max_orders = kCapacities[rng.below(4)];
    c.max_qty    = kQtys[rng.below(3)];
    // Drawn last, so every seed keeps the price range, pool and quantities it
    // had before step 6 added this field.
    c.market_band = kBands[rng.below(4)];
    return c;
}

std::int64_t replay(const Config& cfg, const std::vector<Op>& ops, bool report) {
    Harness     h(cfg);
    std::string why;
    for (std::size_t i = 0; i < ops.size(); ++i) {
        Status     status = Status::Ok;
        const bool agree  = h.step(ops[i], why, status);
        if (report) print_op(i, ops[i], status);
        if (!agree) {
            if (report) std::printf("    ^^^ books disagree: %s\n", why.c_str());
            return static_cast<std::int64_t>(i);
        }
    }
    return -1;
}

bool run_seed(std::uint64_t seed, std::uint64_t n_ops) {
    const Config cfg = config_for_seed(seed);
    Rng          rng(seed);
    Harness      h(cfg);
    std::vector<Op> ops;
    std::string     why;

    for (std::uint64_t i = 0; i < n_ops; ++i) {
        const Op op = generate(rng, cfg, h);
        ops.push_back(op);
        Status status = Status::Ok;
        if (h.step(op, why, status)) continue;

        std::printf("\nFUZZ FAILURE  seed %" PRIu64 ", op %" PRIu64 " of %" PRIu64 "\n", seed, i,
                    n_ops);
        std::printf("  config: price [%" PRId64 ", %" PRId64 "], max_orders %u, max_qty %u, "
                    "market_band %u\n",
                    cfg.min_price, cfg.max_price, cfg.max_orders, cfg.max_qty, cfg.market_band);
        std::printf("  first disagreement: %s\n", why.c_str());
        std::printf("  reproduce: ./build/fuzz %" PRIu64 " 1 %" PRIu64 "\n", seed, n_ops);   

        const std::vector<Op> minimal = shrink(cfg, ops);
        std::printf("\n  shrunk from %zu ops to %zu:\n", ops.size(), minimal.size());
        replay(cfg, minimal, true);
        std::printf("\n");
        return false;
    }
    return true;
}

}  // namespace fuzz
