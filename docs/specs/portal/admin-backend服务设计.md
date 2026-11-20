# lumin 管理端后端服务设计

| 项 | 内容 |
|---|---|
| 文档版本 | V1.0 |
| 编写日期 | 2026-11-11 |
| 上游文档 | 《运维管理后台系统设计》V1.1、《交易系统设计框架》V1.3、《通信数据结构设计》V0.9、《风控设计规则》V1.1 |
| 页面依据 | `docs/specs/prototypes/lumin-ops-console.html` |
| 服务对象 | `modules/portal/frontend/admin-web` |
| 实现建议 | Node.js + TypeScript `admin-backend`；Admin API、配置中心、监控聚合和审计模块同仓实现，API/worker 可按角色部署 |
| 文档状态 | 待评审 |

## 1. 设计目标与边界

管理端是 lumin 的管控面，负责身份认证、配置读写、风控审批、运行监控、紧急管控和审计查询。配置中心、监控聚合、审批流和管控面审计与 Admin API 共用 `admin-backend` 代码库，并通过 API/worker 角色隔离运行。它不承接普通委托、撤单或母单交易写请求，也不在管理端实现交易风控；交易命令经 `trade-manager` 进入实时交易组件，页面实时查询和推送由 `query_gateway` 提供，历史交易数据由 `trade-manager` 查询。

页面中的导航对应以下后端能力：工作台聚合快照；产品与账户及柜台模板；用户与权限；系统参数和代码表；风控阈值、禁买名单、两融标的池、审批流；全局急停和账户冻结；柜台连接、策略引擎、交易流水、推送通道、告警中心、服务与主机、行情源、配置下发；审计查询。

## 2. 总体架构

```text
admin-web (React SPA, 内网独立域名)
        │ HTTPS/REST + SSE/WS(可选)
        ▼
admin-backend (Node.js；API + worker 角色)
 ┌──────┼─────────┬──────────┬────────────┐
 │      │         │          │            │
认证/权限  配置模块  监控聚合   审计模块     控制适配器
 │      │         │          │            │
Redis   MySQL     Prometheus  MySQL/归档   Redis control.kill
会话    配置版本   + metrics  append-only  + gRPC 兜底
                         │
       trade_gateway / query_gateway / engine / market-data
```

### 2.1 组件职责

| 组件 | 职责 | 关键约束 |
|---|---|---|
| Admin API | REST 鉴权、参数校验、聚合页面数据、幂等、审计上下文注入 | 不直连下单链路；不保存明文密码/柜台密钥 |
| IAM/会话模块 | 账密+TOTP、IP 白名单、角色和会话、强制下线 | 空闲 15 分钟锁定；会话版本递增使旧 Token 失效 |
| 配置模块 | 产品/账户/模板/系统参数/风控版本/代码表持久化、版本发布 | 写入草稿后再发布；配置带 schema_version |
| 监控采集与聚合 | 采集进程、柜台、引擎、推送、行情和账本新鲜度指标 | 查询超时返回最近快照并标记 stale |
| 审计服务 | 所有写操作、复核、导出、控制命令不可变留痕 | 至少保存 3 年；禁止 UPDATE/DELETE |
| 控制适配器 | 全局急停、账户冻结、执行器暂停等命令 | Redis 高频通道+gRPC 兜底；必须等待受理回执 |

### 2.2 数据流原则

- 配置写入采用 `draft → pending_review → approved → published/active` 生命周期；只有发布版本才写 `config.version` 并由核心订阅。
- 监控查询优先读监控聚合缓存，不因页面查询触碰 `trade_gateway` 热路径；实时交易流水来自 `query_gateway` 的只读副本（`lumin.gw.fanout`），历史订单/成交/对账/绩效来自 `trade-manager` MySQL 查询。
- 急停和账户冻结落点是 `trade_gateway`。`query_gateway` 仅投影状态给页面。
- 所有变更操作携带 `Idempotency-Key`，服务端以 `(operator, key)` 去重；复核操作另带 `reviewerId` 和复核认证结果。

### 2.3 管理域账户与配置边界

