from __future__ import annotations

import argparse
import asyncio
import logging
import re
import tomllib
from contextlib import asynccontextmanager, suppress
from datetime import date
from pathlib import Path
from typing import Any

from fastapi import FastAPI, HTTPException, WebSocket, WebSocketDisconnect
from fastapi.responses import PlainTextResponse

from .calendar import TradingCalendar
from .models import Interval
from .service import KlineService

logger = logging.getLogger(__name__)


def create_app(service: KlineService | None = None) -> FastAPI:
    runtime = service or KlineService()

    async def consume() -> None:
        try:
            while True:
                count = await runtime.poll()
                await asyncio.sleep(0 if count else 0.05)
        except asyncio.CancelledError:
            raise
        except Exception:
            # Freeze the cursor on failure; health exposes the error. Restart
            # replays from the last durable checkpoint after the cause is fixed.
            logger.exception("K-line journal consumer stopped")

    @asynccontextmanager
    async def lifespan(_app: FastAPI):
        task = asyncio.create_task(consume())
        try:
            yield
        finally:
            task.cancel()
            with suppress(asyncio.CancelledError):
                await task
            await runtime.close()

    app = FastAPI(title="Lumin Kline Service", version="0.2.0", lifespan=lifespan)

    def health_payload() -> dict[str, Any]:
        return runtime.health()

    @app.get("/health")
    @app.get("/healthz")
    async def health() -> dict[str, Any]:
        if runtime.error:
            raise HTTPException(status_code=503, detail=runtime.error)
        return health_payload()

    @app.get("/readyz")
    async def ready() -> dict[str, Any]:
        payload = health_payload()
        if runtime.error:
            raise HTTPException(status_code=503, detail=runtime.error)
        if not runtime.ready:
            raise HTTPException(status_code=503, detail="waiting for market-data journal")
        return payload

    @app.get("/metrics", response_class=PlainTextResponse)
    async def metrics() -> str:
        health = health_payload()
        ready = 1 if health["ready"] else 0
        error = 1 if runtime.error else 0
        lines = [
            "# HELP lumin_kline_ready Whether the K-line journal consumer is ready.",
            "# TYPE lumin_kline_ready gauge",
            f"lumin_kline_ready {ready}",
            "# HELP lumin_kline_error Whether the K-line consumer has stopped on an error.",
            "# TYPE lumin_kline_error gauge",
            f"lumin_kline_error {error}",
            "# HELP lumin_kline_journal_offset Current consumed source journal byte offset.",
            "# TYPE lumin_kline_journal_offset gauge",
            f"lumin_kline_journal_offset {health['journal_offset']}",
            "# HELP lumin_kline_polls_total Journal polling attempts.",
            "# TYPE lumin_kline_polls_total counter",
            f"lumin_kline_polls_total {health['poll_count']}",
            "# HELP lumin_kline_records_processed_total Source journal records processed.",
            "# TYPE lumin_kline_records_processed_total counter",
            f"lumin_kline_records_processed_total {health['records_processed']}",
            "# HELP lumin_kline_bars_emitted_total Bar updates emitted to storage and subscribers.",
            "# TYPE lumin_kline_bars_emitted_total counter",
            f"lumin_kline_bars_emitted_total {health['bars_emitted']}",
            "# HELP lumin_kline_flushes_total Successful checkpoint flushes.",
            "# TYPE lumin_kline_flushes_total counter",
            f"lumin_kline_flushes_total {health['flush_count']}",
            "# HELP lumin_kline_flush_failures_total Failed checkpoint flushes.",
            "# TYPE lumin_kline_flush_failures_total counter",
            f"lumin_kline_flush_failures_total {health['flush_failures']}",
            "# HELP lumin_kline_pending_bars Number of final bars waiting for Parquet flush.",
            "# TYPE lumin_kline_pending_bars gauge",
            f"lumin_kline_pending_bars {health['pending_bars']}",
        ]
        return "\n".join(lines) + "\n"

    @app.get("/api/v1/market/bars")
    async def bars(symbol: str, interval: str = "1m", start_ns: int | None = None,
                   end_ns: int | None = None, limit: int = 2000) -> dict[str, Any]:
        try:
            selected = Interval(interval)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=f"unsupported interval: {interval}") from exc
        if not re.fullmatch(r"[A-Za-z0-9]{1,15}", symbol) or not 1 <= limit <= 50_000:
            raise HTTPException(status_code=400, detail="invalid symbol or limit (1..50000)")
        if any(value is not None and not 0 < value < 9_000_000_000_000_000_000 for value in (start_ns, end_ns)):
            raise HTTPException(status_code=400, detail="invalid nanosecond timestamp")
        if start_ns is not None and end_ns is not None and end_ns <= start_ns:
            raise HTTPException(status_code=400, detail="end_ns must exceed start_ns")
        if runtime.error:
            raise HTTPException(status_code=503, detail=runtime.error)
        rows = await asyncio.to_thread(runtime.query, symbol, selected, start_ns, end_ns, limit)
        return {"symbol": symbol, "interval": selected.value, "bars": rows}

    @app.websocket("/ws/kline/{symbol}/{interval}")
    async def stream(websocket: WebSocket, symbol: str, interval: str) -> None:
        try:
            selected = Interval(interval)
        except ValueError:
            await websocket.close(code=1008)
            return
        if not re.fullmatch(r"[A-Za-z0-9]{1,15}", symbol) or runtime.error:
            await websocket.close(code=1013)
            return
        await websocket.accept()
        queue: asyncio.Queue[dict[str, Any]] = asyncio.Queue(maxsize=256)
        overflow = False

        def on_bar(bar):
            nonlocal overflow
            if overflow:
                return
            payload = {"type": "bar.close" if bar.is_final else "bar.update", "data": bar.to_dict()}
            try:
                queue.put_nowait(payload)
            except asyncio.QueueFull:
                overflow = True
                while not queue.empty():
                    queue.get_nowait()
                queue.put_nowait({"type": "bar.gap", "data": {"reason": "slow_consumer", "resync": True}})

        cancel = runtime.subscribe(symbol, selected, on_bar)

        async def send() -> None:
            rows = await asyncio.to_thread(runtime.query, symbol, selected, limit=2000)
            await websocket.send_json({"type": "bar.snapshot", "data": rows})
            while True:
                try:
                    payload = await asyncio.wait_for(queue.get(), timeout=1)
                except asyncio.TimeoutError:
                    if runtime.error:
                        await websocket.send_json({"type": "bar.gap", "data": {"reason": "consumer_failed", "resync": True}})
                        await websocket.close(code=1011)
                        return
                    continue
                await websocket.send_json(payload)
                if payload["type"] == "bar.gap":
                    await websocket.close(code=1013)
                    return

        async def receive() -> None:
            while True:
                await websocket.receive_text()

        tasks = [asyncio.create_task(send()), asyncio.create_task(receive())]
        try:
            done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for task in done:
                task.result()
        except (WebSocketDisconnect, RuntimeError, asyncio.CancelledError):
            pass
        finally:
            cancel()
            for task in tasks:
                task.cancel()
            with suppress(asyncio.CancelledError):
                await asyncio.gather(*tasks, return_exceptions=True)

    return app


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--config")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--data-root", default="data/market_bars")
    parser.add_argument("--journal")
    args = parser.parse_args()
    config: dict[str, Any] = {}
    if args.config:
        with Path(args.config).open("rb") as stream:
            config = tomllib.load(stream)
    calendar = TradingCalendar({date.fromisoformat(value) for value in config.get("holidays", [])})
    import uvicorn
    service = KlineService(config.get("data_root", args.data_root), config.get("journal", args.journal),
                           calendar=calendar, flush_seconds=float(config.get("flush_seconds", 60)))
    uvicorn.run(create_app(service), host=config.get("host", args.host), port=int(config.get("port", args.port)))


if __name__ == "__main__":
    main()
