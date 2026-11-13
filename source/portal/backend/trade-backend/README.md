# trade-backend

lumin 交易 BFF，只服务 `source/portal/frontend/trade-web`。

## 职责

- 对外提供 `/api/v1` REST 与 `/ws` 推送，契约见 `product/portal/web交易终端设计.md`。
- 鉴权、幂等、推送扇出与聚合在本服务完成。
- 下单、撤单、母单与 T0 实例目前由内存账本 `src/domain/ledger.ts` 承接。它的方法签名就是将来替换成交易核心 gRPC 适配器的边界，账本发出的领域事件由推送网关按 topic 下发。
- 数值以字符串传输（int64 万分之一、比例 ppm），金额运算一律用 BigInt。变更请求带 `Idempotency-Key`，重复提交回放第一次的结果。

## 运行

依赖安装走 npmmirror，registry.npmjs.org 在当前网络不通。

```bash
cd source/portal/backend/trade-backend
pnpm install --registry https://registry.npmmirror.com
pnpm dev        # tsx watch，默认 0.0.0.0:19990
pnpm test       # vitest
pnpm typecheck  # tsc --noEmit
```

端口与地址用 `PORT`、`HOST` 覆盖。

## 演示账号

仅供开发联调：用户名 `trader01`，密码 `lumin-trade`，验证码任意 6 位数字。登录返回会话 token（8 小时）和一次性 WS token（10 分钟，连接时消费）。会话中途换 WS token 走 `POST /api/v1/auth/ws-token`。

## 对接前端

`source/portal/frontend/trade-web` 默认 `VITE_API_MODE=mock`。指向本服务时：

```bash
VITE_API_MODE=real VITE_API_BASE=http://127.0.0.1:19990 VITE_WS_URL=ws://127.0.0.1:19990/ws pnpm dev
```
