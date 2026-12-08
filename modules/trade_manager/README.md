# lumin-trade-manager

这是 `trade-manager` 的实现模块预留目录。产品边界、数据流、通道和数据库模型以 [`docs/specs/trade-manager/01-组件设计.md`](../../docs/specs/trade-manager/01-组件设计.md) 为准，实施顺序以 [`docs/plans/trade-manager开发方案.md`](../../docs/plans/trade-manager开发方案.md) 为准。

## 实现边界

- 北向：C++20 gRPC `TradeCommandService`、流式 `TradeHistoryService`、账户事实查询和
  `TradeOperationalQueryService`；
- 南向：`lumin.tm.gateway.cmd`、`lumin.tm.strategy.cmd`，以及启用 T0 时的 `lumin.tm.t0.cmd` SPSC 命令通道；
- 旁路消费：通用多订阅 `lumin.eng.evt`、可选 `lumin.t0.evt`、`lumin.gw.reports`；
- 恢复：按来源/通道把 boot、seq 和空洞计数写入 `trade_manager_checkpoint`，检测到 boot 变化或通道静默时重订阅；
- 持久化：MySQL command/outbox、订单/成交/记账/结算/对账/绩效；
- 禁止：写 Redis 运行态、连接柜台、执行实时风控、再次转发策略子单。

当前第一阶段已提供可独立构建的核心实现：内存 repository、可选 MySQL repository、command/outbox 幂等、订单/成交/预占投影、历史订单/成交查询、Shared byte_channel/SPSC 接线、gRPC 服务适配器和 MySQL migration。没有 mysqlclient 的开发机仍可使用 memory 模式；生产配置使用 `storage_mode=mysql` 时不会静默回退。

阶段四的盘后任务 MVP 位于 `jobs/jobs.h`：`TradeLifecycleJobs` 提供系统与柜台订单/成交对账、日终资金/持仓快照和平均成本口径绩效计算。任务只读历史事实，不进入下单热路径；对应的 `reconciliation_*`、`*_snapshot_eod` 和 `performance_daily` 表已加入 migration，后续 worker 可将返回结果幂等写入这些事实表。

## 目录结构

```text
trade_manager/
├── api/          # gRPC 接口
├── command/      # 命令与管理器
├── ipc/          # 进程间通信
├── projection/   # 事实投影
├── persistence/  # Repository 接口与实现
├── jobs/         # 盘后任务
├── main.cpp
├── migrations/
└── tests/
```

头文件与实现文件按功能共置；引用使用 `trade_manager/<功能>/<文件>`，C++ 命名空间保持不变。

构建和测试：

~~~bash
cmake -S modules/trade_manager -B /tmp/lumin_trade_manager_build
cmake --build /tmp/lumin_trade_manager_build -j2
ctest --test-dir /tmp/lumin_trade_manager_build --output-on-failure
/tmp/lumin_trade_manager_build/lumin-trade-manager --self-check
~~~

真实 MySQL 集成测试是显式 opt-in 的，不会自动创建数据库或表。启动时会先检查
`trade_command` 表；如果迁移未执行会 fail-closed，并提示执行
`migrations/001_trade_manager.sql`。请先在隔离库执行该迁移，再使用标准 URL 运行：

~~~bash
cmake -S modules/trade_manager -B /tmp/lumin_trade_manager_mysql_build \
  -DLUMIN_TRADE_MANAGER_BUILD_TESTS=ON \
  -DLUMIN_TRADE_MANAGER_BUILD_MYSQL_TESTS=ON \
  -DCMAKE_PREFIX_PATH=/opt/homebrew/opt/mysql-client
cmake --build /tmp/lumin_trade_manager_mysql_build -j2
LUMIN_TRADE_MANAGER_MYSQL_URL='mysql://user:password@host:3306/lumin_trade_test' \
  DYLD_LIBRARY_PATH=/opt/homebrew/opt/mysql-client/lib \
  ctest --test-dir /tmp/lumin_trade_manager_mysql_build \
    -R test_trade_manager_mysql --output-on-failure
~~~

未设置 `LUMIN_TRADE_MANAGER_MYSQL_URL` 时该测试返回 skipped；普通 CTest 不依赖 MySQL。

有 gRPC C++ 依赖时会生成 trading.proto 绑定，并额外提供
`lumin::trade_manager::TradeManagerGrpcService`、
`lumin::trade_manager::TradeHistoryGrpcService`、
`lumin::trade_manager::TradeAccountQueryGrpcService` 和
`lumin::trade_manager::TradeOperationalQueryGrpcService`；监听地址和存储模式配置在
`config/trade_manager.toml`，使用 `bash scripts/start_trade_manager.sh` 启动。
非回环监听必须配置 `grpc_token` 或环境变量
`LUMIN_TRADE_MANAGER_GRPC_TOKEN`；BFF 使用对应的
`trade_manager_grpc_token`/`TRADE_MANAGER_GRPC_TOKEN` 发送
`x-lumin-service-token` 元数据。未配置 token 时拒绝非回环监听。
未安装 gRPC 时核心、IPC 和 self-check 仍可构建。
