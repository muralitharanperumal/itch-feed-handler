// Converts a Nasdaq historical ITCH 5.0 file ([2-byte length][message] records) into a pcap
// of MoldUDP64 packets, as the live feed would have sent them: Ethernet / IPv4 / UDP to one
// multicast group, every message numbered, an End of Session packet last.
//
// usage: itch_to_pcap <itch-file> <out.pcap> <YYYY-MM-DD>
//   the date is the trading day: ITCH times are nanoseconds since midnight New York time.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

#include "common/byte_reader.hpp"
#include "common/mapped_file.hpp"
#include "feed/file_records.hpp"
#include "mold/packer.hpp"
#include "net/pcap_writer.hpp"

namespace {

using namespace std::chrono;

// "2019-01-30" -> that date, or nothing if it isn't a valid YYYY-MM-DD.
std::optional<year_month_day> parse_date(std::string_view s) {
    int y = 0;
    unsigned m = 0, d = 0;
    if (s.size() != 10 || std::sscanf(s.data(), "%4d-%2u-%2u", &y, &m, &d) != 3) return std::nullopt;
    const year_month_day ymd{year{y}, month{m}, day{d}};
    if (!ymd.ok()) return std::nullopt;
    return ymd;
}

// Midnight New York time on `date`, in nanoseconds since 1970 UTC. US rule since 2007:
// daylight time (UTC-4) from the second Sunday in March to the first Sunday in November,
// standard time (UTC-5) otherwise. (Midnight is never inside the 2 a.m. switch-over hour.)
uint64_t new_york_midnight_ns(year_month_day date) {
    const sys_days day_utc{date};
    const sys_days dst_start{date.year() / March / Sunday[2]};
    const sys_days dst_end{date.year() / November / Sunday[1]};
    const hours behind_utc = (day_utc > dst_start && day_utc <= dst_end) ? 4h : 5h;
    return static_cast<uint64_t>(duration_cast<nanoseconds>((day_utc + behind_utc).time_since_epoch()).count());
}

// An ITCH message's timestamp: 6 bytes at offset 5, nanoseconds since midnight.
uint64_t itch_time_ns(std::span<const std::byte> msg) {
    return msg.size() >= 11 ? read_be<uint64_t>(msg.subspan<5, 6>()) : 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s <itch-file> <out.pcap> <YYYY-MM-DD>\n", argv[0]);
        return 2;
    }
    const std::filesystem::path in = argv[1];
    const std::filesystem::path out = argv[2];
    const std::optional<year_month_day> date = parse_date(argv[3]);
    if (!date) {
        std::fprintf(stderr, "error: '%s' isn't a date like 2019-01-30\n", argv[3]);
        return 2;
    }

    try {
        const common::MappedFile file(in);
        net::PcapWriter pcap(out, net::UdpFlow{});
        mold::Packer packer({'0', '0', '0', '0', '0', '0', '0', '0', '0', '1'});

        const uint64_t midnight_ns = new_york_midnight_ns(*date);
        uint64_t last_msg_ns = 0;   // ITCH time of the newest message packed so far

        // A packet is stamped with its last message's time: it can't be sent before that.
        // (add() sends the old packet BEFORE packing the new message, so last_msg_ns is
        // still the old packet's last message when this runs.)
        auto send = [&](std::span<const std::byte> packet) { pcap.write(packet, midnight_ns + last_msg_ns); };

        const auto start = steady_clock::now();
        uint64_t too_big = 0;
        const feed::WalkResult walk = feed::walk_records(file.bytes(), [&](std::span<const std::byte> msg) {
            if (!packer.add(msg, send)) { ++too_big; return; }
            last_msg_ns = itch_time_ns(msg);
        });
        packer.end_session(send);
        pcap.close();
        const double secs = duration<double>(steady_clock::now() - start).count();

        const double packets = static_cast<double>(pcap.packets());
        std::printf("%s -> %s\n", in.c_str(), out.c_str());
        std::printf("  %llu messages -> %llu packets (%.1f msgs/packet, incl. End of Session)\n",
                    static_cast<unsigned long long>(walk.records), static_cast<unsigned long long>(pcap.packets()),
                    static_cast<double>(walk.records) / packets);
        std::printf("  pcap %.2f GB from %.2f GB of ITCH, %.1f s\n",
                    static_cast<double>(std::filesystem::file_size(out)) / 1e9,
                    static_cast<double>(file.size()) / 1e9, secs);
        if (walk.truncated)
            std::printf("  input truncated: last %zu bytes aren't a whole record (not converted)\n",
                        file.size() - walk.used);
        if (too_big != 0)
            std::printf("  WARNING: %llu messages too big for one packet were skipped\n",
                        static_cast<unsigned long long>(too_big));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
