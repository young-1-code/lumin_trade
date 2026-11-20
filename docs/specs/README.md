# docs/specs

产品规格。放在这里的文档定义系统对外行为和设计契约：范围、架构、报文、风控规则、门户接口。改这些文件等于改规格，实现与文档冲突时以这里为准并回改代码。

不放实现计划、编码规范、调研笔记和使用手册，那些在 [`docs/`](../README.md)。

```text
docs/specs/
├── 产品说明文档.md          需求基线：范围、角色、普通委托 / 母单 / T0
├── architecture/            目标架构（进程、通道、策略、AI 信号）
├── risk/                    风控规则（闸链、监控、预占、急停）
├── portal/                  交易终端与运维后台的产品/接口设计
├── gateway/                 交易网关第一阶段设计（MockAdapter 内核）
├── trade-manager/           订单、记账、结算、对账与绩效管理组件
└── prototypes/              可打开的 HTML 原型，不是规格正文
```

## 阅读顺序

1. [产品说明文档](产品说明文档.md) — 做什么、不做什么。
2. [交易系统设计框架](architecture/交易系统设计框架.md) — 进程怎么拆、通道怎么走。
3. 按自己的模块往下：通信契约、策略、风控、门户或网关。

## 分册

### architecture

| 文档 | 内容 |
|---|---|
| [交易系统设计框架](architecture/交易系统设计框架.md) | 五个基线核心 C++ 进程 + 可选 T0 策略进程及周边服务；trade-manager 与 trade_gateway/query_gateway 双网关协作 |
| [通信数据结构设计](architecture/通信数据结构设计.md) | 帧格式、msg_type、标识符、gRPC/配置 KV。`modules/comm_base/comm` 是它的可编译投影，冲突时改代码 |
| [策略架构设计](architecture/策略架构设计.md) | 策略族、做 T 执行器与网格、拆单算法、执行质量 |
| [AI模型信号源架构设计](architecture/AI模型信号源架构设计.md) | `cross` 截面选股与 `timing` 单票择时，两套运行时隔离 |

### risk

| 文档 | 内容 |
|---|---|
| [风控设计规则](risk/风控设计规则.md) | 同步闸链、盘中监控、预占额度、急停；规则语义与代码落点 |

监管条文原文摘录不在这里，见 [`docs/research/沪深交易所异常交易行为细则解析.md`](../research/沪深交易所异常交易行为细则解析.md)。本手册引用它做对照，阈值以手册自身的规则为准。

### portal

| 文档 | 内容 |
|---|---|
| [web交易终端设计](portal/web交易终端设计.md) | 交易面页面、状态、REST `/api/v1` 与 WebSocket |
| [运维管理后台系统](portal/运维管理后台系统.md) | 管控面信息架构、权限、与交易面的隔离 |
| [admin-backend服务设计](portal/admin-backend服务设计.md) | 管理 BFF 的接口与状态机 |

页面原型：[`prototypes/lumin-ops-console.html`](prototypes/lumin-ops-console.html)。原型与本文冲突时，以本文为准。

### gateway

[gateway/README.md](gateway/README.md) 是交易网关第一阶段的入口：普通委托闭环、MockAdapter、状态机、Redis 状态镜像与恢复。它只覆盖 `trade_gateway` 的业务内核，不含双进程通道平面（通道计划在 [`docs/plans/`](../plans/)）。

### trade-manager

[trade-manager/README.md](trade-manager/README.md) 是交易管理组件的入口：统一订单命令入口、南向 IPC 路由、订单/成交记录、记账、结算、柜台对账和绩效统计。它不写 Redis 运行态，不接柜台，不替代 `trade_gateway` 的实时风控与执行。

### prototypes

| 文件 | 内容 |
|---|---|
| [lumin-architecture.html](prototypes/lumin-architecture.html) | 总体架构图 |
| [lumin-ops-console.html](prototypes/lumin-ops-console.html) | 运维管理后台页面原型，`admin-web` 的视觉依据 |
