# Architecture

How a packet becomes an order-book update, and the structures behind it. The diagrams
are Mermaid (GitHub renders them).

## 1. Overview

Two ways in, one way through. The **reference path** replays Nasdaq's file directly. The
**live path** replays the same day as MoldUDP64 packets on two simulated lossy lines.
Both feed the same `dispatch` and `BookBuilder`, so their results can be compared digest
for digest.

```mermaid
flowchart LR
    FILE[("Nasdaq ITCH file<br/>11.25 GB, 368M messages")]

    subgraph prep["Preparation (itch_to_pcap)"]
        PACK["mold::Packer<br/>messages into ≤1472-byte payloads"]
        PW["net::PcapWriter<br/>Ethernet / IPv4 / UDP"]
    end
    PCAP[("pcap<br/>7.8M packets")]

    subgraph live["Live path (ab_replay, latency_bench)"]
        RD["net::walk_pcap"]
        AB["feed::AbLines<br/>lines A and B: drops, skew, line rate"]
        SEQ["feed::Sequencer<br/>A/B arbiter"]
        WM["walk_messages<br/>Mold packet into messages"]
    end

    subgraph ref["Reference path (replay_file, real_bench)"]
        MF["common::MappedFile<br/>mmap"]
        WR["walk_records<br/>length-prefixed records"]
    end

    DISP["itch::dispatch<br/>switch on type, parse"]
    BOOK["book::BookBuilder<br/>order map + price levels"]
    DR["feed::DayRecorder<br/>digests, close snapshot"]

    FILE --> PACK --> PW --> PCAP
    PCAP --> RD --> AB --> SEQ --> WM --> DISP
    FILE --> MF --> WR --> DISP
    DISP --> BOOK
    DISP -.-> DR
    BOOK -.-> DR
```

There is no socket: the "live" packets come from a pcap, and `AbLines` decides which
line delivers each one and when. Everything after `AbLines` is what a live handler runs.

## 2. A/B arbitration

Each packet is sent on both lines. The `Sequencer` keeps one expected sequence number
and decides, per packet:

| Packet's first sequence | Decision |
|---|---|
| = expected | **process** its messages, then **drain** any held packets that are now in order |
| < expected (already seen, e.g. the copy from the other line) | **drop**, or process only its new tail if it overlaps |
| > expected (something before it is missing) | **hold** it, and start the gap clock |

A hole is given up on (`on_gap`, then skip ahead) after `gap_timeout` (100 µs) or when
more than `max_held` (64) packets are held.

```mermaid
sequenceDiagram
    participant A as Line A
    participant B as Line B
    participant S as Sequencer
    participant D as dispatch + book

    Note over S: expected = 1
    A->>S: packet seq 1 (47 msgs)
    S->>D: process 1..47
    Note over S: expected = 48
    Note over A: packet seq 48 lost on A
    A->>S: packet seq 95
    S->>S: hold (95 > 48), start gap clock
    B->>S: packet seq 1 (late copy)
    S->>S: drop (already processed)
    B->>S: packet seq 48
    S->>D: process 48..94
    S->>D: drain held 95..141
    Note over S: expected = 142, hole filled within 100 µs, no gap
```

If the hole isn't filled in time (lost on both lines), the `Sequencer` reports the gap
and skips to the first held packet; the book then misses those messages, which the
control run in the README shows as book errors.

## 3. The order book

One `BookBuilder` holds every stock. Messages that change an order (execute, cancel,
delete, replace) carry only the order reference, so a single order map, keyed by that
reference, finds the order; the order's `locate` (the stock's number for the day) picks
the book.

```mermaid
flowchart TB
    BB["BookBuilder (one per run)"]
    RM["orders_ : RefMap of Order<br/>open addressing, 4M slots, ≤ 50% full<br/>order ref → locate, side, price, shares"]
    BV["books_ : vector of Book, 65,536 entries<br/>indexed by locate (a uint16)"]
    BK["Book for one stock"]
    BIDS["bids : VectorLevels<br/>ascending, best (highest) at back()"]
    ASKS["asks : VectorLevels<br/>descending, best (lowest) at back()"]

    BB --> RM
    BB --> BV
    BV -- "books_[locate]" --> BK
    BK --> BIDS
    BK --> ASKS
    RM -. "order.locate" .-> BV
```

The levels container is a template parameter: `VectorLevels` (a sorted vector) for
`VectorBookBuilder`, `MapLevels` (`std::map`) for `BookBuilder`, and `NullLevels` for
measuring the order map alone.

### One message, end to end

```mermaid
flowchart LR
    M["D: delete<br/>ref 1001"] --> F["orders_.find(1001)"]
    F --> O["Order: locate 42, Buy,<br/>150.00, 100 shares"]
    O --> L["books_[42].bids<br/>.remove(150.00, 100)"]
    L --> E["orders_.erase(1001)"]
```

An add does the reverse: `orders_.insert(ref, order)`, then
`books_[locate].<side>.add(price, shares)`.

### Sorted-vector levels

Most activity is within a few levels of the best price, so the best is kept at the
**back**: a lookup walks back over at most the last 8 entries and binary-searches the rest
only if the price is deeper. An insert at the found position keeps the vector sorted, and
shifts only the entries after it, usually none or one.

```
bids (ascending)    [ 99 | 100 | 101 | 102 | 103 ]  ← best = back()
                                         ▲
add 101.50: walk back 103, 102, stop at 101 → insert here → [ 99 | 100 | 101 | 101.50 | 102 | 103 ]
```

## 4. Programs and what they exercise

```mermaid
flowchart LR
    subgraph tools["Programs"]
        RF["replay_file"]
        IP["itch_to_pcap"]
        AR["ab_replay"]
        RB["real_bench"]
        LB["latency_bench"]
        BBN["book_bench"]
    end
    REF["reference path"]
    LIVE["live path"]
    BOOKC["BookBuilder"]
    GEN["generated messages"]

    RF --> REF
    RB --> REF
    IP --> PCAPF[("pcap")]
    AR --> LIVE
    LB --> LIVE
    BBN --> GEN
    REF --> BOOKC
    LIVE --> BOOKC
    GEN --> BOOKC
```

| Program | Measures |
|---|---|
| `replay_file` | correctness on the real day: counts, phases, top of book at the close, digests |
| `ab_replay` | the live path under loss: gaps, and digests compared with `replay_file` |
| `real_bench` | throughput (ns per message), split into parse, order map and levels |
| `latency_bench` | per-packet processing time percentiles, one line, no loss |
| `book_bench` | map vs vector on generated workloads (shallow and deep books) |

## Source layout

| Directory | Contents |
|---|---|
| `include/mold/` | MoldUDP64 header, sequence tracking, packer |
| `include/feed/` | packet walker, `Sequencer`, file record walker, `AbLines`, `DayRecorder` |
| `include/itch/` | message layouts and parsers, `dispatch`, symbol table |
| `include/book/` | `RefMap`, `BookBuilder`, level containers (vector, map, null) |
| `include/net/` | pcap writer and reader |
| `include/common/` | `MappedFile`, byte reader and writer, `LatencyHistogram` |
| `src/`, `bench/`, `tests/` | programs, benchmarks, unit tests |
