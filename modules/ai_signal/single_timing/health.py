from __future__ import annotations

from dataclasses import dataclass
from math import isfinite
from time import monotonic
from typing import Callable, Iterable

from .contracts import FeatureSnapshot


@dataclass(frozen=True, slots=True)
class HealthResult:
    ok: bool
    latency_ms: float
    reason: str = ""


class HealthChecker:
    """Minute-level smoke check used before accepting a model version in service."""

    def check(self, samples: Iterable[FeatureSnapshot], predictor: Callable[[FeatureSnapshot], object],
              *, max_latency_ms: float = 200.0) -> HealthResult:
        started = monotonic()
        count = 0
        try:
            for sample in samples:
                output = predictor(sample)
                if isinstance(output, tuple):
                    values = output
                else:
                    values = (output,)
                if any(isinstance(v, (int, float)) and not isfinite(float(v)) for v in values):
                    return HealthResult(False, (monotonic() - started) * 1000, "non-finite model output")
                count += 1
        except Exception as exc:
            return HealthResult(False, (monotonic() - started) * 1000, f"predictor error: {exc}")
        latency_ms = (monotonic() - started) * 1000
        if count == 0:
            return HealthResult(False, latency_ms, "no smoke-test samples")
        if latency_ms > max_latency_ms:
            return HealthResult(False, latency_ms, "smoke-test latency exceeded budget")
        return HealthResult(True, latency_ms)
