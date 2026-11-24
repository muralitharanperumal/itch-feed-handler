#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "book/level.hpp"

namespace book {

// One side of one book (all bids, or all asks) as a sorted vector, best price at the BACK.
//
// Why: almost all activity is within a few levels of the best price. With the best at
// back(), a search from the back finds most prices in a few steps, and an insert or erase
// there shifts only the few elements after it. Contiguous memory, no allocation per level.
//
// Better says which of two prices is better for this side:
//   bids: std::greater<>  (higher is better) -> vector ascending,  back() = highest
//   asks: std::less<>     (lower is better)  -> vector descending, back() = lowest
template <typename Better>
class VectorLevels {
public:
    // Packed: two 4-byte fields first, so shares sits at offset 8 with no padding.
    // 16 bytes = exactly 4 per 64-byte cache line, none straddling two lines.
    struct Entry {
        uint32_t price;
        uint32_t orders;
        uint64_t shares;
    };
    static_assert(sizeof(Entry) == 16);

    void reserve(std::size_t n) { levels_.reserve(n); }
    std::size_t size() const { return levels_.size(); }
    bool empty() const { return levels_.empty(); }

    // One more order joins `price`: update its level, or insert a new one in sorted place.
    void add(uint32_t price, uint32_t shares) {
        const std::size_t i = position(price);
        if (i > 0 && levels_[i - 1].price == price) {
            Entry& e = levels_[i - 1];
            e.shares += shares;
            ++e.orders;
            return;
        }
        // Near the best price, i is close to size(): only the few entries after it move.
        levels_.insert(levels_.begin() + static_cast<std::ptrdiff_t>(i), Entry{price, 1, shares});
    }

    // Shares leave `price`; erase the level once its last order is gone.
    void remove(uint32_t price, uint32_t shares, bool order_gone) {
        const std::size_t i = position(price);
        if (i == 0 || levels_[i - 1].price != price) return;   // can't happen if views agree

        Entry& e = levels_[i - 1];
        e.shares -= shares;
        if (order_gone) --e.orders;
        if (e.orders == 0) levels_.erase(levels_.begin() + static_cast<std::ptrdiff_t>(i - 1));
    }

    // Top of this side: {price, level}, or nothing if the side is empty. O(1).
    std::optional<std::pair<uint32_t, Level>> best() const {
        if (levels_.empty()) return std::nullopt;   // back() on an empty vector is UB
        const Entry& e = levels_.back();
        return std::pair{e.price, Level{e.shares, e.orders}};
    }

    // The level at `price`, or nothing if no order rests there.
    std::optional<Level> find(uint32_t price) const {
        const std::size_t i = position(price);
        if (i == 0 || levels_[i - 1].price != price) return std::nullopt;
        const Entry& e = levels_[i - 1];
        return Level{e.shares, e.orders};
    }

private:
    // Walk back from the best price, past every level strictly better than `price`.
    // Returns the index just after them:
    //   [i, size)    levels better than price (usually only a few)
    //   i - 1        the level AT price, if it exists; otherwise a worse one (or none)
    //   i            where a new level at `price` must be inserted
    std::size_t position(uint32_t price) const {
        std::size_t i = levels_.size();
        while (i > 0 && Better{}(levels_[i - 1].price, price)) --i;
        return i;
    }

    std::vector<Entry> levels_;   // sorted worst -> best
};

} // namespace book
