# trade-backend

lumin 交易 BFF，只服务 `source/portal/frontend/trade-web`。

## 职责

- 对外提供 `/api/v1` REST 与 WS 推送，契约见 `product/web交易终端设计.md`。
- 下单、撤单、母单与 T0 实例操作转发到交易核心；行情、委托、成交、风控按 topic 推送。
- 数值以字符串传输（int64 万分之一、比例 ppm），变更请求校验 `Idempotency-Key`。

## 状态

待建。前端目前以 `VITE_API_MODE=mock` 的内存实现演示全部页面，本服务就绪后切换到 `real`。本目录位于 `source/portal/backend`。