`admin-backend` 是管理域的写入方，生产环境通过 repository/storage 适配器访问管理域 MySQL；路由处理器不得直接拼接 SQL。管理域负责以下实体及其生命周期：

| 实体 | 责任 | 关键状态/约束 |
|---|---|---|
| `account_opening_request` | 开户申请、资料校验、审核和开户连接状态 | `PENDING_REVIEW → APPROVED → PROVISIONING → CONNECTED/FAILED`；审核必须记录复核人 |
| `trading_account` / `fund_account` | 交易账号、资金账号基本资料、权限、启停用和冻结状态 | 账户只保存脱敏账号号；盘中余额、持仓和冻结金额不在此表维护 |
| `product` / `strategy` / `account_binding` | 产品、策略和交易/资金账户的授权绑定 | 绑定对象必须存在，策略必须属于所绑定产品 |
| `broker_template` / `connection_config` | 柜台类型、协议版本和连接配置引用 | 密码/密钥只保存 Secret Manager 引用；已发布版本不可原地覆盖 |
| `approval_record` / `audit_event` | 审批轨迹和操作审计 | append-only；自审禁止；敏感字段脱敏 |
| `config_version` / `outbox_event` | 配置草稿、复核、发布和可靠下发 | `DRAFT → PENDING_REVIEW → APPROVED → PUBLISHED`；发布通过 outbox 重试 |

管理域 MySQL 与交易事实表至少分 schema，并使用独立数据库账号。`trade-manager` 独占订单、成交、账务、结算和对账事实；`trade_gateway` 独占 Redis 盘中运行态。管理端通过 outbox、配置中心或正式服务接口通知它们，不能直接更新交易事实表或网关 Redis。MySQL 事务成功只表示管理记录已保存，不表示柜台开户或连接成功。

开户和配置发布的状态推进分别由以下 API 完成：

```text
POST /admin/account-opening-requests
POST /admin/account-opening-requests/{id}/review
POST /admin/account-opening-requests/{id}/provision

POST /admin/config/versions
POST /admin/config/versions/{id}/review
POST /admin/config/versions/{id}/publish
```

开发实现支持 `ADMIN_BACKEND_STORAGE=memory` 内存仓储；生产启动默认读取 `config/env.toml` 的 `data_base`，使用 MySQL 8 事务仓储和仓库根目录 `db_migrate/001_admin_domain.sql`、`002_admin_user_root.sql`。MySQL 模式下管理账号和管理域账户从数据库加载，内存只作为请求期缓存；MySQL 连接失败时 `/readyz` 返回未就绪，写请求返回 `50301`，不把内存写入当成持久化成功。初始化 `root/123456` 首次登录后必须修改密码。

## 3. 权限与安全模型

### 3.1 角色

`admin`（管理员）维护用户、产品账户、模板、系统参数、代码表、告警规则和配置下发；`risk`（风控岗）维护风控阈值、黑名单、两融池、审批流和紧急管控。两角色均可查看运行监控；审计查询/导出仅风控岗。

服务端不能仅依赖前端隐藏菜单，所有路由执行 RBAC 和对象级校验。管理员不能写风控参数，风控岗不能写账户和用户配置。

### 3.2 登录与会话

1. `POST /admin/auth/login` 校验账号、密码、TOTP 和内网 IP；成功后签发短期 access token（15 分钟）及轮换 refresh token（最长 8 小时）。
2. Redis 保存 `session:{sid}`、`session_version:{userId}`、最近 IP 和最后活动时间；每次请求检查会话版本和空闲时间。
3. 密码使用 Argon2id；长度至少 10 位，90 天到期，保存最近 5 个密码哈希；TOTP 秘钥仅加密存储。
4. 强制下线递增会话版本并撤销该用户所有 refresh token，写审计。

初始化管理账号为 `root/123456`。首次登录返回 `mustChangePassword=true`，在完成 `POST /admin/auth/change-password` 前，除退出登录和改密接口外的管理请求返回 `42801`。

### 3.3 四眼原则

