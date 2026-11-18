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

set(FLUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/flux-log
                 ${CMAKE_CURRENT_BINARY_DIR}/lumin_flux_log)

add_library(lumin_strategy_engine STATIC
    src/executor.cpp
    src/process.cpp
    src/shared_transport.cpp
)
add_library(lumin::strategy_engine ALIAS lumin_strategy_engine)
target_compile_features(lumin_strategy_engine PUBLIC cxx_std_17)
target_include_directories(lumin_strategy_engine
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_link_libraries(lumin_strategy_engine PUBLIC lumin::comm)
target_include_directories(lumin_strategy_engine PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_compile_options(lumin_strategy_engine PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(lumin-strategy-engine src/main.cpp)
target_link_libraries(lumin-strategy-engine PRIVATE lumin::strategy_engine flux lumin::tomlplusplus)
target_compile_options(lumin-strategy-engine PRIVATE -Wall -Wextra -Wpedantic -Werror)

option(LUMIN_STRATEGY_BUILD_TESTS "Build algorithm strategy tests" ON)
if(LUMIN_STRATEGY_BUILD_TESTS)
    enable_testing()
    add_executable(test_strategy_engine tests/test_strategy_engine.cpp)
    target_link_libraries(test_strategy_engine PRIVATE lumin::strategy_engine)
    target_compile_options(test_strategy_engine PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME test_strategy_engine COMMAND test_strategy_engine)
endif()
