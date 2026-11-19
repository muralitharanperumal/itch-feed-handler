#pragma once

#include <cstdint>
#include <iostream>
#include <optional>

namespace mold {

// Tracks the next expected MoldUDP64 sequence number. Holds no parsing logic.
class SequenceTracker {
public:
    // Returns how many leading messages of this packet to SKIP (0 = process all; count = drop all).
    // Reports gaps on stdout.
    uint16_t on_packet(uint64_t seq, uint16_t count) {
        if (!expected_) {               // first packet: accept whatever we get
            expected_ = seq + count;
            return 0;
        }

        const uint64_t expected = *expected_;

        if (seq > expected) {           // gap: [expected, seq) was never seen
            std::cout << "  GAP " << expected << "-" << (seq - 1)
                      << " (" << (seq - expected) << " lost)\n";
            expected_ = seq + count;
            return 0;
        }

        // seq <= expected, so this difference cannot wrap.
        const uint64_t already_seen = expected - seq;
        if (already_seen >= count) {    // full duplicate (or in-order heartbeat)
            return count;
        }

        // Partial overlap: the first already_seen messages are old, the rest are new.
        // already_seen < count <= UINT16_MAX here, so the narrowing cast is safe.
        expected_ = seq + count;
        return static_cast<uint16_t>(already_seen);
    }

    std::optional<uint64_t> expected() const { return expected_; }

private:
    std::optional<uint64_t> expected_;
};

} // namespace mold
