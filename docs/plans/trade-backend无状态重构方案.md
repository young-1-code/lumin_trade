# trade-backend 无状态重构方案

## 1. 背景与目标

当前 `trade-backend` 同时承担了 BFF、交易业务账本、事件消费、部分计算和会话管理等职责。它在进程内维护订单、成交、持仓、资金、母单、T0、幂等结果和事件处理进度，导致以下问题：

- 服务重启后需要重新 seed 或重建状态，无法可靠恢复交易事实。
- 多实例部署时，各实例内存状态不一致，查询和实时推送可能出现分叉。
- BFF 需要自行计算持仓、资金、两融负债和母单进度，容易与交易核心产生口径差异。
- 订单、成交和控制命令的幂等结果与实例绑定，扩容和故障转移困难。
- WebSocket 推送依赖本地事件进度，无法自然支持多实例广播和断线续传。

本次重构目标是将 `trade-backend` 改造为无状态 BFF：

1. `trade-manager` 成为交易命令和交易事实的权威中心。
2. `trade-backend` 只负责 HTTP/WebSocket 接入、认证授权、参数校验、DTO 转换、聚合查询和实时推送。
3. 订单、成交、持仓、资金、母单、T0、风控、审计和幂等结果不再由 BFF 内存持有。
4. BFF 任意实例可以处理任意请求，实例重启不影响交易事实和查询结果。
5. 保持 `trade-web` 现有 REST/WebSocket 契约，优先通过后端内部改造完成迁移。

本方案先作为实施依据，当前阶段只写方案，不直接修改业务代码。

## 2. 目标架构

```mermaid
flowchart LR
    WEB[trade-web] -->|REST / WebSocket| BFF[trade-backend\n无状态 BFF]
    BFF -->|用户、资金账号、权限、会话校验| ADMIN[(admin MySQL)]
    BFF -->|交易命令、查询、幂等| TM[trade-manager\n交易事实中心]
    TM -->|订单/成交/持仓/资金/母单/T0 事件| EVT[TradeEventService\n事件流/消息总线]
    BFF -->|订阅、过滤、断线续传| EVT
    TM --> VENUE[交易柜台/交易通道]
    BFF -->|短期行情查询或订阅| MD[行情服务]
```

### 2.1 职责边界

| 组件 | 保留职责 | 不再承担的职责 |
|---|---|---|
| `trade-web` | 页面展示、用户操作、前端状态管理 | 交易事实计算、订单持久化 |
| `trade-backend` | REST/WebSocket、认证授权、账户权限、参数校验、DTO 转换、Topic 订阅与推送 | 订单/成交/持仓/资金内存账本、交易事实计算、长期事件游标、最终幂等结果存储 |
| `trade-manager` | 下单、撤单、改单、母单/T0 控制、交易通道适配、订单/成交/持仓/资金事实、查询接口、交易事件 | 面向页面的 DTO 拼装、WebSocket 连接管理 |
| `admin` 数据库 | 用户、角色、资金账号、账户归属、授权配置、基础管理数据 | 订单、成交、持仓、资金等交易事实 |
| 事件流 | 可靠事件发布、事件序号、游标续传、跨实例消费 | 业务查询的最终权威存储 |

暂不建议把 TypeScript `trade-backend` 与 C++ `trade-manager` 合并为同一进程。两者可以通过 gRPC/事件协议解耦部署，降低故障域和发布耦合；后续如果有性能或运维需求，再评估进程合并。

## 3. 状态分类与迁移原则

无状态不是“进程完全没有内存”，而是 BFF 不持有任何不可恢复的交易事实。状态按以下三类处理：

### 3.1 必须移出 BFF 的业务事实状态

以下状态统一迁移到 `trade-manager` 的事实存储和查询服务：

