# K 线服务设计方案

## 1. 决策与职责

基础粒度为 1 分钟，支持 `1m / 5m / 30m / 60m / 1d`。本期不引入 ClickHouse，使用本地 Parquet 文件、Arrow 写入、DuckDB 查询。

| 组件 | 职责 | 输入 |
| --- | --- | --- |
| C++ `market_data` | 标准化行情、生成 1m Bar、发布 Bar 日志 | `MdL1Snapshot`；未来可扩展逐笔适配器 |
| Python `kline_service` | 消费 1m Bar、生成高周期、Parquet 存储、历史查询和实时订阅 | C++ 的 1m Bar 日志 |
| Node `trade-backend` | 登录鉴权、REST 转发、WebSocket 订阅管理与扇出 | K 线服务私网 HTTP/WS |
| 前端 | 按股票和周期请求历史、合并实时 Bar、切换订阅 | BFF 的 REST/WS |

Python 不消费 Tick，不再提供 `/internal/quotes`，也不实现另一套行情到分钟线的算法。策略原有共享内存行情通道继续由 C++ 发布。当前未新增策略引擎的 Bar wire 消息；策略要使用低延迟 Bar 时，应在后续单独定义通信契约和订阅适配器。

## 2. 已实现的数据路径

```text
标准化 MdL1Snapshot
    ├── 原有 Shared byte_channel ──► 策略 / 网关
    │
    └── C++ 有界 SPSC 队列
              ▼
         后台 BarPipeline
           ├─ 1m 聚合
           └─ 版本化 JSONL 日志（单写者）
                       ▼ 完整行 + byte offset
              Python 日志消费者（后台线程）
                ├─ 当前 1m / 高周期缓存
                ├─ 已收盘 Bar 批次 ──► Arrow / Parquet
                └─ 检查点：消费位置 + 聚合状态
                       │
                DuckDB 查询 + 当前状态
                       ▼
                 私网 REST / WS
                       ▼
                 BFF 鉴权与扇出
                       ▼
                      前端
```

行情线程只向预分配的 65,536 项队列复制结构体，不在这条新增热路径上分配内存、加锁或操作文件。聚合、JSON 编码、文件写入和 fsync 都在 C++ 后台线程执行。队列满、磁盘错误会导致生产端显式失败，不静默丢 Bar。离线回放工具可以等待队列空间。

当前使用同机追加日志解耦两个进程，避免把 Python 的磁盘写入速度挂到共享内存行情通道的慢订阅者上。这是当前部署规模的接线实现；跨主机部署可把这层替换为持久消息流，保持 1m Bar 语义不变。

## 3. 数据口径

Bar 以 `(symbol, interval, bucket_start_ns)` 为键，包含：

- `trading_day`：`YYYY-MM-DD`；
- `bucket_start_ns / bucket_end_ns`：UTC epoch 纳秒，交易时段按上海时区解释；
- `open_e4 / high_e4 / low_e4 / close_e4`：价格 × 10,000；
- `volume`：周期成交量，股票为股，源适配器负责统一单位；
- `amount_e4`：周期成交额 × 10,000；
- `source_seq_first / source_seq_last`：源行情序号范围；
- `version`：同一 Bar 的替换版本；
- `updated_ts_ns / is_final / status / quality`：更新时间、收盘标记和质量。

对外 JSON 中价格、金额、数量、纳秒时间和源序号均为十进制字符串，避免 JavaScript 的整数精度损失。Parquet 中保留整数列，支持统计信息和条件下推。`version` 是消费侧的小整数修订号，客户端应使用它判断替换顺序，不按收到的消息次数累计成交量。

### 3.1 当前源是 L1 快照

当前实现依据 `MdL1Snapshot.last` 和累计成交量额生成分钟线，`quality` 固定为 `l1_snapshot`。快照间未观察到的成交可能包含更高或更低价格，因此 OHLC 是快照口径；不能宣称等同于交易所逐笔成交 K 线，也不把全天 `high/low` 当成每分钟的高低点。

