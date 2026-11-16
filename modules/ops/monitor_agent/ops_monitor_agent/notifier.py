from __future__ import annotations

import asyncio
import hashlib
import json
import urllib.error
import urllib.request
from typing import Any

ENDPOINTS = {
    "event": ("/internal/ops/events:batch", "events"),
    "incident": ("/internal/ops/incidents:upsert", "incidents"),
    "diagnosis": ("/internal/ops/diagnoses:upsert", "diagnoses"),
    "check_run": ("/internal/ops/check-runs:batch", "check_runs"),
}


class AdminBackendNotifier:
    """Pushes the bounded outbox to fixed admin-backend service endpoints."""

    def __init__(self, *, base_url: str | None = None, token: str | None = None,
                 timeout_seconds: float = 2.0, opener: Any = None):
        self.base_url = str(base_url or "").rstrip("/")
        self.token = str(token or "")
        self.timeout_seconds = max(0.1, float(timeout_seconds))
        self.opener = opener or urllib.request.urlopen

    def enabled(self) -> bool:
        return bool(self.base_url and self.token)

    def _post_sync(self, path: str, body: dict[str, Any], idempotency_key: str) -> Any:
        if not self.enabled():
            return {"skipped": True}
        data = json.dumps(body, ensure_ascii=False, separators=(",", ":")).encode()
        request = urllib.request.Request(
            f"{self.base_url}{path}", data=data, method="POST",
            headers={"content-type": "application/json", "x-ops-agent-token": self.token,
                     "idempotency-key": idempotency_key},
        )
        try:
            with self.opener(request, timeout=self.timeout_seconds) as response:
                raw = response.read()
                payload = json.loads(raw.decode() or "{}") if raw else {}
                status = getattr(response, "status", 200)
        except urllib.error.HTTPError as exc:
            raw = exc.read().decode(errors="replace")
            try:
                payload = json.loads(raw or "{}")
            except json.JSONDecodeError:
                payload = {}
            status = exc.code
        if status < 200 or status >= 300 or payload.get("code") != 0:
            raise RuntimeError(payload.get("message") or f"admin-backend returned {status}")
        return payload.get("data")

    async def post(self, path: str, body: dict[str, Any], idempotency_key: str) -> Any:
        return await asyncio.to_thread(self._post_sync, path, body, idempotency_key)

    async def heartbeat(self, snapshot: dict[str, Any] | None = None) -> Any:
        body = {"state": "READY", **(snapshot or {})}
        return await self.post("/internal/ops/sync-heartbeat", body, f"ops-heartbeat-{int(asyncio.get_running_loop().time() * 1000)}")

    async def flush(self, repository: Any, *, limit: int = 100) -> list[dict[str, Any]]:
        results = []
        for item in repository.claim_outbox(limit):
            endpoint = ENDPOINTS.get(item["kind"])
            try:
                if not endpoint:
                    raise RuntimeError(f"unsupported outbox kind: {item['kind']}")
                path, key = endpoint
                digest = hashlib.sha256(str(item["dedupe_key"]).encode()).hexdigest()[:24]
                await self.post(path, {key: [item["payload"]]}, f"ops-{digest}")
                repository.mark_delivered(item["outbox_id"])
                results.append({"id": item["outbox_id"], "delivered": True})
            except Exception as exc:
                repository.mark_retry(item["outbox_id"], exc)
                results.append({"id": item["outbox_id"], "delivered": False, "error": str(exc)})
        return results

