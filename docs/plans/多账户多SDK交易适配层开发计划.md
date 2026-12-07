# 多账户多 SDK 交易适配层开发计划

## 1. 目标

将 `trade_gateway` 从当前的单一 `MockAdapter` 扩展为可以在一个进程内同时管理多个股票和期货资金账户的交易网关，并逐步接入 `sdk_source` 下的真实柜台 SDK：

```text
股票：ATP、LDP、MACLI
期货：CTP、YIDA
```

本计划确定以下边界：

1. 资金账户信息由外部登录请求传入，网关不在配置文件中写死账号、密码或交易日会话信息。
2. 一个 Adapter 只代表一个资金账户和一个 SDK 会话。
3. `trade_gateway` 负责多个账户的生命周期和请求路由，内部维护“资金账户 → 账户 Adapter/SDK 会话”的映射。
4. 同一 SDK 类型的进程级初始化由 Runtime 负责；一个 Runtime 可以服务多个账户。
5. 股票和期货各自拥有一套抽象接口，厂商字段、枚举、回调线程和错误码不能泄漏到 `core`。
6. 第一阶段只建立抽象层、账户管理、Fake 链路和参考 SDK 接入框架，不把所有真实 SDK 一次性接入生产。

## 2. 当前代码与改造范围

当前 `modules/gateway/trade_gateway/business/adapter` 只有 `ITradingAdapter` 和 `MockAdapter`，接口主要覆盖 `start/stop/place/cancel`，不支持动态登录、多账户、查询委托，也没有真实 SDK Runtime。

本次改造涉及：

```text
modules/gateway/trade_gateway/business/
modules/gateway/trade_gateway/trade_gw_app.h
modules/gateway/common/
modules/comm_base/comm/                 # 增加登录/登出命令与回报契约
modules/trade_manager/                  # 增加账户会话命令的南向路由
modules/gateway/sdk_source/             # 只读供应商 SDK 包
config/trade_gateway.toml               # 仅保留非敏感的 SDK 运行参数
```

现有 Mock 和 Shared `byte_channel` 冒烟链路必须持续可用。真实 SDK 未启用时，默认构建不能依赖任何厂商头文件或动态库。

## 3. 目标模块结构

按模块组织代码，不建立独立的顶层 `runtime/` 目录。Runtime 抽象属于对应资产类别的 adapter 模块，厂商 Runtime 实现放在对应厂商的 business 模块中。

```text
modules/gateway/trade_gateway/business/
├── core/
│   ├── gateway_core                 # 订单状态、账户路由、回报归一化
│   ├── account_manager              # 多账户登录/登出和映射
│   ├── sdk_registry                 # Runtime 注册、查找和生命周期
│   ├── report_dispatcher            # 回报进入网关单一状态线程
│   └── recovery_manager             # 重连查询、补回报和对账标记
├── risk/
│   ├── common/
│   ├── stock/
│   └── futures/
├── adapter/
│   ├── stock/                       # IStockAdapter + IStockRuntime + 股票领域类型
│   └── futures/                     # IFuturesAdapter + IFuturesRuntime + 期货领域类型
└── business/
    ├── stock/
    │   ├── ldp/                     # LdpRuntime + LdpAdapter
    │   ├── atp/                     # AtpRuntime + AtpAdapter
    │   └── macli/                   # MacliRuntime + MacliAdapter
    └── futures/
        ├── ctp/                     # CtpRuntime + CtpAdapter
        └── yida/                    # YidaRuntime + YidaAdapter
```

推荐的实现组织方式是每个模块内按 `types / adapter / runtime / mapper` 分类；不要求头文件和实现文件分开。比如 `business/stock/ldp/` 内可以同时放 `ldp_adapter.*`、`ldp_runtime.*` 和 `ldp_mapper.*`，但不得把 Runtime 再拆成一个全局目录。

依赖方向固定为：

```text
core → adapter/stock、adapter/futures
business/stock/ldp   → adapter/stock
business/stock/atp   → adapter/stock
business/stock/macli → adapter/stock
business/futures/ctp → adapter/futures
business/futures/yida → adapter/futures
```

禁止以下依赖：

```text
core → 任意厂商 SDK 头文件
adapter → business
ldp → atp/macli
ctp → yida
```

