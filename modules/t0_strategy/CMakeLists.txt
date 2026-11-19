cmake_minimum_required(VERSION 3.22)
project(lumin_t0_strategy LANGUAGES CXX)

# flux-log uses C++20 facilities (std::format and std::source_location).
# Keep the standalone T0 project on the same language level as the other
# process targets so its executable can use the shared logger directly.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT TARGET lumin::comm)
    set(LUMIN_COMM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm
                     ${CMAKE_CURRENT_BINARY_DIR}/lumin_comm)
endif()
if(NOT TARGET lumin::tomlplusplus)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/tomlplusplus
                     ${CMAKE_CURRENT_BINARY_DIR}/lumin_tomlplusplus)
endif()

set(FLUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/flux-log
                 ${CMAKE_CURRENT_BINARY_DIR}/lumin_flux_log)

add_library(lumin_t0_strategy STATIC
    src/grid.cpp
    src/intent_guard.cpp
    src/process.cpp
    src/runtime.cpp
    src/shared_transport.cpp
    src/t0_instance.cpp
    src/wire_adapter.cpp
)
add_library(lumin::t0_strategy ALIAS lumin_t0_strategy)
target_compile_features(lumin_t0_strategy PUBLIC cxx_std_17)
target_include_directories(lumin_t0_strategy
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_link_libraries(lumin_t0_strategy PUBLIC lumin::comm)
target_compile_options(lumin_t0_strategy PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(lumin_t0_strategy_process
    src/main.cpp
)
target_compile_features(lumin_t0_strategy_process PRIVATE cxx_std_20)
target_link_libraries(lumin_t0_strategy_process PRIVATE lumin::t0_strategy lumin::tomlplusplus flux)
target_compile_options(lumin_t0_strategy_process PRIVATE -Wall -Wextra -Wpedantic -Werror)

option(LUMIN_T0_BUILD_TESTS "Build T0 strategy tests" ON)
if(LUMIN_T0_BUILD_TESTS)
    enable_testing()
    add_executable(test_t0_strategy tests/test_t0_strategy.cpp)
    target_link_libraries(test_t0_strategy PRIVATE lumin::t0_strategy)
    target_compile_options(test_t0_strategy PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME test_t0_strategy COMMAND test_t0_strategy)
endif()
