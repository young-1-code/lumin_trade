cmake_minimum_required(VERSION 3.22)
project(lumin_tomlplusplus LANGUAGES CXX)

# Vendored toml++ 3.4.0 (TOML 1.0, header-only, MIT).
# Upstream: https://github.com/marzer/tomlplusplus
add_library(lumin_tomlplusplus INTERFACE)
add_library(lumin::tomlplusplus ALIAS lumin_tomlplusplus)
add_library(tomlplusplus::tomlplusplus ALIAS lumin_tomlplusplus)

target_include_directories(lumin_tomlplusplus INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(lumin_tomlplusplus INTERFACE cxx_std_17)

option(LUMIN_CONFIG_BUILD_TESTS "构建 lumin 配置读取测试" ON)
if(LUMIN_CONFIG_BUILD_TESTS AND PROJECT_IS_TOP_LEVEL)
    add_subdirectory(tests)
endif()
