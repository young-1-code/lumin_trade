# ops-monitor-agent 设计实现方案

| 项 | 内容 |
|---|---|
| 组件名称 | `ops-monitor-agent` |
| 中文名称 | 交易日智能运维监控 Agent |
| 文档类型 | 工程设计与实现计划 |
| 目标部署面 | 管控面 / 内网 |
| 文档状态 | 初稿，待评审 |
| 关联系统 | `trade_gateway`、`query_gateway`、策略引擎、行情与信号网关、交易/管理 BFF、`admin-backend` 配置/监控模块 |

## 1. 目标与边界

`ops-monitor-agent` 是 lumin 的交易日自动监控与诊断组件。它在交易日按交易时段自动执行确定性巡检，从 MySQL 只读副本、Redis 只读副本、日志备库和指标库收集证据，发现异常后生成 `OpsEvent`，将相关事件归并为 `Incident`，再由 AI 生成根因分析、影响范围和人工处置建议。

组件默认是**只读监控组件**，不执行任何业务修复动作。它可以写入自己的监控库，用于保存检查记录、Incident、诊断结果和通知状态；不得写入交易账本、配置库、生产 Redis、柜台或交易网关。

### 1.1 本期目标

1. 根据交易日历和市场时段自动调度盘前、盘中、午间、收盘前和盘后检查。
2. 对交易网关、查询网关、策略、行情、AI 信号、柜台、BFF、MySQL 和 Redis 运行状态进行巡检。
3. 关联指标、结构化日志、MySQL 监控视图、Redis 状态和已有审计记录。
4. 形成可追溯的 `OpsEvent → Incident → Diagnosis` 链路。
5. 在 `admin-web` 的告警中心展示事件时间线、证据、诊断和推荐人工检查步骤。
6. Agent 或模型不可用时，确定性检查、告警和通知仍然可用。

### 1.2 明确不做

- 不下单、撤单、改单或调用策略控制接口。
- 不执行全局急停、账户冻结、柜台切换、行情切换、配置发布、阈值回滚或服务重启。
- 不消费 `lumin.eng.evt`、`lumin.gw.reports`、`lumin.md.snapshot` 的热路径数据作为独立消费者。
- 不直接访问生产 MySQL 主库、Redis 主实例、柜台凭据或交易密码。
- 不使用任意 SQL、任意 Redis 命令、任意 Shell 或任意 HTTP URL。
- 不让大模型决定告警是否成立；异常发现由确定性规则完成。

## 2. 设计原则

### 2.1 监控与交易隔离

`ops-monitor-agent` 部署在管控面，与 `trade_gateway`、策略引擎和行情网关网络隔离。交易核心只通过异步指标、日志和只读查询面被观察。监控组件阻塞、重启或停止时，不得阻塞下单、回报、风控闸链、Redis 状态写入或 `byte_channel`。

### 2.2 规则发现、AI 解释

规则引擎负责判断心跳超时、seq gap、延迟超阈值、数据不一致等可验证事实；AI 只负责跨来源关联、根因排序、影响说明和处置建议。AI 输出必须引用证据，不能替代规则引擎产生事实。

### 2.3 只读权限由基础设施保证

“不允许动作”不能只写在提示词里。生产部署必须同时满足：

- 数据库账号只读，且只允许访问监控视图或存储过程；
- Redis 使用只读 ACL 和只读副本；
- 日志通过只读查询 API 或备库访问；
- Agent 网络策略禁止访问交易控制端点、柜台和生产写端口；
- 工具注册表不注册重启、发布、冻结、急停、Shell 等工具；
- Agent API 不提供业务写接口。

### 2.4 证据可回放

每个诊断结论必须记录查询时间范围、查询模板版本、数据源版本、证据引用和模型版本。原始大数据不直接塞入模型上下文，诊断保存引用和经过裁剪的摘要，便于审计和复盘。

## 3. 总体架构

