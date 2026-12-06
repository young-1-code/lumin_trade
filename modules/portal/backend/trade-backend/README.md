# trade-backend

lumin 交易 BFF，只服务 `modules/portal/frontend/trade-web`。

生产单机模式下，BFF 也可以直接提供 `trade-web/dist`：配置
`serve_frontend = true` 后，`/`、`/assets/*` 和 React Router 页面由同一个
Fastify 进程返回，`/api/v1` 和 `/ws` 继续使用原有 REST/WebSocket 路由。构建
前端后启动 `trade-backend`，浏览器只需访问 `http://<host>:19990/`；开发时仍然
建议使用 Vite 的 `9990` 和 BFF 的 `19990` 分开运行。

## 职责

- 对外提供 `/api/v1` REST 与 `/ws` 推送，契约见 `docs/specs/portal/web交易终端设计.md`。
- 鉴权、幂等、推送扇出与聚合在本服务完成。
- 订单、成交、持仓、资金、风控、母单和 T0 数据按 session 的账户授权范围过滤；客户端传入的 `acctId` 只用于选择已授权账户，不能扩大权限。账户私有 WebSocket topic（`orders:`、`risk:`、`account:`、`parent:`、`t0:`）同样做对象级鉴权。
- 生产目标：下单、撤单、母单和 T0 控制通过 `trade-manager` 的 gRPC 写路径；历史订单、成交、对账和绩效也由
  `trade-manager` 提供，实时状态和 ReportStream 由 `query_gateway` 提供。
- 生产写路径使用 `trade_manager_grpc_addr`（例如
  `127.0.0.1:55052`）连接 `TradeCommandService`。交易网关只消费
  `trade-manager` 投递的 byte_channel 命令，不提供北向 gRPC 写接口；内存账本只在显式
  `storage_mode = "memory"` 的本地测试/离线开发中启用。
  `TradeCommandService.CreateParent/ParentAction` 会校验账户归属和幂等键。命令回执和
  网关回报会先写入 BFF 只读镜像，并由推送网关按 topic 下发。配置
  `query_gateway_grpc_addr = "127.0.0.1:55054"` 后，BFF 会通过
  `ReportStream.Subscribe` 自动重连并把异步 ACK/成交/撤单回报合并到账本。T0 创建与动作分别使用
  `TradeCommandService.CreateT0/T0Action`，管理器回执只表示命令已持久化/投递；策略的实际
  `RUNNING`、`PAUSED` 和 `FINISHED` 状态仍以南向事件为准。
- 生产配置将 `storage_mode = "mysql"` 与 `env_file = "config/env.toml"` 一起启用。
  BFF 从 admin-backend 的 MySQL 表读取资金账号、账号权限和登录用户；交易订单、成交、
  持仓、资金及母单事实仍由 trade-manager/query_gateway 提供。数据库模式不加载本地
  seed，也不会在网关未连接时静默回退到内存写入。
- 订单、成交、母单查询统一通过 `TradeQueryClient` 读取 trade-manager 的持久化事实。
  生产模式未连接查询服务时直接返回 503，不回退到本地内存数据；内存查询适配器只用于
  `storage_mode = "memory"` 的测试和本地嵌入运行。
- 持仓与资金查询使用独立的 `TradeAccountQueryClient` 契约。生产模式必须注入交易事实中心
  的实现。trade-manager 现在通过 `TradeAccountQueryService.GetPositions/GetFunds/GetMarginDebt`
  提供该查询；资金和持仓响应带 `as_of_ts_ns`，当前 MySQL 实现读取盘后快照，没有快照时返回
  明确错误，不使用 BFF 订单账本推导。
- T0、风控和审计查询使用独立的 `TradeOperationalQueryClient` 契约。生产配置会通过
  `TradeOperationalQueryService` 读取 T0 实例和详情；当前 trade-manager 可从持久化 T0
  订单投影提供实例/子单详情。风控告警和审计事实表尚未启用时，服务返回 `UNIMPLEMENTED`
  并由 BFF 转为 50306，绝不把旧的 `Ledger.alerts`/`Ledger.audits` 当成生产数据；这些本地
  集合只在显式 memory 测试适配器中可见。
