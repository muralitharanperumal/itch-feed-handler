// Replays a pcap of MoldUDP64 packets onto two UDP multicast groups, line A and line B,
// the way an exchange publishes the same feed twice. Every packet goes to both groups;
// a receiver that joins both can fill a gap on one line from the other.
//
// Pacing: packets keep the spacing of their capture times, divided by --speed
// (1 = real time, 100 = a hundred times faster, 0 = as fast as the socket takes them).
//
// Loss: on Linux, drop packets in the network instead (tc netem on one line's interface).
// --loss-a / --loss-b drop packets in the sender, for machines without netem (macOS).
//
// usage: mcast_sender <pcap> [options]
//   --group-a IP:PORT   line A's group        (239.1.1.1:30001)
//   --group-b IP:PORT   line B's group        (239.1.1.2:30002)
//   --if-a IP           line A's interface    (127.0.0.1: loopback, receiver on this host)
//   --if-b IP           line B's interface    (127.0.0.1)
//   --ttl N             router hops allowed   (1: stay on the local network)
//   --speed X           replay speed          (1)
//   --limit N           stop after N packets  (0: all)
//   --loss-a P          drop P% of line A's packets in the sender (0)
//   --loss-b P          drop P% of line B's packets in the sender (0)

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include <netinet/in.h>   // sockaddr_in, IP_MULTICAST_*
#include <sys/socket.h>   // socket, setsockopt, connect, send
#include <unistd.h>       // close

#include "common/mapped_file.hpp"
#include "net/inet_addr.hpp"
#include "net/pcap_reader.hpp"

namespace {

using net::parse_group, net::parse_ip, net::parse_number, net::to_string;
using Clock = std::chrono::steady_clock;

int usage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s <pcap> [--group-a IP:PORT] [--group-b IP:PORT] [--if-a IP] [--if-b IP]\n"
                 "       [--ttl N] [--speed X] [--limit N] [--loss-a PCT] [--loss-b PCT]\n",
                 argv0);
    return 2;
}

[[noreturn]] void fail(const std::string& what) { throw std::system_error(errno, std::generic_category(), what); }

// One line's sending socket: multicast out of one interface, to one group.
// A sender doesn't join the group: joining (IGMP) is what receivers do.
class Line {
public:
    Line(const char* name, const sockaddr_in& group, in_addr iface, unsigned char ttl) : name_(name) {
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) fail("socket");
        try {
            // Which interface the packets leave by. Without it the kernel picks one from the
            // routing table: A and B could end up on the same NIC.
            if (::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof iface) != 0) fail("IP_MULTICAST_IF");
            // How many routers the packets may cross. 1 = the local network only. (BSD wants an
            // unsigned char here; Linux accepts it too.)
            if (::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl) != 0) fail("IP_MULTICAST_TTL");
            // Also deliver to receivers on this host (needed for the loopback setup).
            const unsigned char loop = 1;
            if (::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop) != 0) fail("IP_MULTICAST_LOOP");
            // A UDP connect sends nothing: it fixes the destination, so send() needs no address.
            if (::connect(fd_, reinterpret_cast<const sockaddr*>(&group), sizeof group) != 0) fail("connect " + to_string(group));
        } catch (...) {
            ::close(fd_);
            throw;
        }
    }
    ~Line() { ::close(fd_); }
    Line(const Line&) = delete;
    Line& operator=(const Line&) = delete;

    // Sends one datagram. ENOBUFS means the interface's queue is full (macOS returns it
    // instead of blocking): wait a moment and retry, counting how often that happened.
    void send(std::span<const std::byte> payload) {
        for (;;) {
            if (::send(fd_, payload.data(), payload.size(), 0) >= 0) {
                ++sent_;
                return;
            }
            if (errno == ENOBUFS) {
                ++full_;
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                continue;
            }
            if (errno == EINTR) continue;
            fail(std::string("send on line ") + name_);
        }
    }
    void drop() { ++dropped_; }

    void report() const {
        std::printf("  line %s: sent %llu, dropped on purpose %llu, queue-full retries %llu\n", name_,
                    static_cast<unsigned long long>(sent_), static_cast<unsigned long long>(dropped_),
                    static_cast<unsigned long long>(full_));
    }

