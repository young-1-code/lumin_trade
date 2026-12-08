# 多 SDK 柜台适配抽象层设计

## 1. 目标

`modules/gateway/sdk_source` 只保存厂商 SDK 包，不应让厂商头文件、回调线程和厂商枚举进入
`GatewayCore`、`ChildOrderBridge` 或 byte_channel 契约。抽象层需要同时支持：

- 不同柜台厂商和不同协议，例如股票柜台、两融柜台、期货 CTP；
- 同一协议的多个 SDK 版本；
- 一个进程管理多个账户会话；
- 一个账户主备柜台和断线重连；
- 报单、撤单、订单/成交回报、查询和启动恢复；
- SDK 的同步返回、异步回调、线程模型和错误码差异。

第一阶段的 CTP SDK 是 `CTP-v3.7.0-Prod`，当前只提供交易接口和 Linux x86_64 动态库。它是
第一个适配器实现，不是抽象层本身。

## 2. 设计边界

```text
trade-manager / strategy_engine
              │  固定 TradeOrderCommand / ChildOrderMsg
              ▼
       trade_gateway 统一领域层
              │
      AdapterRouter + SessionManager
              │  AdapterCommand / AdapterEvent
              ├──────────────┬──────────────┐
              ▼              ▼              ▼
       CTP Adapter     Stock Adapter    Mock/Paper Adapter
              │              │              │
          厂商 SDK         厂商 SDK         测试实现
```

抽象层包含四个边界：

1. **领域边界**：统一订单、撤单、成交和连接状态；
2. **会话边界**：一个账户、一个柜台连接和一个 SDK 实例对应一个 session；
3. **插件边界**：把 SDK 初始化、字段转换和回调接入封装在厂商插件中；
4. **进程边界**：不同 SDK ABI 不能安全共存时，用独立 adapter-host 进程隔离。

适配器不负责网关风控、幂等、账本、母单/T0 状态机和 Web API。`GatewayCore` 仍是订单状态的
唯一写入者，适配器只负责把统一命令转换为厂商请求，并把厂商事实转换为统一事件。

## 3. 分层结构

建议的目录结构：

```text
modules/gateway/
├── common/                             # 双进程共享的通道平面
├── sdk_source/
│   ├── futures/                         # CTP、YIDA 等原始 SDK，只读供应物
│   └── stock/                           # LDP、ATP、MACLI 等原始 SDK，只读供应物
└── trade_gateway/
    ├── domain/                          # 统一领域模型
    ├── core/                            # 网关核心和账户路由
    ├── risk/                            # 风控
    ├── state/                           # 状态镜像与恢复
    ├── adapter/                         # 股票/期货稳定抽象和 Mock 实现
    │   ├── stock/
    │   └── futures/
    └── business/                        # 厂商 SDK 转换实现
        ├── stock/ldp/
        └── futures/ctp/
```

交易组件按功能目录组织，头文件与实现文件共置；组件内部不再创建
`include/`、`src/` 或 `lumin/<组件>` 包装目录。`adapter/` 只定义账户适配接口，
`business/` 负责具体 SDK 的字段转换和回调接入。

统一适配接口不得 include `ThostFtdc*.h`。厂商头文件只能出现在对应
`business/<product>/<vendor>/` 的实现文件或私有头文件中。

## 4. 稳定抽象接口

### 4.1 插件描述

每个适配器先提供静态描述，路由和运维可以据此判断能力，不靠字符串猜测：

```cpp
enum class AdapterKind : uint8_t { Mock, Ctp, StockLdp, VendorDefined };
enum class ProductClass : uint8_t { Spot, Margin, Future, Option };

struct AdapterDescriptor {
    AdapterKind kind;
    std::string name;             // ctp-v3.7
    std::string vendor;
    std::string protocol_version;
    std::string sdk_version;
    ProductClass product_class;
    CapabilitySet capabilities;
};
```

能力必须是位图或集合，而不是所有适配器都必须实现的巨型接口：

```cpp
enum class Capability : uint64_t {
    PlaceOrder       = 1ULL << 0,
    CancelOrder      = 1ULL << 1,
    QueryOrders      = 1ULL << 2,
    QueryTrades      = 1ULL << 3,
    QueryFunds       = 1ULL << 4,
    QueryPositions   = 1ULL << 5,
    FuturesOffset    = 1ULL << 6,
    MarginTrading    = 1ULL << 7,
    PrivateReplay    = 1ULL << 8,
    PublicReplay     = 1ULL << 9,
};
```

