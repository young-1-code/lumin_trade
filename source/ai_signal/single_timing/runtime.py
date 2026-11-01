from __future__ import annotations

from typing import Iterable

from .contracts import Prediction, Signal, Tick
from .features import FeatureEngine
from .signals import SignalGenerator
from .predictor import SingleTimingPredictor


class SingleTimingRuntime:
    """单标的 1 分钟 bar 驱动的时序择时运行时。"""

    def __init__(self, codes: Iterable[str], predictor: SingleTimingPredictor,
                 *, model_version: str | None = None,
                 signal_generator: SignalGenerator | None = None) -> None:
        self.engines = {code: FeatureEngine(code) for code in codes}
        self.predictor = predictor
        self.model_version = model_version or predictor.model_version
        self.signal_generator = signal_generator or SignalGenerator()

    def on_tick(self, tick: Tick) -> list[Signal]:
        try:
            engine = self.engines[tick.code]
        except KeyError as exc:
            raise ValueError(f"unknown timing code: {tick.code}") from exc
        snapshot = engine.on_tick(tick)
        score, confidence, direction = self.predictor.predict(snapshot)
        signal = self.signal_generator.generate(Prediction(
            "timing", tick.code, snapshot.ts, score, confidence, direction, self.model_version))
        return [] if signal is None else [signal]
