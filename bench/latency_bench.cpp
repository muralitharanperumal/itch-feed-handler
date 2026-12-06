// Per-packet processing latency on real data: how long the handler takes to process each
// MoldUDP64 packet (arbiter -> parse -> book), recorded in a LatencyHistogram, reported as
// percentiles. Throughput (real_bench) gives the average; this gives the tail.
//
// One line, no loss: every packet goes straight through the Sequencer in order.
//
// The file is warmed (loaded into the page cache) in chunks just ahead of the packets that
// use it, outside the timer. Warming the whole file first doesn't work when it doesn't fit
// in free memory: early pages are evicted before the timed pass reaches them, and reading
// them back from disk would land inside the timings. File page faults are an artefact of
// replaying from a file, not part of a live feed's latency.
//
// usage: latency_bench <pcap> [map|vector] [sequential|normal|random]     (vector, normal)

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include <sys/resource.h>   // getrusage

#include "book/book_builder.hpp"
#include "common/histogram.hpp"
#include "common/mapped_file.hpp"
#include "feed/sequencer.hpp"
#include "itch/dispatch.hpp"
#include "itch/printing_handler.hpp"   // format_time
#include "mold/moldudp64.hpp"
#include "net/pcap_reader.hpp"

namespace {

using Clock = std::chrono::steady_clock;

int usage(const char* argv0) {
    std::fprintf(stderr, "usage: %s <pcap> [map|vector] [sequential|normal|random]\n", argv0);
    return 2;
}

uint64_t ns_between(Clock::time_point a, Clock::time_point b) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
}

// Touch one byte per page so the range is in memory. Returns a checksum: using the bytes
// stops the compiler from removing the loop.
unsigned touch(std::span<const std::byte> bytes) {
    unsigned sum = 0;
    for (std::size_t i = 0; i < bytes.size(); i += 4096) sum += std::to_integer<unsigned>(bytes[i]);
    return sum;
}

// Warm the file a chunk at a time, just ahead of the packets that need it. Small enough to
// stay in memory between being warmed and being processed, even when memory is tight.
constexpr std::size_t kWarmChunk = std::size_t{256} << 20;   // 256 MB

// The OS's counters for this process: page faults that needed I/O, and times the kernel
// took the CPU away from us. Read before and after the timed run, they show whether the
// environment (not the handler) is in the timings.
struct OsCounters {
    long major_faults;
    long involuntary_switches;
};

OsCounters os_counters() {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return {ru.ru_majflt, ru.ru_nivcsw};
}

// What the clock itself costs: an empty start/stop, many times.
LatencyHistogram clock_overhead() {
    LatencyHistogram h;
    for (int i = 0; i < 1'000'000; ++i) {
        const auto a = Clock::now();
        const auto b = Clock::now();
        h.record(ns_between(a, b));
    }
    return h;
}

// One of the slowest packets, to help explain the tail.
struct Slow {
    uint64_t ns;          // how long it took to process
    uint64_t time_ns;     // its capture time (nanoseconds since 1970 UTC)
    uint64_t sequence;    // its first message's sequence number
    uint16_t messages;    // how many messages it held
};

void print_row(const char* name, const LatencyHistogram& h) {
    std::printf("  %-12s p50 %6llu  p90 %6llu  p99 %6llu  p99.9 %6llu  p99.99 %7llu  max %8llu  (overflow %llu)\n",
                name,
                static_cast<unsigned long long>(h.percentile(50)), static_cast<unsigned long long>(h.percentile(90)),
                static_cast<unsigned long long>(h.percentile(99)), static_cast<unsigned long long>(h.percentile(99.9)),
                static_cast<unsigned long long>(h.percentile(99.99)), static_cast<unsigned long long>(h.max()),
                static_cast<unsigned long long>(h.overflow()));
}

