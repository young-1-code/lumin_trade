from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from hashlib import sha256
from math import isfinite

from .contracts import Prediction, Signal


@dataclass(frozen=True, slots=True)
class SignalPolicy:
    min_confidence: float = 0.6
    cooldown: timedelta = timedelta(minutes=5)

    def __post_init__(self) -> None:
        if not 0 <= self.min_confidence <= 1 or self.cooldown < timedelta(0):
            raise ValueError("invalid signal policy")


class SignalGenerator:
    def __init__(self, policies: dict[str, SignalPolicy] | None = None) -> None:
        self.policies = policies or {"cross": SignalPolicy(), "timing": SignalPolicy(cooldown=timedelta(minutes=1))}
        if set(self.policies) != {"cross", "timing"}:
            raise ValueError("policies must define exactly cross and timing")
        self._last: dict[tuple[str, str], datetime] = {}

    def generate(self, prediction: Prediction) -> Signal | None:
        policy = self.policies[prediction.source]
        if not isfinite(prediction.score) or not isfinite(prediction.confidence) or prediction.confidence < policy.min_confidence:
            return None
        key = (prediction.source, prediction.code)
        last = self._last.get(key)
        if last is not None and prediction.ts < last + policy.cooldown:
            return None
        self._last[key] = prediction.ts
        raw = f"{prediction.source}|{prediction.code}|{prediction.ts.isoformat()}|{prediction.model_version}|{prediction.score:.12g}"
        signal_id = sha256(raw.encode("utf-8")).hexdigest()[:32]
        return Signal(signal_id, prediction.source, prediction.code, prediction.ts, prediction.score,
                      prediction.confidence, prediction.direction, prediction.model_version)
