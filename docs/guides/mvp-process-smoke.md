# MVP 进程级冒烟

`scripts/run_process_smoke.sh` 用真实可执行文件和 `byte_channel` 的
`Shared` 模式做最小业务闭环检查：

1. 编译 market_data、gateway 和 strategy_engine；
2. 以同一个 topic suffix 启动 query_gateway、strategy_engine Shared transport
   和带 `--demo` 的 trade_gateway；
3. 启动行情回放，向 `lumin.md.snapshot` 发布离线快照；
4. trade_gateway 注入一笔演示母单，strategy_engine 生成 ChildOrder，网关
   MockAdapter 生成 Ack/Fill，并通过 `lumin.gw.reports` 回灌；
5. 等待回放结束，校验网关日志中至少产生一笔订单和一条回报，再清理进程与
   本次 Shared topic。

```bash
./scripts/run_process_smoke.sh
```

脚本会为 Shared IPC 选择一个可写目录：Linux 默认使用
`/dev/shm/btchanel`，macOS 默认使用 `${TMPDIR}/lumin_trade_shared`。
`LUMIN_SHARED_MEMORY_PREFIX` 可显式覆盖该路径；所有进程必须继承同一个值。
构建目录默认在
`/tmp/lumin_process_smoke_build`，可通过 `LUMIN_PROCESS_SMOKE_BUILD_DIR`
覆盖；行情、信号和 topic suffix 可分别用 `LUMIN_MVP_SNAPSHOTS`、
`LUMIN_MVP_SIGNALS`、`LUMIN_MVP_TOPIC_SUFFIX` 覆盖。

需要同时验证 query_gateway 的回报 gRPC 监听时，可传入一个可用地址：

```bash
LUMIN_MVP_QUERY_GRPC_ADDR=127.0.0.1:55054 ./scripts/run_process_smoke.sh
```

此模式只校验 query_gateway 成功监听 `ReportStream`；BFF 仍需单独启动，
并设置 `QUERY_GATEWAY_GRPC_ADDR` 订阅该地址。

要把 BFF 的 REST/WS 母单链路也纳入同一次进程冒烟，可让脚本启动本地
trade-backend，并使用 Node 驱动真实登录、创建母单、启动动作和 `parent.updated`
WS 事件：

```bash
LUMIN_MVP_BFF=1 ./scripts/run_process_smoke.sh
```

也可以先手工启动 BFF，再单独运行驱动器：

```bash
QUERY_GATEWAY_GRPC_ADDR=127.0.0.1:55054 \
TRADE_GATEWAY_GRPC_ADDR=127.0.0.1:55051 \
PORT=19991 HOST=127.0.0.1 pnpm --dir modules/portal/backend/trade-backend dev
node scripts/parent_bff_smoke.mjs
```

`parent_bff_smoke.mjs` 只依赖 BFF 的公开 REST/WS 接口，失败时会返回非零退出码，
适合接入 CI 或本地联调脚本。

该模式自动使用 `127.0.0.1:55051` 作为 trade_gateway gRPC 地址、
`127.0.0.1:55054` 作为 query_gateway gRPC 地址、`127.0.0.1:19991` 作为
BFF 端口；可分别用 `LUMIN_MVP_GRPC_ADDR`、`LUMIN_MVP_QUERY_GRPC_ADDR` 和
`LUMIN_MVP_BFF_PORT` 覆盖。脚本会登录演示账号，创建 TWAP 母单，订阅
`parent:{id}`，执行 `start`，并等待 WS 收到进度和终态事件。BFF 依赖目录默认是
`modules/portal/backend/trade-backend`，可用 `LUMIN_BFF_DIR` 覆盖。

这条链路是当前 MVP 的网关内核兼容测试：默认验证行情回放、Shared transport、算法拆单、网关
MockAdapter 和成交回报；开启 `LUMIN_MVP_BFF=1` 后也验证 BFF 的母单 REST/WS
入口。生产架构的订单命令目标是 `trade-manager`，当前脚本保留
`TRADE_GATEWAY_GRPC_ADDR` 直连仅用于迁移期间的网关回归；真实 LDP/CTP、Redis
和生产柜台仍待接入。
