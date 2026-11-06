cmake_minimum_required(VERSION 3.20)
project(lumin_trade_gateway LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(trade_gateway STATIC
  src/adapter/adapter.cpp
  src/risk/risk.cpp
  src/journal/journal.cpp
  src/core/core.cpp
)
target_include_directories(trade_gateway PUBLIC include)
target_compile_options(trade_gateway PRIVATE -Wall -Wextra -Wpedantic)

add_executable(trade_gateway_tests tests/test_gateway.cpp)
target_link_libraries(trade_gateway_tests PRIVATE trade_gateway)
enable_testing()
add_test(NAME trade_gateway_tests COMMAND trade_gateway_tests)