厂商 SDK 头文件只能出现在对应 `business/<asset>/<vendor>` 模块中；统一抽象层中不能出现 `ThostFtdc*.h`、LDP/ATP/MACLI 原始枚举或厂商回调类名。

## 4. 抽象接口设计

### 4.1 公共约定

所有请求和事件必须携带 `fund_account_id`、`asset_class`、`vendor`、`trace_id`。网关内部订单号、厂商委托号和成交号分开保存：

```text
internal_order_id  # 网关/业务侧稳定 ID
vendor_order_id    # 柜台返回的委托号
vendor_trade_id    # 柜台返回的成交号
```

同步返回只表示 SDK 是否接受了调用，不表示最终成交结果。最终状态只能由委托主推、成交主推或查询结果确认。

统一结果类型至少包含：

```text
accepted / rejected / unavailable / invalid_state
vendor_error_code
message
request_id
```

密码、验证码、二次认证信息只在登录请求和 Adapter 内存中短暂存在，日志、Redis、MySQL、审计事件和普通回报中禁止出现明文。

### 4.2 股票抽象层

`adapter/stock` 提供股票领域请求、回报和两个抽象接口：

```cpp
class IStockRuntime {
public:
    virtual ~IStockRuntime() = default;

    // 进程级、按 SDK 类型执行一次；必须幂等。
    virtual InitResult init(const StockRuntimeConfig&) = 0;
    virtual bool initialized() const = 0;
    virtual std::unique_ptr<IStockAdapter> create_adapter(
        const FundAccountKey&) = 0;
    virtual ShutdownResult shutdown() = 0;
};

class IStockAdapter {
public:
    virtual ~IStockAdapter() = default;

    // 账户凭证和柜台会话参数由外部请求传入。
    virtual LoginResult login(const StockLoginRequest&) = 0;
    virtual LogoutResult logout() = 0;

    virtual SubmitResult place_order(const StockOrderRequest&) = 0;
    virtual SubmitResult cancel_order(const StockCancelRequest&) = 0;
    virtual QuerySubmitResult query_orders(
        const StockOrderQueryRequest&) = 0;

    virtual void set_order_push_handler(StockOrderPushHandler) = 0;
    virtual void set_trade_push_handler(StockTradePushHandler) = 0;
    virtual void set_query_handler(StockQueryHandler) = 0;
};
```

其中：

- `place_order` 是报单接口；
- `cancel_order` 是撤单接口；
- `set_order_push_handler` 接收委托主推；
- `set_trade_push_handler` 接收成交主推；
- `query_orders` 发起查询委托，结果通过 `set_query_handler` 返回，支持多条记录和完成事件；
- `login/logout` 管理单个资金账户会话。

### 4.3 期货抽象层

`adapter/futures` 提供期货领域请求、回报和同构接口。期货接口独立于股票，不能通过一组含有大量可选字段的“万能订单”兼容两类资产：

```cpp
class IFuturesRuntime {
public:
    virtual ~IFuturesRuntime() = default;
    virtual InitResult init(const FuturesRuntimeConfig&) = 0;
    virtual bool initialized() const = 0;
    virtual std::unique_ptr<IFuturesAdapter> create_adapter(
        const FundAccountKey&) = 0;
    virtual ShutdownResult shutdown() = 0;
};

class IFuturesAdapter {
public:
    virtual ~IFuturesAdapter() = default;

    virtual LoginResult login(const FuturesLoginRequest&) = 0;
    virtual LogoutResult logout() = 0;
    virtual SubmitResult place_order(const FuturesOrderRequest&) = 0;
    virtual SubmitResult cancel_order(const FuturesCancelRequest&) = 0;
    virtual QuerySubmitResult query_orders(
        const FuturesOrderQueryRequest&) = 0;

    virtual void set_order_push_handler(FuturesOrderPushHandler) = 0;
    virtual void set_trade_push_handler(FuturesTradePushHandler) = 0;
    virtual void set_query_handler(FuturesQueryHandler) = 0;
};
```

期货订单必须在 `FuturesOrderRequest` 中表达开平、平今/平昨、投机套保、合约和手数等语义；这些字段不放入股票接口。

### 4.4 Runtime 的职责

Runtime 是“每个 SDK 类型一个进程级实例”，而不是一个资金账户实例，职责仅包括：

