# AI 信号源使用说明

## 1. 文档范围

本文说明 `modules/ai_signal` 的代码结构、调用方式和模型接入约定。系统对应《AI模型信号源架构设计》中的两个独立信号源：

- `cross_selection`：多标的截面选股预测，对应 `cross`。
- `single_timing`：单标的时序择时预测，对应 `timing`。

两个目录完全隔离，各自拥有数据契约、特征引擎、信号生成、模型注册、健康检查、预测器和运行时。两者不能互相导入运行时代码。训练和推理只依赖标准化 Bar 数据；TDX 位于 `data/tdx.py`，仅作为临时行情替代适配器，训练和预测包不会导入它。

## 2. 目录结构

```text
modules/ai_signal/
├── cross_selection/
│   ├── contracts.py       # 选股通道的数据契约
│   ├── features.py        # tick 特征和 1 分钟 bar 聚合
│   ├── signals.py         # 选股信号阈值与冷却
│   ├── model_registry.py  # 选股模型版本管理
│   ├── health.py          # 选股模型健康检查
│   ├── predictor.py       # LightGBM 接入边界
│   ├── runtime.py         # 5 分钟截面运行时
│   ├── data/               # 标准 Bar 数据和可替换数据适配器
│   └── tests/              # 选股通道测试
└── single_timing/
    ├── contracts.py       # 单票通道的数据契约
    ├── features.py        # tick 特征和 1 分钟 bar 聚合
    ├── signals.py         # 单票信号阈值与冷却
    ├── model_registry.py  # 单票模型版本管理
    ├── health.py          # 单票模型健康检查
    ├── predictor.py       # TCN 接入边界
    ├── runtime.py         # 单票时序运行时
    ├── data/               # 标准 Bar 数据和可替换数据适配器
    └── tests/              # 单票通道测试
```

根目录 `modules/ai_signal` 只作为 Python 命名空间，不放置共享业务实现。

## 3. 环境与测试

项目当前核心链路只依赖 Python 标准库。使用仓库根目录执行：

```bash
PYTHONPATH=modules python3 -m unittest discover \
  -s modules/ai_signal/cross_selection/tests -v

PYTHONPATH=modules python3 -m unittest discover \
  -s modules/ai_signal/single_timing/tests -v
```

也可以检查全部 Python 文件语法：

```bash
python3 -m compileall -q modules/ai_signal
```

TDX 数据获取额外需要 `pytdx`：

```bash
python3 -m pip install pytdx
```

如果当前环境不能访问 TDX 行情服务器，可以使用相同 CSV 格式的历史回放文件完成训练和测试。训练脚本不会导入 `pytdx`，生产模型接入应通过各自目录中的 predictor 接口完成。

## 4. TDX 数据获取、训练与测试

数据链路必须保持以下边界：

```text
TDX / CSV / 其他行情源
          │
          ▼
标准化 Bar 数据（CSV 或 BarRecord）
          │
          ▼
训练脚本 / 特征构建 / 预测运行时
```

训练脚本和预测运行时不调用 TDX，也不要求安装 `pytdx`。只有下面的数据获取命令需要 TDX 依赖；将来替换为数据库、Parquet 或行情网关时，不需要修改训练和预测逻辑。

### 4.1 获取选股数据

`category=4` 获取日线；TDX 服务支持时可以使用 `category=7` 获取 1 分钟线。

```bash
PYTHONPATH=modules python3 -m ai_signal.cross_selection.data.fetch_tdx \
  --codes 000001 600000 --count 800 --output /tmp/cross_bars.csv
```

### 4.2 训练选股基线

```bash
PYTHONPATH=modules python3 -m ai_signal.cross_selection.train \
  --input /tmp/cross_bars.csv --output /tmp/cross_model.json
```

脚本使用 1 根收益、振幅和成交量变化训练一个标准库线性 ranking 基线。

### 4.3 获取单票数据并训练

```bash
PYTHONPATH=modules python3 -m ai_signal.single_timing.data.fetch_tdx \
  --codes 000001 --count 800 --output /tmp/timing_bars.csv

PYTHONPATH=modules python3 -m ai_signal.single_timing.train \
  --input /tmp/timing_bars.csv --output /tmp/timing_model.json
```

单票训练使用下一根 bar 的涨跌方向作为标签，输出 `accuracy` 用于回放检查。

### 4.4 检查训练结果

```bash
python3 - <<'PY'
import json
for path in ("/tmp/cross_model.json", "/tmp/timing_model.json"):
    model = json.load(open(path, encoding="utf-8"))
    print(path, model["model_type"], model["metrics"], model["publishable"])
PY
```

当前脚本会将 `publishable` 设为 `false`，因为三组基线的真实对照和完整样本外评估尚未完成，训练产物不能直接用于实盘。

## 5. 选股预测使用方式

选股通道在同一个时间点接收多个标的的特征，输出每个标的的相对强弱分数。业务调度器应每 5 分钟调用一次 `predict()`。

```python
from datetime import datetime, timedelta, timezone
from ai_signal.cross_selection import (
    CrossSelectionPredictor,
    CrossSelectionRuntime,
    Tick,
)

runtime = CrossSelectionRuntime(
    codes=["000001", "600000"],
    predictor=CrossSelectionPredictor(model_version="baseline-cross"),
)

now = datetime.now(timezone.utc)
for code in ("000001", "600000"):
    runtime.on_tick(Tick(code=code, ts=now, price=10.0, volume=100))
    runtime.on_tick(Tick(code=code, ts=now + timedelta(minutes=1),
                        price=10.1, volume=80))

signals = runtime.predict()
for signal in signals:
    print(signal.as_dict())
```

