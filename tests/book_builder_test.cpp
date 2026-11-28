// Tests for the book builders: the lesson's 11-message sequence on one stock, plus
// replace and two-stock cases. Every test runs against both level types (std::map and
// sorted vector): same messages, same expected book.
// The builders take parsed structs, so no bytes are needed: we build them directly.

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>

#include "book/book_builder.hpp"

namespace {

int failures = 0;
std::string current = "";   // which builder is under test: "map" or "vector"

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << "[" << current << "] " << name << "\n";
    if (!ok) ++failures;
}

constexpr uint16_t kLocate = 13;   // AAPL, as in the samples

// Prices have 4 implied decimals; a digit separator makes 189'5000 read as 189.5000.
constexpr uint32_t k189_50 = 189'5000;
constexpr uint32_t k189_55 = 189'5500;
constexpr uint32_t k189_60 = 189'6000;

// --- Message builders: only the fields BookBuilder reads -----------------------

// The locate matters only on A: later messages find the stock through the stored order.
itch::AddOrder add(uint64_t ref, char side, uint32_t shares, uint32_t price,
                   uint16_t locate = kLocate) {
    itch::AddOrder m{};
    m.header.type = 'A';
    m.header.locate = locate;
    m.order_ref = ref;
    m.side = side;
    m.shares = shares;
    m.price = price;
    return m;
}

itch::OrderExecuted exec(uint64_t ref, uint32_t shares) {
    itch::OrderExecuted m{};
    m.header.type = 'E';
    m.header.locate = kLocate;
    m.order_ref = ref;
    m.executed_shares = shares;
    return m;
}

// The execution price differs from the order's price on purpose: the book must ignore it.
itch::OrderExecutedWithPrice exec_px(uint64_t ref, uint32_t shares, uint32_t price) {
    itch::OrderExecutedWithPrice m{};
    m.header.type = 'C';
    m.header.locate = kLocate;
    m.order_ref = ref;
    m.executed_shares = shares;
    m.printable = 'Y';
    m.execution_price = price;
    return m;
}

itch::OrderCancel cancel(uint64_t ref, uint32_t shares) {
    itch::OrderCancel m{};
    m.header.type = 'X';
    m.header.locate = kLocate;
    m.order_ref = ref;
    m.cancelled_shares = shares;
    return m;
}

itch::OrderDelete del(uint64_t ref) {
    itch::OrderDelete m{};
    m.header.type = 'D';
    m.header.locate = kLocate;
    m.order_ref = ref;
    return m;
}

itch::OrderReplace replace(uint64_t old_ref, uint64_t new_ref, uint32_t shares, uint32_t price) {
    itch::OrderReplace m{};
    m.header.type = 'U';
    m.header.locate = kLocate;
    m.original_order_ref = old_ref;
    m.new_order_ref = new_ref;
    m.shares = shares;
    m.price = price;
    return m;
}

// --- Expectations ---------------------------------------------------------------

// What one side's best level should be: price, total shares, order count.
struct Top {
    uint32_t price;
    uint64_t shares;
    uint32_t orders;
};

bool same(const std::optional<std::pair<uint32_t, book::Level>>& got, const std::optional<Top>& want) {
    if (!got || !want) return !got && !want;   // both empty, or it's a mismatch
    return got->first == want->price
        && got->second.shares == want->shares
        && got->second.orders == want->orders;
}

// Checks the whole top of book plus the error count after one step.
template <typename Builder>
void expect(const std::string& step, const Builder& b,
            std::optional<Top> bid, std::optional<Top> ask, uint64_t errors,
            uint16_t locate = kLocate) {
    check(step + ": best bid", same(b.best_bid(locate), bid));
    check(step + ": best ask", same(b.best_ask(locate), ask));
    check(step + ": errors = " + std::to_string(errors), b.errors() == errors);
}

// --- The sequence -----------------------------------------------------------------

