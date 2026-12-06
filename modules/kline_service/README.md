# Lumin K 线服务

C++ `market_data` 负责行情到 1m 的聚合；本 Python 服务只接收 1m Bar，生成 `5m / 30m / 60m / 1d`，并提供 Parquet 存储、DuckDB 历史查询和实时订阅。

```text
C++ MdL1Snapshot → 后台 1m 聚合 → 追加 Bar 日志
                                      ↓
Python 当前 Bar / 高周期 → Arrow / Parquet → DuckDB
                                      ↓
                           BFF 鉴权 REST / WebSocket
```

完整口径和限制见 [K线服务设计方案](../../docs/plans/K线服务设计方案.md)。当前源是 L1 快照，OHLC 为快照口径，`quality=l1_snapshot`。离线回放按源顺序收尾；只有实时 `wall_clock=true` 才使用墙上时钟 watermark。尚未实现生产端重启时的分钟基线恢复；重叠源输入会显式报错，需在新目录重建，不能用半根分钟覆盖历史。

## 安装与启动

从仓库根目录运行：

```bash
cmake -S modules/market_data -B /tmp/lumin_market_data_build
cmake --build /tmp/lumin_market_data_build -j4
python3 -m venv /tmp/lumin_kline_venv
/tmp/lumin_kline_venv/bin/python -m pip install -e './modules/kline_service[test]'
PYTHON_BIN=/tmp/lumin_kline_venv/bin/python bash scripts/start_kline_service.sh
```

`start_portal.sh --single-port` 会自动启动这个内部服务；如果使用系统 Python，先执行
`python3 -m pip install -e './modules/kline_service[test]'`，或通过 `PYTHON_BIN` 指定已安装
依赖的 Python 3.11+ 环境。

另一终端运行 `bash scripts/start_market_data.sh` 或原有交易核心启动脚本。Python 可以先启动等待日志；交易热路径不依赖 Python 的启动顺序。

- `config/market_data.toml [bars]`：启用 C++ Bar 输出、日志路径、时间戳模式、时钟和节假日。
- `config/kline_service.toml`：同一日志路径、Parquet 根目录、提交间隔和节假日。
- `config/trade_backend.toml kline_service_url`：BFF 上游地址。

真实 epoch 时间使用 `timestamp_mode="utc"`。旧仓库 fixture 使用 `shanghai-local`，只在 Bar 适配层做显式兼容转换。两端节假日列表须一致。默认工作日历未包含真实节假日，正式接入需提供交易所日历。

## 离线回放

Python CLI 调用构建出的 C++ 聚合器，目标须为新目录：

```bash
PYTHONPATH=modules/kline_service /tmp/lumin_kline_venv/bin/python -m kline_service.replay \
  data/market_data/snapshots.csv \
  --bar-replay-bin /tmp/lumin_market_data_build/lumin-bar-replay \
  --timestamp-mode shanghai-local \
  --data-root /tmp/lumin-kline-demo
```

日线/稀疏 fixture 只用于验证链路，无法还原真实的分钟历史。

## 查询与订阅

私网服务（默认 127.0.0.1:8080）：

```text
GET /health
GET /healthz
GET /readyz
GET /metrics
GET /api/v1/market/bars?symbol=600519&interval=5m&limit=200
WS  /ws/kline/600519/5m
```

`/healthz` 是进程存活检查；`/readyz` 只有在已发现行情 Bar 日志且没有消费错误时返回
200。服务刚启动、等待 `market_data` 创建日志时，`/healthz` 返回 200 而 `/readyz` 返回
503。`/metrics` 提供消费位点、处理记录数、输出 Bar 数和落盘失败数等 Prometheus 指标。

浏览器通过 BFF 的 `GET /api/v1/market/bars` 查询，使用已有 Bearer token；WebSocket 在已有 `/ws?token=<wsToken>` 连接中发送：

```json
{"op":"subscribe","topic":"kline:600519:5m"}
{"op":"unsubscribe","topic":"kline:600519:5m"}
```

接收 `bar.snapshot / bar.update / bar.close / bar.gap`。同一根 Bar 按 version 替换；金额、数量、纳秒时间及源序号是字符串。收到 gap 后重新取快照。BFF 为同一股票和周期共享上游连接，缓存最新快照并回放快照后的短增量尾部；尾部无法覆盖时重新请求历史，最后一个订阅者退出才释放。

已收盘 Bar 默认每 60 秒批量落盘，期间仍可查询；检查点在落盘之后提交。Python 重启从该位置恢复。日志只追加，不自动轮转；不要在线替换、截断或删除恢复依赖的文件。磁盘错误会停止消费并使健康检查返回 503，修复后重启重放。

## 验证

```bash
ctest --test-dir /tmp/lumin_market_data_build --output-on-failure
LUMIN_BAR_REPLAY_BIN=/tmp/lumin_market_data_build/lumin-bar-replay \
  /tmp/lumin_kline_venv/bin/python -m pytest -q \
  -c modules/kline_service/pyproject.toml modules/kline_service/tests
```

设置 `LUMIN_BAR_REPLAY_BIN` 后会执行 C++ → 日志 → Python → Parquet 的端到端测试。未构建该可执行文件时，这项测试会明确 skip。