`CrossSelectionPredictor.predict()` 的输入和输出约定：

```python
predict(snapshots: Mapping[str, FeatureSnapshot])
    -> dict[str, tuple[score, confidence, direction]]
```

其中：

- `score`：截面相对强弱分数，生产实现应来自 LightGBM ranking 或回归输出。
- `confidence`：`0.0` 到 `1.0` 的置信度。
- `direction`：`1`、`0` 或 `-1`。

当前 predictor 是联调基线，不代表训练模型效果。

## 6. 单票预测使用方式

单票通道按标的接收 tick，特征引擎增量维护当前 bar；业务调度器可在每个 tick 或 1 分钟 bar 更新时调用 `on_tick()`。

```python
from datetime import datetime, timezone
from ai_signal.single_timing import (
    SingleTimingPredictor,
    SingleTimingRuntime,
    Tick,
)

runtime = SingleTimingRuntime(
    codes=["000001"],
    predictor=SingleTimingPredictor(model_version="baseline-timing"),
)

signal_list = runtime.on_tick(Tick(
    code="000001",
    ts=datetime.now(timezone.utc),
    price=10.2,
    volume=100,
    bid_volume=60,
    ask_volume=40,
))

for signal in signal_list:
    print(signal.as_dict())
```

`SingleTimingPredictor.predict()` 的输入和输出约定：

```python
predict(snapshot: FeatureSnapshot)
    -> tuple[score, confidence, direction]
```

生产实现应在 `single_timing/predictor.py` 中加载 TCN encoder 和分类头，输出未来 N 分钟方向分类结果，不输出价格回归值。

## 7. 信号过滤与信号字段

每个通道都有自己的 `SignalGenerator` 和 `SignalPolicy`。默认规则：

- 置信度低于阈值时丢弃。
- 同一来源、同一标的在冷却时间内不重复推送。
- `cross` 和 `timing` 的冷却状态互不影响。
- 非有限数值、非法方向和非法置信度会被拒绝。

信号字段如下：

| 字段 | 含义 |
|---|---|
| `signal_id` | 根据来源、标的、时间、版本和分数生成的确定性 ID |
| `signal_source` | `cross` 或 `timing` |
| `code` | 标的代码 |
| `ts` | 信号时间，统一为 UTC |
| `score` | 模型分数 |
| `confidence` | 模型置信度 |
| `direction` | `1`、`0` 或 `-1` |
| `model_version` | 产生信号的模型版本 |

示例：

```python
{
    "signal_id": "...",
    "signal_source": "timing",
    "code": "000001",
    "ts": "2026-01-01T09:30:00+00:00",
    "score": 0.12,
    "confidence": 0.81,
    "direction": 1,
    "model_version": "v20261013-01",
}
```

## 8. 模型目录与发布

每个模型族使用自己的模型仓库根目录。推荐目录结构：

```text
model_store/
├── lgbm_cross/
│   └── v20261013-01/
│       ├── model.bin
│       ├── metrics.json
│       ├── config.yaml
│       └── data_lineage.json
└── tcn_timing/
    └── v20261013-01/
        ├── model.pt
        ├── metrics.json
        ├── config.yaml
        └── data_lineage.json
```

发布前必须满足：

1. 目录存在且包含 `model.*` 文件。
2. `metrics.json` 的 `publishable` 为 `true`。
3. `metrics.json` 包含 `dlinear`、`gbm_handcrafted`、`naive` 三个基线结果。
4. 通过缓存样本前向、输出形状、NaN 和延迟检查。
5. 只在盘后切换正式版本，盘中不切换模型。

加载示例：

```python
from ai_signal.cross_selection import ModelRegistry

registry = ModelRegistry("model_store")
model = registry.publish("lgbm_cross", "v20261013-01")
print(model.version)
```

`single_timing` 使用同样的注册接口，但应使用独立的模型仓库和版本配置，不能复用 `cross` 的模型文件。

## 9. 接入真实模型

### 8.1 LightGBM 选股模型

替换 `cross_selection/predictor.py` 中的占位逻辑时，应保持以下边界：

1. 初始化时加载模型文件和特征列配置。
2. `predict()` 接收同一时刻的全标的快照。
3. 对缺失特征、NaN 和标的池不一致进行显式报错或降级。
4. 输出相对 ranking 分数，不将结果解释为绝对涨跌概率。
5. 保留 `model_version`，以便信号归因。

### 8.2 TCN 单票模型

替换 `single_timing/predictor.py` 中的占位逻辑时，应保持以下边界：

1. 初始化时加载 `model.pt` 和窗口配置。
2. 使用最近 N 根 1 分钟 bar，感受野覆盖完整回看窗口。
3. 输出方向分类概率和置信度。
4. 支持后续增加因果卷积缓存，但不能改变 `predict()` 输出契约。
5. 模型异常时返回无信号，由上层监控告警。

## 10. 当前限制与后续开发

当前已完成：

- 两个模型族的代码隔离。
- tick 特征和 1 分钟 bar 聚合。
- cross/timing 独立运行时。
- 信号阈值、冷却、版本字段和确定性 ID。
- 模型注册门槛和健康检查接口。

后续需要实现：

- Parquet 历史数据读取和样本构建。
- LightGBM 训练、评估和发布脚本。
- TCN 训练、评估和流式推理缓存。
- 行情网关 gRPC 接入。
- 信号推送、归因回流和监控指标上报。

当前占位预测器只用于接口联调和回放测试，不应直接用于实盘交易。
