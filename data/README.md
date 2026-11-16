# 离线行情实验数据

本目录提供不依赖网络的回放和策略实验数据。字段按《通信数据结构设计》
以及当前 C++/Python 代码的实际读取方式组织：

| 文件 | 内容 | 行数 |
|---|---|---:|
| `market_data/snapshots.csv` | 多标的 5 分钟 L1 快照、涨跌停、累计成交量额、买卖五档、状态位 | 300 |
| `market_data/bars_1m.csv` | 1 分钟 OHLCV Bar，供 timing/cross 特征实验 | 900 |
| `market_data/ticks.csv` | Tick 价格、成交量、买卖价量 | 900 |
| `market_data/signals.jsonl` | timing/cross 两类 `MdSignal` 样本 | 24 |
| `market_data/manifest.json` | 标的、时间范围和行数清单 | — |

数据覆盖 `600519`、`000001`、`300750`、`601318` 和 `IF2612`，时间范围为
2024-01-02 至 2024-01-06。快照中的价格使用元表示，回放器会转换为线上
万分之一定点；`md_seq` 按标的递增，`recv_ts_ns` 在当前回放器中按行情时间
初始化。盘口数据包含五档买卖价量，第一根记录带集合竞价状态位，累计成交量
单调递增，适合验证 POV 差分、价格保护、行情静止和信号归因逻辑。

当前环境没有安装 AkShare 且无法访问网络，因此这些文件由
`generate_offline_dataset.py` 使用标准库确定性生成，数据来源标记为
`synthetic offline fixture`，不代表真实市场价格。联网环境可先用
`source/market_data/tools/fetch_akshare.py` 下载真实日线，再按需要补充盘口
或替换回放文件：

```bash
python3 data/generate_offline_dataset.py
python3 source/market_data/tools/fetch_akshare.py \
  --codes 600519 000001 300750 601318 \
  --start-date 20240101 --end-date 20240131 \
  --output data/market_data/akshare_daily.csv
```

生成器可重复执行，适合 CI 和本地实验。行情回放进程使用扩展快照格式：

```bash
/tmp/lumin_market_data_build/lumin-market-data \
  --replay data/market_data/snapshots.csv \
  --signals data/market_data/signals.jsonl --once
```