template <typename Book>
void run(const char* name, std::span<const std::byte> bytes) {
    Book book(1 << 21);                 // built before timing: allocating the order table isn't per-packet work
    feed::Sequencer arbiter;
    LatencyHistogram per_packet;
    std::vector<Slow> slowest;          // the 5 slowest packets so far, slowest first
    uint64_t messages = 0, gaps = 0;

    auto on_message = [&](uint64_t, std::span<const std::byte> msg) {
        itch::dispatch(msg, book);
        ++messages;
    };
    auto on_gap = [&](uint64_t, uint64_t) { ++gaps; };

    std::size_t warmed = 0;   // the file is in memory up to this offset
    unsigned checksum = 0;    // from touch(): printed, so the warming can't be optimised away

    const OsCounters before = os_counters();
    const auto start = Clock::now();
    net::walk_pcap(bytes, [&](const net::UdpDatagram& d) {
        // Make sure this packet's bytes are in memory, warming the next chunk if not.
        // This runs before t0, so it is never part of a packet's time.
        const auto packet_end = static_cast<std::size_t>(d.payload.data() - bytes.data()) + d.payload.size();
        while (warmed < packet_end) {
            const std::size_t next = std::min(bytes.size(), warmed + kWarmChunk);
            checksum += touch(bytes.subspan(warmed, next - warmed));
            warmed = next;
        }

        // --- the timed part: everything a live handler does with one packet ---
        const auto t0 = Clock::now();
        arbiter.on_packet(d.payload, Clock::time_point{std::chrono::nanoseconds(d.time_ns)}, on_message, on_gap);
        const auto t1 = Clock::now();
        // ----------------------------------------------------------------------
        const uint64_t ns = ns_between(t0, t1);
        per_packet.record(ns);

        if (slowest.size() < 5 || ns > slowest.back().ns) {
            const auto header = mold::parse_mold_header(d.payload);
            slowest.push_back({ns, d.time_ns, header ? header->sequence : 0, header ? header->count : uint16_t{0}});
            std::sort(slowest.begin(), slowest.end(), [](const Slow& a, const Slow& b) { return a.ns > b.ns; });
            if (slowest.size() > 5) slowest.pop_back();
        }
    });
    const double secs = std::chrono::duration<double>(Clock::now() - start).count();
    const OsCounters after = os_counters();

    std::printf("%s: %llu packets, %llu messages in %.1f s; book errors %llu, gaps %llu (warm checksum %u)\n", name,
                static_cast<unsigned long long>(per_packet.count()), static_cast<unsigned long long>(messages), secs,
                static_cast<unsigned long long>(book.errors()), static_cast<unsigned long long>(gaps), checksum & 0xFF);
    std::printf("during the run: %ld page faults that needed I/O, %ld involuntary context switches\n",
                after.major_faults - before.major_faults, after.involuntary_switches - before.involuntary_switches);
    std::printf("per-packet processing time (ns):\n");
    print_row(name, per_packet);

    std::printf("the 5 slowest packets:\n");
    for (const Slow& s : slowest) {
        // ITCH times are New York; the pcap stores UTC. 30 Jan 2019 is EST (UTC-5).
        const uint64_t ny_ns = (s.time_ns - 5ull * 3600 * 1'000'000'000) % (24ull * 3600 * 1'000'000'000);
        std::printf("  %8llu ns  at %s (New York)  sequence %llu, %u messages\n", static_cast<unsigned long long>(s.ns),
                    itch::format_time(ny_ns).c_str(), static_cast<unsigned long long>(s.sequence), s.messages);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc < 2) return usage(argv[0]);
    const std::filesystem::path path = argv[1];
    const std::string_view which = argc > 2 ? argv[2] : "vector";
    if (which != "map" && which != "vector") return usage(argv[0]);

    // The page-cache hint for the mapped pcap (an experiment: it made no measurable
    // difference on a machine short of memory; chunked warming is what matters).
    const std::string_view hint = argc > 3 ? argv[3] : "normal";
    int advice = MADV_NORMAL;
    if (hint == "sequential") advice = MADV_SEQUENTIAL;
    else if (hint == "random") advice = MADV_RANDOM;
    else if (hint != "normal") return usage(argv[0]);
#ifndef NDEBUG
    std::printf("WARNING: assertions are on (not a Release build): numbers aren't representative\n");
#endif

    try {
        const common::MappedFile file(path);
        std::printf("%s: %.2f GB, page-cache hint: %.*s\n", path.c_str(), static_cast<double>(file.size()) / 1e9,
                    static_cast<int>(hint.size()), hint.data());
        if (!file.advise(advice)) std::perror("madvise");   // only a hint: carry on either way
        // (No up-front warm-up: run() warms the file chunk by chunk, just ahead of use.)

        std::printf("clock overhead (an empty start/stop, ns):\n");
        print_row("clock", clock_overhead());

        if (which == "map") run<book::BookBuilder>("map", file.bytes());
        else                run<book::VectorBookBuilder>("vector", file.bytes());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
