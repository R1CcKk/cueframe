cmake_minimum_required(VERSION 3.24)

if(APPLE)
  if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS deployment target")
  endif()
  project(
    cueframe
    VERSION 0.3.0
    DESCRIPTION "Local-first ultra-low-latency voice-directed presentation engine"
    LANGUAGES C CXX OBJC OBJCXX
  )
  set(CMAKE_OBJCXX_STANDARD 20)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
  set(CMAKE_OBJCXX_EXTENSIONS OFF)
else()
  project(
    cueframe
    VERSION 0.3.0
    DESCRIPTION "Local-first ultra-low-latency voice-directed presentation engine"
    LANGUAGES C CXX
  )
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CUEFRAME_BUILD_TESTS "Build Cueframe C++20 unit and replay tests" ON)
option(CUEFRAME_WERROR "Treat compiler warnings as errors" ON)
option(
  CUEFRAME_STANDALONE_STATIC
  "Build simdjson + whisper.cpp/ggml statically from source for universal macOS 13+ M1-M5+ distribution"
  OFF
)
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
    $<$<COMPILE_LANGUAGE:CXX>:-Wold-style-cast>
    -Woverloaded-virtual
    $<$<BOOL:${CUEFRAME_WERROR}>:-Werror>
)

if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64" AND APPLE)
  target_compile_options(cueframe_warnings INTERFACE -O3 -mcpu=apple-m1)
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

find_package(ZLIB REQUIRED)

