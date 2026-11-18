# trade-web

lumin 交易终端前端（React 18 + TypeScript + Vite）。设计依据：`docs/specs/portal/web交易终端设计.md`。

管理后台是独立工程，见 `modules/portal/frontend/admin-web`，两者分别部署。

## 开发

```bash
cd modules/portal/frontend/trade-web
npm install
npm test           # Vitest 全量
npm run build      # 类型检查 + 生产构建
bash scripts/start_trade_web.sh
```

## 后端模式

API 模式、BFF 地址和 WebSocket 地址统一配置在根目录 `config/trade_web.toml`；交易 BFF
配置在 `config/trade_backend.toml`。生产目标是由 BFF 将命令转发到 `trade-manager`、将实时状态转发到 `query_gateway`。
