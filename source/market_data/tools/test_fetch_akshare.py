import importlib.util
import unittest
from pathlib import Path


MODULE_PATH = Path(__file__).with_name("fetch_akshare.py")
SPEC = importlib.util.spec_from_file_location("fetch_akshare", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class FakeFrame:
    def to_dict(self, orient):
        self.orient = orient
        return [
            {"日期": "2024-01-02", "开盘": 10, "最高": 11, "最低": 9.5, "收盘": 10.5, "成交量": 100, "成交额": 1050},
            {"日期": "2024-01-03", "开盘": 10.5, "最高": 12, "最低": 10, "收盘": 11.5, "成交量": 120, "成交额": 1380},
        ]


class EnglishFakeFrame:
    def to_dict(self, orient):
        self.orient = orient
        return [
            {
                "date": "2024-01-02",
                "open": 10,
                "high": 11,
                "low": 9.5,
                "close": 10.5,
                "volume": 100,
                "amount": 1050,
            }
        ]


class FetchAkshareTest(unittest.TestCase):
    def test_normalize_produces_replay_rows(self):
        rows = list(MODULE.normalize("600519", FakeFrame()))
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["symbol"], "600519")
        self.assertEqual(rows[0]["pre_close"], "")
        self.assertEqual(rows[1]["pre_close"], 10.5)
        self.assertEqual(rows[0]["total_volume"], 100)
        self.assertEqual(rows[0]["upper_limit"], "")
        self.assertEqual(rows[0]["bid1_qty"], "")
        self.assertGreater(rows[0]["ts_ns"], 0)

    def test_normalize_accepts_sina_english_columns(self):
        rows = list(MODULE.normalize("600519", EnglishFakeFrame()))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["last"], 10.5)
        self.assertEqual(rows[0]["total_volume"], 100)
        self.assertEqual(rows[0]["total_amount"], 1050)


if __name__ == "__main__":
    unittest.main()
