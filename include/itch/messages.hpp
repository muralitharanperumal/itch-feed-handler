#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "common/byte_reader.hpp"

namespace itch {

struct AddOrder {
    uint16_t locate;
    uint16_t tracking;
    uint64_t timestamp_ns;   // 48-bit value in a 64-bit field
    uint64_t order_ref;
    char     side;           // 'B' or 'S'
    uint32_t shares;
    char     stock[8];       // space-padded, NOT null-terminated
    uint32_t price;          // 4 implied decimals
};

inline std::optional<AddOrder> parse_add_order(std::span<const std::byte> data) {
    if (data.size() < 36) return std::nullopt;

    if (std::to_integer<char>(data[0]) != 'A') return std::nullopt;
    AddOrder order;

    order.locate = read_be<uint16_t>(data.subspan<1, 2>());
    order.tracking = read_be<uint16_t>(data.subspan<3, 2>());
    order.timestamp_ns = read_be<uint64_t>(data.subspan<5, 6>());
    order.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    order.side = static_cast<char>(data[19]);
    order.shares = read_be<uint32_t>(data.subspan<20, 4>());
    std::memcpy(order.stock, data.subspan<24, 8>().data(), sizeof(order.stock));
    order.price = read_be<uint32_t>(data.subspan<32, 4>());
    return order;
}

struct OrderDelete {
    uint16_t locate;
    uint16_t tracking;
    uint64_t timestamp_ns;   // 48-bit value in a 64-bit field
    uint64_t order_ref;
};

inline std::optional<OrderDelete> parse_order_delete(std::span<const std::byte> data) {
    if (data.size() < 19) return std::nullopt;

    if (std::to_integer<char>(data[0]) != 'D') return std::nullopt;
    OrderDelete del;

    del.locate = read_be<uint16_t>(data.subspan<1, 2>());
    del.tracking = read_be<uint16_t>(data.subspan<3, 2>());
    del.timestamp_ns = read_be<uint64_t>(data.subspan<5, 6>());
    del.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    return del;
}

} // namespace itch
