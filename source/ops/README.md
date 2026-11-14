# OPS 自动化监控

正式实现位于 [`monitor_agent`](./monitor_agent)。它使用 Python 3.11+，负责交易日只读巡检、证据归一化、Incident 关联和向 `admin-backend` 推送监控结果。

目录约定：

- `monitor_agent/`：唯一正式实现、单元测试和运行说明。
- 早期 Node.js 联调工程已清理，不再作为运行入口或源码依赖。

Agent 只能访问登记的 MySQL 监控视图、Redis 只读副本、日志备库和指标接口。ACK/RESOLVE 只改变监控状态，不执行交易、基础设施或配置动作。

AI 诊断默认关闭；设置 `OPS_AGENT_ENABLE_AI=true` 后，Agent 使用 `ANTHROPIC_BASE_URL`、`ANTHROPIC_MODEL` 和 `ANTHROPIC_AUTH_TOKEN` 调用 OpenAI 兼容的 `/v1/chat/completions`。
