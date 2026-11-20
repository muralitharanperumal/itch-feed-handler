// Replay tests: build real MoldUDP64 packets, feed them through feed::process_packet,
// and check which messages actually reach the handler.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "feed/packet_processor.hpp"
#include "mold/sequence_tracker.hpp"

namespace {

using Bytes = std::vector<std::byte>;

// Sample ITCH messages (same bytes as in main.cpp).
const uint8_t kAddOrder[] = {
    0x41, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF0, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE9, 0x42, 0x00, 0x00, 0x00, 0x64,
    0x41, 0x41, 0x50, 0x4C, 0x20, 0x20, 0x20, 0x20, 0x00, 0x1C, 0xEA, 0x58,
};
const uint8_t kOrderDelete[] = {
    0x44, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xDA, 0x03, 0x88, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE9,
};

void put_be(Bytes& out, uint64_t value, int width) {
    for (int i = width - 1; i >= 0; --i) {
        out.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFF));
    }
}

Bytes header(uint64_t seq, uint16_t count) {
    Bytes out;
    for (char c : std::string("SESSION001")) out.push_back(static_cast<std::byte>(c));
    put_be(out, seq, 8);
    put_be(out, count, 2);
    return out;
}

Bytes packet(uint64_t seq, std::initializer_list<std::span<const uint8_t>> msgs) {
    Bytes out = header(seq, static_cast<uint16_t>(msgs.size()));
    for (auto msg : msgs) {
        put_be(out, msg.size(), 2);
        for (auto b : msg) out.push_back(static_cast<std::byte>(b));
    }
    return out;
}

Bytes end_of_session(uint64_t seq) {
    return header(seq, mold::SequenceTracker::kEndOfSession);
}

// Feeds packets through one tracker. Returns the type byte of every handled
// message, with '|' between packets, e.g. "AD|" = 'A','D' from packet 1, nothing from packet 2.
std::string replay(std::initializer_list<Bytes> packets) {
    mold::SequenceTracker tracker;
    std::string handled;
    bool first = true;
    for (const auto& p : packets) {
        if (!first) handled += '|';
        first = false;
        feed::process_packet(std::span<const std::byte>{p}, tracker,
                             [&](std::span<const std::byte> msg) {
                                 handled += std::to_integer<char>(msg[0]);
                             });
    }
    return handled;
}

int failures = 0;

void check(const char* name, const std::string& got, const std::string& want) {
    const bool ok = got == want;
    std::cout << (ok ? "PASS " : "FAIL ") << name << ": got \"" << got << "\"";
    if (!ok) std::cout << " want \"" << want << "\"";
    std::cout << "\n";
    if (!ok) ++failures;
}

} // namespace

int main() {
    const Bytes first = packet(1000, {kAddOrder, kOrderDelete});   // covers 1000-1001

    check("first packet: both handled",
          replay({first}), "AD");

    check("exact duplicate: nothing handled",
          replay({first, first}), "AD|");

    check("seq 1001, 1 message (already seen): skipped",
          replay({first, packet(1001, {kOrderDelete})}), "AD|");

    check("seq 1001, 2 messages: old 1001 skipped, new 1002 handled",
          replay({first, packet(1001, {kOrderDelete, kAddOrder})}), "AD|A");

    check("in order after first",
          replay({first, packet(1002, {kAddOrder})}), "AD|A");

    check("gap 1002-1004, then message 1005 handled",
          replay({first, packet(1005, {kOrderDelete})}), "AD|D");

    check("end of session: nothing handled",
          replay({first, end_of_session(1002)}), "AD|");

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