set(CUEFRAME_ENABLE_WHISPER OFF)
if(CUEFRAME_STANDALONE_STATIC)
  include(FetchContent)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  if(APPLE AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
    # Compile every static dependency (simdjson, ggml, whisper) with universal M1-M5+ ISA & macOS 13.0+
    add_compile_options(-mcpu=apple-m1)
  endif()

  set(SIMDJSON_DEVELOPER_MODE OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG v4.6.11
    GIT_SHALLOW TRUE
    SYSTEM
  )

  set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  set(GGML_BACKEND_DL OFF CACHE BOOL "" FORCE)
  set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
  set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
  if(APPLE)
    set(GGML_METAL ON CACHE BOOL "" FORCE)
    set(GGML_METAL_EMBED_LIBRARY ON CACHE BOOL "" FORCE)
    set(GGML_BLAS ON CACHE BOOL "" FORCE)
  endif()
  FetchContent_Declare(
    whisper_cpp
    GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
    GIT_TAG v1.9.6
    GIT_SHALLOW TRUE
    SYSTEM
  )

  FetchContent_MakeAvailable(simdjson whisper_cpp)
  set(CUEFRAME_ENABLE_WHISPER ON)
  set(WHISPER_VERSION "1.9.6-static")
else()
  find_package(simdjson CONFIG REQUIRED)
  find_package(
    whisper
    CONFIG
    QUIET
    HINTS
      /opt/homebrew/opt/whisper.cpp/lib/cmake
      /opt/homebrew/lib/cmake
      /usr/local/opt/whisper.cpp/lib/cmake
  )
  if(whisper_FOUND)
    set(CUEFRAME_ENABLE_WHISPER ON)
  endif()
endif()

set(
  CUEFRAME_CORE_SOURCES
  engine/src/asr/transcript_buffer.cpp
  engine/src/asr/whisper_asr.cpp
  engine/src/audio/speaker_verifier.cpp
  engine/src/audio/vad_gate.cpp
  engine/src/audio/wav_reader.cpp
  engine/src/common/zip_reader.cpp
  engine/src/deck/cfm_archive.cpp
  engine/src/deck/deck_loader.cpp
  engine/src/import/pptx_converter.cpp
  engine/src/import/slide_importer.cpp
  engine/src/ipc/local_bridge_server.cpp
  engine/src/ipc/studio_api.cpp
  engine/src/security/security.cpp
  engine/src/nlp/matcher.cpp
  engine/src/nlp/pre_analyzer.cpp
  engine/src/nlp/voice_profile.cpp
  engine/src/state/slide_navigator.cpp
  engine/src/state/state_machine.cpp
)

if(APPLE)
  list(
    APPEND CUEFRAME_CORE_SOURCES
    engine/src/audio/coreaudio_capture.cpp
    engine/src/asr/apple_speech_asr.mm
    engine/src/import/pdf_vision_analyzer.mm
  )
  set_source_files_properties(
    engine/src/asr/apple_speech_asr.mm
    engine/src/import/pdf_vision_analyzer.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc"
  )
endif()

add_library(cueframe_core STATIC ${CUEFRAME_CORE_SOURCES})

target_include_directories(
  cueframe_core
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/engine/include
)

target_link_libraries(
  cueframe_core
  PUBLIC cueframe_warnings cueframe_sanitizers
  PRIVATE simdjson::simdjson ZLIB::ZLIB
)

if(CUEFRAME_ENABLE_WHISPER)
  message(STATUS "Cueframe: Whisper.cpp Metal GPU backend ENABLED (${WHISPER_VERSION})")
  target_compile_definitions(cueframe_core PRIVATE CUEFRAME_HAS_WHISPER=1)
  if(DEFINED WHISPER_INCLUDE_DIR AND NOT WHISPER_INCLUDE_DIR STREQUAL "")
    target_include_directories(cueframe_core SYSTEM PRIVATE ${WHISPER_INCLUDE_DIR})
  endif()
  target_link_libraries(cueframe_core PRIVATE whisper)
else()
  message(STATUS "Cueframe: Whisper.cpp not found (Apple Neural Engine ASR active; run scripts/setup_whisper_m2.sh for Whisper)")
endif()

if(APPLE)
  target_link_libraries(
    cueframe_core
    PRIVATE
      "-framework AudioToolbox"
      "-framework CoreAudio"
      "-framework CoreFoundation"
      "-framework Foundation"
      "-framework AVFoundation"
      "-framework Speech"
      "-framework CoreGraphics"
      "-framework ImageIO"
      "-framework PDFKit"
      "-framework UniformTypeIdentifiers"
      "-framework Vision"
  )
endif()

add_executable(cueframe_cli engine/src/cli_main.cpp)
target_compile_definitions(
  cueframe_cli
  PRIVATE
    CUEFRAME_DEFAULT_UI_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ui"
    CUEFRAME_DEFAULT_WHISPER_MODEL="${CMAKE_CURRENT_SOURCE_DIR}/models/ggml-base.bin"
)
target_link_libraries(cueframe_cli PRIVATE cueframe_core)

if(APPLE)
  set(CUEFRAME_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/app/macos/Cueframe.icns")
  set_source_files_properties(
    ${CUEFRAME_APP_ICON}
    PROPERTIES MACOSX_PACKAGE_LOCATION "Resources"
  )
  add_executable(Cueframe MACOSX_BUNDLE app/macos/cueframe_app.mm ${CUEFRAME_APP_ICON})
  set_source_files_properties(
    app/macos/cueframe_app.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc"
  )
  set_target_properties(
    Cueframe
    PROPERTIES
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/app/macos/Info.plist.in"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
      MACOSX_BUNDLE_BUNDLE_VERSION "4"
  )
  target_compile_definitions(
    Cueframe
    PRIVATE
      CUEFRAME_DEFAULT_UI_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ui"
      CUEFRAME_DEFAULT_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples"
      CUEFRAME_DEFAULT_WHISPER_MODEL="${CMAKE_CURRENT_SOURCE_DIR}/models/ggml-base.bin"
  )
  target_link_libraries(
    Cueframe
    PRIVATE
      cueframe_warnings
      "-framework Cocoa"
      "-framework WebKit"
      "-framework UniformTypeIdentifiers"
  )
  add_dependencies(Cueframe cueframe_cli)
endif()

if(CUEFRAME_BUILD_TESTS)
  enable_testing()

  add_executable(
    cueframe_tests
    engine/tests/test_main.cpp
    engine/tests/test_local_bridge_server.cpp
    engine/tests/test_audio_and_asr_pipeline.cpp
    engine/tests/test_importers.cpp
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
