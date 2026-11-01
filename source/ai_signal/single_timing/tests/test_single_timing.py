import unittest
import math
import tempfile
from pathlib import Path
from datetime import datetime, timezone

from ai_signal.single_timing import SingleTimingPredictor, SingleTimingRuntime, Tick
from ai_signal.single_timing.contracts import FeatureSnapshot
from ai_signal.single_timing.train import train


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

    def test_training_produces_model_json(self):
        with tempfile.TemporaryDirectory() as d:
            source, target = Path(d) / "bars.csv", Path(d) / "model.json"
            source.write_text("code,datetime,open,high,low,close,volume\n" + "\n".join(
                f"A,2026-01-01 09:{i:02d},10,10.2,9.8,{10 + i * .01:.4f},{100 + i}" for i in range(20)), encoding="utf-8")
            model = train(source, target)
            self.assertTrue(target.exists())
            self.assertEqual(model["model_type"], "logistic_timing_baseline")
