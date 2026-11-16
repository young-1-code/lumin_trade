# AI 信号源开发计划

本目录是《AI模型信号源架构设计》的第一阶段可运行骨架。两个模型族完全隔离，各自维护契约、特征、信号、模型注册和健康检查，实现顺序按交易风险从低到高排列。训练与预测只依赖标准化行情数据，TDX 仅位于各目录的 `data/` 适配器中，作为临时数据替代方案。

## 已完成：P0 推理契约与双通道骨架

- `cross_selection/`：独立的 contracts、features、signals、model_registry、health、predictor 和 runtime。
- `single_timing/`：独立的 contracts、features、signals、model_registry、health、predictor 和 runtime。
- 两个目录之间不共享运行时代码；只有测试目录分别导入各自模块。
- `data/csv.py` 是训练默认输入；`data/tdx.py` 只负责把外部行情转换为同一 CSV/Bar 格式。

## P1：离线特征与训练管线

1. 用 Parquet 分区读取器生成统一的批量 FeatureSnapshot，确保和在线特征字段共用定义。
2. 增加未来 N 分钟方向标签、严格时间切分和防泄漏校验。
3. 接入 LightGBM cross 与 TCN timing 训练脚本；产出 `model.*`、`metrics.json`、`config.json`、`data_lineage.json`。
4. 预检强制比较 DLinear、GBM+手工时序特征、naive 三个基线。

## P2：在线接入与发布

1. 接入行情网关 gRPC adapter，按 5 分钟触发 cross、按 1 分钟收线/更新触发 timing。
2. 增加新旧版本并存、按标的灰度和盘后原子切换；盘中禁止切版本。
3. 增加只推送信号的 gRPC sink、重启重建 buffer、信号静止告警。

## P3：归因与运营

1. 读取信号日志和交易 Journal，按 `signal_id` join 子单/成交。
2. 输出模型版本命中率、收益、置信度校准和漂移指标到 `model_store/quality/`。
3. 把质量报表接入配置监控服务和运维后台。

## 当前验收

在仓库根目录执行：

```bash
PYTHONPATH=modules python3 -m unittest discover -s modules/ai_signal/tests -v
```

LightGBM、PyTorch、gRPC 和 Parquet 适配器应在 P1/P2 中加入；当前核心链路只依赖 Python 标准库，可先用于接口联调和回放测试。
