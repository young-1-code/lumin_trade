cmake_minimum_required(VERSION 3.22)
project(lumin_trade_manager LANGUAGES CXX)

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

add_library(lumin_trade_manager_core STATIC
    lumin/trade_manager/manager.cpp
    lumin/trade_manager/jobs.cpp
    lumin/trade_manager/memory_repository.cpp
    lumin/trade_manager/mysql_repository.cpp
    lumin/trade_manager/projector.cpp
    lumin/trade_manager/ipc.cpp
)
add_library(lumin::trade_manager ALIAS lumin_trade_manager_core)
target_compile_features(lumin_trade_manager_core PUBLIC cxx_std_20)
target_include_directories(lumin_trade_manager_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core
)
target_link_libraries(lumin_trade_manager_core PUBLIC lumin::comm)
target_compile_options(lumin_trade_manager_core PRIVATE -Wall -Wextra -Wpedantic)

# MySQL is a production-only adapter. Keep the core build usable on developer
# machines without mysqlclient, while making storage_mode=mysql fail clearly
# at runtime instead of silently falling back to MemoryTradeRepository.
find_path(LUMIN_TRADE_MANAGER_MYSQL_INCLUDE_DIR NAMES mysql.h PATH_SUFFIXES mysql mariadb)
find_library(LUMIN_TRADE_MANAGER_MYSQL_LIBRARY NAMES mysqlclient mariadb)
if(LUMIN_TRADE_MANAGER_MYSQL_INCLUDE_DIR AND LUMIN_TRADE_MANAGER_MYSQL_LIBRARY)
    target_compile_definitions(lumin_trade_manager_core PRIVATE LUMIN_TRADE_MANAGER_HAS_MYSQL=1)
    target_include_directories(lumin_trade_manager_core PRIVATE ${LUMIN_TRADE_MANAGER_MYSQL_INCLUDE_DIR})
    target_link_libraries(lumin_trade_manager_core PUBLIC ${LUMIN_TRADE_MANAGER_MYSQL_LIBRARY})
    message(STATUS "trade-manager MySQL repository enabled")
else()
    message(STATUS "mysqlclient not found; trade-manager MySQL repository disabled")
endif()

