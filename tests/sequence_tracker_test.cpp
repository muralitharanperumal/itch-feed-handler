#include <cstdint>
#include <iostream>

#include "mold/sequence_tracker.hpp"

struct Case {
    uint64_t seq;
    uint16_t count;
    uint16_t want_skip;
    uint64_t want_gap_first;
    uint64_t want_gap_count;
    uint64_t want_expected;
    const char* note;
};

int main() {
    constexpr uint16_t EOS = mold::SequenceTracker::kEndOfSession;

    const Case cases[] = {
        //  seq   count  skip  gap_first gap_count expected
        {1000, 2,   0, 0,    0, 1002, "first packet"},
        {1002, 3,   0, 0,    0, 1005, "in order"},
        {1002, 3,   3, 0,    0, 1005, "full duplicate"},
        {1004, 3,   1, 0,    0, 1007, "partial overlap"},
        {1010, 1,   0, 1007, 3, 1011, "gap 1007-1009"},
        {1011, 0,   0, 0,    0, 1011, "heartbeat, in order"},
        {1013, 0,   0, 1011, 2, 1013, "heartbeat reveals gap 1011-1012"},
        {1000, 2,   2, 0,    0, 1013, "stale packet: count - already_seen would wrap"},
        {1013, EOS, 0, 0,    0, 1013, "end of session: expected unchanged"},
    };

    mold::SequenceTracker tracker;
    int failures = 0;

    for (const auto& c : cases) {
        const auto r = tracker.on_packet(c.seq, c.count);
        const uint64_t expected = tracker.expected().value_or(0);

        std::cout << "pkt seq=" << c.seq << " count=" << c.count
                  << " -> skip=" << r.skip << " expected=" << expected
                  << "   (" << c.note << ")\n";
        if (r.gap_count != 0) {
            std::cout << "  GAP " << r.gap_first << "-" << (r.gap_first + r.gap_count - 1)
                      << " (" << r.gap_count << " lost)\n";
        }

        if (r.skip != c.want_skip || r.gap_first != c.want_gap_first ||
            r.gap_count != c.want_gap_count || expected != c.want_expected) {
            std::cout << "  FAIL: want skip=" << c.want_skip
                      << " gap_first=" << c.want_gap_first
                      << " gap_count=" << c.want_gap_count
                      << " expected=" << c.want_expected << "\n";
            ++failures;
        }
    }

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
