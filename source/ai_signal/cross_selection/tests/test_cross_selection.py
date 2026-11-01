import json
import math
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path

from ai_signal.cross_selection import (
    CrossSelectionPredictor, CrossSelectionRuntime, FeatureEngine, ModelRegistry,
    Prediction, SignalGenerator, SignalPolicy, Tick,
)
from ai_signal.cross_selection.contracts import FeatureSnapshot


class CrossSelectionTests(unittest.TestCase):
    def test_feature_engine_builds_bar(self):
        e = FeatureEngine("000001")
        ts = datetime(2026, 1, 1, 9, 30, tzinfo=timezone.utc)
        snap = e.on_tick(Tick("000001", ts, 10, 100, bid_volume=30, ask_volume=10))
        self.assertEqual(snap.values["price"], 10)
        e.on_tick(Tick("000001", ts + timedelta(minutes=1), 11, 50))
        self.assertEqual(len(e.bars), 1)

    def test_predictor_ranks_batch(self):
        ts = datetime.now(timezone.utc)
        rows = {"A": FeatureSnapshot("A", ts, {"price": 11.0}),
                "B": FeatureSnapshot("B", ts, {"price": 9.0})}
        result = CrossSelectionPredictor().predict(rows)
        self.assertGreater(result["A"][0], result["B"][0])

    def test_runtime_stays_in_cross_directory(self):
        ts = datetime(2026, 1, 1, 9, 30, tzinfo=timezone.utc)
        runtime = CrossSelectionRuntime(["A", "B"], CrossSelectionPredictor())
        for code in ("A", "B"):
            runtime.on_tick(Tick(code, ts, 10))
            runtime.on_tick(Tick(code, ts.replace(minute=31), 10.1))
        self.assertEqual(runtime.predict(), [])

    def test_signal_policy_and_registry(self):
        generator = SignalGenerator({"cross": SignalPolicy(0.5, timedelta(minutes=5)),
                                     "timing": SignalPolicy(0.5, timedelta(minutes=1))})
        ts = datetime.now(timezone.utc)
        self.assertIsNotNone(generator.generate(Prediction("cross", "A", ts, .2, .8, 1, "v1")))
        self.assertIsNone(generator.generate(Prediction("cross", "A", ts, .2, .8, 1, "v1")))
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "lgbm_cross" / "v1"
            p.mkdir(parents=True)
            (p / "model.bin").write_bytes(b"x")
            (p / "metrics.json").write_text(json.dumps({"publishable": True}), encoding="utf-8")
            with self.assertRaises(ValueError):
                ModelRegistry(d).publish("lgbm_cross", "v1")

    def test_invalid_tick_and_unknown_code_are_rejected(self):
        ts = datetime.now(timezone.utc)
        with self.assertRaises(ValueError):
            Tick("A", ts, math.nan)
        runtime = CrossSelectionRuntime(["A"], CrossSelectionPredictor())
        with self.assertRaises(ValueError):
            runtime.on_tick(Tick("B", ts, 10))
