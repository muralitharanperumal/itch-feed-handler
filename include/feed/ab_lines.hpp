#pragma once

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <random>
#include <span>

namespace feed {

// One packet arriving on one line.
struct Arrival {
    uint64_t time_ns;                     // when the receiver gets it
    char line;                            // 'A' or 'B'
    std::span<const std::byte> payload;   // the MoldUDP64 packet (a view: the capture stays mapped)
};

template <typename F>
concept ArrivalHandler = std::invocable<F&, const Arrival&>;

struct AbLinesConfig {
    double drop = 0.01;          // per packet: lost on A only with this chance, on B only likewise
    double lose_both = 0.0;      // per packet: lost on both lines, a gap nothing can fill
    uint64_t skew_ns = 20'000;   // B arrives this much after A (a longer path)
    double gbps = 10.0;          // line rate: back-to-back packets queue on the wire
    uint64_t seed = 1;
};

struct AbLinesStats {
    uint64_t sent = 0;          // packets the exchange sent (each goes on both lines)
    uint64_t lost_a = 0;        // lost on A only (B has it)
    uint64_t lost_b = 0;        // lost on B only (A has it)
    uint64_t lost_both = 0;     // lost on both
    std::size_t max_b_queue = 0;   // most B packets in flight at once
};

// Simulates the two redundant lines of a feed from one stream of sent packets, and hands
// over the arrivals of both lines merged in time order, as one receiver would see them.
//
// Both lines carry the same packets; the drops are independent, B lags A by skew_ns, and
// both share one serialisation clock. Since A's arrivals and B's arrivals each come in
// time order, merging them needs only a FIFO of B packets not yet due.
class AbLines {
public:
    explicit AbLines(const AbLinesConfig& config) : config_(config), rng_(config.seed) {}

    // The exchange sends `payload` at `sent_ns`. Emits every arrival due by A's copy of it.
    template <ArrivalHandler OnArrival>
    void send(std::span<const std::byte> payload, uint64_t sent_ns, OnArrival&& on_arrival) {
        ++stats_.sent;

        // On the wire: it starts when it's sent or when the previous packet is done,
        // whichever is later. Preamble 8 + Eth/IP/UDP 42 + payload + FCS 4 + gap 12.
        const double wire_bytes = static_cast<double>(8 + 42 + payload.size() + 4 + 12);
        const uint64_t start = std::max(sent_ns, done_ns_);
        done_ns_ = start + static_cast<uint64_t>(wire_bytes * 8.0 / config_.gbps);   // 8 bits / (bits per ns)

        // One roll decides the packet's fate:
        //   [0, p)          lost on A only     [p, 2p)       lost on B only
        //   [2p, 2p + q)    lost on both       [2p + q, 1)   arrives on both
        const double u = uniform_(rng_);
        const double p = config_.drop;
        const bool lost_a = u < p;
        const bool lost_b = u >= p && u < 2 * p;
        const bool lost_both = u >= 2 * p && u < 2 * p + config_.lose_both;
        const bool on_a = !lost_a && !lost_both;
        const bool on_b = !lost_b && !lost_both;
        stats_.lost_a += lost_a;
        stats_.lost_b += lost_b;
        stats_.lost_both += lost_both;

        if (on_b) {
            b_queue_.push_back({done_ns_ + config_.skew_ns, 'B', payload});
            stats_.max_b_queue = std::max(stats_.max_b_queue, b_queue_.size());
        }
        release_b_until(done_ns_, on_arrival);   // B packets due at or before A's copy
        if (on_a) on_arrival(Arrival{done_ns_, 'A', payload});
    }

    // No more packets: the B packets still in flight arrive.
    template <ArrivalHandler OnArrival>
    void finish(OnArrival&& on_arrival) { release_b_until(UINT64_MAX, on_arrival); }

    const AbLinesStats& stats() const { return stats_; }

private:
    template <ArrivalHandler OnArrival>
    void release_b_until(uint64_t t, OnArrival& on_arrival) {
        while (!b_queue_.empty() && b_queue_.front().time_ns <= t) {
            on_arrival(b_queue_.front());
            b_queue_.pop_front();
        }
    }

    AbLinesConfig config_;
    std::mt19937_64 rng_;
    std::uniform_real_distribution<double> uniform_{0.0, 1.0};
    uint64_t done_ns_ = 0;          // when the wire is free again
    std::deque<Arrival> b_queue_;   // B packets sent but not yet arrived, in time order
    AbLinesStats stats_;
};

} // namespace feed
