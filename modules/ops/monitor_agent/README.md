# ops-monitor-agent Python 实现

Python 3.11+ 实现，与现有 `admin-backend` 的 `/internal/ops/*` 契约兼容。组件只读查询 MySQL/Redis/日志备库，生成 `CheckRun → OpsEvent → Incident`，通过 outbox 推送管理端；不包含下单、撤单、重启、急停、配置发布等动作。

```bash
cd modules/ops/monitor_agent
PYTHONPATH=. python -m unittest discover -s tests -v
PYTHONPATH=. python -m ops_monitor_agent.server
```

生产环境注入 `OPS_AGENT_SERVICE_TOKEN`、`ADMIN_BACKEND_URL`，并使用带 mTLS 的只读数据源适配器。`ReadOnlyQueryClient` 只接受登记的 `monitor_*` MySQL 视图、受限 Redis 命令/key 前缀和带服务及 UTC 时间窗的日志查询；结果会限制行数、超时和脱敏。

服务端点包括 `/healthz`、`/readyz`、`/metrics`，以及带 `x-ops-agent-token` 的 `/internal/ops/incidents`、`/internal/ops/check-runs`、Incident 时间线/诊断、只读查询和 `/internal/ops/debug/chat` 调试对话接口。管理端流式交互使用 `/internal/ops/debug/chat/stream`，通过 SSE 增量返回诊断文本。调试接口只接收问题并返回健康/诊断信息，不创建 Incident、不执行动作。`POST /internal/ops/incidents/:id/ack` 与 `resolve` 只修改监控状态，要求 `Idempotency-Key`；组件没有下单、撤单、重启、急停、配置发布、Shell 或任意 SQL/Redis 命令接口。

状态、健康度和数据源概览问题会走本地快速路径，不等待外部模型；原因分析、Incident 诊断等问题才调用诊断 Provider。同步数据源适配器会在线程池中执行并受超时控制，避免阻塞交易日巡检和 SSE 输出。

查询返回值、模型输入输出和异常状态都会递归脱敏并限制长度；数据源适配器的并发状态和内存仓储由锁保护，适合 Agent 巡检线程与管理端查询并行运行。

`create_default_agent(query=...)` 会通过只读查询客户端建立默认观察桥；业务字段不一致时可注入 `observe(check, context)`，返回 `metrics`、`source_status` 和证据引用。AI 诊断通过可选 `diagnosis_provider` 注入，模型不可用时规则检查仍会继续。

启用 OpenAI 兼容诊断 Provider 时设置 `OPS_AGENT_ENABLE_AI=true`，并提供 `ANTHROPIC_BASE_URL`、`ANTHROPIC_MODEL`、`ANTHROPIC_AUTH_TOKEN`。Provider 调用固定的 `/v1/chat/completions`、使用 Bearer 鉴权，并强制 `action_taken=false`。流式诊断默认等待上限为 8 秒，可通过 `OPS_AGENT_LLM_TIMEOUT_SECONDS` 调整；`OPS_AGENT_LLM_MAX_TOKENS` 默认 300。

## 配置示例

复制 `.env.example` 到部署环境后再注入实际值。示例默认关闭 AI（`OPS_AGENT_ENABLE_AI=false`），Agent 仍会执行规则监控和只读查询；启用 AI 前请确认代理的出站访问、脱敏策略和数据合规要求。不要把 `ANTHROPIC_AUTH_TOKEN`、`OPENAI_API_KEY` 或 `OPS_AGENT_SERVICE_TOKEN` 写入仓库、日志或前端代码。

诊断 Provider 的环境变量支持 `ANTHROPIC_*` 和对应的 `OPENAI_*` 别名。`OPS_AGENT_LLM_TIMEOUT_SECONDS` 会限制在 1–120 秒，`OPS_AGENT_LLM_MAX_TOKENS` 会限制在 16–4000；值非法时回退到 8 秒和 300 token，避免错误配置阻止只读监控启动。

本地启动（不启用外部模型）：

```bash
cd modules/ops/monitor_agent
set -a; . ./.env.example; set +a
PYTHONPATH=. python -m ops_monitor_agent.server
```

生产环境建议由 Secret 管理器注入 token，并使用 mTLS 或内网 ACL 保护 Agent 与管理端、数据源之间的连接。
