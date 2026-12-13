cmake_minimum_required(VERSION 3.16)
project(itch-feed-handler CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)           # strict -std=c++20, not gnu++20
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # build/compile_commands.json for editor tooling

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

add_executable(itch-feed-handler src/main.cpp)
target_include_directories(itch-feed-handler PRIVATE include)
target_compile_options(itch-feed-handler PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Debug>:-O0 -g -fsanitize=address,undefined>
  $<$<CONFIG:Release>:-O3 -march=native>
)
target_link_options(itch-feed-handler PRIVATE
  $<$<CONFIG:Debug>:-fsanitize=address,undefined>
)

# Replays a Nasdaq historical ITCH file (data/*.bin) through the book builder.
add_executable(replay_file src/replay_file.cpp)
target_include_directories(replay_file PRIVATE include)
target_compile_options(replay_file PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# Converts a Nasdaq historical ITCH file into a pcap of MoldUDP64 packets.
add_executable(itch_to_pcap src/itch_to_pcap.cpp)
target_include_directories(itch_to_pcap PRIVATE include)
target_compile_options(itch_to_pcap PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# Step 5: a pcap through two simulated lossy lines, the A/B arbiter and the book builder.
add_executable(ab_replay src/ab_replay.cpp)
target_include_directories(ab_replay PRIVATE include)
target_compile_options(ab_replay PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# Replays a pcap onto two UDP multicast groups (lines A and B), paced by capture time.
add_executable(mcast_sender src/mcast_sender.cpp)
target_include_directories(mcast_sender PRIVATE include)
target_compile_options(mcast_sender PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# Receives the two multicast lines, arbitrates them and builds the book: the live ab_replay.
add_executable(mcast_receiver src/mcast_receiver.cpp)
target_include_directories(mcast_receiver PRIVATE include)
target_compile_options(mcast_receiver PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# Benchmark: never sanitized; only meaningful in a Release build.
add_executable(book_bench bench/book_bench.cpp)
target_include_directories(book_bench PRIVATE include)
target_compile_options(book_bench PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# The same comparison on a real Nasdaq day (data/*.NASDAQ_ITCH50).
add_executable(real_bench bench/real_bench.cpp)
target_include_directories(real_bench PRIVATE include)
target_compile_options(real_bench PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

# Per-packet latency percentiles on a real day's pcap.
add_executable(latency_bench bench/latency_bench.cpp)
target_include_directories(latency_bench PRIVATE include)
target_compile_options(latency_bench PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -march=native>
)

enable_testing()

function(add_unit_test name)
  add_executable(${name} tests/${name}.cpp)
  target_include_directories(${name} PRIVATE include)
  target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

add_unit_test(sequence_tracker_test)
add_unit_test(replay_test)
add_unit_test(messages_test)
add_unit_test(symbol_table_test)
add_unit_test(dispatch_test)
add_unit_test(book_builder_test)
add_unit_test(ref_map_test)
add_unit_test(packer_test)
add_unit_test(pcap_writer_test)
add_unit_test(pcap_reader_test)
add_unit_test(ab_lines_test)
add_unit_test(histogram_test)