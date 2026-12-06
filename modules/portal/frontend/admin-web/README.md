# admin-web

lumin 运维管理后台前端（管控面），使用与 `trade-web` 相同的 React + TypeScript + Vite 工程约定。管理端只保留管理账号、交易账号与资金账户、交易管理、OPS 运维监控四个功能域。

与 `trade-web` 物理分离：独立域名、内网部署（admin.lumin.internal），交易终端用户不可见、不可达。

## 本地运行

```bash
npm install
bash scripts/start_admin_web.sh
```

本地开发地址：`http://localhost:9991`。

本地登录需要先启动 `modules/portal/backend/admin-backend`（默认 `http://127.0.0.1:19991`），Vite 会将 `/admin/*` 请求代理到该服务。MySQL 初始化账号：`root / 123456`，动态验证码示例值为 `000000`，首次登录必须修改密码；内存联调模式才使用 `admin / admin123`。管理端不再展示或切换管理员、风控岗等岗位概念；后端保留旧字段仅用于兼容历史接口。

生产构建：`npm run build`，产物位于 `dist/`。

## 单机生产部署

执行 `npm run build` 后，使用 `admin-backend` 的生产配置启动服务。根目录
`config/admin_backend.toml` 默认开启 `serve_frontend = true`，由同一个服务端口
同时提供 `admin-web/dist`、管理 API 和健康检查；浏览器只需要访问
`http://<host>:19991/`。生产构建会把 API 地址编译为同源的 `/admin/*`，开发时仍
使用 Vite `9991` 和 `admin-backend` `19991` 分开运行；OPS Agent 继续由管理端在内部
端口访问。

```bash
cd modules/portal/frontend/admin-web
npm install
npm run build

cd ../../backend/admin-backend
npm ci
npm start
```

如果 `dist/` 位于其他目录，可在 `config/admin_backend.toml` 中修改
`frontend_dist_dir`；路径相对于仓库根目录。

当前前端包含登录守卫、会话持久化、管理账号、交易账号与资金账户绑定、母单/T0/委托查询、OPS 监控和 Agent 对话等交互。
