from __future__ import annotations

import json
import os
from pathlib import Path


class BarJournal:
    """Tail only complete records. Never auto-reset on truncation/replacement."""

    def __init__(self, path: str | Path, cursor: dict | None = None) -> None:
        self.path = Path(path)
        self.offset = int((cursor or {}).get("offset", 0))
        self.identity = (cursor or {}).get("identity")
        self.boot_id = (cursor or {}).get("boot_id")
        self.seq = int((cursor or {}).get("seq", 0))

    def snapshot(self) -> dict:
        return {"offset": self.offset, "identity": self.identity, "boot_id": self.boot_id, "seq": self.seq}

    def read(self, limit: int = 4096) -> list[tuple[int, dict]]:
        if not self.path.exists():
            if self.identity is not None:
                raise RuntimeError("source journal disappeared; restore it before resuming")
            return []
        records = []
        with self.path.open("rb") as stream:
            info = os.fstat(stream.fileno())
            identity = f"{info.st_dev}:{info.st_ino}"
            if self.identity is not None and self.identity != identity:
                raise RuntimeError("source journal was replaced; use an explicit offline rebuild")
            if info.st_size < self.offset:
                raise RuntimeError("source journal was truncated")
            self.identity = identity
            stream.seek(self.offset)
            for _ in range(limit):
                raw = stream.readline(65537)
                if len(raw) > 65536:
                    raise ValueError("oversized source journal record")
                if not raw.endswith(b"\n"):
                    break
                record = json.loads(raw)
                if record.get("schema") != 1:
                    raise ValueError("unsupported source journal schema")
                records.append((stream.tell(), record))
        return records

    def accept(self, offset: int, record: dict) -> None:
        boot = record.get("boot_id")
        seq = record.get("seq")
        if not isinstance(boot, str) or not isinstance(seq, int):
            raise ValueError("invalid source journal sequence")
        if record.get("event") == "begin":
            if seq != 1 or boot == self.boot_id:
                raise ValueError("invalid source journal begin")
        elif boot != self.boot_id or seq != self.seq + 1:
            raise ValueError("source journal sequence gap")
        self.offset, self.boot_id, self.seq = offset, boot, seq
