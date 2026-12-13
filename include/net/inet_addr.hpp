#pragma once

#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <arpa/inet.h>    // inet_pton, inet_ntop, htons, ntohs, ntohl
#include <netinet/in.h>   // sockaddr_in, in_addr, IN_MULTICAST

// Command-line helpers for IPv4 addresses, shared by mcast_sender and mcast_receiver.
namespace net {

// "127.0.0.1" -> the 4-byte address, in network (big-endian) byte order.
inline in_addr parse_ip(std::string_view s) {
    in_addr a{};
    if (::inet_pton(AF_INET, std::string(s).c_str(), &a) != 1) throw std::invalid_argument("not an IPv4 address: " + std::string(s));
    return a;
}

// The whole of `s` as a number of type T ("30001x" is an error, not 30001).
template <typename T>
T parse_number(std::string_view s) {
    T v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size()) throw std::invalid_argument("not a number: " + std::string(s));
    return v;
}

// "239.1.1.1:30001" -> group address and port. Throws unless the address is multicast (224/4).
inline sockaddr_in parse_group(std::string_view s) {
    const auto colon = s.rfind(':');
    if (colon == std::string_view::npos) throw std::invalid_argument("expected IP:PORT, got " + std::string(s));
    sockaddr_in g{};
    g.sin_family = AF_INET;
    g.sin_addr = parse_ip(s.substr(0, colon));
    g.sin_port = htons(parse_number<uint16_t>(s.substr(colon + 1)));
    if (!IN_MULTICAST(ntohl(g.sin_addr.s_addr))) throw std::invalid_argument("not a multicast group (224/4): " + std::string(s));
    return g;
}

inline std::string to_string(const sockaddr_in& a) {
    char ip[INET_ADDRSTRLEN];
    ::inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

} // namespace net