- `Ledger.orders`
- `Ledger.fills`
- `Ledger.parents`
- `Ledger.instances`
- `Ledger.alerts`
- `Ledger.audits`
- 根据订单自行推导的持仓、可用资金、冻结资金、持仓市值和两融负债
- 母单和 T0 的执行进度、状态、强平截止时间
- 幂等键对应的最终业务结果
- 网关事件处理进度 `gatewayProgress`
- 已处理网关回报集合 `processedGatewayReports`
- 已处理 T0 事件集合 `processedT0Events`
- 母单/T0 的 pending control 状态

这些数据必须能通过 `trade-manager` 查询、事件重放或持久化存储恢复，不能依赖 BFF 单实例内存。

### 3.2 可以保留在 BFF 实例内的连接级临时状态

以下状态可以保留，但必须限定为连接生命周期内的缓存或路由信息，不能作为交易事实：

- WebSocket 连接对象
- 连接当前订阅的 Topic 集合
- 短期 Topic 环形缓存或发送队列
- gRPC 连接池、连接重连状态和健康状态
- 有明确 TTL 的行情短期缓存
- 连接级重复消息抑制和发送背压状态

实例重启后这些状态可以丢失；客户端应通过重新鉴权、重新订阅和事件游标续传恢复。

### 3.3 应外置的会话和安全状态

- `AuthService.sessions`：改为 JWT 无状态校验，或放入 Redis 等共享 Session 存储。
- `AuthService.wsTokens`：改为短期签名 Token/JWT，或使用共享缓存并设置 TTL、撤销策略。
- 访问令牌撤销、设备会话和风控黑名单：放入统一认证/共享缓存服务。

## 4. trade-manager 需要补齐的能力

### 4.1 统一查询服务

建议新增 `TradeQueryService`，至少提供以下查询：

```text
TradeQueryService
├── GetOrders
├── GetFills
├── GetPositions
├── GetFunds
├── GetMarginDebt
├── GetParentOrders
├── GetParentDetail
├── GetT0Instances
├── GetT0Detail
├── GetRiskAlerts
└── GetAuditLogs
```

所有查询至少支持：

- `account_id` 或资金账号过滤
- 时间范围、状态、证券代码、分页和排序
- 结果生成时间或数据版本
- 权限校验所需的账户范围
- 明确的空结果和数据延迟语义

`admin MySQL` 只用于确认用户是否有权访问对应资金账号，不能替代交易事实查询。

### 4.2 统一命令服务

现有下单、撤单、母单和 T0 命令统一要求：

- `request_id`：客户端或 BFF 生成的全局请求幂等键。
- `account_id`：明确资金账号，不能只依赖用户默认账号。
- `operator_id`：执行操作的用户或服务身份。
- `command_ts`：命令产生时间。
- 统一返回 `accepted / rejected / completed / pending` 等状态。
- 重复 `request_id` 必须返回第一次命令的结果或当前处理状态。

幂等记录和命令状态由 `trade-manager` 或其共享存储维护，不能保存在 BFF 本地 `IdempotencyStore`。

### 4.3 统一事件服务

建议新增 `TradeEventService.Subscribe`，作为订单、成交、资金、持仓、母单、T0、风控和审计事件的统一来源。

事件最低字段：

```text
EventEnvelope {
  event_id
  event_seq
  event_type
  account_id
  order_id
  parent_id
  t0_instance_id
  event_ts_ns
  schema_version
  payload
}
```

事件服务需要支持：

- 按账户、用户授权范围和事件类型过滤。
- 使用 `event_seq` 或游标断线续传。
- 返回 `boot_id/epoch`，区分事件流重建或切换。
- 重复消费安全，`event_id` 全局唯一。
- 消费 checkpoint 持久化在共享存储或由客户端携带游标。
- 事件 schema 版本化和向后兼容。
- 事件顺序边界明确：同一账户或同一订单内有序，跨账户不保证全局顺序。

## 5. trade-backend 改造方案

### 5.1 分层调整

建议将 BFF 内部拆成以下层：

```text
HTTP/WebSocket Handler
        │
Auth / Account Authorization
        │
Application Service（编排，不保存业务事实）
        ├── TradeCommandClient
        ├── TradeQueryClient
        └── TradeEventClient
        │
DTO / Error / Topic Adapter
```

