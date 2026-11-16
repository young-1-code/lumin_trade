from __future__ import annotations

from datetime import datetime
from typing import Iterable

from .contracts import FeatureSnapshot, Signal, Tick, Prediction
from .features import FeatureEngine
from .signals import SignalGenerator
from .predictor import CrossSelectionPredictor


class CrossSelectionRuntime:
    """5 分钟滚动的全标的截面选股运行时。"""

    def __init__(self, codes: Iterable[str], predictor: CrossSelectionPredictor,
                 *, model_version: str | None = None,
                 signal_generator: SignalGenerator | None = None) -> None:
        self.engines = {code: FeatureEngine(code) for code in codes}
        self.predictor = predictor
        self.model_version = model_version or predictor.model_version
        self.signal_generator = signal_generator or SignalGenerator()

    def on_tick(self, tick: Tick) -> FeatureSnapshot:
        try:
            engine = self.engines[tick.code]
        except KeyError as exc:
            raise ValueError(f"unknown cross-selection code: {tick.code}") from exc
        return engine.on_tick(tick)

    def predict(self, ts: datetime | None = None) -> list[Signal]:
        snapshots = {code: self._snapshot(engine, ts) for code, engine in self.engines.items()}
        output: list[Signal] = []
        for code, (score, confidence, direction) in self.predictor.predict(snapshots).items():
            snapshot = snapshots[code]
            signal = self.signal_generator.generate(Prediction(
                "cross", code, snapshot.ts, score, confidence, direction, self.model_version))
            if signal is not None:
                output.append(signal)
        return output

    @staticmethod
    def _snapshot(engine: FeatureEngine, ts: datetime | None) -> FeatureSnapshot:
        if not engine.bars:
            raise ValueError(f"no completed bars available for {engine.code}")
        bar = engine.bars[-1]
        return FeatureSnapshot(engine.code, ts or bar.end,
                               {"price": bar.close, "bar_volume": bar.volume}, engine.bars)