template <typename Builder>
void sequence_test() {
    Builder b(1024);

    b.on_add(add(1001, 'B', 100, k189_50));
    expect("1 A 1001 BUY 100 @ 189.50", b, Top{k189_50, 100, 1}, std::nullopt, 0);

    b.on_add(add(1003, 'B', 50, k189_50));
    expect("2 A 1003 BUY 50 @ 189.50", b, Top{k189_50, 150, 2}, std::nullopt, 0);

    b.on_add(add(2001, 'S', 300, k189_60));
    expect("3 A 2001 SELL 300 @ 189.60", b, Top{k189_50, 150, 2}, Top{k189_60, 300, 1}, 0);

    // 4-6: 1001 shrinks 100 -> 60 -> 40 -> 30. It still rests, so the level keeps 2 orders.
    b.on_execute(exec(1001, 40));
    expect("4 E 1001 40", b, Top{k189_50, 110, 2}, Top{k189_60, 300, 1}, 0);

    b.on_execute_with_price(exec_px(1001, 20, k189_55));
    expect("5 C 1001 20 (exec @ 189.55)", b, Top{k189_50, 90, 2}, Top{k189_60, 300, 1}, 0);

    b.on_cancel(cancel(1001, 10));
    expect("6 X 1001 10", b, Top{k189_50, 80, 2}, Top{k189_60, 300, 1}, 0);

    // 7: 1001 (30 left) leaves 189.50; 1002 joins a new, better level at 189.55.
    b.on_replace(replace(1001, 1002, 200, k189_55));
    expect("7 U 1001 -> 1002 200 @ 189.55", b, Top{k189_55, 200, 1}, Top{k189_60, 300, 1}, 0);
    const auto l = b.level(kLocate, 'B', k189_50);
    check("7: 189.50 level is 50 x 1 order (only 1003)", l && l->shares == 50 && l->orders == 1);

    // 8: 1003 was the last order at 189.50, so the level goes.
    b.on_delete(del(1003));
    expect("8 D 1003", b, Top{k189_55, 200, 1}, Top{k189_60, 300, 1}, 0);
    check("8: 189.50 level is gone", !b.level(kLocate, 'B', k189_50));

    // 9: 2001 fully executed: the order and the only ask level go.
    b.on_execute(exec(2001, 300));
    expect("9 E 2001 300", b, Top{k189_55, 200, 1}, std::nullopt, 0);

    // 10-11: bad data is counted and ignored; the book is exactly as after row 9.
    b.on_execute(exec(9999, 10));   // no such order (joined late? lost the A?)
    expect("10 E 9999 10 (unknown ref)", b, Top{k189_55, 200, 1}, std::nullopt, 1);

    b.on_cancel(cancel(1002, 500));   // 1002 has only 200
    expect("11 X 1002 500 (more than remain)", b, Top{k189_55, 200, 1}, std::nullopt, 2);
}

// U keeps the old order's side: a replaced SELL must stay on the ask side.
template <typename Builder>
void replace_sell_test() {
    Builder b(16);
    b.on_add(add(2001, 'S', 300, k189_60));
    b.on_replace(replace(2001, 2002, 100, k189_55));

    expect("U on a sell", b, std::nullopt, Top{k189_55, 100, 1}, 0);
    check("U on a sell: 189.60 ask level is gone", !b.level(kLocate, 'S', k189_60));
}

// U from an unknown ref: an error, and the new order must not appear.
template <typename Builder>
void replace_unknown_test() {
    Builder b(16);
    b.on_add(add(1001, 'B', 100, k189_50));
    b.on_replace(replace(9999, 1002, 200, k189_55));

    expect("U from unknown 9999", b, Top{k189_50, 100, 1}, std::nullopt, 1);
    check("U from unknown: no 189.55 level", !b.level(kLocate, 'B', k189_55));

    b.on_delete(del(1002));   // 1002 was never added, so this is an error too
    check("U from unknown: 1002 doesn't exist (D 1002 is an error)", b.errors() == 2);
}