`Ledger`、本地交易事实聚合器和依赖内存订单集合的业务逻辑逐步删除或降级为兼容适配层。每个路由明确标注数据来源：`trade-manager`、`admin` 或行情服务。

### 5.2 查询路径

优先改造以下接口：

- `/orders`
- `/fills`
- `/parent-orders`
- `/parent-orders/:id`
- `/t0/instances`
- `/t0/instances/:id`
- `/positions`
- `/funds`
- `/margin/debt`
- `/risk/alerts`
- `/audit/logs`

BFF 负责：

1. 从认证上下文获得用户身份。
2. 从 `admin` 校验账户访问权限。
3. 调用 `TradeQueryService`。
4. 将 trade-manager DTO 转换为当前前端兼容格式。
5. 返回数据来源、查询时间和可选版本信息。

BFF 不再根据本地订单列表重新计算上述结果。

### 5.3 命令路径

下单、撤单、母单、T0 控制等路由改为直接调用 `trade-manager` 命令服务：

```text
trade-web
  -> trade-backend：鉴权、参数校验、权限检查
  -> trade-manager：接收命令、幂等、执行或排队
  -> trade-manager：发布状态事件
  -> trade-backend：通过事件推送结果
```

同步 HTTP 返回只表示命令已接受、拒绝或已完成；最终成交、状态变更和异常以查询或事件为准。

### 5.4 WebSocket 与 Topic

Topic 采用“事件类型 + 账户范围”的逻辑模型，而不是“一条流只能有一个 Topic”。同一事件流可以按多个 Topic 过滤，例如：

```text
account/{account_id}/orders
account/{account_id}/fills
account/{account_id}/positions
account/{account_id}/funds
account/{account_id}/parents
account/{account_id}/t0
account/{account_id}/risk
```

BFF 维护每条连接的订阅关系，并将事件流按权限过滤后推送给客户端。连接建立后流程建议为：

1. WebSocket 鉴权。
2. 校验用户可访问的资金账号。
3. 客户端发送订阅 Topic 和可选游标。
4. BFF 先发送游标之后的补偿事件，再发送实时事件。
5. 客户端按 `event_id/event_seq` 去重。
6. 断线后重新连接并携带最后确认游标。

BFF 可以保留短期环形缓存提高重连体验，但缓存失效时必须回源 `trade-manager` 或事件服务，不能静默丢失交易事实。

### 5.5 认证与会话

优先采用 JWT + 短期 WebSocket Token：

- JWT 包含用户身份、角色和租户信息，不包含频繁变化的资金余额等交易状态。
- WebSocket Token 短期有效，绑定用户和连接用途。
- 账户权限每次命令和订阅时校验，或通过短 TTL 权限缓存并在权限变更时失效。
- 需要强制下线或撤销时使用 Redis 黑名单/会话版本号。

## 6. 分阶段实施计划

### 阶段 0：契约冻结与基线

目标：先建立可比较的行为基线。

工作项：

- 梳理全部 REST、WebSocket、gRPC 和事件字段。
- 为订单、成交、持仓、资金、母单、T0 和风控建立样例快照。
- 增加请求链路 ID、账户 ID、命令 request_id 和事件 event_id 日志。
- 增加 BFF 重启、重复请求、断线重连和权限边界测试。
- 增加配置开关：`read_source=legacy|trade_manager`、`event_source=legacy|trade_manager`。

退出条件：新旧路径在基线场景下的响应和关键字段一致。

### 阶段 1：查询路径无状态化

首批只改查询，不改前端接口：

1. 新增 `TradeQueryClient` 接口和 gRPC/HTTP 实现。
2. `/orders`、`/fills`、`/parent-orders` 接入 `trade-manager`。
3. 保留 legacy 读取开关用于对比和回滚。
4. 生产配置关闭 seed 和本地账本作为数据源。
5. 记录新旧结果差异，但不改变前端响应结构。

退出条件：BFF 重启后查询结果与重启前一致；多实例查询结果一致。

