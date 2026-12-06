import asyncio
import json
from dataclasses import replace

import pytest

from kline_service.journal import BarJournal
from kline_service.models import Interval
from kline_service.service import KlineService
from test_aggregator import bar


def write(path, records, mode="a"):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open(mode) as stream:
        for record in records:
            stream.write(json.dumps(record) + "\n")


def records(*bars, boot="test"):
    output = [{"event": "begin"}]
    output += [{"event": "bar", "bar": item.to_dict()} for item in bars]
    return [dict(schema=1, boot_id=boot, seq=index + 1, **value) for index, value in enumerate(output)]


def test_partial_line_and_replaced_file_are_not_silently_skipped(tmp_path):
    path = tmp_path / "bars.jsonl"
    write(path, records())
    with path.open("a") as stream:
        stream.write('{"schema":1')
    journal = BarJournal(path)
    batch = journal.read()
    assert len(batch) == 1
    journal.accept(*batch[0])
    assert journal.read() == []
    path.rename(tmp_path / "old")
    write(path, records(boot="replacement"))
    with pytest.raises(RuntimeError, match="replaced"):
        journal.read()


def test_checkpoint_recovery_and_truncation(tmp_path):
    async def scenario():
        path = tmp_path / "source.jsonl"
        write(path, records(bar(final=True)))
        runtime = KlineService(tmp_path / "data", path)
        await runtime.poll()
        await runtime.close()
        checkpoint = json.loads((tmp_path / "data/checkpoint.json").read_text())
        assert checkpoint["cursor"]["offset"] == path.stat().st_size
        restored = KlineService(tmp_path / "data", path)
        assert await restored.poll() == 0
        assert restored.query("600519", Interval.D1)[0]["volume"] == "100"
        write(path, [], "w")
        with pytest.raises(RuntimeError, match="truncated"):
            await restored.poll()
        assert restored.error
        await restored.close()
    asyncio.run(scenario())


def test_persistence_failure_never_commits_cursor_and_replays(tmp_path, monkeypatch):
    async def scenario():
        path = tmp_path / "source.jsonl"
        write(path, records(bar(final=True)))
        runtime = KlineService(tmp_path / "data", path, flush_seconds=0)
        def fail():
            raise OSError("disk full")
        monkeypatch.setattr(runtime.store, "flush", fail)
        with pytest.raises(OSError):
            await runtime.poll()
        assert not runtime.checkpoint.path.exists()
        await runtime.close()
        recovered = KlineService(tmp_path / "data", path)
        await recovered.poll()
        assert recovered.query("600519", Interval.M1)[0]["volume"] == "100"
        await recovered.close()
    asyncio.run(scenario())


def test_sequence_gap_and_overlapping_producer_restart_fail_explicitly(tmp_path):
    async def scenario():
        path = tmp_path / "source.jsonl"
        write(path, records(bar(final=True)))
        runtime = KlineService(tmp_path / "data", path)
        await runtime.poll()
        write(path, records(bar(final=True), boot="restarted"))
        with pytest.raises(RuntimeError, match="overlaps"):
            await runtime.poll()
        await runtime.close()
        broken = tmp_path / "broken.jsonl"
        values = records(bar(final=True))
        values[1]["seq"] = 3
        write(broken, values)
        runtime = KlineService(tmp_path / "other", broken)
        with pytest.raises(ValueError, match="sequence gap"):
            await runtime.poll()
        await runtime.close()
    asyncio.run(scenario())


def test_data_directory_has_a_single_writer(tmp_path):
    async def scenario():
        runtime = KlineService(tmp_path / "data")
        with pytest.raises(RuntimeError, match="another kline_service"):
            KlineService(tmp_path / "data")
        await runtime.close()
        replacement = KlineService(tmp_path / "data")
        await replacement.close()
    asyncio.run(scenario())
