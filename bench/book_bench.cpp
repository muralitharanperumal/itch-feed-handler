// Benchmark: std::map levels vs sorted-vector levels, on the same message streams.
// Workloads are generated up front (fixed seed); only the book updates are timed.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "book/book_builder.hpp"
#include "itch/messages.hpp"

namespace {

constexpr uint16_t kLocate = 13;   // one stock: the level containers are what we compare

// One pre-generated message. Compact on purpose: 10M of these are stored before timing,
// and the timed loop streams through them, so smaller = less memory traffic that has
// nothing to do with the books.
struct Op {
    uint32_t ref;      // order reference (refs are generated 1, 2, 3, ...)
    uint32_t price;    // A only: 4 implied decimals
    uint32_t shares;   // A: size; E: executed; X: cancelled; D: unused
    char     type;     // 'A', 'E', 'X' or 'D', as in ITCH
    char     side;     // A only: 'B' or 'S'
};
static_assert(sizeof(Op) == 16);

// Turn one Op into the parsed ITCH struct and hand it to the book: the same call
// dispatch() would make, without byte parsing (identical for both books, so we leave
// it out and measure only the book).
template <typename Book>
void apply(const Op& op, Book& book) {
    switch (op.type) {
    case 'A': {
        itch::AddOrder m{};
        m.header.locate = kLocate;
        m.order_ref = op.ref;
        m.side = op.side;
        m.shares = op.shares;
        m.price = op.price;
        book.on_add(m);
        break;
    }
    case 'E': {
        itch::OrderExecuted m{};
        m.header.locate = kLocate;
        m.order_ref = op.ref;
        m.executed_shares = op.shares;
        book.on_execute(m);
        break;
    }
    case 'X': {
        itch::OrderCancel m{};
        m.header.locate = kLocate;
        m.order_ref = op.ref;
        m.cancelled_shares = op.shares;
        book.on_cancel(m);
        break;
    }
    case 'D': {
        itch::OrderDelete m{};
        m.header.locate = kLocate;
        m.order_ref = op.ref;
        book.on_delete(m);
        break;
    }
    }
}

// --- Workload generation (not timed) -------------------------------------------------

constexpr uint32_t kMid  = 189'5000;   // 189.50
constexpr uint32_t kTick = 100;        // 0.01 in 4-implied-decimal units

// Live orders are capped near a realistic size for one busy stock. Without a cap the
// mix (50% adds, fewer removals) grows the order map without bound, and the benchmark
// would mostly measure hash-map cache misses rather than the level containers.
constexpr std::size_t kMaxLive = 50'000;

// Where adds land, in ticks away from the mid.
enum class Spread {
    NearMid,   // realistic: geometric, usually 0-2 ticks, rarely 10+
    Uniform,   // hostile: any of 0..500 ticks, equally likely
};
constexpr int kUniformTicks = 500;

// Builds `n` messages that are all valid for a book that starts empty: every E/X/D names
// a live order, and never for more shares than it has. So the timed run measures the
// normal path, not the error path.
std::vector<Op> generate(std::size_t n, uint64_t seed, Spread spread) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<int> percent(0, 99);
    std::uniform_int_distribution<uint32_t> lots(1, 10);   // 100..1000 shares
    std::geometric_distribution<int> near_mid(0.3);        // 0, 1, 2 usually; 10+ rarely
    std::uniform_int_distribution<int> anywhere(0, kUniformTicks);
    auto ticks_away = [&] { return spread == Spread::NearMid ? near_mid(rng) : anywhere(rng); };

    // The generator's own model of the book, to pick valid targets.
    struct Live { uint32_t price; uint32_t shares; char side; };
    std::vector<Live> orders(n + 1);       // by ref; shares == 0 means dead
    std::vector<uint32_t> live;            // refs of live orders: pick one at random
    std::vector<uint32_t> slot(n + 1);     // ref -> its index in `live`
    // Refs resting at each price, best price first, to execute against the BBO.
    // Each price's refs are in arrival order (oldest at front): time priority, as on
    // the exchange. Dead refs are left in place and skipped when reached (lazy removal).
    std::map<uint32_t, std::deque<uint32_t>, std::greater<>> bid_refs;
    std::map<uint32_t, std::deque<uint32_t>>                 ask_refs;

