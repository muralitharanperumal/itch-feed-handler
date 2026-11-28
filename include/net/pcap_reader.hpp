#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

#include "common/byte_reader.hpp"

namespace net {

// One UDP datagram found in a capture.
struct UdpDatagram {
    uint64_t time_ns;                     // capture time, nanoseconds since 1970 UTC
    uint32_t dst_ip;                      // e.g. ipv4(233, 54, 12, 111)
    uint16_t dst_port;
    std::span<const std::byte> payload;   // a view into the capture: valid while it is
};

template <typename F>
concept DatagramHandler = std::invocable<F&, const UdpDatagram&>;

struct PcapWalkResult {
    uint64_t datagrams = 0;   // IPv4/UDP frames handed to on_datagram
    uint64_t skipped = 0;     // frames that aren't IPv4/UDP, or are malformed
    bool truncated = false;   // the capture ends partway through a record
};

namespace detail {

// pcap's own headers are in the byte order of the machine that wrote them. We read
// little-endian files only (every x86 and ARM writer, and our PcapWriter).
inline uint32_t le32(std::span<const std::byte> b, std::size_t at) {
    return std::to_integer<uint32_t>(b[at]) | std::to_integer<uint32_t>(b[at + 1]) << 8
         | std::to_integer<uint32_t>(b[at + 2]) << 16 | std::to_integer<uint32_t>(b[at + 3]) << 24;
}

// The UDP payload of one Ethernet frame, or false if it isn't a well-formed IPv4/UDP frame.
inline bool udp_in_frame(std::span<const std::byte> frame, UdpDatagram& out) {
    constexpr std::size_t kEth = 14;
    if (frame.size() < kEth + 20 + 8) return false;
    if (read_be<uint16_t>(frame.subspan<12, 2>()) != 0x0800) return false;   // not IPv4 (or VLAN-tagged)

    const auto ip = frame.subspan(kEth);
    const auto version = std::to_integer<unsigned>(ip[0]) >> 4;
    const std::size_t ihl = (std::to_integer<std::size_t>(ip[0]) & 0x0F) * 4;   // header length, with options
    if (version != 4 || ihl < 20 || ip.size() < ihl + 8) return false;
    if (std::to_integer<unsigned>(ip[9]) != 17) return false;                   // not UDP
    if ((read_be<uint16_t>(ip.subspan<6, 2>()) & 0x3FFF) != 0) return false;    // a fragment: no whole datagram here

    const auto udp = ip.subspan(ihl);
    const std::size_t udp_len = read_be<uint16_t>(udp.subspan<4, 2>());
    if (udp_len < 8 || udp_len > udp.size()) return false;                      // claims more than was captured

    out.dst_ip = read_be<uint32_t>(ip.subspan<16, 4>());
    out.dst_port = read_be<uint16_t>(udp.subspan<2, 2>());
    out.payload = udp.subspan(8, udp_len - 8);
    return true;
}

} // namespace detail

// Walks a whole pcap file (as bytes, e.g. a MappedFile) and calls on_datagram for each
// IPv4/UDP frame, with Ethernet, IP and UDP headers stripped. Throws std::runtime_error
// if the file isn't a little-endian Ethernet pcap.
template <DatagramHandler OnDatagram>
PcapWalkResult walk_pcap(std::span<const std::byte> file, OnDatagram&& on_datagram) {
    if (file.size() < 24) throw std::runtime_error("pcap: shorter than its 24-byte file header");
    const uint32_t magic = detail::le32(file, 0);
    uint64_t frac_to_ns;   // the record's second timestamp field: microseconds or nanoseconds
    if (magic == 0xA1B23C4D) frac_to_ns = 1;
    else if (magic == 0xA1B2C3D4) frac_to_ns = 1000;
    else throw std::runtime_error("pcap: not a little-endian pcap file (pcapng isn't supported)");
    if (detail::le32(file, 20) != 1) throw std::runtime_error("pcap: link type isn't Ethernet");

    PcapWalkResult r;
    std::size_t at = 24;
    while (at < file.size()) {
        if (file.size() - at < 16) { r.truncated = true; break; }
        const uint64_t secs = detail::le32(file, at);
        const uint64_t frac = detail::le32(file, at + 4);
        const std::size_t captured = detail::le32(file, at + 8);
        if (file.size() - at - 16 < captured) { r.truncated = true; break; }

        UdpDatagram d{secs * 1'000'000'000 + frac * frac_to_ns, 0, 0, {}};
        if (detail::udp_in_frame(file.subspan(at + 16, captured), d)) {
            on_datagram(d);
            ++r.datagrams;
        } else {
            ++r.skipped;
        }
        at += 16 + captured;
    }
    return r;
}

} // namespace net
