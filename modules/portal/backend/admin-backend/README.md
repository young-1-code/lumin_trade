# admin-backend

lumin 管理后台服务（`admin-backend`），向 `modules/portal/frontend/admin-web` 提供管理账号、交易账号与资金账户绑定、交易只读查询、OPS 监控聚合和 Agent 对话 API。管理端默认端口为 `19991`，前端默认端口为 `9991`；交易端仍独立运行在 `9990`。

单机生产模式下，`admin-backend` 也可以直接提供 `admin-web/dist`。配置
`serve_frontend = true` 后，`19991` 同时提供前端静态资源、`/admin/*` 管理 API、健康检查
和监控接口；浏览器只需访问 `http://<host>:19991/`。开发时仍建议使用 Vite `9991`
和后端 `19991` 分开运行。OPS 监控 Agent 仍作为内部进程运行在 `19992`，不属于浏览器
访问入口。默认监听 `0.0.0.0` 以支持无 Nginx 的单机直连部署；生产环境应使用防火墙或
安全组限制 `19991` 的来源。

## 职责

- 管理账号、交易账号与资金账户绑定，以及历史配置接口兼容。
- 管理域账户生命周期：开户申请及审核、交易/资金账户资料、产品/策略绑定、账户权限、启停用和冻结状态。
- 柜台类型、连接配置引用、审批记录、操作审计和配置版本发布状态。
- 风控阈值、禁买名单、审批流与紧急管控的配置下发，经配置中心生效，不直接拦截订单。
- 柜台连接、网关进程、策略引擎、推送通道的监控查询，以及操作审计与风控事件检索。

## 边界

不直连交易核心的下单链路；敏感操作（柜台连接停用、全局急停、批量导入用户）需另一角色二次确认。

## 运行

当前提供 Node.js 实现，启动参数统一读取根目录的 `config/admin_backend.toml`，其中的 `env_file` 指向 `config/env.toml`，使用 `data_base` 连接 MySQL；管理域启动时自动执行仓库根目录 `db_migrate/001_admin_domain.sql` 至 `004_admin_runtime_config.sql`，并通过 MySQL 事务保存账户、开户、绑定、审批、审计、配置版本、运行配置、outbox 和写请求幂等响应。MySQL 模式下管理账号、管理域账户、风控/代码表/审批配置和幂等回放记录均以数据库为事实来源，不使用内存默认数据覆盖数据库。存储模式、迁移开关和 API/worker 角色都在该 TOML 文件中配置。`admin-backend` 支持 API 与控制面 worker 两种角色。

开发模式拆分运行时各自使用独立内存状态；需要 API 与 worker 共享数据时使用同一个 MySQL 管理库，或把 `storage_mode = "memory"` 写入配置做无数据库联调。`mysql://user:password@host:port/database` 和仓库历史配置使用的 `mysql://user@password:host:port/database` 两种格式都支持。

控制面 worker 会消费 `outbox_event`。配置 `outbox_dispatch_url`（或环境变量
`ADMIN_OUTBOX_DISPATCH_URL`）后，worker 以 HTTP POST 投递事件，只有下游返回
2xx 才标记为 `PUBLISHED`；连接失败会进入带指数退避的 `RETRY`。未配置下游地址
时事件保持 `PENDING`，可通过 `GET /admin/control/outbox` 查看并用
`POST /admin/control/outbox/:id/retry` 重新排队。生产环境应为下游设置独立的
`outbox_dispatch_token`，不要复用管理员登录凭证。

首次启动前安装依赖：

```bash
cd modules/portal/backend/admin-backend
npm install
bash scripts/start_admin_backend.sh
```

首次启动会创建 `root` 管理员，初始密码为 `123456`、本地动态验证码为 `000000`；登录成功后必须调用 `POST /admin/auth/change-password` 修改密码。启动后 `/readyz` 会检查 MySQL 管理库状态；MySQL 不可用时管理 API 返回 `50301`，不会把内存写入误报为已持久化。

## 管理域数据所有权

`admin-backend` 拥有管理域数据的写权限。生产环境通过 repository/storage 适配器访问管理域 MySQL；HTTP handler 不直接拼接 SQL。管理域包括 `account_opening_request`、`trading_account`、`fund_account`、`account_binding`、`strategy`、`strategy_product`、`broker_template`、`connection_config`、`approval_record`、`audit_event`、`config_version`、`admin_runtime_config`、`outbox_event` 和 `idempotency_record`。对应的 MySQL 8 迁移位于仓库根目录 `db_migrate/001_admin_domain.sql`，root 初始化在 `002_admin_user_root.sql`，写请求幂等回放表在 `003_admin_idempotency.sql`，运行配置快照表在 `004_admin_runtime_config.sql`。

`trade-manager` 独占订单、成交、账务、结算和对账事实表；`trade_gateway` 独占盘中运行态和 Redis 账本。`admin-backend` 通过 outbox、配置中心或正式服务接口通知这些组件，不直接修改交易事实表或网关 Redis。MySQL 写入成功只表示管理记录已保存，不代表柜台开户或连接已经成功。

