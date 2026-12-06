# modules/portal/backend

后端按使用面拆成两个独立服务，各自只服务对应的前端。

| 目录 | 定位 | 服务对象 | 状态 |
|---|---|---|---|
| `trade-backend/` | 交易 BFF | `modules/portal/frontend/trade-web` | 已实现，持续完善 |
| `admin-backend/` | 管理 BFF（admin-BFF） | `modules/portal/frontend/admin-web` | 已实现，持续完善 |

交易 BFF 承接下单、撤单、行情与推送，面向交易核心；管理 BFF 只读写配置中心与监控服务，不直连交易核心的下单链路。
