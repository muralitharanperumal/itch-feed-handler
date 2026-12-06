# ITCH feed handler

A NASDAQ TotalView-ITCH 5.0 feed handler in C++20: it receives MoldUDP64 packets on two
redundant lines (A/B), arbitrates them into one gap-free, in-order message stream, parses
the messages and builds a full-depth order book for every stock.

It is tested on a real trading day: Nasdaq's full-day sample file for 30 January 2019
(368 million messages, 8,713 stocks) replays with **0 book errors**. The same day, sent as
UDP packets over two simulated lossy lines, produces a **bit-identical** result.

## How this was built

This is a learning project, built step by step with an AI coding assistant as a
pair programmer: much of the code was written with its help, while I worked through each
component, made the design choices, ran and analysed the benchmarks and experiments, and
checked the results against real data.

## Pipeline

```
                     ┌──────────────── live path ─────────────────┐
UDP (lines A and B) ─► Mold walker ─► A/B arbiter (Sequencer) ─────┤
                                                                   ├─► dispatch ─► BookBuilder
Nasdaq file ─► mmap ─► [len][msg] walker ──────────────────────────┘    (parse)    order map + price levels
                     └────── historical replay (the reference) ────┘
```

| Part | Where |
|---|---|
| MoldUDP64 header, sequence tracking, packet walker | `include/mold/`, `include/feed/packet_processor.hpp` |
| A/B arbiter: holds early packets, fills holes from the other line, declares gaps after a timeout | `include/feed/sequencer.hpp` |
| ITCH 5.0 parsers and zero-overhead dispatch (switch + concepts, no virtual calls) | `include/itch/` |
| Order book: one open-addressing order map (`RefMap`) for all stocks, price levels per stock and side (`std::map` or sorted vector) | `include/book/` |
| Historical files: `mmap` + `MADV_SEQUENTIAL`, length-prefixed record walker | `include/common/mapped_file.hpp`, `include/feed/file_records.hpp` |
| ITCH file → MoldUDP64 → pcap (Ethernet/IPv4/UDP to a multicast group), and a pcap reader | `include/mold/packer.hpp`, `include/net/` |
| Two simulated lines from one capture: each packet lost on A, on B or neither (optionally on both), skew, 10 Gb/s serialisation | `include/feed/ab_lines.hpp` |

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

Requires a C++20 compiler (tested with Apple clang 17). Release is the default build type.

| Program | What it does |
|---|---|
| `replay_file <file> [SYMBOL ...]` | file → dispatch → book: message counts per type, the day's phases, live orders, top of book at the 16:00 close, digests |
| `itch_to_pcap <file> <out.pcap> <YYYY-MM-DD>` | packs the day into MoldUDP64 packets (≤ 1472-byte UDP payloads) in a pcap; opens in Wireshark |
| `ab_replay <pcap> [--drop P] [--lose-both Q] [--skew-us N] [--seed S]` | the full live path: pcap → two lossy lines → arbiter → book, with the same digests |
| `real_bench <file> [parse\|null\|map\|vector\|all] [runs]` | the benchmark below, on a real day |
| `book_bench [map\|vector\|null\|all] [realistic\|hostile\|all]` | the same comparison on generated workloads |

## Data

Nasdaq publishes free full-day sample files at `https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/`.
The day used here (4.76 GB compressed, 11.25 GB uncompressed):

```sh
curl -o data/01302019.NASDAQ_ITCH50.gz "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz"
gzip -dc data/01302019.NASDAQ_ITCH50.gz > data/01302019.NASDAQ_ITCH50   # gzip checks its CRC32 and length
```

A slice for quick runs (the first ~2¾ minutes after the open), cut while downloading:

```sh
curl -sS "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz" | gzip -dc | head -c 500000000 > data/slice_500MB.bin
```

`data/` is git-ignored.

## Results: correctness on a real day

`replay_file data/01302019.NASDAQ_ITCH50` (30 January 2019):

- 368,366,634 messages, **0 book errors** (every execute, cancel, delete and replace found its order).
- 1,579,011 orders resting at the 16:00 close; peak 1,742,866 at 15:57:46 (the closing auction); 0 at the end of the day, after Nasdaq deletes every remaining order.
- Top of book at the close, e.g. AAPL 165.24 / 165.27, MSFT 106.30 / 106.38, SPY 267.58 / 267.60.

`ab_replay` on the same day as a pcap (7,831,455 packets, 47 messages per packet):

| Lines | Packets lost on one line | Lost on both | Gaps | Message stream and book at the close |
|---|---|---|---|---|
| 1% drops each, B 20 µs behind | 157,087 | 0 | 0 | identical to `replay_file` |
| 20% drops each, B 50 µs behind | 3,131,207 | 0 | 0 | identical to `replay_file` |
| 1% each + 0.001% on both (control) | 157,087 | 88 | 88 | differ: 283,516 book errors at the close |

The comparison uses two 64-bit digests: one over every message delivered, in order, and
one over every stock's top of book at the close plus the live-order and error counts.

## Results: map vs sorted vector

Two level containers for one side of one book, compared on the same messages:

- **map**: `std::map<price, Level>`, ordered so that `begin()` is the best price.
- **vector**: a sorted `std::vector`, best price at the back; it scans the last 8 levels linearly (where most updates land) and binary-searches the rest.

### On a real day

`real_bench data/01302019.NASDAQ_ITCH50 all 5`: the whole day through `dispatch` into each
book, median of 5 runs, file already in the page cache.

| Variant | ns/msg | M msgs/s |
|---|---|---|
| parse only (no book) | 5.8 | 173 |
| null (order map, no levels) | 44.2 | 22.6 |
| **map** | **113.2** | **8.8** |
| **vector** | **75.0** | **13.3** |

Where the time goes (ns/msg): read + parse 5.8, order map 38.5, `std::map` levels 68.9,
**sorted-vector levels 30.8**. On real data the vector is **1.5x faster overall** and its
levels cost **2.2x less** than `std::map`'s.

Why: real books are deep. At the close, a side's median depth is 21 levels (p90 72, p99
256, max 3,143), but weighted by message count (busy stocks dominate the traffic) the
depth an average message sees is **152 levels**. A `std::map` lookup at that depth is 7–8
dependent pointer hops through nodes scattered across the heap; the vector's are mostly
a few steps from the back, through contiguous 16-byte entries.

### On generated workloads

`book_bench all all`: one stock, 10M messages (A/D/X/E), already parsed (no `dispatch`),
median of 5 runs.

| Workload | Levels per side | map | vector | null |
|---|---|---|---|---|
| realistic: adds near the mid | ~27–30 | 23.5 | 23.5 | 10.8 |
| hostile: adds uniform over ±500 ticks | ~420 | 41.8 | 27.3 | 11.3 |

The synthetic "realistic" workload was too shallow: there the two tie, which would have
suggested the container doesn't matter. Real data sits between the two workloads in depth
and behaves like the hostile one. Measuring on real data changed the conclusion.

Machine: Apple M3 Pro, 36 GB, macOS 27.2.1, Apple clang 17, Release (`-O3 -march=native`).
Single-threaded.
