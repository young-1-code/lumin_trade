# admin-backend

lumin 管理 BFF（admin-BFF），只服务 `source/portal/frontend/admin-web`。设计依据：`product/portal/运维管理后台系统.md`。

## 职责

- 用户与权限、产品与资金账户、柜台模板、代码表、系统参数的配置读写。
- 风控阈值、禁买名单、审批流与紧急管控的配置下发，经配置中心生效，不直接拦截订单。
- 柜台连接、网关进程、策略引擎、推送通道的监控查询，以及操作审计与风控事件检索。

## 边界

不直连交易核心的下单链路；敏感操作（柜台连接停用、全局急停、批量导入用户）需另一角色二次确认。

## 运行

当前提供一个无外部依赖的 Node.js 开发实现，使用内存仓储模拟配置中心、监控聚合和审计服务；生产环境应替换为 MySQL/Redis/Prometheus 适配器。

```bash
npm test
npm start
curl http://127.0.0.1:19991/healthz
```

开发账号：`wangmin / admin-password-2026`（管理员）、`zhangwei / risk-password-2026`（风控岗），TOTP 示例值为 `000000`。示例凭证仅用于本地开发，生产环境必须接入真实 IAM/TOTP。

## 已实现接口

- 认证：`/admin/auth/login`、`/admin/auth/logout`。
- 用户、产品、账户、柜台连接操作和系统参数。
- 风控阈值提审、黑名单、审批配置查询。
- 风控版本复核/驳回、代码表发布、两融标的池同步和配置下发重试。
- 工作台、柜台连接、策略引擎、行情源、推送通道监控和审计查询/导出。
- 全局急停、账户冻结、告警认领/处理。

当前实现将阈值提审状态与生效状态分开：`POST /admin/risk/thresholds` 只生成“待复核”版本，`POST /admin/risk/thresholds/:id/review` 通过后才切换生效版本并记录下发。

完整接口与状态机约束见 `product/portal/admin-backend服务设计.md`。
