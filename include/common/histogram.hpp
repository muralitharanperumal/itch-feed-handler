#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// Records durations in nanoseconds and reports percentiles, with fixed memory however many
// values are recorded. Two tiers of buckets: fine where most values are, coarse for the tail.
//
//   fine:     10 ns buckets   0 .. 100 us      (10,000 buckets)
//   coarse:   1 us buckets    100 us .. 100 ms (99,900 buckets)
//   overflow: 100 ms and above (counted; the exact max is also kept)
//
// A percentile is reported as the upper edge of the bucket it falls in: accurate to 10 ns
// below 100 us, to 1 us above.
class LatencyHistogram {
public:
    static constexpr uint64_t kFineWidthNs = 10;                                    // fine bucket width
    static constexpr uint64_t kFineRangeNs = 100'000;                               // fine tier ends at 100 us
    static constexpr uint64_t kFineBuckets = kFineRangeNs / kFineWidthNs;           // 10,000
    static constexpr uint64_t kCoarseWidthNs = 1'000;                               // coarse bucket width: 1 us
    static constexpr uint64_t kRangeNs = 100'000'000;                               // coarse tier ends at 100 ms
    static constexpr uint64_t kCoarseBuckets = (kRangeNs - kFineRangeNs) / kCoarseWidthNs;   // 99,900

    void record(uint64_t ns) {
        if (ns < kFineRangeNs) {
            ++fine_[ns / kFineWidthNs];
        } else if (ns < kRangeNs) {
            ++coarse_[(ns - kFineRangeNs) / kCoarseWidthNs];   // offset from where the coarse tier starts
        } else {
            ++overflow_;
        }
        ++count_;
        max_ = std::max(max_, ns);
    }

    // The value at or below which p percent of the recorded values fall (p in 0..100).
    uint64_t percentile(double p) const {
        if (count_ == 0) return 0;
        const auto target = std::max<uint64_t>(1,
            static_cast<uint64_t>(std::ceil(p / 100.0 * static_cast<double>(count_))));   // how many values must be <= the answer
        uint64_t seen = 0;
        for (std::size_t i = 0; i < fine_.size(); ++i) {       // fine tier first: the smallest values
            seen += fine_[i];
            if (seen >= target) return (i + 1) * kFineWidthNs;
        }
        for (std::size_t j = 0; j < coarse_.size(); ++j) {     // then the coarse tier
            seen += coarse_[j];
            if (seen >= target) return kFineRangeNs + (j + 1) * kCoarseWidthNs;
        }
        return max_;                                           // the target is in the overflow (>= 100 ms)
    }

    uint64_t count() const { return count_; }
    uint64_t overflow() const { return overflow_; }
    uint64_t max() const { return max_; }

private:
    std::vector<uint64_t> fine_ = std::vector<uint64_t>(kFineBuckets, 0);      // one counter per 10 ns bucket
    std::vector<uint64_t> coarse_ = std::vector<uint64_t>(kCoarseBuckets, 0);  // one counter per 1 us bucket
    uint64_t count_ = 0;      // all values recorded
    uint64_t max_ = 0;        // the largest value recorded
    uint64_t overflow_ = 0;   // values at or above kRangeNs (100 ms)
};
