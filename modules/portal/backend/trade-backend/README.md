# trade-backend

lumin 交易 BFF，只服务 `modules/portal/frontend/trade-web`。

## 职责

- 对外提供 `/api/v1` REST 与 `/ws` 推送，契约见 `docs/specs/portal/web交易终端设计.md`。
- 鉴权、幂等、推送扇出与聚合在本服务完成。
- 订单、成交、持仓、资金、风控、母单和 T0 数据按 session 的账户授权范围过滤；客户端传入的 `acctId` 只用于选择已授权账户，不能扩大权限。账户私有 WebSocket topic（`orders:`、`risk:`、`account:`、`parent:`、`t0:`）同样做对象级鉴权。
- 生产目标：下单、撤单和母单控制通过 `trade-manager` 的 gRPC 写路径；历史订单、成交、对账和绩效也由
  `trade-manager` 提供，实时状态和 ReportStream 由 `query_gateway` 提供。
- 迁移期间可通过 `TRADE_GATEWAY_GRPC_ADDR=127.0.0.1:50051` 接入
  `trade_gateway` 的兼容写路径；未配置时继续使用内存账本，便于前端离线开发。该环境变量不代表最终架构。
  `ParentOrderService.CreateParent/Action` 会校验账户归属和幂等键。网关返回的
  订单和母单状态会先写入 BFF 只读镜像，并由推送网关按 topic 下发。配置
  `QUERY_GATEWAY_GRPC_ADDR=127.0.0.1:55054` 后，BFF 会通过
  `ReportStream.Subscribe` 自动重连并把异步 ACK/成交/撤单回报合并到账本。
- 数值以字符串传输（int64 万分之一、比例 ppm），金额运算一律用 BigInt。变更请求带 `Idempotency-Key`，重复提交回放第一次的结果。

## 运行

依赖安装走 npmmirror，registry.npmjs.org 在当前网络不通。

```bash
cd modules/portal/backend/trade-backend
pnpm install --registry https://registry.npmmirror.com
pnpm dev        # tsx watch，默认 0.0.0.0:19990
pnpm test       # vitest
pnpm typecheck  # tsc --noEmit
```

端口与地址用 `PORT`、`HOST` 覆盖。

`TRADE_GATEWAY_GRPC_ADDR` 是迁移期兼容配置，使用明文 HTTP/2 gRPC 地址，例如
`127.0.0.1:50051`；当前是 MVP 写路径，支持普通限价单、撤单、批量撤单和
TWAP/POV 母单控制。生产迁移到 `trade-manager` 后，该配置应移除。生产部署仍需增加 TLS/mTLS 和服务端认证。
`QUERY_GATEWAY_GRPC_ADDR` 同样使用明文 HTTP/2 地址，连接 query_gateway 的
`ReportStream` 读流；缺省时不启动后台回报订阅。

## 本地行情回放

`src/replay/marketReplayData.ts` 内置了 2026-11-13 从腾讯财经公开接口抓取的 6 个标的日线样本：贵州茅台、平安银行、宁德时代、中国平安、五粮液和沪深 300 ETF。样本只用于本地测试实验，不代表实时行情或交易建议。

开启回放后，行情每隔一段时间推进一根样本 K 线，播完会循环到第一根：

```bash
MARKET_REPLAY=1 MARKET_REPLAY_INTERVAL_MS=1000 pnpm dev
```

`MARKET_REPLAY_INTERVAL_MS` 默认为 3000 毫秒。关闭 `MARKET_REPLAY` 或不设置时，继续使用原有的合成行情。

## 演示账号

仅供开发联调：用户名 `trader01`，密码 `lumin-trade`，验证码任意 6 位数字。登录返回会话 token（8 小时）和一次性 WS token（10 分钟，连接时消费）。会话中途换 WS token 走 `POST /api/v1/auth/ws-token`。

## 对接前端

`modules/portal/frontend/trade-web` 默认 `VITE_API_MODE=mock`。指向本服务时：

```bash
VITE_API_MODE=real VITE_API_BASE=http://127.0.0.1:19990 VITE_WS_URL=ws://127.0.0.1:19990/ws pnpm dev
```