```mermaid
flowchart LR
    CAL[交易日历与时段配置]
    SCH[交易日调度器]
    CHK[确定性巡检规则]
    QA[只读查询适配层]
    MYSQL[(MySQL 只读副本)]
    REDIS[(Redis 只读副本)]
    LOG[(日志备库)]
    METRIC[(指标时序库)]
    EVT[事件归一化]
    INC[Incident 关联器]
    AG[AI 诊断编排器]
    KB[Runbook 与架构知识库]
    OPS[(ops 监控库)]
    BFF[admin-backend]
    WEB[admin-web 告警中心]

    CAL --> SCH --> CHK
    CHK --> QA
    QA --> MYSQL
    QA --> REDIS
    QA --> LOG
    QA --> METRIC
    CHK --> EVT --> INC --> AG
    AG --> QA
    AG --> KB
    EVT --> OPS
    INC --> OPS
    AG --> OPS
    AG -- 内部 mTLS API / 事件推送 --> BFF
    BFF -- 内部查询 / ACK 回写 --> AG
    BFF --> WEB
```

### 3.1 进程和模块

第一版以 Python 服务部署，进程名为 `lumin-ops-monitor-agent`。它位于管控面，不进入交易热路径，重点是交易日调度、只读查询、规则编排、证据处理和管理端通信。数据源连接器通过接口隔离，后续可在不改规则和 Agent 编排的情况下拆为独立的 `ops-query-gateway`。

```text
modules/ops/monitor_agent/
├── ops_monitor_agent/server.py       # HTTP 入口、健康检查、内部只读 API
├── ops_monitor_agent/agent.py        # 检查编排、outbox、诊断钩子
├── ops_monitor_agent/scheduler.py    # 交易日历、时段和检查调度
├── ops_monitor_agent/checks.py       # 12 条确定性检查规则
├── ops_monitor_agent/query.py        # MySQL/Redis/日志备库只读适配器
├── ops_monitor_agent/incident.py     # 去重、关联、状态机
├── ops_monitor_agent/repository.py   # 本地投影和有界 outbox
├── ops_monitor_agent/notifier.py     # admin-backend 固定内部接口推送
├── ops_monitor_agent/contracts.py    # OpsEvent/CheckRun/Incident/Diagnosis 契约
└── tests/
```

推荐技术栈：Python 3.11+、`asyncio`、`httpx`、`redis-py`、`SQLAlchemy/asyncmy`、Pydantic、MySQL 只读副本、Redis 只读副本、Prometheus/VictoriaMetrics 查询 API、结构化日志备库和 OpenAI-compatible LLM HTTP 客户端。当前实现的 HTTP 层使用 Python 标准库，生产可替换为 FastAPI/Uvicorn；数据源通过适配器注入。LLM 供应商通过诊断 Provider 接口隔离，模型不可用时不影响规则检查。

当前 LLM 接入使用 OpenAI 兼容的 `POST /v1/chat/completions`，由 `ANTHROPIC_BASE_URL`、`ANTHROPIC_MODEL`、`ANTHROPIC_AUTH_TOKEN` 配置，`OPS_AGENT_ENABLE_AI=true` 才启用。Provider 只提交脱敏后的 Incident 和事件证据，固定 `Bearer` 鉴权，并将 `action_taken` 强制为 `false`。

生产实现和后续功能统一使用 `modules/ops/monitor_agent`。它直接复用 `admin-backend` 的 `/internal/ops/*` 协议，管理端前后端不需要感知 Agent 的语言实现。

### 3.2 调度和诊断分成两个循环

**快速检查循环**不调用模型，按照 15 秒、30 秒或 1 分钟执行，负责及时产生事实告警。

**慢速诊断循环**只在新 Incident、Incident 出现新证据、市场进入关键时段或需要生成报告时调用模型。单个 Incident 设冷却时间，避免同一异常重复调用模型。

```text
交易日历 → 当前市场阶段 → 到期检查集合
        → 并发执行只读查询
        → 规则判定
        → 生成/更新 OpsEvent
        → 指纹去重与 Incident 关联
        → 采集证据快照
        → AI 诊断（可选）
        → 通过内部 API 推送 admin-backend
        → admin-web 查询或接收 admin-backend 推送
```

### 3.3 与管理端后台的直接通信

`ops-monitor-agent` 可以与 `admin-backend` 直接通信，但通信只发生在内网服务之间。浏览器不直接访问 Agent，`admin-web` 仍然只访问 `admin-backend`，以保留现有登录、RBAC、审计和会话边界。

