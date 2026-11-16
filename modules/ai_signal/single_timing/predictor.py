from __future__ import annotations

from .contracts import FeatureSnapshot


class SingleTimingPredictor:
    """单票时序方向预测器接口。

    生产实现应在这里加载 TCN encoder + 分类头，使用最近 N 根 1 分钟 bar
    输出未来方向概率。当前实现只用于链路联调，不代表训练后的模型效果。
    """

    def __init__(self, model_version: str = "baseline-timing") -> None:
        self.model_version = model_version

    def predict(self, snapshot: FeatureSnapshot) -> tuple[float, float, int]:
        values = snapshot.values
        price = float(values.get("price", 0.0))
        ema = float(values.get("ema", price))
        if price <= 0 or ema <= 0:
            raise ValueError("timing price and ema must be positive")
        score = price / ema - 1.0
        direction = 1 if score > 0 else -1 if score < 0 else 0
        confidence = min(1.0, abs(score) * 10.0)
        return score, confidence, direction

    def __call__(self, snapshot: FeatureSnapshot, model_version: str | None = None):
        return self.predict(snapshot)
