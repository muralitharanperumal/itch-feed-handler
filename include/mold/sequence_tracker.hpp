#pragma once

#include <cstdint>
#include <optional>

namespace mold {

enum class SeqAction : uint8_t {
    Process,   // handle messages from index `skip` onwards; expected has advanced
    Drop,      // nothing new in this packet (duplicate, stale, end of session)
    Hold,      // arrived ahead of expected: buffer it, expected is unchanged
};

struct SeqResult {
    SeqAction action;
    uint16_t  skip;   // only meaningful for Process: leading messages already seen
};

struct Gap {
    uint64_t first;   // first lost sequence number
    uint64_t count;   // 0 = nothing was skipped
};

// Tracks the next expected MoldUDP64 sequence number. Holds no parsing logic,
// no packet bytes and does no I/O: it only decides what to do with a packet.
//
//   Duplicate           S + C <= expected       Drop
//   In order / overlap  S <= expected < S + C   Process from expected, advance
//   Early               S > expected            Hold, don't advance
class SequenceTracker {
public:
    static constexpr uint16_t kEndOfSession = 0xFFFF;

    [[nodiscard]] SeqResult on_packet(uint64_t seq, uint16_t count) {
        if (count == kEndOfSession) {   // end of session: carries no messages
            return {SeqAction::Drop, 0};
        }

        if (!expected_) {               // first packet: accept whatever we get
            expected_ = seq + count;
            return {SeqAction::Process, 0};
        }

        const uint64_t expected = *expected_;

        if (seq == expected) {          // in order (also covers in-order heartbeats)
            expected_ = seq + count;
            return {SeqAction::Process, 0};
        }

        if (seq > expected) {           // early: [expected, seq) hasn't arrived yet
            return {SeqAction::Hold, 0};
        }

        // seq < expected, so this difference cannot wrap and is at least 1.
        const uint64_t already_seen = expected - seq;
        if (already_seen >= count) {    // duplicate: S + C <= expected
            return {SeqAction::Drop, 0};
        }

        // Overlap: the first already_seen messages are old, the rest are new.
        // already_seen < count <= UINT16_MAX here, so the narrowing cast is safe.
        expected_ = seq + count;
        return {SeqAction::Process, static_cast<uint16_t>(already_seen)};
    }

    // Gives up on the hole [expected, seq): declares it lost and moves expected to seq.
    // Called when a gap times out, with the lowest held packet's sequence.
    // Does nothing if seq is not ahead of expected, so the subtraction never wraps.
    [[nodiscard]] Gap skip_to(uint64_t seq) {
        if (!expected_ || seq <= *expected_) {
            return {expected_.value_or(seq), 0};
        }
        const uint64_t expected = *expected_;
        expected_ = seq;
        return {expected, seq - expected};
    }

    std::optional<uint64_t> expected() const { return expected_; }

private:
    std::optional<uint64_t> expected_;
};

} // namespace mold