柜台停用、全局急停、账户冻结/解冻、批量导入用户、风控阈值复核/回滚均需复核。发起人不能复核自己；阈值必须由另一名 `risk` 复核；跨角色操作必须由另一角色复核。复核凭证只保存摘要、时间、结果，不保存密码。

## 4. 领域模型与存储

主库建议 MySQL 8，管理域对外 ID 使用稳定的 `VARCHAR` 业务标识（内部实现可映射为 `bigint`），时间使用 UTC 和 `created_at/updated_at`；金额/价格/比例采用通信文档规定的定点整数或 ppm，不使用浮点。

| 实体 | 关键字段 | 说明 |
|---|---|---|
| `admin_user` | `id, login, role, password_hash, totp_secret_enc, password_change_required, pwd_changed_at, status` | 登录账号、角色和首次改密状态 |
| `admin_session` | `sid, user_id, version, last_seen_at, ip, expires_at, revoked_at` | 会话与强制下线 |
| `product` | `id, name, type, status, nav_value` | 产品净值和账户数由查询聚合 |
| `broker_template` | `id, name, broker_type, protocol_version, front_enc, public_config_json` | 前置地址等敏感字段加密 |
| `fund_account` | `id, product_id, account_no_enc, broker_type, template_id, permissions_json, pair_role, status` | 每个资金账户对应主/备柜台连接 |
| `account_opening_request` | `id, account_type, product_id, broker_type, template_id, connection_config_id, state, proposer_id, reviewer_id` | 开户申请和连接状态，不把申请通过当作柜台已连接 |
| `trading_account` | `id, name, product_id, permissions_json, strategy_ids, status` | 交易账号基本资料和产品/策略授权 |
| `strategy` / `strategy_product` / `account_binding` | `strategy_id, product_id, account_type, account_id, state` | 产品、策略与交易/资金账户绑定，绑定记录可审计 |
| `connection_config` | `id, template_id, secret_ref, public_config_json, version, state` | 柜台连接配置引用；密钥由 Secret Manager 管理 |
| `account_action` | `id, account_id, action, state, reviewer_id, command_id` | 启停、重连、连通性测试 |
| `system_config` | `key, version, value_json, schema_version, state, scope` | 行情源、推送阈值、交易日历 |
| `risk_version` | `version, scope, payload_json, state, proposer_id, reviewer_id, published_at` | 风控阈值版本化 |
| `blacklist_item` | `symbol, reason, state, effective_at, expired_at` | 禁买名单 |
| `margin_pool_snapshot` | `version, symbol, name, conversion_rate_ppm, state` | 两融标的池不可覆盖历史版本 |
| `approval_config` | `key, enabled, approver_user_id, version` | 母单审批和复核映射 |
| `emergency_state` | `scope, state, command_id, reason, activated_at, released_at` | 全局/账户级控制状态 |
| `audit_event` | `id, trace_id, actor, role, ip, action, target_type, target_id, result, before_json, after_json, reviewer_json` | append-only，导出也记录 |
| `alert` | `id, rule, level, state, first_seen_at, last_seen_at, detail, assignee, handling_note` | 告警认领和处理闭环 |
| `dispatch_record` | `id, config_type, version, target, state, latency_ms, error_code` | 配置下发记录 |
| `approval_record` / `config_version` | `id, target_type, target_id, action, reviewer_id` / `config_type, version, state` | 管理域审批轨迹和草稿/发布版本 |
| `outbox_event` | `id, aggregate_type, aggregate_id, type, state, payload_json` | 管理变更可靠通知配置中心和交易网关 |

配置 JSON 必须通过 JSON Schema 校验；校验失败拒绝发布并保留旧版本。`account_no_enc/front_enc` 使用 KMS/密钥服务加密，日志中只显示脱敏值。

## 5. API 设计

### 5.1 通用约定

请求前缀 `/admin`，响应统一为：

```json
{"code":0,"message":"ok","data":{},"requestId":"01J..."}
```

分页参数 `page,size`（默认 1/50，最大 200），列表返回 `items,total,nextCursor`。时间使用 ISO-8601 UTC；错误码分段：`401xx` 认证、`403xx` 权限、`409xx` 状态/幂等冲突、`422xx` 参数、`503xx` 下游不可用。写请求必须带 `Idempotency-Key`。

