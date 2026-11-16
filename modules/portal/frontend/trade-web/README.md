# trade-web

lumin 交易终端前端（React 18 + TypeScript + Vite）。设计依据：`product/portal/web交易终端设计.md`。

管理后台是独立工程，见 `modules/portal/frontend/admin-web`，两者分别部署。

## 开发

```bash
cd modules/portal/frontend/trade-web
npm install
npm run dev        # http://localhost:9990
npm test           # Vitest 全量
npm run build      # 类型检查 + 生产构建
```

## 后端模式

默认 `VITE_API_MODE=mock`，使用内存 Mock（REST + WS）演示全部页面；交易 BFF（`modules/portal/backend/trade-backend`）就绪后设为 `real` 并配置 `VITE_API_BASE` / `VITE_WS_URL`。当 BFF 设置 `TRADE_GATEWAY_GRPC_ADDR` 时，普通限价单和撤单会继续转发到 `trade_gateway`；未设置时使用 BFF 内存账本。
