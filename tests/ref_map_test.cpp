// Tests for RefMap: direct cases for each operation, collisions and backward-shift erase
// with a probe run that wraps past the last slot, then a random stress run checked
// against std::unordered_map.

#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "book/ref_map.hpp"

namespace {

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

// --- Each operation on its own ------------------------------------------------------

void basics_test() {
    book::RefMap<int> m(16);
    check("new map is empty", m.empty() && m.size() == 0 && !m.contains(1001));

    check("insert 1001", m.insert(1001, 7));
    check("find 1001 gives its value", m.find(1001) && *m.find(1001) == 7);
    check("size is 1", m.size() == 1 && !m.empty());

    check("duplicate insert is rejected", !m.insert(1001, 99));
    check("duplicate insert keeps the first value", *m.find(1001) == 7 && m.size() == 1);

    *m.find(1001) = 8;   // find returns a pointer into the slot: change in place
    check("value changed through find", *m.find(1001) == 8);

    check("ref 0 can't be inserted", !m.insert(0, 1) && m.size() == 1);
    check("ref 0 is never found", !m.contains(0) && m.find(0) == nullptr);

    check("erase a missing ref is rejected", !m.erase(9999) && m.size() == 1);
    check("erase ref 0 is rejected", !m.erase(0) && m.size() == 1);
    check("erase 1001", m.erase(1001));
    check("1001 is gone", !m.contains(1001) && m.empty());
    check("erase 1001 again is rejected", !m.erase(1001));
    check("1001 can be inserted again", m.insert(1001, 5) && *m.find(1001) == 5);

    const book::RefMap<int>& c = m;   // the const overload, used by const queries
    check("const find", c.find(1001) && *c.find(1001) == 5 && c.find(1002) == nullptr);
}

// --- Collisions and backward-shift erase ------------------------------------------

// RefMap(16) has 32 slots, so home() keeps the top 5 bits of ref * 2^64/phi.
// This repeats that formula on purpose (a white-box test): it lets us pick refs that
// collide, which a test can't otherwise arrange.
std::size_t home32(uint64_t ref) { return static_cast<std::size_t>((ref * 0x9E3779B97F4A7C15ull) >> 59); }

// The first `n` refs from 1 up whose home is `slot`.
std::vector<uint64_t> refs_at(std::size_t slot, std::size_t n) {
    std::vector<uint64_t> refs;
    for (uint64_t r = 1; refs.size() < n; ++r)
        if (home32(r) == slot) refs.push_back(r);
    return refs;
}

bool all_found(const book::RefMap<uint64_t>& m, const std::vector<uint64_t>& refs) {
    for (uint64_t r : refs)
        if (!m.find(r) || *m.find(r) != r * 10) return false;
    return true;
}

// Three refs with home 31, the LAST slot: they fill 31, 0, 1, so the run wraps around.
// Erasing from the front of the run must pull the others back, not cut the run.
void wrap_and_shift_test() {
    const std::vector<uint64_t> r = refs_at(31, 3);
    book::RefMap<uint64_t> m(16);
    for (uint64_t ref : r) m.insert(ref, ref * 10);
    check("3 refs with the same home (last slot): all found", all_found(m, r));

    m.erase(r[0]);   // the one in slot 31: r[1] and r[2] must shift back across the wrap
    check("erase the run's first: the other two still found", all_found(m, {r[1], r[2]}) && !m.contains(r[0]));

    m.erase(r[2]);   // now the run's last
    check("erase the run's last: the middle one still found", all_found(m, {r[1]}) && m.size() == 1);

    m.insert(r[0], r[0] * 10);   // rejoin the run
    m.insert(r[2], r[2] * 10);
    check("re-insert after erases: all found", all_found(m, r) && m.size() == 3);
}

// A run with two homes mixed: a ref whose home is AFTER the hole must not move back
// before its home, or find (which starts at home) would miss it.
void shift_respects_home_test() {
    const std::vector<uint64_t> at5 = refs_at(5, 2);   // fill 5, 6
    const std::vector<uint64_t> at6 = refs_at(6, 1);   // home 6, but 6 is taken: goes to 7
    book::RefMap<uint64_t> m(16);
    m.insert(at5[0], at5[0] * 10);   // slot 5
    m.insert(at6[0], at6[0] * 10);   // slot 6 (its home)
    m.insert(at5[1], at5[1] * 10);   // home 5: 5, 6 taken -> slot 7

    // Erase at5[0] (slot 5). at6[0] (home 6) must stay; at5[1] (home 5) moves to 5.
    m.erase(at5[0]);
    check("mixed homes: survivors still found after erase", all_found(m, {at6[0], at5[1]}) && m.size() == 2);
}

// --- Growth -----------------------------------------------------------------------

void grow_test() {
    book::RefMap<uint64_t> m(4);   // 16 slots: 10,000 inserts mean 10 doublings
    bool inserted = true;
    for (uint64_t r = 1; r <= 10'000; ++r) inserted = inserted && m.insert(r, r * 10);
    check("10,000 inserts through 10 grows", inserted && m.size() == 10'000);

    bool found = true;
    for (uint64_t r = 1; r <= 10'000; ++r) found = found && m.find(r) && *m.find(r) == r * 10;
    check("every ref found after growing", found && !m.contains(10'001));
}

// --- Random stress against std::unordered_map --------------------------------------

// Few keys (0..3000, including 0) and a small start: heavy collisions, long runs, wraps,
// grows. After every op the results and size must match; periodically every key is compared.
void stress_test() {
    book::RefMap<uint64_t> m(4);
    std::unordered_map<uint64_t, uint64_t> expected;
    std::mt19937_64 rng(42);
    std::uniform_int_distribution<uint64_t> key(0, 3000);

    bool ok = true;
    for (int step = 0; step < 2'000'000 && ok; ++step) {
        const uint64_t k = key(rng);
        if (rng() % 2) {
            const bool want = k != 0 && expected.try_emplace(k, k * 3).second;
            ok = m.insert(k, k * 3) == want;
        } else {
            const bool want = expected.erase(k) == 1;
            ok = m.erase(k) == want;
        }
        ok = ok && m.size() == expected.size();

        if (step % 1000 == 0) {
            for (uint64_t q = 0; q <= 3000 && ok; ++q) {
                const uint64_t* got = m.find(q);
                const auto it = expected.find(q);
                ok = (it == expected.end()) ? got == nullptr : (got && *got == it->second);
            }
        }
    }
    check("2M random inserts/erases match std::unordered_map", ok);
}

} // namespace

int main() {
    basics_test();
    wrap_and_shift_test();
    shift_respects_home_test();
    grow_test();
    stress_test();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
