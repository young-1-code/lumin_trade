from __future__ import annotations

from typing import Mapping

from .contracts import FeatureSnapshot


class CrossSelectionPredictor:
    """截面选股预测器接口。

    生产实现应在这里加载 LightGBM 模型，并对同一时刻的全标的特征做批量
    ranking。当前实现是可运行的基线占位，使用标准化价格相对截面均值作为
    score，便于联调信号链路；它不是可用于交易的训练模型。
    """

    def __init__(self, model_version: str = "baseline-cross") -> None:
        self.model_version = model_version

    def predict(self, snapshots: Mapping[str, FeatureSnapshot]) -> dict[str, tuple[float, float, int]]:
        if not snapshots:
            return {}
        prices = {code: float(snapshot.values.get("price", 0.0)) for code, snapshot in snapshots.items()}
        mean = sum(prices.values()) / len(prices)
        if mean <= 0:
            raise ValueError("cross-sectional prices must be positive")
        result: dict[str, tuple[float, float, int]] = {}
        for code, price in prices.items():
            score = price / mean - 1.0
            direction = 1 if score > 0 else -1 if score < 0 else 0
            confidence = min(1.0, abs(score) * 10.0)
            result[code] = (score, confidence, direction)
        return result

    def __call__(self, snapshots: Mapping[str, FeatureSnapshot], model_version: str | None = None):
        return self.predict(snapshots)
