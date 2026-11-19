#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>

#include "common/byte_reader.hpp"
#include "itch/messages.hpp"
#include "mold/moldudp64.hpp"

void handle_message(std::span<const std::byte> msg);
void process_packet(std::span<const std::byte> pkt);

void handle_message(std::span<const std::byte> msg) {
    if (msg.empty()) return;

    const char type = std::to_integer<char>(msg[0]);
    switch (type) {
    case 'A': {
        auto order = itch::parse_add_order(msg);
        if (!order) {
            std::cerr << "Malformed Add Order (" << msg.size() << " bytes)\n";
            return;
        }
        std::cout << "Add Order\n";
        std::cout << "  Locate: " << order->locate << "\n";
        std::cout << "  Tracking: " << order->tracking << "\n";
        std::cout << "  Timestamp: " << order->timestamp_ns << "\n";
        std::cout << "  Order Ref: " << order->order_ref << "\n";
        std::cout << "  Side: " << order->side << "\n";
        std::cout << "  Shares: " << order->shares << "\n";
        std::cout << "  Stock: " << std::string(order->stock, 8) << "\n";
        std::cout << "  Price: " << order->price << "\n";
        break;
    }
    default:
        std::cout << "Unhandled message type '" << type << "' (" << msg.size() << " bytes)\n";
        break;
    }
}

void process_packet(std::span<const std::byte> pkt) {
    auto header = mold::parse_mold_header(pkt);
    if (!header) {
        std::cerr << "Packet too short for MoldUDP64 header\n";
        return;
    }

    std::cout << "Session: " << std::string_view(header->session.data(), header->session.size()) << "\n";
    std::cout << "Sequence: " << header->sequence << "\n";
    std::cout << "Count: " << header->count << "\n";

    std::size_t offset = 20;  // just after the header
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
        handle_message(pkt.subspan(offset + 2, len));

        offset += 2 + len;  // jump to the next length field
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

    process_packet(std::as_bytes(std::span{pkt}));
    return 0;
}
