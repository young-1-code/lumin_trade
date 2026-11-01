from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timezone
from math import isfinite
from typing import Any, Mapping, Optional


def ensure_utc(ts: datetime) -> datetime:
    if ts.tzinfo is None:
        return ts.replace(tzinfo=timezone.utc)
    return ts.astimezone(timezone.utc)


@dataclass(frozen=True, slots=True)
class Tick:
    code: str
    ts: datetime
    price: float
    volume: float = 0.0
    bid_price: Optional[float] = None
    ask_price: Optional[float] = None
    bid_volume: float = 0.0
    ask_volume: float = 0.0

    def __post_init__(self) -> None:
        if not self.code or self.price <= 0 or self.volume < 0:
            raise ValueError("invalid tick")
        object.__setattr__(self, "ts", ensure_utc(self.ts))


@dataclass(frozen=True, slots=True)
class Bar:
    code: str
    start: datetime
    end: datetime
    open: float
    high: float
    low: float
    close: float
    volume: float

    def __post_init__(self) -> None:
        if self.end <= self.start or min(self.open, self.high, self.low, self.close) <= 0:
            raise ValueError("invalid bar")
        if self.high < max(self.open, self.close) or self.low > min(self.open, self.close):
            raise ValueError("bar high/low does not contain open/close")
        object.__setattr__(self, "start", ensure_utc(self.start))
        object.__setattr__(self, "end", ensure_utc(self.end))


@dataclass(frozen=True, slots=True)
class FeatureSnapshot:
    code: str
    ts: datetime
    values: Mapping[str, float]
    bars: tuple[Bar, ...] = ()


@dataclass(frozen=True, slots=True)
class Prediction:
    source: str
    code: str
    ts: datetime
    score: float
    confidence: float
    direction: int
    model_version: str
    metadata: Mapping[str, Any] = ()

    def __post_init__(self) -> None:
        if self.source not in {"cross", "timing"}:
            raise ValueError("source must be cross or timing")
        if not isfinite(self.score) or not isfinite(self.confidence) or not 0.0 <= self.confidence <= 1.0:
            raise ValueError("confidence must be in [0, 1]")
        if self.direction not in {-1, 0, 1}:
            raise ValueError("direction must be -1, 0 or 1")
        object.__setattr__(self, "ts", ensure_utc(self.ts))


@dataclass(frozen=True, slots=True)
class Signal:
    signal_id: str
    signal_source: str
    code: str
    ts: datetime
    score: float
    confidence: float
    direction: int
    model_version: str

    def as_dict(self) -> dict[str, Any]:
        return {
            "signal_id": self.signal_id,
            "signal_source": self.signal_source,
            "code": self.code,
            "ts": self.ts.isoformat(),
            "score": self.score,
            "confidence": self.confidence,
            "direction": self.direction,
            "model_version": self.model_version,
        }
