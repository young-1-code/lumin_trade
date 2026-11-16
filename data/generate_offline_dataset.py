#!/usr/bin/env python3
"""Generate deterministic market-data fixtures for offline experiments.

The generator uses only the Python standard library.  It intentionally produces
synthetic, contract-shaped data when AkShare or network access is unavailable;
the AkShare downloader in modules/market_data/tools remains the replacement for
real historical bars.
"""

from __future__ import annotations

import csv
import hashlib
import json
import math
from datetime import datetime, timedelta, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parent / "market_data"
SYMBOLS = (
    ("600519", 1700.0, 0.01, 0.10),
    ("000001", 10.50, 0.01, 0.10),
    ("300750", 180.0, 0.01, 0.20),
    ("601318", 40.0, 0.01, 0.10),
    ("IF2612", 4100.0, 0.2, 0.10),
)
START = datetime(2024, 1, 2, 9, 30, tzinfo=timezone.utc)

SNAPSHOT_FIELDS = [
    "symbol",
    "ts_ns",
    "open",
    "high",
    "low",
    "last",
    "pre_close",
    "upper_limit",
    "lower_limit",
    "total_volume",
    "total_amount",
]
for side in ("bid", "ask"):
    for level in range(1, 6):
        SNAPSHOT_FIELDS.extend((f"{side}{level}_price", f"{side}{level}_qty"))
SNAPSHOT_FIELDS.append("status_flags")


def ns(value: datetime) -> int:
    return int(value.timestamp() * 1_000_000_000)


def price(value: float, tick: float) -> float:
    digits = 1 if tick >= 0.1 else 2
    return round(value / tick) * tick if digits == 1 else round(value, 2)


