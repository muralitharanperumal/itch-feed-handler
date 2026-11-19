#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

template<std::unsigned_integral T, std::size_t N>
    requires (N <= sizeof(T))
constexpr T read_be(std::span<const std::byte, N> data) {
    T value = 0;
    for (auto byte : data) {
        value = static_cast<T>((value << 8) | std::to_integer<T>(byte));
    }

    return value;
}