例如，CTP 期货适配器可以声明 `FuturesOffset` 和 `PrivateReplay`，但不能因此被当成股票
或两融适配器。

### 4.2 会话接口

`IAdapterSession` 表示一个可独立连接、登录、恢复和停止的账户会话：

```cpp
class IAdapterSession {
 public:
    virtual ~IAdapterSession() = default;
    virtual const AdapterDescriptor& descriptor() const = 0;
    virtual const SessionIdentity& identity() const = 0;
    virtual SessionState state() const = 0;
    virtual int start(const SessionConfig&, AdapterEventSink) = 0;
    virtual void stop() = 0;
    virtual SendResult submit(const OrderCommand&) = 0;
    virtual SendResult cancel(const CancelCommand&) = 0;
    virtual int request_recovery(const RecoveryRequest&) = 0;
    virtual QueryResult query(const QueryRequest&) = 0;
};
```

`submit/cancel` 的 `kAccepted` 只表示命令已经进入该 session 的发送队列或已被 SDK 接受，
不表示柜台已经成交。最终订单状态只能由异步 `AdapterEvent` 驱动。

`start` 只负责启动会话，不把登录细节暴露给网关核心。SDK 的认证、登录、结算确认和订阅
顺序由适配器自己实现。

### 4.3 工厂和注册表

```cpp
class IAdapterFactory {
 public:
    virtual ~IAdapterFactory() = default;
    virtual AdapterDescriptor descriptor() const = 0;
    virtual std::unique_ptr<IAdapterSession> create(const SessionIdentity&) = 0;
};

class AdapterRegistry {
 public:
    void register_factory(std::unique_ptr<IAdapterFactory>);
    IAdapterFactory* find(std::string_view adapter_name) const;
};
```

进程启动时先注册 `mock`、`ctp-v3.7` 等 factory，再根据配置创建 session。注册表只负责
工厂发现，不保存订单状态，也不处理回报。

## 5. 统一领域模型

### 5.1 订单命令

统一命令必须覆盖不同协议的必要语义，但不携带厂商结构体：

```cpp
struct OrderCommand {
    uint64_t cl_ord_id;           // 网关内部全局委托号
    uint64_t client_order_id;     // 引擎/上游引用
    uint64_t parent_id;
    uint32_t acct_id;
    uint32_t prod_id;
    std::string symbol;
    ProductClass product;
    Side side;
    OrderType type;
    int64_t price_e4;
    int64_t quantity;
    PositionEffect position_effect;  // spot / open / close / close_today
    HedgeType hedge;
    std::string idempotency_key;
};
```

`position_effect` 和 `hedge` 是可选的协议语义。现货适配器忽略或校验它们，期货适配器在
缺失时拒绝报单，不能隐式默认成开仓。

### 5.2 统一事件

```cpp
struct AdapterEvent {
    SessionIdentity session;
    AdapterEventKind kind;        // Session / Order / Trade / Query / Error
    uint64_t source_seq;          // 厂商序号或适配器生成序号
    int64_t received_ts_ns;
    std::variant<SessionEvent, OrderEvent, TradeEvent, QueryEvent, ErrorEvent> payload;
};
```

事件分为两层：

- **热路径字段**：订单状态、累计成交量、成交价、成交号、错误码、柜台订单键；
- **慢路径字段**：厂商原始错误文本、原始回报 JSON/二进制、诊断信息。

热路径转换为现有 `ExecutionReport`，继续走 `reports/fanout`；慢路径写入日志或
`trade-manager` 的 `broker_order/broker_fill` 原始事实表，不扩展固定 124B 消息。

### 5.3 身份映射

不能只依赖一个 `OrderRef`。统一保存以下映射：

```text
(session_id, cl_ord_id)
    ↔ (vendor_order_ref, front_id, session_id, exchange_id, order_sys_id)

(session_id, vendor_trade_id, trading_day)
    → fill_no / cl_ord_id
```

`cl_ord_id`、`report_seq`、`fill_no` 继续使用现有网关契约；厂商字段放在 Redis 状态和
trade-manager 原始事实中。网关重启后必须能够用 `OrderRef` 和 `OrderSysID` 重新绑定未终态
订单。

