# T0 strategy

一期 T0 策略核心实现。模块只处理当日 T+0 数据，跨日敞开和次日回收由外部组件维护。

## 构建测试

```bash
cmake -S modules/t0_strategy -B /tmp/lumin_t0_build -DLUMIN_T0_BUILD_TESTS=ON
cmake --build /tmp/lumin_t0_build -j2
ctest --test-dir /tmp/lumin_t0_build --output-on-failure
```

## 边界

- `t0_instance_id` 是策略业务中的母单主键；线上 `parent_id` 字段承载该值。
- 子单通过 `client_order_id` 定位，进入任一终态后从在场表移除，成交结果汇总到母单。
- 通信结构全部复用 `modules/comm_base/comm`，不在本模块重复定义线上协议。
- 外部母单状态/控制消息提供当日 `available_trade_qty` 快照。
- `grid` 需要 E1/E2/E3；`flat` 和 `protect` 不受 E3 约束。
- `DORMANT`、`CLOSE_ONLY`、`SAFE` 禁止新增 `grid`；行情心跳连续 3 秒超时进入 `SAFE`。

当前模块提供 `T0Instance`、`GridBook`、`IntentGuard`、网关消息转换、预占请求生成和子单撤销请求生成，并提供进程内 `EventPump`、`T0Runtime`、`IntentSender` 和轻量 `Journal`。这些运行时组件是 byte_channel、生产级 WAL 和 RESYNC 传输适配的基础；外部母单控制消息适配仍由集成层接入。

T0 作为独立进程运行：`lumin_t0_strategy_process` 是进程入口，策略核心库不嵌入交易网关。进程宿主通过 `IProcessTransport` 接入配置订阅、行情/信号消费、网关回报消费和 `ChildOrderMsg` 发送；生产实现应在该接口后接入 byte_channel，不能在策略模块内复制协议。单次循环最多接收 1024 个事件，避免通道洪峰阻塞策略决策。

运行时最小闭环：

```text
Event → EventPump → T0Runtime → T0Instance
                              ↓
                         IntentSender
                              ↓
                    ChildOrderMsg（统一协议）
```

`Journal` 当前使用顺序文本记录验证事件顺序和回放接口，生产环境应替换为项目统一日志组件并增加 checksum、durable 和尾部截断恢复。
