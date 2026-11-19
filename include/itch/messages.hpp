#include <iostream>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <cstring>
#include <cstdio>
#include <optional>
#include <span>
#include <iomanip>
#include <cassert>
#include <concepts>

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

template<std::unsigned_integral T, std::size_t N>
    requires (N <= sizeof(T))
constexpr T read_be(std::span<const std::byte, N> data) {
    T value = 0;
    for(auto byte : data) {
        value = (value << 8) | std::to_integer<T>(byte);
    }
 
    return value;
}

std::optional<AddOrder> parse_add_order(std::span<const std::byte> data) {
    if (data.size() < 36) return std::nullopt;

    if (std::to_integer<char>(data[0]) != 'A') return std::nullopt;
    AddOrder order;

    
    order.locate = read_be<uint16_t>(data.subspan<1, 2>());
    order.tracking = read_be<uint16_t>(data.subspan<3, 2>());
    order.timestamp_ns = read_be<uint64_t>(data.subspan<5, 6>());
    order.order_ref = read_be<uint64_t>(data.subspan<11, 8>());
    order.side = static_cast<char>(data[19]);
    order.shares = read_be<uint32_t>(data.subspan<20, 4>());
    std::array<char, 8> stock_array;
    std::memcpy(stock_array.data(), data.subspan<24, 8>().data(), sizeof(stock_array));
    std::memcpy(order.stock, stock_array.data(), 8);
    order.price = read_be<uint32_t>(data.subspan<32, 4>());
    return order;
}