## 6. 线程模型和回报顺序

```text
SDK 回调线程 ──> session bounded queue ──┐
SDK 查询响应 ──> session bounded queue ──┼─> GatewayCore step thread
连接管理线程 ──> session bounded queue ──┘          │
                                                   ├─ Redis commit
                                                   ├─ 状态机迁移
                                                   └─ ExecutionReport/fanout
```

约束：

1. 厂商回调中不调用 `GatewayCore`，不写 Redis，不发布 byte_channel；
2. 一个 session 的事件在进入核心前按 `source_seq` 或接收序号排序；
3. 所有 session 最终由网关 step 线程串行提交，生成唯一 `gateway_seq`；
4. 队列满时进入 `DEGRADED`，禁止新报单并产生告警，不能静默丢回报；
5. `GatewayCore` 只在 Redis commit 成功后应用内存状态，保持当前状态镜像语义。

适配器可以内部有 SDK 工作线程，但对网关只暴露队列和事件，不暴露 SDK 线程。

## 7. SessionManager 与路由

```cpp
class SessionManager {
 public:
    SessionHandle resolve(uint32_t acct_id, ProductClass product) const;
    SendResult submit(const OrderCommand&);
    SendResult cancel(const CancelCommand&);
    void on_event(AdapterEvent&&);
};
```

路由键建议为：

```text
(acct_id, product_class, adapter_profile, trading_day)
```

路由配置必须明确，不允许根据 `symbol` 或 `biz` 自动猜测柜台。每个 session 配置：

- `session_id`；
- `acct_id` 集合；
- `adapter` 名称；
- `product_class`；
- 主/备优先级；
- 能力和允许业务类型；
- 连接和认证引用。

主备切换默认只允许在“新订单”层面切换。未完成订单不能直接转发到备柜台重报，必须先做
恢复查询和人工/规则确认，避免重复报单。

## 8. 会话状态和恢复

统一会话状态：

```text
STOPPED → CONNECTING → AUTHENTICATING → LOGGING_IN
        → SETTLEMENT_CONFIRMING → RECOVERING → READY
        → DEGRADED → RECONNECTING
```

只有 `READY` 允许新命令。启动恢复必须调用适配器能力接口：

```text
query today's orders
query today's trades
match local cl_ord_id / vendor order ref / order sys id
deduplicate vendor trades
replay missing order and trade events
mark unresolved orders UNKNOWN
enter READY
```

如果 SDK 不支持历史查询，适配器必须声明能力缺失，session 进入 `DEGRADED`，而不是把
“登录成功”当成“可交易”。

## 9. 配置和 SDK 隔离

建议配置采用 profile/session 两层：

```toml
[gateway.adapter]
default = "mock"
plugin_mode = "static" # static | dynamic

[[gateway.adapter.profile]]
name = "ctp-v3.7"
factory = "ctp-v3.7"
sdk_root = "modules/gateway/sdk_source/CTP-v3.7.0-Prod"
product = "future"

[[gateway.adapter.session]]
id = "ctp-A1001"
profile = "ctp-v3.7"
acct_id = 1001
enabled = true
front = "tcp://127.0.0.1:17001"
broker_id = "..."
investor_id = "..."
user_id = "..."
password_ref = "secret://trade/ctp/A1001/password"
auth_code_ref = "secret://trade/ctp/A1001/auth_code"
flow_path = "/var/lib/lumin/ctp/A1001"
private_topic = "resume"
public_topic = "resume"
```

密码、认证码、证书和前置地址中的敏感部分不能写入日志。`sdk_root` 只用于构建或插件加载，
运行时不把 SDK 路径传进领域层。

## 10. 构建和 ABI 策略

### 第一阶段：静态编译插件

默认使用静态编译：

```cmake
option(LUMIN_GATEWAY_ADAPTER_CTP "Build CTP adapter" OFF)
set(LUMIN_CTP_SDK_ROOT "" CACHE PATH "CTP SDK root")
```

启用后只生成 `lumin_ctp_adapter`，检查头文件、库架构和运行时 RPATH。默认 CI、macOS 和
没有 SDK 的开发机仍构建 MockAdapter。

### 第二阶段：动态插件

只有在需要独立替换 SDK 版本时才引入动态插件。动态插件边界使用 C ABI：

