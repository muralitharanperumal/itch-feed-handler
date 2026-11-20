#pragma once

#include <cstdint>
#include <optional>

namespace mold {

struct SeqResult {
    uint16_t skip;        // leading messages of this packet to skip (already seen)
    uint64_t gap_first;   // first lost sequence number
    uint64_t gap_count;   // 0 = no gap
};

// Tracks the next expected MoldUDP64 sequence number. Holds no parsing logic
// and does no I/O: gaps are returned to the caller, who decides how to react.
class SequenceTracker {
public:
    static constexpr uint16_t kEndOfSession = 0xFFFF;

    [[nodiscard]] SeqResult on_packet(uint64_t seq, uint16_t count) {
        if (count == kEndOfSession) {   // end of session: carries no messages
            return {0, 0, 0};
        }

        if (!expected_) {               // first packet: accept whatever we get
            expected_ = seq + count;
            return {0, 0, 0};
        }

        const uint64_t expected = *expected_;

        if (seq == expected) {          // in order (also covers in-order heartbeats)
            expected_ = seq + count;
            return {0, 0, 0};
        }

        if (seq > expected) {           // gap: [expected, seq) was never seen
            expected_ = seq + count;
            return {0, expected, seq - expected};
        }

        // seq < expected, so this difference cannot wrap and is at least 1.
        const uint64_t already_seen = expected - seq;
        if (already_seen >= count) {    // full duplicate (or stale heartbeat)
            return {count, 0, 0};
        }

        // Partial overlap: the first already_seen messages are old, the rest are new.
        // already_seen < count <= UINT16_MAX here, so the narrowing cast is safe.
        expected_ = seq + count;
        return {static_cast<uint16_t>(already_seen), 0, 0};
    }

    std::optional<uint64_t> expected() const { return expected_; }

private:
    std::optional<uint64_t> expected_;
};

} // namespace mold
