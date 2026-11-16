from __future__ import annotations

import csv
from collections import defaultdict
from pathlib import Path
from typing import Iterable


def read_bars(path: str | Path) -> dict[str, list[dict[str, float]]]:
    """Read normalized OHLCV CSV; no TDX or ML dependency."""
    groups: dict[str, list[dict[str, float]]] = defaultdict(list)
    with Path(path).open(encoding="utf-8", newline="") as fp:
        for row in csv.DictReader(fp):
            groups[row["code"]].append({k: float(row[k]) for k in ("open", "high", "low", "close", "volume")})
    return groups
