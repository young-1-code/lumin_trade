from __future__ import annotations

import asyncio
import fcntl
import threading
import time
from collections import defaultdict
from dataclasses import replace
from pathlib import Path
from typing import Any, Callable

from .aggregator import BarAggregator
from .calendar import TradingCalendar
from .checkpoint import CheckpointStore
from .journal import BarJournal
from .models import Bar, Interval
from .store import ParquetStore

Subscriber = Callable[[Bar], None]


class KlineService:
    def __init__(self, data_root: str | Path = "data/market_bars", journal_path: str | Path | None = None,
                 checkpoint_path: str | Path | None = None, calendar: TradingCalendar | None = None,
                 flush_seconds: float = 60) -> None:
        root = Path(data_root)
        root.mkdir(parents=True, exist_ok=True)
        self._writer = (root / ".writer.lock").open("a")
        try:
            fcntl.flock(self._writer, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            self._writer.close()
            raise RuntimeError("another kline_service owns this data directory") from None
        self.aggregator = BarAggregator(calendar)
        self.store = ParquetStore(root)
        self.checkpoint = CheckpointStore(checkpoint_path or root / "checkpoint.json")
        state = self.checkpoint.load()
        if state and state.get("schema") != 1:
            self._writer.close()
            raise ValueError("old quote-based checkpoint requires a fresh data directory")
        self.journal = BarJournal(journal_path or root / "input/one_minute.jsonl", (state or {}).get("cursor"))
        if state:
            self.aggregator.restore(state["aggregator"])
        self._boot_floor: dict[str, int] = dict((state or {}).get("boot_floor", {}))
        self._subscribers: dict[tuple[str, Interval], set[Subscriber]] = defaultdict(set)
        self._lock = threading.RLock()
        self._poll_lock = asyncio.Lock()
        self._last_flush = time.monotonic()
        self._flush_seconds = flush_seconds
        self._dirty = False
        self.error: str | None = None
        self.poll_count = 0
        self.records_processed = 0
        self.bars_emitted = 0
        self.flush_count = 0
        self.flush_failures = 0
        self.last_poll_at_ns: int | None = None
        self.last_bar_at_ns: int | None = None

    def _process(self) -> list[Bar]:
        with self._lock:
            updates = []
            records = self.journal.read()
            self.poll_count += 1
            self.last_poll_at_ns = time.time_ns()
            self.records_processed += len(records)
            ended = False
            for offset, record in records:
                event = record.get("event")
                if event == "begin":
                    # A producer restart cannot safely reconstruct an in-flight
                    # minute from a cumulative snapshot. Require source replay
                    # into a fresh store if it overlaps already consumed minutes.
                    self._boot_floor = {symbol: max(children) for symbol, children in
                                        self.aggregator._children.items() if children}
                elif event == "bar":
                    bar = Bar.from_dict(record["bar"])
                    if bar.bucket_start_ns <= self._boot_floor.get(bar.symbol, 0):
                        raise RuntimeError("producer restart overlaps consumed minutes; rebuild from the source in a fresh directory")
                    # Offset gives a globally monotonic consumer revision across
                    # producer boots. Original source sequences remain attached.
                    updates.extend(self.aggregator.on_bar(replace(bar, version=offset)))
                elif event == "watermark":
                    updates.extend(self.aggregator.advance(int(record["ts_ns"])))
                elif event == "end":
                    if record.get("aborted"):
                        raise RuntimeError("C++ Bar producer aborted; source replay is required")
                    updates.extend(self.aggregator.finish())
                    ended = True
                else:
                    raise ValueError(f"unknown source journal event: {event}")
                self.journal.accept(offset, record)
                self._dirty = True
            self.store.add_many(updates)
            self.bars_emitted += len(updates)
            if updates:
                self.last_bar_at_ns = max(bar.updated_ts_ns for bar in updates)
            if ended or self.store.pending_count >= self.store.batch_size or time.monotonic() - self._last_flush >= self._flush_seconds:
                self._commit()
            return updates

    def _commit(self) -> None:
        # Cursor is committed AFTER all closed Bars. A crash before checkpoint
        # replacement replays the journal; version de-duplication is idempotent.
        if not self._dirty:
            return
        try:
            self.store.flush()
            self.checkpoint.save({"schema": 1, "cursor": self.journal.snapshot(),
                                  "aggregator": self.aggregator.snapshot(), "boot_floor": self._boot_floor})
        except Exception:
            self.flush_failures += 1
            raise
        self.flush_count += 1
        self._last_flush = time.monotonic()
        self._dirty = False

    @property
    def ready(self) -> bool:
        """Whether the consumer has observed a valid producer journal."""
        return self.error is None and self.journal.identity is not None

    def health(self) -> dict[str, Any]:
        return {
            "status": "error" if self.error else ("ok" if self.ready else "waiting_for_producer"),
            "ready": self.ready,
            "error": self.error,
            "journal_offset": self.journal.offset,
            "journal_identity": self.journal.identity,
            "pending_bars": self.store.pending_count,
            "poll_count": self.poll_count,
            "records_processed": self.records_processed,
            "bars_emitted": self.bars_emitted,
            "flush_count": self.flush_count,
            "flush_failures": self.flush_failures,
            "last_poll_at_ns": self.last_poll_at_ns,
            "last_bar_at_ns": self.last_bar_at_ns,
        }

    async def poll(self) -> int:
        if self.error:
            raise RuntimeError(self.error)
        async with self._poll_lock:
            try:
                bars = await asyncio.to_thread(self._process)
            except Exception as exc:
                self.error = str(exc)
                raise
            for bar in bars:
                for callback in tuple(self._subscribers.get((bar.symbol, bar.interval), ())):
                    callback(bar)
            return len(bars)

    async def flush(self) -> None:
        async with self._poll_lock:
            if not self.error:
                await asyncio.to_thread(self._locked_commit)

    def _locked_commit(self) -> None:
        with self._lock:
            self._commit()

    async def close(self) -> None:
        try:
            await self.flush()
        finally:
            self._writer.close()

    def subscribe(self, symbol: str, interval: Interval, callback: Subscriber) -> Callable[[], None]:
        key = (symbol, interval)
        self._subscribers[key].add(callback)
        def cancel() -> None:
            self._subscribers[key].discard(callback)
            if not self._subscribers[key]:
                self._subscribers.pop(key, None)
        return cancel

    def query(self, symbol: str, interval: Interval, start_ns: int | None = None,
              end_ns: int | None = None, limit: int = 2000) -> list[dict[str, Any]]:
        with self._lock:
            current = self.aggregator.current(symbol, interval)
        rows = self.store.query(symbol, interval, start_ns, end_ns, limit)
        if current is not None and (start_ns is None or current.bucket_start_ns >= start_ns) and (end_ns is None or current.bucket_start_ns < end_ns):
            previous = next((row for row in rows if int(row["bucket_start_ns"]) == current.bucket_start_ns), None)
            if previous is None or int(previous["version"]) <= current.version:
                rows = [row for row in rows if int(row["bucket_start_ns"]) != current.bucket_start_ns]
                rows.append(current.to_dict())
        return sorted(rows, key=lambda row: int(row["bucket_start_ns"]))[-limit:]