// Two stocks, same prices, one global order map: books must stay separate.
template <typename Builder>
void two_stocks_test() {
    constexpr uint16_t kAapl = 13;
    constexpr uint16_t kMsft = 14;

    Builder b(16);
    b.on_add(add(1001, 'B', 100, k189_50, kAapl));
    b.on_add(add(1002, 'B',  70, k189_50, kMsft));
    b.on_add(add(2001, 'S', 300, k189_60, kMsft));

    expect("two stocks: AAPL", b, Top{k189_50, 100, 1}, std::nullopt, 0, kAapl);
    expect("two stocks: MSFT", b, Top{k189_50, 70, 1}, Top{k189_60, 300, 1}, 0, kMsft);

    // E carries only the ref; the order's stored locate says it's MSFT's.
    b.on_execute(exec(1002, 70));
    expect("after E 1002: AAPL unchanged", b, Top{k189_50, 100, 1}, std::nullopt, 0, kAapl);
    expect("after E 1002: MSFT bid gone", b, std::nullopt, Top{k189_60, 300, 1}, 0, kMsft);
}

// More levels than VectorLevels scans linearly (8), so prices far from the best go
// through its binary search. Prices are added out of order to exercise sorted insert.
template <typename Builder>
void many_levels_test() {
    constexpr uint32_t kLevels = 20;
    constexpr uint32_t kCent = 100;
    Builder b(64);

    // i = 0, 7, 14, 1, 8, ... : every value 0..19 once (7 and 20 share no factor).
    for (uint32_t n = 0; n < kLevels; ++n) {
        const uint32_t i = (n * 7) % kLevels;
        b.on_add(add(1000 + i, 'B', 100 + i, k189_50 - i * kCent));   // bids 189.50 down
        b.on_add(add(2000 + i, 'S', 100 + i, k189_60 + i * kCent));   // asks 189.60 up
    }
    expect("20 levels: best is the top", b, Top{k189_50, 100, 1}, Top{k189_60, 100, 1}, 0);

    bool all_found = true;
    for (uint32_t i = 0; i < kLevels; ++i) {
        const auto bid = b.level(kLocate, 'B', k189_50 - i * kCent);
        const auto ask = b.level(kLocate, 'S', k189_60 + i * kCent);
        all_found = all_found && bid && bid->shares == 100 + i && ask && ask->shares == 100 + i;
    }
    check("20 levels: every level found with its shares", all_found);
    check("20 levels: a price between levels isn't found",
          !b.level(kLocate, 'B', k189_50 - 15 * kCent + 50));

    // Remove deep levels (index 15: past the linear tail) and one more order at 17.
    b.on_delete(del(1015));
    b.on_delete(del(2015));
    b.on_add(add(3017, 'B', 1, k189_50 - 17 * kCent));
    check("deep delete: 15 ticks away is gone on both sides",
          !b.level(kLocate, 'B', k189_50 - 15 * kCent) && !b.level(kLocate, 'S', k189_60 + 15 * kCent));
    const auto l17 = b.level(kLocate, 'B', k189_50 - 17 * kCent);
    check("deep add: 17 ticks away joins its level (117 + 1, 2 orders)",
          l17 && l17->shares == 118 && l17->orders == 2);
    expect("deep changes: best unchanged", b, Top{k189_50, 100, 1}, Top{k189_60, 100, 1}, 0);
}

// Every test, against one builder type. `name` labels its PASS/FAIL lines.
template <typename Builder>
void run_all(const std::string& name) {
    current = name;
    sequence_test<Builder>();
    replace_sell_test<Builder>();
    replace_unknown_test<Builder>();
    two_stocks_test<Builder>();
    many_levels_test<Builder>();
}

} // namespace

int main() {
    run_all<book::BookBuilder>("map");
    run_all<book::VectorBookBuilder>("vector");

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
