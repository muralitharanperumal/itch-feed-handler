// Tests for write_be and mold::Packer: field writes, how messages split across packets,
// sequence numbering, End of Session, and a round trip through the receiver's own code
// (walk_messages, Sequencer): what the packer sends, the feed handler must read back.

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/byte_reader.hpp"
#include "common/byte_writer.hpp"
#include "feed/packet_processor.hpp"
#include "feed/sequencer.hpp"
#include "mold/moldudp64.hpp"
#include "mold/packer.hpp"
#include "mold/sequence_tracker.hpp"

namespace {

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

using Bytes = std::vector<std::byte>;

const std::array<char, 10> kSession = {'S', 'E', 'S', 'S', 'I', 'O', 'N', '0', '0', '1'};

// A fake message of `size` bytes, every byte `fill`: enough to tell messages apart.
Bytes msg(std::size_t size, uint8_t fill) { return Bytes(size, std::byte{fill}); }

// Collects every packet the packer sends (copied: the packer reuses its buffer).
struct Sink {
    std::vector<Bytes> packets;
    auto handler() {
        return [this](std::span<const std::byte> p) { packets.emplace_back(p.begin(), p.end()); };
    }
};

// One packet's header, and its messages as the receiver's walker finds them.
struct Unpacked {
    mold::MoldHeader header;
    std::vector<Bytes> messages;
    bool walked;   // walk_messages found exactly `count` whole messages
};

Unpacked unpack(const Bytes& p) {
    Unpacked u{*mold::parse_mold_header(p), {}, false};
    if (u.header.count == mold::SequenceTracker::kEndOfSession) return u;
    u.walked = feed::walk_messages(p, u.header.sequence, u.header.count, 0,
                                   [&](uint64_t, std::span<const std::byte> m) { u.messages.emplace_back(m.begin(), m.end()); });
    return u;
}

// --- write_be ----------------------------------------------------------------------

constexpr bool write_be_round_trips() {
    std::array<std::byte, 8> b{};
    write_be(std::span(b).subspan<0, 2>(), uint16_t{0x1234});
    write_be(std::span(b).subspan<2, 6>(), uint64_t{0xAABB'CCDD'EEFF});
    return b[0] == std::byte{0x12} && b[1] == std::byte{0x34}
        && read_be<uint64_t>(std::span<const std::byte, 6>(std::span(b).subspan<2, 6>())) == 0xAABB'CCDD'EEFF;
}
static_assert(write_be_round_trips(), "write_be then read_be gives the value back");

void write_be_test() {
    std::array<std::byte, 4> price{};
    write_be(std::span(price), uint32_t{1895000});
    check("write_be 1895000 -> 00 1C EA 58",
          price == std::array{std::byte{0x00}, std::byte{0x1C}, std::byte{0xEA}, std::byte{0x58}});

    std::array<std::byte, 6> ts{};
    write_be(std::span(ts), uint64_t{0xFFFF'0102'0304'0506});   // 8-byte value, 6-byte field
    check("write_be keeps only the low N bytes",
          ts == std::array{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}, std::byte{6}});
}

// --- Packer ------------------------------------------------------------------------

// Room for exactly two 5-byte messages: header 20 + 2 x (2 + 5) = 34.
constexpr std::size_t kTwoSmall = mold::kHeaderSize + 2 * (2 + 5);

void empty_test() {
    mold::Packer p(kSession, 1, kTwoSmall);
    Sink sink;
    p.flush(sink.handler());
    check("flush with nothing packed sends nothing", sink.packets.empty());

    p.end_session(sink.handler());
    const auto u = unpack(sink.packets.at(0));
    check("End of Session alone: one header-only packet",
          sink.packets.size() == 1 && sink.packets[0].size() == mold::kHeaderSize);
    check("End of Session alone: seq 1, count 0xFFFF",
          u.header.sequence == 1 && u.header.count == mold::SequenceTracker::kEndOfSession);
    check("session copied into the header", u.header.session == kSession);
}

void split_test() {
    mold::Packer p(kSession, 1, kTwoSmall);
    Sink sink;
    for (uint8_t i = 1; i <= 5; ++i) p.add(msg(5, i), sink.handler());
    check("5 messages, room for 2: 2 packets sent so far", sink.packets.size() == 2);
    p.end_session(sink.handler());

    check("then flush + End of Session: 4 packets", sink.packets.size() == 4);
    const auto a = unpack(sink.packets.at(0));
    const auto b = unpack(sink.packets.at(1));
    const auto c = unpack(sink.packets.at(2));
    const auto e = unpack(sink.packets.at(3));
    check("packet 1: seq 1, 2 messages, full", a.header.sequence == 1 && a.header.count == 2 && sink.packets[0].size() == kTwoSmall);
    check("packet 2: seq 3, 2 messages", b.header.sequence == 3 && b.header.count == 2);
    check("packet 3: seq 5, 1 message, part-full", c.header.sequence == 5 && c.header.count == 1 && sink.packets[2].size() == 20 + 7);
    check("End of Session: seq 6 (one past the last message)", e.header.sequence == 6);
    check("walker reads every packet back whole", a.walked && b.walked && c.walked);
    check("messages come back in order, unchanged",
          // std::vector<Bytes>, not std::vector{...}: with one element, CTAD would copy it
          a.messages == std::vector<Bytes>{msg(5, 1), msg(5, 2)} && b.messages == std::vector<Bytes>{msg(5, 3), msg(5, 4)}
          && c.messages == std::vector<Bytes>{msg(5, 5)});
    check("next_sequence after End of Session is 6", p.next_sequence() == 6);
}

void fit_test() {
    mold::Packer p(kSession, 1, kTwoSmall);
    Sink sink;
    check("a message filling the whole packet fits", p.add(msg(kTwoSmall - 20 - 2, 7), sink.handler()));
    check("one byte more never fits: rejected", !p.add(msg(kTwoSmall - 20 - 1, 8), sink.handler()));
    check("the rejected message didn't flush or count", sink.packets.empty() && p.next_sequence() == 1);

    p.flush(sink.handler());
    check("the full packet is exactly max_payload bytes",
          sink.packets.size() == 1 && sink.packets[0].size() == kTwoSmall && unpack(sink.packets[0]).header.count == 1);
}

void first_sequence_test() {
    mold::Packer p(kSession, 1000, kTwoSmall);
    Sink sink;
    for (uint8_t i = 0; i < 3; ++i) p.add(msg(5, i), sink.handler());
    p.flush(sink.handler());
    check("starting at 1000: packets carry 1000, 1002",
          unpack(sink.packets.at(0)).header.sequence == 1000 && unpack(sink.packets.at(1)).header.sequence == 1002);
    check("next_sequence is 1003", p.next_sequence() == 1003);
}

void default_size_test() {
    mold::Packer p(kSession);
    Sink sink;
    for (int i = 0; i < 1000; ++i) p.add(msg(36, 1), sink.handler());   // A-sized messages
    p.flush(sink.handler());
    // (1472 - 20) / (2 + 36) = 38 per packet
    bool sizes_ok = true;
    for (const Bytes& pkt : sink.packets) sizes_ok = sizes_ok && pkt.size() <= mold::Packer::kMaxPayload;
    check("default packets never exceed 1472 bytes", sizes_ok);
    check("36-byte messages: 38 per full packet", unpack(sink.packets.at(0)).header.count == 38);
}

// Random message sizes through the Packer, then through the feed handler's Sequencer:
// every message must arrive once, in order, with no gap declared.
void sequencer_round_trip_test() {
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> size(1, 50);
    std::vector<Bytes> sent;
    for (int i = 0; i < 20'000; ++i) sent.push_back(msg(static_cast<std::size_t>(size(rng)), static_cast<uint8_t>(i)));

    mold::Packer p(kSession);
    Sink sink;
    for (const Bytes& m : sent) p.add(m, sink.handler());
    p.end_session(sink.handler());

    feed::Sequencer sequencer;
    std::vector<Bytes> got;
    uint64_t next_seq = 1, gaps = 0;
    bool in_order = true;
    for (const Bytes& pkt : sink.packets) {
        sequencer.on_packet(std::span<const std::byte>(pkt), feed::Clock::now(),
            [&](uint64_t seq, std::span<const std::byte> m) {
                in_order = in_order && seq == next_seq++;
                got.emplace_back(m.begin(), m.end());
            },
            [&](uint64_t, uint64_t) { ++gaps; });
    }
    check("20,000 random-size messages: Sequencer delivers all, in order, no gaps",
          got == sent && in_order && gaps == 0);
}

} // namespace

int main() {
    write_be_test();
    empty_test();
    split_test();
    fit_test();
    first_sequence_test();
    default_size_test();
    sequencer_round_trip_test();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
