#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ostream>
#include <span>
#include <string>
#include <string_view>

#include "itch/messages.hpp"

namespace itch {

// "189.5000": ITCH prices carry 4 implied decimals. Integer math only, no floating point.
inline std::string format_price(uint32_t price) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%u.%04u", static_cast<unsigned>(price / 10000),
                  static_cast<unsigned>(price % 10000));
    return buf;
}

// "09:30:00.000000000": ITCH timestamps are nanoseconds since midnight.
inline std::string format_time(uint64_t ns) {
    const unsigned long long secs = ns / 1'000'000'000ULL;
    const unsigned long long frac = ns % 1'000'000'000ULL;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02llu:%02llu:%02llu.%09llu",
                  secs / 3600, (secs / 60) % 60, secs % 60, frac);
    return buf;
}

// "AAPL": ITCH pads symbols on the right with spaces.
inline std::string_view trim_symbol(const char (&stock)[8]) {
    std::string_view s(stock, sizeof(stock));
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
}

inline const char* describe(SystemEventCode code) {
    switch (code) {
    case SystemEventCode::StartOfMessages:    return "start of messages";
    case SystemEventCode::StartOfSystemHours: return "start of system hours";
    case SystemEventCode::StartOfMarketHours: return "start of market hours";
    case SystemEventCode::EndOfMarketHours:   return "end of market hours";
    case SystemEventCode::EndOfSystemHours:   return "end of system hours";
    case SystemEventCode::EndOfMessages:      return "end of messages";
    }
    return "unknown event";
}

// Prints one line per message. For people (debugging, demos), not the hot path.
//
//   A 09:30:00.000000000 locate=13 ref=1001 B 100 AAPL @ 189.5000
class PrintingHandler {
public:
    explicit PrintingHandler(std::ostream& out) : out_(out) {}

    void on_system_event(const SystemEvent& m) {
        line(m.header) << "event=" << static_cast<char>(m.event_code)
                       << " (" << describe(m.event_code) << ")\n";
    }
    void on_stock_directory(const StockDirectory& m) {
        line(m.header) << trim_symbol(m.stock) << " round_lot=" << m.round_lot_size
                       << " authenticity=" << m.authenticity << "\n";
    }
    void on_add(const AddOrder& m) {
        line(m.header) << "ref=" << m.order_ref << ' ' << m.side << ' ' << m.shares << ' '
                       << trim_symbol(m.stock) << " @ " << format_price(m.price) << "\n";
    }
    void on_delete(const OrderDelete& m) {
        line(m.header) << "ref=" << m.order_ref << "\n";
    }
    void on_execute(const OrderExecuted& m) {
        line(m.header) << "ref=" << m.order_ref << " executed=" << m.executed_shares
                       << " match=" << m.match_number << "\n";
    }
    void on_execute_with_price(const OrderExecutedWithPrice& m) {
        line(m.header) << "ref=" << m.order_ref << " executed=" << m.executed_shares
                       << " @ " << format_price(m.execution_price)
                       << " match=" << m.match_number << " printable=" << m.printable << "\n";
    }
    void on_cancel(const OrderCancel& m) {
        line(m.header) << "ref=" << m.order_ref << " cancelled=" << m.cancelled_shares << "\n";
    }
    void on_replace(const OrderReplace& m) {
        line(m.header) << "ref=" << m.original_order_ref << " -> " << m.new_order_ref << ' '
                       << m.shares << " @ " << format_price(m.price) << "\n";
    }
    void on_unknown(std::span<const std::byte> raw) {
        out_ << "? type '" << std::to_integer<char>(raw[0]) << "' (" << raw.size()
             << " bytes): not parsed, skipped\n";
    }
    void on_malformed(std::span<const std::byte> raw) {
        if (raw.empty()) {
            out_ << "! malformed: empty message\n";
        } else {
            out_ << "! malformed type '" << std::to_integer<char>(raw[0]) << "' ("
                 << raw.size() << " bytes)\n";
        }
    }

private:
    // Common prefix: type, time, locate.
    std::ostream& line(const MsgHeader& h) {
        return out_ << h.type << ' ' << format_time(h.timestamp_ns) << " locate=" << h.locate << ' ';
    }

    std::ostream& out_;
};

} // namespace itch
