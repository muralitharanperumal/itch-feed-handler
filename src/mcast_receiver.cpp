// Receives a MoldUDP64 feed published twice, on two UDP multicast groups (line A and line B),
// and builds the order book from it: the live-network version of ab_replay.
//
//   socket A (joined to group A) ─┐
//                                 ├─ poll() ─> Sequencer (A/B arbiter) ─> dispatch ─> book
//   socket B (joined to group B) ─┘
//
// One thread: the arbiter and the book are single-threaded, so both lines feed the same loop.
// Stops when both lines have sent End of Session, or after --idle-ms with no packet.
//
// usage: mcast_receiver [options]
//   --group-a IP:PORT   line A's group             (239.1.1.1:30001)
//   --group-b IP:PORT   line B's group             (239.1.1.2:30002)
//   --if-a IP           interface to join A on     (127.0.0.1)
//   --if-b IP           interface to join B on     (127.0.0.1)
//   --rcvbuf BYTES      socket receive buffer size (the OS default)
//   --idle-ms N         give up after N ms with no packet, once the feed has started (2000)
//
// Start it before mcast_sender: a receiver only gets what arrives after it has joined.

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <netinet/in.h>   // sockaddr_in, ip_mreq, IP_ADD_MEMBERSHIP
#include <poll.h>         // poll
#include <sys/socket.h>   // socket, setsockopt, getsockopt, bind, recv
#include <unistd.h>       // close

#include "book/book_builder.hpp"
#include "feed/sequencer.hpp"
#include "itch/dispatch.hpp"
#include "mold/moldudp64.hpp"
#include "mold/sequence_tracker.hpp"   // SequenceTracker::kEndOfSession
#include "net/inet_addr.hpp"

namespace {

using Clock = feed::Clock;   // steady_clock: the Sequencer's gap timeout runs on it

int usage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s [--group-a IP:PORT] [--group-b IP:PORT] [--if-a IP] [--if-b IP]\n"
                 "       [--rcvbuf BYTES] [--idle-ms N]\n",
                 argv0);
    return 2;
}

[[noreturn]] void fail(const std::string& what) { throw std::system_error(errno, std::generic_category(), what); }

// Opens a UDP socket that receives `group`'s datagrams (its address and port), joined on the
// interface whose address is `iface`. Returns the file descriptor; throws on any failure.
int open_line(const sockaddr_in& group, const in_addr& iface, int rcvbuf) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) fail("socket");
    try {
        // Let other programs bind the same port too (a second receiver, tcpdump-like tools).
        // Without it, a second bind to the port fails with EADDRINUSE.
        const int one = 1;
        if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0) fail("SO_REUSEADDR");
#ifdef __APPLE__
        // BSD needs this as well for several sockets on one multicast port.
        if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one) != 0) fail("SO_REUSEPORT");
#endif

        // How many bytes of datagrams the kernel may queue for us before dropping new ones.
        // Set before bind, so it's in place before the first datagram can arrive.
        if (rcvbuf > 0 && ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf) != 0) fail("SO_RCVBUF");

        // Receive datagrams addressed to this port. INADDR_ANY: any destination address,
        // so the group is chosen by the join below, not by the bind.
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = group.sin_port;            // already big-endian (from the group)
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof local) != 0) fail("bind");

        // Join the group on one interface: the kernel sends an IGMP membership report out of
        // that interface (so switches and routers forward the group to us) and adds the
        // group's multicast MAC to the NIC's filter.
        ip_mreq mreq{};
        mreq.imr_multiaddr = group.sin_addr;   // which group
        mreq.imr_interface = iface;            // on which interface (line A's NIC, or line B's)
        if (::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) != 0) fail("IP_ADD_MEMBERSHIP");
    } catch (...) {
        ::close(fd);   // the caller never got the fd: close it here
        throw;
    }
    return fd;
}

// The receive buffer the kernel actually gave us (it may round or cap what was asked for).
int actual_rcvbuf(int fd) {
    int size = 0;
    socklen_t len = sizeof size;
    ::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, &len);
    return size;
}

// One line: its socket and what arrived on it. Closes the socket when destroyed.
struct Line {
    const char* name;
    int fd;
    uint64_t packets = 0, bytes = 0;
    bool ended = false;   // End of Session seen on this line

    Line(const char* n, int f) : name(n), fd(f) {}
    ~Line() { ::close(fd); }
    Line(const Line&) = delete;
    Line& operator=(const Line&) = delete;
};

struct Options {
    sockaddr_in group_a = net::parse_group("239.1.1.1:30001");
    sockaddr_in group_b = net::parse_group("239.1.1.2:30002");
    in_addr if_a = net::parse_ip("127.0.0.1");
    in_addr if_b = net::parse_ip("127.0.0.1");
    int rcvbuf = 0;   // 0: leave the OS default
    int idle_ms = 2000;
};