### 阶段 2：命令路径无状态化

- 下单、撤单、改单、母单控制和 T0 控制接入 `trade-manager`。
- 将本地 `IdempotencyStore` 改为 trade-manager 侧幂等。
- BFF 只保存请求上下文，不保存命令最终结果。
- 所有异步结果通过事件或查询确认。

退出条件：同一 request_id 在多实例和重试场景下只产生一个业务命令。

### 阶段 3：持仓、资金和账户查询迁移

- 接入 `GetPositions`、`GetFunds`、`GetMarginDebt`。
- 删除 BFF 基于订单/成交的资金和持仓推导。
- 明确资金、持仓的快照时间和数据版本。
- 账户权限仍由 admin 域校验。

退出条件：交易核心与前端展示的资金、持仓口径一致；BFF 重启和横向扩容不改变结果。

### 阶段 4：T0、风控、审计事实化

- 接入 T0 实例、母单详情、执行进度、盈亏和强平截止时间查询。
- 风控告警和审计日志写入事实中心或专用存储。
- 删除 `processedT0Events`、`alerts`、`audits` 等本地集合。

退出条件：T0/风控/审计数据可通过查询和事件重建，实例重启后不丢失。

### 阶段 5：统一实时事件与多实例广播

- 启用 `TradeEventService.Subscribe`。
- BFF 多实例共享同一事件源，各自向本地 WebSocket 客户端推送。
- 引入事件游标、补偿、重复去重和背压处理。
- 对旧 Topic 做兼容映射，逐步迁移客户端。

退出条件：任意实例重启或扩容后，客户端可自动恢复订阅；无重复业务变更和不可解释的事件缺口。

### 阶段 6：认证外置与删除旧账本

- JWT/共享 Session 上线并完成会话迁移。
- 移除 legacy seed、内存 Ledger、旧网关事件进度和本地最终幂等结果。
- 关闭兼容开关，保留只读审计能力。

退出条件：代码扫描确认 BFF 不再以进程内集合保存交易事实；生产可水平扩展。

## 7. 数据库、存储和一致性要求

### 7.1 事实存储

`trade-manager` 需要为订单、成交、持仓、资金、母单、T0、风险和审计提供可恢复存储。具体采用现有交易数据库、事件日志或专用存储由 trade-manager 设计确定，但必须满足：

- 交易事实持久化后才向外确认完成。
- 订单和成交有稳定主键及版本号。
- 查询可按账户和时间分页。
- 事件可从事实或事件日志重放。
- 数据迁移有校验和对账结果。

### 7.2 一致性边界

- 命令接收与命令状态由 `trade-manager` 保证幂等。
- 订单、成交、持仓和资金之间的内部一致性由交易核心保证。
- BFF 的查询与事件推送允许存在短暂传播延迟，需返回时间戳/版本帮助前端判断。
- admin 权限变更优先于交易操作；权限失效后已建立的 WebSocket 订阅应被撤销或重新校验。

### 7.3 数据迁移与对账

迁移期间同时运行 legacy 和新查询时，按以下字段对账：

- 订单数量、状态、累计成交量、剩余量。
- 成交数量、成交价、成交时间和订单关联。
- 持仓数量、可用数量、冻结数量。
- 可用资金、冻结资金、总资产和两融负债。
- 母单/T0 状态、执行进度、已成交数量和盈亏。

差异必须记录为可追踪的对账事件，不允许直接以 BFF 结果覆盖 trade-manager 事实。

## 8. 安全与可观测性

### 8.1 安全

- 所有命令必须带用户身份、资金账号和 request_id。
- BFF 不能仅信任前端传入的账号类型或资金账号。
- 账户访问权限在命令和订阅入口校验。
- 日志中的 Token、密码和敏感账户信息脱敏。
- 高风险命令保留操作人、来源 IP、客户端和确认信息。

### 8.2 可观测性

统一记录以下链路字段：

```text
trace_id
request_id
user_id
account_id
order_id / parent_id / t0_instance_id
event_id / event_seq
```

监控至少包括：

