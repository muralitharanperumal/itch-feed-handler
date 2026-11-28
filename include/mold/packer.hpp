#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "common/byte_writer.hpp"
#include "mold/moldudp64.hpp"
#include "mold/sequence_tracker.hpp"   // kEndOfSession: the receiver's meaning of 0xFFFF

namespace mold {

// Anything callable as on_packet(packet): one complete MoldUDP64 packet (header + messages).
template <typename F>
concept PacketHandler = std::invocable<F&, std::span<const std::byte>>;

// Packs ITCH messages into MoldUDP64 packets, the way the live feed delivers them:
//   [session 10][sequence 8][count 2] then [len 2][message] ... while they fit.
// `sequence` is the number of the packet's first message; messages are numbered 1, 2, 3...
// for the whole session, so a receiver can spot a lost packet from the gap in numbers.
//
// Greedy: a packet is sent when the next message wouldn't fit. (The real feed also sends
// a part-full packet when no message arrives for a while; a file has no "while".)
class Packer {
public:
    // 1500-byte Ethernet MTU - 20 IPv4 - 8 UDP: the largest UDP payload sent unfragmented.
    static constexpr std::size_t kMaxPayload = 1472;

    explicit Packer(const std::array<char, 10>& session, uint64_t first_sequence = 1,
                    std::size_t max_payload = kMaxPayload)
        : session_(session), next_seq_(first_sequence), buf_(max_payload), used_(kHeaderSize) {}

    // Adds one message, first sending the current packet if the message doesn't fit in it.
    // Returns false (adding nothing) if the message can't fit even in an empty packet.
    template <PacketHandler OnPacket>
    bool add(std::span<const std::byte> msg, OnPacket&& on_packet) {
        const std::size_t need = 2 + msg.size();
        if (kHeaderSize + need > buf_.size()) return false;
        if (used_ + need > buf_.size()) flush(on_packet);

        const std::span<std::byte> out(buf_);
        write_be(out.subspan(used_).first<2>(), static_cast<uint16_t>(msg.size()));
        std::memcpy(out.subspan(used_ + 2).data(), msg.data(), msg.size());
        used_ += need;
        ++count_;
        return true;
    }

    // Sends the part-full packet, if it holds any message.
    template <PacketHandler OnPacket>
    void flush(OnPacket&& on_packet) {
        if (count_ == 0) return;
        write_header(next_seq_, count_);
        on_packet(std::span<const std::byte>(buf_).first(used_));

        next_seq_ += count_;   // the next packet starts where this one ended
        used_ = kHeaderSize;
        count_ = 0;
    }

    // Sends what's left, then the End of Session packet: a header alone with count 0xFFFF,
    // carrying the next sequence number (so a receiver can tell it missed nothing before it).
    template <PacketHandler OnPacket>
    void end_session(OnPacket&& on_packet) {
        flush(on_packet);
        write_header(next_seq_, SequenceTracker::kEndOfSession);
        on_packet(std::span<const std::byte>(buf_).first(kHeaderSize));
    }

    // The sequence number the next packet will carry.
    uint64_t next_sequence() const { return next_seq_; }

private:
    void write_header(uint64_t seq, uint16_t count) {
        const std::span<std::byte> out(buf_);
        std::memcpy(out.data(), session_.data(), session_.size());
        write_be(out.subspan<10, 8>(), seq);
        write_be(out.subspan<18, 2>(), count);
    }

    std::array<char, 10> session_;
    uint64_t next_seq_;                // sequence of the current packet's first message
    std::vector<std::byte> buf_;       // one packet; header written when it's sent
    std::size_t used_;                 // bytes filled, header included
    uint16_t count_ = 0;               // messages in the current packet
};

} // namespace mold