### 5.2 认证、用户和账户

| Method | Path | 角色 | 说明 |
|---|---|---|---|
| POST | `/auth/login` | 公开 | 账密+TOTP+IP 白名单 |
| POST | `/auth/refresh` / `/auth/logout` | 登录用户 | 轮换/注销会话 |
| GET | `/users` | admin | 过滤角色、会话、密码到期 |
| POST | `/users` | admin | 新建用户并生成首次绑定状态 |
| PATCH | `/users/{id}` | admin | 角色、状态、TOTP 重置 |
| POST | `/users/{id}/kick` | admin | 强制下线 |
| POST | `/users/import` | admin | 上传 CSV，返回校验批次；确认需跨角色复核 |
| GET/POST/PATCH | `/products`、`/products/{id}` | admin | 产品 CRUD |
| GET/POST/PATCH | `/accounts`、`/accounts/{id}` | admin | 账户、权限和柜台绑定 |
| GET/POST | `/account-opening-requests` | admin/risk | 开户申请及审核状态查询/创建 |
| GET/POST | `/account-opening-requests/{id}/review` | admin/risk | 双人审核开户申请 |
| POST | `/account-opening-requests/{id}/provision` | admin | 推进柜台开户连接状态 |
| GET/POST/PATCH | `/trading-accounts`、`/fund-accounts` | admin | 交易/资金账户基本信息、权限和状态 |
| PUT | `/accounts/{id}/permissions`、`/trading-accounts/{id}/permissions` | admin | 更新账户交易权限 |
| GET/POST/PATCH/DELETE | `/strategies`、`/account-bindings` | admin | 产品、策略与账户绑定 |
| POST | `/accounts/{id}/connectivity-test` | admin | 测试前置连接，不改变生产状态 |
| POST | `/accounts/{id}/actions` | admin | `enable/disable/reconnect`，敏感动作进入复核 |
| GET/POST/PATCH | `/broker-templates` | admin | LDP/CTP 模板管理，敏感字段不可回显 |
| GET/POST/PATCH | `/connection-configs` | admin | 柜台连接配置引用和版本 |
| POST | `/connection-configs/{id}/review`、`/connection-configs/{id}/publish` | admin | 连接配置双人审核和发布 |

`POST /accounts/{id}/actions` 请求示例：

```json
{"action":"disable","reason":"维护","reviewerId":"zhangwei","reviewerProof":"..."}
```

成功仅表示控制命令已受理；响应包含 `commandId,state`，通过 `GET /commands/{commandId}` 查询最终状态。

### 5.3 系统参数、代码表和风控

| Method | Path | 角色 | 说明 |
|---|---|---|---|
| GET/PUT | `/settings` | admin | 行情源、推送告警线、交易日历 |
| GET/POST | `/codes`、`/codes/{version}/publish` | admin | 停牌/ST 矫正草稿和发布 |
| GET/POST | `/risk/thresholds` | risk | 查询/保存阈值草稿并提审 |
| POST | `/risk/thresholds/{version}/review` | risk | 通过或驳回；禁止自审 |
| POST | `/risk/thresholds/{version}/rollback` | risk | 回滚生成新待审版本 |
| GET/POST/DELETE | `/risk/blacklist` | risk | 禁买名单 |
| GET | `/risk/margin-pool` | risk | 查询标的池版本 |
| POST | `/risk/margin-pool/sync` | risk | 拉取外部池、校验后发布 |
| GET/PUT | `/approval/config` | risk | 母单审批开关和审批人映射 |
| GET | `/approval-records` | admin/risk | 开户、账户冻结和配置审核记录 |
| GET/POST | `/config/versions` | admin/risk | 配置版本草稿和状态查询 |
| POST | `/config/versions/{id}/review`、`/config/versions/{id}/publish` | admin/risk | 配置版本审核和发布 |

`PUT /settings` 的交易日必须存在于日历；休市日只能查询。风控发布顺序为：保存版本 → `pending_review` → 复核 → 配置模块发布 → 核心 ACK；发布失败保持旧版本 active，并生成告警和审计。