通信采用两条路径：

1. **Agent → admin-backend 事件推送**：新建或更新 `OpsEvent`、`Incident`、`Diagnosis` 时，Agent 通过内部 mTLS HTTP API 批量推送通知。推送带 `event_id`、`incident_id`、`version` 和 `idempotency_key`，admin-backend 重复收到时不得重复写入或重复通知。
2. **admin-backend → Agent 查询/确认**：管理端需要查询 Incident 详情、时间线、诊断版本和检查运行记录时，由 admin-backend 调用 Agent 的只读内部 API；人工认领和关闭由 admin-backend 先鉴权、审计，再调用 Agent 的限定接口更新 Agent 自有监控库。

Agent 的 `ops_monitor` 数据库仍是监控事实和诊断历史的权威存储。admin-backend 可以维护短期读缓存或页面聚合缓存，但不能把缓存当作事实源。Agent 推送失败时，admin-backend 通过游标或版本号从 Agent 补偿拉取，避免页面漏告警。

第一阶段使用 HTTPS/JSON 的内部接口即可；接口稳定后可替换为 gRPC，而不改变浏览器侧 API。Agent 到 admin-backend 的连接必须使用服务身份、mTLS、请求签名和超时/重试策略，不能复用管理员或风控岗 Token。

## 4. 数据源与只读访问

### 4.1 MySQL

使用独立账号 `ops_monitor_ro`，连接 MySQL 只读副本。账号只能访问 `monitor_*` 视图或存储过程，不允许拼接任意 SQL。

第一批监控视图：

| 视图 | 用途 |
|---|---|
| `monitor_order_freshness` | 委托、回报、成交和账本新鲜度 |
| `monitor_fill_reconciliation` | 成交、Redis 状态镜像、账本对账摘要 |
| `monitor_account_snapshot` | 账户连接、资金、持仓和交易状态 |
| `monitor_config_dispatch` | 配置版本、目标节点和 ACK |
| `monitor_audit_lag` | 审计写入延迟和缺口 |
| `monitor_strategy_snapshot` | 母单、子单、T0 实例和执行器状态 |
| `monitor_model_health` | 模型版本、推理延迟和信号新鲜度 |

查询约束：

- 所有查询必须带 UTC 时间范围或主键范围；
- 单次最多返回 1,000 行、10 MB，超时 2 秒；
- 默认只返回聚合数据和脱敏标识；
- 连接启用 `read_only=1`，应用启动时执行权限自检；
- 查询模板带 `query_version`，结果记录模板版本。

### 4.2 Redis

使用 Redis ACL 用户 `ops_monitor_ro`，连接只读副本。只允许读取登记过的 Key 前缀和 Stream 元数据。

允许检查：

- `config.version` 和配置快照版本；
- `control.kill` 当前状态（只读）；
- 心跳租约和连接状态；
- Stream 长度、消费位点和积压；
- 配置下发回执；
- 指标缓存和会话统计。

禁止调用 `SET`、`DEL`、`EXPIRE`、`PUBLISH`、`XADD`、`FLUSHDB`、`FLUSHALL` 和任意脚本。禁止 `KEYS *`，`SCAN` 必须限定前缀、数量和耗时。

### 4.3 日志备库

Agent 通过日志备库查询 API 访问结构化日志，不直接读取生产日志文件。日志字段至少包括：

```text
timestamp, service, instance, level, trace_id, event_type,
account_id, prod_id, parent_id, cl_ord_id, signal_id,
error_code, message
```

查询必须包含服务、时间范围和最大返回条数。原始堆栈只在人工打开证据链接时查看，进入模型上下文的日志默认裁剪到事件前后各 50 行，并移除密码、Token、柜台地址、账户密钥和个人敏感信息。

### 4.4 指标库

优先查询 Prometheus/VictoriaMetrics 兼容接口，统一使用 `metric_name + labels + range`，不允许 Agent 任意构造高基数查询。查询结果保留原始时间戳、采样步长、数据源和 `stale` 标志。

## 5. 交易日调度

