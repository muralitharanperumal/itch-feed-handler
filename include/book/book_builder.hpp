#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "book/level.hpp"
#include "book/map_levels.hpp"
#include "book/ref_map.hpp"
#include "book/null_levels.hpp"
#include "book/vector_levels.hpp"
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

// Both sides of one stock. Levels is the container for one side (MapLevels or
// VectorLevels); its argument says which price is better: higher for bids, lower for asks.
template <template <typename> class Levels>
struct BasicBook {
    Levels<std::greater<>> bids;
    Levels<std::less<>>    asks;
};

// Builds every stock's book from ITCH messages. Levels picks how each side is stored;
// everything else (the order map, the rules, the error policy) is shared.
template <template <typename> class Levels>
class BasicBookBuilder {
public:
    using Book = BasicBook<Levels>;

    static constexpr std::size_t kMaxLocates = 65536;   // locate is a uint16_t

    // Size the order map up front, so it never grows (an O(n) pause) mid-day.
    explicit BasicBookBuilder(std::size_t expected_orders = 1 << 20)
        : orders_(expected_orders) {}

    // A: a new order rests on the book.
    void on_add(const itch::AddOrder& m) {
        const bool valid = (m.side == 'B' || m.side == 'S') && m.shares > 0;
        if (!valid) { ++errors_; return; }

        insert(m.order_ref, Order{m.header.locate, m.side, m.price, m.shares});
    }

    // U: the old order leaves the book, a new one (new ref, price, shares) joins it,
    // on the same stock and side.
    void on_replace(const itch::OrderReplace& m) {
        const Order* found = orders_.find(m.original_order_ref);
        const bool valid = found != nullptr
                        && m.shares > 0
                        && !orders_.contains(m.new_order_ref);
        if (!valid) { ++errors_; return; }   // check everything before changing anything

        const Order old = *found;                   // a copy: reduce() erases its slot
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
        const Order* order = orders_.find(m.order_ref);
        if (order == nullptr) { ++errors_; return; }
        reduce(m.order_ref, order->shares);
    }

    // Top of book: {price, level}, or nothing if that side is empty.
    std::optional<std::pair<uint32_t, Level>> best_bid(uint16_t locate) const { return books_[locate].bids.best(); }
    std::optional<std::pair<uint32_t, Level>> best_ask(uint16_t locate) const { return books_[locate].asks.best(); }

    // Any level by side and price (depth below the top), or nothing if no order rests there.
    std::optional<Level> level(uint16_t locate, char side, uint32_t price) const {
        const Book& book = books_[locate];
        return side == 'B' ? book.bids.find(price) : book.asks.find(price);
    }

    // Messages that couldn't be applied: unknown order ref, or too many shares.
    uint64_t errors() const { return errors_; }

    // One stock's whole book (both sides), read-only: e.g. to measure its depth.
    const Book& book(uint16_t locate) const { return books_[locate]; }

    // Orders resting right now, across all stocks.
    std::size_t live_orders() const { return orders_.size(); }

private:
    // The shared core of E, C, X and D: take `shares` off an order and off its level.
    // Bad data (unknown ref, more shares than remain) is counted and ignored:
    // the book is left exactly as it was.
    void reduce(uint64_t order_ref, uint32_t shares) {
        Order* found = orders_.find(order_ref);
        if (found == nullptr) { ++errors_; return; }

        Order& order = *found;
        if (shares > order.shares) { ++errors_; return; }

        order.shares -= shares;
        const bool gone = order.shares == 0;

        Book& book = books_[order.locate];
        if (order.side == 'B') book.bids.remove(order.price, shares, gone);
        else                   book.asks.remove(order.price, shares, gone);

        if (gone) orders_.erase(order_ref);   // last: `order` refers into its slot
    }

    // The shared tail of A and U: store the order, then add it to its level.
    void insert(uint64_t order_ref, const Order& order) {
        // false: ref already live (keep the first one), or ref 0 (can't be stored)
        if (!orders_.insert(order_ref, order)) { ++errors_; return; }

        Book& book = books_[order.locate];
        if (order.side == 'B') book.bids.add(order.price, order.shares);
        else                   book.asks.add(order.price, order.shares);
    }

    RefMap<Order> orders_;                             // order ref -> order, all stocks
    std::vector<Book> books_ = std::vector<Book>(kMaxLocates);   // indexed by locate
    uint64_t errors_ = 0;
};

// The two versions to compare. BookBuilder keeps its old meaning (the std::map book).
using BookBuilder       = BasicBookBuilder<MapLevels>;
using VectorBookBuilder = BasicBookBuilder<VectorLevels>;
using NullBookBuilder   = BasicBookBuilder<NullLevels>;   // benchmark baseline: no levels

// Fails to compile, naming the missing method, if either drifts from the concept.
static_assert(itch::ItchHandler<BookBuilder>);
static_assert(itch::ItchHandler<VectorBookBuilder>);

} // namespace book