累计量额转周期增量。开盘分钟首次接入使用当日累计值；盘中首次接入只建基线，当前分钟标记 `partial`，避免将半天成交量记到一分钟。累计值回退时本条增量记 0，并标记 `source_degraded`。后续无成交增量的静态快照不创建空分钟。

CSV 入口价格和成交额单位为元，转换成契约的 e4；成交量保持股数。仓库的日线样本或稀疏样本只能验证链路，不能生成真实的逐分钟历史。

### 3.2 交易时段和时间推进

默认 A 股时段为 09:30–11:30、13:00–15:00，午休不跨桶，周末和配置的节假日不生成 Bar。11:30、15:00 整点行情归入上一分钟。60m 以每段开市时间对齐：09:30、10:30、13:00、14:00；日 K 为当日 09:30–15:00，聚合两个交易时段的有效分钟。

`holidays` 由 C++ 与 Python 两端配置相同日期。当前不是完整交易所日历，也未实现集合竞价的独立阶段、特殊交易日和期货夜盘；正式接入应提供交易所日历及适配规则。

回放按源顺序和输入结束收尾，不使用当前系统时间关闭历史 Bar；这避免全市场跨股票交错输入时，用某只股票的时间提前关闭另一只股票。实时适配器可设置 `wall_clock=true`，在后台用系统时钟推进，并通过 `close_delay_ms` 为定时收盘保留宽限。该宽限用于定时关闭，不实现乱序缓冲；同一股票进入下一分钟后，旧分钟即收盘。重复、倒序以及已封口桶的数据被拒绝并计数；当前不在线重写 C++ 已封口分钟。

到达下一分钟或实时 watermark 越过分钟结束后生成 final。输入结束时仍未完整走完的分钟及高周期被标为 `partial` 后封口。停牌/无成交不自动填充虚假 OHLC，当前接口不提供 `include_empty`。

## 4. 高周期聚合

Python 接收的每个 1m 事件都是该分钟的完整快照。它保存当日每只股票最新的分钟版本，以替换方式更新构成项：

```text
09:30 分钟 volume=100 → volume=150 → final volume=150
5m 中该分钟始终只贡献 150，不能累计成 400。
```

聚合规则：open 取最早有效分钟，high 取最大，low 取最小，close 取最后有效分钟，volume/amount 求和。当前高周期随 1m 的未收盘更新变化，不必等一分钟结束才刷新前端。

实现缓存当日每只股票最多 240 根 1m，供重算与同日 final 修订使用，不保留完整历史。高周期版本独立递增。旧分钟修订不会使“当前 Bar”指针退回旧桶。跨交易日修订需要在独立目录离线重建，不支持直接覆盖在线历史。

当前固定维护这 5 个常用周期，已收盘结果全部物化到 Parquet；不会为每个策略或前端重复计算。以后增加任意周期时，可由 1m 查询聚合，热点周期再缓存。本期未实现任意周期参数。

## 5. 日志与恢复

C++ 日志单写者持有文件锁，每条记录包括 `schema=1 / boot_id / seq / event`：

| 事件 | 内容 |
| --- | --- |
| `begin` | 新一轮生产开始，seq=1 |
| `bar` | 一根 1m Bar 的完整快照 |
| `watermark` | 实时 `wall_clock=true` 时的收盘水位；离线回放按源顺序和 `end` 收尾，不写该事件 |
| `end` | 输入结束、拒绝记录计数、aborted 标志 |

生产者按秒 fsync，正常结束再次 fsync。突然断电存在最多一个同步窗口的数据风险，需用源行情重放修复。半行尾部会阻止 C++ 重启追加，避免拼成错误记录；离线核对后才能修复尾部。

Python 只读取换行结束的完整记录，校验 schema、boot_id 和连续 seq；半行留待下次读取。发现替换文件、截断、序号空洞或生产端 aborted 时停止消费者，健康检查返回 503。

每个提交批次：

