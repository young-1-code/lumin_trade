# T0 strategy

一期 T0 策略核心实现。模块只处理当日 T+0 数据，跨日敞开和次日回收由外部组件维护。

## 目录结构

```text
t0_strategy/
├── strategy/    # 网格、意图校验、T0 实例和领域类型
├── runtime/     # 事件循环与策略运行时
├── transport/   # Shared byte_channel 与线协议转换
├── main.cpp
└── tests/
```

各功能目录共置头文件和实现文件；引用使用 `t0_strategy/<功能>/<文件>`，C++ 命名空间保持不变。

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

当前模块提供 `T0Instance`、`GridBook`、`IntentGuard`、网关消息转换、预占请求生成和子单撤销请求生成，并提供进程内 `EventPump`、`T0Runtime`、`IntentSender`。Shared byte_channel 已接入进程入口；进程可将事件追加到本地 WAL（`wal_path`）并在启动时恢复实体、状态和回报去重现场。构建时启用 `-DLUMIN_T0_WITH_HIREDIS=ON` 后，可用 `redis_state=true` 把完整 WAL 镜像到 Redis；Redis 探活或恢复失败时进程拒绝启动，避免以空状态接管现场。

T0 作为独立进程运行：`lumin_t0_strategy_process` 是进程入口，策略核心库不嵌入交易网关。Shared 传输已接入固定通道：trade-manager 通过 `lumin.tm.t0.cmd` 下发 `TradeEntityCommand`，T0 通过 `lumin.t0.evt` 发布子单、撤单、预占请求和控制回执；行情/信号从 `lumin.md.snapshot` / `lumin.md.signal` 订阅，网关回报从 `lumin.gw.reports` 订阅。单次循环最多接收 1024 个事件，避免通道洪峰阻塞策略决策。

网关回报中的 `RESYNC_BEGIN/END` 进入同一事件循环。BEGIN 后仍接收并应用回报，但冻结子单决策及待发送子单，控制请求返回 `51001`；只有 END 的 `boot_id` 和实际收到的回报/预占记录数全部匹配才放行。重复 BEGIN、孤立 END、boot/count 不匹配或损坏的帧会停止进程。WAL/Redis 同时记录起止标记，启动回放遇到未闭合的 RESYNC 会拒绝恢复；这提供恢复窗口的安全边界，完整实体缺失检测和跨进程断点补偿仍需继续完善。

启用时在 `config/trade_manager.toml` 与 `config/trade_gateway.toml` 同时设置 `t0_enabled = true`，并用相同的 `topic_suffix` 启动 `scripts/start_t0_strategy.sh`。普通核心默认关闭 T0 通道，不会因未部署 T0 进程而阻塞启动。

运行时最小闭环：

```text
Event → EventPump → T0Runtime → T0Instance
                              ↓
                         IntentSender
                              ↓
                    ChildOrderMsg（统一协议）
```

WAL 记录使用版本化、十六进制编码的单行事件格式，包含控制、行情、信号、可用额度、回报、预占、RESYNC 起止事件及冻结的子单决策（含精确网格索引）。每批子单先全部提交决策，再发送到网关；任一提交失败会停止进程且不发送该批。子单 `client_order_id` 使用独立的 Snowflake worker，恢复时先从 WAL 观察已有 ID，再重发未收到 ACK、成交或原单终态回报的子单，由网关幂等吸收；撤单拒绝不作为原单送达凭证。暂停/停止控制重建待撤队列，按原单、撤单的 FIFO 顺序发送，避免原单尚未投递时先撤单。

停止控制的额度释放同样由控制日志重建，在原单与撤单全部投递之后发送，避免先释放额度导致待发送原单被网关拒绝。

本地日志仅将文件不存在视为首次启动，读取失败或中间记录损坏会拒绝恢复；未完成的最后一行在恢复时截断并同步后才允许继续追加。Redis 镜像使用单个 key 的完整 WAL 值，单次同步 SET 作为提交边界；只有完整初始化 SCAN 成功后的单写者快照可用于恢复和追加，SCAN 失败或 Redis 日志尾损坏会拒绝接管。旧版纯控制日志仍可读取；包含 T0 回报但缺少子单决策的旧日志无法还原完整订单现场，必须先对账迁移，进程会给出明确错误并拒绝运行。

这一机制覆盖 T0 进程重启的子单投递与撤单恢复，依赖网关幂等状态和回报/RESYNC 的完整性。网关完整重启后的原始成交回报持久化补发尚未实现，不能据此宣称跨组件的完整成交恢复。WAL 仍是 MVP 的事件日志，后续可增加 checkpoint 压缩、TTL/归档和完整 RESYNC 实体重放；同一 journal key 仅允许一个写进程。