```cpp
extern "C" uint32_t lumin_adapter_abi_version();
extern "C" lumin_adapter_factory_v1* lumin_create_adapter_factory_v1();
```

插件加载前校验 ABI 版本、协议版本和能力集合。C++ STL、异常和厂商对象不能跨动态库边界。

### 不同 SDK 版本的隔离

同一进程内同时链接多个具有相同符号名的 SDK 版本存在全局符号冲突风险。第一阶段不允许
这样做。不同 ABI 版本使用独立 `adapter-host` 进程，通过统一的内部命令/事件 IPC 接入
`trade_gateway`；同一 SDK ABI 的多个账户可以在一个 host 内管理多个 session。

## 11. CTP 适配器映射原则

CTP 类型只能在 `adapters/ctp/v3_7` 内出现：

| 统一概念 | CTP 字段 |
|---|---|
| 账户会话 | `BrokerID/InvestorID/UserID` |
| 系统订单引用 | `OrderRef` |
| 柜台订单键 | `FrontID + SessionID + OrderSysID + ExchangeID` |
| 买卖方向 | `Direction` |
| 开平 | `CombOffsetFlag` |
| 投机套保 | `CombHedgeFlag` |
| 委托价格/数量 | `LimitPrice/VolumeTotalOriginal` |
| 订单状态 | `OrderStatus/OrderSubmitStatus` |
| 成交事实 | `TradeID/Price/Volume/TradeDate/TradeTime` |
| 撤单 | `ReqOrderAction` |

CTP 的 `OnRspOrderInsert`、`OnRtnOrder`、`OnRtnTrade` 和 `OnRspOrderAction` 都转换为
`AdapterEvent`，不能直接修改统一订单状态。`ReqOrderInsert` 返回 0 只代表请求发送成功。

## 12. 错误模型

错误分三层：

```text
统一错误类别：INVALID / UNAVAILABLE / REJECTED / TIMEOUT / RECOVERY_REQUIRED
统一错误码：对外和网关状态机使用
厂商错误：vendor_code + vendor_message，慢路径保存
```

适配器必须提供错误映射表，至少区分：

- 未登录或会话未就绪；
- 参数拒绝；
- 资金/持仓/保证金不足；
- 重复报单；
- 撤单失败；
- 网络断开；
- 结算确认未完成；
- SDK 队列或请求频率限制。

原始错误文本用于诊断和审计，不作为核心状态机的判断条件。

## 13. 测试策略

抽象层必须先用契约测试约束所有适配器：

1. 生命周期：启动、就绪、断线、重连、停止；
2. 命令语义：报单、撤单、重复命令、队列满；
3. 回报语义：ACK、部分成交、全成、撤单、拒单、重复回报、乱序回报；
4. 恢复：订单查询、成交查询、未知订单、重复成交去重；
5. 能力：不支持的查询或业务类型必须返回明确错误；
6. 映射：统一字段和厂商字段的双向转换，定点价格不能发生精度丢失。

`MockAdapter` 应升级为可脚本化的 `ScriptedAdapter`，按测试脚本产生异步事件；不应在
CTP 适配器测试中依赖真实网络。真实 CTP 测试放在 Linux x86_64、仿真前置或测试柜台环境，
通过配置开关运行，不进入默认 CI。

## 14. 实施顺序

1. 抽出 `adapter_api`，把当前 `ITradingAdapter/MockAdapter` 迁移为 `MockSession`，保持现有
   测试和冒烟行为不变；
2. 在 `GatewayCore` 外增加 `SessionManager` 和 `AdapterRouter`，先只接一个 mock session；
3. 增加订单身份映射和 Redis 快照版本 2；
4. 增加 CTP v3.7 静态插件，只实现连接、登录、结算确认、订单/成交查询；
5. 在禁止报单模式下完成真实会话恢复验证；
6. 接入报单、撤单和异步回报，完成单账户仿真验证；
7. 增加多账户路由和主备策略；
8. 最后再评估动态插件和不同 SDK 版本的 adapter-host 隔离。

设计验收标准是：新增一个 SDK 时只需要新增一个 `IAdapterFactory + IAdapterSession` 实现和
配置/映射测试，不修改 `GatewayCore`、byte_channel 固定结构、trade-manager 或前端接口。
