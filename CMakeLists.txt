cmake_minimum_required(VERSION 3.20)

project(tgw_rt_engine
  VERSION 0.1.0
  DESCRIPTION "Zero-allocation Modern C++20 lock-free real-time telemetry and DSP engine for TGW1"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TGW_BUILD_TESTS "Build unit and concurrency stress tests" ON)
option(TGW_BUILD_APPS "Build CLI streamer and benchmark applications" ON)
option(TGW_ENABLE_ASAN_UBSAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang)" OFF)
option(TGW_ENABLE_TSAN "Enable ThreadSanitizer (GCC/Clang)" OFF)

if(TGW_ENABLE_ASAN_UBSAN AND TGW_ENABLE_TSAN)
  message(FATAL_ERROR "TGW_ENABLE_ASAN_UBSAN and TGW_ENABLE_TSAN cannot be enabled simultaneously")
endif()

find_package(Threads REQUIRED)

add_library(tgw_warnings INTERFACE)
if(MSVC)
  target_compile_options(tgw_warnings INTERFACE
    /W4
    /WX
    /permissive-
    /wd4324
  )
else()
  target_compile_options(tgw_warnings INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Werror
  )
endif()

if(TGW_ENABLE_ASAN_UBSAN)
  if(MSVC)
    message(FATAL_ERROR "TGW_ENABLE_ASAN_UBSAN is only supported with GCC/Clang in this build")
  endif()
  target_compile_options(tgw_warnings INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(tgw_warnings INTERFACE -fsanitize=address,undefined)
elseif(TGW_ENABLE_TSAN)
  if(MSVC)
    message(FATAL_ERROR "TGW_ENABLE_TSAN is only supported with GCC/Clang in this build")
  endif()
  target_compile_options(tgw_warnings INTERFACE -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(tgw_warnings INTERFACE -fsanitize=thread)
endif()

add_library(tgw_rt STATIC
  src/wire_codec.cpp
  src/dsp_filter.cpp
  src/tcp_client.cpp
)
target_include_directories(tgw_rt PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_link_libraries(tgw_rt PUBLIC
  tgw_warnings
  Threads::Threads
)
if(WIN32)
  target_link_libraries(tgw_rt PUBLIC ws2_32)
endif()

if(TGW_BUILD_APPS)
  add_executable(tgw_streamer apps/tgw_streamer.cpp)
  target_link_libraries(tgw_streamer PRIVATE tgw_rt)

  add_executable(tgw_bench apps/tgw_bench.cpp)
  target_link_libraries(tgw_bench PRIVATE tgw_rt)
endif()

if(TGW_BUILD_TESTS)
  enable_testing()

  foreach(test_name IN ITEMS
    test_spsc_ring
    test_wire_codec
    test_dsp_filter
    test_concurrency_stress
  )
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE tgw_rt)
    add_test(NAME ${test_name} COMMAND ${test_name})
  endforeach()
endif()
