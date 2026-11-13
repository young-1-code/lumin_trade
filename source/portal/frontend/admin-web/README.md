# admin-web

lumin 运维管理后台前端（管控面），使用与 `trade-web` 相同的 React + TypeScript + Vite 工程约定，设计依据：`product/portal/运维管理后台系统.md` 与 `product/prototypes/lumin-ops-console.html`。

与 `trade-web` 物理分离：独立域名、内网部署（admin.lumin.internal），交易终端用户不可见、不可达。

## 本地运行

```bash
npm install
npm run dev
```

本地开发地址：`http://localhost:9991`。

本地登录需要先启动 `source/portal/backend/admin-backend`（默认 `http://127.0.0.1:19991`），Vite 会将 `/admin/*` 请求代理到该服务。开发账号：`admin / admin123`（管理员）、`risk / risk123`（风控岗），动态验证码示例值为 `000000`。登录成功后角色由服务端返回，页面不能手动提升角色权限。

生产构建：`npm run build`，产物位于 `dist/`。

当前前端包含登录守卫、会话持久化、退出登录、工作台、账户管理、紧急停止、账户冻结、监控与审计等管控面交互；数据层接入 admin-backend 后可替换为真实 API。