- SDK 全局初始化和释放；
- 动态库、公共日志、公共网络线程、加密库和公共环境准备；
- 校验 SDK 版本、架构和运行目录；
- 创建同类型的账户 Adapter；
- 记录 Runtime 引用计数和初始化状态。

Runtime 不保存某个资金账户的密码、登录状态、订单映射或账户余额。账户级状态全部属于 Adapter/`AccountSession`。

## 5. 多账户管理与路由

### 5.1 账户映射

`trade_gateway` 维护账户会话表。若股票和期货的资金账户编号可能重复，键使用 `(asset_class, fund_account_id)`；若上游保证全局唯一，可以退化为单一 `fund_account_id`。

```cpp
struct AccountSession {
    FundAccountKey key;
    Vendor vendor;
    AdapterState state;
    RuntimeKey runtime_key;
    std::unique_ptr<IStockAdapter> stock_adapter;
    std::unique_ptr<IFuturesAdapter> futures_adapter;
};

std::unordered_map<FundAccountKey, AccountSession> account_sessions;
```

从 `core` 视角看，这是“资金账户 → SDK 会话”的映射；实际 SDK 对象被封装在对应的 Adapter 内，核心不直接调用厂商对象。

### 5.2 动态登录

登录请求由外部系统传入，经 `trade-manager` 路由到 `trade_gateway`：

```text
外部登录请求
  → trade-manager 鉴权、权限和审计
  → lumin.tm.gateway.cmd
  → AccountManager 校验账户键和 SDK 类型
  → SdkRegistry 获取/初始化对应 Runtime（幂等）
  → Runtime.create_adapter(account_key)
  → 绑定账户级委托/成交/查询回调
  → Adapter.login(login_request)
  → 登录成功后加入 account_sessions
```

登录失败时不得把半初始化 Adapter 放入活动表；重复登录同一账户必须返回明确的 `already_logged_in` 或执行幂等检查，不能创建第二个会话。

登录凭证来自请求，不进入 `config/*.toml`。配置文件只允许存放 SDK 路径、公共环境、连接超时、日志目录和是否启用某个厂商等非账户敏感配置。

### 5.3 动态登出

```text
logout(account_key)
  → 标记账户为 LOGGING_OUT，拒绝新报单/撤单
  → Adapter.logout()
  → 等待登出完成或超时
  → 清理账户订单号映射、回调和敏感内存
  → 从 account_sessions 删除
  → 账户引用计数归零时才允许 Runtime.shutdown()
```

单个账户登出不能停止仍被其他账户使用的 Runtime。进程退出时先登出所有账户，再按反向创建顺序释放 Runtime。

### 5.4 交易请求路由

所有普通交易、算法子单和 T0 子单都必须带账户键：

```text
命令.account_key
  → AccountManager.find(account_key)
  → 检查 Adapter 状态 == READY
  → 调用对应股票/期货 Adapter
  → 同步返回 accepted/rejected
  → 异步委托/成交主推进入网关单一状态线程
```

未登录、登出中、Runtime 未初始化、资产类型不匹配或账户被冻结时，不得调用 SDK。

## 6. 回调、查询和状态一致性

### 6.1 回调线程隔离

SDK 回调线程只做轻量字段复制、账户标识补全和入队，不执行 Redis、MySQL、IPC、风控计算或复杂日志格式化。

```text
SDK 回调线程
  → 账户级有界事件队列
  → trade_gateway 单一状态线程
  → 订单状态/幂等/Redis
  → reports/fanout byte_channel
```

队列满时必须有明确的拒绝、告警和安全降级策略，不能静默丢弃成交主推。

### 6.2 委托主推与成交主推

归一化后的委托主推至少包含：

```text
account_key
internal_order_id
vendor_order_id
symbol/contract
order_status
original_quantity / filled_quantity / leaves_quantity
vendor_error_code / message
vendor_timestamp
source = PUSH | QUERY | RECOVERY
```

归一化后的成交主推至少包含：

```text
account_key
internal_order_id
vendor_order_id
vendor_trade_id
price
quantity
trade_time
source
```

回报去重键按 SDK 会话和厂商编号设计；没有可靠厂商序号时，由 Adapter 生成会话内单调序号。重复主推不能重复更新订单、成交和资金账本。

### 6.3 查询委托

查询采用异步批次协议，至少能表达：

