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

#include "book/book_builder.hpp"
#include "common/mapped_file.hpp"
#include "feed/file_records.hpp"
#include "itch/dispatch.hpp"
#include "itch/messages.hpp"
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
void print_side(const char* name, const std::optional<std::pair<uint32_t, book::Level>>& top) {
    if (!top) { std::printf("  %s  (empty)\n", name); return; }
    std::printf("  %s  %u.%04u  x %llu shares (%u orders)\n", name, top->first / 10000, top->first % 10000,
                static_cast<unsigned long long>(top->second.shares), top->second.orders);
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

        const auto start = std::chrono::steady_clock::now();
        const feed::WalkResult walk = feed::walk_records(file.bytes(), [&](std::span<const std::byte> msg) {
            if (msg.empty()) { itch::dispatch(msg, book); return; }   // dispatch reports it as malformed
            const char type = std::to_integer<char>(msg[0]);
            ++by_type[static_cast<unsigned char>(type)];

            // The builder ignores R; the symbol table needs it to map AAPL <-> locate.
            if (type == 'R')
                if (const auto dir = itch::parse_stock_directory(msg)) symbols.on_stock_directory(*dir);
            itch::dispatch(msg, book);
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

        for (int i = 2; i < argc; ++i) {
            const std::optional<uint16_t> locate = symbols.locate(argv[i]);
            if (!locate) { std::printf("%s: not in the stock directory\n", argv[i]); continue; }
            std::printf("%s (locate %u):\n", argv[i], *locate);
            print_side("bid", book.best_bid(*locate));
            print_side("ask", book.best_ask(*locate));
        }
    } catch (const std::system_error& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
