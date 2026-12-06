import asyncio
import json
import os
from pathlib import Path
import subprocess

import pytest

from kline_service.models import Interval
from kline_service.service import KlineService
from test_aggregator import OPEN, MINUTE


def test_cpp_snapshots_to_parquet_and_recovery(tmp_path):
    binary = Path(os.environ.get("LUMIN_BAR_REPLAY_BIN", "../../build/market_data/lumin-bar-replay"))
    if not binary.is_file():
        pytest.skip("build C++ market_data first; set LUMIN_BAR_REPLAY_BIN")
    source = tmp_path / "snapshots.csv"
    source.write_text("symbol,ts_ns,open,high,low,last,pre_close,total_volume,total_amount\n" + "\n".join([
        f"600519,{OPEN + 1_000_000_000},10,10,10,10,10,100,1000",
        f"600519,{OPEN + 30_000_000_000},10,11,10,11,10,150,1550",
        f"600519,{OPEN + MINUTE + 1_000_000_000},10,11,9,9,10,200,2000",
        f"600519,{OPEN + 4 * MINUTE + 59_000_000_000},10,12,9,12,10,220,2240",
        f"600519,{OPEN + 5 * MINUTE + 3_000_000_000},10,12,9,10,10,230,2340",
    ]) + "\n")
    journal = tmp_path / "source.jsonl"
    subprocess.run([str(binary.resolve()), str(source), str(journal)], check=True, capture_output=True)
    source_bars = [row["bar"] for row in map(json.loads, journal.read_text().splitlines()) if row["event"] == "bar"]
    assert int(source_bars[0]["amount_e4"]) == 1000 * 10000  # CSV yuan -> wire e4

    async def scenario():
        runtime = KlineService(tmp_path / "data", journal)
        await runtime.poll()
        rows = runtime.query("600519", Interval.M5)
        assert rows[0]["volume"] == "220"
        assert (rows[0]["open_e4"], rows[0]["high_e4"], rows[0]["low_e4"], rows[0]["close_e4"]) == (
            "100000", "120000", "90000", "120000")
        assert rows[0]["is_final"] and rows[0]["quality"] == "l1_snapshot"
        assert rows[-1]["status"] == "partial"
        assert rows[0]["amount_e4"] == "22400000"
        await runtime.close()
        recovered = KlineService(tmp_path / "data", journal)
        assert await recovered.poll() == 0
        assert recovered.query("600519", Interval.M5) == rows
        await recovered.close()
    asyncio.run(scenario())
