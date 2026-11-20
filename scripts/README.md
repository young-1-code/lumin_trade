# 本地启动脚本

脚本都从仓库根目录计算路径，可以在任意目录执行。每个脚本以前台方式运行，按 `Ctrl-C` 停止；C++ 组件在缺少构建目录时会自动配置并编译，Node/Python 组件不会自动安装依赖。

## 门户与运维

```bash
bash scripts/start_trade_backend.sh       # 交易 BFF，读取 config/trade_backend.toml
bash scripts/start_admin_backend.sh       # 管理 BFF，读取 config/admin_backend.toml
bash scripts/start_ops_monitor_agent.sh   # ops-monitor-agent，读取 config/ops_monitor_agent.toml
bash scripts/start_trade_web.sh           # 交易终端，读取 config/trade_web.toml
bash scripts/start_admin_web.sh           # 管理后台，读取 config/admin_web.toml
bash scripts/start_portal.sh              # 一次启动以上五个组件
```

组件端口、BFF 地址、API 模式和 Agent 参数统一编辑对应的 `config/*.toml`。启动脚本只传入配置文件，不再接受 `PORT`、`HOST` 或 `VITE_*` 业务参数。单独启动组件时需要临时选择另一份配置，可设置 `LUMIN_CONFIG_FILE=/绝对或相对路径`。

`ops-monitor-agent` 与 `admin-backend` 的服务认证必须显式提供 `OPS_AGENT_SERVICE_TOKEN`；持久化模式不会接受空值或公开开发默认值。仅 `ADMIN_BACKEND_STORAGE=memory` 的本地测试保留 fixture 兼容。

## 交易核心

```bash
bash scripts/start_market_data.sh       # 离线行情/信号回放
bash scripts/start_strategy_engine.sh   # Shared 策略引擎
bash scripts/start_trade_gateway.sh     # 交易网关
bash scripts/start_query_gateway.sh     # 查询网关
bash scripts/start_trade_manager.sh    # 交易管理器
bash scripts/start_t0_strategy.sh       # T0 策略进程
bash scripts/start_trading_core.sh      # 核心组件按依赖顺序一起启动
```

所有组件的运行参数集中在根目录 `config/*.toml`。启动脚本只选择默认配置文件并传给组件；不再通过启动参数或环境变量覆盖业务参数。单独启动组件时可设置 `LUMIN_CONFIG_FILE=/绝对或相对路径`。编排全部交易核心时，可用 `LUMIN_TRADE_MANAGER_CONFIG_FILE`、`LUMIN_MARKET_DATA_CONFIG_FILE`、`LUMIN_STRATEGY_CONFIG_FILE`、`LUMIN_T0_CONFIG_FILE`、`LUMIN_TRADE_GATEWAY_CONFIG_FILE` 和 `LUMIN_QUERY_GATEWAY_CONFIG_FILE` 分别选择配置；未设置时使用根目录默认文件，`LUMIN_CONFIG_FILE` 作为统一覆盖兼容。

核心配置文件：`market_data.toml`、`strategy_engine.toml`、`trade_gateway.toml`、`query_gateway.toml`、`trade_manager.toml`、`t0_strategy.toml`。

根目录核心配置按生产语义提供：`trade_manager` 使用 MySQL 持久化并要求
`require_persistent_storage=true`，策略引擎和交易网关使用持久化状态。
本地内存冒烟由 `scripts/run_process_smoke.sh` 自动生成隔离配置，不会修改这些默认值。
`start_trading_core.sh` 启动前会校验所有进程的 `mode`、`topic_suffix` 和 T0 开关；
设置 `LUMIN_CORE_REQUIRE_DURABLE=1` 时还会拒绝任何内存状态配置。

核心配置中的常用字段：

| 字段 | 默认值 | 用途 |
|---|---|---|
| `mode` / `topic_suffix` | `shared` / 空 | 运行模式和 Shared 通道隔离后缀 |
| `timing.*` | 见模板 | 心跳、重试、静默与推送超时 |
| `grpc_addr` | 空 | `trade_manager.toml` 的北向命令 gRPC 或 `query_gateway.toml` 的只读回报 gRPC 监听地址 |
| `snapshot_file` / `signal_file` | `data/market_data` 下的 fixture | 行情和信号回放文件 |

Shared IPC 目录仍由 `LUMIN_SHARED_MEMORY_PREFIX` 选择，CMake 并行度仍由 `LUMIN_BUILD_JOBS` 选择；这两个是构建/运行环境设置，不是组件业务参数。

一次性进程级冒烟仍使用 `scripts/run_process_smoke.sh`；它会生成临时 TOML 配置并以 `--config` 启动各进程，自行构建、启动和清理隔离进程，不与上述常驻脚本混用。

`modules/ai_signal` 当前是 Python 推理库，没有独立 HTTP/常驻进程入口；测试方式仍是：

```bash
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/cross_selection/tests -v
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/single_timing/tests -v
```
