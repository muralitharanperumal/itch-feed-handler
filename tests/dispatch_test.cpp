// Tests for itch::dispatch with CountingHandler and PrintingHandler.

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <sstream>
#include <string>

#include "itch/counting_handler.hpp"
#include "itch/dispatch.hpp"
#include "itch/printing_handler.hpp"
#include "samples.hpp"

namespace {

using namespace test_samples;

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

template <std::size_t N>
std::span<const std::byte> bytes(const uint8_t (&a)[N]) {
    return std::as_bytes(std::span{a});
}

// A type we don't parse (P = trade of a non-displayed order); content irrelevant.
const uint8_t kUnknownP[] = {'P', 0x00, 0x0D, 0x00, 0x00};

// Every sample, in the order a day might send them.
template <itch::ItchHandler H>
void feed_all_samples(H& h) {
    itch::dispatch(bytes(kStockDirectory), h);           // R  before the open
    itch::dispatch(bytes(kSystemEvent), h);              // S  09:30 open
    itch::dispatch(bytes(kAddOrder), h);                 // A
    itch::dispatch(bytes(kOrderExecuted), h);            // E
    itch::dispatch(bytes(kOrderExecutedWithPrice), h);   // C
    itch::dispatch(bytes(kOrderCancel), h);              // X
    itch::dispatch(bytes(kOrderReplace), h);             // U
    itch::dispatch(bytes(kOrderDelete), h);              // D
    itch::dispatch(bytes(kUnknownP), h);                 // unknown type
    itch::dispatch(bytes(kAddOrder).first(10), h);       // malformed: an A cut short
    itch::dispatch(std::span<const std::byte>{}, h);     // malformed: empty
}

void counting_tests() {
    itch::CountingHandler h;
    feed_all_samples(h);

    for (char type : {'S', 'R', 'A', 'D', 'E', 'C', 'X', 'U'}) {
        check(std::string("count('") + type + "') = 1", h.count(type) == 1);
    }
    check("count('P') = 0 (unknown types aren't counted as parsed)", h.count('P') == 0);
    check("unknown = 1", h.unknown() == 1);
    check("malformed = 2 (short A, empty)", h.malformed() == 2);
    check("parsed = 8", h.parsed() == 8);

    // Twice through: counts accumulate.
    feed_all_samples(h);
    check("after a second pass: count('A') = 2, parsed = 16",
          h.count('A') == 2 && h.parsed() == 16);
}

// F goes to on_add (as an AddOrder whose header.type is 'F'), not to on_unknown.
void attributed_add_tests() {
    itch::CountingHandler h;
    itch::dispatch(bytes(kAddOrderMpid), h);
    check("F: count('F') = 1, not unknown", h.count('F') == 1 && h.unknown() == 0);

    itch::dispatch(bytes(kAddOrderMpid).first(39), h);
    check("F cut to 39 bytes: malformed", h.malformed() == 1 && h.count('F') == 1);
}

void printing_tests() {
    std::ostringstream out;
    itch::PrintingHandler h(out);
    feed_all_samples(h);

    const std::string want =
        "R 03:00:00.000000000 locate=13 AAPL round_lot=100 authenticity=P\n"
        "S 09:30:00.000000000 locate=0 event=Q (start of market hours)\n"
        "A 09:30:00.000000000 locate=13 ref=1001 B 100 AAPL @ 189.5000\n"
        "E 09:30:00.000001000 locate=13 ref=1001 executed=40 match=5001\n"
        "C 09:30:00.000002000 locate=13 ref=1001 executed=20 @ 189.5500 match=5002 printable=Y\n"
        "X 09:30:00.000003000 locate=13 ref=1001 cancelled=10\n"
        "U 09:30:00.000004000 locate=13 ref=1001 -> 1002 200 @ 189.6000\n"
        "D 09:30:00.000005000 locate=13 ref=1001\n"
        "? type 'P' (5 bytes): not parsed, skipped\n"
        "! malformed type 'A' (10 bytes)\n"
        "! malformed: empty message\n";

    const bool ok = out.str() == want;
    check("PrintingHandler prints every sample", ok);
    if (!ok) std::cout << "--- got ---\n" << out.str() << "--- want ---\n" << want;

    check("format_price(0) = 0.0000", itch::format_price(0) == "0.0000");
    check("format_price(1) = 0.0001", itch::format_price(1) == "0.0001");
    check("format_price(4294967295) = 429496.7295", itch::format_price(4294967295u) == "429496.7295");
    check("format_time(0) = 00:00:00.000000000", itch::format_time(0) == "00:00:00.000000000");
    check("format_time(16:00:00.000000001)",
          itch::format_time(57'600'000'000'001ULL) == "16:00:00.000000001");
}

} // namespace

int main() {
    counting_tests();
    attributed_add_tests();
    printing_tests();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
