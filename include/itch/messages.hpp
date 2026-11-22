#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "common/byte_reader.hpp"

namespace itch {

// ---- Common header: the first 11 bytes of every ITCH message ----
//
//   Type(1) | Locate(2) | Tracking(2) | Timestamp(6)

struct MsgHeader {
    static constexpr std::size_t kSize = 11;

    char     type;
    uint16_t locate;         // stock locate code: which instrument (from Stock Directory)
    uint16_t tracking;       // Nasdaq internal tracking number
    uint64_t timestamp_ns;   // nanoseconds since midnight: 48-bit value in a 64-bit field
};

// Precondition: data.size() >= MsgHeader::kSize. Each message parser checks its own
// (larger) length first, so the header is never read past the end.
inline MsgHeader parse_header(std::span<const std::byte> data) {
    assert(data.size() >= MsgHeader::kSize);

    MsgHeader h;
    h.type = std::to_integer<char>(data[0]);
    h.locate = read_be<uint16_t>(data.subspan<1, 2>());
    h.tracking = read_be<uint16_t>(data.subspan<3, 2>());
    h.timestamp_ns = read_be<uint64_t>(data.subspan<5, 6>());
    return h;
}

// ---- A: Add Order (36 bytes) ----

struct AddOrder {
    static constexpr std::size_t kSize = 36;

    MsgHeader header;
    uint64_t  order_ref;
    char      side;          // 'B' or 'S'
    uint32_t  shares;
    char      stock[8];      // space-padded, NOT null-terminated
    uint32_t  price;         // 4 implied decimals
};

inline std::optional<AddOrder> parse_add_order(std::span<const std::byte> data) {
    if (data.size() < AddOrder::kSize) return std::nullopt;

    AddOrder order;
    order.header = parse_header(data);
    if (order.header.type != 'A') return std::nullopt;

    order.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    order.side = static_cast<char>(data[19]);
    order.shares = read_be<uint32_t>(data.subspan<20, 4>());
    std::memcpy(order.stock, data.subspan<24, 8>().data(), sizeof(order.stock));
    order.price = read_be<uint32_t>(data.subspan<32, 4>());
    return order;
}

// ---- D: Order Delete (19 bytes) ----

struct OrderDelete {
    static constexpr std::size_t kSize = 19;

    MsgHeader header;
    uint64_t  order_ref;
};

inline std::optional<OrderDelete> parse_order_delete(std::span<const std::byte> data) {
    if (data.size() < OrderDelete::kSize) return std::nullopt;

    OrderDelete del;
    del.header = parse_header(data);
    if (del.header.type != 'D') return std::nullopt;

    del.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    return del;
}

} // namespace itch
