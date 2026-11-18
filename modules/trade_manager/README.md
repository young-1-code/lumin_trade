# lumin-trade-manager

这是 `trade-manager` 的实现模块预留目录。产品边界、数据流、通道和数据库模型以 [`docs/specs/trade-manager/01-组件设计.md`](../../docs/specs/trade-manager/01-组件设计.md) 为准，实施顺序以 [`docs/plans/trade-manager开发方案.md`](../../docs/plans/trade-manager开发方案.md) 为准。

## 实现边界

- 北向：C++20 gRPC `TradeCommandService`；`TradeHistoryService` 先冻结 proto，查询适配器后续接入；
- 南向：`lumin.tm.gateway.cmd`、`lumin.tm.strategy.cmd` SPSC 命令通道；
- 旁路消费：通用多订阅 `lumin.eng.evt`、`lumin.gw.reports`；
- 持久化：MySQL command/outbox、订单/成交/记账/结算/对账/绩效；
- 禁止：写 Redis 运行态、连接柜台、执行实时风控、再次转发策略子单。

当前第一阶段已提供可独立构建的核心实现：内存 repository、command/outbox 幂等、订单/成交/预占投影、Shared byte_channel/SPSC 接线、可选 gRPC 服务适配器和 MySQL migration。MemoryTradeRepository 只用于测试与本地自检，生产环境需要实现 TradeRepository 的 MySQL 事务适配。

构建和测试：

~~~bash
cmake -S modules/trade_manager -B /tmp/lumin_trade_manager_build
cmake --build /tmp/lumin_trade_manager_build -j2
ctest --test-dir /tmp/lumin_trade_manager_build --output-on-failure
/tmp/lumin_trade_manager_build/lumin-trade-manager --self-check
~~~

有 gRPC C++ 依赖时会生成 trading.proto 绑定，并额外提供
`lumin::trade_manager::TradeManagerGrpcService`；监听地址配置在
`config/trade_manager.toml`，使用 `bash scripts/start_trade_manager.sh` 启动。
未安装 gRPC 时核心、IPC 和 self-check 仍可构建。
