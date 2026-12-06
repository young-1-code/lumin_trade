# modules/portal/frontend

前端按使用面拆成两个独立工程，分别部署、互不可达。

| 目录 | 定位 | 设计依据 | 状态 |
|---|---|---|---|
| `trade-web/` | 交易终端（交易面） | `docs/specs/portal/web交易终端设计.md` | 已实现，持续完善 |
| `admin-web/` | 运维管理后台（管控面） | `docs/specs/portal/运维管理后台系统.md` | 已实现，持续完善 |

两者技术栈相同（React 18 + TypeScript + Vite + Ant Design 5），但域名、登录和权限模型分开：交易终端面向交易员，管理后台面向系统管理员与风控岗，部署在内网独立域名。

单机生产部署时，两个 BFF 都可各自托管对应前端的 `dist/`：`trade-backend` 提供
`trade-web` 页面、交易 API 和 WebSocket，`admin-backend` 提供 `admin-web` 页面和管理
API；每个系统对外只需暴露自己的一个端口。开发环境仍可分别使用 Vite `9990`/`9991`
进行热更新。
