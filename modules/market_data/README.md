# 行情与信号网关

`lumin-market-data` 是行情与信号网关的可运行回放进程。它把标准化的
AkShare 日线数据和 AI 信号 fixture 编码成通信契约中的 `MdL1Snapshot`、
`MdSignal` 帧，分别发布到 `lumin.md.snapshot` 与 `lumin.md.signal`。
进程本身使用 C++20、`byte_channel` 和 `flux-log`，不在交易热路径中加载 Python 或
AkShare；AkShare 只负责把在线数据下载成可审计、可重复回放的 CSV。

## 目录结构

```text
market_data/
├── replay/       # 回放源与行情/信号网关
├── bar/          # 1 分钟 K 线聚合与输出
├── main.cpp
├── bar_replay.cpp
└── tests/
```

头文件与实现文件按功能共置；引用使用 `market_data/<功能>/<文件>`。

## 数据格式

行情 CSV 支持两种格式。AkShare 日线的兼容格式为：

```text
symbol,ts_ns,open,high,low,last,pre_close,total_volume,total_amount
```

实验数据使用扩展格式，在 `pre_close` 后增加涨跌停、成交量额、买卖五档
和状态位：

```text
symbol,ts_ns,open,high,low,last,pre_close,upper_limit,lower_limit,
total_volume,total_amount,bid1_price,bid1_qty,...,bid5_price,bid5_qty,
ask1_price,ask1_qty,...,ask5_price,ask5_qty,status_flags
```

`ts_ns` 是 epoch 纳秒，价格使用元表示并在 C++ 入口转换成万分之一；
`pre_close` 可为空，回放器会使用该标的上一行的收盘价。AkShare 日线没有
实时五档，因此下载脚本会把扩展盘口列留空；离线实验数据填充了五档。
信号支持 JSONL
或 CSV，JSONL 字段为 `signal_id`（32 位十六进制）、`symbol`、`ts_ns`、
`direction`、`confidence_ppm`、`score`、`model_version`、`signal_source`。
`signal_source` 使用 `timing`/`cross`（也接受 `1`/`2`）；为兼容早期离线文件，
回放器仍接受同义旧字段 `source`。

## AkShare 下载

先安装可选依赖，再生成回放文件：

```bash
python3 -m pip install akshare
python3 modules/market_data/tools/fetch_akshare.py \
  --codes 600519 000001 \
  --start-date 20240101 --end-date 20240131 \
  --output /tmp/lumin-md.csv
```

下载器优先使用 AkShare 的 `stock_zh_a_hist_sina`，并自动回退到腾讯或
旧版东财接口，以适配不同 AkShare 版本及数据源限流。仓库中的
`data/market_data/akshare_daily_2024.csv` 是一次已完成的 2024 年下载，
可以直接作为回放输入。

网络下载只发生在该脚本中。生产、测试和复盘环境可以完全离线，只提交或
挂载生成的 CSV/JSONL 文件。

## 构建与回放

```bash
cmake -S modules/market_data -B /tmp/lumin_market_data_build
cmake --build /tmp/lumin_market_data_build
ctest --test-dir /tmp/lumin_market_data_build --output-on-failure

# 发布完所有回放行后退出，适合 CI 或一次性回测；先按需编辑
# config/market_data.toml 中的 snapshot_file、signal_file 和 once。
bash scripts/start_market_data.sh
```

共享内存通道默认使用 `lumin.md.snapshot` / `lumin.md.signal`。联调或并行
回放时在 `config/market_data.toml` 设置 `topic_suffix` 隔离一组通道；应先
启动行情网关，再启动订阅方。Shared 模式默认使用 `/dev/shm/btchanel`，macOS 等系统可以
通过 `LUMIN_SHARED_MEMORY_PREFIX=/tmp/lumin_trade_shared` 切换到可写目录；
所有进程必须使用同一个前缀。`--self-check`（Thread 模式）仍可在不配置
共享目录时运行离线测试。

`--self-check` 使用 Thread 模式 fixture 发布并校验一条行情和一条信号，
不需要共享内存权限或网络：

```bash
/tmp/lumin_market_data_build/lumin-market-data --self-check
```

进程使用行情网关的 `src_id=2`，两个通道共享一个 `boot_id`，每个通道都
包含心跳和单调递增的帧序号。下游通过 `FrameSubscriber` 订阅；策略引擎和
交易网关可以按需分别订阅两个通道。

## C++ 1 分钟 K 线输出

`config/market_data.toml [bars]` 启用后台 `BarPipeline`。行情线程向预分配
SPSC 队列复制 `MdL1Snapshot`，后台线程生成 1m Bar 并追加到
`data/market_bars/input/one_minute.jsonl`，由 Python K 线服务消费。原有共享
内存通道继续发布；Python 不直接订阅这条低延迟行情通道。

队列满或写盘失败会显式退出报错。离线回放按源顺序处理并在 `end` 收尾，不使用全局时间水位；实时接入可打开 `wall_clock`，由后台时钟关闭沉默分钟。日志有单写者文件锁，schema、boot_id、seq
用于消费校验；不会向崩溃留下的半行尾部继续追加。生产端当前不恢复累计基线，
重复运行同一历史输入应使用新的数据目录。当前 Bar 是 L1 快照口径，
不能视为逐笔成交的精确 OHLC。

CSV 的 `total_amount` 与价格一样，以元输入、转换为 e4；`total_volume` 为股。
真实时间戳应设置 `timestamp_mode="utc"`；默认仓库旧 fixture 的兼容模式只对
Bar 输入减去 8 小时，不修改现有共享内存行情帧。

独立回放工具不依赖共享内存订阅者：

```bash
/tmp/lumin_market_data_build/lumin-bar-replay \
  data/market_data/snapshots.csv /tmp/lumin-bars.jsonl shanghai-local
```

Python 服务、BFF 接线和恢复限制见
[完整方案](../../docs/plans/K线服务设计方案.md)及
[K 线服务说明](../kline_service/README.md)。
