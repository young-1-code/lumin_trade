# 交易网关第一阶段设计

本目录描述交易网关第一阶段的实现方案。第一阶段以 `MockAdapter` 为柜台替身，先完成普通委托闭环：

```text
请求接入 → 幂等检查 → 风控入口 → Redis 状态镜像 → MockAdapter
                                      ↓
                         Ack / Fill / Cancel / Reject
                                      ↓
                         状态机 → 账本 → 回报分发
```

第一阶段不接入真实 LDP/CTP，也不承担生产交易职责；策略子单、基础母单预占和回报
桥接已通过 `byte_channel` 接入 MVP。当前目标是固定领域模型、状态迁移、事件顺序和
恢复语义，为真实柜台适配器、完整风控和生产账本提供稳定内核。

## 与双进程架构的关系

本目录只描述 **trade_gateway 进程的业务内核**（领域模型、状态机、Redis 状态镜像、基础风控、MockAdapter）。按《交易系统设计框架》§1.1/§2（V1.5），trade_gateway 进程还包含 byte_channel 通道平面与进程壳；订单命令的北向入口由独立 `trade-manager` 承担，查询与页面推送由独立进程 query_gateway 承担。进程内不再实现 Journal/WAL，重启恢复只读取 Redis 主。

- 代码落点：业务内核 `modules/gateway/trade_gateway/business/`；通道平面（帧收发/心跳/恢复/RESYNC 投影）`modules/gateway/common/` 与 `modules/gateway/trade_gateway/`。
- 通道平面实现计划：`docs/plans/2026-11-09-gateway-dual-process.md`。
- 业务内核与通道的桥接（子单/撤单入站 → `GatewayCore` → 回报/fanout 出站）已由
  `trade_gateway/child_bridge.h` 接入；实体快照重放和真实柜台协议仍属后续阶段。

文档：

- [总体设计](./01-总体设计.md)
- [领域模型与状态机](./02-领域模型与状态机.md)
- [MockAdapter 与回报模型](./03-MockAdapter与回报模型.md)
- [Redis 状态镜像与恢复](./04-状态镜像与恢复.md)
- [实现计划与验收](./05-实现计划与验收.md)
- [多 SDK 柜台适配抽象层设计](./06-多SDK柜台适配抽象层设计.md)
