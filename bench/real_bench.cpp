// Benchmark on real data: a Nasdaq ITCH day through dispatch into each book type.
//
//   parse   read + parse every message, no book (CountingHandler)        baseline 1
//   null    + the order map (find/insert/erase per order), no levels     baseline 2
//   map     + std::map price levels
//   vector  + sorted-vector price levels
//
// The differences between rows split the cost: null - parse = the order map,
// map - null and vector - null = each level container. Same file, same messages.
//
// usage: real_bench <itch-file> [parse|null|map|vector|all] [runs]     (all, 3)

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "book/book_builder.hpp"
#include "common/mapped_file.hpp"
#include "feed/file_records.hpp"
#include "itch/counting_handler.hpp"
#include "itch/dispatch.hpp"

namespace {

struct Run {
    double secs;
    uint64_t messages;
    uint64_t errors;          // book variants: must be 0
    std::size_t live_orders;
};

// One timed pass. The handler is built before the clock starts: allocating the order
// map's 100 MB isn't message processing.
template <typename Handler>
Run run_once(std::span<const std::byte> bytes) {
    Handler h = [] {
        if constexpr (std::is_same_v<Handler, itch::CountingHandler>) return Handler{};
        else return Handler(1 << 21);
    }();
    const auto start = std::chrono::steady_clock::now();
    const feed::WalkResult walk = feed::walk_records(bytes, [&](std::span<const std::byte> msg) { itch::dispatch(msg, h); });
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    if constexpr (std::is_same_v<Handler, itch::CountingHandler>)
        return {secs, walk.records, h.malformed(), static_cast<std::size_t>(h.parsed())};
    else
        return {secs, walk.records, h.errors(), h.live_orders()};
}

// Several runs of one variant; prints each, returns the median ns/msg.
template <typename Handler>
double bench(const char* name, std::span<const std::byte> bytes, int runs) {
    std::vector<double> ns;
    std::printf("  %-7s", name);
    Run r{};
    for (int i = 0; i < runs; ++i) {
        r = run_once<Handler>(bytes);
        ns.push_back(r.secs * 1e9 / static_cast<double>(r.messages));
        std::printf(" %6.1f", ns.back());
        std::fflush(stdout);
    }
    std::sort(ns.begin(), ns.end());
    const double median = ns[ns.size() / 2];
    std::printf("  -> median %6.1f ns/msg = %5.2f M msgs/s   (%llu messages, %llu errors, %zu %s)\n", median,
                1e3 / median, static_cast<unsigned long long>(r.messages), static_cast<unsigned long long>(r.errors),
                r.live_orders, std::is_same_v<Handler, itch::CountingHandler> ? "parsed" : "live at end");
    return median;
}

// Touch one byte per page, untimed, so every variant reads the file from RAM.
void warm(std::span<const std::byte> bytes) {
    const auto start = std::chrono::steady_clock::now();
    unsigned sum = 0;
    for (std::size_t i = 0; i < bytes.size(); i += 4096) sum += std::to_integer<unsigned>(bytes[i]);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("warmed the page cache in %.1f s (checksum %u)\n", secs, sum & 0xFF);
}

// --- The real books' shape (untimed) ----------------------------------------------

// Percentile of a sorted vector: p in [0, 1].
std::size_t pct(const std::vector<std::size_t>& sorted, double p) {
    return sorted.empty() ? 0 : sorted[std::min(sorted.size() - 1, static_cast<std::size_t>(p * static_cast<double>(sorted.size())))];
}

// Replays to 16:00 (System Event M), then measures every book's depth there.
void print_shape(std::span<const std::byte> bytes) {
    book::VectorBookBuilder b(1 << 21);
    std::vector<uint64_t> msgs_per_locate(book::VectorBookBuilder::kMaxLocates, 0);
    bool closed = false;
    feed::walk_records(bytes, [&](std::span<const std::byte> msg) {
        if (closed || msg.size() < 11) return;
        if (std::to_integer<char>(msg[0]) == 'S' && msg.size() >= 12 && std::to_integer<char>(msg[11]) == 'M') {
            closed = true;   // the close: stop here, books as they stand at 16:00
            return;
        }
        ++msgs_per_locate[read_be<uint16_t>(msg.subspan<1, 2>())];
        itch::dispatch(msg, b);
    });

    std::vector<std::size_t> depths;   // one per non-empty side
    double weighted = 0, weight = 0;   // depth weighted by the stock's messages so far
    std::size_t max_depth = 0;
    for (std::size_t loc = 0; loc < msgs_per_locate.size(); ++loc) {
        const auto& bk = b.book(static_cast<uint16_t>(loc));
        for (const std::size_t d : {bk.bids.size(), bk.asks.size()}) {
            if (d == 0) continue;
            depths.push_back(d);
            max_depth = std::max(max_depth, d);
            weighted += static_cast<double>(d) * static_cast<double>(msgs_per_locate[loc]);
            weight += static_cast<double>(msgs_per_locate[loc]);
        }
    }
    std::sort(depths.begin(), depths.end());
    std::printf("real book shape at %s: %zu non-empty sides, %zu live orders\n",
                closed ? "the 16:00 close" : "the end of the file", depths.size(), b.live_orders());
    std::printf("  levels per side: median %zu, p90 %zu, p99 %zu, max %zu; weighted by messages: %.0f\n",
                pct(depths, 0.5), pct(depths, 0.9), pct(depths, 0.99), max_depth, weight > 0 ? weighted / weight : 0.0);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <itch-file> [parse|null|map|vector|all] [runs]\n", argv[0]);
        return 2;
    }
    const std::string_view which = argc > 2 ? argv[2] : "all";
    const int runs = argc > 3 ? std::max(1, std::atoi(argv[3])) : 3;
    const bool all = which == "all";
    if (!all && which != "parse" && which != "null" && which != "map" && which != "vector") {
        std::fprintf(stderr, "error: unknown variant '%.*s'\n", static_cast<int>(which.size()), which.data());
        return 2;
    }
#ifndef NDEBUG
    std::printf("WARNING: assertions are on (not a Release build): numbers aren't representative\n");
#endif

    try {
        const common::MappedFile file(argv[1]);
        std::printf("%s: %.2f GB, median of %d runs\n", argv[1], static_cast<double>(file.size()) / 1e9, runs);
        warm(file.bytes());

        double parse = 0, null = 0, map = 0, vec = 0;
        if (all || which == "parse") parse = bench<itch::CountingHandler>("parse", file.bytes(), runs);
        if (all || which == "null") null = bench<book::NullBookBuilder>("null", file.bytes(), runs);
        if (all || which == "map") map = bench<book::BookBuilder>("map", file.bytes(), runs);
        if (all || which == "vector") vec = bench<book::VectorBookBuilder>("vector", file.bytes(), runs);

        if (all) {
            std::printf("where the time goes (ns/msg, medians):\n");
            std::printf("  read + parse            %5.1f\n", parse);
            std::printf("  order map               %5.1f   (null - parse)\n", null - parse);
            std::printf("  std::map levels         %5.1f   (map - null)\n", map - null);
            std::printf("  sorted-vector levels    %5.1f   (vector - null)\n", vec - null);
            print_shape(file.bytes());
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
