# modules/portal/frontend

前端按使用面拆成两个独立工程，分别部署、互不可达。

| 目录 | 定位 | 设计依据 | 状态 |
|---|---|---|---|
| `trade-web/` | 交易终端（交易面） | `docs/specs/portal/web交易终端设计.md` | 开发中 |
| `admin-web/` | 运维管理后台（管控面） | `docs/specs/portal/运维管理后台系统.md` | 待建 |

两者技术栈相同（React 18 + TypeScript + Vite + Ant Design 5），但域名、登录和权限模型分开：交易终端面向交易员，管理后台面向系统管理员与风控岗，部署在内网独立域名。
