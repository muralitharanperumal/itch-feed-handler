#pragma once

#include <array>
#include <cerrno>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>

#include "common/byte_writer.hpp"

namespace net {

// An IPv4 address as one number, written the usual way: ipv4(233, 54, 12, 111).
constexpr uint32_t ipv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return (uint32_t{a} << 24) | (uint32_t{b} << 16) | (uint32_t{c} << 8) | d;
}

// Where the packets appear to go: one multicast group and port, like one line of a feed.
// The defaults are made up but shaped like an exchange feed: a 233.x.x.x (GLOP) group.
struct UdpFlow {
    uint32_t src_ip = ipv4(10, 0, 0, 1);
    uint32_t dst_ip = ipv4(233, 54, 12, 111);
    uint16_t src_port = 50000;
    uint16_t dst_port = 26477;
};

// The IPv4 header checksum: the ones' complement of the ones' complement sum of the
// header's 16-bit words, with the checksum field itself counted as 0.
inline uint16_t ipv4_checksum(std::span<const std::byte, 20> header) {
    uint32_t sum = 0;
    for (std::size_t i = 0; i < header.size(); i += 2)
        sum += (std::to_integer<uint32_t>(header[i]) << 8) | std::to_integer<uint32_t>(header[i + 1]);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);   // fold the carries back in
    return static_cast<uint16_t>(~sum);
}

// Writes UDP datagrams to a pcap file as Ethernet frames, so Wireshark and tcpreplay
// can read them. Timestamps are kept to the nanosecond (pcap's nanosecond variant).
class PcapWriter {
public:
    static constexpr std::size_t kFrameHeaders = 14 + 20 + 8;   // Ethernet + IPv4 + UDP

    // Creates (or truncates) the file and writes the pcap file header.
    PcapWriter(const std::filesystem::path& path, const UdpFlow& flow)
        : file_(std::fopen(path.c_str(), "wb"), &std::fclose), flow_(flow) {
        if (!file_) throw std::system_error(errno, std::generic_category(), "open " + path.string());
        std::setvbuf(file_.get(), nullptr, _IOFBF, 1 << 20);   // 1 MB buffer: few, large writes

        std::array<std::byte, 24> h{};
        write_le(std::span(h).subspan<0, 4>(), uint32_t{0xA1B23C4D});   // nanosecond timestamps
        write_le(std::span(h).subspan<4, 2>(), uint16_t{2});            // format version 2.4
        write_le(std::span(h).subspan<6, 2>(), uint16_t{4});
        // 8..15: time zone offset and accuracy, always 0
        write_le(std::span(h).subspan<16, 4>(), uint32_t{65535});       // snaplen: max bytes kept per packet
        write_le(std::span(h).subspan<20, 4>(), uint32_t{1});           // link type 1: Ethernet
        put(h);
    }

    // Writes one datagram carrying `payload`, stamped `time_ns` (nanoseconds since 1970 UTC).
    void write(std::span<const std::byte> payload, uint64_t time_ns) {
        if (payload.size() > 65535 - 20 - 8) throw std::length_error("UDP payload too large for IPv4");
        const auto udp_len = static_cast<uint16_t>(8 + payload.size());
        const auto ip_len = static_cast<uint16_t>(20 + udp_len);
        const auto frame_len = static_cast<uint32_t>(14 + ip_len);

        std::array<std::byte, 16 + kFrameHeaders> h{};
        const std::span<std::byte, 16 + kFrameHeaders> s(h);

        // pcap record header (little-endian)
        write_le(s.subspan<0, 4>(), static_cast<uint32_t>(time_ns / 1'000'000'000));
        write_le(s.subspan<4, 4>(), static_cast<uint32_t>(time_ns % 1'000'000'000));
        write_le(s.subspan<8, 4>(), frame_len);    // bytes saved in the file
        write_le(s.subspan<12, 4>(), frame_len);   // bytes on the wire (nothing cut off)

        // Ethernet (14): dst MAC, src MAC, EtherType
        // A multicast group's MAC is 01:00:5e + the group's low 23 bits.
        const auto eth = s.subspan<16, 14>();
        write_be(eth.subspan<0, 3>(), uint32_t{0x01005E});
        write_be(eth.subspan<3, 3>(), flow_.dst_ip & 0x7FFFFF);
        write_be(eth.subspan<6, 6>(), uint64_t{0x02'00'00'00'00'01});   // locally administered
        write_be(eth.subspan<12, 2>(), uint16_t{0x0800});               // IPv4

        // IPv4 (20)
        const auto ip = s.subspan<30, 20>();
        ip[0] = std::byte{0x45};                                // version 4, header 5 x 4 bytes
        ip[1] = std::byte{0x00};                                // DSCP/ECN
        write_be(ip.subspan<2, 2>(), ip_len);                   // header + UDP + payload
        write_be(ip.subspan<4, 2>(), ip_id_++);                 // identification (wraps)
        write_be(ip.subspan<6, 2>(), uint16_t{0x4000});         // Don't Fragment, offset 0
        ip[8] = std::byte{64};                                  // TTL
        ip[9] = std::byte{17};                                  // protocol: UDP
        // 10..11: checksum, filled in below once the rest is written
        write_be(ip.subspan<12, 4>(), flow_.src_ip);
        write_be(ip.subspan<16, 4>(), flow_.dst_ip);
        write_be(ip.subspan<10, 2>(), ipv4_checksum(ip));

        // UDP (8)
        const auto udp = s.subspan<50, 8>();
        write_be(udp.subspan<0, 2>(), flow_.src_port);
        write_be(udp.subspan<2, 2>(), flow_.dst_port);
        write_be(udp.subspan<4, 2>(), udp_len);
        // 6..7: checksum 0 = "not computed", allowed for UDP over IPv4

        put(h);
        put(payload);
        ++packets_;
    }

    // Flushes and closes, reporting an error a destructor would have to swallow.
    void close() {
        if (!file_) return;
        const int rc = std::fclose(file_.release());
        if (rc != 0) throw std::system_error(errno, std::generic_category(), "close pcap");
    }

    uint64_t packets() const { return packets_; }

private:
    // pcap's own headers are in the writer's byte order; we always write little-endian.
    template <std::unsigned_integral T, std::size_t N>
    static void write_le(std::span<std::byte, N> out, T value) {
        for (std::size_t i = 0; i < N; ++i) {
            out[i] = static_cast<std::byte>(value & 0xFF);
            value = static_cast<T>(value >> 8);
        }
    }

    template <typename Bytes>
    void put(const Bytes& bytes) {
        const std::span<const std::byte> b(bytes);
        if (std::fwrite(b.data(), 1, b.size(), file_.get()) != b.size())
            throw std::system_error(errno, std::generic_category(), "write pcap");
    }

    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_;
    UdpFlow flow_;
    uint16_t ip_id_ = 0;
    uint64_t packets_ = 0;
};

} // namespace net
