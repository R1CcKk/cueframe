cmake_minimum_required(VERSION 3.24)

project(
  cueframe
  VERSION 0.1.0
  DESCRIPTION "Local-first ultra-low-latency voice-directed presentation engine"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CUEFRAME_BUILD_TESTS "Build Cueframe C++20 unit and replay tests" ON)
option(CUEFRAME_WERROR "Treat compiler warnings as errors" ON)
set(CUEFRAME_SANITIZE "" CACHE STRING "Sanitizer flags (e.g. 'address,undefined' or 'thread')")

add_library(cueframe_warnings INTERFACE)
target_compile_options(
  cueframe_warnings
  INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Woverloaded-virtual
    $<$<BOOL:${CUEFRAME_WERROR}>:-Werror>
)

if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64" AND APPLE)
  target_compile_options(cueframe_warnings INTERFACE -O3 -mcpu=apple-m2)
endif()

add_library(cueframe_sanitizers INTERFACE)
if(NOT CUEFRAME_SANITIZE STREQUAL "")
  target_compile_options(
    cueframe_sanitizers
    INTERFACE -fsanitize=${CUEFRAME_SANITIZE} -fno-omit-frame-pointer -g
  )
  target_link_options(
    cueframe_sanitizers
    INTERFACE -fsanitize=${CUEFRAME_SANITIZE}
  )
endif()

find_package(simdjson CONFIG REQUIRED)

add_library(
  cueframe_core
  STATIC
  engine/src/deck/deck_loader.cpp
  engine/src/security/security.cpp
  engine/src/nlp/matcher.cpp
  engine/src/nlp/pre_analyzer.cpp
  engine/src/state/state_machine.cpp
)

target_include_directories(
  cueframe_core
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/engine/include
)

target_link_libraries(
  cueframe_core
  PUBLIC cueframe_warnings cueframe_sanitizers
  PRIVATE simdjson::simdjson
)

add_executable(cueframe_cli engine/src/cli_main.cpp)
target_link_libraries(cueframe_cli PRIVATE cueframe_core)

if(CUEFRAME_BUILD_TESTS)
  enable_testing()

  add_executable(
    cueframe_tests
    engine/tests/test_main.cpp
    engine/tests/test_deck_loader.cpp
    engine/tests/test_spsc_ring_buffer.cpp
    engine/tests/test_security.cpp
    engine/tests/test_matcher_and_state.cpp
    engine/tests/test_pre_analyzer.cpp
  )
  target_compile_definitions(
    cueframe_tests
    PRIVATE CUEFRAME_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(cueframe_tests PRIVATE cueframe_core)

  add_test(NAME cueframe_unit_and_replay_suite COMMAND cueframe_tests)
endif()