```text
query_started(query_id)
order_item(query_id, order)
order_item(query_id, order)
query_finished(query_id, status)
```

查询结果必须标记来源，不能无条件覆盖已经到达的实时主推。恢复阶段先查询柜台，再按内部订单号和厂商订单号关联；无法关联的柜台订单进入 `UNKNOWN`，禁止自动重报。

## 7. 与现有通信和业务模块的改造

### 7.1 通信契约

在 `modules/comm_base/comm` 增加以下命令/回报类型：

```text
GatewayAccountLogin
GatewayAccountLogout
GatewayAccountSessionReport
GatewayOrderQuery
GatewayOrderQueryItem
GatewayOrderQueryFinished
```

登录命令只在受保护的网关内部链路上传递；审计事件只记录账户标识、SDK 类型、操作者、结果和错误码，不记录密码。命令必须带幂等键，重复登录/登出不能重复创建或销毁会话。

### 7.2 trade-manager

- 北向 REST/gRPC 增加账户登录、登出和委托查询命令；
- 校验操作者权限、账户归属、资产类型和厂商配置；
- 南向通过 `lumin.tm.gateway.cmd` 转发，不直接加载 SDK；
- 持久化登录审计和会话结果，但不持久化密码；
- 接收 `trade_gateway` 的账户会话、委托主推、成交主推和查询结果，并继续写订单/成交事实。

### 7.3 trade_gateway

- 将当前单例 `MockAdapter` 改为 `AccountManager + SdkRegistry`；
- `TradeGwApp` 仍只负责 byte_channel 接线，业务线程调用 `GatewayCore`；
- 所有 Adapter 回调经过统一回报入口，继续发布到 `lumin.gw.reports` 和 `lumin.gw.fanout`；
- 保留 Mock Adapter 作为默认测试实现，不要求真实 SDK 存在即可编译和运行。

## 8. 分阶段开发计划

### 阶段 0：接口冻结与基线保护

- 固化股票/期货领域类型、错误码、账户键和回报来源枚举；
- 明确登录命令的安全边界和幂等语义；
- 记录现有 Mock、Shared IPC 和现有订单状态测试作为回归基线；
- 不改真实 SDK 包内容，`sdk_source` 只读使用。

验收：接口评审通过，旧测试全部保持通过，默认构建不依赖厂商 SDK。

### 阶段 1：抽象层与账户路由

- 新增 `IStockAdapter`、`IStockRuntime`、股票类型；
- 新增 `IFuturesAdapter`、`IFuturesRuntime`、期货类型；
- 新增 `AccountManager`、`SdkRegistry` 和 `AccountSession`；
- 将 `GatewayCore` 的报单、撤单、回报路径改为按账户路由；
- 增加登录、登出、查询委托的通信契约和 Handler；
- 保持旧 `ITradingAdapter` 的兼容包装，待迁移完成后删除。

验收：两个不同账户可同时登录；同一账户不能重复登录；订单、撤单和回报不串账户；未登录账户不能交易。

### 阶段 2：Fake Adapter 和全链路测试

- 实现 `FakeStockRuntime/FakeStockAdapter`；
- 实现 `FakeFuturesRuntime/FakeFuturesAdapter`；
- 覆盖登录、登出、报单、撤单、委托主推、成交主推和查询委托；
- 注入重复回报、主推与查询乱序、回调队列拥塞和网络断开；
- 验证 trade-manager → byte_channel → trade_gateway → 回报的真实进程链路。

验收：不加载真实 SDK 即可完成多股票账户、多期货账户和混合资产的全链路测试。

### 阶段 3：Runtime 注册与进程生命周期

- 实现按 `asset_class + vendor + sdk_version` 查找 Runtime 的注册表；
- 实现 Runtime 初始化幂等、配置冲突检测和引用计数；
- 支持一个 Runtime 服务多个账户；
- 增加最后一个账户登出后延迟释放/安全 shutdown；
- 增加进程退出、初始化失败、重复初始化和 Runtime 泄漏测试。

验收：同一 SDK 类型在进程内只初始化一次；一个账户登出不会影响其他账户；Runtime 失败不会留下可交易的半初始化账户。

### 阶段 4：参考真实 SDK

优先接入一只股票和一只期货：

```text
股票：LDP
期货：CTP
```

