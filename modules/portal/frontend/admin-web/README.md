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

当前前端包含登录守卫、会话持久化、管理账号、交易账号与资金账户绑定、母单/T0/委托查询、OPS 监控和 Agent 对话等交互。
