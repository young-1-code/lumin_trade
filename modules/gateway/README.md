# modules/gateway — 交易与查询网关

本目录是交易系统网关的实现位置(框架 §1.2):按「交易面 / 查询面」
拆成两个进程,共用一套 byte_channel 帧平面与 comm 契约。`trade_gateway`
承担引擎事件处理、回报与线级投影;`query_gateway` 只读消费投影并重建
查询副本。原单进程 `trade_gateway` 的业务内核保留在
`trade_gateway/`(第一阶段领域模型/状态机/Redis 状态镜像/风控)，并由
`trade_gw_app.h` 通过 byte_channel 接入子单、撤单、预占和母单事件。`trade_gateway`
不提供业务 gRPC；写命令统一由 trade-manager 路由，查询侧 gRPC 只在
`query_gateway` 提供。

业务内核的 `RedisStateStore` 使用工程内 `lumin::redis::RedisCache`：订单、幂等
索引、回报去重集合和序号编码为一个版本化快照，使用同步 `put_sync` 作为
Redis ACK 提交边界；每个版本另写事件键供慢路径投影。快照损坏时网关保持只读，
不会启动适配器或接受新委托。

## 目录结构

```
modules/gateway/
├── common/                 # 双进程共享的通道平面(header-only)
│   ├── topics.h            # topic/容量/最大帧体常量(锚 §2.4)
│   ├── boot.h              # boot_id 生成(epoch ns)
│   ├── frame_publisher.h   # 建通道/陈旧 shm 恢复/推送/心跳/拥塞超时
│   └── frame_subscriber.h  # 订阅重试/两段式取帧/seq·boot·静默跟踪
├── trade_gateway/
│   ├── trade_gw_app.h      # 三通道接线 + fanout 投影 + RESYNC 触发
│   ├── main.cpp            # lumin-trade-gw
│   ├── core/               # 订单状态、账户路由和回报归一化
│   ├── risk/               # 基础风控
│   ├── state/              # Redis 状态快照
│   ├── adapter/            # 股票/期货统一适配接口
│   └── business/           # LDP/CTP 厂商实现
├── query_gateway/
│   ├── replica_store.h     # 母单/进度/T0/成交只读副本数据结构
│   ├── query_transport.h   # fanout Thread/Shared 接线、取帧和重订阅
│   ├── query_projection.h  # 帧投影、RESYNC、epoch/version、账户过滤快照
│   ├── query_gw_app.h      # 组合传输层与投影层，单线程 step 驱动
│   └── main.cpp            # lumin-query-gw
└── tests/                  # 通道平面/两个 App/e2e/业务内核回归
```

交易组件按功能目录组织，头文件与实现文件共置；组件内部不再创建
`include/`、`src/` 或 `lumin/<组件>` 包装目录。

`lumin-trade-gw` 只使用 byte_channel，不编译或监听业务 gRPC 端口。生产架构中
Web → BFF → trade-manager，trade-manager 再通过 `lumin.tm.*` byte_channel
投递到网关。查询侧的 gRPC 只由独立的 `lumin-query-gw` 提供，监听地址配置在
`config/query_gateway.toml`，不通过启动参数传入。
部署到非本机地址时，同时设置 `grpc_token`（或环境变量
`LUMIN_QUERY_GATEWAY_GRPC_TOKEN`）；BFF 通过 `query_gateway_grpc_token` 或
`QUERY_GATEWAY_GRPC_TOKEN` 发送 `x-lumin-service-token` 元数据。未配置 token
的 gRPC 仅允许监听回环地址。

同一地址上的 `lumin-query-gw` 同时提供查询侧的
`ReportStream.Subscribe` 和 `QueryService.GetFills`。`GetFills` 从最近 1024
条回报镜像中只返回成交回报，`account_id=0` 查询全部账户；`limit=0` 默认
100、最大 1000，使用响应中的 `epoch` 与最后一个 `report_seq` 继续分页。
网关发生 RESYNC 后 epoch 会变化，调用方应丢弃旧游标重新查询。

`query_gateway` 的职责边界与 `trade_gateway` 对齐：`QueryGwApp` 只负责进程级
生命周期和单线程驱动；`QueryTransport` 管理 fanout 的 Thread/Shared 接线、两段式
取帧、boot 变化后的重订阅；`QueryProjection` 管理 `ReplicaStore`、RESYNC 清空、
查询 epoch/version 和账户过滤。gRPC 服务只读取投影层复制出的快照，不参与 IPC
生命周期，也不直接修改副本。这样可以在不改变查询 API 的前提下替换传输实现或
增加其他只读投影。

macOS 可先安装 `brew install grpc protobuf`，再重新配置构建目录：

```bash
cmake -S modules/gateway -B /tmp/lumin_gateway_build
cmake --build /tmp/lumin_gateway_build -j2
```

行情与信号网关位于同级目录 `modules/market_data`，由独立的
`lumin-market-data` 进程负责发布 `lumin.md.snapshot` 和
`lumin.md.signal`。它先支持 AkShare 生成的离线 CSV/JSONL 回放，后续再把
真实 LDP/CTP 行情适配器接入同一个发布接口。

