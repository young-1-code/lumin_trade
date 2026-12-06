from __future__ import annotations

from dataclasses import replace

from .calendar import TradingCalendar
from .models import Bar, Interval

HIGHER = (Interval.M5, Interval.M30, Interval.M60, Interval.D1)


class BarAggregator:
    """Aggregate C++ 1m snapshots by replacing their latest constituents.

    Only the current trading day's children are cached (at most 240/symbol).
    No Tick/quote input or second implementation of 1m aggregation lives here.
    """

    def __init__(self, calendar: TradingCalendar | None = None) -> None:
        self.calendar = calendar or TradingCalendar()
        self._days: dict[str, str] = {}
        self._children: dict[str, dict[int, Bar]] = {}
        self._current: dict[tuple[str, Interval], Bar] = {}
        self._revisions: dict[tuple[str, Interval], int] = {}
        # One child map per higher-period bucket.  Normal in-order input is
        # reduced in O(1); only an actual correction rebuilds that bucket.
        self._groups: dict[tuple[str, Interval, int], dict[int, Bar]] = {}
        self._rollups: dict[tuple[str, Interval, int], Bar] = {}
        self._group_latest: dict[tuple[str, Interval, int], int] = {}
        self._latest_child: dict[str, int] = {}
        self._watermark = 0

    def _revision(self, key: tuple[str, Interval]) -> int:
        value = self._revisions.get(key, 0) + 1
        self._revisions[key] = value
        return value

    @staticmethod
    def _closed(bucket, parts: list[Bar], watermark: int, latest_start: int) -> bool:
        return bool(parts) and all(child.is_final for child in parts) and (
            watermark >= bucket.end_ns or latest_start >= bucket.end_ns or
            parts[-1].bucket_end_ns >= bucket.end_ns)

    def _make_rollup(self, symbol: str, interval: Interval, bucket,
                     parts: list[Bar], version: int, closed: bool, quality: str) -> Bar:
        return Bar(
            symbol=symbol, interval=interval, trading_day=bucket.trading_day,
            bucket_start_ns=bucket.start_ns, bucket_end_ns=bucket.end_ns,
            open_e4=parts[0].open_e4, high_e4=max(child.high_e4 for child in parts),
            low_e4=min(child.low_e4 for child in parts), close_e4=parts[-1].close_e4,
            volume=sum(child.volume for child in parts), amount_e4=sum(child.amount_e4 for child in parts),
            source_seq_first=parts[0].source_seq_first, source_seq_last=parts[-1].source_seq_last,
            is_final=closed, version=version, updated_ts_ns=max(child.updated_ts_ns for child in parts),
            status="normal" if all(child.status == "normal" for child in parts) else "partial",
            quality=quality,
        )

    def on_bar(self, bar: Bar) -> list[Bar]:
        if bar.interval != Interval.M1:
            raise ValueError("input must be a 1m Bar produced by market_data")
        expected = self.calendar.bucket(bar.bucket_start_ns, Interval.M1)
        if expected is None or (expected.start_ns, expected.end_ns, expected.trading_day) != (
                bar.bucket_start_ns, bar.bucket_end_ns, bar.trading_day):
            raise ValueError("1m Bar does not match the trading calendar")
        old_day = self._days.get(bar.symbol)
        output: list[Bar] = []
        if old_day is not None and old_day > bar.trading_day:
            raise ValueError("historical correction requires an offline rebuild in a fresh data directory")
        if old_day != bar.trading_day:
            output.extend(self.finish_symbol(bar.symbol))
            self._children[bar.symbol] = {}
            self._days[bar.symbol] = bar.trading_day
            self._latest_child[bar.symbol] = bar.bucket_start_ns
            for interval in Interval:
                self._current.pop((bar.symbol, interval), None)
            for key in list(self._groups):
                if key[0] == bar.symbol:
                    self._groups.pop(key, None)
                    self._rollups.pop(key, None)
                    self._group_latest.pop(key, None)
        children = self._children[bar.symbol]
        previous = children.get(bar.bucket_start_ns)
        if previous is not None and (bar.version <= previous.version or (previous.is_final and not bar.is_final)):
            return []
        children[bar.bucket_start_ns] = bar
        self._latest_child[bar.symbol] = max(self._latest_child.get(bar.symbol, bar.bucket_start_ns), bar.bucket_start_ns)
        key = (bar.symbol, Interval.M1)
        current = self._current.get(key)
        if current is None or current.bucket_start_ns <= bar.bucket_start_ns:
            self._current[key] = bar
        output.append(bar)
        latest_start = self._latest_child[bar.symbol]
        for interval in HIGHER:
            bucket = self.calendar.bucket(bar.bucket_start_ns, interval)
            assert bucket is not None
            key = (bar.symbol, interval)
            current = self._current.get(key)
            if current is not None and current.bucket_start_ns < bucket.start_ns and not current.is_final:
                closed = replace(current, is_final=True, version=self._revision(key))
                output.append(closed)
                self._current[key] = closed
                self._rollups[(bar.symbol, interval, closed.bucket_start_ns)] = closed
            group_key = (bar.symbol, interval, bucket.start_ns)
            group = self._groups.setdefault(group_key, {})
            prior_latest = self._group_latest.get(group_key)
            append = prior_latest is None or bar.bucket_start_ns > prior_latest
            group[bar.bucket_start_ns] = bar
            self._group_latest[group_key] = max(prior_latest or bar.bucket_start_ns, bar.bucket_start_ns)
            replacement = previous is not None
            old_rollup = self._rollups.get(group_key)
            if old_rollup is not None and not replacement and append:
                # C++ emits per-symbol time order.  Keep this fast path for
                # the common append case; a source correction takes the safe
                # rebuild path below.
                rolled = replace(
                    old_rollup,
                    high_e4=max(old_rollup.high_e4, bar.high_e4),
                    low_e4=min(old_rollup.low_e4, bar.low_e4),
                    close_e4=bar.close_e4,
                    volume=old_rollup.volume + bar.volume,
                    amount_e4=old_rollup.amount_e4 + bar.amount_e4,
                    source_seq_last=bar.source_seq_last,
                    updated_ts_ns=max(old_rollup.updated_ts_ns, bar.updated_ts_ns),
                    is_final=self._closed(bucket, [*group.values()], self._watermark, latest_start),
                    status="normal" if old_rollup.status == "normal" and bar.status == "normal" else "partial",
                    version=self._revision(key), quality=bar.quality,
                )
            else:
                parts = sorted(group.values(), key=lambda child: child.bucket_start_ns)
                rolled = self._make_rollup(
                    bar.symbol, interval, bucket, parts, self._revision(key),
                    self._closed(bucket, parts, self._watermark, latest_start), bar.quality)
            self._rollups[group_key] = rolled
            if current is None or current.bucket_start_ns <= rolled.bucket_start_ns:
                self._current[key] = rolled
            output.append(rolled)
        return output

    def advance(self, watermark: int) -> list[Bar]:
        self._watermark = max(self._watermark, watermark)
        output = []
        for key, bar in list(self._current.items()):
            if bar.interval != Interval.M1 and not bar.is_final and bar.bucket_end_ns <= self._watermark:
                group_key = (bar.symbol, bar.interval, bar.bucket_start_ns)
                parts = sorted(self._groups.get(group_key, {}).values(), key=lambda child: child.bucket_start_ns)
                if all(child.is_final for child in parts):
                    closed = replace(bar, is_final=True, version=self._revision(key))
                    self._current[key] = closed
                    self._rollups[group_key] = closed
                    output.append(closed)
        return output

    def finish_symbol(self, symbol: str) -> list[Bar]:
        output = []
        for interval in HIGHER:
            key = (symbol, interval)
            bar = self._current.get(key)
            if bar is not None and not bar.is_final:
                closed = replace(bar, is_final=True, status="partial", version=self._revision(key))
                self._current[key] = closed
                self._rollups[(symbol, interval, closed.bucket_start_ns)] = closed
                output.append(closed)
        return output

    def finish(self) -> list[Bar]:
        return [bar for symbol in self._days for bar in self.finish_symbol(symbol)]

    def current(self, symbol: str, interval: Interval) -> Bar | None:
        return self._current.get((symbol, interval))

    def snapshot(self) -> dict:
        return {
            "children": [bar.to_dict() for children in self._children.values() for bar in children.values()],
            "current": [bar.to_dict() for bar in self._current.values()],
            "days": self._days,
            "revisions": [[symbol, interval.value, revision] for (symbol, interval), revision in self._revisions.items()],
            "watermark": self._watermark,
        }

    def restore(self, state: dict) -> None:
        self._days = dict(state.get("days", {}))
        self._children = {symbol: {} for symbol in self._days}
        for payload in state.get("children", []):
            bar = Bar.from_dict(payload)
            self._children.setdefault(bar.symbol, {})[bar.bucket_start_ns] = bar
        self._groups = {}
        self._rollups = {}
        self._group_latest = {}
        self._latest_child = {}
        for symbol, children in self._children.items():
            if children:
                self._latest_child[symbol] = max(children)
            for child in children.values():
                for interval in HIGHER:
                    bucket = self.calendar.bucket(child.bucket_start_ns, interval)
                    if bucket is not None:
                        key = (symbol, interval, bucket.start_ns)
                        self._groups.setdefault(key, {})[child.bucket_start_ns] = child
                        self._group_latest[key] = max(self._group_latest.get(key, child.bucket_start_ns), child.bucket_start_ns)
        for key, group in self._groups.items():
            symbol, interval, start = key
            bucket = self.calendar.bucket(start, interval)
            assert bucket is not None
            parts = sorted(group.values(), key=lambda child: child.bucket_start_ns)
            self._rollups[key] = self._make_rollup(symbol, interval, bucket, parts, 1,
                                                    self._closed(bucket, parts, int(state.get("watermark", 0)), max(group)),
                                                    parts[-1].quality)
        self._current = {(bar.symbol, bar.interval): bar for bar in
                         (Bar.from_dict(payload) for payload in state.get("current", []))}
        for (symbol, interval), bar in self._current.items():
            if interval in HIGHER:
                self._rollups[(symbol, interval, bar.bucket_start_ns)] = bar
        self._revisions = {(symbol, Interval(interval)): int(revision)
                           for symbol, interval, revision in state.get("revisions", [])}
        self._watermark = int(state.get("watermark", 0))
