from __future__ import annotations

from dataclasses import dataclass
from datetime import date, datetime, time, timedelta, timezone
from zoneinfo import ZoneInfo

from .models import Interval


SHANGHAI = ZoneInfo("Asia/Shanghai")
UTC = timezone.utc


@dataclass(frozen=True, slots=True)
class Bucket:
    trading_day: str
    start_ns: int
    end_ns: int


class TradingCalendar:
    """A-share weekday calendar for the first implementation.

    The holiday table is intentionally injectable. Production deployments should
    load the exchange calendar instead of relying on the weekday fallback.
    """

    def __init__(self, holidays: set[date] | None = None) -> None:
        self.holidays = holidays or set()

    @staticmethod
    def _ns(value: datetime) -> int:
        delta = value.astimezone(UTC) - datetime(1970, 1, 1, tzinfo=UTC)
        return (delta.days * 86400 + delta.seconds) * 1_000_000_000 + delta.microseconds * 1000

    @staticmethod
    def _local(ts_ns: int) -> datetime:
        seconds, remainder = divmod(ts_ns, 1_000_000_000)
        return (datetime.fromtimestamp(seconds, tz=UTC) + timedelta(microseconds=remainder // 1000)).astimezone(SHANGHAI)

    def is_trading_day(self, day: date) -> bool:
        return day.weekday() < 5 and day not in self.holidays

    def sessions(self, day: date) -> tuple[tuple[datetime, datetime], ...]:
        if not self.is_trading_day(day):
            return ()
        return (
            (datetime.combine(day, time(9, 30), SHANGHAI), datetime.combine(day, time(11, 30), SHANGHAI)),
            (datetime.combine(day, time(13, 0), SHANGHAI), datetime.combine(day, time(15, 0), SHANGHAI)),
        )

    def session_open_ns(self, day: date) -> int:
        sessions = self.sessions(day)
        return 0 if not sessions else self._ns(sessions[0][0])

    def bucket(self, ts_ns: int, interval: Interval) -> Bucket | None:
        local = self._local(ts_ns)
        day = local.date()
        for session_start, session_end in self.sessions(day):
            if not (session_start <= local < session_end):
                continue
            if interval is Interval.D1:
                return Bucket(day.isoformat(), self._ns(self.sessions(day)[0][0]), self._ns(self.sessions(day)[-1][1]))
            minutes = interval.minutes
            assert minutes is not None
            elapsed = int((local - session_start).total_seconds() // 60)
            bucket_start = session_start + timedelta(minutes=(elapsed // minutes) * minutes)
            bucket_end = min(bucket_start + timedelta(minutes=minutes), session_end)
            return Bucket(day.isoformat(), self._ns(bucket_start), self._ns(bucket_end))
        return None

    def bucket_for_bar(self, bar_start_ns: int, interval: Interval) -> Bucket | None:
        return self.bucket(bar_start_ns, interval)
