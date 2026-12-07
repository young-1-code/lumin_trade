# MVP 进程级冒烟

`scripts/run_process_smoke.sh` 用真实可执行文件和 `byte_channel` 的
`Shared` 模式做最小业务闭环检查：

1. 编译 market_data、gateway 和 strategy_engine；
2. 生成临时 TOML 配置，以同一个 topic suffix 启动 query_gateway、strategy_engine
   Shared transport 和 demo 模式的 trade_gateway；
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
脚本会锁定该构建目录，避免并发运行覆盖配置、日志和可执行文件；需要并行
冒烟时为每次运行设置不同的 `LUMIN_PROCESS_SMOKE_BUILD_DIR`（也可用
`LUMIN_PROCESS_SMOKE_LOCK_DIR` 指定锁目录）。

需要同时验证 query_gateway 的回报 gRPC 监听时，可传入一个可用地址；脚本会把它
写入临时 `query_gateway.toml`：

```bash
LUMIN_MVP_QUERY_GRPC_ADDR=127.0.0.1:55054 ./scripts/run_process_smoke.sh
```

此模式只校验 query_gateway 成功监听 `ReportStream`；BFF 仍需单独启动，
并在 `config/trade_backend.toml` 配置 `query_gateway_grpc_addr` 订阅该地址。

要把 BFF 的 REST/WS 母单链路也纳入同一次进程冒烟，可让脚本启动本地
trade-backend，并使用 Node 驱动真实登录、创建母单、启动动作和 `parent.updated`
WS 事件：

```bash
LUMIN_MVP_BFF=1 ./scripts/run_process_smoke.sh
```

也可以先使用配置脚本启动 BFF，再单独运行驱动器：

```bash
bash scripts/start_trade_backend.sh
node scripts/parent_bff_smoke.mjs
```

`parent_bff_smoke.mjs` 只依赖 BFF 的公开 REST/WS 接口，失败时会返回非零退出码，
适合接入 CI 或本地联调脚本。

该模式自动把 `127.0.0.1:55054` 和 BFF 端口写入临时 TOML 配置；可分别用
`LUMIN_MVP_QUERY_GRPC_ADDR` 和 `LUMIN_MVP_BFF_PORT` 覆盖。脚本会登录演示账号，创建 TWAP 母单，订阅
`parent:{id}`，执行 `start`，并等待 WS 收到进度和终态事件。BFF 依赖目录默认是
`modules/portal/backend/trade-backend`，可用 `LUMIN_BFF_DIR` 覆盖。

这条链路是当前 MVP 的网关内核测试：默认验证行情回放、Shared transport、算法拆单、网关
MockAdapter 和成交回报；开启 `LUMIN_MVP_BFF=1` 后也验证 BFF 的母单 REST/WS
入口。生产架构的订单命令目标是 `trade-manager`；trade_gateway 只通过 byte_channel 接收
南向命令。Redis 状态后端已在网关和策略引擎提供，脚本为隔离冒烟显式使用内存状态；真实
真实 LDP/CTP 适配器已实现并通过 SDK 头文件语法检查；生产联调需要在 Linux x86_64
柜台环境打开对应 CMake 开关。当前冒烟脚本继续使用 MockAdapter，以保持离线、可重复运行。
