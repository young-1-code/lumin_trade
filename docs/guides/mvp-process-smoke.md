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

脚本要求 Linux，并且 `/dev/shm` 可写。`byte_channel` 的 Shared 实现把
共享区域映射为 `/dev/shm/btchanel/*` 文件；macOS 可以运行模块单元测试
和 Thread 模式自检，但不能用本脚本验证跨进程 Shared IPC。构建目录默认在
`/tmp/lumin_process_smoke_build`，可通过 `LUMIN_PROCESS_SMOKE_BUILD_DIR`
覆盖；行情、信号和 topic suffix 可分别用 `LUMIN_MVP_SNAPSHOTS`、
`LUMIN_MVP_SIGNALS`、`LUMIN_MVP_TOPIC_SUFFIX` 覆盖。

这条链路是当前 MVP：已验证行情回放、Shared transport、算法拆单、网关
MockAdapter 和成交回报。它还没有连接真实 LDP/CTP、Redis、BFF 或生产柜台。
