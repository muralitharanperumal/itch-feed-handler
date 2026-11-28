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

// ---- S: System Event (12 bytes) ----
// What phase the trading day is in. Not about any one stock: header.locate is 0.

enum class SystemEventCode : char {
    StartOfMessages    = 'O',   // the feed has begun for the day
    StartOfSystemHours = 'S',
    StartOfMarketHours = 'Q',   // 09:30, the open
    EndOfMarketHours   = 'M',   // 16:00, the close
    EndOfSystemHours   = 'E',
    EndOfMessages      = 'C',   // the last message of the day
};

struct SystemEvent {
    static constexpr std::size_t kSize = 12;

    MsgHeader       header;
    SystemEventCode event_code;   // may hold a code not listed above: compare, don't assume
};

inline std::optional<SystemEvent> parse_system_event(std::span<const std::byte> data) {
    if (data.size() < SystemEvent::kSize) return std::nullopt;

    SystemEvent event;
    event.header = parse_header(data);
    if (event.header.type != 'S') return std::nullopt;

    event.event_code = static_cast<SystemEventCode>(std::to_integer<char>(data[11]));
    return event;
}

// ---- R: Stock Directory (39 bytes) ----
// Sent before the open, one per stock: announces today's locate for each symbol
// (the locate is header.locate). Only the fields a book builder needs are parsed;
// the rest (market category, financial status, issue classification, ...) are skipped.

struct StockDirectory {
    static constexpr std::size_t kSize = 39;

    MsgHeader header;           // header.locate: the locate this stock uses today
    char      stock[8];         // space-padded, NOT null-terminated
    uint32_t  round_lot_size;
    char      authenticity;     // 'P' = production, 'T' = test symbol
};

inline std::optional<StockDirectory> parse_stock_directory(std::span<const std::byte> data) {
    if (data.size() < StockDirectory::kSize) return std::nullopt;

    StockDirectory dir;
    dir.header = parse_header(data);
    if (dir.header.type != 'R') return std::nullopt;

    std::memcpy(dir.stock, data.subspan<11, 8>().data(), sizeof(dir.stock));
    dir.round_lot_size = read_be<uint32_t>(data.subspan<21, 4>());
    dir.authenticity = std::to_integer<char>(data[29]);
    return dir;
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

// The 36 bytes A and F share. Precondition: data.size() >= AddOrder::kSize.
inline AddOrder parse_add_fields(std::span<const std::byte> data) {
    AddOrder order;
    order.header = parse_header(data);
    order.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    order.side = static_cast<char>(data[19]);
    order.shares = read_be<uint32_t>(data.subspan<20, 4>());
    std::memcpy(order.stock, data.subspan<24, 8>().data(), sizeof(order.stock));
    order.price = read_be<uint32_t>(data.subspan<32, 4>());
    return order;
}

inline std::optional<AddOrder> parse_add_order(std::span<const std::byte> data) {
    if (data.size() < AddOrder::kSize) return std::nullopt;
    if (static_cast<char>(data[0]) != 'A') return std::nullopt;
    return parse_add_fields(data);
}

// ---- F: Add Order with MPID Attribution (40 bytes) ----
//
// An A plus a 4-byte MPID (the market maker who posted it) at offset 36. For the book
// it's an ordinary add, so it parses into an AddOrder with header.type == 'F'. The MPID
// is dropped: nothing reads it yet.
inline constexpr std::size_t kAddOrderMpidSize = 40;

inline std::optional<AddOrder> parse_add_order_mpid(std::span<const std::byte> data) {
    if (data.size() < kAddOrderMpidSize) return std::nullopt;
    if (static_cast<char>(data[0]) != 'F') return std::nullopt;
    return parse_add_fields(data);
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

// ---- E: Order Executed (31 bytes) ----
// Some shares traded at the order's own price. No price or side here: look up order_ref.

struct OrderExecuted {
    static constexpr std::size_t kSize = 31;

    MsgHeader header;
    uint64_t  order_ref;
    uint32_t  executed_shares;
    uint64_t  match_number;   // unique trade id
};

inline std::optional<OrderExecuted> parse_order_executed(std::span<const std::byte> data) {
    if (data.size() < OrderExecuted::kSize) return std::nullopt;

    OrderExecuted exec;
    exec.header = parse_header(data);
    if (exec.header.type != 'E') return std::nullopt;

    exec.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    exec.executed_shares = read_be<uint32_t>(data.subspan<19, 4>());
    exec.match_number = read_be<uint64_t>(data.subspan<23, 8>());
    return exec;
}

// ---- C: Order Executed With Price (36 bytes) ----
// Traded at a different price than the order's (e.g. in an auction). Same as E, plus:

struct OrderExecutedWithPrice {
    static constexpr std::size_t kSize = 36;

    MsgHeader header;
    uint64_t  order_ref;
    uint32_t  executed_shares;
    uint64_t  match_number;      // unique trade id
    char      printable;         // 'Y' = counts in volume statistics, 'N' = doesn't
    uint32_t  execution_price;   // 4 implied decimals
};

inline std::optional<OrderExecutedWithPrice>
parse_order_executed_with_price(std::span<const std::byte> data) {
    if (data.size() < OrderExecutedWithPrice::kSize) return std::nullopt;

    OrderExecutedWithPrice exec;
    exec.header = parse_header(data);
    if (exec.header.type != 'C') return std::nullopt;

    exec.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    exec.executed_shares = read_be<uint32_t>(data.subspan<19, 4>());
    exec.match_number = read_be<uint64_t>(data.subspan<23, 8>());
    exec.printable = static_cast<char>(data[31]);
    exec.execution_price = read_be<uint32_t>(data.subspan<32, 4>());
    return exec;
}

// ---- X: Order Cancel (23 bytes) ----
// Some shares cancelled; the order stays on the book with the rest.

struct OrderCancel {
    static constexpr std::size_t kSize = 23;

    MsgHeader header;
    uint64_t  order_ref;
    uint32_t  cancelled_shares;
};

inline std::optional<OrderCancel> parse_order_cancel(std::span<const std::byte> data) {
    if (data.size() < OrderCancel::kSize) return std::nullopt;

    OrderCancel cancel;
    cancel.header = parse_header(data);
    if (cancel.header.type != 'X') return std::nullopt;

    cancel.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    cancel.cancelled_shares = read_be<uint32_t>(data.subspan<19, 4>());
    return cancel;
}

// ---- U: Order Replace (35 bytes) ----
// Not an edit: the original order is removed and a new one added (new id, size, price).
// The side is inherited from the original; the new order goes to the back of its level.

struct OrderReplace {
    static constexpr std::size_t kSize = 35;

    MsgHeader header;
    uint64_t  original_order_ref;
    uint64_t  new_order_ref;
    uint32_t  shares;            // new total, not a delta
    uint32_t  price;             // new price, 4 implied decimals
};

inline std::optional<OrderReplace> parse_order_replace(std::span<const std::byte> data) {
    if (data.size() < OrderReplace::kSize) return std::nullopt;

    OrderReplace replace;
    replace.header = parse_header(data);
    if (replace.header.type != 'U') return std::nullopt;

    replace.original_order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    replace.new_order_ref = read_be<uint64_t>(data.subspan<19, 8>());
    replace.shares = read_be<uint32_t>(data.subspan<27, 4>());
    replace.price = read_be<uint32_t>(data.subspan<31, 4>());
    return replace;
}

} // namespace itch
