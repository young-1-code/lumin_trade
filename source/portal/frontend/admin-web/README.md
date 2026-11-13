# admin-web

lumin 运维管理后台前端（管控面），使用与 `trade-web` 相同的 React + TypeScript + Vite 工程约定，设计依据：`product/portal/运维管理后台系统.md` 与 `product/prototypes/lumin-ops-console.html`。

与 `trade-web` 物理分离：独立域名、内网部署（admin.lumin.internal），交易终端用户不可见、不可达。

## 本地运行

```bash
npm install
npm run dev
```

本地开发地址：`http://localhost:9991`。

生产构建：`npm run build`，产物位于 `dist/`。

当前前端包含工作台、账户管理、角色切换、紧急停止、账户冻结、监控与审计等管控面交互；数据层接入 admin-backend 后可替换为真实 API。
