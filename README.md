# lumin

面向机构投资者（私募、公募专户、券商资管）的 A 股量化交易系统。覆盖现货、融资融券和期货，把人工委托、算法拆单和 T0 日内回转放在同一套终端与交易核心里。

本仓库同时存放产品/架构文档和分模块实现。**当前代码是可编译、可联调的骨架，不是生产交易系统**：未接入真实 LDP/CTP 柜台，不下真实单。

| 项 | 内容 |
|---|---|
| 产品基线 | [`docs/specs/产品说明文档.md`](docs/specs/产品说明文档.md) |
| 软件架构 | [`docs/specs/architecture/交易系统设计框架.md`](docs/specs/architecture/交易系统设计框架.md)（V1.5，trade-manager 与网关双进程） |
| 读者 | 产品、交易核心、门户前后端、测试、风控合规 |

## 产品范围

一个终端覆盖三类业务，能力不对称：

| 能力 | 现货 | 两融 | 期货（CTP） |
|---|---|---|---|
| 普通委托 | 支持 | 支持（六种委托） | 支持（开平/平今） |
| 算法拆单（母单 → 子单） | 支持 | 支持 | 本期不做 |
| T0 日内回转 | 支持（底仓） | 支持（担保品 + 融券） | 本期不做 |

本期不做港股通和期权。期货只做普通委托。

角色分两面，域名、登录和权限互相隔离：

- **交易面**：交易员下单、建母单、监控执行、干预（启停/改单/终止）。
- **管控面**：系统管理员与风控岗管账户、柜台、阈值和审计；不接触交易密码，不走下单热路径。

## 架构

交易核心基线由五个 C++ 进程组成，T0 策略作为可选第六个进程；热路径走 `byte_channel`（同机共享内存），进程诊断统一写入 `flux-log`，周边用 gRPC / REST / WebSocket。`trade-manager` 负责北向订单入口、订单记录、南向 IPC 路由和交易后处理；查询和页面推送从交易进程拆出，避免拖慢下单和回报。

```text
  trade-web (React)                 admin-web (React, 内网独立域名)
        │ REST + WS                         │ REST
        ▼                                   ▼
        trade-backend (Node BFF)            admin-backend (Node.js)
        │ gRPC → trade-manager              │ 配置中心 / 监控 / 审计（不碰下单链路）
        ▼
  ┌─ trade-manager ── byte_channel ──┬─ trade_gateway（风控/柜台）
  │       │                           └─ 策略引擎（拆单 + T0）
  │       └── MySQL：订单/成交/记账/结算/对账/绩效
  │
  ├─ trade_gateway ── lumin.gw.reports(通用多订阅) ──► 策略引擎 + trade-manager
  ├─ 策略引擎 ── lumin.eng.evt(通用多订阅) ──► trade_gateway + trade-manager
  └─ trade_gateway ── lumin.gw.fanout ──► query_gateway（只读副本、查询、推送）
  │
  └── 行情与信号网关 ◄── gRPC ── AI 模型服务（Python，只出信号、不碰账户）
            ▲
       LDP 行情 / CTP 行情；柜台侧 LDP（现货/两融）+ CTP（期货）
```

进程间报文以 [`docs/specs/architecture/通信数据结构设计.md`](docs/specs/architecture/通信数据结构设计.md) 为单一事实源，可编译投影在 `modules/comm_base/comm`。基础公共组件集中在 `modules/comm_base`，其中 `byte_channel` 和 `flux-log` 作为 Git 子模块提供。线上结构只增不改不删。

交易写入的南向入口只有 `trade-manager` 的 gRPC；`query_gateway` 保留只读的 ReportStream/GetFills gRPC，`trade_gateway`、`strategy_engine`、`t0_strategy` 和 `market_data` 均不监听业务 gRPC，只使用 Shared `byte_channel`。

主要通道：

