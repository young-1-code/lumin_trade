from dataclasses import replace

import pyarrow.parquet as pq
import pytest

from kline_service.models import Interval
from kline_service.store import ParquetStore
from test_aggregator import OPEN, MINUTE, bar


def test_parquet_numeric_schema_latest_versions_and_recent_limit(tmp_path):
    store = ParquetStore(tmp_path)
    store.add_many([bar(index, final=True) for index in range(10)])
    store.add(replace(bar(0, final=True, version=2), source_seq_first=2**64 - 2, source_seq_last=2**64 - 1))
    paths = store.flush()
    assert pq.ParquetFile(paths[0]).schema_arrow.field("close_e4").type.bit_width == 64
    assert pq.ParquetFile(paths[0]).schema_arrow.field("bucket_start_ns").type.bit_width == 64
    store.add(bar(9, final=True, version=2, price=9007199254740993))
    # Pending data is queryable before Parquet is flushed.
    rows = store.query("600519", Interval.M1, limit=2)
    assert [int(row["bucket_start_ns"]) for row in rows] == [OPEN + 8 * MINUTE, OPEN + 9 * MINUTE]
    assert rows[-1]["close_e4"] == "9007199254740993"
    store.flush()
    store.add(bar(9, final=True, version=2, price=9007199254740993))
    store.flush()  # repeated crash recovery output
    assert len(store.query("600519", Interval.M1)) == 10
    assert store.query("600519", Interval.M1)[0]["source_seq_last"] == str(2**64 - 1)
    assert len(store.query("600519", Interval.M1, OPEN + 2 * MINUTE, OPEN + 5 * MINUTE)) == 3


def test_failed_flush_retains_pending_and_retry_is_safe(tmp_path, monkeypatch):
    store = ParquetStore(tmp_path)
    store.add(bar(final=True))
    original = store._write_parquet
    def fail(*_args):
        raise OSError("disk full")
    monkeypatch.setattr(store, "_write_parquet", fail)
    with pytest.raises(OSError):
        store.flush()
    assert store.query("600519", Interval.M1)[0]["volume"] == "100"
    monkeypatch.setattr(store, "_write_parquet", original)
    store.flush()
    assert len(store.query("600519", Interval.M1)) == 1