- trade-manager RPC 延迟、失败率和超时率。
- 事件订阅延迟、游标落后、重连次数和丢弃数量。
- 命令重复率、幂等命中率和拒绝原因。
- 新旧查询差异数量。
- BFF 实例内存中的连接数、订阅数和短期缓存占用，而不是交易事实数量。

## 9. 验收标准

### 功能验收

- BFF 任意实例重启后，订单、成交、持仓、资金、母单和 T0 查询结果不丢失。
- 相同 request_id 重试不会产生重复订单、撤单或母单。
- WebSocket 断线重连后可按游标补齐事件。
- 多实例连接可同时订阅同一账户，收到一致事件。
- 越权账户无法查询、订阅或下达命令。
- `trade-web` 无需修改现有 REST/WebSocket 路径即可完成切换。

### 非功能验收

- BFF 不依赖单实例内存提供交易事实查询。
- BFF 可横向扩容，实例之间不需要同步业务账本。
- trade-manager 不可用时，BFF 返回明确的服务不可用或处理中状态，不伪造成功结果。
- 查询和事件具备超时、重试、熔断和背压策略。
- 关键链路具备 trace/request/event 全链路日志。

### 测试矩阵

| 场景 | 验收重点 |
|---|---|
| BFF 重启 | 查询和订阅可恢复，事实不丢失 |
| BFF 双实例 | 查询一致、命令幂等、推送不越权 |
| trade-manager 重启 | 命令状态可恢复，事件游标可续传 |
| 网络抖动 | RPC 重试不重复下单，WS 可补偿 |
| 重复消息 | event_id 去重，前端不重复展示 |
| 权限变更 | 已失效账号不可继续查询或订阅 |
| 数据迁移 | legacy 与新事实中心对账无未解释差异 |

## 10. 回滚策略

每个阶段都保留独立开关，至少包括：

```toml
[trade_backend]
read_source = "legacy"          # legacy | trade_manager | shadow
command_source = "legacy"      # legacy | trade_manager
event_source = "legacy"        # legacy | trade_manager
shadow_compare = false
```

回滚原则：

1. 查询路径可以先切回 legacy，但不能将 legacy 结果写回 trade-manager。
2. 命令路径回滚前必须确认新旧 request_id 不会产生双写或重复执行。
3. 事件路径回滚时保留最后确认游标，避免客户端重复处理。
4. 任何阶段回滚都要记录切换时间、实例范围和未完成命令。
5. 数据迁移完成前不删除旧事实或旧事件，只停止写入和读取。

## 11. 第一批实现任务

建议首个实现批次控制在“查询无状态化”范围内：

1. 新增 `TradeQueryClient` 抽象和 trade-manager 客户端实现。
2. 将 `/orders`、`/fills`、`/parent-orders` 查询接入 trade-manager。
3. 增加 `read_source=legacy|trade_manager|shadow` 配置。
4. 生产模式关闭 seed，不再以 seed 数据作为默认查询来源。
5. 保持 trade-web 现有 REST/WS 契约和字段格式。
6. 增加 BFF 重启恢复、多实例查询、权限和重复查询测试。
7. 输出 legacy 与 trade-manager 的差异对账日志。

第一批完成后再进入命令路径和实时事件迁移，避免一次性改动过大。

## 12. 待确认事项

在进入代码实施前，需要与 `trade-manager` 的接口和存储方案一起确认：

- 现有订单、成交、持仓、资金事实存储在哪里，是否支持分页和按账户查询。
- trade-manager 当前 gRPC 服务的 proto 版本和兼容策略。
- 是否已有消息总线；若没有，先由 gRPC 流承载事件还是引入独立事件总线。
- 事件保留时长、游标格式和重放上限。
- 幂等键保留时长、重复请求返回格式和失败重试语义。
- 账户权限变更的传播延迟和 WebSocket 撤销机制。
- 生产环境部署方式、实例数量、负载均衡和健康检查策略。

这些事项确认后，再冻结 proto、数据库迁移脚本和具体代码改造顺序。