def write_snapshots() -> int:
    rows = []
    closes = {symbol: base for symbol, base, _, _ in SYMBOLS}
    previous_last = dict(closes)
    volumes = {symbol: 0 for symbol, *_ in SYMBOLS}
    for day in range(5):
        session_pre_close = dict(closes)
        for slot in range(12):
            stamp = START + timedelta(days=day, minutes=slot * 5)
            for index, (symbol, base, tick, limit) in enumerate(SYMBOLS):
                pre_close = session_pre_close[symbol]
                phase = day * 12 + slot
                wave = math.sin((phase + index * 3) / 3.5) * tick * 4
                last = price(base + day * tick * (index + 1) + wave, tick)
                open_price = pre_close if slot == 0 else previous_last[symbol]
                high = price(max(open_price, last) + tick * 2, tick)
                low = price(min(open_price, last) - tick * 2, tick)
                increment = 1000 + index * 250 + (phase % 5) * 100
                volumes[symbol] += increment
                amount = int(round(volumes[symbol] * last))
                upper = price(pre_close * (1 + limit), tick)
                lower = price(pre_close * (1 - limit), tick)
                row = {
                    "symbol": symbol,
                    "ts_ns": ns(stamp),
                    "open": f"{open_price:.2f}",
                    "high": f"{high:.2f}",
                    "low": f"{low:.2f}",
                    "last": f"{last:.2f}",
                    "pre_close": f"{pre_close:.2f}",
                    "upper_limit": f"{upper:.2f}",
                    "lower_limit": f"{lower:.2f}",
                    "total_volume": volumes[symbol],
                    "total_amount": amount,
                    "status_flags": 2 if slot == 0 else 0,
                }
                for level in range(1, 6):
                    row[f"bid{level}_price"] = f"{price(last - tick * level, tick):.2f}"
                    row[f"bid{level}_qty"] = 100 * (level + index + 1)
                    row[f"ask{level}_price"] = f"{price(last + tick * level, tick):.2f}"
                    row[f"ask{level}_qty"] = 120 * (level + index + 1)
                rows.append(row)
                previous_last[symbol] = last
        closes.update(previous_last)
    ROOT.mkdir(parents=True, exist_ok=True)
    with (ROOT / "snapshots.csv").open("w", newline="", encoding="utf-8") as fp:
        writer = csv.DictWriter(fp, fieldnames=SNAPSHOT_FIELDS, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    return len(rows)


def write_bars_and_ticks() -> tuple[int, int]:
    bars = []
    ticks = []
    for day in range(3):
        for minute in range(60):
            start = START + timedelta(days=day, minutes=minute)
            end = start + timedelta(minutes=1)
            for index, (symbol, base, tick, _) in enumerate(SYMBOLS):
                phase = day * 60 + minute + index * 7
                close = price(base + math.sin(phase / 8) * tick * 8 + day * tick * 2, tick)
                open_price = price(close - math.cos(phase / 5) * tick * 2, tick)
                high = price(max(open_price, close) + tick * 2, tick)
                low = price(min(open_price, close) - tick * 2, tick)
                volume = 500 + index * 100 + (minute % 10) * 25
                bars.append(
                    {
                        "code": symbol,
                        "start_ts_ns": ns(start),
                        "end_ts_ns": ns(end),
                        "open": f"{open_price:.2f}",
                        "high": f"{high:.2f}",
                        "low": f"{low:.2f}",
                        "close": f"{close:.2f}",
                        "volume": volume,
                    }
                )
                ticks.append(
                    {
                        "code": symbol,
                        "ts_ns": ns(start) + 30_000_000_000,
                        "price": f"{close:.2f}",
                        "volume": volume,
                        "bid_price": f"{price(close - tick, tick):.2f}",
                        "ask_price": f"{price(close + tick, tick):.2f}",
                        "bid_volume": 100 + index * 20,
                        "ask_volume": 120 + index * 20,
                    }
                )
    with (ROOT / "bars_1m.csv").open("w", newline="", encoding="utf-8") as fp:
        fields = ["code", "start_ts_ns", "end_ts_ns", "open", "high", "low", "close", "volume"]
        writer = csv.DictWriter(fp, fieldnames=fields, lineterminator="\n")
        writer.writeheader()
        writer.writerows(bars)
    with (ROOT / "ticks.csv").open("w", newline="", encoding="utf-8") as fp:
        fields = ["code", "ts_ns", "price", "volume", "bid_price", "ask_price", "bid_volume", "ask_volume"]
        writer = csv.DictWriter(fp, fieldnames=fields, lineterminator="\n")
        writer.writeheader()
        writer.writerows(ticks)
    return len(bars), len(ticks)


def write_signals() -> int:
    signals = []
    for index, (symbol, *_rest) in enumerate(SYMBOLS[:4]):
        for event in range(6):
            stamp = START + timedelta(minutes=event * 10 + index)
            source = "timing" if event % 2 == 0 else "cross"
            direction = 1 if (event + index) % 3 else -1
            confidence = 650_000 + ((event * 37 + index * 11) % 300_000)
            raw = f"{symbol}|{stamp.isoformat()}|{source}|{event}".encode()
            signal_id = hashlib.sha256(raw).hexdigest()[:32]
            signals.append(
                {
                    "signal_id": signal_id,
                    "signal_source": source,
                    "symbol": symbol,
                    "ts_ns": ns(stamp),
                    "direction": direction,
                    "confidence_ppm": confidence,
                    "score": round(direction * confidence / 1_000_000, 6),
                    "model_version": "offline-v1",
                    "source": source,
                }
            )
    with (ROOT / "signals.jsonl").open("w", encoding="utf-8") as fp:
        for signal in signals:
            fp.write(json.dumps(signal, separators=(",", ":")) + "\n")
    return len(signals)


def main() -> None:
    snapshots = write_snapshots()
    bars, ticks = write_bars_and_ticks()
    signals = write_signals()
    manifest = {
        "source": "deterministic synthetic offline fixture",
        "symbols": [symbol for symbol, *_ in SYMBOLS],
        "snapshot_rows": snapshots,
        "bar_rows": bars,
        "tick_rows": ticks,
        "signal_rows": signals,
        "time_range_utc": [START.isoformat(), (START + timedelta(days=4, minutes=55)).isoformat()],
    }
    with (ROOT / "manifest.json").open("w", encoding="utf-8") as fp:
        json.dump(manifest, fp, ensure_ascii=False, indent=2)
        fp.write("\n")
    print(json.dumps(manifest, ensure_ascii=False))


if __name__ == "__main__":
    main()