Options parse_options(int argc, char* argv[]) {
    Options o;
    for (int i = 1; i < argc; i += 2) {
        const std::string_view flag = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument("missing value after " + std::string(flag));
        const std::string_view value = argv[i + 1];
        if (flag == "--group-a") o.group_a = net::parse_group(value);
        else if (flag == "--group-b") o.group_b = net::parse_group(value);
        else if (flag == "--if-a") o.if_a = net::parse_ip(value);
        else if (flag == "--if-b") o.if_b = net::parse_ip(value);
        else if (flag == "--rcvbuf") o.rcvbuf = net::parse_number<int>(value);
        else if (flag == "--idle-ms") o.idle_ms = net::parse_number<int>(value);
        else throw std::invalid_argument("unknown option " + std::string(flag));
    }
    return o;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc % 2 != 1) return usage(argv[0]);   // the program name, then flag/value pairs
    try {
        const Options o = parse_options(argc, argv);
        Line a("A", open_line(o.group_a, o.if_a, o.rcvbuf));
        Line b("B", open_line(o.group_b, o.if_b, o.rcvbuf));
        std::printf("joined A %s and B %s; receive buffers %d / %d bytes; waiting for the feed...\n",
                    net::to_string(o.group_a).c_str(), net::to_string(o.group_b).c_str(), actual_rcvbuf(a.fd),
                    actual_rcvbuf(b.fd));

        book::VectorBookBuilder book(1 << 21);
        feed::Sequencer arbiter;   // the defaults: 100 us gap timeout, at most 64 packets held
        uint64_t messages = 0, gaps = 0, lost_messages = 0;
        std::size_t max_held = 0;

        auto on_message = [&](uint64_t, std::span<const std::byte> msg) {
            itch::dispatch(msg, book);
            ++messages;
        };
        auto on_gap = [&](uint64_t, uint64_t count) {
            ++gaps;
            lost_messages += count;
        };

        // Room for the largest UDP datagram, so recv never cuts one short. (Ours are <= 1472.)
        std::array<std::byte, 65536> buf;
        std::array<pollfd, 2> fds{{{a.fd, POLLIN, 0}, {b.fd, POLLIN, 0}}};
        Line* lines[2] = {&a, &b};

        bool started = false;
        Clock::time_point first{}, last_packet{};
        while (!(a.ended && b.ended)) {
            // Wait up to 1 ms for either socket to have a datagram. Not longer: the arbiter's
            // gap timeout (100 us) must be able to fire even when nothing arrives.
            const int ready = ::poll(fds.data(), fds.size(), 1);
            if (ready < 0) {
                if (errno == EINTR) continue;
                fail("poll");
            }
            const auto now = Clock::now();

            for (std::size_t i = 0; i < fds.size(); ++i) {
                if ((fds[i].revents & POLLIN) == 0) continue;
                Line& line = *lines[i];
                // Read everything queued on this socket, not just one datagram per wake-up.
                for (;;) {
                    const ssize_t n = ::recv(line.fd, buf.data(), buf.size(), MSG_DONTWAIT);
                    if (n < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;   // queue empty
                        if (errno == EINTR) continue;
                        fail(std::string("recv on line ") + line.name);
                    }
                    const std::span<const std::byte> packet(buf.data(), static_cast<std::size_t>(n));
                    ++line.packets;
                    line.bytes += static_cast<uint64_t>(n);
                    if (!started) { started = true; first = now; }
                    last_packet = now;

                    if (const auto h = mold::parse_mold_header(packet); h && h->count == mold::SequenceTracker::kEndOfSession)
                        line.ended = true;

                    arbiter.on_packet(packet, now, on_message, on_gap);
                    if (arbiter.held_packets() > max_held) max_held = arbiter.held_packets();
                }
            }

            arbiter.on_tick(now, on_message, on_gap);   // fire the gap timeout even in a quiet spell
            if (started && now - last_packet > std::chrono::milliseconds(o.idle_ms)) {
                std::printf("no packet for %d ms: stopping (End of Session %s)\n", o.idle_ms,
                            a.ended || b.ended ? "seen on one line only" : "never seen");
                break;
            }
        }
        arbiter.on_tick(Clock::time_point::max(), on_message, on_gap);   // the end: give up on any open hole

        const double secs = std::chrono::duration<double>(last_packet - first).count();
        std::printf("received A %llu packets (%llu bytes), B %llu packets (%llu bytes) in %.2f s\n",
                    static_cast<unsigned long long>(a.packets), static_cast<unsigned long long>(a.bytes),
                    static_cast<unsigned long long>(b.packets), static_cast<unsigned long long>(b.bytes), secs);
        std::printf("arbiter: %llu messages delivered, %llu gaps (%llu messages lost on both lines), "
                    "at most %zu packets held\n",
                    static_cast<unsigned long long>(messages), static_cast<unsigned long long>(gaps),
                    static_cast<unsigned long long>(lost_messages), max_held);
        std::printf("book: %llu live orders, %llu errors\n", static_cast<unsigned long long>(book.live_orders()),
                    static_cast<unsigned long long>(book.errors()));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
