# strategy_engine

独立的算法拆单执行进程，复用 `modules/comm_base/comm` 的线上消息结构。

当前实现包含：

- TWAP：按时间窗均匀切片，支持单片笔数上限和确定性抖动；
- POV：按行情累计成交量增量 × 参与率计算目标量，并受对手盘深度上限约束；
- VWAP：按行情累计成交量曲线分配切片，并用时间曲线追赶薄量行情；
- Smart：根据累计成交量、剩余时间和买卖盘深度不平衡自适应参与率；
- 母单生命周期：create/start/pause/resume/stop/amend；
- 子单生成、成交累计、部分成交、完成/到期、暂停和终止撤单；
- 启动前资金/券源预占，子单消耗、拒绝回滚和终止/到期释放；
- `ParentStateMsg`、`ProgressSnapshotMsg`、`ChildOrderMsg`、`ChildCancelMsg` 和 `CtrlAck` 输出；
- `StrategyProcess` 输入/输出传输抽象，以及可用于本地联调的 stdin 文本协议；配置文件的 `mode = "shared"` 接入真实 byte_channel Shared 通道。

## 目录结构

```text
strategy_engine/
├── execution/  # 拆单执行器
├── runtime/    # 进程事件循环
├── transport/  # Shared byte_channel 传输
├── state/      # 状态快照与恢复
├── domain/     # 领域类型
├── main.cpp
└── tests/
```

头文件与实现文件按功能共置；引用使用 `strategy_engine/<功能>/<文件>`，C++ 命名空间保持不变。

进程构建和测试：

```bash
cmake -S modules/strategy_engine -B /tmp/lumin_strategy_engine_build
cmake --build /tmp/lumin_strategy_engine_build -j2
ctest --test-dir /tmp/lumin_strategy_engine_build --output-on-failure
/tmp/lumin_strategy_engine_build/lumin-strategy-engine --self-check
```

进程级联调使用 `config/strategy_engine.toml` 中的 `mode = "shared"`：策略引擎订阅 `lumin.gw.reports` 与
`lumin.md.snapshot`，并发布 `lumin.eng.evt`。生产架构中 `lumin.gw.reports`
由策略引擎和 trade-manager 共同订阅，`lumin.eng.evt` 由 trade_gateway 和
trade-manager 共同订阅；trade-manager 只记录和投影，不再次转发策略子单。可用配置中的 `topic_suffix` 隔离
并行回放；Shared 模式默认使用 `/dev/shm/btchanel`，也可以通过
`LUMIN_SHARED_MEMORY_PREFIX=/tmp/lumin_trade_shared` 指定其他可写的绝对路径。

```bash
bash scripts/start_strategy_engine.sh
```

默认进程从 stdin 读取命令并向 stdout 输出事件。示例：

```text
create 42 twap 7 1 600519 buy 100 0 9223372036854775807 10000 2
start 42
market 600519 1 16880000 10000 1000 1000 1000 1000 1000 1000 1000
```

`IProcessTransport` 仍是算法层的传输边界；`SharedTransport` 已将线上
`EntityCtrl`/`ExecutionReport`/`MdL1Snapshot` 映射到该接口，并将执行器输出
编码到 `lumin.eng.evt`。当前 MVP 已由 trade_gateway 的 ChildOrderBridge 接收
子单并通过 MockAdapter 产生回报；query_gateway 和 trade-backend 会把母单状态、
进度和成交回报转成 WS 事件。预占当前使用网关同步记账 MVP，真实账户/券源服务和
完整历史成交量曲线仍待后续接入。
