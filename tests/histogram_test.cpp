// Tests for LatencyHistogram: empty, a known spread of values, bucket edges, overflow.
// Each expected value is worked out by hand in the comment beside it.

#include <cstdint>
#include <iostream>
#include <string>

#include "common/histogram.hpp"

namespace {

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

// Shows the actual value when a check on a number fails.
void check_eq(const std::string& name, uint64_t got, uint64_t want) {
    check(name + " = " + std::to_string(want) + (got == want ? "" : " (got " + std::to_string(got) + ")"), got == want);
}

void empty_test() {
    const LatencyHistogram h;
    check_eq("empty: count", h.count(), 0);
    check_eq("empty: max", h.max(), 0);
    check_eq("empty: overflow", h.overflow(), 0);
    check_eq("empty: p50", h.percentile(50), 0);   // nothing recorded: 0
}

// Values 1..1000, one each. With 10 ns buckets:
//   bucket 0 holds 1..9 (9 values), bucket k holds 10k..10k+9 (10 values), bucket 100 holds 1000.
//   After bucket k the running total is 9 + 10k.
void spread_test() {
    LatencyHistogram h;
    for (uint64_t v = 1; v <= 1000; ++v) h.record(v);

    check_eq("1..1000: count", h.count(), 1000);
    check_eq("1..1000: max", h.max(), 1000);
    check_eq("1..1000: overflow", h.overflow(), 0);
    // target = ceil(0.50 x 1000) = 500; 9 + 10k >= 500 first at k = 50 (total 509) -> edge (50+1) x 10
    check_eq("1..1000: p50", h.percentile(50), 510);
    // target = 990; 9 + 10k >= 990 first at k = 99 (total 999) -> edge 1000
    check_eq("1..1000: p99", h.percentile(99), 1000);
    // target = 1000; k = 99 gives 999, k = 100 gives 1000 -> edge 1010
    check_eq("1..1000: p100", h.percentile(100), 1010);
    // target = max(1, 0) = 1; bucket 0 already has 9 -> edge 10
    check_eq("1..1000: p0", h.percentile(0), 10);
}

// Bucket boundaries in both tiers: fine buckets are 10 ns wide up to 100 us, coarse buckets
// 1 us wide from 100 us to 100 ms, and 100 ms is the first value that overflows.
void edges_test() {
    LatencyHistogram h;
    h.record(9);
    check_eq("one value 9: p100 (fine bucket 0, edge 10)", h.percentile(100), 10);
    h.record(10);
    check_eq("9 and 10: p100 (10 is in fine bucket 1, edge 20)", h.percentile(100), 20);

    LatencyHistogram fine_end;
    fine_end.record(99'999);   // the last fine bucket: 99,990 .. 99,999
    check_eq("99,999 ns: p100 = 100,000 (end of the fine tier)", fine_end.percentile(100), 100'000);

    LatencyHistogram coarse_start;
    coarse_start.record(100'000);   // the first coarse bucket: 100,000 .. 100,999
    check_eq("100,000 ns: in the coarse tier, not overflow", coarse_start.overflow(), 0);
    check_eq("100,000 ns: p100 = 101,000 (first coarse bucket's edge)", coarse_start.percentile(100), 101'000);

    LatencyHistogram coarse_end;
    coarse_end.record(LatencyHistogram::kRangeNs - 1);   // 99,999,999: the last coarse bucket
    check_eq("100 ms - 1: no overflow", coarse_end.overflow(), 0);
    check_eq("100 ms - 1: p100 = 100 ms (end of the range)", coarse_end.percentile(100), LatencyHistogram::kRangeNs);
    coarse_end.record(LatencyHistogram::kRangeNs);       // 100,000,000: just outside
    check_eq("100 ms: overflows", coarse_end.overflow(), 1);
}

// The tail: a 250 us value lands in a coarse bucket (no longer overflow); only 100 ms and
// above overflow, and a percentile that falls there reports the exact max.
void tail_test() {
    LatencyHistogram h;
    for (uint64_t v = 1; v <= 1000; ++v) h.record(v);
    h.record(250'000);   // 250 us: coarse bucket (250,000 - 100,000) / 1,000 = 150 -> edge 100,000 + 151,000

    check_eq("+250 us: count", h.count(), 1001);
    check_eq("+250 us: no overflow", h.overflow(), 0);
    check_eq("+250 us: max", h.max(), 250'000);
    // target = 1001: the fine tier holds 1000, the 1001st is in coarse bucket 150
    check_eq("+250 us: p100 = 251,000 (its coarse bucket's edge)", h.percentile(100), 251'000);
    // target = ceil(500.5) = 501; first reached at fine bucket 50 (total 509) -> 510, unchanged
    check_eq("+250 us: p50 unchanged", h.percentile(50), 510);

    h.record(150'000'000);   // 150 ms: beyond the range
    check_eq("+150 ms: overflow", h.overflow(), 1);
    check_eq("+150 ms: max", h.max(), 150'000'000);
    // target = 1002: the buckets hold 1001 -> the answer is in the overflow -> the exact max
    check_eq("+150 ms: p100 = max", h.percentile(100), 150'000'000);
}

} // namespace

int main() {
    empty_test();
    spread_test();
    edges_test();
    tail_test();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
