from __future__ import annotations

from collections import deque
from datetime import datetime, timedelta, timezone
from math import log
from typing import Deque

from .contracts import Bar, FeatureSnapshot, Tick


class FeatureEngine:
    """Incremental O(1) tick features and one-minute bar aggregation."""

    def __init__(self, code: str, *, tick_capacity: int = 240, bar_capacity: int = 240,
                 ema_alpha: float = 0.2) -> None:
        if not code or tick_capacity < 2 or bar_capacity < 2 or not 0 < ema_alpha <= 1:
            raise ValueError("invalid feature engine configuration")
        self.code = code
        self._ticks: Deque[Tick] = deque(maxlen=tick_capacity)
        self._bars: Deque[Bar] = deque(maxlen=bar_capacity)
        self._ema: float | None = None
        self._last_price: float | None = None
        self._volume = 0.0
        self._bar: dict[str, object] | None = None
        self._alpha = ema_alpha
        self._last_ts: datetime | None = None

    @property
    def bars(self) -> tuple[Bar, ...]:
        return tuple(self._bars)

    def on_tick(self, tick: Tick) -> FeatureSnapshot:
        if tick.code != self.code:
            raise ValueError("tick code does not match engine")
        if self._last_ts is not None and tick.ts < self._last_ts:
            raise ValueError("ticks must arrive in timestamp order")
        self._last_ts = tick.ts
        self._ticks.append(tick)
        self._ema = tick.price if self._ema is None else self._alpha * tick.price + (1 - self._alpha) * self._ema
        self._volume += tick.volume
        ret = 0.0 if self._last_price is None else log(tick.price / self._last_price)
        self._last_price = tick.price
        self._update_bar(tick)
        bid_ask = tick.bid_volume + tick.ask_volume
        pressure = 0.0 if bid_ask == 0 else (tick.bid_volume - tick.ask_volume) / bid_ask
        values = {
            "price": tick.price, "ema": self._ema, "log_return": ret,
            "cumulative_volume": self._volume, "order_pressure": pressure,
            "bar_close": float(self._bar["close"]) if self._bar else tick.price,
            "bar_volume": float(self._bar["volume"]) if self._bar else tick.volume,
        }
        return FeatureSnapshot(self.code, tick.ts, values, tuple(self._bars) + self._current_bar())

    def _update_bar(self, tick: Tick) -> None:
        start = tick.ts.replace(second=0, microsecond=0)
        end = start + timedelta(minutes=1)
        if self._bar is not None and start != self._bar["start"]:
            self._bars.append(Bar(self.code, self._bar["start"], self._bar["end"], self._bar["open"],
                                  self._bar["high"], self._bar["low"], self._bar["close"], self._bar["volume"]))
            self._bar = None
        if self._bar is None:
            self._bar = {"start": start, "end": end, "open": tick.price, "high": tick.price,
                         "low": tick.price, "close": tick.price, "volume": tick.volume}
        else:
            self._bar["high"] = max(float(self._bar["high"]), tick.price)
            self._bar["low"] = min(float(self._bar["low"]), tick.price)
            self._bar["close"] = tick.price
            self._bar["volume"] = float(self._bar["volume"]) + tick.volume

    def _current_bar(self) -> tuple[Bar, ...]:
        if self._bar is None:
            return ()
        b = self._bar
        return (Bar(self.code, b["start"], b["end"], b["open"], b["high"], b["low"], b["close"], b["volume"]),)
