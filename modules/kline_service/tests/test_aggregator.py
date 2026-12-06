from dataclasses import replace
from datetime import datetime

from kline_service.aggregator import BarAggregator
from kline_service.models import Bar, Interval


def ns(text: str) -> int:
    return int(datetime.fromisoformat(text).timestamp()) * 1_000_000_000


OPEN = ns("2026-11-26T09:30:00+08:00")
MINUTE = 60_000_000_000


def bar(minute: int = 0, *, version: int = 1, final: bool = False, volume: int = 100, price: int = 100000) -> Bar:
    start = OPEN + minute * MINUTE
    return Bar("600519", Interval.M1, "2026-11-26", start, start + MINUTE,
               price, price, price, price, volume, volume * price, version, version,
               is_final=final, version=version, updated_ts_ns=start)


def test_provisional_replacement_and_close_never_double_count():
    agg = BarAggregator()
    agg.on_bar(bar(volume=100))
    agg.on_bar(bar(volume=150, version=2, price=110000))
    assert agg.current("600519", Interval.M5).volume == 150
    agg.on_bar(bar(volume=150, version=3, final=True, price=110000))
    assert agg.on_bar(bar(volume=500, version=2)) == []
    for minute in range(1, 5):
        agg.on_bar(bar(minute, final=True, volume=10, price=90000 + minute))
    five = agg.current("600519", Interval.M5)
    assert five.is_final and five.volume == 190
    assert (five.open_e4, five.high_e4, five.low_e4, five.close_e4) == (110000, 110000, 90001, 90004)


def test_correction_rebuilds_old_bucket_without_regressing_current():
    agg = BarAggregator()
    agg.on_bar(bar(final=True))
    agg.on_bar(bar(5, final=True))
    updates = agg.on_bar(bar(version=2, final=True, volume=120))
    corrected = next(item for item in updates if item.interval == Interval.M5)
    assert corrected.is_final and corrected.volume == 120
    assert agg.current("600519", Interval.M1).bucket_start_ns == OPEN + 5 * MINUTE
    assert agg.current("600519", Interval.M5).bucket_start_ns == OPEN + 5 * MINUTE
    assert agg.current("600519", Interval.D1).volume == 220


def test_watermark_closes_sparse_buckets_and_session_alignment():
    agg = BarAggregator()
    agg.on_bar(bar(final=True))
    updates = agg.advance(OPEN + 5 * MINUTE)
    assert any(item.interval == Interval.M5 and item.is_final for item in updates)
    agg.on_bar(bar(119, final=True))  # 11:29, morning 60m ends 11:30
    assert agg.current("600519", Interval.M60).bucket_end_ns == OPEN + 120 * MINUTE
    agg.on_bar(bar(210, final=True))  # 13:00
    assert agg.current("600519", Interval.M60).bucket_start_ns == OPEN + 210 * MINUTE
    assert agg.current("600519", Interval.D1).bucket_end_ns == OPEN + 330 * MINUTE


def test_checkpoint_round_trip_and_truncated_end():
    agg = BarAggregator()
    agg.on_bar(bar(final=True))
    restored = BarAggregator()
    restored.restore(agg.snapshot())
    assert restored.current("600519", Interval.D1) == agg.current("600519", Interval.D1)
    ended = restored.finish()
    assert all(item.is_final and item.status == "partial" for item in ended)
    assert restored.finish() == []
    restored.on_bar(bar(1, final=True))
    assert restored.current("600519", Interval.D1).version > ended[-1].version


def test_final_child_cannot_regress_and_new_day_resets_volume():
    agg = BarAggregator()
    agg.on_bar(bar(final=True))
    assert agg.on_bar(bar(version=100, final=False)) == []
    tomorrow = replace(bar(final=True), trading_day="2026-11-27", bucket_start_ns=OPEN + 86400_000_000_000,
                       bucket_end_ns=OPEN + 86400_000_000_000 + MINUTE)
    agg.on_bar(tomorrow)
    assert agg.current("600519", Interval.D1).volume == 100
