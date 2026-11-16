#!/usr/bin/env python3
"""Fetch AkShare daily bars into the market_data replay CSV format.

The C++ replay process deliberately has no Python dependency.  This script is
the optional online edge: it downloads data once, normalizes it, and leaves a
deterministic CSV fixture for replay and regression tests.
"""

from __future__ import annotations

import argparse
import csv
from datetime import date, datetime, time
from pathlib import Path
from typing import Iterable
from zoneinfo import ZoneInfo


BASE_FIELDS = (
    "symbol",
    "ts_ns",
    "open",
    "high",
    "low",
    "last",
    "pre_close",
)
BOOK_FIELDS = tuple(
    f"{side}{level}_{part}"
    for side in ("bid", "ask")
    for level in range(1, 6)
    for part in ("price", "qty")
)
FIELDS = BASE_FIELDS + ("upper_limit", "lower_limit", "total_volume", "total_amount") + BOOK_FIELDS + ("status_flags",)


def _number(row: object, *keys: str) -> float:
    record = row  # type: ignore[assignment]
    value = next((record[key] for key in keys if key in record), None)  # type: ignore[index]
    if value is None:
        raise ValueError(f"missing AkShare field: {'/'.join(keys)}")
    return float(value)


def normalize(symbol: str, frame: object) -> Iterable[dict[str, object]]:
    """Convert one AkShare DataFrame to rows consumed by ReplaySource."""
    # Importing pandas here keeps the fetcher usable with the pandas version
    # selected by AkShare without making it a runtime dependency of C++.
    rows = frame.to_dict("records")  # type: ignore[union-attr]
    previous_close: float | None = None
    shanghai = ZoneInfo("Asia/Shanghai")
    for row in rows:
        raw_date = row.get("日期", row.get("date"))
        if isinstance(raw_date, (datetime, date)):
            trading_date = raw_date
        else:
            trading_date = datetime.strptime(str(raw_date)[:10], "%Y-%m-%d").date()
        session_close = datetime.combine(
            trading_date, time(15, 0), tzinfo=shanghai
        )
        close = _number(row, "收盘", "close")
        row = {
            "symbol": symbol,
            "ts_ns": int(session_close.timestamp() * 1_000_000_000),
            "open": _number(row, "开盘", "open"),
            "high": _number(row, "最高", "high"),
            "low": _number(row, "最低", "low"),
            "last": close,
            "pre_close": "" if previous_close is None else previous_close,
            "total_volume": int(round(_number(row, "成交量", "volume"))),
            "total_amount": int(round(_number(row, "成交额", "amount"))),
        }
        # Daily AkShare bars do not contain a live order book. Keep the
        # extended columns explicit and zero-valued so the generated file can
        # be consumed by the same parser as intraday L1 captures.
        row.update({"upper_limit": "", "lower_limit": "", "status_flags": 0})
        row.update({field: "" for field in BOOK_FIELDS})
        yield row
        previous_close = close


def fetch(codes: Iterable[str], start_date: str, end_date: str, adjust: str) -> list[dict[str, object]]:
    try:
        import akshare as ak  # type: ignore
    except ImportError as exc:  # pragma: no cover - depends on local environment
        raise SystemExit("AkShare is required for downloading data; install with `pip install akshare`") from exc

    # Prefer Sina because Eastmoney's push2 endpoint frequently rate-limits
    # unattended CI runners. Both providers are exposed through AkShare and
    # are normalized to the same replay contract below.
    providers = [
        ("sina", getattr(ak, "stock_zh_a_hist_sina", None)),
        ("tx", getattr(ak, "stock_zh_a_hist_tx", None)),
        ("em", getattr(ak, "stock_zh_a_hist_em", None) or getattr(ak, "stock_zh_a_hist", None)),
    ]
    providers = [(name, endpoint) for name, endpoint in providers if endpoint is not None]
    if not providers:  # pragma: no cover - depends on installed AkShare
        raise SystemExit("installed AkShare does not provide an A-share history endpoint")

    output: list[dict[str, object]] = []
    for symbol in codes:
        frame = None
        last_error: Exception | None = None
        for provider, history in providers:
            try:
                if provider in {"sina", "tx"}:
                    # Sina/Tencent require an exchange prefix while the CLI
                    # keeps provider-neutral six-digit symbols.
                    prefix = "sh" if symbol.startswith(("5", "6", "68")) else "sz"
                    frame = history(
                        symbol=prefix + symbol,
                        **({"period": "daily"} if provider == "sina" else {}),
                        start_date=start_date,
                        end_date=end_date,
                        adjust=adjust,
                    )
                else:
                    frame = history(
                        symbol=symbol,
                        period="daily",
                        start_date=start_date,
                        end_date=end_date,
                        adjust=adjust,
                    )
                if len(frame.to_dict("records")) == 0:  # type: ignore[union-attr]
                    raise ValueError(f"{provider} returned no rows for {symbol}")
                break
            except Exception as exc:  # provider availability varies by network
                last_error = exc
                frame = None
        if frame is None:
            raise RuntimeError(f"all AkShare history providers failed for {symbol}") from last_error
        output.extend(normalize(symbol, frame))
    output.sort(key=lambda row: (int(row["ts_ns"]), str(row["symbol"])))
    return output


def write_csv(rows: Iterable[dict[str, object]], path: str | Path) -> None:
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with destination.open("w", encoding="utf-8", newline="") as fp:
        writer = csv.DictWriter(fp, fieldnames=FIELDS, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codes", nargs="+", required=True, help="A-share codes, for example 600519 000001")
    parser.add_argument("--start-date", required=True, help="YYYYMMDD")
    parser.add_argument("--end-date", required=True, help="YYYYMMDD")
    parser.add_argument("--adjust", default="", choices=("", "qfq", "hfq"))
    parser.add_argument("--output", required=True, help="normalized replay CSV")
    args = parser.parse_args()
    write_csv(fetch(args.codes, args.start_date, args.end_date, args.adjust), args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