交易日和交易阶段来自配置中心的交易日历，不由 Agent 根据日期或经验推断。市场阶段至少支持：`CLOSED`、`PRE_OPEN`、`CONTINUOUS_AM`、`LUNCH_BREAK`、`CONTINUOUS_PM`、`PRE_CLOSE`、`POST_CLOSE`、`HOLIDAY`。

### 5.1 检查节奏

| 阶段 | 频率 | 主要检查 |
|---|---:|---|
| 盘前 T-30 分钟 | 一次，失败重试 | 进程、数据库/Redis 副本、配置版本、模型版本、行情源、柜台连接 |
| 盘前 T-5 分钟 | 一次 | 风控版本生效、账户状态、策略实例、行情订阅、日志积压 |
| 开盘后 5 分钟 | 15 秒 | 委托回报、行情延迟、柜台心跳、推送延迟、风控拦截 |
| 连续交易时段 | 30 秒 | 通道、网关、策略、行情、AI 信号、BFF、Redis/数据库新鲜度 |
| 午间休市 | 1 分钟 | 连接保持、缓存 TTL、日志积压、服务存活、配置一致性 |
| 收盘前 T-10 分钟 | 15 秒 | 未终态委托、母单停滞、T0 敞口、信号新鲜度、风险事件 |
| 收盘后 | 1 分钟，直到完成 | 成交/账本/Redis 状态对账、审计完整性、配置 ACK、日报摘要 |

### 5.2 调度规则

每个检查定义包含：

```text
check_id
schedule
market_phases
timeout_ms
severity
query_template_version
threshold
cooldown_seconds
dedup_window_seconds
enabled
```

检查超时本身也是 `OpsEvent`，但要标记为 `monitoring_degraded`，避免把“监控组件无法查询”误判为交易系统故障。

## 6. 第一批检查规则

### 6.1 进程和通道

- heartbeat 连续 3 秒无帧；
- `boot_id` 变化；
- 通道 `seq` 出现空洞；
- `lumin.gw.fanout` 拥塞或消费积压；
- `RESYNC_BEGIN` 已产生但在规定时间内没有 `RESYNC_END`；
- `query_gateway` 只读副本滞后；
- `trade_gateway`、`query_gateway`、策略引擎或行情网关重启次数异常。

协议依据为《通信数据结构设计》中的 heartbeat、seq、boot_id 和 RESYNC 语义。Agent 读取观测指标和事件镜像，不直接读取热路径通道。

### 6.2 交易链路

- 委托到 Ack 延迟 P95/P99 超阈值；
- 回报未入账积压达到 100/1,000 两档；
- Redis 主写入失败或 ACK 耗时突增；
- 未终态委托持续超过时间窗；
- 成交、账本、Redis 状态镜像对账不一致；
- 风控拦截每分钟达到 10 笔或相对基线增长 3 倍；
- 同一 `cl_ord_id`、`fill_no` 或 `report_seq` 出现异常重复。

### 6.3 柜台和账户

- 心跳延迟超过账户级阈值；
- 连接断开或短时间反复重连；
- 主备连接状态不符合配置；
- 账户被冻结但仍有新增委托或母单状态变化；
- 盘前账户快照缺失或交易日不一致。

### 6.4 策略引擎

- 执行器不存活或事件循环延迟超限；
- 母单长时间无进度；
- 子单发送速率异常突变；
- 恢复对账发现 Redis 现场与网关 RESYNC 不一致；
- T0 实例处于 `DORMANT/CLOSE_ONLY` 的时间超过阈值；
- 14:50 后 T0 敞口未收敛。

### 6.5 行情和 AI 信号

- 主行情源超过静止阈值；
- `MdStatus` 报告源降级或源切换；
- 行情延迟超过阈值；
- AI 信号时间戳过期、推理失败或模型版本不在白名单；
- 信号持续断供，且依赖该信号的 T0 实例未按预期降级；
- `MdSignal` 的 `signal_id` 重复或接收顺序异常。

### 6.6 BFF 和推送