    std::vector<Op> ops;
    ops.reserve(n);
    uint32_t next_ref = 1;
    std::size_t peak_live = 0;

    // An order is gone: mark it dead and swap-remove it from `live` (O(1)).
    auto kill = [&](uint32_t ref) {
        orders[ref].shares = 0;
        const uint32_t moved = live.back();
        live[slot[ref]] = moved;
        slot[moved] = slot[ref];
        live.pop_back();
    };

    auto add = [&] {
        const uint32_t ref = next_ref++;
        const char side = (rng() & 1) ? 'B' : 'S';
        const uint32_t k = static_cast<uint32_t>(ticks_away());
        // Bids at or below 189.50, asks from 189.51 up: the book is never crossed.
        const uint32_t price = side == 'B' ? kMid - k * kTick : kMid + kTick + k * kTick;
        const uint32_t shares = lots(rng) * 100;

        ops.push_back({ref, price, shares, 'A', side});
        orders[ref] = {price, shares, side};
        slot[ref] = static_cast<uint32_t>(live.size());
        live.push_back(ref);
        if (side == 'B') bid_refs[price].push_back(ref);
        else             ask_refs[price].push_back(ref);
    };

    // The oldest live order at the best price on this side (price-time priority),
    // or 0 if the side is empty.
    auto best_ref = [&](auto& refs_by_price) -> uint32_t {
        while (!refs_by_price.empty()) {
            auto& refs = refs_by_price.begin()->second;
            while (!refs.empty() && orders[refs.front()].shares == 0) refs.pop_front();
            if (!refs.empty()) return refs.front();
            refs_by_price.erase(refs_by_price.begin());   // all dead: level is gone
        }
        return 0;
    };

    while (ops.size() < n) {
        const int roll = percent(rng);

        // Adds: 50%, or whenever there's nothing to remove; never above the cap.
        if ((roll < 50 && live.size() < kMaxLive) || live.empty()) {
            add();
            continue;
        }

        if (roll < 85) {
            // Delete (30%) or partial cancel (5%) of a random live order.
            std::uniform_int_distribution<std::size_t> pick(0, live.size() - 1);
            const uint32_t ref = live[pick(rng)];
            Live& o = orders[ref];
            if (roll < 80 || o.shares == 1) {
                ops.push_back({ref, 0, 0, 'D', 0});
                kill(ref);
            } else {
                const uint32_t cancelled = o.shares / 2;   // leaves at least 1 share
                ops.push_back({ref, 0, cancelled, 'X', 0});
                o.shares -= cancelled;
            }
            continue;
        }

        // Execute (15%) against the best bid or ask: half full fills, half partial.
        const uint32_t ref = (rng() & 1) ? best_ref(bid_refs) : best_ref(ask_refs);
        if (ref == 0) { add(); continue; }   // that side is empty
        Live& o = orders[ref];
        const bool full = (rng() & 1) || o.shares == 1;
        const uint32_t executed = full ? o.shares : o.shares / 2;
        ops.push_back({ref, 0, executed, 'E', 0});
        if (full) kill(ref);
        else      o.shares -= executed;
        peak_live = std::max(peak_live, live.size());
    }

    // The workload's shape at the end: is it realistic?
    std::set<uint32_t> bid_prices, ask_prices;
    for (uint32_t ref : live) {
        (orders[ref].side == 'B' ? bid_prices : ask_prices).insert(orders[ref].price);
    }
    std::printf("  shape: live orders at end %zu (peak %zu), levels bid %zu / ask %zu\n",
                live.size(), peak_live, bid_prices.size(), ask_prices.size());
    return ops;
}

// A level type that does nothing: a book built with it does all the shared work
// (order map lookups/inserts/erases, validation, reduce) and none of the level work.
// Timing it shows how much of the per-message cost is NOT the level container.
template <typename Better>
class NullLevels {
public:
    void reserve(std::size_t) {}
    std::size_t size() const { return 0; }
    bool empty() const { return true; }
    void add(uint32_t, uint32_t) {}
    void remove(uint32_t, uint32_t, bool) {}
    std::optional<std::pair<uint32_t, book::Level>> best() const { return std::nullopt; }
    std::optional<book::Level> find(uint32_t) const { return std::nullopt; }
};
using NullBookBuilder = book::BasicBookBuilder<NullLevels>;

