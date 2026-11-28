#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/byte_reader.hpp"

namespace feed {

// Anything callable as on_record(msg), where msg is one ITCH message without its length.
template <typename F>
concept RecordHandler = std::invocable<F&, std::span<const std::byte>>;

// What a walk over a file found.
struct WalkResult {
    uint64_t records = 0;      // complete records handed to on_record
    std::size_t used = 0;      // bytes they took: the offset just after the last one
    bool truncated = false;    // bytes were left over that don't form a whole record
};

// Walks a stream of [2-byte big-endian length][ITCH message] records, as in Nasdaq's
// historical files (the same framing as inside a MoldUDP64 packet, minus the packet
// header), calling on_record(msg) for each complete one.
//
// A file cut at an arbitrary byte (head -c) usually ends mid-record: if the length field
// is incomplete, or says more bytes than remain, the walk stops there without reading
// past the end, and reports truncated. Everything before it was handled normally.
template <RecordHandler OnRecord>
WalkResult walk_records(std::span<const std::byte> bytes, OnRecord&& on_record) {
    WalkResult r;
    while (r.used < bytes.size()) {
        if (bytes.size() - r.used < 2) { r.truncated = true; break; }   // half a length field
        const uint16_t len = read_be<uint16_t>(bytes.subspan(r.used).first<2>());

        if (bytes.size() - r.used - 2 < len) { r.truncated = true; break; }   // body cut off
        on_record(bytes.subspan(r.used + 2, len));

        r.used += 2 + len;
        ++r.records;
    }
    return r;
}

} // namespace feed
