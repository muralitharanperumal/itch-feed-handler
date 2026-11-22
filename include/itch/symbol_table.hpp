#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "itch/messages.hpp"

namespace itch {

// Today's locate <-> symbol mapping, built from Stock Directory (R) messages.
//
// symbol(locate) is the frequent direction and a locate is a dense integer 0-65535,
// so it is a flat table: one array index, no hashing, no string compares.
// locate(symbol) is rare (startup, choosing which symbols to track), so a std::map
// is good enough there.
//
// Locates are assigned fresh each day: never hard-code them, always look them up here.
class SymbolTable {
public:
    static constexpr std::size_t kMaxLocates = 65536;   // every possible uint16_t locate

    // One allocation up front (~576 KB), on the heap so a SymbolTable on the stack is fine.
    SymbolTable() : by_locate_(kMaxLocates) {}

    // Record locate -> symbol. If the locate or the symbol was already mapped (shouldn't
    // happen within a day), the old mapping is replaced so both directions stay consistent.
    void on_stock_directory(const StockDirectory& r) {
        const std::string_view sym = trim(std::string_view(r.stock, sizeof(r.stock)));
        if (sym.empty()) return;

        const uint16_t locate = r.header.locate;

        // This locate previously meant another symbol: drop that reverse entry.
        Entry& entry = by_locate_[locate];
        if (entry.len != 0 && entry.view() != sym) {
            by_symbol_.erase(std::string(entry.view()));
        }
        // This symbol previously had another locate: clear that forward entry.
        if (auto it = by_symbol_.find(sym); it != by_symbol_.end() && it->second != locate) {
            by_locate_[it->second].len = 0;
        }

        // Keep ITCH's space-padded form, so a longer previous symbol at this locate
        // leaves no trailing characters behind. view() never reads past len anyway.
        entry.name.fill(' ');
        sym.copy(entry.name.data(), sym.size());
        entry.len = static_cast<uint8_t>(sym.size());
        by_symbol_.insert_or_assign(std::string(sym), locate);
    }

    // Trimmed symbol, e.g. "AAPL". The view points into the table: valid until this
    // locate is re-announced or the table is destroyed.
    std::optional<std::string_view> symbol(uint16_t locate) const {
        const Entry& entry = by_locate_[locate];
        if (entry.len == 0) return std::nullopt;
        return entry.view();
    }

    // Accepts "AAPL" (or space-padded "AAPL    ").
    std::optional<uint16_t> locate(std::string_view symbol) const {
        const auto it = by_symbol_.find(trim(symbol));   // std::less<>: no std::string built
        if (it == by_symbol_.end()) return std::nullopt;
        return it->second;
    }

    std::size_t size() const { return by_symbol_.size(); }

private:
    struct Entry {
        std::array<char, 8> name{};   // ITCH symbols are at most 8 characters
        uint8_t len = 0;              // 0 = no symbol for this locate

        std::string_view view() const { return {name.data(), len}; }
    };

    // ITCH pads symbols on the right with spaces.
    static std::string_view trim(std::string_view s) {
        while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
        return s;
    }

    std::vector<Entry> by_locate_;                          // index = locate
    std::map<std::string, uint16_t, std::less<>> by_symbol_;   // transparent: find(string_view)
};

} // namespace itch
