cmake_minimum_required(VERSION 3.22)
project(lumin_config_test LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(.. lumin_tomlplusplus)

enable_testing()
add_compile_options(-Wall -Wextra -Wpedantic -UNDEBUG)

add_executable(test_env_config test_env_config.cc)
target_link_libraries(test_env_config PRIVATE lumin::tomlplusplus)
add_test(NAME test_env_config COMMAND test_env_config)
