# docs

文档总目录。`specs/` 保存产品、架构和接口契约，是产品行为的唯一事实源；其余子目录保存工程资料，帮助实现和查阅。两者冲突时以 `specs/` 为准。

```text
docs/
├── specs/       产品规格：需求、架构、接口契约、风险和原型
├── standards/    编码与工程规范
├── guides/       已有代码的使用说明
├── research/     调研与外部资料摘录（不是系统规则）
└── plans/        实现计划与分期开发方案（任务顺序，不是验收基线）
```

## standards

| 文档 | 内容 |
|---|---|
| [C与C++编码规范](standards/C与C++编码规范.md) | C++17 风格。能用工具裁决的以仓库根 `.clang-format` 为准 |

## guides

| 文档 | 内容 |
|---|---|
| [AI信号源使用说明](guides/AI信号源使用说明.md) | `modules/ai_signal` 的目录、调用、数据约定和测试命令 |
| [gRPC TLS 配置](guides/grpc-security.md) | 交易管理与只读查询服务的 TLS、双向证书和 BFF 配置 |

模块怎么构建、边界在哪，还是看该模块自己的 `README.md`。这里只收跨文件、不适合塞进模块 README 的说明。

## research

| 文档 | 内容 |
|---|---|
| [k线预测AI模型选型深度调研](research/k线预测AI模型选型深度调研.md) | 择时/选股模型的外部结论，给信号源选型用 |
| [沪深交易所异常交易行为细则解析](research/沪深交易所异常交易行为细则解析.md) | 沪深交易所监控细则的结构化摘录。系统真正执行的阈值在 [`specs/risk/风控设计规则.md`](specs/risk/风控设计规则.md) |

## plans

按时间或模块留下的实施顺序。计划完成后代码和 `specs/` 仍是权威，计划本身不回写为规格。

| 文档 | 内容 |
|---|---|
| [策略引擎开发方案](plans/策略引擎开发方案.md) | 一期 T0、二期拆单的范围和顺序 |
| [trade-manager 开发方案](plans/trade-manager开发方案.md) | 订单命令入口、byte_channel 路由、MySQL 投影、对账和绩效的实现顺序 |
| [2026-11-05-lumin-comm-contract.md](plans/2026-11-05-lumin-comm-contract.md) | `modules/comm_base/comm` 任务级计划 |
| [2026-11-09-gateway-dual-process.md](plans/2026-11-09-gateway-dual-process.md) | 网关双进程通道平面 |
| [2026-11-09-lumin-web-terminal-ui.md](plans/2026-11-09-lumin-web-terminal-ui.md) | 交易终端首版 UI |
| [ops-monitor-agent设计实现方案.md](plans/ops-monitor-agent设计实现方案.md) | 交易日只读监控与 AI 诊断 Agent |