- admin-backend API/Trade-BFF API 错误率和 P99 超阈值；
- WebSocket 连接数异常增长；
- ReportStream 推送 P99 超过现有 300ms 示意告警线；
- 推送缓冲区积压或断线重连异常；
- 页面显示快照的 `snapshotAt` 超过新鲜度阈值。

## 7. 事件、Incident 和诊断模型

### 7.1 OpsEvent

```json
{
  "event_id": "evt-01J...",
  "check_id": "gateway.heartbeat_timeout",
  "occurred_at": "2026-11-14T01:31:02Z",
  "source": "trade_gateway",
  "service": "trade_gateway",
  "severity": "P1",
  "fingerprint": "trade_gateway:account:A1001:heartbeat",
  "trace_id": "...",
  "entity_refs": {
    "account_id": "A1001",
    "boot_id": "..."
  },
  "facts": {
    "silent_seconds": 4.2,
    "boot_id_changed": true
  },
  "evidence_refs": [
    "metric://gateway.heartbeat",
    "log://trade_gateway/trace/..."
  ],
  "rule_version": "gateway-checks-v1"
}
```

事件等级建议定义为：

- `P1`：可能影响交易路径、回报、账本或大范围行情；需要立即通知风控和管理员；
- `P2`：功能降级或局部账户/策略异常；需要交易日内人工处理；
- `P3`：趋势、容量、模型质量或非实时一致性问题；进入日报或工作台。

风控自身的 `D0/D1/D2/D5` 语义保持不变，作为 `entity_refs` 和证据字段引用，不与 Ops 等级混用。

### 7.2 Incident

相同指纹在冷却窗口内合并；不同指纹在时间、服务依赖、账户、`parent_id`、`trace_id`、`boot_id` 或共同证据上具有关联时合并为同一 Incident。

```text
DETECTED → CORRELATED → DIAGNOSED → NOTIFIED → ACKED → RESOLVED
                                      ↘ SUPPRESSED
```

`ops-monitor-agent` 不设置 `EXECUTING`、`RESTARTING`、`ROLLING_BACK` 等动作状态。人工在后台确认或关闭 Incident 只修改 Agent 自己的监控库，并写审计。

### 7.3 AI Diagnosis

模型输入由结构化事实、有限日志摘要、指标摘要、配置版本、历史 Incident 和 Runbook 片段组成。模型输出必须通过 JSON Schema 校验：

```json
{
  "diagnosis_id": "diag-01J...",
  "incident_id": "inc-01J...",
  "summary": "交易网关疑似重启，查询副本正在恢复",
  "impact": ["query_gateway", "admin-web"],
  "hypotheses": [
    {
      "description": "trade_gateway 进程重启",
      "confidence": 0.94,
      "evidence_refs": ["metric://...", "log://..."]
    }
  ],
  "recommended_checks": [
    "确认 RESYNC_END 是否已产生",
    "核对未终态委托数量"
  ],
  "action_taken": false,
  "model_name": "...",
  "model_version": "..."
}
```

`confidence` 只表示模型对候选解释的排序信心，不能改变规则事件的严重级别。证据不足时必须返回 `insufficient_evidence`，而不是编造原因。

## 8. 监控库和接口

### 8.1 Agent 自有数据表

建议独立数据库或独立 schema `ops_monitor`，不与交易账本共用写权限。

| 表 | 作用 |
|---|---|
| `check_definition` | 检查规则版本、时段、阈值和状态 |
| `check_run` | 每次检查的开始/结束、结果、耗时、数据源状态 |
| `ops_event` | 事实事件、指纹、证据引用和规则版本 |
| `incident` | Incident 状态、等级、影响范围和认领信息 |
| `incident_event` | Incident 与事件的关联 |
| `incident_evidence` | 指标、日志、MySQL、Redis 查询引用和摘要 |
| `diagnosis` | AI 输出、模型版本、提示版本和校验结果 |
| `market_session` | 交易日和阶段快照 |
| `agent_audit` | Agent 查询、诊断、通知和人工确认审计 |

原始日志和完整查询结果保留在原系统；表中只保存摘要、哈希、查询参数脱敏版本和引用 URI，避免复制敏感数据。

### 8.2 管理端接口分层

