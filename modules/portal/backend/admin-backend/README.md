# admin-backend

lumin 管理后台服务（`admin-backend`），向 `modules/portal/frontend/admin-web` 提供管理账号、交易账号与资金账户绑定、交易只读查询、OPS 监控聚合和 Agent 对话 API。管理端默认端口为 `19991`，前端默认端口为 `9991`；交易端仍独立运行在 `9990`。

## 职责

- 管理账号、交易账号与资金账户绑定，以及历史配置接口兼容。
- 风控阈值、禁买名单、审批流与紧急管控的配置下发，经配置中心生效，不直接拦截订单。
- 柜台连接、网关进程、策略引擎、推送通道的监控查询，以及操作审计与风控事件检索。

## 边界

不直连交易核心的下单链路；敏感操作（柜台连接停用、全局急停、批量导入用户）需另一角色二次确认。

## 运行

当前提供一个无外部依赖的 Node.js 开发实现，使用内存仓储模拟配置中心、监控聚合和审计服务。`admin-backend` 支持 API 与控制面 worker 两种角色：默认 `start` 使用 `all`，也可以分别运行 `npm run start:api` 和 `npm run start:worker`。生产环境应替换为 MySQL/Redis/Prometheus 适配器；worker 不进入交易下单或风控热路径。

开发模式拆分运行时各自使用独立内存状态；需要 API 与 worker 共享数据时使用 `npm start`，或先接入共享的 MySQL/Redis 适配器。

```bash
npm test
npm start
curl http://127.0.0.1:19991/healthz
curl http://127.0.0.1:19991/readyz
curl http://127.0.0.1:19991/metrics
```

联调 Agent 调试对话时先启动 `modules/ops/monitor_agent`（默认 `19992`），再以 `OPS_AGENT_URL=http://127.0.0.1:19992 npm start` 启动管理端；管理端页面的“与 Agent 交流”区域只通过 `/admin/ops/agent/messages` 访问。

开发账号：`admin / admin123`，TOTP 示例值为 `000000`。示例凭证仅用于本地开发，生产环境必须接入真实 IAM/TOTP。旧 `role` 字段只为兼容历史 API，管理端不再展示岗位概念。

## 已实现接口

- 认证：`/admin/auth/login`、`/admin/auth/logout`。
- 用户、产品、账户、柜台连接操作和系统参数。
- 风控阈值提审、黑名单、审批配置查询。
- 风控版本复核/驳回、代码表发布、两融标的池同步和配置下发重试。
- 母单、子单、直接委托、成交、T0 实例和母单绩效的只读投影；OPS Incident、检查运行和 Agent 消息。
- 全局急停、账户冻结、告警认领/处理。
- `ops-monitor-agent` 服务适配：事件、Incident、诊断、检查运行批量推送和心跳同步；管理端 Incident、时间线、诊断、检查运行和 Agent 健康查询。
- 运行状态：`/healthz`、`/readyz`、Prometheus `/metrics`；`/admin/monitor/services` 展示控制面 worker 状态。

Agent 内部接口使用独立的 `x-ops-agent-token` 服务凭证（生产环境通过密钥管理系统注入）：

```bash
export OPS_AGENT_SERVICE_TOKEN='<service-token>'
export OPS_AGENT_URL='http://127.0.0.1:19992'
export OPS_AGENT_TIMEOUT_MS=10000
export OPS_AGENT_STALE_MS=60000
```

推送接口包括 `/internal/ops/events:batch`、`/internal/ops/incidents:upsert`、`/internal/ops/diagnoses:upsert`、`/internal/ops/check-runs:batch` 和 `/internal/ops/sync-heartbeat`；管理端调试消息通过服务凭证转发到 Agent 的 `/internal/ops/debug/chat` 或 SSE 流式端点 `/internal/ops/debug/chat/stream`，Agent 不可用时消息仍会留在管理端并标记 `unavailable`。查询和人工认领/关闭通过 `/internal/ops/*` 服务接口完成。浏览器只访问 `/admin/incidents*`、`/admin/monitor/check-runs`、`/admin/monitor/agent` 和 `/admin/ops/agent/messages*`，不直连 Agent 或数据源。Agent 心跳超过 `OPS_AGENT_STALE_MS` 时，相关管理端响应会标记 `stale=true`。

当前实现将阈值提审状态与生效状态分开：`POST /admin/risk/thresholds` 只生成“待复核”版本，`POST /admin/risk/thresholds/:id/review` 通过后才切换生效版本并记录下发。

完整接口与状态机约束见 `docs/specs/portal/admin-backend服务设计.md`。
