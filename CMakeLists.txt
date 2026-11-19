cmake_minimum_required(VERSION 3.16)
project(itch-feed-handler CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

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

enable_testing()

add_executable(sequence_tracker_test tests/sequence_tracker_test.cpp)
target_include_directories(sequence_tracker_test PRIVATE include)
target_compile_options(sequence_tracker_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME sequence_tracker_test COMMAND sequence_tracker_test)