// --- Timing ---------------------------------------------------------------------------

// What one timed run produced. The book's final state is kept and printed, so the
// optimiser can't treat the updates as unused work and remove them.
struct RunResult {
    double   ns_per_msg;
    uint32_t bid_price;
    uint64_t bid_shares;
    uint32_t ask_price;
    uint64_t ask_shares;
    uint64_t errors;
};

// One run: a fresh, empty book; time only the replay loop.
template <typename Book>
RunResult run_once(const std::vector<Op>& ops) {
    Book book(kMaxLive);   // reserve the order map: live orders never exceed the cap

    const auto t0 = std::chrono::steady_clock::now();
    for (const Op& op : ops) apply(op, book);
    const auto t1 = std::chrono::steady_clock::now();

    const auto bid = book.best_bid(kLocate);
    const auto ask = book.best_ask(kLocate);
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    return {ns / static_cast<double>(ops.size()),
            bid ? bid->first : 0, bid ? bid->second.shares : 0,
            ask ? ask->first : 0, ask ? ask->second.shares : 0,
            book.errors()};
}   // the book is destroyed here, after t1: freeing memory isn't timed

// Several runs of one book on one workload; prints each run and returns the median.
template <typename Book>
double bench(const char* name, const std::vector<Op>& ops, int runs) {
    std::vector<double> times;
    RunResult r{};
    std::printf("  %-6s:", name);
    for (int i = 0; i < runs; ++i) {
        r = run_once<Book>(ops);
        times.push_back(r.ns_per_msg);
        std::printf(" %6.1f", r.ns_per_msg);
    }
    std::sort(times.begin(), times.end());
    const double median = times[times.size() / 2];
    std::printf("  -> median %6.1f ns/msg   (final BBO %u x %llu / %u x %llu, errors %llu)\n",
                median, r.bid_price, static_cast<unsigned long long>(r.bid_shares),
                r.ask_price, static_cast<unsigned long long>(r.ask_shares),
                static_cast<unsigned long long>(r.errors));
    return median;
}

} // namespace

// Usage: book_bench [map|vector|null|all] [realistic|hostile|all]
// Both default to "all". Pick one book and one workload to get a clean profile, e.g.
//   xcrun xctrace record --template 'Time Profiler' --launch -- ./build/book_bench map hostile
int main(int argc, char** argv) {
#ifndef NDEBUG
    std::printf("WARNING: not a Release build (NDEBUG unset): timings are not meaningful\n");
#endif
    const std::string_view which_book = argc > 1 ? argv[1] : "all";
    const std::string_view which_load = argc > 2 ? argv[2] : "all";
    const auto pick = [](std::string_view want, std::string_view name) {
        return want == "all" || want == name;
    };

    constexpr std::size_t kOps = 10'000'000;
    constexpr int kRuns = 5;
    std::printf("%zu ops per workload, seed 42, median of %d runs\n\n", kOps, kRuns);

    struct Row { const char* name; Spread spread; double map, vec, null; };
    Row rows[] = {
        {"realistic", Spread::NearMid, 0, 0, 0},
        {"hostile",   Spread::Uniform, 0, 0, 0},
    };

    for (Row& row : rows) {
        if (!pick(which_load, row.name)) continue;
        std::printf("%s workload (%s):\n", row.name,
                    row.spread == Spread::NearMid ? "adds near the mid" : "adds uniform over +/-500 ticks");
        const auto ops = generate(kOps, 42, row.spread);
        if (pick(which_book, "map"))    row.map  = bench<book::BookBuilder>("map", ops, kRuns);
        if (pick(which_book, "vector")) row.vec  = bench<book::VectorBookBuilder>("vector", ops, kRuns);
        if (pick(which_book, "null"))   row.null = bench<NullBookBuilder>("null", ops, kRuns);
        std::printf("\n");
    }

    // The summary table only makes sense when everything ran.
    if (which_book == "all" && which_load == "all") {
        std::printf("ns/msg (median)   map      vector   null (no levels)\n");
        for (const Row& row : rows) {
            std::printf("%-16s %6.1f   %6.1f   %6.1f\n", row.name, row.map, row.vec, row.null);
        }
    }
}