管理端继续由 `admin-backend` API 对浏览器提供接口，`admin-web` 不直接访问 Agent、MySQL、Redis 或日志备库。`ops-monitor-agent` 对 `admin-backend` 提供内网服务接口；Agent 不直接暴露数据库。

#### 8.2.1 Agent → admin-backend 内部推送接口

以下接口只允许 Agent 服务身份调用，路径只在内网开放：

| 方法 | 路径 | 说明 |
|---|---|---|
| POST | `/internal/ops/events:batch` | 批量推送规则事件，按 `event_id` 幂等 |
| POST | `/internal/ops/incidents:upsert` | 推送 Incident 创建或版本更新 |
| POST | `/internal/ops/diagnoses:upsert` | 推送 AI 诊断版本和证据引用 |
| POST | `/internal/ops/sync-heartbeat` | 上报 Agent 运行状态、检查水位和同步游标 |

推送失败时 Agent 将消息写入本地 outbox，按指数退避重试；重试不改变事件 ID 和版本号。`admin-backend` 只负责接收、鉴权、幂等落库/缓存和向前端发布，不重新解释规则或诊断。

#### 8.2.2 admin-backend → Agent 内部查询接口

管理端详情页需要的数据由 `admin-backend` 通过以下接口向 Agent 查询：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/internal/ops/incidents` | 按交易日、等级、服务和状态分页查询 |
| GET | `/internal/ops/incidents/:id` | Incident 详情和当前版本 |
| GET | `/internal/ops/incidents/:id/timeline` | 事件、指标和日志证据时间线 |
| GET | `/internal/ops/incidents/:id/diagnoses` | 当前和历史诊断版本 |
| GET | `/internal/ops/check-runs` | 检查运行记录和数据源状态 |
| POST | `/internal/ops/debug/chat` | 只读调试对话，返回 Agent 健康信息或诊断建议；不创建 Incident、不执行动作 |
| POST | `/internal/ops/debug/chat/stream` | 只读调试对话的 SSE 流式接口；增量返回诊断文本，不执行动作 |
| POST | `/internal/ops/incidents/:id/ack` | 更新 Agent 自有 Incident 的认领状态 |
| POST | `/internal/ops/incidents/:id/resolve` | 写入人工处理说明并关闭 Incident |

`debug/chat`、`debug/chat/stream`、`ack/resolve` 只允许 admin-backend 调用，Agent 仍不得执行任何交易或基础设施动作。admin-backend 必须在调用前完成用户鉴权、RBAC、对象权限和审计；Agent 只校验服务身份、请求签名、状态迁移和幂等键。

#### 8.2.3 浏览器侧接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/admin/incidents` | 按日期、等级、服务、状态分页查询 |
| GET | `/admin/incidents/:id` | Incident 摘要、影响范围、当前诊断 |
| GET | `/admin/incidents/:id/timeline` | 事件、指标和日志证据时间线 |
| GET | `/admin/incidents/:id/diagnosis` | 当前和历史诊断版本 |
| GET | `/admin/monitor/check-runs` | 检查运行记录和监控组件状态 |
| POST | `/admin/incidents/:id/ack` | 人工认领，只写 ops 库并审计 |
| POST | `/admin/incidents/:id/resolve` | 人工填写处理说明并关闭，只写 ops 库并审计 |
| GET | `/admin/ops/agent/messages` | 查询 Agent 调试会话消息 |
| POST | `/admin/ops/agent/messages` | 发送只读调试问题，由 admin-backend 转发给 Agent |
| POST | `/admin/ops/agent/messages/stream` | 发送只读调试问题并通过 SSE 增量返回 Agent 回复 |

上述接口没有交易控制语义。`ack/resolve` 不是自动修复，也不能传入动作命令。

`admin-web` 第一阶段通过上述 REST 接口轮询，默认 5～10 秒刷新一次；页面需要实时提示时，由 `admin-backend` 使用现有内网 SSE/WebSocket 能力向浏览器推送 `incident.created`、`incident.updated`、`diagnosis.updated` 和 `agent.health` 事件。Agent 不直接维护浏览器连接，也不向浏览器暴露凭证或内部查询接口。

### 8.3 Agent 内部健康接口

