#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

#include "book/level.hpp"

namespace book {

// One side of one book as a std::map: the 6a version, with the same interface as
// VectorLevels so BookBuilder can use either.
//
// Better orders the map so begin() is the best price:
//   bids: std::greater<>  -> highest first
//   asks: std::less<>     -> lowest first
template <typename Better>
class MapLevels {
public:
    // A map has no capacity to reserve; accepted so both level types look alike.
    void reserve(std::size_t) {}
    std::size_t size() const { return levels_.size(); }
    bool empty() const { return levels_.empty(); }

    // One more order joins `price`. operator[] creates Level{0, 0} for a new price.
    void add(uint32_t price, uint32_t shares) {
        Level& level = levels_[price];
        level.shares += shares;
        ++level.orders;
    }

    // Shares leave `price`; erase the level once its last order is gone.
    void remove(uint32_t price, uint32_t shares, bool order_gone) {
        auto it = levels_.find(price);
        if (it == levels_.end()) return;   // can't happen if orders_ and levels agree

        Level& level = it->second;
        level.shares -= shares;
        if (order_gone) --level.orders;
        if (level.orders == 0) levels_.erase(it);
    }

    // Top of this side: begin() is the best price, thanks to Better.
    std::optional<std::pair<uint32_t, Level>> best() const {
        if (levels_.empty()) return std::nullopt;
        return *levels_.begin();
    }

    // The level at `price`, or nothing. find, never operator[]: a query must not insert.
    std::optional<Level> find(uint32_t price) const {
        auto it = levels_.find(price);
        if (it == levels_.end()) return std::nullopt;
        return it->second;
    }

private:
    std::map<uint32_t, Level, Better> levels_;
};

} // namespace book