private:
    const char* name_;
    int fd_ = -1;
    uint64_t sent_ = 0, dropped_ = 0, full_ = 0;
};

struct Options {
    std::filesystem::path pcap;
    sockaddr_in group_a = parse_group("239.1.1.1:30001");
    sockaddr_in group_b = parse_group("239.1.1.2:30002");
    in_addr if_a = parse_ip("127.0.0.1");
    in_addr if_b = parse_ip("127.0.0.1");
    unsigned char ttl = 1;
    double speed = 1.0;
    uint64_t limit = 0;
    double loss_a = 0, loss_b = 0;   // percent
};

Options parse_options(int argc, char* argv[]) {
    Options o;
    o.pcap = argv[1];
    for (int i = 2; i < argc; i += 2) {
        const std::string_view flag = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument("missing value after " + std::string(flag));
        const std::string_view value = argv[i + 1];
        if (flag == "--group-a") o.group_a = parse_group(value);
        else if (flag == "--group-b") o.group_b = parse_group(value);
        else if (flag == "--if-a") o.if_a = parse_ip(value);
        else if (flag == "--if-b") o.if_b = parse_ip(value);
        else if (flag == "--ttl") o.ttl = parse_number<unsigned char>(value);
        else if (flag == "--speed") o.speed = parse_number<double>(value);
        else if (flag == "--limit") o.limit = parse_number<uint64_t>(value);
        else if (flag == "--loss-a") o.loss_a = parse_number<double>(value);
        else if (flag == "--loss-b") o.loss_b = parse_number<double>(value);
        else throw std::invalid_argument("unknown option " + std::string(flag));
    }
    if (o.speed < 0) throw std::invalid_argument("--speed must be >= 0");
    return o;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc < 2 || (argc % 2) != 0) return usage(argv[0]);   // the pcap, then flag/value pairs
    try {
        const Options o = parse_options(argc, argv);
        const common::MappedFile file(o.pcap);
        Line a("A", o.group_a, o.if_a, o.ttl);
        Line b("B", o.group_b, o.if_b, o.ttl);
        std::printf("%s -> A %s, B %s, ttl %u, speed %g%s\n", o.pcap.c_str(), to_string(o.group_a).c_str(),
                    to_string(o.group_b).c_str(), static_cast<unsigned>(o.ttl), o.speed, o.speed == 0 ? " (unpaced)" : "");

        std::mt19937_64 rng(42);   // fixed seed: the same packets are dropped every run
        std::uniform_real_distribution<double> percent(0.0, 100.0);

        uint64_t packets = 0, first_capture_ns = 0;
        const auto start = Clock::now();
        net::walk_pcap(file.bytes(), [&](const net::UdpDatagram& d) {
            if (o.limit != 0 && packets >= o.limit) return;
            if (packets == 0) first_capture_ns = d.time_ns;

            // Wait until this packet is due: its capture offset from the first, scaled.
            if (o.speed > 0) {
                const auto offset = std::chrono::nanoseconds(
                    static_cast<int64_t>(static_cast<double>(d.time_ns - first_capture_ns) / o.speed));
                std::this_thread::sleep_until(start + offset);   // returns at once if already late
            }

            // Two independent rolls: a packet can be lost on A, on B, on both or neither.
            if (percent(rng) < o.loss_a) a.drop(); else a.send(d.payload);
            if (percent(rng) < o.loss_b) b.drop(); else b.send(d.payload);

            if (++packets % 1'000'000 == 0) std::fprintf(stderr, "  %llu packets...\n", static_cast<unsigned long long>(packets));
        });

        const double secs = std::chrono::duration<double>(Clock::now() - start).count();
        std::printf("%llu packets in %.2f s (%.0f packets/s per line)\n", static_cast<unsigned long long>(packets), secs,
                    secs > 0 ? static_cast<double>(packets) / secs : 0.0);
        a.report();
        b.report();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