每个 SDK 独立实现：

- Runtime 全局初始化和释放；
- 单账户登录、登出和会话状态；
- 报单、撤单字段转换；
- 委托主推、成交主推和查询委托转换；
- 厂商错误码转换；
- 内部订单号与厂商订单号/成交号映射；
- 回调线程到账户级事件队列的桥接。

真实 SDK 联调必须在其支持的 Linux x86_64 环境执行；当前 macOS 开发机只运行 Fake/Mock 和接口测试。

### 阶段 5：接入剩余 SDK

按以下顺序推进：

```text
ATP → MACLI → YIDA
```

每个厂商只依赖自己的 SDK 和对应资产类别抽象。若旧版 OpenSSL、protobuf 或线程模型与主进程冲突，优先拆成独立 adapter-host 进程，通过稳定 IPC 接入，而不是把冲突库强行放入 `trade_gateway`。

### 阶段 6：恢复、对账和生产硬化

- 断线重连后自动查询委托并补齐缺失回报；
- 处理 SDK 重连、结算确认、交易日切换和会话过期；
- 未知柜台订单进入 `UNKNOWN` 并触发人工对账；
- 对成交主推、查询结果、Runtime 状态和账户状态做指标与告警；
- 完善敏感信息清理、优雅停机、超时和安全降级；
- 将柜台事实交给 trade-manager 的订单、成交、对账和日终流程。

## 9. 构建与配置方案

每个厂商独立构建开关：

```cmake
LUMIN_GATEWAY_WITH_LDP=OFF
LUMIN_GATEWAY_WITH_ATP=OFF
LUMIN_GATEWAY_WITH_MACLI=OFF
LUMIN_GATEWAY_WITH_CTP=OFF
LUMIN_GATEWAY_WITH_YIDA=OFF
```

默认构建只包含抽象层、Fake Adapter、现有 Mock 和回归测试。启用某个 SDK 时，只编译对应 `business/<asset>/<vendor>` 并链接该 SDK 的头文件和库。

配置文件只提供：

```text
SDK 根目录/动态库目录
公共日志目录
连接超时、回调队列容量、重连策略
启用的厂商和版本
```

账户号、密码、营业部、交易服务器会话参数和二次认证信息由登录请求传入；若某厂商需要静态环境参数，配置中只允许引用受保护的环境名或密钥标识，不直接写明文凭证。

## 10. 测试矩阵与完成标准

### 10.1 必测场景

1. Runtime 初始化、重复初始化、配置冲突和释放；
2. 股票账户登录、登出、重复登录和登录超时；
3. 期货账户登录、登出、结算确认和会话过期；
4. 两个股票账户并发报单，订单和回报不串账户；
5. 股票与期货账户同时在线，资产类型路由正确；
6. 报单、撤单、委托主推、成交主推和查询委托；
7. 回报重复、乱序、断线重连和查询补偿；
8. 回调队列满、SDK 错误、Runtime 崩溃和优雅停机；
9. trade-manager、trade_gateway、query_gateway 的 Shared IPC 全链路；
10. 未启用真实 SDK 时的默认构建和现有 MVP 回归。

### 10.2 完成标准

- 一个 `trade_gateway` 可以管理多个股票和期货资金账户；
- 每个账户对应一个独立 Adapter/SDK 会话；
- 一个 SDK Runtime 可以被多个同类型账户共享，且只初始化一次；
- 账户可由外部请求动态登录和登出，凭证不写入配置和持久化存储；
- 股票、期货分别支持登录、登出、报单、撤单、委托主推、成交主推和查询委托；
- `core` 不包含任何厂商 SDK 依赖；
- 真实 SDK 可按厂商独立启用、测试和部署；
- 现有 Mock、Shared IPC、算法拆单和 T0 回归链路保持通过；
- 断线恢复、重复回报和未知订单有明确且可观测的处理结果。

## 11. 交付物

按阶段提交以下产物：

1. 本计划对应的接口和通信契约文档；
2. 股票/期货抽象层与账户路由代码；
3. Fake Adapter、多账户单元测试和 Shared IPC 联调测试；
4. LDP/CTP 参考接入及 Linux 联调记录；
5. ATP/MACLI/YIDA 接入报告或独立 adapter-host 方案；
6. 恢复、对账、监控、部署和回滚说明。

