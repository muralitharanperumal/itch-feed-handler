#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

// The mirror of read_be: writes the low N bytes of `value` into `out`, most significant
// byte first (big-endian, "network byte order", as ITCH, MoldUDP64, IP and UDP all use).
// N can be less than sizeof(T): a 6-byte ITCH timestamp is the low 6 bytes of a uint64_t.
template <std::unsigned_integral T, std::size_t N>
    requires (N <= sizeof(T))
constexpr void write_be(std::span<std::byte, N> out, T value) {
    for (std::size_t i = N; i-- > 0;) {   // last byte first: it takes the lowest 8 bits
        out[i] = static_cast<std::byte>(value & 0xFF);
        value = static_cast<T>(value >> 8);
    }
}
