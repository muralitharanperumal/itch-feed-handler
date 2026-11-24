#pragma once

#include <cstdint>

namespace book {

// One price level: the aggregate of every order resting at that price.
// This is what consumers read; individual orders stay hidden behind it.
struct Level {
    uint64_t shares;   // sum of the orders' shares (64-bit: many 32-bit orders add up)
    uint32_t orders;   // how many orders are at this price
};

} // namespace book