### 5.4 紧急管控与监控

| Method | Path | 角色 | 说明 |
|---|---|---|---|
| POST | `/emergency/global-stop` | risk | `stop/resume`，跨角色复核 |
| POST | `/emergency/accounts/{id}/freeze` | risk | 停柜台、撤单、暂停母单原子控制编排 |
| POST | `/emergency/accounts/{id}/thaw` | risk | 解冻并恢复连接，需复核 |
| GET | `/monitor/overview` | admin/risk | 页面工作台聚合指标 |
| GET | `/monitor/broker-connections` | admin/risk | 心跳、主备、重连 |
| GET | `/monitor/engine` | admin/risk | 执行器、母单、子单速率 |
| GET | `/monitor/flow/{parents,children,orders,fills}` | admin/risk | 只读流水和过滤展开 |
| GET | `/monitor/push` | admin/risk | WS 连接、topic 延迟 P99 |
| GET | `/monitor/services`、`/monitor/hosts` | admin/risk | 进程、主机和日志摘要 |
| GET | `/monitor/quotes` | admin/risk | 主备行情源及静止状态 |
| GET/POST | `/alerts`、`/alerts/{id}/claim`、`/alerts/{id}/handle` | admin/risk | 告警查询、认领、处理 |
| GET | `/config/dispatches` | admin/risk | 配置下发记录；`POST /{id}/retry` 仅 admin |

冻结编排必须记录步骤状态：`PREPARE → KILL_ACCOUNT → CANCEL_ORDERS → PAUSE_PARENTS → DISABLE_BROKER → ACK`。任一步超时进入 `PARTIAL_FAILED`，禁止自动解冻，页面显示人工接管告警。

### 5.5 审计

| Method | Path | 角色 | 说明 |
|---|---|---|---|
| GET | `/audit-logs` | risk | 操作人、角色、时间、类型、对象、结果过滤；行展开 before/after |
| POST | `/audit-logs/export` | risk | 异步生成 CSV，导出请求先写审计，返回 `exportId` |
| GET | `/audit-logs/exports/{id}` | risk | 查询导出状态并下载一次性签名地址 |
| GET | `/risk-events` | risk | 风控拦截、强制终止、急停事件 |

导出任务采用游标分页和脱敏字段，默认 1 年在线查询；超过范围转离线归档。导出内容、筛选条件、行数和下载结果均写 `audit_event`。

## 6. 页面聚合接口

`GET /monitor/overview` 一次返回页面工作台所需数据，避免前端并发请求造成指标时间不一致：

```json
{
  "snapshotAt":"2026-11-11T02:32:14Z",
  "stale":false,
  "metrics":{"broker":{"total":12,"abnormal":1},"engine":{"running":8,"total":8,"childRate":320},"push":{"connections":24,"p99Ms":87},"risk":{"blockedToday":12}},
  "abnormalAccounts":[],"alerts":[],"recentAudits":[]
}
```

流水接口支持 `parentId/accountId/symbol/state/timeFrom/timeTo` 过滤和 `include=children,orders,fills` 展开。分页顺序固定为事件时间倒序+ID，保证刷新不重复、不漏项。

## 7. 关键流程

### 7.1 风控阈值发布

```text
风控岗保存 → 校验 Schema/范围 → 写 risk_version(PENDING_REVIEW)
  → 另一风控岗提交 reviewerProof → APPROVED
  → 配置中心写 config.version → trade_gateway 订阅并校验
  → ACK(≤5s) → ACTIVE；失败则旧版本继续生效+告警
```

### 7.2 开户申请和账户绑定

```text
管理端提交开户申请
  → 校验产品/策略/柜台引用 → account_opening_request=PENDING_REVIEW
  → 另一名管理人员复核 → APPROVED/REJECTED
  → 账户适配器或 worker → PROVISIONING
  → 柜台连接回执 → CONNECTED/FAILED
  → 创建/更新 fund_account、trading_account 和 account_binding
  → outbox 通知配置中心；audit_event/approval_record 全程留痕
```

