cmake_minimum_required(VERSION 3.22)
project(lumin_strategy_engine LANGUAGES CXX)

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
# Redis is optional at build time. The process keeps its in-memory backend
# when hiredis is unavailable, while production builds can opt into the same
# env.toml-backed Redis state path as trade_gateway.
option(LUMIN_STRATEGY_WITH_HIREDIS "Enable the hiredis strategy snapshot backend" ON)
set(LUMIN_REDIS_CACHE_WITH_HIREDIS OFF CACHE BOOL "" FORCE)
if(LUMIN_STRATEGY_WITH_HIREDIS)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LUMIN_HIREDIS QUIET hiredis)
        if(LUMIN_HIREDIS_FOUND)
            set(LUMIN_REDIS_CACHE_WITH_HIREDIS ON CACHE BOOL "" FORCE)
        else()
            message(STATUS "hiredis not found; strategy Redis runtime disabled")
        endif()
    else()
        message(STATUS "pkg-config not found; strategy Redis runtime disabled")
    endif()
endif()
if(NOT TARGET lumin::redis_cache)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/redis_cache
                     ${CMAKE_CURRENT_BINARY_DIR}/lumin_redis_cache)
endif()

set(FLUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/flux-log
                 ${CMAKE_CURRENT_BINARY_DIR}/lumin_flux_log)

add_library(lumin_strategy_engine STATIC
    lumin/strategy_engine/executor.cpp
    lumin/strategy_engine/process.cpp
    lumin/strategy_engine/shared_transport.cpp
    lumin/strategy_engine/state_store.cpp
)
add_library(lumin::strategy_engine ALIAS lumin_strategy_engine)
target_compile_features(lumin_strategy_engine PUBLIC cxx_std_17)
target_include_directories(lumin_strategy_engine
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_link_libraries(lumin_strategy_engine PUBLIC lumin::comm lumin::redis_cache)
target_include_directories(lumin_strategy_engine PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_compile_options(lumin_strategy_engine PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(lumin-strategy-engine main.cpp)
target_link_libraries(lumin-strategy-engine PRIVATE lumin::strategy_engine flux lumin::tomlplusplus)
target_compile_options(lumin-strategy-engine PRIVATE -Wall -Wextra -Wpedantic -Werror)
if(LUMIN_REDIS_CACHE_WITH_HIREDIS)
    target_compile_definitions(lumin-strategy-engine PRIVATE LUMIN_STRATEGY_HAS_REDIS=1)
endif()

option(LUMIN_STRATEGY_BUILD_TESTS "Build algorithm strategy tests" ON)
if(LUMIN_STRATEGY_BUILD_TESTS)
    enable_testing()
    add_executable(test_strategy_engine tests/test_strategy_engine.cpp)
    target_link_libraries(test_strategy_engine PRIVATE lumin::strategy_engine)
    target_compile_options(test_strategy_engine PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME test_strategy_engine COMMAND test_strategy_engine)
endif()