1. 读取日志、更新当前分钟和高周期状态；
2. 生成的 final Bar 放入待落盘集合；
3. Arrow 写临时 Parquet，fsync 后原子 rename，并同步目录；
4. 所有文件完成后，原子更新检查点，保存日志文件身份、字节位置和聚合状态。

默认每 60 秒、待写集合达到 10,000 根或源输入结束时提交。未落盘的 final Bar 也可查询。文件写入失败会保留待写集合，不推进持久检查点；修复故障并重启服务后重放。若进程在文件写完而检查点尚未提交时崩溃，会重复生成相同版本，查询按键和版本去重。

Python 单独重启可以从检查点继续。**C++ 生产端当前未持久化累计基线**：如果生产端重启后输入与已消费分钟重叠，消费者显式报错，要求用源数据在新目录完整重建，不能将盘中重建的半根分钟覆盖已有结果。生产端从下一完整分钟/下一交易日继续仍遵循盘中首次接入的 partial 基线规则。自动源切换、分钟状态恢复和无损接续尚未实现。

本期日志不自动轮转或删除。归档/清理前必须确认检查点和恢复所需源范围；不能在消费者运行时替换日志。长期运行还需配置磁盘容量监控、日志归档及 Parquet 小文件合并任务。

## 6. Parquet 与 DuckDB

```text
data/market_bars/
  input/one_minute.jsonl
  checkpoint.json
  .writer.lock
  interval=1m/trading_day=2026-11-26/shard=00/part-<uuid>.parquet
  interval=5m/trading_day=2026-11-26/shard=00/part-<uuid>.parquet
  interval=30m/...
  interval=60m/...
  interval=1d/...
```

按周期、交易日、16 个稳定股票 hash 分片存储，避免 5000 只股票各自建立大量小文件。批次使用唯一文件名，文件不可变，ZSTD 压缩，按 symbol 和桶时间排序并写统计信息。临时文件不会进入查询。

查询先选择周期、日期范围和股票分片，再通过 DuckDB 的参数化 SQL 过滤股票、时间，按 `(symbol, interval, bucket_start_ns)` 选择最大 version。先取最近 `limit` 根，再按时间升序返回。最后合并待落盘 final 和内存当前 Bar。

同一数据目录仅允许运行一个 Python 写服务；只读查询通过该服务对外提供。当前没有独立 manifest 事务目录；本地文件枚举、原子发布、版本去重和检查点共同保证可恢复性。暂不支持多写者、对象存储 rename、自动 compaction 或分布式查询。

DuckDB 为嵌入式查询引擎，无需独立启动数据库。Arrow 用于构造列式表并写 Parquet。文件写入、检查点序列化和 DuckDB 查询通过后台线程执行，不在 FastAPI 事件循环直接做磁盘操作。

## 7. BFF 和前端订阅

私网服务默认监听 `127.0.0.1:8080`：

```text
GET /health
GET /api/v1/market/bars?symbol=600519&interval=5m&limit=200
WS  /ws/kline/600519/5m
```

前端使用 BFF 的同名历史接口，携带已有 Bearer token；WS 继续使用一次性 `wsToken`：

```json
{"op":"subscribe","topic":"kline:600519:5m"}
{"op":"unsubscribe","topic":"kline:600519:5m"}
```

BFF 严格校验股票、周期、时间范围、limit。相同 topic 的连接共享一个上游 WS，最后一个订阅者离开后才释放。BFF 按 topic 缓存最新权威快照，并只保留一小段快照之后的增量（不缓存多份 2000 根快照），新订阅者先拿到快照，再按快照序号回放期间产生的 `bar.update/bar.close`，避免 REST 快照返回期间丢更新或用旧快照覆盖新状态。若快照已经老到超出增量尾部覆盖范围，则重新请求 REST；没有可复用的上游快照时，BFF 以 REST 请求开始时的 topic 序号作为边界，发送快照后回放边界之后的增量。上游断线发送 `bar.gap`，自动重连并重新取得快照。

