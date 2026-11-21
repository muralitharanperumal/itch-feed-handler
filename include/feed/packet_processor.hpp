#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>

#include "common/byte_reader.hpp"
#include "mold/moldudp64.hpp"

namespace feed {

// Anything callable as handler(seq, msg). Checked as F& because handlers are
// always called through a named reference (an lvalue), possibly many times.
template <typename F>
concept MessageHandler = std::invocable<F&, uint64_t, std::span<const std::byte>>;

// Walks the length-prefixed messages of one MoldUDP64 packet and calls
// on_message(seq, msg) for each message from index `skip` onwards.
// Message i has sequence number first_seq + i. Returns false if the packet is truncated.
template <MessageHandler OnMessage>
bool walk_messages(std::span<const std::byte> pkt, uint64_t first_seq, uint16_t count,
                   uint16_t skip, OnMessage&& on_message) {
    std::size_t offset = mold::kHeaderSize;
    for (uint16_t i = 0; i < count; ++i) {
        if (offset + 2 > pkt.size()) {
            std::cerr << "Truncated packet: missing length field for message " << i << "\n";
            return false;
        }
        const uint16_t len = read_be<uint16_t>(pkt.subspan(offset).first<2>());

        if (offset + 2 + len > pkt.size()) {
            std::cerr << "Truncated packet: message " << i << " claims " << len << " bytes\n";
            return false;
        }
        // Still walk skipped messages: their length fields are how we find the next one.
        if (i >= skip) {
            on_message(first_seq + i, pkt.subspan(offset + 2, len));
        }

        offset += 2 + len;  // jump to the next length field
    }
    return true;
}

} // namespace feed
