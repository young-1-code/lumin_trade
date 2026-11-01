# 截面选股预测

对应架构中的 `cross` 信号源：多股票因子输入，按 5 分钟滚动窗口批量计算相对强弱 ranking。

- 当前提供 `CrossSelectionPredictor` 联调占位实现。
- `data/csv.py` 提供标准 Bar CSV 读取；`data/tdx.py` 和 `data/fetch_tdx.py` 是临时行情替代适配器。
- 训练、预测和运行时只接收标准化 OHLCV/FeatureSnapshot，不导入或依赖 TDX。
- 后续接入 LightGBM 加载、特征列校验、rank/分位数输出和模型版本灰度。
- 该目录不处理单票时序预测。