add_executable(lumin-trade-manager main.cpp)
target_compile_options(lumin-trade-manager PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(lumin-trade-manager PRIVATE lumin::tomlplusplus flux)

option(LUMIN_TRADE_MANAGER_BUILD_TESTS "Build trade-manager tests" ON)
option(LUMIN_TRADE_MANAGER_BUILD_MYSQL_TESTS "Build the opt-in real MySQL integration test" OFF)
if(LUMIN_TRADE_MANAGER_BUILD_TESTS)
    enable_testing()
endif()

# gRPC/MySQL are optional adapters. The core and self-check intentionally do not
# require either client library so that the module can be built on a clean host.
find_package(Protobuf CONFIG QUIET)
find_package(gRPC CONFIG QUIET)
if(Protobuf_FOUND AND gRPC_FOUND AND TARGET protobuf::protoc AND TARGET gRPC::grpc_cpp_plugin)
    set(LUMIN_TRADE_MANAGER_PROTO ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm/proto/trading.proto)
    set(LUMIN_TRADE_MANAGER_PROTO_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
    file(MAKE_DIRECTORY ${LUMIN_TRADE_MANAGER_PROTO_DIR})
    add_custom_command(
        OUTPUT ${LUMIN_TRADE_MANAGER_PROTO_DIR}/trading.pb.cc
               ${LUMIN_TRADE_MANAGER_PROTO_DIR}/trading.pb.h
               ${LUMIN_TRADE_MANAGER_PROTO_DIR}/trading.grpc.pb.cc
               ${LUMIN_TRADE_MANAGER_PROTO_DIR}/trading.grpc.pb.h
        COMMAND protobuf::protoc
        ARGS --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm/proto
             --cpp_out=${LUMIN_TRADE_MANAGER_PROTO_DIR}
             --grpc_out=${LUMIN_TRADE_MANAGER_PROTO_DIR}
             --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
             trading.proto
        DEPENDS ${LUMIN_TRADE_MANAGER_PROTO} protobuf::protoc gRPC::grpc_cpp_plugin
        VERBATIM)
    add_library(lumin_trade_manager_proto STATIC
        ${LUMIN_TRADE_MANAGER_PROTO_DIR}/trading.pb.cc
        ${LUMIN_TRADE_MANAGER_PROTO_DIR}/trading.grpc.pb.cc)
    target_include_directories(lumin_trade_manager_proto PUBLIC ${LUMIN_TRADE_MANAGER_PROTO_DIR})
    target_link_libraries(lumin_trade_manager_proto PUBLIC gRPC::grpc++ protobuf::libprotobuf)
    target_compile_features(lumin_trade_manager_proto PUBLIC cxx_std_20)
    add_library(lumin_trade_manager_grpc STATIC lumin/trade_manager/grpc_service.cpp)
    target_include_directories(lumin_trade_manager_grpc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${LUMIN_TRADE_MANAGER_PROTO_DIR})
    target_link_libraries(lumin_trade_manager_grpc PUBLIC
        lumin::trade_manager
        lumin_trade_manager_proto)
    target_compile_features(lumin_trade_manager_grpc PUBLIC cxx_std_20)
    target_compile_options(lumin_trade_manager_grpc PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(lumin-trade-manager PRIVATE lumin_trade_manager_grpc)
    target_compile_definitions(lumin-trade-manager PRIVATE LUMIN_TRADE_MANAGER_HAS_GRPC=1)
    if(LUMIN_TRADE_MANAGER_BUILD_TESTS)
        add_executable(test_trade_manager_grpc tests/test_trade_manager_grpc.cpp)
        target_include_directories(test_trade_manager_grpc PRIVATE ${LUMIN_TRADE_MANAGER_PROTO_DIR})
        target_link_libraries(test_trade_manager_grpc PRIVATE lumin_trade_manager_grpc)
        target_compile_options(test_trade_manager_grpc PRIVATE -Wall -Wextra -Wpedantic)
        add_test(NAME test_trade_manager_grpc COMMAND test_trade_manager_grpc)
    endif()
else()
    message(STATUS "gRPC C++ runtime not found; trade-manager core builds without generated bindings")
    target_link_libraries(lumin-trade-manager PRIVATE lumin::trade_manager)
endif()

if(LUMIN_TRADE_MANAGER_BUILD_TESTS)
    add_executable(test_trade_manager tests/test_trade_manager.cpp)
    target_link_libraries(test_trade_manager PRIVATE lumin::trade_manager)
    target_compile_options(test_trade_manager PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_trade_manager COMMAND test_trade_manager)

    add_executable(test_trade_manager_jobs tests/test_trade_manager_jobs.cpp)
    target_link_libraries(test_trade_manager_jobs PRIVATE lumin::trade_manager)
    target_compile_options(test_trade_manager_jobs PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_trade_manager_jobs COMMAND test_trade_manager_jobs)

    add_test(NAME trade_manager_self_check COMMAND lumin-trade-manager --self-check)
endif()

if(LUMIN_TRADE_MANAGER_BUILD_MYSQL_TESTS AND LUMIN_TRADE_MANAGER_MYSQL_INCLUDE_DIR AND
   LUMIN_TRADE_MANAGER_MYSQL_LIBRARY)
    add_executable(test_trade_manager_mysql tests/test_trade_manager_mysql.cpp)
    target_link_libraries(test_trade_manager_mysql PRIVATE lumin::trade_manager)
    target_compile_options(test_trade_manager_mysql PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_trade_manager_mysql COMMAND test_trade_manager_mysql)
    set_tests_properties(test_trade_manager_mysql PROPERTIES SKIP_RETURN_CODE 77)
elseif(LUMIN_TRADE_MANAGER_BUILD_MYSQL_TESTS)
    message(WARNING "LUMIN_TRADE_MANAGER_BUILD_MYSQL_TESTS requested but mysqlclient was not found")
endif()
