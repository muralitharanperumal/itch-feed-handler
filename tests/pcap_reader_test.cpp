// Tests for net::walk_pcap. Captures are built by hand here (not with PcapWriter), so the
// reader is checked against an independent encoding, including frames a real capture can
// hold but our writer never makes: VLAN tags, TCP, IP fragments, IP options, bad lengths.
// One test also reads PcapWriter's output, so writer and reader are checked together.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "net/pcap_reader.hpp"
#include "net/pcap_writer.hpp"

namespace {

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

using Bytes = std::vector<std::byte>;

void put_le(Bytes& out, uint64_t v, int width) {
    for (int i = 0; i < width; ++i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFF));
}
void put_be(Bytes& out, uint64_t v, int width) {
    for (int i = width - 1; i >= 0; --i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFF));
}
Bytes text(const std::string& s) {
    Bytes b;
    for (char c : s) b.push_back(static_cast<std::byte>(c));
    return b;
}

// One Ethernet frame. The defaults make a good IPv4/UDP frame; each test bends one field.
struct FrameSpec {
    uint16_t ethertype = 0x0800;
    uint8_t version_ihl = 0x45;   // 0x46: a 24-byte IP header (4 bytes of options)
    uint8_t protocol = 17;
    uint16_t flags_fragment = 0x4000;   // DF set, offset 0
    uint32_t dst_ip = net::ipv4(233, 54, 12, 111);
    uint16_t dst_port = 26477;
    Bytes payload = text("MOLD");
    int udp_len_delta = 0;        // added to the UDP length field: lie about the length
};

Bytes frame(const FrameSpec& f) {
    Bytes out;
    put_be(out, 0x01005E360C6Full, 6);   // dst MAC
    put_be(out, 0x020000000001ull, 6);   // src MAC
    put_be(out, f.ethertype, 2);

    const std::size_t ihl = (f.version_ihl & 0x0F) * 4u;
    out.push_back(std::byte{f.version_ihl});
    out.push_back(std::byte{0});
    put_be(out, ihl + 8 + f.payload.size(), 2);   // total length
    put_be(out, 0, 2);                            // identification
    put_be(out, f.flags_fragment, 2);
    out.push_back(std::byte{64});
    out.push_back(std::byte{f.protocol});
    put_be(out, 0, 2);                            // checksum: the reader doesn't check it
    put_be(out, net::ipv4(10, 0, 0, 1), 4);
    put_be(out, f.dst_ip, 4);
    for (std::size_t i = 20; i < ihl; ++i) out.push_back(std::byte{0x01});   // options (NOPs)

    put_be(out, 50000, 2);
    put_be(out, f.dst_port, 2);
    put_be(out, static_cast<uint64_t>(static_cast<int>(8 + f.payload.size()) + f.udp_len_delta), 2);
    put_be(out, 0, 2);
    out.insert(out.end(), f.payload.begin(), f.payload.end());
    return out;
}

struct Record {
    uint32_t secs;
    uint32_t frac;
    Bytes frame;
};

// A whole capture: file header, then each record.
Bytes capture(std::initializer_list<Record> records, uint32_t magic = 0xA1B23C4D, uint32_t link = 1) {
    Bytes out;
    put_le(out, magic, 4);
    put_le(out, 2, 2);
    put_le(out, 4, 2);
    put_le(out, 0, 8);
    put_le(out, 65535, 4);
    put_le(out, link, 4);
    for (const Record& r : records) {
        put_le(out, r.secs, 4);
        put_le(out, r.frac, 4);
        put_le(out, r.frame.size(), 4);
        put_le(out, r.frame.size(), 4);
        out.insert(out.end(), r.frame.begin(), r.frame.end());
    }
    return out;
}

// Everything a walk found. The datagrams' payloads point into the walked bytes: keep
// those alive (a named variable, not a temporary) while reading them.
struct Found {
    net::PcapWalkResult result;
    std::vector<net::UdpDatagram> datagrams;
};

Found walk(const Bytes& file) {
    Found f;
    f.result = net::walk_pcap(file, [&](const net::UdpDatagram& d) { f.datagrams.push_back(d); });
    return f;
}

bool payload_is(const net::UdpDatagram& d, const std::string& s) { return Bytes(d.payload.begin(), d.payload.end()) == text(s); }

template <typename F>
bool throws_runtime_error(F&& f) {
    try { f(); } catch (const std::runtime_error&) { return true; }
    return false;
}

// --- Tests ------------------------------------------------------------------------

void good_frames_test() {
    FrameSpec b;
    b.payload = text("SECOND");
    b.dst_ip = net::ipv4(233, 49, 196, 111);
    b.dst_port = 26478;
    // Named, not a temporary: the datagrams' payloads are views into it.
    const Bytes file = capture({{1548835439, 687760787, frame({})}, {1548835439, 687760788, frame(b)}});
    const Found f = walk(file);

    check("2 good frames: 2 datagrams, nothing skipped, not truncated",
          f.result.datagrams == 2 && f.result.skipped == 0 && !f.result.truncated && f.datagrams.size() == 2);
    if (f.datagrams.size() != 2) return;
    check("nanosecond timestamps", f.datagrams[0].time_ns == 1548835439'687760787ull && f.datagrams[1].time_ns == 1548835439'687760788ull);
    check("payloads, headers stripped", payload_is(f.datagrams[0], "MOLD") && payload_is(f.datagrams[1], "SECOND"));
    check("destination group and port",
          f.datagrams[0].dst_ip == net::ipv4(233, 54, 12, 111) && f.datagrams[0].dst_port == 26477
          && f.datagrams[1].dst_ip == net::ipv4(233, 49, 196, 111) && f.datagrams[1].dst_port == 26478);
}

