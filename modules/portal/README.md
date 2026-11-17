# modules/portal

面向人的入口层，和 `modules/comm_base`、`modules/gateway` 的交易核心分开。按使用面拆成前端和后端，每边再区分交易面与管控面，四者分别部署。

```
modules/portal
├─ frontend
│  ├─ trade-web      # 交易终端（交易面）  docs/specs/portal/web交易终端设计.md
│  └─ admin-web      # 运维管理后台（管控面） docs/specs/portal/运维管理后台系统.md
└─ backend
   ├─ trade-backend  # 交易 BFF，只服务 trade-web
   └─ admin-backend  # 管理 BFF，只服务 admin-web，不直连交易核心下单链路
```

交易面和管理面域名、登录、权限都分开：交易终端面向交易员，管理后台面向系统管理员与风控岗，部署在内网独立域名，两边互不可达。
