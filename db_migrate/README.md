# MySQL 迁移

这里集中保存仓库服务使用的 MySQL 表结构迁移脚本。

- `001_admin_domain.sql`：`admin-backend` 管理域，包含开户申请、交易/资金账户、产品策略绑定、柜台连接引用、审批、审计、配置版本和 Outbox 表。
- `002_admin_user_root.sql`：为已有管理用户表补充首次改密字段，并幂等创建 `root` 管理员。
- `003_admin_idempotency.sql`：保存管理端写请求的幂等键与响应，支持 MySQL 重启后安全重放。
- `004_admin_runtime_config.sql`：保存 settings、风控版本、黑名单、代码表、两融标的池和审批配置快照。

`admin-backend` 启动时默认自动执行管理域迁移；设置 `ADMIN_BACKEND_AUTO_MIGRATE=0` 可关闭自动迁移。初始登录账号为 `root`，密码为 `123456`，动态验证码使用当前本地开发默认值 `000000`，首次登录必须修改密码。订单、成交、账务等交易事实表仍由 `trade-manager` 自己的迁移脚本维护。
