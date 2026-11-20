cmake_minimum_required(VERSION 3.22)
project(lumin_comm LANGUAGES CXX)

# 契约模块 header-only:五个基线核心进程及可选 T0 策略以 -I modules/comm_base 共享,include 根上移一级,
# 头文件一律以 "comm/xxx.h" 引用,避免与未来其他 core 模块的相对路径混淆
add_library(lumin_comm INTERFACE)
add_library(lumin::comm ALIAS lumin_comm)
target_include_directories(lumin_comm INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)
# 契约头依赖 C++17 trait/constexpr;把语言要求挂在 INTERFACE 上,消费进程也强制继承
target_compile_features(lumin_comm INTERFACE cxx_std_17)

# 全模块统一 -std=c++17(禁 gnu 扩展),保证各进程编译口径一致
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LUMIN_COMM_BUILD_TESTS "构建 lumin_comm 自带测试" ON)
if(LUMIN_COMM_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
