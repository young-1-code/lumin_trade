from __future__ import annotations

import csv
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Iterable


@dataclass(frozen=True, slots=True)
class BarRecord:
    code: str
    ts: datetime
    open: float
    high: float
    low: float
    close: float
    volume: float

    def as_row(self) -> dict[str, str]:
        return {"code": self.code, "datetime": self.ts.isoformat(), "open": str(self.open),
                "high": str(self.high), "low": str(self.low), "close": str(self.close),
                "volume": str(self.volume)}


def fetch_tdx_bars(codes: Iterable[str], *, market: int = 0, category: int = 4,
                   count: int = 800, host: str = "119.147.212.81", port: int = 7709,
                   retries: int = 2) -> list[BarRecord]:
    """Fetch bars from TongDaXin through optional pytdx dependency.

    category=4 is daily; use category=7 for one-minute data when the server supports it.
    """
    try:
        from pytdx.hq import TdxHq_API
    except ImportError as exc:
        raise RuntimeError("TDX access requires: pip install pytdx") from exc
    errors: list[str] = []
    for attempt in range(max(1, retries + 1)):
        api = TdxHq_API()
        try:
            try:
                connected = api.connect(host, port, time_out=5)
            except TypeError:  # older pytdx releases
                connected = api.connect(host, port)
            if not connected:
                raise ConnectionError("connect returned false")
            result: list[BarRecord] = []
            for code in codes:
                rows = api.get_security_bars(category, market, code, 0, count) or []
                for row in rows:
                    ts = datetime.strptime(str(row["datetime"]), "%Y-%m-%d %H:%M")
                    result.append(BarRecord(code, ts, float(row["open"]), float(row["high"]),
                                            float(row["low"]), float(row["close"]), float(row["vol"])))
            return result
        except Exception as exc:
            errors.append(f"attempt {attempt + 1}: {type(exc).__name__}: {exc}")
        finally:
            try:
                api.disconnect()
            except Exception:
                pass
    raise ConnectionError(f"TDX server {host}:{port} unavailable; " + " | ".join(errors))


def write_csv(rows: Iterable[BarRecord], path: str | Path) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="", encoding="utf-8") as fp:
        writer = csv.DictWriter(fp, fieldnames=["code", "datetime", "open", "high", "low", "close", "volume"])
        writer.writeheader()
        writer.writerows(row.as_row() for row in rows)
