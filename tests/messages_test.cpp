// Decode tests for ITCH message parsers.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>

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

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
