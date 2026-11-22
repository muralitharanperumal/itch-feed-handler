#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <span>

#include "itch/messages.hpp"

namespace itch {

// Counts messages per type. Useful in tests (did dispatch route each message
// correctly?) and as a cheap feed statistic.
class CountingHandler {
public:
    void on_system_event(const SystemEvent& m)                { add(m.header.type); }
    void on_stock_directory(const StockDirectory& m)          { add(m.header.type); }
    void on_add(const AddOrder& m)                            { add(m.header.type); }
    void on_delete(const OrderDelete& m)                      { add(m.header.type); }
    void on_execute(const OrderExecuted& m)                   { add(m.header.type); }
    void on_execute_with_price(const OrderExecutedWithPrice& m) { add(m.header.type); }
    void on_cancel(const OrderCancel& m)                      { add(m.header.type); }
    void on_replace(const OrderReplace& m)                    { add(m.header.type); }
    void on_unknown(std::span<const std::byte>)               { ++unknown_; }
    void on_malformed(std::span<const std::byte>)             { ++malformed_; }

    // Parsed messages of this type ('A', 'E', ...).
    uint64_t count(char type) const { return by_type_[static_cast<unsigned char>(type)]; }
    uint64_t unknown() const { return unknown_; }
    uint64_t malformed() const { return malformed_; }
    uint64_t parsed() const { return std::accumulate(by_type_.begin(), by_type_.end(), uint64_t{0}); }

private:
    // Indexed by the type byte: one slot per possible char, no branching.
    void add(char type) { ++by_type_[static_cast<unsigned char>(type)]; }

    std::array<uint64_t, 256> by_type_{};
    uint64_t unknown_ = 0;
    uint64_t malformed_ = 0;
};

} // namespace itch
