#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "itch/dispatch.hpp"
#include "itch/messages.hpp"

namespace book {

// One resting order, as the book remembers it. E, C, X, D and U carry only the
// order reference, so everything else needed to find its level is stored here.
struct Order {
    uint16_t locate;   // which stock's book (order refs are unique across ALL stocks)
    char     side;     // 'B' or 'S': which side of that book
    uint32_t price;    // which level on that side (4 implied decimals)
    uint32_t shares;   // what's left; reduced by E, C, X
};

// One price level: the aggregate of every order resting at that price.
// This is what consumers read; individual orders stay hidden behind it.
struct Level {
    uint64_t shares;   // sum of the orders' shares (64-bit: many 32-bit orders add up)
    uint32_t orders;   // how many orders are at this price
};

// Both sides of one stock. The comparator makes begin() the best price on each side:
//   bids sorted high -> low, so begin() is the highest bid
//   asks sorted low -> high, so begin() is the lowest ask
struct Book {
    std::map<uint32_t, Level, std::greater<>> bids;
    std::map<uint32_t, Level>                 asks;
};

// Builds every stock's book from ITCH messages. (Message handling comes next.)
class BookBuilder {
public:
    static constexpr std::size_t kMaxLocates = 65536;   // locate is a uint16_t

    // Reserve the order map up front, so it never rehashes (an O(n) pause) mid-day.
    explicit BookBuilder(std::size_t expected_orders = 1 << 20) {
        orders_.reserve(expected_orders);
    }

    // A: a new order rests on the book.
    void on_add(const itch::AddOrder& m) {
        const bool valid = (m.side == 'B' || m.side == 'S') && m.shares > 0;
        if (!valid) { ++errors_; return; }

        insert(m.order_ref, Order{m.header.locate, m.side, m.price, m.shares});
    }

    // U: the old order leaves the book, a new one (new ref, price, shares) joins it,
    // on the same stock and side.
    void on_replace(const itch::OrderReplace& m) {
        auto old_it = orders_.find(m.original_order_ref);
        const bool valid = old_it != orders_.end()
                        && m.shares > 0
                        && !orders_.contains(m.new_order_ref);
        if (!valid) { ++errors_; return; }   // check everything before changing anything

        const Order old = old_it->second;           // a copy: reduce() erases the node
        reduce(m.original_order_ref, old.shares);   // remove it, as D would
        insert(m.new_order_ref, Order{old.locate, old.side, m.price, m.shares});
    }

    // No book effect. S and R matter elsewhere (session state, SymbolTable).
    void on_system_event(const itch::SystemEvent&) {}
    void on_stock_directory(const itch::StockDirectory&) {}
    void on_unknown(std::span<const std::byte>) {}
    // A message we should have applied but couldn't read: the book may now be wrong.
    void on_malformed(std::span<const std::byte>) { ++errors_; }

    // E, C, X, D: all "reduce an order".
    void on_execute(const itch::OrderExecuted& m)                     { reduce(m.order_ref, m.executed_shares); }
    // The execution price doesn't move the book: the order rests at its own price.
    void on_execute_with_price(const itch::OrderExecutedWithPrice& m) { reduce(m.order_ref, m.executed_shares); }
    void on_cancel(const itch::OrderCancel& m)                        { reduce(m.order_ref, m.cancelled_shares); }

    // D carries no share count: reduce by whatever is left.
    void on_delete(const itch::OrderDelete& m) {
        auto it = orders_.find(m.order_ref);
        if (it == orders_.end()) { ++errors_; return; }
        reduce(m.order_ref, it->second.shares);
    }

    // Top of book: {price, level}, or nothing if that side is empty.
    std::optional<std::pair<uint32_t, Level>> best_bid(uint16_t locate) const { return best(books_[locate].bids); }
    std::optional<std::pair<uint32_t, Level>> best_ask(uint16_t locate) const { return best(books_[locate].asks); }

    // Any level by side and price (depth below the top), or nothing if no order rests there.
    std::optional<Level> level(uint16_t locate, char side, uint32_t price) const {
        const Book& book = books_[locate];
        return side == 'B' ? find_level(book.bids, price) : find_level(book.asks, price);
    }

    // Messages that couldn't be applied: unknown order ref, or too many shares.
    uint64_t errors() const { return errors_; }

private:
    // The shared core of E, C, X and D: take `shares` off an order and off its level.
    // Bad data (unknown ref, more shares than remain) is counted and ignored:
    // the book is left exactly as it was.
    void reduce(uint64_t order_ref, uint32_t shares) {
        auto it = orders_.find(order_ref);
        if (it == orders_.end()) { ++errors_; return; }

        Order& order = it->second;
        if (shares > order.shares) { ++errors_; return; }

        order.shares -= shares;
        const bool gone = order.shares == 0;

        Book& book = books_[order.locate];
        if (order.side == 'B') remove_shares(book.bids, order.price, shares, gone);
        else                   remove_shares(book.asks, order.price, shares, gone);

        if (gone) orders_.erase(it);   // last: `order` refers into this node
    }

    // The shared tail of A and U: store the order, then add it to its level.
    void insert(uint64_t order_ref, const Order& order) {
        const auto [it, inserted] = orders_.try_emplace(order_ref, order);
        if (!inserted) { ++errors_; return; }   // ref already live: keep the first one

        Book& book = books_[order.locate];
        if (order.side == 'B') add_shares(book.bids, order.price, order.shares);
        else                   add_shares(book.asks, order.price, order.shares);
    }

    // begin() is the best price on either side, thanks to each map's comparator.
    template <typename Levels>
    static std::optional<std::pair<uint32_t, Level>> best(const Levels& levels) {
        if (levels.empty()) return std::nullopt;
        return *levels.begin();
    }

    template <typename Levels>
    static std::optional<Level> find_level(const Levels& levels, uint32_t price) {
        auto it = levels.find(price);
        if (it == levels.end()) return std::nullopt;
        return it->second;
    }

    // Put one new order's shares on its level, creating the level if it's the first
    // order at that price.
    template <typename Levels>
    static void add_shares(Levels& levels, uint32_t price, uint32_t shares) {
        Level& level = levels[price];   // new key -> Level{} = {0 shares, 0 orders}
        level.shares += shares;
        ++level.orders;
    }

    // Take shares off one level; drop the level once its last order is gone.
    // A template because bids and asks are different map types (the comparator is
    // part of the type), yet this logic is identical for both.
    template <typename Levels>
    static void remove_shares(Levels& levels, uint32_t price, uint32_t shares, bool order_gone) {
        auto it = levels.find(price);
        if (it == levels.end()) return;   // can't happen if orders_ and levels agree

        Level& level = it->second;
        level.shares -= shares;
        if (order_gone) --level.orders;
        if (level.orders == 0) levels.erase(it);
    }

    std::unordered_map<uint64_t, Order> orders_;       // order ref -> order, all stocks
    std::vector<Book> books_ = std::vector<Book>(kMaxLocates);   // indexed by locate
    uint64_t errors_ = 0;
};

// Fails to compile, naming the missing method, if BookBuilder drifts from the concept.
static_assert(itch::ItchHandler<BookBuilder>);

} // namespace book
