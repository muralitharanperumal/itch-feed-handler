// Step 5, the full pipeline on real data:
//
//   pcap -> walk_pcap -> two simulated lines (A and B, independent drops, B lags A)
//        -> Sequencer (the A/B arbiter) -> dispatch -> BookBuilder (+ DayRecorder)
//
// With nothing lost on both lines, the arbiter must deliver exactly the original message
// stream, so the digests must equal replay_file's on the same day's .bin file.
//
// usage: ab_replay <pcap> [--drop P] [--lose-both Q] [--skew-us N] [--seed S] [SYMBOL ...]
//   --drop P       chance a packet is lost on A only, and (separately) on B only  (0.01)
//   --lose-both Q  chance a packet is lost on both lines: a real gap               (0)
//   --skew-us N    how far B lags A, in microseconds                               (20)
//   --seed S       for the drops: the same seed drops the same packets             (1)

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "book/book_builder.hpp"
#include "common/mapped_file.hpp"
#include "feed/ab_lines.hpp"
#include "feed/day_recorder.hpp"
#include "feed/sequencer.hpp"
#include "itch/dispatch.hpp"
#include "net/pcap_reader.hpp"

namespace {

// Capture-time nanoseconds as the Sequencer's clock: the simulation runs on pcap time.
feed::Clock::time_point at(uint64_t ns) {
    return feed::Clock::time_point{std::chrono::duration_cast<feed::Clock::duration>(std::chrono::nanoseconds(ns))};
}

int usage(const char* argv0) {
    std::fprintf(stderr, "usage: %s <pcap> [--drop P] [--lose-both Q] [--skew-us N] [--seed S] [SYMBOL ...]\n", argv0);
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage(argv[0]);
    const std::filesystem::path path = argv[1];

    feed::AbLinesConfig lines_config;
    std::vector<std::string> symbols;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (arg == "--drop" && has_value) lines_config.drop = std::atof(argv[++i]);
        else if (arg == "--lose-both" && has_value) lines_config.lose_both = std::atof(argv[++i]);
        else if (arg == "--skew-us" && has_value) lines_config.skew_ns = std::strtoull(argv[++i], nullptr, 10) * 1000;
        else if (arg == "--seed" && has_value) lines_config.seed = std::strtoull(argv[++i], nullptr, 10);
        else if (arg.starts_with("--")) return usage(argv[0]);
        else symbols.emplace_back(arg);
    }
    if (lines_config.drop < 0 || lines_config.lose_both < 0 || 2 * lines_config.drop + lines_config.lose_both > 1) {
        std::fprintf(stderr, "error: need 0 <= drop, lose-both and 2 x drop + lose-both <= 1\n");
        return 2;
    }

    try {
        const common::MappedFile file(path);

        book::VectorBookBuilder book(1 << 21);
        feed::DayRecorder recorder(book, symbols);
        const feed::SequencerConfig arbiter_config;   // the defaults: 100 us gap timeout, 64 held
        feed::Sequencer arbiter(arbiter_config);
        feed::AbLines lines(lines_config);

        uint64_t arrivals_a = 0, arrivals_b = 0, gaps = 0, lost_messages = 0;
        std::size_t max_held = 0;

        auto on_message = [&](uint64_t, std::span<const std::byte> msg) {
            itch::dispatch(msg, book);
            recorder.on_message(msg);
        };
        auto on_gap = [&](uint64_t, uint64_t count) { ++gaps; lost_messages += count; };

        // One receiver sees both lines' packets in arrival order; the arbiter sorts it out.
        auto on_arrival = [&](const feed::Arrival& a) {
            ++(a.line == 'A' ? arrivals_a : arrivals_b);
            arbiter.on_packet(a.payload, at(a.time_ns), on_message, on_gap);
            if (arbiter.held_packets() > max_held) max_held = arbiter.held_packets();
        };

        const auto start = std::chrono::steady_clock::now();
        const net::PcapWalkResult walk = net::walk_pcap(file.bytes(), [&](const net::UdpDatagram& d) {
            lines.send(d.payload, d.time_ns, on_arrival);
        });
        lines.finish(on_arrival);
        arbiter.on_tick(feed::Clock::time_point::max(), on_message, on_gap);   // the end: give up on any open hole
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

        const feed::AbLinesStats& ls = lines.stats();
        std::printf("%s: %zu bytes, %llu datagrams (%llu skipped)%s\n", path.c_str(), file.size(),
                    static_cast<unsigned long long>(walk.datagrams), static_cast<unsigned long long>(walk.skipped),
                    walk.truncated ? ", truncated" : "");
        std::printf("  %llu messages in %.3f s: %.2f M msgs/s\n", static_cast<unsigned long long>(recorder.messages()),
                    secs, static_cast<double>(recorder.messages()) / secs / 1e6);
        std::printf("lines: drop %.4f each, lose-both %.6f, B lags %llu us, seed %llu\n", lines_config.drop,
                    lines_config.lose_both, static_cast<unsigned long long>(lines_config.skew_ns / 1000),
                    static_cast<unsigned long long>(lines_config.seed));
        std::printf("  %llu sent: lost on A only %llu, on B only %llu, on both %llu; arrived A %llu, B %llu\n",
                    static_cast<unsigned long long>(ls.sent), static_cast<unsigned long long>(ls.lost_a),
                    static_cast<unsigned long long>(ls.lost_b), static_cast<unsigned long long>(ls.lost_both),
                    static_cast<unsigned long long>(arrivals_a), static_cast<unsigned long long>(arrivals_b));
        std::printf("arbiter: %llu gaps (%llu messages lost), at most %zu packets held (limit %zu, timeout %lld us)\n",
                    static_cast<unsigned long long>(gaps), static_cast<unsigned long long>(lost_messages), max_held,
                    arbiter_config.max_held,
                    static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(arbiter_config.gap_timeout).count()));

        feed::print_day(recorder, book);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
