// Replays a Nasdaq historical ITCH 5.0 file through the book builder and reports what it saw.
// The file is a plain stream of [2-byte length][ITCH message] records (no MoldUDP64 packets).
//
// usage: replay_file <file> [SYMBOL ...]     e.g. replay_file data/slice_500MB.bin AAPL MSFT

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "book/book_builder.hpp"
#include "common/mapped_file.hpp"
#include "feed/file_records.hpp"
#include "itch/dispatch.hpp"
#include "itch/messages.hpp"
#include "itch/printing_handler.hpp"   // format_time, describe
#include "itch/symbol_table.hpp"

namespace {

// The types the book builder applies; any other type goes to on_unknown.
constexpr std::string_view kBookTypes = "SRAFDECXU";

// The ITCH 5.0 message types, for the report.
const char* type_name(char type) {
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

// Prices have 4 implied decimals: 1895000 -> "189.5000".
using Top = std::optional<std::pair<uint32_t, book::Level>>;

void print_side(const char* name, const Top& top) {
    if (!top) { std::printf("    %s  (empty)\n", name); return; }
    std::printf("    %s  %u.%04u  x %llu shares (%u orders)\n", name, top->first / 10000, top->first % 10000,
                static_cast<unsigned long long>(top->second.shares), top->second.orders);
}

// One System Event (a phase of the day), and how many orders rested when it arrived.
struct Phase {
    itch::SystemEventCode code;
    uint64_t time_ns;
    std::size_t live_orders;
};

// One symbol's top of book at a moment.
struct SymbolTop {
    const char* symbol;
    std::optional<uint16_t> locate;   // nothing: not in the stock directory
    Top bid;
    Top ask;
};

// The top of book now, for each symbol asked for on the command line.
template <typename Builder>
std::vector<SymbolTop> tops(std::span<char*> wanted, const itch::SymbolTable& symbols, const Builder& book) {
    std::vector<SymbolTop> out;
    for (const char* s : wanted) {
        SymbolTop t{s, symbols.locate(s), std::nullopt, std::nullopt};
        if (t.locate) {
            t.bid = book.best_bid(*t.locate);
            t.ask = book.best_ask(*t.locate);
        }
        out.push_back(t);
    }
    return out;
}

void print_tops(const std::vector<SymbolTop>& tops) {
    for (const SymbolTop& t : tops) {
        if (!t.locate) { std::printf("  %s: not in the stock directory\n", t.symbol); continue; }
        std::printf("  %s (locate %u):\n", t.symbol, *t.locate);
        print_side("bid", t.bid);
        print_side("ask", t.ask);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <itch-file> [SYMBOL ...]\n", argv[0]);
        return 2;
    }
    const std::filesystem::path path = argv[1];

    try {
        const common::MappedFile file(path);

        book::VectorBookBuilder book(1 << 21);   // 4M slots; grows if a day needs more
        itch::SymbolTable symbols;
        std::array<uint64_t, 256> by_type{};
        const std::span<char*> wanted(argv + 2, static_cast<std::size_t>(argc - 2));

        std::vector<Phase> phases;           // every System Event, in order
        std::vector<SymbolTop> at_close;     // taken at M (end of market hours, 16:00)
        bool saw_close = false;
        std::size_t peak_live = 0;
        uint64_t peak_time_ns = 0;

        const auto start = std::chrono::steady_clock::now();
        const feed::WalkResult walk = feed::walk_records(file.bytes(), [&](std::span<const std::byte> msg) {
            if (msg.empty()) { itch::dispatch(msg, book); return; }   // dispatch reports it as malformed
            const char type = std::to_integer<char>(msg[0]);
            ++by_type[static_cast<unsigned char>(type)];

            // The builder ignores R; the symbol table needs it to map AAPL <-> locate.
            if (type == 'R')
                if (const auto dir = itch::parse_stock_directory(msg)) symbols.on_stock_directory(*dir);
            itch::dispatch(msg, book);

            // Only an add can raise the count (U removes one and adds one), so only check then.
            if ((type == 'A' || type == 'F') && book.live_orders() > peak_live
                && msg.size() >= itch::MsgHeader::kSize) {
                peak_live = book.live_orders();
                peak_time_ns = itch::parse_header(msg).timestamp_ns;
            }

            // A phase change: note the book's size; at the close, also its top for each symbol.
            if (type == 'S') {
                if (const auto ev = itch::parse_system_event(msg)) {
                    phases.push_back({ev->event_code, ev->header.timestamp_ns, book.live_orders()});
                    if (ev->event_code == itch::SystemEventCode::EndOfMarketHours) {
                        at_close = tops(wanted, symbols, book);
                        saw_close = true;
                    }
                }
            }
        });
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

        std::printf("%s: %zu bytes\n", path.c_str(), file.size());
        const double records = static_cast<double>(walk.records);
        std::printf("  %llu records in %.3f s: %.2f M msgs/s, %.1f ns/msg, %.0f MB/s\n",
                    static_cast<unsigned long long>(walk.records), secs, records / secs / 1e6,
                    secs * 1e9 / records, static_cast<double>(file.size()) / secs / 1e6);
        if (walk.truncated)
            std::printf("  truncated: last %zu bytes (from offset %zu) aren't a whole record\n",
                        file.size() - walk.used, walk.used);

        std::printf("book: %llu errors, %zu live orders, %zu symbols\n",
                    static_cast<unsigned long long>(book.errors()), book.live_orders(), symbols.size());

        // Every type seen; "-" marks the ones the book doesn't apply (they go to on_unknown).
        std::printf("messages by type (- = not applied to the book):\n");
        for (std::size_t t = 0; t < by_type.size(); ++t) {
            if (by_type[t] == 0) continue;
            const char type = static_cast<char>(t);
            const bool applied = kBookTypes.find(type) != std::string_view::npos;
            std::printf("  %c %c %-28s %13llu  %5.2f%%\n", applied ? ' ' : '-', type, type_name(type),
                        static_cast<unsigned long long>(by_type[t]), 100.0 * static_cast<double>(by_type[t]) / records);
        }

        std::printf("day phases (live orders when each arrived):\n");
        for (const Phase& p : phases)
            std::printf("  %s  %c %-24s %10zu\n", itch::format_time(p.time_ns).c_str(),
                        static_cast<char>(p.code), itch::describe(p.code), p.live_orders);
        std::printf("peak live orders: %zu at %s\n", peak_live, itch::format_time(peak_time_ns).c_str());

        // A slice may end before 16:00: then show the book where the file ends instead.
        if (saw_close) {
            std::printf("top of book at the close (M, end of market hours):\n");
            print_tops(at_close);
        } else {
            std::printf("no close in this file; top of book at the end of the file:\n");
            print_tops(tops(wanted, symbols, book));
        }
    } catch (const std::system_error& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
