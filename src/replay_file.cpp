// Replays a Nasdaq historical ITCH 5.0 file through the book builder and reports what it saw.
// The file is a plain stream of [2-byte length][ITCH message] records (no MoldUDP64 packets).
// Its digests are the reference that ab_replay (the same day as a pcap, through two
// lossy lines and the arbiter) must reproduce exactly.
//
// usage: replay_file <file> [SYMBOL ...]     e.g. replay_file data/slice_500MB.bin AAPL MSFT

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "book/book_builder.hpp"
#include "common/mapped_file.hpp"
#include "feed/day_recorder.hpp"
#include "feed/file_records.hpp"
#include "itch/dispatch.hpp"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <itch-file> [SYMBOL ...]\n", argv[0]);
        return 2;
    }
    const std::filesystem::path path = argv[1];

    try {
        const common::MappedFile file(path);

        book::VectorBookBuilder book(1 << 21);   // 4M slots; grows if a day needs more
        feed::DayRecorder recorder(book, std::vector<std::string>(argv + 2, argv + argc));

        const auto start = std::chrono::steady_clock::now();
        const feed::WalkResult walk = feed::walk_records(file.bytes(), [&](std::span<const std::byte> msg) {
            itch::dispatch(msg, book);
            recorder.on_message(msg);
        });
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

        const double records = static_cast<double>(walk.records);
        std::printf("%s: %zu bytes\n", path.c_str(), file.size());
        std::printf("  %llu records in %.3f s: %.2f M msgs/s, %.1f ns/msg, %.0f MB/s\n",
                    static_cast<unsigned long long>(walk.records), secs, records / secs / 1e6,
                    secs * 1e9 / records, static_cast<double>(file.size()) / secs / 1e6);
        if (walk.truncated)
            std::printf("  truncated: last %zu bytes (from offset %zu) aren't a whole record\n",
                        file.size() - walk.used, walk.used);

        feed::print_day(recorder, book);
    } catch (const std::system_error& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