| topic | 方向 | 作用 |
|---|---|---|
| `lumin.tm.gateway.cmd` | trade-manager → trade_gateway | 普通委托、撤单和网关控制命令 |
| `lumin.tm.strategy.cmd` | trade-manager → strategy_engine | 母单和算法策略控制命令 |
| `lumin.tm.t0.cmd` | trade-manager → t0_strategy（可选） | T0 实例控制命令 |
| `lumin.eng.evt` | strategy_engine → trade_gateway + trade-manager | 算法子单、撤单、预占、母单状态/进度；通用多订阅 |
| `lumin.t0.evt` | t0_strategy → trade_gateway + trade-manager（可选） | T0 子单、撤单、预占和控制回执；通用多订阅 |
| `lumin.gw.reports` | trade_gateway → 策略引擎 + trade-manager | 回报、控制回执、RESYNC；通用多订阅 |
| `lumin.gw.fanout` | trade_gateway → query_gateway | 线级投影，供只读副本与页面推送 |
| `lumin.md.snapshot` / `lumin.md.signal` | 行情网关扇出 | L1 快照与 AI 信号 |

## 仓库结构

```text
lumin_trade/
├── docs/specs/                 产品规格：需求、架构、契约、原型（改这里等于改规格）
│   ├── architecture/        系统 / 通信 / 策略 / AI 信号架构
│   ├── risk/                风控规则
│   ├── portal/              交易终端与管理后台设计
│   ├── gateway/             交易网关第一阶段设计
│   ├── trade-manager/       订单入口、IPC 路由、交易历史与结算设计
│   └── prototypes/          架构图与后台页面原型
├── docs/                    工程资料：规范、手册、调研、实现计划（不改产品规格）
│   ├── standards/  guides/  research/  plans/
├── data/                    离线行情、Bar、Tick 与 AI 信号实验数据
└── modules/                 可独立构建或部署的工程模块
    ├── comm_base/
    │   ├── comm/            通信契约（header-only，C++17）
    │   ├── flux-log/        统一异步日志（C++20）
    │   └── redis_cache/     Redis 两级缓存（本地读 + 异步写）
    ├── gateway/             trade_gateway + query_gateway 双进程
    ├── trade_manager/       trade-manager 组件实现（设计见 docs/specs/trade-manager）
    ├── market_data/          行情与信号网关（AkShare 回放）
    ├── kline_service/        C++ 1m Bar 消费、高周期聚合、Parquet 与 DuckDB 查询
    ├── t0_strategy/         T0 策略进程（不嵌入网关）
    ├── ai_signal/           AI 信号源（cross 选股 / timing 择时，互相隔离）
    └── portal/
        ├── frontend/        trade-web、admin-web
        └── backend/         trade-backend、admin-backend
```

`modules/comm_base/byte_channel` 和 `modules/comm_base/flux-log` 是固定版本的 Git 子模块；首次检出后运行 `git submodule update --init --recursive`。`comm` 的通道往返测试依赖 `byte_channel`，缺少子模块时会编译失败。

## 实现进度

设计文档描述的是目标架构。下表只反映本仓库里已经落地的部分。