- 数值以字符串传输（int64 万分之一、比例 ppm），金额运算一律用 BigInt。变更请求带 `Idempotency-Key`，重复提交回放第一次的结果。
- T0 实例的 REST 查询和创建/动作在当前进程链路可用。BFF 先通过 `CreateT0/T0Action` 写入
  trade-manager，再建立本地只读镜像；命令回执期间实例会带 `controlPending`，不会把
  manager 的投递确认伪装成策略已进入 `RUNNING`。
  T0 signal/exposure 事件目前通过 query_gateway 实时推送到本地镜像，trade-manager 尚未提供这两类事件的 MySQL 历史 RPC；BFF 重启后的完整 T0 信号/敞口历史需等待后续事实表与查询接口。

## 运行

依赖安装走 npmmirror，registry.npmjs.org 在当前网络不通。

```bash
cd modules/portal/backend/trade-backend
pnpm install --registry https://registry.npmmirror.com
pnpm test       # vitest
pnpm typecheck  # tsc --noEmit
bash scripts/start_trade_backend.sh
```

端口、回放开关和网关地址统一写在根目录 `config/trade_backend.toml`。启动脚本通过
`LUMIN_CONFIG_FILE` 选择配置，不再使用 `PORT`、`HOST` 或网关地址环境变量传入业务参数。

`trade_manager_grpc_addr` 使用明文 HTTP/2 gRPC 地址，例如
`127.0.0.1:55052`；当前 MVP 支持普通限价单、撤单、批量撤单和
TWAP/POV/VWAP/智能执行母单控制。生产部署仍需增加 TLS/mTLS 和服务端认证。
`query_gateway_grpc_addr` 同样使用明文 HTTP/2 地址，连接 query_gateway 的
`ReportStream` 读流；缺省时不启动后台回报订阅。

## 本地行情回放

`src/replay/marketReplayData.ts` 内置了 2026-11-13 从腾讯财经公开接口抓取的 6 个标的日线样本：贵州茅台、平安银行、宁德时代、中国平安、五粮液和沪深 300 ETF。样本只用于本地测试实验，不代表实时行情或交易建议。

是否开启回放以及回放间隔由 `config/trade_backend.toml` 中的
`market_replay` 和 `market_replay_interval_ms` 控制。关闭 `market_replay` 时继续使用原有的合成行情。

## 演示账号

仅供开发联调：用户名 `trader01`，密码 `lumin-trade`，验证码任意 6 位数字。登录返回会话 token（8 小时）和一次性 WS token（10 分钟，连接时消费）。会话中途换 WS token 走 `POST /api/v1/auth/ws-token`。

## 对接前端

`modules/portal/frontend/trade-web` 的 API 模式、地址和 WebSocket 地址统一配置在根目录
`config/trade_web.toml`，使用 `bash scripts/start_trade_web.sh` 启动。

## K 线历史与推送

服务还提供无需登录的部署检查：`GET /healthz` 只检查 BFF 进程存活，`GET /readyz` 检查
生产依赖是否已配置，并主动探测 K 线服务的 `/readyz`，`GET /metrics` 提供依赖配置和就绪
状态的 Prometheus 指标。K 线服务本身的行情日志就绪状态由内部 `kline-service/readyz`
管理；BFF 不会把 K 线网络不可达或行情日志未就绪误报为已就绪。

`config/trade_backend.toml` 中的 `kline_service_url` 指向私网 K 线服务
（默认 `http://127.0.0.1:8080`）。历史接口
`GET /api/v1/market/bars?symbol=600519&interval=5m&limit=200` 使用现有 Bearer 鉴权，
返回标准 `{code,message,data}` 信封。时间范围参数 `start_ns/end_ns` 为纳秒字符串，
end 为开区间；返回最近 N 根并按时间升序排列。

已鉴权的 `/ws` 连接可订阅 `kline:600519:5m`，周期支持
`1m / 5m / 30m / 60m / 1d`。BFF 按 topic 共享上游 WS，最后一个订阅者退出后释放。
BFF 按 topic 缓存最新 `bar.snapshot`，并回放快照之后的短增量尾部；缓存超出尾部覆盖范围时自动重新取 REST。新订阅先收快照再收更新，避免 REST 快照与 WS 更新竞态。重连/resync 重新取 `bar.snapshot`，后续为 `bar.update/bar.close`；收到 `bar.gap`
表示需要重新取历史。Bar 按桶键和 version 替换，不能按消息次数累计 volume。

服务未配置或不可用时返回明确错误，不使用合成 K 线回退。

使用 `bash scripts/start_portal.sh --single-port` 时，编排脚本会同时启动内部
`kline-service`（默认 `127.0.0.1:8080`）；它仍不直接暴露给浏览器，浏览器只访问交易 BFF。
启动与存储口径见 [K 线服务](../../../kline_service/README.md)。
