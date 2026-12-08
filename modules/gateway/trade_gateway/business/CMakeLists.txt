# 交易网关业务内核: 领域模型/订单状态机/多账户适配路由/Redis 状态镜像/基础风控。
# 本目录是 trade_gateway 进程的业务层，通道平面(帧收发/进程壳)在上一级；
# 子单/撤单桥接由上层 child_bridge.h 负责，这里保持业务库可独立编译、可独立测试。
# 不再自带 project()/enable_testing()——构建与测试统一由 modules/gateway 顶层编排，
# 避免嵌套工程重置 C++ 标准并把测试目标混进子目录。
add_library(lumin_trade_core STATIC
  trade_gateway/adapter/stock/stock.cpp
  trade_gateway/adapter/futures/futures.cpp
  trade_gateway/risk/risk.cpp
  trade_gateway/state/state.cpp
  trade_gateway/core/core.cpp
  trade_gateway/core/account_manager.cpp
)
# Headers and implementations live together by module. The package root is
# still named trade_gateway so existing #include "trade_gateway/..." paths stay
# stable for the gateway executable and tests.
target_include_directories(lumin_trade_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lumin_trade_core PUBLIC lumin::redis_cache)
target_compile_options(lumin_trade_core PRIVATE -Wall -Wextra -Wpedantic)