账户资料保存成功不代表柜台已开户；账户的可用资金、冻结资金、持仓和订单状态仍由交易核心维护。

### 7.3 全局急停

```text
risk 发起 → admin 复核 → BFF 生成 commandId
  → Redis control.kill 置位（TTL/epoch）
  → trade_gateway 停止收单、暂停母单、撤在场委托
  → gRPC 兜底或 ACK → emergency_state=STOPPED
  → query_gateway 投影 → 页面横幅/状态更新
```

目标为复核完成到交易核心停止收单不超过 2 秒。恢复必须新建命令、重新复核，不复用 stop 命令。

### 7.4 告警生命周期

监控规则按窗口聚合：推送 P99、柜台心跳、风控拦截激增、行情静止、账本新鲜度。事件状态为 `OPEN → CLAIMED → RESOLVED`，重复事件在指纹相同且未恢复时合并计数；恢复也产生事件并保留原始时间线。

## 8. 可靠性与可观测性

- admin-backend API 至少双实例、无状态；配置/监控 worker 按任务幂等运行；Redis/MySQL 使用高可用部署。下游查询设置 1 秒超时、熔断和最近快照降级。
- 配置发布使用 outbox：数据库事务写版本和 `config_outbox`，发布器重试并以版本号幂等；不得因 BFF 重启丢发布。
- 控制命令有超时、重试上限和 ACK 对账；禁止对急停做无界重试。
- 监控指标：请求 QPS/错误率/P95、下游耗时、登录失败、复核失败、配置发布耗时、控制命令耗时、审计写入延迟、快照新鲜度。
- 日志使用 `requestId/traceId/commandId`，敏感值脱敏；告警规则变更和告警认领均记录审计。

非功能目标：配置生效 ≤5 秒；急停 ≤2 秒；配置链路可用性 ≥99.9%；一年在线审计条件查询 ≤3 秒；页面快照标记的新鲜度不超过 5 秒。

## 9. 部署与目录建议

```text
modules/portal/backend/admin-backend/
├── src/
│   ├── main.ts                 # HTTP/健康检查
│   ├── auth/                   # 登录、TOTP、会话、RBAC
│   ├── modules/                # users/products/accounts/risk/emergency...
│   ├── adapters/               # config、monitor、query_gateway、trade_gateway
│   ├── audit/                  # 审计中间件、outbox、导出
│   ├── schemas/                # OpenAPI/JSON Schema
│   └── jobs/                   # 指标聚合、告警、发布重试、导出
├── openapi.yaml
└── README.md
```

仓库根目录的 `db_migrate/` 集中保存管理域及其他服务的 MySQL 迁移脚本。

admin-backend 仅暴露内网 HTTPS，前端与交易终端不共享 Cookie 域；健康检查分为 liveness/readiness，readiness 必须检查数据库、Redis、`query_gateway`、`trade_gateway` 控制适配器和监控 worker。生产环境禁止通过管理接口回显柜台密码、TOTP 秘钥和复核密码。

## 10. 验收与测试

1. RBAC：两个角色分别访问每个页面和 API，验证服务端拒绝越权；复核人、自审、跨角色规则覆盖。
2. 配置：风控版本并发提审、重复发布、下游超时、旧版本回退；验证核心只接受合法 schema 和单调版本。
3. 控制：急停、恢复、账户冻结的幂等、超时、部分失败、重启恢复和页面投影；验证 trade_gateway 在 2 秒内停止收单。
4. 审计：每个写 API、复核、失败、重试、导出生成一条不可删除记录，before/after 可展开且敏感字段脱敏。
5. 查询：工作台聚合时间一致；流水分页和母单展开不重复；监控下游不可用时返回 `stale=true`。
6. 安全：密码策略、TOTP 重放、IP 白名单、会话空闲锁定、强制下线、Token 轮换、SQL/JSON 注入和 CSV 公式注入。

该文档与页面中的模拟状态相对应，但后端不得把页面快照或前端状态当作事实来源；所有状态应来自配置库、监控聚合、`query_gateway` 只读副本和 `trade_gateway` 控制回执。
