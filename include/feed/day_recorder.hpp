#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "book/level.hpp"
#include "itch/messages.hpp"
#include "itch/printing_handler.hpp"   // format_time, describe
#include "itch/symbol_table.hpp"

namespace feed {

// A running 64-bit hash of a sequence of values and byte strings. Order and boundaries
// matter: "ab","c" and "a","bc" hash differently. For comparing two runs on one machine
// (it reads bytes in native order), not for security.
class StreamHash {
public:
    void add(uint64_t v) {
        h_ ^= v;
        h_ *= 0xBF58476D1CE4E5B9ull;   // a multiply spreads every bit upwards...
        h_ ^= h_ >> 31;                // ...and the shift brings high bits back down
    }

    void add(std::span<const std::byte> bytes) {
        add(bytes.size());   // the length first, so boundaries count
        std::size_t i = 0;
        for (; i + 8 <= bytes.size(); i += 8) {
            uint64_t w;
            std::memcpy(&w, bytes.data() + i, 8);
            add(w);
        }
        if (i < bytes.size()) {   // the last 1..7 bytes, zero-padded
            uint64_t w = 0;
            std::memcpy(&w, bytes.data() + i, bytes.size() - i);
            add(w);
        }
    }

    uint64_t value() const { return h_; }

private:
    uint64_t h_ = 0x243F6A8885A308D3ull;   // any non-zero start (these are digits of pi)
};

using Top = std::optional<std::pair<uint32_t, book::Level>>;

// One System Event (a phase of the day), and how many orders rested when it arrived.
struct Phase {
    itch::SystemEventCode code;
    uint64_t time_ns;
    std::size_t live_orders;
};

// One symbol's top of book at a moment.
struct SymbolTop {
    std::string symbol;
    std::optional<uint16_t> locate;   // nothing: not in the stock directory
    Top bid;
    Top ask;
};

// The book at 16:00 (System Event M, end of market hours).
struct CloseSnapshot {
    uint64_t time_ns = 0;
    std::size_t live_orders = 0;
    uint64_t errors = 0;
    uint64_t digest = 0;            // every locate's top of book, live orders and errors
    std::vector<SymbolTop> tops;    // the symbols asked for
};

// Watches each message a book builder applies and records what a day's run is judged
// by: counts per type, the day's phases, the peak, the book at the close, and digests.
// Call on_message(msg) right AFTER dispatch(msg, book), for every message, in order.
template <typename Builder>
class DayRecorder {
public:
    DayRecorder(const Builder& book, std::vector<std::string> symbols)
        : book_(book), wanted_(std::move(symbols)) {}

    void on_message(std::span<const std::byte> msg) {
        stream_.add(msg);
        ++messages_;
        if (msg.empty()) return;

        const char type = std::to_integer<char>(msg[0]);
        ++by_type_[static_cast<unsigned char>(type)];

        // The builder ignores R; the symbol table needs it to map AAPL <-> locate.
        if (type == 'R')
            if (const auto dir = itch::parse_stock_directory(msg)) symbols_.on_stock_directory(*dir);

        // Only an add can raise the count (U removes one and adds one), so only check then.
        if ((type == 'A' || type == 'F') && book_.live_orders() > peak_live_ && msg.size() >= itch::MsgHeader::kSize) {
            peak_live_ = book_.live_orders();
            peak_time_ns_ = itch::parse_header(msg).timestamp_ns;
        }

        if (type == 'S')
            if (const auto ev = itch::parse_system_event(msg)) {
                phases_.push_back({ev->event_code, ev->header.timestamp_ns, book_.live_orders()});
                if (ev->event_code == itch::SystemEventCode::EndOfMarketHours) close_ = snapshot(ev->header.timestamp_ns);
            }
    }

    // The top of book now, for each symbol asked for.
    std::vector<SymbolTop> tops() const {
        std::vector<SymbolTop> out;
        for (const std::string& s : wanted_) {
            SymbolTop t{s, symbols_.locate(s), std::nullopt, std::nullopt};
            if (t.locate) {
                t.bid = book_.best_bid(*t.locate);
                t.ask = book_.best_ask(*t.locate);
            }
            out.push_back(std::move(t));
        }
        return out;
    }

    uint64_t messages() const { return messages_; }
    uint64_t stream_digest() const { return stream_.value(); }
    uint64_t count(char type) const { return by_type_[static_cast<unsigned char>(type)]; }
    const std::array<uint64_t, 256>& by_type() const { return by_type_; }
    const std::vector<Phase>& phases() const { return phases_; }
    std::size_t peak_live() const { return peak_live_; }
    uint64_t peak_time_ns() const { return peak_time_ns_; }
    const std::optional<CloseSnapshot>& close() const { return close_; }
    const itch::SymbolTable& symbols() const { return symbols_; }

private:
    CloseSnapshot snapshot(uint64_t time_ns) const {
        CloseSnapshot s{time_ns, book_.live_orders(), book_.errors(), 0, tops()};
        StreamHash h;
        for (std::size_t loc = 0; loc < Builder::kMaxLocates; ++loc) {
            const auto locate = static_cast<uint16_t>(loc);
            for (const Top& top : {book_.best_bid(locate), book_.best_ask(locate)}) {
                if (!top) { h.add(0); continue; }
                h.add(top->first);
                h.add(top->second.shares);
                h.add(top->second.orders);
            }
        }
        h.add(s.live_orders);
        h.add(s.errors);
        s.digest = h.value();
        return s;
    }