账户敏感凭证只保存 Secret Manager/Vault 引用，接口仅返回脱敏账户号和连接配置引用。开户状态使用 `PENDING_REVIEW → APPROVED → PROVISIONING → CONNECTED/FAILED`，配置版本使用 `DRAFT → PENDING_REVIEW → APPROVED → PUBLISHED/REJECTED`。

管理域 API 包括：

- `/admin/account-opening-requests`：开户申请、查询、双人审核和连接状态推进；
- `/admin/fund-accounts`、`/admin/trading-accounts`：账户资料、权限、状态和资金账户绑定；
- `/admin/strategies`、`/admin/account-bindings`：产品、策略与账户绑定；
- `/admin/broker-templates`、`/admin/connection-configs`：柜台类型、连接配置引用、审核和发布；
- `/admin/approval-records`、`/admin/audit-logs`：审批记录和不可变操作审计；
- `/admin/config/versions`、`/admin/config/dispatches`：配置版本审核、发布和下发状态。

```bash
npm test
npm start
curl http://127.0.0.1:19991/healthz
curl http://127.0.0.1:19991/readyz
curl http://127.0.0.1:19991/metrics
```

联调 Agent 调试对话时先启动 `modules/ops/monitor_agent`（默认 `19992`），再以 `OPS_AGENT_URL=http://127.0.0.1:19992 npm start` 启动管理端；管理端页面的“与 Agent 交流”区域只通过 `/admin/ops/agent/messages` 访问。

生产初始化账号：`root / 123456`，TOTP 示例值为 `000000`，首次登录必须改密。使用 `storage_mode = "memory"` 做本地联调时仍保留 `admin / admin123`、`risk / risk123` 示例账号。示例凭证仅用于本地开发，生产环境必须接入真实 IAM/TOTP。旧 `role` 字段只为兼容历史 API，管理端不再展示岗位概念。

## 已实现接口

- 认证：`/admin/auth/login`、`/admin/auth/logout`。
- 用户、产品、账户、柜台连接操作和系统参数。
- 开户申请审核和柜台开户状态推进；交易/资金账户资料、权限、启停用、冻结/解冻。
- 产品、策略与账户绑定；柜台模板、连接配置审核/发布；审批记录、配置版本和 Outbox 事件。
- 风控阈值提审、黑名单、审批配置查询。
- 风控版本复核/驳回、代码表发布、两融标的池同步和配置下发重试。
- 母单、子单、直接委托、成交、T0 实例和母单绩效的只读投影；OPS Incident、检查运行和 Agent 消息。
- 全局急停、账户冻结、告警认领/处理。
- `ops-monitor-agent` 服务适配：事件、Incident、诊断、检查运行批量推送和心跳同步；管理端 Incident、时间线、诊断、检查运行和 Agent 健康查询。
- 运行状态：`/healthz`、`/readyz`、Prometheus `/metrics`；`/admin/monitor/services` 展示控制面 worker 状态。
  `/metrics` 还暴露 `lumin_admin_ready`、`lumin_admin_storage_ready`、
  `lumin_admin_outbox_pending`、`lumin_admin_outbox_failed`、`lumin_admin_ops_agent_ready` 和
  `lumin_admin_ops_agent_stale`，用于区分管理库未就绪与控制面 worker 异常，发现待下发事件
  积压，以及识别 OPS Agent 心跳中断。

Agent 内部接口使用独立的 `x-ops-agent-token` 服务凭证，统一配置在根目录
`config/admin_backend.toml` 和 `config/ops_monitor_agent.toml`：

```toml
# config/admin_backend.toml
ops_agent_url = "http://127.0.0.1:19992"
ops_agent_service_token = "<service-token>"
ops_agent_timeout_ms = 10000
ops_agent_stale_ms = 60000
```

推送接口包括 `/internal/ops/events:batch`、`/internal/ops/incidents:upsert`、`/internal/ops/diagnoses:upsert`、`/internal/ops/check-runs:batch` 和 `/internal/ops/sync-heartbeat`；管理端调试消息通过服务凭证转发到 Agent 的 `/internal/ops/debug/chat` 或 SSE 流式端点 `/internal/ops/debug/chat/stream`，Agent 不可用时消息仍会留在管理端并标记 `unavailable`。查询和人工认领/关闭通过 `/internal/ops/*` 服务接口完成。浏览器只访问 `/admin/incidents*`、`/admin/monitor/check-runs`、`/admin/monitor/agent` 和 `/admin/ops/agent/messages*`，不直连 Agent 或数据源。Agent 心跳超过 `OPS_AGENT_STALE_MS` 时，相关管理端响应会标记 `stale=true`。

当前实现将阈值提审状态与生效状态分开：`POST /admin/risk/thresholds` 只生成“待复核”版本，`POST /admin/risk/thresholds/:id/review` 通过后才切换生效版本并记录下发。

完整接口与状态机约束见 `docs/specs/portal/admin-backend服务设计.md`。
