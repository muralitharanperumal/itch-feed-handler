#include <cstdint>
#include <iostream>

#include "mold/sequence_tracker.hpp"

struct Case {
    uint64_t seq;
    uint16_t count;
    uint16_t want_skip;
    uint64_t want_expected;
    const char* note;
};

int main() {
    const Case cases[] = {
        {1000, 2, 0, 1002, "first packet"},
        {1002, 3, 0, 1005, "in order"},
        {1002, 3, 3, 1005, "full duplicate"},
        {1004, 3, 1, 1007, "partial overlap"},
        {1010, 1, 0, 1011, "gap 1007-1009"},
        {1011, 0, 0, 1011, "heartbeat, in order"},
        {1013, 0, 0, 1013, "heartbeat reveals gap 1011-1012"},
    };

    mold::SequenceTracker tracker;
    int failures = 0;

    for (const auto& c : cases) {
        const uint16_t skip = tracker.on_packet(c.seq, c.count);
        const uint64_t expected = tracker.expected().value_or(0);

        std::cout << "pkt seq=" << c.seq << " count=" << c.count
                  << " -> skip=" << skip << " expected=" << expected
                  << "   (" << c.note << ")\n";

        if (skip != c.want_skip || expected != c.want_expected) {
            std::cout << "  FAIL: want skip=" << c.want_skip
                      << " expected=" << c.want_expected << "\n";
            ++failures;
        }
    }

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
