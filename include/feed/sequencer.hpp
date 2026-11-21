#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "feed/packet_processor.hpp"
#include "mold/moldudp64.hpp"
#include "mold/sequence_tracker.hpp"

namespace feed {

using Clock = std::chrono::steady_clock;

// Called as on_gap(first, count) when [first, first + count) is declared lost.
template <typename F>
concept GapHandler = std::invocable<F&, uint64_t, uint64_t>;

struct SequencerConfig {
    // Latency vs completeness: set comfortably above the measured A/B line skew.
    Clock::duration gap_timeout = std::chrono::microseconds{100};
    // A buffer this full means the hole won't fill itself: declare it immediately.
    std::size_t max_held = 64;
};

// The A/B arbiter: feed it packets from both lines and it delivers messages in exact
// sequence order, exactly once.
//
// Packets that arrive ahead of expected are held (not processed, expected not advanced).
// Whenever a packet fills the hole at expected, it is processed and the buffer is drained
// of every held packet that is now next in line.
//
// If the hole stays open longer than gap_timeout (or too many packets are held), the
// hole [expected, lowest_held) is declared lost, expected jumps to lowest_held, and the
// buffer drains as usual.
//
// Time is passed in, never read here, so tests can drive it deterministically.
class Sequencer {
public:
    explicit Sequencer(SequencerConfig config = {}) : config_(config) {}

    // on_message(seq, msg) is called for each new message, in sequence order.
    // on_gap(first, count) is called for each hole given up on.
    template <MessageHandler OnMessage, GapHandler OnGap>
    void on_packet(std::span<const std::byte> pkt, Clock::time_point now,
                   OnMessage&& on_message, OnGap&& on_gap) {
        if (auto header = mold::parse_mold_header(pkt)) {
            const auto r = tracker_.on_packet(header->sequence, header->count);
            switch (r.action) {
            case mold::SeqAction::Drop:
                break;
            case mold::SeqAction::Hold:
                hold(header->sequence, header->count, pkt, now);
                break;
            case mold::SeqAction::Process:
                walk_messages(pkt, header->sequence, header->count, r.skip, on_message);
                drain(on_message);
                break;
            }
        } else {
            std::cerr << "Packet too short for MoldUDP64 header\n";
        }
        expire(now, on_message, on_gap);
    }

    // Call periodically from the main loop: fires the timeout even when no packets arrive.
    template <MessageHandler OnMessage, GapHandler OnGap>
    void on_tick(Clock::time_point now, OnMessage&& on_message, OnGap&& on_gap) {
        expire(now, on_message, on_gap);
    }

    std::optional<uint64_t> expected() const { return tracker_.expected(); }
    std::size_t held_packets() const { return buffer_.size(); }

private:
    struct HeldPacket {
        uint16_t count = 0;
        Clock::time_point held_at{};
        std::vector<std::byte> bytes;   // copy: the caller's receive buffer gets reused
    };

    void hold(uint64_t seq, uint16_t count, std::span<const std::byte> pkt,
              Clock::time_point now) {
        if (buffer_.empty()) {
            gap_started_at_ = now;      // first packet held: start the clock
        }
        // Keyed by sequence: the same packet held from both lines is stored once.
        auto [it, inserted] = buffer_.try_emplace(seq);
        if (inserted) {
            it->second.count = count;
            it->second.held_at = now;
            it->second.bytes.assign(pkt.begin(), pkt.end());
        }
    }

    // Release held packets that are now next in line. begin() is the lowest held
    // sequence (O(1)); if it is still ahead of expected, the hole isn't filled yet.
    template <MessageHandler OnMessage>
    void drain(OnMessage& on_message) {
        bool released = false;
        while (!buffer_.empty()) {
            auto it = buffer_.begin();
            if (it->first > *tracker_.expected()) break;

            const uint64_t seq = it->first;
            HeldPacket held = std::move(it->second);
            buffer_.erase(it);
            released = true;

            // Same rules as a live packet: it may now be a duplicate or an overlap.
            const auto r = tracker_.on_packet(seq, held.count);
            if (r.action == mold::SeqAction::Process) {
                walk_messages(held.bytes, seq, held.count, r.skip, on_message);
            }
        }
        if (released) restart_clock();
    }

    // The hole now at the front has been known about since the earliest remaining
    // packet was held. (Empty buffer = no hole; the clock isn't read.)
    void restart_clock() {
        if (buffer_.empty()) return;
        gap_started_at_ = buffer_.begin()->second.held_at;
        for (const auto& [seq, held] : buffer_) {
            if (held.held_at < gap_started_at_) gap_started_at_ = held.held_at;
        }
    }

    // Give up on the hole at expected while it has timed out or the buffer is too full.
    // Each round declares one gap and drains at least one packet, so the loop ends.
    template <MessageHandler OnMessage, GapHandler OnGap>
    void expire(Clock::time_point now, OnMessage& on_message, OnGap& on_gap) {
        while (!buffer_.empty() &&
               (now - gap_started_at_ > config_.gap_timeout ||
                buffer_.size() > config_.max_held)) {
            const auto gap = tracker_.skip_to(buffer_.begin()->first);
            if (gap.count != 0) on_gap(gap.first, gap.count);
            drain(on_message);
        }
    }

    SequencerConfig config_;
    mold::SequenceTracker tracker_;
    std::map<uint64_t, HeldPacket> buffer_;
    Clock::time_point gap_started_at_{};   // only meaningful while buffer_ is non-empty
};

} // namespace feed
