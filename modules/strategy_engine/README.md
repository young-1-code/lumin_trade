# strategy_engine

独立的算法拆单执行进程，复用 `modules/comm_base/comm` 的线上消息结构。

当前实现包含：

- TWAP：按时间窗均匀切片，支持单片笔数上限和确定性抖动；
- POV：按行情累计成交量增量 × 参与率计算目标量，并受对手盘深度上限约束；
- 母单生命周期：create/start/pause/resume/stop/amend；
- 子单生成、成交累计、部分成交、完成/到期、暂停和终止撤单；
- `ParentStateMsg`、`ProgressSnapshotMsg`、`ChildOrderMsg`、`ChildCancelMsg` 和 `CtrlAck` 输出；
- `StrategyProcess` 输入/输出传输抽象，以及可用于本地联调的 stdin 文本协议。

进程构建和测试：

```bash
cmake -S modules/strategy_engine -B /tmp/lumin_strategy_engine_build
cmake --build /tmp/lumin_strategy_engine_build -j2
ctest --test-dir /tmp/lumin_strategy_engine_build --output-on-failure
/tmp/lumin_strategy_engine_build/lumin-strategy-engine --self-check
```

默认进程从 stdin 读取命令并向 stdout 输出事件。示例：

```text
create 42 twap 7 1 600519 buy 100 0 9223372036854775807 10000 2
start 42
market 600519 1 16880000 10000 1000 1000 1000 1000 1000 1000 1000
```

`IProcessTransport` 是 byte_channel 的接入边界；当前仓库缺少外部 `modules/comm_base/byte_channel`，因此本模块不把该依赖写死在核心库中。
