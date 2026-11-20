#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "common/byte_reader.hpp"

namespace mold {

inline constexpr std::size_t kHeaderSize = 20;   // session(10) + sequence(8) + count(2)

struct MoldHeader {
    std::array<char, 10> session;
    uint64_t sequence;
    uint16_t count;
};

inline std::optional<MoldHeader> parse_mold_header(std::span<const std::byte> pkt) {
    if (pkt.size() < kHeaderSize) return std::nullopt;

    MoldHeader moldHeader;

    std::memcpy(moldHeader.session.data(), pkt.subspan<0, 10>().data(), sizeof(moldHeader.session));
    moldHeader.sequence = read_be<uint64_t>(pkt.subspan<10, 8>());
    moldHeader.count = read_be<uint16_t>(pkt.subspan<18, 2>());

    return moldHeader;
}

} // namespace mold
