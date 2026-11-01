import unittest
import math
from datetime import datetime, timezone

from ai_signal.single_timing import SingleTimingPredictor, SingleTimingRuntime, Tick
from ai_signal.single_timing.contracts import FeatureSnapshot


class SingleTimingTests(unittest.TestCase):
    def test_predictor_direction(self):
        ts = datetime.now(timezone.utc)
        result = SingleTimingPredictor().predict(
            FeatureSnapshot("A", ts, {"price": 11.0, "ema": 10.0}))
        self.assertEqual(result[2], 1)

    def test_runtime_accepts_tick(self):
        runtime = SingleTimingRuntime(["A"], SingleTimingPredictor())
        ts = datetime(2026, 1, 1, 9, 30, tzinfo=timezone.utc)
        self.assertEqual(len(runtime.on_tick(Tick("A", ts, 10))), 0)
        with self.assertRaises(ValueError):
            runtime.on_tick(Tick("B", ts, 10))

    def test_snapshot_rejects_nan(self):
        with self.assertRaises(ValueError):
            FeatureSnapshot("A", datetime.now(timezone.utc), {"price": math.nan})
