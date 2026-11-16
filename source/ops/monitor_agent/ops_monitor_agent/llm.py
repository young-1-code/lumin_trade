"""Optional OpenAI-compatible diagnosis provider.

The proxy is configured through environment variables and is disabled unless
``OPS_AGENT_ENABLE_AI`` is explicitly enabled by the process entry point.
Credentials are never included in logs or diagnosis evidence.
"""
from __future__ import annotations

import asyncio
import json
import os
import re
import ssl
import threading
import urllib.error
import urllib.request
from typing import Any

from .query import redact


def _json_content(value: Any) -> str:
    if isinstance(value, str):
        return value
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), default=str)


def _parse_json_object(text: str) -> dict[str, Any]:
    cleaned = str(text or "").strip()
    cleaned = re.sub(r"^```(?:json)?\s*|\s*```$", "", cleaned, flags=re.I | re.S).strip()
    try:
        value = json.loads(cleaned)
    except json.JSONDecodeError:
        return {"summary": cleaned[:2000] or "insufficient_evidence", "impact": [], "hypotheses": [], "recommended_checks": []}
    return value if isinstance(value, dict) else {"summary": cleaned[:2000], "impact": [], "hypotheses": [], "recommended_checks": []}


class OpenAICompatibleDiagnosisProvider:
    """Calls ``/v1/chat/completions`` and returns the Agent diagnosis shape."""

    def __init__(self, *, base_url: str, model: str, token: str, timeout_seconds: float = 30.0,
                 max_tokens: int = 600, opener: Any = None):
        self.base_url = str(base_url or "").rstrip("/")
        self.model = str(model or "")
        self.token = str(token or "")
        self.timeout_seconds = max(1.0, float(timeout_seconds))
        self.max_tokens = max(16, int(max_tokens))
        self.opener = opener or urllib.request.urlopen

    @classmethod
    def from_env(cls) -> "OpenAICompatibleDiagnosisProvider | None":
        base_url = os.getenv("ANTHROPIC_BASE_URL") or os.getenv("OPENAI_BASE_URL")
        model = os.getenv("ANTHROPIC_MODEL") or os.getenv("OPENAI_MODEL")
        token = os.getenv("ANTHROPIC_AUTH_TOKEN") or os.getenv("OPENAI_API_KEY")
        if not base_url or not model or not token:
            return None
        # Treat deployment environment variables as untrusted input. A malformed
        # value should fall back to a safe default instead of preventing the
        # read-only monitor from starting, while bounds keep a bad value from
        # creating an effectively unbounded request.
        timeout_seconds = _env_float("OPS_AGENT_LLM_TIMEOUT_SECONDS", 8.0, minimum=1.0, maximum=120.0)
        max_tokens = _env_int("OPS_AGENT_LLM_MAX_TOKENS", 300, minimum=16, maximum=4000)
        return cls(base_url=base_url, model=model, token=token,
                   timeout_seconds=timeout_seconds, max_tokens=max_tokens)

    def enabled(self) -> bool:
        return bool(self.base_url and self.model and self.token)

    def _call_sync(self, context: dict[str, Any]) -> dict[str, Any]:
        if not self.enabled():
            raise RuntimeError("LLM diagnosis provider is not configured")
        incident = context.get("incident") or {}
        event = context.get("event") or {}
        evidence = redact({
            "chat_message": str(context.get("chat_message") or "")[:4000],
            "incident": {key: incident.get(key) for key in ("incident_id", "service", "severity", "summary", "status")},
            "event": {key: event.get(key) for key in ("event_id", "check_id", "service", "severity", "event_type", "message", "facts", "evidence_refs")},
        })
        debug = bool(context.get("debug"))
        body = {
            "model": self.model,
            "max_tokens": self.max_tokens,
            "temperature": 0,
            "messages": [
                {"role": "system", "content": "你是只读自动化运维监控诊断器。禁止执行任何动作。请用简洁中文回答管理端的问题，只给出结论、证据和建议检查项。" if debug else "你是只读自动化运维监控诊断器。禁止执行任何动作，只根据证据输出 JSON 对象，字段为 summary、impact、hypotheses、recommended_checks。"},
                {"role": "user", "content": _json_content(evidence)},
            ],
        }
        request = urllib.request.Request(
            f"{self.base_url}/v1/chat/completions",
            data=json.dumps(body, ensure_ascii=False).encode(), method="POST",
            headers={"content-type": "application/json", "authorization": f"Bearer {self.token}"},
        )
        try:
            with self.opener(request, timeout=self.timeout_seconds, context=ssl.create_default_context()) as response:
                status = int(getattr(response, "status", 200))
                payload = json.loads(response.read().decode(errors="replace") or "{}")
        except urllib.error.HTTPError as exc:
            raise RuntimeError(f"LLM provider returned HTTP {exc.code}") from exc
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            raise RuntimeError(f"LLM provider request failed: {type(exc).__name__}") from exc
        if status < 200 or status >= 300:
            raise RuntimeError(f"LLM provider returned HTTP {status}")
        try:
            text = payload["choices"][0]["message"]["content"]
        except (KeyError, IndexError, TypeError) as exc:
            raise RuntimeError("LLM provider response has no chat completion") from exc
        diagnosis = redact(_parse_json_object(text))
        diagnosis["action_taken"] = False
        diagnosis.setdefault("impact", [])
        diagnosis.setdefault("hypotheses", [])
        diagnosis.setdefault("recommended_checks", [])
        diagnosis["model_name"] = payload.get("model") or self.model
        diagnosis.setdefault("model_version", "openai-compatible-v1")
        diagnosis.setdefault("evidence_refs", event.get("evidence_refs") or [])
        return diagnosis

    def _stream_sync(self, context: dict[str, Any], emit: Any) -> None:
        """Read OpenAI-compatible SSE deltas in a worker thread.

        Providers that ignore ``stream=true`` are handled as a single final
        response, so the admin console still receives a valid terminal event.
        """
        if not self.enabled():
            raise RuntimeError("LLM diagnosis provider is not configured")
        incident = context.get("incident") or {}
        event = context.get("event") or {}
        evidence = redact({
            "chat_message": str(context.get("chat_message") or "")[:4000],
            "incident": {key: incident.get(key) for key in ("incident_id", "service", "severity", "summary", "status")},
            "event": {key: event.get(key) for key in ("event_id", "check_id", "service", "severity", "event_type", "message", "facts", "evidence_refs")},
        })
        body = {
            "model": self.model,
            "max_tokens": self.max_tokens,
            "temperature": 0,
            "stream": True,
            "messages": [
                {"role": "system", "content": "你是只读自动化运维监控诊断器。禁止执行任何动作。请用简洁中文回答管理端的问题，只给出结论、证据和建议检查项。" if context.get("debug") else "你是只读自动化运维监控诊断器。禁止执行任何动作，只根据证据输出 JSON 对象，字段为 summary、impact、hypotheses、recommended_checks。"},
                {"role": "user", "content": _json_content(evidence)},
            ],
        }
        request = urllib.request.Request(
            f"{self.base_url}/v1/chat/completions",
            data=json.dumps(body, ensure_ascii=False).encode(), method="POST",
            headers={"content-type": "application/json", "authorization": f"Bearer {self.token}", "accept": "text/event-stream"},
        )
        pieces: list[str] = []
        try:
            with self.opener(request, timeout=self.timeout_seconds, context=ssl.create_default_context()) as response:
                status = int(getattr(response, "status", 200))
                if status < 200 or status >= 300:
                    raise RuntimeError(f"LLM provider returned HTTP {status}")
                content_type = str(getattr(response, "headers", {}).get("content-type", ""))
                if "text/event-stream" not in content_type.lower():
                    # Some compatible gateways ignore stream=true and return
                    # one ordinary JSON completion.
                    raw_body = response.read()
                    payload = json.loads(raw_body.decode(errors="replace") or "{}") if isinstance(raw_body, bytes) else json.loads(str(raw_body or "{}"))
                    text = (((payload.get("choices") or [{}])[0].get("message") or {}).get("content"))
                    if text:
                        pieces.append(str(text))
                        emit({"type": "delta", "text": str(text)})
                    model_name = payload.get("model") or self.model
                else:
                    for raw in response:
                        line = raw.decode(errors="replace").strip() if isinstance(raw, bytes) else str(raw).strip()
                        if not line.startswith("data:"):
                            continue
                        payload_text = line[5:].strip()
                        if payload_text == "[DONE]":
                            break
                        try:
                            payload = json.loads(payload_text)
                        except json.JSONDecodeError:
                            continue
                        delta = (((payload.get("choices") or [{}])[0].get("delta") or {}).get("content"))
                        if delta:
                            pieces.append(str(delta))
                            emit({"type": "delta", "text": str(delta)})
                    model_name = self.model
        except urllib.error.HTTPError as exc:
            raise RuntimeError(f"LLM provider returned HTTP {exc.code}") from exc
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            raise RuntimeError(f"LLM provider request failed: {type(exc).__name__}") from exc
        diagnosis = redact(_parse_json_object("".join(pieces)))
        diagnosis["action_taken"] = False
        diagnosis.setdefault("impact", [])
        diagnosis.setdefault("hypotheses", [])
        diagnosis.setdefault("recommended_checks", [])
        diagnosis["model_name"] = model_name
        diagnosis.setdefault("model_version", "openai-compatible-v1")
        diagnosis.setdefault("evidence_refs", event.get("evidence_refs") or [])
        emit({"type": "done", "diagnosis": diagnosis, "text": str(diagnosis.get("summary") or "Agent 未返回诊断内容")})

    async def stream(self, context: dict[str, Any]):
        """Yield ``delta`` and terminal ``done`` events for admin SSE."""
        loop = asyncio.get_running_loop()
        queue: asyncio.Queue[dict[str, Any]] = asyncio.Queue()

        def emit(value: dict[str, Any]) -> None:
            loop.call_soon_threadsafe(queue.put_nowait, value)

        def worker() -> None:
            try:
                self._stream_sync(context, emit)
            except Exception as exc:  # pragma: no cover - exercised by integration gateway
                emit({"type": "error", "message": str(exc)})

        threading.Thread(target=worker, name="ops-llm-stream", daemon=True).start()
        while True:
            event = await queue.get()
            yield event
            if event.get("type") in {"done", "error"}:
                break

    async def __call__(self, context: dict[str, Any]) -> dict[str, Any]:
        return await asyncio.to_thread(self._call_sync, context)


def _env_float(name: str, default: float, *, minimum: float, maximum: float) -> float:
    try:
        value = float(os.getenv(name, str(default)))
    except (TypeError, ValueError):
        value = default
    return max(minimum, min(maximum, value))


def _env_int(name: str, default: int, *, minimum: int, maximum: int) -> int:
    try:
        value = int(os.getenv(name, str(default)))
    except (TypeError, ValueError):
        value = default
    return max(minimum, min(maximum, value))


def create_env_diagnosis_provider() -> OpenAICompatibleDiagnosisProvider | None:
    if os.getenv("OPS_AGENT_ENABLE_AI", "").lower() not in {"1", "true", "yes", "on"}:
        return None
    return OpenAICompatibleDiagnosisProvider.from_env()

