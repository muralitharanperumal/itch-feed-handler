// Replay tests: build real MoldUDP64 packets, feed them through feed::Sequencer,
// and check which messages reach the handler, and in what order.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "feed/sequencer.hpp"
#include "mold/sequence_tracker.hpp"

namespace {

using namespace std::chrono_literals;
using Bytes = std::vector<std::byte>;
using feed::Clock;

// Fixed time base: tests advance time explicitly, no real waiting.
const Clock::time_point t0{};
constexpr auto kTimeout = 100us;

// Sample ITCH messages (same bytes as in main.cpp). Content doesn't matter here:
// messages carry no sequence number, so the same bytes work at any position.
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

// One-message packet: enough when only the sequence number matters.
Bytes one(uint64_t seq) { return packet(seq, {kAddOrder}); }

// Packet with n messages: seq .. seq + n - 1.
Bytes many(uint64_t seq, uint16_t n) {
    Bytes out = header(seq, n);
    for (uint16_t i = 0; i < n; ++i) {
        put_be(out, sizeof(kAddOrder), 2);
        for (auto b : kAddOrder) out.push_back(static_cast<std::byte>(b));
    }
    return out;
}

Bytes heartbeat(uint64_t seq) { return header(seq, 0); }

Bytes end_of_session(uint64_t seq) {
    return header(seq, mold::SequenceTracker::kEndOfSession);
}

// Drives one Sequencer and records what it emits, as space-separated events:
// a delivered message is its sequence number, a declared gap is "gap:first-last".
class Harness {
    // Defined first: functions with deduced return types must be seen before use.
    void add(const std::string& e) { events += (events.empty() ? "" : " ") + e; }
    auto on_message() {
        return [this](uint64_t seq, std::span<const std::byte>) { add(std::to_string(seq)); };
    }
    auto on_gap() {
        return [this](uint64_t first, uint64_t count) {
            add("gap:" + std::to_string(first) + "-" + std::to_string(first + count - 1));
        };
    }

public:
    feed::Sequencer sequencer;
    std::string events;

    explicit Harness(feed::SequencerConfig config = {kTimeout, 64}) : sequencer(config) {}

    void packet(const Bytes& p, Clock::time_point now) {
        sequencer.on_packet(std::span<const std::byte>{p}, now, on_message(), on_gap());
    }
    void tick(Clock::time_point now) {
        sequencer.on_tick(now, on_message(), on_gap());
    }