消息类型为 `bar.snapshot / bar.update / bar.close / bar.gap`。K 线使用独立的快照缓存和短增量回放，不把大快照放进通用 200 帧环；重连或 resync 重新取快照。前端序号跟踪器已支持 `bar.snapshot` 重置 topic 游标，包括 BFF 重启后的序号重置。

前端合并必须按桶键和 version 替换，快照和订阅交叠不能重复增加成交量。快照请求期间可能收到更新，图表应保留较新版本。`bar.gap` 表示数据不连续，需重取历史。切换股票/周期时取消旧 topic 再订阅新 topic。Python 的有界订阅队列溢出会发 gap 并关闭连接；BFF 对积压超过 4 MiB 的浏览器连接关闭，客户端重连恢复。

本次接通服务及 BFF 协议和前端 WS 序号支持。交易终端行情面板已优先使用 5m K 线，K 线不可用时才回退到原有逐笔样本图；K 线状态按桶键和 version 替换，不重复累计成交量。私网服务本身不承担用户登录鉴权，不应直接暴露公网。

## 8. 配置、启动和验证

```bash
# 仓库根目录
cmake -S modules/market_data -B /tmp/lumin_market_data_build
cmake --build /tmp/lumin_market_data_build -j4
ctest --test-dir /tmp/lumin_market_data_build --output-on-failure

python3 -m venv /tmp/lumin_kline_venv
/tmp/lumin_kline_venv/bin/python -m pip install -e './modules/kline_service[test]'
PYTHON_BIN=/tmp/lumin_kline_venv/bin/python bash scripts/start_kline_service.sh
# 另一终端运行原有行情/交易核心，再运行 BFF。
bash scripts/start_market_data.sh
bash scripts/start_trade_backend.sh
```

`config/market_data.toml [bars]` 控制日志路径、时间戳模式、时钟和节假日。仓库旧 fixture 需要显式 `shanghai-local` 兼容模式；真实 epoch 时间必须使用 `utc`。该转换只影响 Bar，不改原有共享内存帧的时间戳。

`config/kline_service.toml` 指定同一 journal、数据目录、flush_seconds、节假日；`config/trade_backend.toml` 设置 `kline_service_url`。各路径以进程工作目录为准，启动脚本统一切到仓库根目录。

独立离线回放，不需要启动交易核心：

```bash
PYTHONPATH=modules/kline_service /tmp/lumin_kline_venv/bin/python -m kline_service.replay \
  data/market_data/snapshots.csv \
  --bar-replay-bin /tmp/lumin_market_data_build/lumin-bar-replay \
  --timestamp-mode shanghai-local --data-root /tmp/lumin-kline-replay
```

回放目标必须是新目录，避免混入不同源历史。Python CLI 调用同一个 C++ 聚合器，没有另一份 Python Tick 算法。

```bash
LUMIN_BAR_REPLAY_BIN=/tmp/lumin_market_data_build/lumin-bar-replay \
  /tmp/lumin_kline_venv/bin/python -m pytest -q \
  -c modules/kline_service/pyproject.toml modules/kline_service/tests

cd modules/portal/backend/trade-backend
npm run typecheck
npm test
```

测试覆盖分钟 OHLC/累计增量、时间边界、重复/乱序、节假日、日志单写者与半行、1m 替换不重复累计、同日修订、断点恢复、写盘失败、查询最近 N 根、C++ 到 Parquet 端到端，以及 BFF 鉴权、共享订阅、断线重连。

## 9. 容量边界与后续

5000 只股票每天约 120 万根 1m；包含 5m/30m/60m/日 K 时，正常完整交易日约 150.5 万根。实时当前 1m 状态是 O(股票数)，Python 的当日构成项缓存是 O(股票数 × 240)，与连接数无关。磁盘容量、JSONL 带宽、检查点开销、内存和查询并发仍需用真实全市场数据压测，功能测试不能当作生产吞吐承诺。

后续优先补生产交易日历、真实行情接入、C++ 聚合状态恢复/源切换、日志归档及小文件合并。需要逐笔精确 OHLC 时补逐笔适配器；查询或回测规模增长时再评估 ClickHouse，保持现有 Bar/API 边界。
