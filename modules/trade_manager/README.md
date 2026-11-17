# lumin-trade-manager

这是 `trade-manager` 的实现模块预留目录。产品边界、数据流、通道和数据库模型以 [`docs/specs/trade-manager/01-组件设计.md`](../../docs/specs/trade-manager/01-组件设计.md) 为准，实施顺序以 [`docs/plans/trade-manager开发方案.md`](../../docs/plans/trade-manager开发方案.md) 为准。

## 实现边界

- 北向：C++20 gRPC `TradeCommandService`、`TradeHistoryService`；
- 南向：`lumin.tm.gateway.cmd`、`lumin.tm.strategy.cmd` SPSC 命令通道；
- 旁路消费：通用多订阅 `lumin.eng.evt`、`lumin.gw.reports`；
- 持久化：MySQL command/outbox、订单/成交/记账/结算/对账/绩效；
- 禁止：写 Redis 运行态、连接柜台、执行实时风控、再次转发策略子单。

当前阶段只冻结模块边界和契约，尚未提供生产实现。新增源码前先完成 `modules/comm_base/comm` 中的消息结构、proto 和迁移评审。
