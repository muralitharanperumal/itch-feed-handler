// Decode tests for ITCH message parsers.

#include <cstddef>
#include <cstdint>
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
    const auto del_bytes = std::as_bytes(std::span{kOrderDelete});

    auto del = itch::parse_order_delete(del_bytes);
    check("Order Delete parses", del.has_value());
    if (del) {
        check("Order Delete locate = 13", del->locate == 13);
        check("Order Delete tracking = 0", del->tracking == 0);
        check("Order Delete timestamp = 34200000005000", del->timestamp_ns == 34200000005000ULL);
        check("Order Delete order_ref = 1001", del->order_ref == 1001);
    }

    check("Order Delete rejects 18 bytes",
          !itch::parse_order_delete(del_bytes.first(18)).has_value());
    check("Order Delete rejects an Add Order",
          !itch::parse_order_delete(std::as_bytes(std::span{kAddOrder})).has_value());

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
