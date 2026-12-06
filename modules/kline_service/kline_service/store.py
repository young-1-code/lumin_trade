from __future__ import annotations

import os
import threading
from collections import defaultdict
from pathlib import Path
from typing import Iterable
from uuid import uuid4

from .calendar import TradingCalendar
from .models import Bar, Interval


class ParquetStore:
    """Immutable, atomic Parquet batches; a service owns the single writer lock.

    Uncommitted batches remain queryable and survive write failures in memory.
    After a process crash the source journal replays them. Files committed before
    the checkpoint may repeat on recovery; query selects the latest Bar version.
    """

    def __init__(self, root: str | Path, batch_size: int = 10_000) -> None:
        self.root = Path(root)
        self.root.mkdir(parents=True, exist_ok=True)
        self.batch_size = batch_size
        self._pending: dict[tuple[str, Interval, int], Bar] = {}
        self._lock = threading.RLock()

    @property
    def pending_count(self) -> int:
        with self._lock:
            return len(self._pending)

    def add(self, bar: Bar) -> None:
        if bar.is_final:
            with self._lock:
                key = (bar.symbol, bar.interval, bar.bucket_start_ns)
                previous = self._pending.get(key)
                if previous is None or previous.version < bar.version:
                    self._pending[key] = bar

    def add_many(self, bars: Iterable[Bar]) -> None:
        for bar in bars:
            self.add(bar)

    def flush(self) -> list[Path]:
        with self._lock:
            groups: dict[tuple[Interval, str, int], list[Bar]] = defaultdict(list)
            for bar in self._pending.values():
                groups[(bar.interval, bar.trading_day, self._shard(bar.symbol))].append(bar)
            paths = []
            # Never clear pending rows before ALL writes succeed. Partial batch
            # retries can create duplicates, which the query deliberately removes.
            for (interval, day, shard), bars in groups.items():
                directory = self.root / f"interval={interval.value}" / f"trading_day={day}" / f"shard={shard:02d}"
                directory.mkdir(parents=True, exist_ok=True)
                path = directory / f"part-{uuid4().hex}.parquet"
                tmp = path.with_suffix(".parquet.tmp")
                try:
                    self._write_parquet(tmp, bars)
                    with tmp.open("rb") as stream:
                        os.fsync(stream.fileno())
                    os.replace(tmp, path)
                    self._sync_directory(directory)
                finally:
                    tmp.unlink(missing_ok=True)
                paths.append(path)
            # Persist all newly created directory entries before checkpointing.
            for directory in sorted({parent for path in paths for parent in path.parents
                                     if parent == self.root or self.root in parent.parents},
                                    key=lambda item: len(item.parts), reverse=True):
                self._sync_directory(directory)
            self._pending.clear()
            return paths

    @staticmethod
    def _sync_directory(path: Path) -> None:
        descriptor = os.open(path, os.O_RDONLY)
        try:
            os.fsync(descriptor)
        finally:
            os.close(descriptor)

    @staticmethod
    def _shard(symbol: str) -> int:
        return sum((index + 1) * ord(char) for index, char in enumerate(symbol)) % 16

    @staticmethod
    def _write_parquet(path: Path, bars: list[Bar]) -> None:
        import pyarrow as pa
        import pyarrow.parquet as pq
        # Fixed types also apply when a field is zero in the whole batch.
        rows = [bar.to_storage_dict() for bar in sorted(bars, key=lambda bar: (bar.symbol, bar.bucket_start_ns))]
        schema = pa.schema([
            ("symbol", pa.string()), ("interval", pa.string()), ("trading_day", pa.string()),
            *[(key, pa.int64()) for key in ("bucket_start_ns", "bucket_end_ns", "open_e4", "high_e4", "low_e4",
                                           "close_e4", "volume", "amount_e4", "updated_ts_ns", "version")],
            ("source_seq_first", pa.uint64()), ("source_seq_last", pa.uint64()),
            ("is_final", pa.bool_()), ("status", pa.string()), ("quality", pa.string()),
        ])
        table = pa.Table.from_pylist(rows, schema=schema)
        pq.write_table(table, path, compression="zstd", write_statistics=True)

    def files(self, interval: Interval, trading_day: str | None = None, *,
              symbol: str | None = None, start_ns: int | None = None, end_ns: int | None = None) -> list[str]:
        shard = f"shard={self._shard(symbol):02d}" if symbol else "shard=*"
        first = TradingCalendar._local(start_ns).date().isoformat() if start_ns is not None else None
        last = TradingCalendar._local(end_ns - 1).date().isoformat() if end_ns is not None else None
        paths = []
        for directory in (self.root / f"interval={interval.value}").glob(
                f"trading_day={trading_day}" if trading_day else "trading_day=*"):
            day = directory.name.removeprefix("trading_day=")
            if (first and day < first) or (last and day > last):
                continue
            paths.extend(str(path) for path in directory.glob(f"{shard}/part-*.parquet"))
        return sorted(paths)

    def query(self, symbol: str, interval: Interval, start_ns: int | None = None,
              end_ns: int | None = None, limit: int = 2000) -> list[dict]:
        if limit < 1:
            raise ValueError("limit must be positive")
        with self._lock:
            files = self.files(interval, symbol=symbol, start_ns=start_ns, end_ns=end_ns)
            pending = [bar for bar in self._pending.values() if bar.symbol == symbol and bar.interval == interval
                       and (start_ns is None or bar.bucket_start_ns >= start_ns)
                       and (end_ns is None or bar.bucket_start_ns < end_ns)]
        rows = []
        if files:
            import duckdb
            where = ["symbol = ?"]
            params: list[object] = [files, symbol]
            if start_ns is not None:
                where.append("bucket_start_ns >= ?")
                params.append(start_ns)
            if end_ns is not None:
                where.append("bucket_start_ns < ?")
                params.append(end_ns)
            params.append(limit)
            sql = f"""
                SELECT * FROM read_parquet(?, hive_partitioning=false)
                WHERE {' AND '.join(where)}
                QUALIFY row_number() OVER (
                  PARTITION BY symbol, interval, bucket_start_ns ORDER BY version DESC
                ) = 1
                ORDER BY bucket_start_ns DESC LIMIT ?
            """
            with duckdb.connect(database=":memory:") as connection:
                result = connection.execute(sql, params)
                columns = [item[0] for item in result.description]
                rows = [dict(zip(columns, row)) for row in result.fetchall()]
        latest = {int(row["bucket_start_ns"]): row for row in rows}
        for bar in pending:
            previous = latest.get(bar.bucket_start_ns)
            if previous is None or int(previous["version"]) < bar.version:
                latest[bar.bucket_start_ns] = bar.to_storage_dict()
        return [Bar.from_dict(row).to_dict() for _, row in sorted(latest.items())[-limit:]]
