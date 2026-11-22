// Tests for itch::SymbolTable: locate <-> symbol, built from Stock Directory messages.

#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>

#include "itch/messages.hpp"
#include "itch/symbol_table.hpp"

namespace {

int failures = 0;

void check(const char* name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

// R: AAPL gets locate 13 today (same sample as messages_test).
const uint8_t kStockDirectory[] = {
    0x52, 0x00, 0x0D, 0x00, 0x00, 0x09, 0xD2, 0x92, 0x29, 0xE0, 0x00, 0x41, 0x41, 0x50, 0x4C, 0x20,
    0x20, 0x20, 0x20, 0x51, 0x4E, 0x00, 0x00, 0x00, 0x64, 0x4E, 0x43, 0x5A, 0x20, 0x50, 0x20, 0x4E,
    0x31, 0x4E, 0x00, 0x00, 0x00, 0x00, 0x4E };

// A Stock Directory with just the fields SymbolTable reads. `stock` is padded to 8.
itch::StockDirectory directory(uint16_t locate, std::string_view stock) {
    itch::StockDirectory r{};
    r.header.type = 'R';
    r.header.locate = locate;
    std::memset(r.stock, ' ', sizeof(r.stock));
    std::memcpy(r.stock, stock.data(), stock.size());
    r.round_lot_size = 100;
    r.authenticity = 'P';
    return r;
}

bool symbol_is(const itch::SymbolTable& t, uint16_t locate, std::string_view want) {
    const auto s = t.symbol(locate);
    return s && *s == want;
}

bool locate_is(const itch::SymbolTable& t, std::string_view symbol, uint16_t want) {
    const auto l = t.locate(symbol);
    return l && *l == want;
}

} // namespace

int main() {
    {
        itch::SymbolTable t;
        check("empty: symbol(13) is nullopt", !t.symbol(13));
        check("empty: locate(\"AAPL\") is nullopt", !t.locate("AAPL"));
        check("empty: size 0", t.size() == 0);
    }
    {
        itch::SymbolTable t;
        const auto r = itch::parse_stock_directory(std::as_bytes(std::span{kStockDirectory}));
        check("sample R parses", r.has_value());
        t.on_stock_directory(*r);

        check("symbol(13) = \"AAPL\" (trimmed)", symbol_is(t, 13, "AAPL"));
        check("locate(\"AAPL\") = 13", locate_is(t, "AAPL", 13));
        check("locate(\"AAPL    \") = 13 (padded input is trimmed too)", locate_is(t, "AAPL    ", 13));
        check("symbol(14) is nullopt (never announced)", !t.symbol(14));
        check("locate(\"MSFT\") is nullopt", !t.locate("MSFT"));
        check("locate(\"AAP\") is nullopt (no prefix matching)", !t.locate("AAP"));
        check("size 1", t.size() == 1);
    }
    {
        itch::SymbolTable t;
        t.on_stock_directory(directory(13, "AAPL"));
        t.on_stock_directory(directory(14, "MSFT"));
        t.on_stock_directory(directory(0, "A"));             // lowest locate
        t.on_stock_directory(directory(65535, "ZZZZ"));      // highest locate
        t.on_stock_directory(directory(200, "ABCDEFGH"));    // full 8 chars, no padding

        check("several: symbol(14) = \"MSFT\"", symbol_is(t, 14, "MSFT"));
        check("several: locate(\"MSFT\") = 14", locate_is(t, "MSFT", 14));
        check("several: symbol(13) still \"AAPL\"", symbol_is(t, 13, "AAPL"));
        check("locate 0: symbol = \"A\"", symbol_is(t, 0, "A"));
        check("locate 65535: symbol = \"ZZZZ\"", symbol_is(t, 65535, "ZZZZ"));
        check("8-char symbol kept whole", symbol_is(t, 200, "ABCDEFGH"));
        check("8-char symbol reverse lookup", locate_is(t, "ABCDEFGH", 200));
        check("size 5", t.size() == 5);
    }
    {
        itch::SymbolTable t;
        t.on_stock_directory(directory(13, "AAPL"));
        t.on_stock_directory(directory(13, "AAPX"));         // locate 13 re-announced
        check("locate re-announced: symbol(13) = \"AAPX\"", symbol_is(t, 13, "AAPX"));
        check("locate re-announced: old symbol gone", !t.locate("AAPL"));
        check("locate re-announced: size 1", t.size() == 1);

        t.on_stock_directory(directory(20, "AAPX"));         // symbol moves to locate 20
        check("symbol moved: locate(\"AAPX\") = 20", locate_is(t, "AAPX", 20));
        check("symbol moved: old locate 13 cleared", !t.symbol(13));
        check("symbol moved: size 1", t.size() == 1);
    }
    {
        itch::SymbolTable t;
        t.on_stock_directory(directory(13, ""));             // all spaces
        check("blank symbol ignored", !t.symbol(13) && t.size() == 0);
    }

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
