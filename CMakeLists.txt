cmake_minimum_required(VERSION 3.16)
project(l3_orderbook VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ENABLE_ASAN_UBSAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_library(l3_orderbook INTERFACE)
target_include_directories(l3_orderbook INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(MSVC)
    target_compile_options(l3_orderbook INTERFACE /W4 /WX)
else()
    target_compile_options(
        l3_orderbook INTERFACE
        -Wall -Wextra -Werror -Wpedantic -Wconversion -Wsign-conversion
    )
    if(ENABLE_ASAN_UBSAN)
        target_compile_options(
            l3_orderbook INTERFACE
            -fsanitize=address,undefined -fno-omit-frame-pointer -g
        )
        target_link_options(l3_orderbook INTERFACE -fsanitize=address,undefined)
    endif()
endif()

enable_testing()

add_executable(test_order_book tests/test_order_book.cpp)
target_link_libraries(test_order_book PRIVATE l3_orderbook)
add_test(NAME test_order_book COMMAND test_order_book)

add_executable(test_itch5 tests/test_itch5.cpp)
target_link_libraries(test_itch5 PRIVATE l3_orderbook)
add_test(NAME test_itch5 COMMAND test_itch5)

add_executable(test_differential_oracle tests/test_differential_oracle.cpp)
target_link_libraries(test_differential_oracle PRIVATE l3_orderbook)
add_test(NAME test_differential_oracle COMMAND test_differential_oracle)

add_executable(benchmark_l3 benchmarks/benchmark_l3.cpp)
target_link_libraries(benchmark_l3 PRIVATE l3_orderbook)
