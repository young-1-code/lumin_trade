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

## 单机生产部署

执行 `npm run build` 生成 `dist/` 后，使用 `trade-backend` 的生产配置启动服务。根目录
`config/trade_backend.toml` 默认开启 `serve_frontend = true`，由 BFF 在 `19990` 同时
提供 `dist/`、`/api/v1` REST 和 `/ws` WebSocket；浏览器只需要访问
`http://<host>:19990/`。生产构建会把 API 和 WebSocket 地址编译为同源相对地址，开发时
仍使用 Vite `9990` 与 BFF `19990` 分开运行。

```bash
cd modules/portal/frontend/trade-web
npm ci
npm run build

cd ../../backend/trade-backend
pnpm install --frozen-lockfile
pnpm start
```

如果 `dist/` 位于其他目录，可在 `config/trade_backend.toml` 中修改
`frontend_dist_dir`；路径相对于仓库根目录。

行情面板通过 BFF 的 `market/bars` 接口和 `/ws` 中的
`kline:<symbol>:5m` 主题获取 K 线。Bar 的桶时间、价格、金额和成交量以字符串保留，
前端按桶键和 `version` 替换更新；REST 快照与 WS 更新重叠时保留较新版本，收到
`bar.gap` 后由 WS resync 重新取得快照。
K 线服务由仓库根目录的 `scripts/start_kline_service.sh` 启动，BFF 通过
`config/trade_backend.toml` 的 `kline_service_url` 访问它。
