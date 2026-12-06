from __future__ import annotations

import argparse
import asyncio
import subprocess
from pathlib import Path

from .service import KlineService


async def consume(service: KlineService) -> None:
    try:
        while True:
            offset = service.journal.offset
            await service.poll()
            if service.journal.offset == offset:
                break
    finally:
        await service.close()


def main() -> None:
    parser = argparse.ArgumentParser(description="C++ CSV -> 1m journal -> Python rollup/Parquet")
    parser.add_argument("csv_path")
    parser.add_argument("--bar-replay-bin", default="build/market_data/lumin-bar-replay")
    parser.add_argument("--timestamp-mode", choices=("utc", "shanghai-local"), default="utc")
    parser.add_argument("--data-root", default="data/market_bars")
    args = parser.parse_args()
    root = Path(args.data_root)
    journal = root / "input/one_minute.jsonl"
    if journal.exists():
        raise SystemExit("offline replay requires a fresh data directory; existing journal would overlap history")
    subprocess.run([str(Path(args.bar_replay_bin).resolve()), args.csv_path, str(journal), args.timestamp_mode], check=True)
    asyncio.run(consume(KlineService(root, journal)))
    print(f"Parquet ready in {root}")


if __name__ == "__main__":
    main()