    // Returns the events since the last take() and clears them.
    std::string take() { return std::exchange(events, {}); }
    uint64_t expected() const { return sequencer.expected().value_or(0); }
};

// Feeds packets, all at t0 (so no timeout fires), through one Sequencer. Returns the
// events of each arrival, arrivals separated by '|'.
// "1000|||1001 1002" = arrival 1 delivered 1000, arrivals 2 and 3 delivered
// nothing, arrival 4 delivered 1001 then 1002.
std::string replay(std::initializer_list<Bytes> packets) {
    Harness h;
    std::string out;
    bool first_arrival = true;
    for (const auto& p : packets) {
        if (!first_arrival) out += '|';
        first_arrival = false;
        h.packet(p, t0);
        out += h.take();
    }
    return out;
}

int failures = 0;

void check(const char* name, const std::string& got, const std::string& want) {
    const bool ok = got == want;
    std::cout << (ok ? "PASS " : "FAIL ") << name << ": got \"" << got << "\"";
    if (!ok) std::cout << " want \"" << want << "\"";
    std::cout << "\n";
    if (!ok) ++failures;
}

void check(const char* name, uint64_t got, uint64_t want) {
    check(name, std::to_string(got), std::to_string(want));
}

// Every timeout test starts here: 1000-1006 delivered, expected = 1007.
Harness at_1007(feed::SequencerConfig config = {kTimeout, 64}) {
    Harness h(config);
    h.packet(many(1000, 7), t0);
    h.take();
    return h;
}

void timeout_tests() {
    {
        Harness h = at_1007();
        h.packet(one(1010), t0);
        check("[fill before timeout] 1010 held", h.take(), "");
        h.packet(many(1007, 3), t0 + 50us);
        check("[fill before timeout] 1007-1009 arrive: all released in order",
              h.take(), "1007 1008 1009 1010");
        h.tick(t0 + 1ms);
        check("[fill before timeout] later tick: no gap reported", h.take(), "");
        check("[fill before timeout] buffer empty", h.sequencer.held_packets(), 0);
    }
    {
        Harness h = at_1007();
        h.packet(one(1010), t0);
        h.tick(t0 + kTimeout);
        check("[both lines lose 1007-1009] tick at exactly timeout: still waiting", h.take(), "");
        h.tick(t0 + kTimeout + 1us);
        check("[both lines lose 1007-1009] tick past timeout: gap declared, 1010 released",
              h.take(), "gap:1007-1009 1010");
        check("[both lines lose 1007-1009] expected", h.expected(), 1011);

        h.packet(many(1007, 3), t0 + kTimeout + 50us);
        check("[late fill] 1007-1009 arrive after the timeout: dropped as stale", h.take(), "");
        check("[late fill] expected unchanged", h.expected(), 1011);
    }
    {
        Harness h = at_1007();
        h.packet(many(1007, 4), t0);   // expected 1011
        h.take();
        h.packet(heartbeat(1013), t0);
        check("[early heartbeat] held", h.take(), "");
        h.tick(t0 + kTimeout + 1us);
        check("[early heartbeat] times out: gap 1011-1012 declared", h.take(), "gap:1011-1012");
        check("[early heartbeat] expected jumps to 1013", h.expected(), 1013);
    }
    {
        Harness h = at_1007();
        h.packet(one(1010), t0);
        h.packet(one(1011), t0 + kTimeout + 1us);
        check("[timeout on next packet] fires without a tick",
              h.take(), "gap:1007-1009 1010 1011");
    }
    {
        Harness h = at_1007();
        h.packet(one(1010), t0);            // hole 1007-1009, known since t0
        h.packet(one(1013), t0 + 10us);     // hole 1011-1012, known since t0 + 10us
        h.tick(t0 + kTimeout + 1us);
        check("[two holes] first times out; second still has time",
              h.take(), "gap:1007-1009 1010");
        h.tick(t0 + 10us + kTimeout + 1us);
        check("[two holes] second times out on its own clock",
              h.take(), "gap:1011-1012 1013");
    }
    {
        Harness h = at_1007();
        h.packet(one(1010), t0);            // hole 1007-1009
        h.packet(one(1020), t0);            // hole 1011-1019, held at the same time
        h.tick(t0 + kTimeout + 1us);
        check("[two holes, both expired] both gaps declared in one tick, in order",
              h.take(), "gap:1007-1009 1010 gap:1011-1019 1020");
        check("[two holes, both expired] expected", h.expected(), 1021);
        check("[two holes, both expired] buffer empty", h.sequencer.held_packets(), 0);
    }
    {
        Harness h = at_1007({kTimeout, 4});   // cap: at most 4 held packets
        h.packet(one(1010), t0);
        h.packet(one(1011), t0);
        h.packet(one(1012), t0);
        h.packet(one(1013), t0);
        check("[buffer cap] 4 held: still waiting", h.take(), "");
        h.packet(one(1014), t0);
        check("[buffer cap] 5th held: gap declared immediately, no timeout",
              h.take(), "gap:1007-1009 1010 1011 1012 1013 1014");
    }
}

} // namespace

int main() {
    timeout_tests();

    const Bytes first = packet(1000, {kAddOrder, kOrderDelete});   // covers 1000-1001

    // ---- Basic rules ----
    check("first packet: both delivered",
          replay({first}), "1000 1001");

    check("exact duplicate: dropped",
          replay({first, first}), "1000 1001|");

    check("seq 1001, 1 message (already seen): dropped",
          replay({first, packet(1001, {kOrderDelete})}), "1000 1001|");

    check("overlap: old 1001 skipped, new 1002 delivered",
          replay({first, packet(1001, {kOrderDelete, kAddOrder})}), "1000 1001|1002");

    check("in order after first",
          replay({first, one(1002)}), "1000 1001|1002");

    check("end of session: nothing delivered",
          replay({first, end_of_session(1002)}), "1000 1001|");

    // ---- Holding early packets ----
    check("early packet is held, not delivered",
          replay({first, one(1005)}), "1000 1001|");

    check("filling the hole releases the held packet, in order",
          replay({first, one(1005), packet(1002, {kAddOrder, kOrderDelete, kAddOrder})}),
          "1000 1001||1002 1003 1004 1005");

    check("lesson puzzle: A1000 B1000 A1002 B1001 A1003 B1003",
          replay({one(1000), one(1000), one(1002), one(1001), one(1003), one(1003)}),
          "1000|||1001 1002|1003|");

    check("held packets arriving out of order drain in sequence order",
          replay({one(1000), one(1003), one(1002), one(1001)}),
          "1000|||1001 1002 1003");

    check("same early packet from both lines is held once",
          replay({one(1000), one(1002), one(1002), one(1001)}),
          "1000|||1001 1002");

    check("overlapping held packets: later one becomes a duplicate on drain",
          replay({one(1000), packet(1002, {kAddOrder, kOrderDelete}), one(1003), one(1001)}),
          "1000|||1001 1002 1003");

    check("drain stops at the next hole",
          replay({one(1000), one(1002), one(1004), one(1001)}),
          "1000|||1001 1002");

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
