#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>

#include "feed/sequencer.hpp"
#include "itch/messages.hpp"

void handle_message(uint64_t seq, std::span<const std::byte> msg);
void handle_gap(uint64_t first, uint64_t count);

void handle_gap(uint64_t first, uint64_t count) {
    std::cerr << "GAP " << first << "-" << (first + count - 1) << " (" << count << " lost)\n";
}

void handle_message(uint64_t seq, std::span<const std::byte> msg) {
    if (msg.empty()) return;

    std::cout << "[seq " << seq << "] ";
    const char type = std::to_integer<char>(msg[0]);
    switch (type) {
    case 'A': {
        auto order = itch::parse_add_order(msg);
        if (!order) {
            std::cerr << "Malformed Add Order (" << msg.size() << " bytes)\n";
            return;
        }
        std::cout << "Add Order\n";
        std::cout << "  Locate: " << order->header.locate << "\n";
        std::cout << "  Tracking: " << order->header.tracking << "\n";
        std::cout << "  Timestamp: " << order->header.timestamp_ns << "\n";
        std::cout << "  Order Ref: " << order->order_ref << "\n";
        std::cout << "  Side: " << order->side << "\n";
        std::cout << "  Shares: " << order->shares << "\n";
        std::cout << "  Stock: " << std::string(order->stock, 8) << "\n";
        std::cout << "  Price: " << order->price << "\n";
        break;
    }
    case 'D': {
        auto del = itch::parse_order_delete(msg);
        if (!del) {
            std::cerr << "Malformed Order Delete (" << msg.size() << " bytes)\n";
            return;
        }
        std::cout << "Order Delete\n";
        std::cout << "  Locate: " << del->header.locate << "\n";
        std::cout << "  Tracking: " << del->header.tracking << "\n";
        std::cout << "  Timestamp: " << del->header.timestamp_ns << "\n";
        std::cout << "  Order Ref: " << del->order_ref << "\n";
        break;
    }
    default:
        std::cout << "Unhandled message type '" << type << "' (" << msg.size() << " bytes)\n";
        break;
    }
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

    feed::Sequencer sequencer;
    const auto bytes = std::as_bytes(std::span{pkt});

    std::cout << "--- packet seq=1000 count=2 ---\n";
    sequencer.on_packet(bytes, feed::Clock::now(), handle_message, handle_gap);   // both handled
    std::cout << "--- same packet again ---\n";
    sequencer.on_packet(bytes, feed::Clock::now(), handle_message, handle_gap);   // duplicate
    return 0;
}
