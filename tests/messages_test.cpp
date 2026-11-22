// Decode tests for ITCH message parsers.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <string>

#include "itch/messages.hpp"

namespace {

int failures = 0;

void check(const char* name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

const uint8_t kOrderDelete[] = {
    0x44, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xDA, 0x03, 0x88, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE9,
};

const uint8_t kAddOrder[] = {
    0x41, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF0, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE9, 0x42, 0x00, 0x00, 0x00, 0x64,
    0x41, 0x41, 0x50, 0x4C, 0x20, 0x20, 0x20, 0x20, 0x00, 0x1C, 0xEA, 0x58,
};

// The life of order 1001 (BUY 100 AAPL @ 189.50) after it is added:

// E: 40 shares of 1001 executed (match 5001)                         → 60 left
const uint8_t kOrderExecuted[] = {
    0x45, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF3, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x03, 0xE9, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13, 0x89 };

// C: 20 shares of 1001 executed @ 189.5500, printable (match 5002)   → 40 left
const uint8_t kOrderExecutedWithPrice[] = {
    0x43, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF7, 0xD0, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x03, 0xE9, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13, 0x8A, 0x59,
    0x00, 0x1C, 0xEC, 0x4C };

// X: 10 shares of 1001 cancelled                                      → 30 left
const uint8_t kOrderCancel[] = {
    0x58, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xFB, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x03, 0xE9, 0x00, 0x00, 0x00, 0x0A };

// U: 1001 replaced by 1002: 200 shares @ 189.6000   → 1001 gone, 1002 is a BUY (side inherited)
const uint8_t kOrderReplace[] = {
    0x55, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xFF, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x03, 0xE9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xEA, 0x00, 0x00, 0x00, 0xC8, 0x00,
    0x1C, 0xEE, 0x40 };

template <std::size_t N>
std::span<const std::byte> bytes(const uint8_t (&a)[N]) {
    return std::as_bytes(std::span{a});
}

// S: Start of Market Hours ('Q') at 09:30:00. Locate 0: not about any one stock.
const uint8_t kSystemEvent[] = {
    0x53, 0x00, 0x00, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF0, 0x00, 0x51 };

// R: AAPL gets locate 13 today (sent at 03:00:00), common stock, round lot 100, production
const uint8_t kStockDirectory[] = {
    0x52, 0x00, 0x0D, 0x00, 0x00, 0x09, 0xD2, 0x92, 0x29, 0xE0, 0x00, 0x41, 0x41, 0x50, 0x4C, 0x20,
    0x20, 0x20, 0x20, 0x51, 0x4E, 0x00, 0x00, 0x00, 0x64, 0x4E, 0x43, 0x5A, 0x20, 0x50, 0x20, 0x4E,
    0x31, 0x4E, 0x00, 0x00, 0x00, 0x00, 0x4E };

// Most samples have locate 13 (AAPL) and tracking 0; type and timestamp differ.
void check_header(const std::string& msg, const itch::MsgHeader& h, char type, uint64_t ts,
                  uint16_t locate = 13) {
    check((msg + " header.type = '" + type + "'").c_str(), h.type == type);
    check((msg + " header.locate = " + std::to_string(locate)).c_str(), h.locate == locate);
    check((msg + " header.tracking = 0").c_str(), h.tracking == 0);
    check((msg + " header.timestamp = " + std::to_string(ts)).c_str(), h.timestamp_ns == ts);
}

} // namespace

int main() {
    // ---- Common 11-byte header ----
    {
        const auto h = itch::parse_header(std::as_bytes(std::span{kAddOrder}));
        check("header type = 'A'", h.type == 'A');
        check("header locate = 13", h.locate == 13);
        check("header tracking = 0", h.tracking == 0);
        check("header timestamp = 34200000000000", h.timestamp_ns == 34200000000000ULL);

        const auto d = itch::parse_header(std::as_bytes(std::span{kOrderDelete}));
        check("header type = 'D'", d.type == 'D');
        check("header timestamp = 34200000005000", d.timestamp_ns == 34200000005000ULL);
    }

    // ---- A: Add Order ----
    {
        const auto add_bytes = std::as_bytes(std::span{kAddOrder});
        auto add = itch::parse_add_order(add_bytes);
        check("Add Order parses", add.has_value());
        if (add) {
            check("Add Order header.type = 'A'", add->header.type == 'A');
            check("Add Order header.locate = 13", add->header.locate == 13);
            check("Add Order order_ref = 1001", add->order_ref == 1001);
            check("Add Order side = 'B'", add->side == 'B');
            check("Add Order shares = 100", add->shares == 100);
            check("Add Order stock = 'AAPL    '", std::memcmp(add->stock, "AAPL    ", 8) == 0);
            check("Add Order price = 1895000", add->price == 1895000);
        }
        check("Add Order rejects 35 bytes",
              !itch::parse_add_order(add_bytes.first(itch::AddOrder::kSize - 1)).has_value());
        check("Add Order rejects an Order Delete",
              !itch::parse_add_order(std::as_bytes(std::span{kOrderDelete})).has_value());
    }

    // ---- D: Order Delete ----
    const auto del_bytes = std::as_bytes(std::span{kOrderDelete});

    auto del = itch::parse_order_delete(del_bytes);
    check("Order Delete parses", del.has_value());
    if (del) {
        check("Order Delete locate = 13", del->header.locate == 13);
        check("Order Delete tracking = 0", del->header.tracking == 0);
        check("Order Delete timestamp = 34200000005000", del->header.timestamp_ns == 34200000005000ULL);
        check("Order Delete order_ref = 1001", del->order_ref == 1001);
    }

    check("Order Delete rejects 18 bytes",
          !itch::parse_order_delete(del_bytes.first(18)).has_value());
    check("Order Delete rejects an Add Order",
          !itch::parse_order_delete(std::as_bytes(std::span{kAddOrder})).has_value());

    // ---- E: Order Executed ----
    {
        auto e = itch::parse_order_executed(bytes(kOrderExecuted));
        check("Order Executed parses", e.has_value());
        if (e) {
            check_header("Order Executed", e->header, 'E', 34200000001000ULL);
            check("Order Executed order_ref = 1001", e->order_ref == 1001);
            check("Order Executed executed_shares = 40", e->executed_shares == 40);
            check("Order Executed match_number = 5001", e->match_number == 5001);
        }
        check("Order Executed rejects 30 bytes",
              !itch::parse_order_executed(bytes(kOrderExecuted).first(itch::OrderExecuted::kSize - 1)));
        check("Order Executed rejects a 'C' (same layout start, wrong type)",
              !itch::parse_order_executed(bytes(kOrderExecutedWithPrice)));
    }

    // ---- C: Order Executed With Price ----
    {
        auto c = itch::parse_order_executed_with_price(bytes(kOrderExecutedWithPrice));
        check("Order Executed With Price parses", c.has_value());
        if (c) {
            check_header("Order Executed With Price", c->header, 'C', 34200000002000ULL);
            check("Order Executed With Price order_ref = 1001", c->order_ref == 1001);
            check("Order Executed With Price executed_shares = 20", c->executed_shares == 20);
            check("Order Executed With Price match_number = 5002", c->match_number == 5002);
            check("Order Executed With Price printable = 'Y'", c->printable == 'Y');
            check("Order Executed With Price execution_price = 1895500 (189.5500)",
                  c->execution_price == 1895500);
        }
        check("Order Executed With Price rejects 35 bytes",
              !itch::parse_order_executed_with_price(
                  bytes(kOrderExecutedWithPrice).first(itch::OrderExecutedWithPrice::kSize - 1)));
        check("Order Executed With Price rejects an Add Order (same size, wrong type)",
              !itch::parse_order_executed_with_price(bytes(kAddOrder)));
    }

    // ---- X: Order Cancel ----
    {
        auto x = itch::parse_order_cancel(bytes(kOrderCancel));
        check("Order Cancel parses", x.has_value());
        if (x) {
            check_header("Order Cancel", x->header, 'X', 34200000003000ULL);
            check("Order Cancel order_ref = 1001", x->order_ref == 1001);
            check("Order Cancel cancelled_shares = 10", x->cancelled_shares == 10);
        }
        check("Order Cancel rejects 22 bytes",
              !itch::parse_order_cancel(bytes(kOrderCancel).first(itch::OrderCancel::kSize - 1)));
        check("Order Cancel rejects an 'E' (long enough, wrong type)",
              !itch::parse_order_cancel(bytes(kOrderExecuted)));
    }

    // ---- U: Order Replace ----
    {
        auto u = itch::parse_order_replace(bytes(kOrderReplace));
        check("Order Replace parses", u.has_value());
        if (u) {
            check_header("Order Replace", u->header, 'U', 34200000004000ULL);
            check("Order Replace original_order_ref = 1001", u->original_order_ref == 1001);
            check("Order Replace new_order_ref = 1002", u->new_order_ref == 1002);
            check("Order Replace shares = 200", u->shares == 200);
            check("Order Replace price = 1896000 (189.6000)", u->price == 1896000);
        }
        check("Order Replace rejects 34 bytes",
              !itch::parse_order_replace(bytes(kOrderReplace).first(itch::OrderReplace::kSize - 1)));
        check("Order Replace rejects a 'C' (long enough, wrong type)",
              !itch::parse_order_replace(bytes(kOrderExecutedWithPrice)));
    }

    // ---- S: System Event ----
    {
        auto s = itch::parse_system_event(bytes(kSystemEvent));
        check("System Event parses", s.has_value());
        if (s) {
            check_header("System Event", s->header, 'S', 34200000000000ULL, /*locate=*/0);
            check("System Event event_code = 'Q' (start of market hours)",
                  s->event_code == itch::SystemEventCode::StartOfMarketHours);
        }
        check("System Event rejects 11 bytes",
              !itch::parse_system_event(bytes(kSystemEvent).first(itch::SystemEvent::kSize - 1)));
        check("System Event rejects an Add Order (long enough, wrong type)",
              !itch::parse_system_event(bytes(kAddOrder)));
    }

    // ---- R: Stock Directory ----
    {
        auto r = itch::parse_stock_directory(bytes(kStockDirectory));
        check("Stock Directory parses", r.has_value());
        if (r) {
            check_header("Stock Directory", r->header, 'R', 10800000000000ULL);   // 03:00:00
            check("Stock Directory stock = 'AAPL    '", std::memcmp(r->stock, "AAPL    ", 8) == 0);
            check("Stock Directory round_lot_size = 100", r->round_lot_size == 100);
            check("Stock Directory authenticity = 'P'", r->authenticity == 'P');
        }
        check("Stock Directory rejects 38 bytes",
              !itch::parse_stock_directory(
                  bytes(kStockDirectory).first(itch::StockDirectory::kSize - 1)));

        // No other sample is 39 bytes long, so use the R sample with its type byte changed.
        uint8_t not_r[sizeof(kStockDirectory)];
        std::memcpy(not_r, kStockDirectory, sizeof(not_r));
        not_r[0] = 'A';
        check("Stock Directory rejects a wrong type byte",
              !itch::parse_stock_directory(bytes(not_r)));
    }

    // Sample sizes match the spec, so a typo in a sample array can't hide a parser bug.
    check("sample sizes: S=12 R=39",
          sizeof(kSystemEvent) == itch::SystemEvent::kSize &&
          sizeof(kStockDirectory) == itch::StockDirectory::kSize);
    check("sample sizes: E=31 C=36 X=23 U=35",
          sizeof(kOrderExecuted) == itch::OrderExecuted::kSize &&
          sizeof(kOrderExecutedWithPrice) == itch::OrderExecutedWithPrice::kSize &&
          sizeof(kOrderCancel) == itch::OrderCancel::kSize &&
          sizeof(kOrderReplace) == itch::OrderReplace::kSize);

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
