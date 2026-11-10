# T0 strategy

一期 T0 策略核心实现。模块只处理当日 T+0 数据，跨日敞开和次日回收由外部组件维护。

## 构建测试

```bash
cmake -S source/t0_strategy -B /tmp/lumin_t0_build -DLUMIN_T0_BUILD_TESTS=ON
cmake --build /tmp/lumin_t0_build -j2
ctest --test-dir /tmp/lumin_t0_build --output-on-failure
```

## 边界

- `t0_instance_id` 是策略业务中的母单主键；线上 `parent_id` 字段承载该值。
- 子单通过 `client_order_id` 定位，进入任一终态后从在场表移除，成交结果汇总到母单。
- 通信结构全部复用 `source/core/comm`，不在本模块重复定义线上协议。
- 外部母单状态/控制消息提供当日 `available_trade_qty` 快照。
- `grid` 需要 E1/E2/E3；`flat` 和 `protect` 不受 E3 约束。
- `DORMANT`、`CLOSE_ONLY`、`SAFE` 禁止新增 `grid`；行情心跳连续 3 秒超时进入 `SAFE`。

当前模块提供 `T0Instance`、网关消息转换、预占请求生成和子单撤销请求生成；EventPump、Sender、WAL、RESYNC 传输接线和外部母单控制消息适配属于后续集成阶段。