```text
GET /healthz       # 进程存活
GET /readyz        # 数据源连接、调度器和 ops 库是否可用
GET /metrics       # Agent 自身指标
```

Agent 自身至少暴露：检查执行延迟、检查失败数、数据源超时数、Incident 创建数、模型调用数、模型失败数、诊断延迟和通知失败数。

## 9. 安全与可靠性

### 9.1 网络和账号

```text
允许：MySQL 只读副本、Redis 只读副本、日志备库、指标查询 API、LLM API、ops 库、admin-backend 内部接口；admin-backend 只允许访问 Agent 的登记接口
禁止：trade_gateway 控制端点、柜台、Redis 主写端口、配置发布写端口、任意 Shell 执行器
```

MySQL、Redis、日志、指标和模型服务分别使用独立凭证，凭证放入密钥管理系统；日志和诊断中不得输出凭证。

服务间通信要求：

- Agent → admin-backend：仅允许事件批量推送和 Agent 健康同步；
- admin-backend → Agent：仅允许登记的查询、人工认领和关闭接口；
- 两个方向均使用 mTLS、服务身份、请求签名、超时、限流和幂等键；
- admin-backend 的浏览器 Token 不得转发给 Agent，Agent 也不能伪造管理员或风控岗身份；
- Agent 的任何写请求只允许写入自身 `ops_monitor` 库，不得调用交易、配置、柜台或 Redis 主写接口。

### 9.2 故障降级

| 故障 | 降级行为 |
|---|---|
| LLM 不可用 | 规则事件和 Incident 继续生成，诊断标记 `pending` |
| MySQL 只读副本不可用 | 继续执行指标/日志/Redis 检查，相关事件标记数据源不可用 |
| Redis 只读副本不可用 | 不读取主实例，生成监控数据源异常 |
| 日志备库不可用 | 只用指标和结构化快照，诊断标记证据不完整 |
| ops 库不可用 | 本地有限队列缓冲，恢复后按事件 ID 幂等补写 |
| 调度器异常 | `/readyz` 失败并告警，不影响交易核心 |
| Agent 进程停止 | admin-backend 展示监控组件失联；页面保留最后快照并标记 `stale`，交易系统继续运行 |
| Agent→admin-backend 推送失败 | Agent outbox 重试；admin-backend 按游标从 Agent 补偿拉取，页面标记同步延迟 |
| admin-backend→Agent 查询失败 | admin-backend 返回最近缓存并标记 `stale`，禁止把缓存状态显示为实时状态 |

### 9.3 幂等与去重

- `event_id` 由数据源事件或检查运行 ID 派生；
- `fingerprint + occurred_at bucket` 建唯一约束；
- 查询重试不得重复创建 Incident；
- AI 诊断以 `incident_id + evidence_hash + prompt_version` 去重；
- 通知以 `incident_id + channel + version` 去重。

## 10. 实现分期

### Phase 0：契约和权限基线

- 建立 `OpsEvent`、`Incident`、`Diagnosis` JSON Schema；
- 建立 MySQL 监控视图清单；
- 配置 Redis ACL、只读副本和日志备库查询账号；
- 建立 Agent 网络白名单和凭证管理；
- 增加 `ops-monitor-agent` 空进程、`healthz/readyz/metrics`。

验收：Agent 无法连接交易控制端点，数据库和 Redis 写操作均被拒绝。

### Phase 1：确定性交易日巡检

- 实现交易日历和阶段调度；
- 实现进程、通道、柜台、行情、策略、BFF、数据库和 Redis 检查；
- 实现 `check_run`、`OpsEvent`、指纹去重和 Incident 状态机；
- 实现 Agent → admin-backend 内部事件推送、outbox 重试和游标补偿；
- 接入 admin-backend 告警中心，第一阶段使用轮询展示并保留 `stale` 标志；
- 不调用 LLM。

验收：模拟 heartbeat 超时、boot_id 变化、seq gap、Redis 积压、MySQL 对账不一致，均能在预期窗口内形成 Incident。

### Phase 2：AI 诊断和证据时间线

