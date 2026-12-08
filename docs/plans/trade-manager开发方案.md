# trade-manager 开发方案

本文是 `trade-manager` 的实现顺序和工程拆分，产品边界以 [`docs/specs/trade-manager/01-组件设计.md`](../specs/trade-manager/01-组件设计.md) 为准。

## 1. 实施目标

交付一个可独立部署的 `lumin-trade-manager`：北向提供 gRPC 命令和历史查询，南向使用 byte_channel 对接 `trade_gateway`/`strategy_engine`，MySQL 保存命令、订单、成交、记账、结算、对账和绩效。它不写 Redis 运行态，不接柜台，不承担同步风控。

## 2. 目录结构

```text
modules/trade_manager/
├── CMakeLists.txt
├── api/                     # gRPC 服务
├── command/                 # 命令类型、幂等、路由和管理器
├── ipc/                     # byte_channel publisher/subscriber
├── projection/              # 订单、成交与账务投影
├── persistence/             # Repository 接口、内存和 MySQL 实现
├── jobs/                    # 对账、结算与绩效
├── main.cpp                 # lumin-trade-manager 进程入口
├── migrations/
└── tests/
```

每个功能目录共置头文件与实现文件，不再设置 `include/`、`src/` 或命名空间包装目录。
头文件统一从 `modules/` 引用，例如 `#include "trade_manager/command/manager.h"`。

第一版建议 C++20，与网关、策略引擎共用 `modules/comm_base/comm`、`byte_channel` 和 `flux-log`。MySQL 客户端封装只暴露 repository/transaction 接口，业务层不散落 SQL。

## 3. 分阶段任务

当前代码已落地阶段一和阶段二的可回归骨架：`TradeRepository` 同时有
`MemoryTradeRepository` 与可选 `MysqlTradeRepository`，命令/订单/outbox 使用事务边界，
`TradeHistoryService` 已提供订单和成交流式查询。未安装 mysqlclient 时构建仍可运行
memory self-check；生产配置需显式选择 `storage_mode=mysql`。

### 阶段一：契约和数据库

- 冻结 `lumin.tm.gateway.cmd`、`lumin.tm.strategy.cmd` 的命令体和 `command_id` 语义；
- 将 `lumin.eng.evt`、`lumin.gw.reports` 从 SPSC 接线升级为通用多订阅；
- 建立 `trade_command`、`trade_command_outbox`、`trade_order`、`trade_order_event`、`trade_fill`、`trade_manager_checkpoint`；
- 为 `event_id`、`command_id`、`fill_id`、柜台成交编号和订单版本建立唯一/单调约束；
- 完成帧编解码、seq/boot/静默检测和通道启动重试。

### 阶段二：命令入口和路由

- 实现 `TradeCommandService`；
- 完成账户权限、交易日、订单类型和幂等校验；
- MySQL 事务写 command + 初始订单 + outbox；
- dispatcher 以租约/状态机投递到两个 SPSC 命令通道；
- 网关/策略返回 command ACK 后更新投递状态；
- 覆盖重复 gRPC、重复 outbox、通道拥塞和下游重启场景。

### 阶段三：实时事件投影

- `ipc_consumer` 只负责快速取帧、校验和入本地有界队列；
- 分别消费 `lumin.eng.evt` 和 `lumin.gw.reports`，将子单、母单状态、成交、撤单和风险事件落库；
- 以 `event_id` 幂等，以事件版本更新 `trade_order_current`；
- 消费 `lumin.state.events` 作为 seq 空洞、订阅者重启和 MySQL 投影恢复的补偿源；
- MySQL 事务同时提交事实表、当前投影和 checkpoint。

### 阶段四：柜台、结算和绩效

- 导入柜台订单、成交、资金、持仓和费用原始数据；
- 实现对账批次、差异项目、人工确认和重跑；
- 生成资金/持仓/费用账和日终快照；
- 实现账户、产品、策略、母单和交易日维度绩效；
- 为历史、对账和绩效查询提供 `TradeHistoryService`。

### 阶段五：接入 BFF 和运维

- `trade-backend` 订单命令由 `TRADE_MANAGER_GRPC_ADDR` 发送；
- 实时状态继续使用 `QUERY_GATEWAY_GRPC_ADDR`；历史和绩效走 trade-manager；
- `admin-backend` 查询账户交易历史、对账和绩效，不直接写交易数据；
- `ops-monitor-agent` 只读 MySQL 从库、Redis 从库和指标；
- 增加 readiness：MySQL、outbox、命令通道、回报通道、checkpoint 和投影延迟。

## 4. 测试和验收

1. 同一策略帧由 trade_gateway 与 trade-manager 各收到一次、`event_id` 相同，任一订阅者慢消费不影响另一方业务线程；
2. 普通委托、母单、T0、策略子单的来源、账户、父子关系和状态完整；
3. gRPC 重试、outbox 重试和进程重启不造成重复下单；
4. MySQL 延迟或短暂不可用不阻塞 trade_gateway 的实时风控和柜台执行；
5. 网关/策略发出的成交、撤单和 RESYNC 能被投影，seq 空洞能触发补偿；
6. 柜台与系统数据可重复对账，差异有明确状态和人工处理记录；
7. 日终快照、绩效重算和历史查询不修改 Redis 运行态；
8. 运行指标覆盖 gRPC、outbox、IPC 队列、通道静默/空洞、MySQL 投影延迟和对账差异。

## 5. 风险控制

- 通用 byte_channel 生产空间受最慢订阅者影响，必须设置消费者本地队列水位告警，禁止在订阅线程同步写数据库；
- byte_channel 不回放历史，必须保留状态事件流、checkpoint 和幂等投影；
- `trade-manager` 不能获得 Redis 写 ACL，避免误改实时账本；
- 查询和绩效 worker 使用独立连接池和资源配额，不能拖慢命令 API；
- 所有新增消息和 gRPC 字段只增不改不删，先更新通信契约再实现代码。