| 模块 | 路径 | 现状 |
|---|---|---|
| 通信契约 | `modules/comm_base/comm` | 40B 帧头、引擎/网关/行情报文、定点与标的编码；尺寸在编译期冻结 |
| Redis 缓存 | `modules/comm_base/redis_cache` | 客户端抽象、本地 Map、异步命令队列；hiredis 客户端可选启用 |
| 交易/查询网关 | `modules/gateway` | C++20 + `flux-log` 双进程 Shared 通道；trade_gateway 只消费 byte_channel 交易命令，query_gateway 提供 ReportStream 读流；第一阶段业务内核使用 MockAdapter，真实柜台仍待接入 |
| 交易管理 `trade-manager` | 第一阶段核心已实现 | 北向 gRPC 适配器（可选生成绑定）、MySQL repository 边界与迁移、内存命令/outbox/订单/成交投影、自检和南向 byte_channel（普通单、算法母单、可选 T0）；不写 Redis |
| 行情与信号网关 | `modules/market_data` | C++20 + `flux-log` 回放进程，发布 L1 快照和 AI 信号；AkShare 下载脚本生成标准 CSV，真实 LDP/CTP 适配器待接入 |
| K 线服务 | `modules/kline_service` | Python 服务消费 `market_data` 的 1m Bar 日志，聚合 5m/30m/60m/1d，Parquet/DuckDB 查询，并由 trade-backend 做鉴权和 WebSocket 扇出；当前为 L1 快照口径 |
| 离线实验数据 | `data/market_data` | 多标的 L1/五档、1 分钟 Bar、Tick 和 timing/cross 信号；可直接供回放和策略测试 |
| 算法拆单引擎 | `modules/strategy_engine` | C++20 + `flux-log` 独立 `lumin-strategy-engine` 进程；TWAP/POV/VWAP/智能执行切片、母单状态机、子单/撤单/成交处理和进度上报；Shared byte_channel 已接入，真实柜台仍待接入 |
| T0 策略 | `modules/t0_strategy` | 独立 Shared byte_channel 进程；通过 `lumin.tm.t0.cmd` 接收 trade-manager 控制，通过 `lumin.t0.evt` 向 trade_gateway 发布子单/撤单/预占和回执；当前运行态由进程内实例维护，并支持 wal_path 本地 WAL 恢复；可选启用 RedisJournal 镜像 WAL，Redis 探活或恢复失败时拒绝启动 |
| AI 信号 | `modules/ai_signal` | 两套互相隔离的推理骨架，只依赖 Python 标准库。LightGBM/TCN 训练、gRPC 上下游属于后续阶段 |
| 交易终端 | `modules/portal/frontend/trade-web` | React 终端，默认内存 Mock；可切到 trade-backend |
| 交易 BFF | `modules/portal/backend/trade-backend` | Fastify，`/api/v1` + `/ws`；订单命令目标为 `trade-manager`，实时回报由 `query_gateway` 提供，未配置时使用内存账本 |
| 管理后台 | `modules/portal/frontend/admin-web` | 9991 管理端：管理账号、交易账号与资金账户、交易管理、OPS 运维监控 |
| 管理后台服务 | `modules/portal/backend/admin-backend` | Node.js 管控服务（Admin API、配置中心、监控聚合与审计模块）；生产配置使用 MySQL 管理库，测试可显式切换内存仓储 |
| 自动化运维监控 Agent | `modules/ops/monitor_agent` | Python 3.11+ 交易日只读监控、MySQL/Redis/日志备库查询白名单、可选 OpenAI 兼容诊断、Incident/outbox 和 admin-backend 推送；默认禁止动作 |

尚未在本仓库实现：完整柜台导入 worker、RESYNC 实体重放和真实 LDP/CTP 适配器、Redis 主从状态镜像。trade-manager 已提供可选 MySQL repository、订单/成交历史查询，以及可在 worker 中调用的对账/日终结算/基础绩效 MVP；没有 mysqlclient 的开发机构建仍可使用 memory 模式，但生产配置必须使用 `storage_mode=mysql`。`admin-backend` 管理域已经支持从 `config/env.toml` 读取 MySQL 并持久化管理数据；行情与信号网关已经支持 AkShare 离线数据回放；算法拆单进程已接入 Shared byte_channel；交易 BFF 的普通单和母单写路径已迁移到 trade-manager gRPC。真实柜台桥接仍待接入。

各目录的 `README.md` 写边界和命令；若与本页冲突，以该目录 README 和 `docs/specs/` 设计文档为准。

## 本地构建与测试

各模块独立构建，没有仓库级一键脚本。通信契约和 Redis 缓存使用 C++17；T0、交易网关、行情网关和算法拆单进程使用 C++20，并通过 `flux-log` 输出运行日志。

通信契约：

