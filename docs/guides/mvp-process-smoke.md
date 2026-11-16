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

这条链路是当前 MVP：已验证行情回放、Shared transport、算法拆单、网关
MockAdapter 和成交回报。脚本默认不启动 BFF；需要验证异步回报接入时，单独启动
trade-backend 并设置 `QUERY_GATEWAY_GRPC_ADDR`。真实 LDP/CTP、Redis 和生产柜台仍待接入。
