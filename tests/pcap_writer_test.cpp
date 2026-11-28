// Tests for net::PcapWriter and ipv4_checksum: writes a pcap to a temporary file, reads it
// back, and checks every header field at its offset, as Wireshark would read them.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "common/byte_reader.hpp"
#include "net/pcap_writer.hpp"

namespace {

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

using Bytes = std::vector<std::byte>;

Bytes read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<char> chars((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Bytes out(chars.size());
    for (std::size_t i = 0; i < chars.size(); ++i) out[i] = static_cast<std::byte>(chars[i]);
    return out;
}

// Field readers over the file's bytes. pcap's own headers are little-endian, the frame big-endian.
uint32_t le32(const Bytes& b, std::size_t at) {
    return std::to_integer<uint32_t>(b[at]) | std::to_integer<uint32_t>(b[at + 1]) << 8
         | std::to_integer<uint32_t>(b[at + 2]) << 16 | std::to_integer<uint32_t>(b[at + 3]) << 24;
}
uint16_t le16(const Bytes& b, std::size_t at) {
    return static_cast<uint16_t>(std::to_integer<uint16_t>(b[at]) | std::to_integer<uint16_t>(b[at + 1]) << 8);
}
template <std::size_t N>
uint64_t be(const Bytes& b, std::size_t at) {
    return read_be<uint64_t>(std::span<const std::byte, N>(b.data() + at, N));
}

std::filesystem::path temp_path(const std::string& name) {
    return std::filesystem::temp_directory_path() / ("itch_feed_handler_" + name);
}

// --- ipv4_checksum ------------------------------------------------------------------

void checksum_test() {
    // The worked example from the IPv4 checksum's Wikipedia page: checksum 0xB861.
    const std::array<uint8_t, 20> raw = {0x45, 0x00, 0x00, 0x73, 0x00, 0x00, 0x40, 0x00, 0x40, 0x11,
                                         0x00, 0x00, 0xC0, 0xA8, 0x00, 0x01, 0xC0, 0xA8, 0x00, 0xC7};
    std::array<std::byte, 20> h{};
    for (std::size_t i = 0; i < h.size(); ++i) h[i] = std::byte{raw[i]};

    check("checksum of the textbook header is 0xB861", net::ipv4_checksum(h) == 0xB861);
    h[10] = std::byte{0xB8};
    h[11] = std::byte{0x61};
    check("with the checksum filled in, the header checks to 0", net::ipv4_checksum(h) == 0);
}

// --- PcapWriter ---------------------------------------------------------------------

constexpr std::size_t kFileHeader = 24;
constexpr std::size_t kRecord = 16;
constexpr std::size_t kEth = kFileHeader + kRecord;   // first frame starts here
constexpr std::size_t kIp = kEth + 14;
constexpr std::size_t kUdp = kIp + 20;
constexpr std::size_t kPayload = kUdp + 8;

void file_header_test() {
    const auto path = temp_path("empty.pcap");
    {
        net::PcapWriter w(path, net::UdpFlow{});
        w.close();
        w.close();   // a second close does nothing
    }
    const Bytes f = read_file(path);
    check("an empty capture is just the 24-byte file header", f.size() == kFileHeader);
    check("magic a1b23c4d (nanosecond timestamps), stored little-endian",
          f.size() >= 24 && f[0] == std::byte{0x4D} && f[1] == std::byte{0x3C} && f[2] == std::byte{0xB2} && f[3] == std::byte{0xA1});
    check("version 2.4", le16(f, 4) == 2 && le16(f, 6) == 4);
    check("time zone and accuracy 0", le32(f, 8) == 0 && le32(f, 12) == 0);
    check("snaplen 65535, link type 1 (Ethernet)", le32(f, 16) == 65535 && le32(f, 20) == 1);
    std::filesystem::remove(path);
}

void packet_test() {
    const auto path = temp_path("two.pcap");
    const net::UdpFlow flow{net::ipv4(10, 1, 2, 3), net::ipv4(233, 54, 12, 111), 40000, 26477};
    const Bytes payload = {std::byte{'H'}, std::byte{'I'}, std::byte{'!'}};
    const uint64_t t = 1548835439'687760787ull;   // 2019-01-30 08:03:59.687760787 UTC
    {
        net::PcapWriter w(path, flow);
        w.write(payload, t);
        w.write(payload, t + 1);
        check("packets() counts writes", w.packets() == 2);
        w.close();
    }
    const Bytes f = read_file(path);
    const std::size_t frame = 14 + 20 + 8 + payload.size();
    check("file size: header + 2 x (record + frame)", f.size() == kFileHeader + 2 * (kRecord + frame));
    if (f.size() != kFileHeader + 2 * (kRecord + frame)) return;

    // pcap record header
    check("record: seconds and nanoseconds", le32(f, 24) == 1548835439u && le32(f, 28) == 687760787u);
    check("record: captured = original = frame length", le32(f, 32) == frame && le32(f, 36) == frame);

    // Ethernet
    check("dst MAC 01:00:5e:36:0c:6f (multicast MAC of 233.54.12.111)", be<6>(f, kEth) == 0x01005E360C6Full);
    check("src MAC 02:00:00:00:00:01", be<6>(f, kEth + 6) == 0x020000000001ull);
    check("EtherType 0x0800 (IPv4)", be<2>(f, kEth + 12) == 0x0800);

    // IPv4
    check("IPv4: version 4, 20-byte header", f[kIp] == std::byte{0x45});
    check("IPv4: total length = 20 + 8 + payload", be<2>(f, kIp + 2) == 20 + 8 + payload.size());
    check("IPv4: Don't Fragment, TTL 64, protocol 17 (UDP)",
          be<2>(f, kIp + 6) == 0x4000 && f[kIp + 8] == std::byte{64} && f[kIp + 9] == std::byte{17});
    check("IPv4: src 10.1.2.3, dst 233.54.12.111",
          be<4>(f, kIp + 12) == net::ipv4(10, 1, 2, 3) && be<4>(f, kIp + 16) == net::ipv4(233, 54, 12, 111));
    check("IPv4: header checksum is valid",
          net::ipv4_checksum(std::span<const std::byte, 20>(f.data() + kIp, 20)) == 0);

    // UDP and payload
    check("UDP: ports 40000 -> 26477", be<2>(f, kUdp) == 40000 && be<2>(f, kUdp + 2) == 26477);
    check("UDP: length 8 + payload, checksum 0", be<2>(f, kUdp + 4) == 8 + payload.size() && be<2>(f, kUdp + 6) == 0);
    check("payload written as given", Bytes(f.begin() + kPayload, f.begin() + kPayload + 3) == payload);

    // The second packet: next timestamp, next IP identification, its own valid checksum.
    const std::size_t second = kFileHeader + kRecord + frame;
    const std::size_t ip2 = second + kRecord + 14;
    check("2nd packet: 1 ns later", le32(f, second) == 1548835439u && le32(f, second + 4) == 687760788u);
    check("2nd packet: IP identification 0 -> 1", be<2>(f, kIp + 4) == 0 && be<2>(f, ip2 + 4) == 1);
    check("2nd packet: checksum valid too",
          net::ipv4_checksum(std::span<const std::byte, 20>(f.data() + ip2, 20)) == 0);
    std::filesystem::remove(path);
}

void error_test() {
    bool threw = false;
    try { net::PcapWriter w("/no/such/dir/x.pcap", net::UdpFlow{}); }
    catch (const std::system_error&) { threw = true; }
    check("opening in a missing directory throws system_error", threw);

    const auto path = temp_path("big.pcap");
    net::PcapWriter w(path, net::UdpFlow{});
    threw = false;
    try { w.write(Bytes(65535 - 28 + 1), 0); }
    catch (const std::length_error&) { threw = true; }
    check("a payload over 65507 bytes throws length_error", threw && w.packets() == 0);
    w.write(Bytes(65535 - 28), 0);
    check("exactly 65507 bytes is fine", w.packets() == 1);
    w.close();
    std::filesystem::remove(path);
}

} // namespace

int main() {
    checksum_test();
    file_header_test();
    packet_test();
    error_test();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