    const Builder& book_;
    std::vector<std::string> wanted_;
    itch::SymbolTable symbols_;
    StreamHash stream_;
    uint64_t messages_ = 0;
    std::array<uint64_t, 256> by_type_{};
    std::vector<Phase> phases_;
    std::size_t peak_live_ = 0;
    uint64_t peak_time_ns_ = 0;
    std::optional<CloseSnapshot> close_;
};

// --- Printing (for the tools; not the hot path) -------------------------------------

inline const char* type_name(char type) {
    switch (type) {
    case 'S': return "system event";
    case 'R': return "stock directory";
    case 'H': return "trading action";
    case 'Y': return "Reg SHO restriction";
    case 'L': return "market participant position";
    case 'V': return "MWCB decline levels";
    case 'W': return "MWCB status";
    case 'K': return "IPO quoting period";
    case 'J': return "LULD auction collar";
    case 'h': return "operational halt";
    case 'A': return "add order";
    case 'F': return "add order (MPID)";
    case 'E': return "order executed";
    case 'C': return "order executed with price";
    case 'X': return "order cancel";
    case 'D': return "order delete";
    case 'U': return "order replace";
    case 'P': return "trade (non-cross)";
    case 'Q': return "cross trade";
    case 'B': return "broken trade";
    case 'I': return "NOII (imbalance)";
    case 'N': return "retail price improvement";
    default:  return "?";
    }
}

inline void print_side(const char* name, const Top& top) {
    if (!top) { std::printf("    %s  (empty)\n", name); return; }
    std::printf("    %s  %u.%04u  x %llu shares (%u orders)\n", name, top->first / 10000, top->first % 10000,
                static_cast<unsigned long long>(top->second.shares), top->second.orders);
}

inline void print_tops(const std::vector<SymbolTop>& tops) {
    for (const SymbolTop& t : tops) {
        if (!t.locate) { std::printf("  %s: not in the stock directory\n", t.symbol.c_str()); continue; }
        std::printf("  %s (locate %u):\n", t.symbol.c_str(), *t.locate);
        print_side("bid", t.bid);
        print_side("ask", t.ask);
    }
}

// Everything after the throughput line: types, phases, peak, the close, and the digests.
template <typename Builder>
void print_day(const DayRecorder<Builder>& rec, const Builder& book) {
    // The types the book builder applies; any other type goes to on_unknown.
    constexpr std::string_view kBookTypes = "SRAFDECXU";

    std::printf("book: %llu errors, %zu live orders, %zu symbols\n",
                static_cast<unsigned long long>(book.errors()), book.live_orders(), rec.symbols().size());

    std::printf("messages by type (- = not applied to the book):\n");
    for (std::size_t t = 0; t < rec.by_type().size(); ++t) {
        const uint64_t n = rec.by_type()[t];
        if (n == 0) continue;
        const char type = static_cast<char>(t);
        const bool applied = kBookTypes.find(type) != std::string_view::npos;
        std::printf("  %c %c %-28s %13llu  %5.2f%%\n", applied ? ' ' : '-', type, type_name(type),
                    static_cast<unsigned long long>(n), 100.0 * static_cast<double>(n) / static_cast<double>(rec.messages()));
    }

    std::printf("day phases (live orders when each arrived):\n");
    for (const Phase& p : rec.phases())
        std::printf("  %s  %c %-24s %10zu\n", itch::format_time(p.time_ns).c_str(),
                    static_cast<char>(p.code), itch::describe(p.code), p.live_orders);
    std::printf("peak live orders: %zu at %s\n", rec.peak_live(), itch::format_time(rec.peak_time_ns()).c_str());

    // A slice may end before 16:00: then show the book where the input ends instead.
    if (const auto& close = rec.close()) {
        std::printf("top of book at the close (M, end of market hours):\n");
        print_tops(close->tops);
    } else {
        std::printf("no close in this input; top of book at its end:\n");
        print_tops(rec.tops());
    }

    // Two runs fed the same day must print the same digests.
    std::printf("digest: messages %llu, stream %016llx", static_cast<unsigned long long>(rec.messages()),
                static_cast<unsigned long long>(rec.stream_digest()));
    if (const auto& close = rec.close())
        std::printf(", book at close %016llx (%zu live, %llu errors)", static_cast<unsigned long long>(close->digest),
                    close->live_orders, static_cast<unsigned long long>(close->errors));
    std::printf("\n");
}

} // namespace feed