- 接入只读查询适配器；
- 实现上下文裁剪、敏感信息脱敏和 Runbook 检索；
- 接入 LLM Provider；
- 实现诊断 JSON Schema 校验、证据引用和模型失败降级；
- 通过 Agent → admin-backend 内部推送同步诊断版本；
- 在 `admin-web` 展示诊断和时间线，必要时由 admin-backend 增加 SSE/WebSocket 推送。

验收：诊断内容能回溯到具体指标、日志、MySQL/Redis 查询和规则版本；模型不可用时规则告警不受影响。

### Phase 3：交易日报和历史分析

- 增加盘前检查报告、盘中健康摘要和收盘对账报告；
- 增加历史 Incident 相似性查询；
- 增加服务、账户、策略和模型维度的趋势分析；
- 增加规则版本和诊断版本的审计查询。

验收：一个完整交易日的检查、Incident、诊断、通知和报告可以按交易日导出并复盘。

## 11. 测试与验收基线

### 11.1 单元测试

- 交易日和市场阶段切换；
- 调度去重、冷却和补偿；
- 指纹生成和 Incident 关联；
- 阈值边界、P95/P99 聚合和数据缺失；
- SQL/Redis 查询模板白名单；
- 诊断 JSON Schema 和脱敏；
- 事件、诊断和通知幂等。

### 11.2 集成测试

- 使用 MySQL、Redis、日志备库测试容器验证只读权限；
- 模拟 trade_gateway/query_gateway 的 heartbeat、boot_id、seq gap 和 RESYNC；
- 模拟柜台断链、行情静止、信号过期、Redis 写入失败和账本滞后；
- 验证 admin-backend 查询和告警中心展示；
- 验证 Agent、LLM、日志备库任一不可用时的降级行为。

### 11.3 必须通过的安全验收

1. Agent 进程无法访问 `GatewayControl` 和任何下单接口。
2. MySQL 账号执行写语句失败，且服务启动时能检测到权限漂移。
3. Redis ACL 拒绝所有写命令和未登记 Key 前缀。
4. 日志、诊断、模型上下文不出现密码、Token、柜台授权码和交易密钥。
5. Agent 不能通过提示词或输入数据生成并执行 Shell、SQL 或 Redis 命令。
6. Agent 停止或查询超时不会影响交易核心和管理后台已有交易功能。

## 12. 与现有文档和代码的衔接

- `docs/specs/architecture/交易系统设计框架.md` 中 `admin-backend` 的配置/监控模块是本组件的宿主边界；本方案不改变交易核心进程划分。
- `docs/specs/architecture/通信数据结构设计.md` 中的 heartbeat、seq、boot_id、RESYNC、`MdStatus`、`MdSignal` 是监控规则的事实来源；不新增热路径消息类型。
- `docs/specs/portal/运维管理后台系统.md` 的运行监控、告警中心和审计查询由 `admin-backend` 对接本组件；浏览器不直接访问 Agent。
- `admin-backend` 与 Agent 通过内网 mTLS API 双向通信：Agent 推送事件/诊断，admin-backend API 查询详情并转发人工认领/关闭请求。
- `modules/portal/backend/admin-backend` 当前的监控数据和告警是内存实现，接入本组件时改为通过 Agent 内部 API 获取监控数据，并保留现有权限和审计边界；不直接连接 Agent 的数据源。
- `modules/ai_signal/*/health.py` 的模型 smoke check 可作为模型健康数据源，但需要补充运行时推理延迟、信号新鲜度和断供指标。
- `modules/gateway` 的查询网关只读副本、fanout 和 RESYNC 状态应通过异步观测或监控视图暴露给本组件，不改变通道消费关系。

## 13. 评审结论需要确认的事项

1. 生产指标库选择 Prometheus、VictoriaMetrics 还是现有 Redis 时序结构。
2. 日志备库的查询接口和结构化字段是否能在第一阶段落地。
3. MySQL 监控视图由 `admin-backend` 监控模块维护，还是由各业务模块提供只读视图。
4. LLM 部署位置、模型版本白名单和敏感数据脱敏规则。
5. Incident 通知渠道：仅 `admin-web`，还是增加企业 IM/邮件。
6. 第一阶段交易日监控覆盖的账户、策略和行情源范围。