```bash
cmake -S modules/comm_base/comm -B modules/comm_base/comm/build
cmake --build modules/comm_base/comm/build
ctest --test-dir modules/comm_base/comm/build --output-on-failure
```

网关（含 `--self-check` 冒烟，已注册进 ctest）：

```bash
cmake -S modules/gateway -B modules/gateway/build
cmake --build modules/gateway/build
ctest --test-dir modules/gateway/build --output-on-failure
```

交易管理：

```bash
cmake -S modules/trade_manager -B /tmp/lumin_trade_manager_build
cmake --build /tmp/lumin_trade_manager_build -j2
ctest --test-dir /tmp/lumin_trade_manager_build --output-on-failure
/tmp/lumin_trade_manager_build/lumin-trade-manager --self-check
```

行情与信号网关：

```bash
cmake -S modules/market_data -B /tmp/lumin_market_data_build
cmake --build /tmp/lumin_market_data_build
ctest --test-dir /tmp/lumin_market_data_build --output-on-failure
```

离线数据实验：

```bash
python3 -m unittest data/test_offline_dataset.py -v
python3 data/generate_offline_dataset.py
```

T0：

```bash
cmake -S modules/t0_strategy -B /tmp/lumin_t0_build -DLUMIN_T0_BUILD_TESTS=ON
cmake --build /tmp/lumin_t0_build -j2
ctest --test-dir /tmp/lumin_t0_build --output-on-failure
```

AI 信号（仓库根目录执行）：

```bash
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/cross_selection/tests -v
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/single_timing/tests -v
```

交易 BFF（当前网络下 npm 官方源不可达，依赖走 npmmirror）：

```bash
cd modules/portal/backend/trade-backend
pnpm install --registry https://registry.npmmirror.com
pnpm test
```

管理后台服务（API + 控制面 worker）：

```bash
cd modules/portal/backend/admin-backend
npm test
npm start             # 组件启动统一由 scripts/start_admin_backend.sh 管理
```

K 线服务（Python 3.11+）：

```bash
python3 -m venv /tmp/lumin_kline_venv
/tmp/lumin_kline_venv/bin/python -m pip install -e './modules/kline_service[test]'
LUMIN_BAR_REPLAY_BIN=/tmp/lumin_market_data_build/lumin-bar-replay \
  /tmp/lumin_kline_venv/bin/python -m pytest -q \
  -c modules/kline_service/pyproject.toml modules/kline_service/tests
```

交易终端与管理后台（各自目录内 `npm install` 后）：

```bash
npm test
npm run build
```

所有常驻组件统一从根目录 `config/*.toml` 读取启动参数，直接使用脚本启动：

```bash
bash scripts/start_trading_core.sh   # market-data、strategy-engine、trade-gateway、query-gateway、trade-manager
bash scripts/start_portal.sh         # trade/admin BFF、K 线、ops agent、两个 Web
bash scripts/start_t0_strategy.sh    # T0 策略进程（按需）
```

端口、地址、Shared topic 后缀、回放文件和 gRPC 监听地址直接编辑对应的配置文件。启动脚本只传入 `--config FILE`（Node/Python 通过 `LUMIN_CONFIG_FILE` 选择文件），不再通过 `PORT`、`HOST` 或 `VITE_*` 传入业务参数；单独启动组件时临时切换配置可设置 `LUMIN_CONFIG_FILE`。编排全部交易核心时，可用 `LUMIN_TRADE_MANAGER_CONFIG_FILE`、`LUMIN_MARKET_DATA_CONFIG_FILE`、`LUMIN_STRATEGY_CONFIG_FILE`、`LUMIN_T0_CONFIG_FILE`、`LUMIN_TRADE_GATEWAY_CONFIG_FILE` 和 `LUMIN_QUERY_GATEWAY_CONFIG_FILE` 分别选择配置。

