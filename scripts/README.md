# 本地启动脚本

脚本都从仓库根目录计算路径，可以在任意目录执行。每个脚本以前台方式运行，按 `Ctrl-C` 停止；C++ 组件在缺少构建目录时会自动配置并编译，Node/Python 组件不会自动安装依赖。

## 门户与运维

```bash
bash scripts/start_trade_backend.sh       # 交易 BFF，19990
bash scripts/start_admin_backend.sh       # 管理 BFF，19991
bash scripts/start_ops_monitor_agent.sh   # ops-monitor-agent，19992
bash scripts/start_trade_web.sh           # 交易终端，9990，默认 Mock
bash scripts/start_admin_web.sh           # 管理后台，9991
bash scripts/start_portal.sh              # 一次启动以上五个组件
```

组合启动时分别用 `TRADE_BACKEND_PORT`、`ADMIN_BACKEND_PORT`、`OPS_AGENT_PORT`、`TRADE_WEB_PORT` 和 `ADMIN_WEB_PORT` 改端口；单组件脚本仍可用通用的 `PORT`。

交易终端切换到真实 BFF：

```bash
VITE_API_MODE=real \
VITE_API_BASE=http://127.0.0.1:19990 \
VITE_WS_URL=ws://127.0.0.1:19990/ws \
bash scripts/start_trade_web.sh
```

Agent 默认使用本地开发凭证 `ops-agent-local-dev`，与管理 BFF 的默认配置一致。生产环境应通过环境变量覆盖 `OPS_AGENT_SERVICE_TOKEN`，不要把密钥写进脚本。

## 交易核心

```bash
bash scripts/start_market_data.sh       # 离线行情/信号回放
bash scripts/start_strategy_engine.sh   # Shared 策略引擎
bash scripts/start_trade_gateway.sh     # 交易网关，默认内存状态
bash scripts/start_query_gateway.sh     # 查询网关
bash scripts/start_t0_strategy.sh       # T0 策略进程
bash scripts/start_trading_core.sh      # 当前已实现的四个核心组件按依赖顺序一起启动；trade-manager 待实现
```

核心脚本支持这些常用变量：

| 变量 | 默认值 | 用途 |
|---|---|---|
| `LUMIN_TOPIC_SUFFIX` | 空 | 为一组 Shared 通道加隔离后缀 |
| `LUMIN_SHARED_MEMORY_PREFIX` | Linux `/dev/shm/btchanel`，macOS `$TMPDIR/lumin_trade_shared` | Shared IPC 目录 |
| `LUMIN_BUILD_JOBS` | `2` | CMake 并行编译数 |
| `LUMIN_MD_SNAPSHOTS` / `LUMIN_MD_SIGNALS` | `data/market_data` 下的离线 fixture | 行情和信号回放文件 |
| `LUMIN_TRADE_GATEWAY_GRPC_ADDR` | 空 | 启用 trade_gateway gRPC 写服务，例如 `127.0.0.1:50051` |
| `LUMIN_QUERY_GATEWAY_GRPC_ADDR` | 空 | 启用 query_gateway gRPC 服务，例如 `127.0.0.1:55054` |

一次性进程级冒烟仍使用 `scripts/run_process_smoke.sh`；它会自行构建、启动和清理隔离进程，不与上述常驻脚本混用。

`modules/ai_signal` 当前是 Python 推理库，没有独立 HTTP/常驻进程入口；测试方式仍是：

```bash
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/cross_selection/tests -v
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/single_timing/tests -v
```
