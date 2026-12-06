from __future__ import annotations

import re
from dataclasses import dataclass
from enum import Enum
from typing import Any


class Interval(str, Enum):
    M1 = "1m"
    M5 = "5m"
    M30 = "30m"
    M60 = "60m"
    D1 = "1d"

    @property
    def minutes(self) -> int | None:
        return {Interval.M1: 1, Interval.M5: 5, Interval.M30: 30, Interval.M60: 60}.get(self)


SUPPORTED_INTERVALS = tuple(Interval)


@dataclass(frozen=True, slots=True)
class Bar:
    symbol: str
    interval: Interval
    trading_day: str
    bucket_start_ns: int
    bucket_end_ns: int
    open_e4: int
    high_e4: int
    low_e4: int
    close_e4: int
    volume: int
    amount_e4: int
    source_seq_first: int
    source_seq_last: int
    status: str = "normal"
    is_final: bool = False
    version: int = 1
    updated_ts_ns: int = 0
    quality: str = "l1_snapshot"

    def __post_init__(self) -> None:
        if not re.fullmatch(r"[A-Za-z0-9]{1,15}", self.symbol):
            raise ValueError("invalid symbol")
        if self.bucket_start_ns <= 0 or self.bucket_end_ns <= self.bucket_start_ns:
            raise ValueError("invalid Bar time range")
        if min(self.open_e4, self.high_e4, self.low_e4, self.close_e4) <= 0:
            raise ValueError("Bar prices must be positive")
        if self.high_e4 < max(self.open_e4, self.close_e4) or self.low_e4 > min(self.open_e4, self.close_e4):
            raise ValueError("invalid OHLC range")
        if min(self.volume, self.amount_e4, self.source_seq_first, self.source_seq_last) < 0 or self.version < 1:
            raise ValueError("invalid Bar counters")
        signed = (self.bucket_start_ns, self.bucket_end_ns, self.updated_ts_ns, self.open_e4, self.high_e4,
                  self.low_e4, self.close_e4, self.volume, self.amount_e4, self.version)
        if any(type(value) is not int or not 0 <= value <= 2**63 - 1 for value in signed):
            raise ValueError("Bar numeric field exceeds int64")
        if any(type(value) is not int or value > 2**64 - 1 for value in (self.source_seq_first, self.source_seq_last)):
            raise ValueError("source sequence exceeds uint64")
        if type(self.is_final) is not bool:
            raise ValueError("is_final must be a boolean")

    def to_dict(self) -> dict[str, Any]:
        return {
            "symbol": self.symbol,
            "interval": self.interval.value,
            "trading_day": self.trading_day,
            "bucket_start_ns": str(self.bucket_start_ns),
            "bucket_end_ns": str(self.bucket_end_ns),
            "open_e4": str(self.open_e4),
            "high_e4": str(self.high_e4),
            "low_e4": str(self.low_e4),
            "close_e4": str(self.close_e4),
            "volume": str(self.volume),
            "amount_e4": str(self.amount_e4),
            "source_seq_first": str(self.source_seq_first),
            "source_seq_last": str(self.source_seq_last),
            "status": self.status,
            "is_final": self.is_final,
            "version": self.version,
            "updated_ts_ns": str(self.updated_ts_ns),
            "quality": self.quality,
        }

    def to_storage_dict(self) -> dict[str, Any]:
        """Parquet representation keeps numeric columns numeric for pruning."""
        row = self.to_dict()
        for key in ("open_e4", "high_e4", "low_e4", "close_e4", "volume", "amount_e4",
                    "bucket_start_ns", "bucket_end_ns", "updated_ts_ns", "source_seq_first", "source_seq_last"):
            row[key] = int(row[key])
        return row

    @classmethod
    def from_dict(cls, payload: dict[str, Any]) -> "Bar":
        return cls(
            symbol=str(payload["symbol"]),
            interval=Interval(str(payload["interval"])),
            trading_day=str(payload["trading_day"]),
            bucket_start_ns=int(payload["bucket_start_ns"]),
            bucket_end_ns=int(payload["bucket_end_ns"]),
            open_e4=int(payload["open_e4"]),
            high_e4=int(payload["high_e4"]),
            low_e4=int(payload["low_e4"]),
            close_e4=int(payload["close_e4"]),
            volume=int(payload["volume"]),
            amount_e4=int(payload["amount_e4"]),
            source_seq_first=int(payload.get("source_seq_first", 0)),
            source_seq_last=int(payload.get("source_seq_last", 0)),
            status=str(payload.get("status", "normal")),
            is_final=payload.get("is_final", False),
            version=int(payload.get("version", 1)),
            updated_ts_ns=int(payload.get("updated_ts_ns", 0)),
            quality=str(payload.get("quality", "l1_snapshot")),
        )