逐个启动时可使用 `scripts/README.md` 中的组件脚本。交易终端默认访问 `http://localhost:9990`，管理后台默认访问 `http://localhost:9991`，实际地址以 `config/trade_web.toml` 和 `config/admin_web.toml` 为准。

开发账号、验证码和本地 TOTP 只存在于对应模块 README，仅供本机联调，不能用于任何共享或生产环境。

## 文档地图

两边按「会不会改产品规格」分开，目录说明见 [`docs/specs/README.md`](docs/specs/README.md) 与 [`docs/README.md`](docs/README.md)。

产品规格（`docs/specs/`，先读根上的产品说明）：

| 文档 | 内容 |
|---|---|
| [产品说明文档](docs/specs/产品说明文档.md) | 范围、角色、普通委托 / 母单 / T0 的验收基线 |
| [交易系统设计框架](docs/specs/architecture/交易系统设计框架.md) | 进程划分、通道、网关与策略引擎 |
| [通信数据结构设计](docs/specs/architecture/通信数据结构设计.md) | 帧格式、msg_type、标识符；`comm` 与之冲突时改代码 |
| [策略架构设计](docs/specs/architecture/策略架构设计.md) | 策略族、做 T 执行器、拆单算法 |
| [AI模型信号源架构设计](docs/specs/architecture/AI模型信号源架构设计.md) | cross / timing 两个隔离信号源 |
| [风控设计规则](docs/specs/risk/风控设计规则.md) | 同步闸链、盘中监控、预占与急停 |
| [web交易终端设计](docs/specs/portal/web交易终端设计.md) | 交易终端页面与 `/api/v1`、`/ws` 契约 |
| [运维管理后台系统](docs/specs/portal/运维管理后台系统.md) | 管控面信息架构与权限 |
| [admin-backend服务设计](docs/specs/portal/admin-backend服务设计.md) | 管理 BFF 接口与状态机 |
| [gateway/](docs/specs/gateway/README.md) | 网关第一阶段：MockAdapter、状态机、Redis 状态镜像 |
| [trade-manager/](docs/specs/trade-manager/README.md) | 订单命令入口、IPC 路由、订单/成交记录、记账、结算、对账和绩效 |
| [prototypes/](docs/specs/prototypes/) | 总体架构图、运维后台页面原型 |

工程资料（`docs/` 下除 `specs/` 外的目录，不定义对外行为）：

| 文档 | 内容 |
|---|---|
| [C与C++编码规范](docs/standards/C与C++编码规范.md) | 核心代码风格 |
| [AI信号源使用说明](docs/guides/AI信号源使用说明.md) | `modules/ai_signal` 的目录、调用和测试 |
| [k线预测AI模型选型深度调研](docs/research/k线预测AI模型选型深度调研.md) | 择时模型选型记录 |
| [沪深交易所异常交易行为细则解析](docs/research/沪深交易所异常交易行为细则解析.md) | 监管条文摘录，供风控对照，不是系统规则本身 |
| [策略引擎开发方案](docs/plans/策略引擎开发方案.md) | T0 一期、拆单二期的实施顺序 |
| [plans/](docs/plans/) | 通信契约、网关双进程、交易终端 UI 的任务级实现计划 |

模块级命令和边界以各目录 `README.md` 为准，不必把细节再抄回本页。

## 开发约定

- 热路径报文以 `docs/specs/architecture/通信数据结构设计.md` 为准。`modules/comm_base/comm` 是它的可编译投影：字段名、顺序、类型不在代码里「优化」。变更只增字段、升 `version`、登记表只顺延不复用。
- T0、网关业务内核不要在模块内复制线上协议，复用 `comm`。
- AI 信号源两个目录禁止互相导入运行时代码，也不读取账户或成交。
- 交易 BFF 与管理 BFF 分开部署。管理面不直连下单链路；阈值和急停经配置中心下发生效。
- 金额在 BFF 与终端之间以字符串传输（int64 万分之一、比例 ppm），运算用整数，不用浮点。
