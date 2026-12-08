cmake_minimum_required(VERSION 3.22)
project(lumin_gateway LANGUAGES CXX)

# 全工程 C++20(禁 gnu 扩展),满足 flux-log 的 std::format/source_location 依赖
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# comm 是已定版契约模块(自带 LUMIN_COMM_BUILD_TESTS, 默认 ON): 先关掉它的
# 自带测试再引入, 避免 comm 的测试目标混进 gateway 构建树; 二进制目录名固定
# lumin_comm, 不依赖默认命名
set(LUMIN_COMM_BUILD_TESTS OFF)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm lumin_comm)

# All process diagnostics use the shared asynchronous flux-log backend.
set(FLUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(FLUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/flux-log lumin_flux_log)

# 三告警旗只作用于 gateway 自身: 目录级编译选项只影响其后创建的目标/子目录,
# 放在 add_subdirectory(lumin_comm) 之后, 不给契约模块的构建口径加码
add_compile_options(-Wall -Wextra -Wpedantic)

option(LUMIN_GATEWAY_BUILD_TESTS "构建 lumin_gateway 自带测试" ON)
option(LUMIN_GATEWAY_WITH_LDP "Build the real LDP stock adapter" OFF)
option(LUMIN_GATEWAY_WITH_CTP "Build the real CTP futures adapter" OFF)
set(LUMIN_LDP_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/sdk_source/stock/LDP_Secu3.0-APIV202401-00-007" CACHE PATH "LDP SDK root")
set(LUMIN_CTP_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/sdk_source/futures/CTP_V3.7.0_Prod" CACHE PATH "CTP SDK root")

# Prefer the existing hiredis-backed client when the host provides it. The
# gateway still builds in environments without hiredis; those builds keep the
# in-memory test backend and can be switched to Redis after installing hiredis.
option(LUMIN_GATEWAY_WITH_HIREDIS "Enable the hiredis Redis state backend when available" ON)
set(LUMIN_REDIS_CACHE_WITH_HIREDIS OFF CACHE BOOL "" FORCE)
if(LUMIN_GATEWAY_WITH_HIREDIS)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LUMIN_HIREDIS QUIET hiredis)
        if(LUMIN_HIREDIS_FOUND)
            set(LUMIN_REDIS_CACHE_WITH_HIREDIS ON CACHE BOOL "" FORCE)
        else()
            message(STATUS "hiredis not found; Redis runtime backend disabled")
        endif()
    else()
        message(STATUS "pkg-config not found; Redis runtime backend disabled")
    endif()
endif()

# gateway 公共库 header-only: include 根 = modules/, 头文件一律以
# "gateway/common/xxx.h" 引用(与 comm 模块 "comm/xxx.h" 同一上移一级风格)
add_library(lumin_gw_common INTERFACE)
add_library(lumin::gw ALIAS lumin_gw_common)
target_include_directories(lumin_gw_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(lumin_gw_common INTERFACE cxx_std_17)

# 公共头直接引用 comm 契约头(boot.h 已用 "comm/codec/time.h"): 把依赖挂
# INTERFACE 上, 消费方只链 lumin::gw 即自包含, 不必记住双库清单
target_link_libraries(lumin_gw_common INTERFACE lumin_comm flux)

# byte_channel 只读依赖(独立仓库, 绝不修改): channel.hpp/spsc_channel.hpp/
# mem_region.hpp 在 core/ipc 下, 而其内部 #include "channel_comm.h" 的解析根
# 在 core/ —— 两个 include 根都挂 INTERFACE, 后续 frame_publisher/subscriber
# 头直接可用, 测试亦然
target_include_directories(lumin_gw_common INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core/ipc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/byte_channel/core)

# 双进程入口(运维口径命名):trade_gateway 建 reports/fanout,
# query_gateway 只读 fanout。App 逻辑已由 tests 内的 T4/T5 用例覆盖,
# 这里只做进程接线;--self-check 作为冒烟用例注册。
add_executable(lumin-trade-gw trade_gateway/main.cpp)
target_link_libraries(lumin-trade-gw PRIVATE lumin::gw lumin_trade_core lumin::tomlplusplus)
target_compile_options(lumin-trade-gw PRIVATE -Wall -Wextra -Wpedantic)
if(LUMIN_REDIS_CACHE_WITH_HIREDIS)
    target_compile_definitions(lumin-trade-gw PRIVATE LUMIN_GATEWAY_HAS_REDIS=1)
endif()

add_executable(lumin-query-gw query_gateway/main.cpp)
target_link_libraries(lumin-query-gw PRIVATE lumin::gw lumin::tomlplusplus)
target_compile_options(lumin-query-gw PRIVATE -Wall -Wextra -Wpedantic)

# Redis 封装由工程内 modules/comm_base/redis_cache 提供；网关状态镜像只依赖其
# Client/RedisCache 抽象，不把 hiredis 直接带入业务层。
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/redis_cache lumin_redis_cache)

# 配置读取统一走 comm_base 的 toml++。网关作为子目录引入时关掉它自带的测试。
set(LUMIN_CONFIG_BUILD_TESTS OFF)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/tomlplusplus lumin_tomlplusplus)

# trade_gateway 业务内核(第一阶段): 领域模型/订单状态机/Redis 状态镜像/基础风控。
# 通道平面由上层 App 接线；业务桥接已经由 trade_gateway/child_bridge.h 接入，
# 这里仍保持业务库可独立编译和测试。
add_subdirectory(trade_gateway/business)

if(LUMIN_GATEWAY_WITH_LDP)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "LDP SDK integration requires a Linux build host")
    endif()
    if(NOT EXISTS "${LUMIN_LDP_SDK_ROOT}/include/HSSecuTradeApi.h")
        message(FATAL_ERROR "LDP SDK headers not found under ${LUMIN_LDP_SDK_ROOT}")
    endif()
    set(LUMIN_LDP_LIB_ROOT "${LUMIN_LDP_SDK_ROOT}/other/03API/c++/lib/linux.x64")
    foreach(LUMIN_LDP_LIB HSSecuTradeApi ldptcpsdk t2sdk)
        if(NOT EXISTS "${LUMIN_LDP_LIB_ROOT}/lib${LUMIN_LDP_LIB}.so")
            message(FATAL_ERROR "LDP SDK library lib${LUMIN_LDP_LIB}.so not found under ${LUMIN_LDP_LIB_ROOT}")
        endif()
        add_library(lumin_ldp_${LUMIN_LDP_LIB} SHARED IMPORTED GLOBAL)
        set_target_properties(lumin_ldp_${LUMIN_LDP_LIB} PROPERTIES
            IMPORTED_LOCATION "${LUMIN_LDP_LIB_ROOT}/lib${LUMIN_LDP_LIB}.so")
    endforeach()
    find_package(Threads REQUIRED)
    add_library(lumin_gateway_ldp STATIC
        trade_gateway/business/trade_gateway/business/stock/ldp/ldp.cpp)
    target_include_directories(lumin_gateway_ldp PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/trade_gateway/business
        ${LUMIN_LDP_SDK_ROOT}/include)
    target_link_libraries(lumin_gateway_ldp PUBLIC
        lumin_trade_core
        lumin_ldp_HSSecuTradeApi
        lumin_ldp_ldptcpsdk
        lumin_ldp_t2sdk
        Threads::Threads
        ${CMAKE_DL_LIBS})
    target_compile_definitions(lumin_gateway_ldp PRIVATE LUMIN_GATEWAY_WITH_LDP=1)
    target_compile_options(lumin_gateway_ldp PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(lumin-trade-gw PRIVATE lumin_gateway_ldp)
    set_property(TARGET lumin-trade-gw APPEND PROPERTY BUILD_RPATH "${LUMIN_LDP_LIB_ROOT}")
    set_property(TARGET lumin-trade-gw APPEND PROPERTY INSTALL_RPATH "${LUMIN_LDP_LIB_ROOT}")
    target_compile_definitions(lumin-trade-gw PRIVATE LUMIN_GATEWAY_WITH_LDP=1)
endif()

if(LUMIN_GATEWAY_WITH_CTP)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "CTP SDK integration requires a Linux build host")
    endif()
    if(NOT EXISTS "${LUMIN_CTP_SDK_ROOT}/include/ThostFtdcTraderApi.h")
        message(FATAL_ERROR "CTP SDK headers not found under ${LUMIN_CTP_SDK_ROOT}")
    endif()
    if(NOT EXISTS "${LUMIN_CTP_SDK_ROOT}/lib/libthosttraderapi_se.so")
        message(FATAL_ERROR "CTP SDK library libthosttraderapi_se.so not found under ${LUMIN_CTP_SDK_ROOT}/lib")
    endif()
    add_library(lumin_ctp_sdk SHARED IMPORTED GLOBAL)
    set_target_properties(lumin_ctp_sdk PROPERTIES
        IMPORTED_LOCATION "${LUMIN_CTP_SDK_ROOT}/lib/libthosttraderapi_se.so")
    find_package(Threads REQUIRED)
    add_library(lumin_gateway_ctp STATIC
        trade_gateway/business/trade_gateway/business/futures/ctp/ctp.cpp)
    target_include_directories(lumin_gateway_ctp PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/trade_gateway/business
        ${LUMIN_CTP_SDK_ROOT}/include)
    target_link_libraries(lumin_gateway_ctp PUBLIC lumin_trade_core lumin_ctp_sdk Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_definitions(lumin_gateway_ctp PRIVATE LUMIN_GATEWAY_WITH_CTP=1)
    target_compile_options(lumin_gateway_ctp PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(lumin-trade-gw PRIVATE lumin_gateway_ctp)
    set_property(TARGET lumin-trade-gw APPEND PROPERTY BUILD_RPATH "${LUMIN_CTP_SDK_ROOT}/lib")
    set_property(TARGET lumin-trade-gw APPEND PROPERTY INSTALL_RPATH "${LUMIN_CTP_SDK_ROOT}/lib")
    target_compile_definitions(lumin-trade-gw PRIVATE LUMIN_GATEWAY_WITH_CTP=1)
endif()

# Optional query-side gRPC read endpoint. The source contract lives with the
# shared comm schema; when the local toolchain has grpc++/protoc installed,
# generate the C++ bindings and expose ReportStream/GetFills from
# lumin-query-gw. trade_gateway is deliberately channel-only: all write
# commands enter through trade-manager and arrive over byte_channel.
find_package(Protobuf CONFIG QUIET)
find_package(gRPC CONFIG QUIET)
if(Protobuf_FOUND AND gRPC_FOUND AND TARGET gRPC::grpc++ AND TARGET gRPC::grpc_cpp_plugin)
    set(LUMIN_TRADING_PROTO ${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm/proto/trading.proto)
    set(LUMIN_TRADING_PROTO_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
    file(MAKE_DIRECTORY ${LUMIN_TRADING_PROTO_GEN_DIR})
    add_custom_command(
        OUTPUT ${LUMIN_TRADING_PROTO_GEN_DIR}/trading.pb.cc
               ${LUMIN_TRADING_PROTO_GEN_DIR}/trading.pb.h
               ${LUMIN_TRADING_PROTO_GEN_DIR}/trading.grpc.pb.cc
               ${LUMIN_TRADING_PROTO_GEN_DIR}/trading.grpc.pb.h
        COMMAND protobuf::protoc
        ARGS --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm/proto
             --cpp_out=${LUMIN_TRADING_PROTO_GEN_DIR}
             --grpc_out=${LUMIN_TRADING_PROTO_GEN_DIR}
             --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
             trading.proto
        DEPENDS ${LUMIN_TRADING_PROTO} gRPC::grpc_cpp_plugin protobuf::protoc
        VERBATIM)
    add_library(lumin_gateway_query_grpc STATIC
        ${LUMIN_TRADING_PROTO_GEN_DIR}/trading.pb.cc
        ${LUMIN_TRADING_PROTO_GEN_DIR}/trading.grpc.pb.cc
        query_gateway/grpc_query_service.cpp)
    target_include_directories(lumin_gateway_query_grpc PUBLIC
        ${LUMIN_TRADING_PROTO_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_link_libraries(lumin_gateway_query_grpc PUBLIC
        lumin::gw gRPC::grpc++ protobuf::libprotobuf)
    target_compile_features(lumin_gateway_query_grpc PUBLIC cxx_std_20)
    target_compile_options(lumin_gateway_query_grpc PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(lumin-query-gw PRIVATE lumin_gateway_query_grpc)
    target_compile_definitions(lumin-query-gw PRIVATE LUMIN_GATEWAY_HAS_GRPC_QUERY=1)

    if(LUMIN_GATEWAY_BUILD_TESTS)
        add_executable(test_query_gateway_grpc_service tests/test_query_gateway_grpc_service.cc)
        target_link_libraries(test_query_gateway_grpc_service PRIVATE lumin_gateway_query_grpc)
        target_compile_options(test_query_gateway_grpc_service PRIVATE -Wall -Wextra -Wpedantic)
    endif()
else()
    message(STATUS "gRPC C++ runtime not found; lumin-query-gw will build without its optional read endpoint")
endif()

if(LUMIN_GATEWAY_BUILD_TESTS)
    enable_testing()
    if(TARGET test_query_gateway_grpc_service)
        add_test(NAME test_query_gateway_grpc_service COMMAND test_query_gateway_grpc_service)
    endif()
    # 进程级冒烟:main 只做接线,自检自建 pid 后缀的模拟生产者跑几轮 step
    add_test(NAME trade_gateway_self_check COMMAND lumin-trade-gw --self-check)
    add_test(NAME query_gateway_self_check COMMAND lumin-query-gw --self-check)
    add_subdirectory(tests)

    # Shared byte_channel uses a regular mmap-backed file. macOS has no
    # /dev/shm mount, so make the writable build-local prefix the default for
    # CTest. Linux keeps the deployment default (/dev/shm/btchanel), while
    # callers can still override either platform with the environment variable.
    if(APPLE)
        set(LUMIN_GATEWAY_TEST_SHARED_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/shared")
        file(MAKE_DIRECTORY "${LUMIN_GATEWAY_TEST_SHARED_PREFIX}")
        set(LUMIN_GATEWAY_SHARED_TESTS
            trade_gateway_self_check
            query_gateway_self_check)
        if(TARGET test_query_gateway_grpc_service)
            list(APPEND LUMIN_GATEWAY_SHARED_TESTS test_query_gateway_grpc_service)
        endif()
        set_tests_properties(${LUMIN_GATEWAY_SHARED_TESTS}
            PROPERTIES ENVIRONMENT
            "LUMIN_SHARED_MEMORY_PREFIX=${LUMIN_GATEWAY_TEST_SHARED_PREFIX}")
    endif()
endif()
