#pragma once

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>

#include "common/byte_reader.hpp"
#include "mold/moldudp64.hpp"
#include "mold/sequence_tracker.hpp"

namespace feed {

// Walks one MoldUDP64 packet (one UDP datagram). Runs the sequence tracker once,
// then calls on_message(msg) for each new message, skipping the first `skip`
// already-seen ones. Knows nothing about ITCH: the caller decides what a message means.
template <typename OnMessage>
void process_packet(std::span<const std::byte> pkt, mold::SequenceTracker& tracker,
                    OnMessage&& on_message) {
    auto header = mold::parse_mold_header(pkt);
    if (!header) {
        std::cerr << "Packet too short for MoldUDP64 header\n";
        return;
    }

    const auto result = tracker.on_packet(header->sequence, header->count);

    if (result.gap_count != 0) {
        std::cerr << "GAP " << result.gap_first << "-" << (result.gap_first + result.gap_count - 1)
                  << " (" << result.gap_count << " lost)\n";
    }

    if (header->count == mold::SequenceTracker::kEndOfSession) {
        return;  // carries no messages; don't walk 65535 of them
    }

    std::size_t offset = mold::kHeaderSize;
    for (uint16_t i = 0; i < header->count; ++i) {
        if (offset + 2 > pkt.size()) {
            std::cerr << "Truncated packet: missing length field for message " << i << "\n";
            return;
        }
        const uint16_t len = read_be<uint16_t>(pkt.subspan(offset).first<2>());

        if (offset + 2 + len > pkt.size()) {
            std::cerr << "Truncated packet: message " << i << " claims " << len << " bytes\n";
            return;
        }
        // Still walk skipped messages: their length fields are how we find the next one.
        if (i >= result.skip) {
            on_message(pkt.subspan(offset + 2, len));
        }

        offset += 2 + len;  // jump to the next length field
    }
}

} // namespace feed
