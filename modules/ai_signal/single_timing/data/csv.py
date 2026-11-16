from __future__ import annotations

import csv
from pathlib import Path


def read_bars(path: str | Path) -> list[dict[str, float]]:
    """Read normalized OHLCV CSV; no TDX or ML dependency."""
    with Path(path).open(encoding="utf-8", newline="") as fp:
        return [{k: float(row[k]) for k in ("open", "high", "low", "close", "volume")} for row in csv.DictReader(fp)]
