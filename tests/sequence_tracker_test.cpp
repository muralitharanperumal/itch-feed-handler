// Rule tests for mold::SequenceTracker: (seq, count) pairs only, no real packets.
// The tracker only decides; buffering and draining are tested in replay_test.

#include <cstdint>
#include <iostream>

#include "mold/sequence_tracker.hpp"

namespace {

using mold::SeqAction;

const char* name(SeqAction a) {
    switch (a) {
    case SeqAction::Process: return "Process";
    case SeqAction::Drop:    return "Drop";
    case SeqAction::Hold:    return "Hold";
    }
    return "?";
}

struct Case {
    uint64_t  seq;
    uint16_t  count;
    SeqAction want_action;
    uint16_t  want_skip;
    uint64_t  want_expected;
    const char* note;
};

} // namespace

int main() {
    constexpr uint16_t EOS = mold::SequenceTracker::kEndOfSession;
    constexpr auto P = SeqAction::Process, D = SeqAction::Drop, H = SeqAction::Hold;

    const Case cases[] = {
        //  seq   count  action skip expected
        {1000, 2,   P, 0, 1002, "first packet"},
        {1002, 3,   P, 0, 1005, "in order"},
        {1002, 3,   D, 0, 1005, "duplicate: S + C <= expected"},
        {1004, 3,   P, 1, 1007, "overlap: process from expected"},
        {1010, 1,   H, 0, 1007, "early: hold, expected unchanged"},
        {1007, 3,   P, 0, 1010, "fills the hole"},
        {1010, 1,   P, 0, 1011, "held packet replayed: now in order"},
        {1011, 0,   P, 0, 1011, "heartbeat, in order"},
        {1013, 0,   H, 0, 1011, "early heartbeat: hold"},
        {1000, 2,   D, 0, 1011, "stale packet: already_seen > count, no wrap"},
        {1011, EOS, D, 0, 1011, "end of session: expected unchanged"},
    };

    mold::SequenceTracker tracker;
    int failures = 0;

    for (const auto& c : cases) {
        const auto r = tracker.on_packet(c.seq, c.count);
        const uint64_t expected = tracker.expected().value_or(0);

        std::cout << "pkt seq=" << c.seq << " count=" << c.count
                  << " -> " << name(r.action) << " skip=" << r.skip
                  << " expected=" << expected << "   (" << c.note << ")\n";

        if (r.action != c.want_action || r.skip != c.want_skip || expected != c.want_expected) {
            std::cout << "  FAIL: want " << name(c.want_action) << " skip=" << c.want_skip
                      << " expected=" << c.want_expected << "\n";
            ++failures;
        }
    }

    // ---- skip_to: giving up on a hole ----
    {
        mold::SequenceTracker t;
        (void)t.on_packet(1000, 7);                       // expected 1007
        const auto gap = t.skip_to(1010);                 // give up on 1007-1009
        const bool ok = gap.first == 1007 && gap.count == 3 && t.expected() == 1010u;
        std::cout << "skip_to(1010) from 1007 -> gap " << gap.first << " x" << gap.count
                  << " expected=" << t.expected().value_or(0) << (ok ? "" : "   FAIL") << "\n";
        if (!ok) ++failures;

        const auto none = t.skip_to(1005);                // behind expected: no-op, no wrap
        const bool ok2 = none.count == 0 && t.expected() == 1010u;
        std::cout << "skip_to(1005) from 1010 -> count " << none.count
                  << " expected=" << t.expected().value_or(0) << (ok2 ? "" : "   FAIL") << "\n";
        if (!ok2) ++failures;
    }

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
