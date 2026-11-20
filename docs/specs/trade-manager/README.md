# trade-manager

`trade-manager` 是交易全生命周期的订单与交易数据管理组件，负责北向 gRPC 订单入口、订单记录、下游 IPC 路由、交易回报归档、记账、结算、对账和绩效统计。

它不负责实时风控、柜台连接或 Redis 运行态写入。实时交易状态由 `trade_gateway` 和 `strategy_engine` 分别维护在各自 Redis 运行态中；`trade-manager` 通过 byte_channel 接收低延迟事件，并通过状态事件流补偿后写入 MySQL。

订单与成交历史通过 `TradeHistoryService` 查询；事件订阅会把来源 boot、seq 和空洞计数保存到 `trade_manager_checkpoint`，用于重启后的投影审计和补偿流程。

实现模块位于 [`modules/trade_manager`](../../../modules/trade_manager/README.md)。第一阶段提供 command/outbox、内存和可选 MySQL 投影、byte_channel 接线、命令与历史查询 gRPC 适配器和 MySQL 初始迁移；对账/结算/绩效 worker 按开发方案继续扩展。

## 文档

- [组件设计](01-组件设计.md)：目标、职责边界、数据流、接口、可靠性和验收基线。

## 与其他组件的关系

```text
trade-web / 外部系统
        │ gRPC
        ▼
  trade-manager
    ├─ MySQL：命令、订单、成交、记账、结算、对账、绩效
    ├─ byte_channel → trade_gateway（普通委托/撤单）
    ├─ byte_channel → strategy_engine（母单/T0 控制）
    ├─ subscribe lumin.eng.evt（策略子单与状态上报）
    └─ subscribe lumin.gw.reports（网关执行回报）
```

`trade-manager` 的正式服务名和进程名均为 `trade-manager` / `lumin-trade-manager`。组件内部可以拆分 API、IPC dispatcher、事件投影、对账和绩效 worker，但这些角色共享本文件定义的消息与数据边界。