交易柜台适配器位于 `trade_gateway/business`：LDP 和 CTP 已按
`IStockAdapter/IStockRuntime` 与 `IFuturesAdapter/IFuturesRuntime` 实现登录、登出、报单、撤单、委托主推、成交主推和委托查询。
默认构建不加载厂商 SDK；Linux x86_64 部署构建时可分别打开
`-DLUMIN_GATEWAY_WITH_LDP=ON`、`-DLUMIN_GATEWAY_WITH_CTP=ON`，并通过
`LUMIN_*_SDK_ROOT` 指向 `sdk_source`。账户凭证和前置地址仍通过账户登录命令传入，配置文件只保存 SDK 版本和可选运行目录。

## 构建与测试

```bash
cmake -S modules/gateway -B modules/gateway/build
cmake --build modules/gateway/build
ctest --test-dir modules/gateway/build --output-on-failure
./modules/gateway/build/lumin-trade-gw --help
./modules/gateway/build/lumin-trade-gw --self-check
```

如果本机安装了 hiredis，CMake 会自动启用 Redis 状态后端。网关通过
`lumin::config::load_env` 读取 `config/env.toml` 的 `redis_url`，也可以通过启动配置中的
`env_file` 字段指定配置文件；进程入口使用 `--config PATH` 选择启动配置。配置项 `memory_state = true`
仅用于隔离的本地开发和测试，默认值为 `false`，生产环境使用 Redis 持久化状态。
密码只在运行时使用，不写入日志。没有 hiredis 时仍可编译，但只有显式设置
`memory_state = true` 的隔离开发/测试配置可以启动；生产配置会拒绝以非持久化状态运行。

`--self-check` 自建带 pid 后缀的模拟生产者,跑几轮 `step` 后退出,作为
进程接线的冒烟用例(已注册进 ctest)。

## 通道接线

| topic | 生产者 | 消费者 | 容量 | 语义 |
|---|---|---|---|---|
| `lumin.tm.gateway.cmd` | trade-manager | trade_gateway | 1<<20 | 普通委托、撤单、网关控制 |
| `lumin.tm.strategy.cmd` | trade-manager | strategy_engine | 1<<20 | 母单/算法策略控制 |
| `lumin.tm.t0.cmd` | trade-manager（可选） | t0_strategy | 1<<20 | T0 实例控制 |
| `lumin.eng.evt` | strategy_engine | trade_gateway + trade-manager | 1<<21 | 通用多订阅：算法子单/撤单/预占/状态/进度 |
| `lumin.t0.evt` | t0_strategy（可选） | trade_gateway + trade-manager | 1<<21 | 通用多订阅：T0 子单/撤单/预占/控制回执 |
| `lumin.gw.reports` | trade_gateway | 引擎 + trade-manager | 1<<21 | 通用多订阅：回报、控制回执、RESYNC 标记 |
| `lumin.gw.fanout` | trade_gateway | query_gateway | 1<<21 | 0x0105–0x0107 线级投影 + 网关自产 RESYNC/心跳 |
| `lumin.md.snapshot` | 行情网关 (`lumin-market-data`) | trade_gateway / 策略引擎 | 1<<22 | 行情快照(pop-lock 消费) |
| `lumin.md.signal` | 行情网关 (`lumin-market-data`) | 策略引擎 | 1<<20 | AI 信号 |

所有通道共用 40B `MsgHeader` + 变长体、CRC32 与通道内单调 seq;
`boot_id` 变化即对端重启,消费端走「清副本/重订阅 + RESYNC」恢复。

## 进程与启动顺序

根目录 `scripts/start_trading_core.sh` 的默认顺序是 trade-manager → 行情网关
(`lumin-market-data`) → strategy-engine → trade_gateway → query_gateway。`main` 不做
跨进程等待，由 `subscribe_retry` 的无限重试承担「生产者尚未出现」
(锚 §2.5)；因此任何消费者也可以先于生产者启动。收到
SIGINT/SIGTERM 后两个进程都在下一次循环边界优雅退出。

## 当前 MVP 边界

- `0x0101–0x0104`(子单/撤单/回执/预占)已经由 strategy_engine、trade_gateway
  和 Fake Adapter 闭环；生产中 `lumin.eng.evt` 由 trade_gateway 与 trade-manager
  多订阅，manager 只记录，不再次转发；预占采用网关同步记账 MVP：资金/券源预占、子单消耗、撤单释放
  和 stop/day-end 释放均回传 `ResvEvent`。生产环境仍需将记账替换为账户/券源服务，
  `0x0105–0x0107` 按线级投影到 fanout，并通过 ReportStream 回传母单状态/进度。
- 引擎 boot 变化时向 reports/fanout 各发一对 `RESYNC_BEGIN/END`
  (`record_count=0`)；当前骨架只发送标记，实体快照重放和断点补偿仍属于后续可靠性增强。
- query_gateway 的副本完全由 RESYNC 标记驱动重建;成交镜像上限 1024 条,
  权威状态在 trade_gateway 的 Redis 主快照。
- trade_gateway 已按 `config/env.toml` 接入 RedisStateStore；子单状态使用 `state`
  快照。所有写命令均由 trade-manager 经 byte_channel 路由，网关进程不暴露 gRPC。
- 完整计划与后续任务见
  `docs/plans/2026-11-09-gateway-dual-process.md`。
