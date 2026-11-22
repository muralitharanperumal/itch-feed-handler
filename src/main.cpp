#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>

#include "feed/sequencer.hpp"
#include "itch/dispatch.hpp"
#include "itch/printing_handler.hpp"

void handle_gap(uint64_t first, uint64_t count);

void handle_gap(uint64_t first, uint64_t count) {
    std::cerr << "GAP " << first << "-" << (first + count - 1) << " (" << count << " lost)\n";
}

int main() {
    const uint8_t pkt[] = {
        0x53, 0x45, 0x53, 0x53, 0x49, 0x4F, 0x4E, 0x30, 0x30, 0x31, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x03, 0xE8, 0x00, 0x02, 0x00, 0x24, 0x41, 0x00,
        0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF0, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x03, 0xE9, 0x42, 0x00, 0x00, 0x00, 0x64, 0x41, 0x41,
        0x50, 0x4C, 0x20, 0x20, 0x20, 0x20, 0x00, 0x1C, 0xEA, 0x58, 0x00, 0x13,
        0x44, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xDA, 0x03, 0x88, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE9,
    };

    itch::PrintingHandler printer(std::cout);

    // The Sequencer hands over each new message with its sequence number;
    // dispatch routes it by type to the printer.
    auto on_message = [&printer](uint64_t seq, std::span<const std::byte> msg) {
        std::cout << "[seq " << seq << "] ";
        itch::dispatch(msg, printer);
    };

    feed::Sequencer sequencer;
    const auto bytes = std::as_bytes(std::span{pkt});

    std::cout << "--- packet seq=1000 count=2 ---\n";
    sequencer.on_packet(bytes, feed::Clock::now(), on_message, handle_gap);   // both handled
    std::cout << "--- same packet again ---\n";
    sequencer.on_packet(bytes, feed::Clock::now(), on_message, handle_gap);   // duplicate
    return 0;
}