void microsecond_test() {
    const Found f = walk(capture({{100, 5, frame({})}}, 0xA1B2C3D4));
    check("microsecond pcap: 5 us -> 5000 ns", f.datagrams.size() == 1 && f.datagrams[0].time_ns == 100'000'005'000ull);
}

void ip_options_test() {
    FrameSpec s;
    s.version_ihl = 0x46;   // 24-byte IP header
    const Bytes file = capture({{0, 0, frame(s)}});
    const Found f = walk(file);
    check("IP options (24-byte header): UDP found after them", f.datagrams.size() == 1 && payload_is(f.datagrams[0], "MOLD"));
}

void skipped_frames_test() {
    FrameSpec vlan;  vlan.ethertype = 0x8100;
    FrameSpec ipv6;  ipv6.ethertype = 0x86DD;
    FrameSpec tcp;   tcp.protocol = 6;
    FrameSpec more;  more.flags_fragment = 0x2000;   // MF: the first fragment of several
    FrameSpec later; later.flags_fragment = 0x0001;  // a later fragment (offset 8 bytes)
    FrameSpec v6hdr; v6hdr.version_ihl = 0x65;       // EtherType says IPv4, header says 6
    FrameSpec long_; long_.udp_len_delta = 1;        // UDP length 1 past the captured bytes
    FrameSpec short_; short_.udp_len_delta = -9;     // UDP length 3 (< its own 8-byte header)

    const Found f = walk(capture({{0, 0, frame({})},
                                  {0, 0, frame(vlan)}, {0, 0, frame(ipv6)}, {0, 0, frame(tcp)},
                                  {0, 0, frame(more)}, {0, 0, frame(later)}, {0, 0, frame(v6hdr)},
                                  {0, 0, frame(long_)}, {0, 0, frame(short_)},
                                  {0, 0, Bytes(30)},     // shorter than Ethernet + IP + UDP
                                  {0, 0, frame({})}}));
    check("VLAN, IPv6, TCP, fragments, bad lengths, runt: 9 skipped", f.result.skipped == 9);
    check("the 2 good frames around them still delivered", f.result.datagrams == 2 && !f.result.truncated);
}

void truncated_test() {
    const Bytes whole = capture({{0, 0, frame({})}, {0, 1, frame({})}});
    const std::size_t one = 24 + 16 + frame({}).size();   // file header + the first record

    const Found mid_frame = walk(Bytes(whole.begin(), whole.end() - 3));
    check("cut inside the 2nd frame: 1 delivered, truncated", mid_frame.result.datagrams == 1 && mid_frame.result.truncated);

    const Found mid_header = walk(Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(one + 10)));
    check("cut inside the 2nd record header: 1 delivered, truncated",
          mid_header.result.datagrams == 1 && mid_header.result.truncated);

    const Found exact = walk(Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(one)));
    check("cut exactly after a record: not truncated", exact.result.datagrams == 1 && !exact.result.truncated);

    const Found empty = walk(capture({}));
    check("only the file header: nothing, not truncated", empty.result.datagrams == 0 && !empty.result.truncated);
}

void bad_file_test() {
    check("shorter than the file header throws", throws_runtime_error([] { walk(Bytes(23)); }));
    check("pcapng throws", throws_runtime_error([] { walk(capture({}, 0x0A0D0D0A)); }));
    check("big-endian pcap throws", throws_runtime_error([] { walk(capture({}, 0xD4C3B2A1)); }));
    check("link type other than Ethernet throws", throws_runtime_error([] { walk(capture({}, 0xA1B23C4D, 101)); }));
}

// PcapWriter's output must read back exactly.
void writer_round_trip_test() {
    const auto path = std::filesystem::temp_directory_path() / "itch_feed_handler_round_trip.pcap";
    {
        net::PcapWriter w(path, net::UdpFlow{});
        for (int i = 0; i < 3; ++i) w.write(text("packet" + std::to_string(i)), 1000 + static_cast<uint64_t>(i));
        w.close();
    }
    std::ifstream in(path, std::ios::binary);
    const std::vector<char> chars((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Bytes file(chars.size());
    for (std::size_t i = 0; i < chars.size(); ++i) file[i] = static_cast<std::byte>(chars[i]);
    std::filesystem::remove(path);

    const Found f = walk(file);
    bool same = f.datagrams.size() == 3;
    for (std::size_t i = 0; same && i < 3; ++i)
        same = payload_is(f.datagrams[i], "packet" + std::to_string(i)) && f.datagrams[i].time_ns == 1000 + i
            && f.datagrams[i].dst_ip == net::UdpFlow{}.dst_ip && f.datagrams[i].dst_port == net::UdpFlow{}.dst_port;
    check("PcapWriter -> walk_pcap: 3 packets back, same payloads, times and destination",
          same && f.result.skipped == 0 && !f.result.truncated);
}

} // namespace

int main() {
    good_frames_test();
    microsecond_test();
    ip_options_test();
    skipped_frames_test();
    truncated_test();
    bad_file_test();
    writer_round_trip_test();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
