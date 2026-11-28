#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "book/level.hpp"

namespace book {

// A level type that does nothing: a benchmark baseline. A builder on NullLevels still
// parses, finds, inserts and erases every order (the order map), but keeps no price
// levels, so (time with real levels) - (time with these) = the cost of the levels.
template <typename Better>
class NullLevels {
public:
    void reserve(std::size_t) {}
    std::size_t size() const { return 0; }
    bool empty() const { return true; }
    void add(uint32_t, uint32_t) {}
    void remove(uint32_t, uint32_t, bool) {}
    std::optional<std::pair<uint32_t, Level>> best() const { return std::nullopt; }
    std::optional<Level> find(uint32_t) const { return std::nullopt; }
};

} // namespace book
