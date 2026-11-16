import csv
import hashlib
import json
import unittest
from collections import defaultdict
from pathlib import Path


ROOT = Path(__file__).resolve().parent / "market_data"


class OfflineDatasetTest(unittest.TestCase):
    def test_manifest_and_snapshot_invariants(self):
        manifest = json.loads((ROOT / "manifest.json").read_text(encoding="utf-8"))
        with (ROOT / "snapshots.csv").open(encoding="utf-8", newline="") as fp:
            rows = list(csv.DictReader(fp))
        self.assertEqual(len(rows), manifest["snapshot_rows"])
        self.assertEqual(set(row["symbol"] for row in rows), set(manifest["symbols"]))
        previous = defaultdict(int)
        for row in rows:
            volume = int(row["total_volume"])
            self.assertGreaterEqual(volume, previous[row["symbol"]])
            previous[row["symbol"]] = volume
            self.assertGreater(float(row["upper_limit"]), float(row["lower_limit"]))
            self.assertGreater(int(row["bid1_qty"]), 0)
            self.assertGreater(int(row["ask1_qty"]), 0)

    def test_bars_ticks_and_signals_have_both_signal_sources(self):
        with (ROOT / "bars_1m.csv").open(encoding="utf-8", newline="") as fp:
            self.assertEqual(sum(1 for _ in csv.DictReader(fp)), 900)
        with (ROOT / "ticks.csv").open(encoding="utf-8", newline="") as fp:
            self.assertEqual(sum(1 for _ in csv.DictReader(fp)), 900)
        signals = [json.loads(line) for line in (ROOT / "signals.jsonl").read_text(encoding="utf-8").splitlines()]
        self.assertEqual(len(signals), 24)
        self.assertEqual({signal["source"] for signal in signals}, {"timing", "cross"})

    def test_downloaded_akshare_daily_dataset_is_auditable(self):
        csv_path = ROOT / "akshare_daily_2024.csv"
        manifest = json.loads((ROOT / "akshare_daily_2024.json").read_text(encoding="utf-8"))
        self.assertEqual(hashlib.sha256(csv_path.read_bytes()).hexdigest(), manifest["sha256"])
        with csv_path.open(encoding="utf-8", newline="") as fp:
            rows = list(csv.DictReader(fp))
        self.assertEqual(len(rows), manifest["total_rows"])
        self.assertEqual(set(manifest["symbols"]), {"000001", "000858", "300750", "600036", "600519", "601318"})
        self.assertTrue(all(row["symbol"] and row["last"] and row["total_volume"] for row in rows))


if __name__ == "__main__":
    unittest.main()
