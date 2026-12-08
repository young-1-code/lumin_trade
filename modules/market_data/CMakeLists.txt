cmake_minimum_required(VERSION 3.22)
project(lumin_market_data LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LUMIN_COMM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm ${CMAKE_CURRENT_BINARY_DIR}/lumin_comm)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/tomlplusplus ${CMAKE_CURRENT_BINARY_DIR}/lumin_tomlplusplus)

set(FLUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/flux-log ${CMAKE_CURRENT_BINARY_DIR}/lumin_flux_log)

add_library(lumin_market_data_lib STATIC
    replay/replay_source.cpp
    bar/bar_aggregator.cpp
    bar/bar_pipeline.cpp
)
find_package(Threads REQUIRED)
add_library(lumin::market_data ALIAS lumin_market_data_lib)
target_include_directories(lumin_market_data_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)
target_link_libraries(lumin_market_data_lib PUBLIC lumin::comm Threads::Threads)
target_include_directories(lumin_market_data_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_compile_features(lumin_market_data_lib PUBLIC cxx_std_20)
target_compile_options(lumin_market_data_lib PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(lumin-market-data main.cpp)
target_link_libraries(lumin-market-data PRIVATE lumin::market_data flux lumin::tomlplusplus)
target_compile_options(lumin-market-data PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(lumin-bar-replay bar_replay.cpp)
target_link_libraries(lumin-bar-replay PRIVATE lumin::market_data)
target_compile_options(lumin-bar-replay PRIVATE -Wall -Wextra -Wpedantic -Werror)

option(LUMIN_MARKET_DATA_BUILD_TESTS "Build market data gateway replay tests" ON)
if(LUMIN_MARKET_DATA_BUILD_TESTS)
    enable_testing()
    add_executable(test_bar_aggregator tests/test_bar_aggregator.cpp)
    target_link_libraries(test_bar_aggregator PRIVATE lumin::market_data)
    target_compile_options(test_bar_aggregator PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME test_bar_aggregator COMMAND test_bar_aggregator)
    add_executable(test_market_data tests/test_market_data.cpp)
    target_link_libraries(test_market_data PRIVATE lumin::market_data)
    target_include_directories(test_market_data PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../gateway
        ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
        ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
    )
    target_compile_options(test_market_data PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME test_market_data COMMAND test_market_data
             ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/snapshots.csv
             ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/signals.jsonl
             ${CMAKE_CURRENT_SOURCE_DIR}/../../data/market_data/snapshots.csv)
endif()
