// Tests for feed::AbLines: wire timing, B's lag, the merged arrival order, each drop
// outcome and its rate, the in-flight B packets released by finish(), and seeding.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

#include "feed/ab_lines.hpp"

namespace {

int failures = 0;

void check(const std::string& name, bool ok) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

using Bytes = std::vector<std::byte>;

// n packets of `size` bytes each, kept alive for the whole test (arrivals are views).
std::vector<Bytes> packets(std::size_t n, std::size_t size = 100) { return std::vector<Bytes>(n, Bytes(size)); }

// One arrival, with the packet traced back to its index by its address.
struct Got {
    uint64_t time_ns;
    char line;
    std::size_t packet;
};

// Sends packet i at sent_ns(i), then finish(); returns every arrival in order.
template <typename SentAt>
std::vector<Got> run(feed::AbLines& lines, const std::vector<Bytes>& pkts, SentAt sent_ns) {
    std::unordered_map<const std::byte*, std::size_t> index_of;   // buffer address -> packet index
    for (std::size_t i = 0; i < pkts.size(); ++i) index_of[pkts[i].data()] = i;

    std::vector<Got> got;
    auto on_arrival = [&](const feed::Arrival& a) { got.push_back({a.time_ns, a.line, index_of.at(a.payload.data())}); };
    for (std::size_t i = 0; i < pkts.size(); ++i) lines.send(pkts[i], sent_ns(i), on_arrival);
    lines.finish(on_arrival);
    return got;
}

feed::AbLinesConfig no_loss(uint64_t skew_ns = 20'000) {
    feed::AbLinesConfig c;
    c.drop = 0.0;
    c.skew_ns = skew_ns;
    return c;
}

// --- Tests ------------------------------------------------------------------------

// A 100-byte payload is 8 + 42 + 100 + 4 + 12 = 166 bytes on the wire: at 10 Gb/s,
// 166 x 8 / 10 = 132.8 -> 132 ns.
void wire_time_test() {
    feed::AbLines lines(no_loss(1000));
    const auto pkts = packets(3);
    // packets 0 and 1 sent together at 1000 ns; packet 2 long after, when the wire is idle
    const auto got = run(lines, pkts, [](std::size_t i) { return i < 2 ? uint64_t{1000} : uint64_t{1'000'000}; });

    std::vector<uint64_t> a_times;
    for (const Got& g : got) if (g.line == 'A') a_times.push_back(g.time_ns);
    check("A: 1st packet done at 1000 + 132", a_times.size() == 3 && a_times[0] == 1132);
    check("A: 2nd waits for the wire: 1132 + 132", a_times.size() == 3 && a_times[1] == 1264);
    check("A: an idle wire starts at once: 1,000,000 + 132", a_times.size() == 3 && a_times[2] == 1'000'132);

    bool b_lags = true;
    for (const Got& g : got)
        if (g.line == 'B') b_lags = b_lags && g.time_ns == a_times[g.packet] + 1000;
    check("B: each packet exactly skew (1 us) after A's copy", b_lags);
}

// Packets 1 us apart, B 20 us behind: B's copies interleave with later A packets.
void merge_order_test() {
    feed::AbLines lines(no_loss(20'000));
    const auto pkts = packets(100);
    const auto got = run(lines, pkts, [](std::size_t i) { return uint64_t{1'000'000} + i * 1000; });

    bool times_sorted = true, a_in_order = true, b_in_order = true;
    std::size_t next_a = 0, next_b = 0, a_after_first_b = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (i > 0) times_sorted = times_sorted && got[i - 1].time_ns <= got[i].time_ns;
        if (got[i].line == 'A') { a_in_order = a_in_order && got[i].packet == next_a++; if (next_b > 0) ++a_after_first_b; }
        else                    { b_in_order = b_in_order && got[i].packet == next_b++; }
    }
    check("no loss: every packet arrives on both lines", got.size() == 200 && next_a == 100 && next_b == 100);
    check("arrivals come in time order", times_sorted);
    check("each line keeps send order", a_in_order && b_in_order);
    check("B interleaves with later A packets (not all at the end)", a_after_first_b > 0 && a_after_first_b < 100);
}

// drop = 0.5: [0, 0.5) loses A, [0.5, 1) loses B: every packet arrives exactly once.
void one_line_each_test() {
    feed::AbLinesConfig c;
    c.drop = 0.5;
    feed::AbLines lines(c);
    const auto pkts = packets(10'000);
    const auto got = run(lines, pkts, [](std::size_t i) { return i * 1000; });

    std::vector<int> seen(pkts.size(), 0);
    for (const Got& g : got) ++seen[g.packet];
    bool once = true;
    for (int n : seen) once = once && n == 1;
    const auto& s = lines.stats();
    check("drop 0.5: every packet on exactly one line", once && got.size() == pkts.size());
    check("drop 0.5: lost_a + lost_b = sent, none lost on both",
          s.lost_a + s.lost_b == s.sent && s.lost_both == 0 && s.sent == pkts.size());
}

void lose_both_test() {
    feed::AbLinesConfig c;
    c.drop = 0.0;
    c.lose_both = 1.0;
    feed::AbLines lines(c);
    const auto pkts = packets(100);
    const auto got = run(lines, pkts, [](std::size_t i) { return i; });
    check("lose_both 1: nothing arrives, all counted lost on both",
          got.empty() && lines.stats().lost_both == 100 && lines.stats().lost_a == 0 && lines.stats().lost_b == 0);
}

// The rates come out as configured, and with lose_both = 0 nothing is lost on both.
void rates_test() {
    feed::AbLinesConfig c;
    c.drop = 0.1;
    c.lose_both = 0.02;
    feed::AbLines lines(c);
    const auto pkts = packets(200'000, 10);
    const auto got = run(lines, pkts, [](std::size_t i) { return i * 100; });

    const auto& s = lines.stats();
    const auto near = [](uint64_t n, double want) { return std::fabs(static_cast<double>(n) - want) < 0.05 * want; };
    check("drop 0.1: about 10% lost on A only", near(s.lost_a, 20'000));
    check("drop 0.1: about 10% lost on B only", near(s.lost_b, 20'000));
    check("lose_both 0.02: about 2% lost on both", near(s.lost_both, 4'000));
    check("arrivals = 2 x sent - lost_a - lost_b - 2 x lost_both",
          got.size() == 2 * s.sent - s.lost_a - s.lost_b - 2 * s.lost_both);
}

// B packets still in flight after the last send arrive only from finish().
void finish_test() {
    feed::AbLines lines(no_loss(1'000'000));   // B 1 ms behind: all of B is in flight at the end
    const auto pkts = packets(5);
    std::size_t before_finish = 0, after_finish = 0;
    for (const Bytes& p : pkts) lines.send(p, 0, [&](const feed::Arrival&) { ++before_finish; });
    check("B 1 ms behind: only A arrived during the sends", before_finish == 5);
    check("all 5 B packets were in flight", lines.stats().max_b_queue == 5);
    lines.finish([&](const feed::Arrival& a) { after_finish += a.line == 'B'; });
    check("finish() delivers the 5 B packets", after_finish == 5);
}

void seed_test() {
    const auto pkts = packets(1000);
    auto lines_of = [&](uint64_t seed) {
        feed::AbLinesConfig c;
        c.drop = 0.2;
        c.seed = seed;
        feed::AbLines lines(c);
        std::string pattern;
        for (const Got& g : run(lines, pkts, [](std::size_t i) { return i * 1000; })) pattern += g.line;
        return pattern;
    };
    check("same seed: same drops", lines_of(7) == lines_of(7));
    check("different seed: different drops", lines_of(7) != lines_of(8));
}

} // namespace

int main() {
    wire_time_test();
    merge_order_test();
    one_line_each_test();
    lose_both_test();
    rates_test();
    finish_test();
    seed_test();

    std::cout << (failures == 0 ? "All cases passed\n" : "Some cases FAILED\n");
    return failures == 0 ? 0 : 1;
}
