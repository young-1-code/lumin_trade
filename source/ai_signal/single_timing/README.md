# 单票择时预测

对应架构中的 `timing` 信号源：单个标的 1 分钟 K 线序列输入，输出未来 N 分钟方向分类概率。

- 当前提供 `SingleTimingPredictor` 联调占位实现。
- `data/` 提供标准 Bar CSV 读取和临时 TDX 获取适配器；训练逻辑不依赖 TDX。
- 后续接入 TCN 因果空洞卷积、流式缓存、分类头和模型版本灰度。
- 该目录不处理多标的截面 ranking。
