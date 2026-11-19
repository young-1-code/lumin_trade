from __future__ import annotations

import asyncio
import hmac
import json
import os
from pathlib import Path
import tomllib
import threading
import uuid
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse
from typing import Any

from .agent import OpsMonitorAgent, create_default_agent
from .llm import create_env_diagnosis_provider
from .notifier import AdminBackendNotifier


def _envelope(data: Any, request_id: str) -> dict[str, Any]:
    return {"code": 0, "message": "ok", "data": data, "requestId": request_id}


def _error(message: str, code: int = 50001, status: int = 500, request_id: str | None = None) -> tuple[int, dict[str, Any]]:
    return status, {"code": code, "message": message, "requestId": request_id or str(uuid.uuid4())}


def _query_params(path: str) -> dict[str, str]:
    parsed = parse_qs(urlparse(path).query)
    return {key: values[-1] for key, values in parsed.items() if values}


def _limit(params: dict[str, str], default: int = 50, maximum: int = 200) -> int:
    try:
        return max(1, min(maximum, int(params.get("size", default))))
    except (TypeError, ValueError):
        return default


class AgentRequestHandler(BaseHTTPRequestHandler):
    server_version = "ops-monitor-agent/0.2"

    def log_message(self, *_args: Any) -> None:
        return

    @property
    def runtime(self) -> "AgentServer":
        return self.server.runtime  # type: ignore[attr-defined]

    def _send(self, status: int, body: Any, *, text: bool = False) -> None:
        raw = body.encode() if text else json.dumps(body, ensure_ascii=False, separators=(",", ":"), default=str).encode()
        self.send_response(status)
        self.send_header("content-type", "text/plain; version=0.0.4" if text else "application/json; charset=utf-8")
        self.send_header("cache-control", "no-store")
        self.send_header("content-length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _send_sse_headers(self) -> None:
        self.close_connection = True
        self.send_response(200)
        self.send_header("content-type", "text/event-stream; charset=utf-8")
        self.send_header("cache-control", "no-cache, no-store")
        self.send_header("connection", "keep-alive")
        self.send_header("x-accel-buffering", "no")
        self.end_headers()

    def _send_sse(self, event: dict[str, Any]) -> None:
        raw = f"data: {json.dumps(event, ensure_ascii=False, separators=(',', ':'), default=str)}\n\n".encode()
        self.wfile.write(raw)
        self.wfile.flush()

    def _request_id(self) -> str:
        return str(self.headers.get("x-request-id") or uuid.uuid4())

    def _authorize(self, path: str) -> None:
        if path.startswith("/internal/ops/") and not hmac.compare_digest(str(self.headers.get("x-ops-agent-token", "")), self.runtime.token):
            raise PermissionError("ops-monitor-agent 服务认证失败")

    def _body(self) -> dict[str, Any]:
        try:
            size = int(self.headers.get("content-length", "0"))
        except ValueError:
            size = 0
        if size > 1_048_576:
            raise ValueError("请求体过大")
        raw = self.rfile.read(size) if size else b"{}"
        try:
            body = json.loads(raw.decode() or "{}")
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ValueError("请求体不是有效 JSON") from exc
        if not isinstance(body, dict):
            raise ValueError("请求体必须是 JSON 对象")
        return body

    def do_GET(self) -> None:  # noqa: N802
        self._dispatch("GET")

    def do_POST(self) -> None:  # noqa: N802
        self._dispatch("POST")

    def _dispatch(self, method: str) -> None:
        request_id = self._request_id()
        path = urlparse(self.path).path
        try:
            if method == "GET" and path == "/healthz":
                self._send(200, _envelope({"status": "ok", "time": datetime.now(timezone.utc).isoformat()}, request_id)); return
            if method == "GET" and path == "/readyz":
                health = self.runtime.agent.health()
                sources_ready = not health.get("sources") or all(item.get("available") is True and item.get("stale") is not True for item in health["sources"].values())
                ready = health.get("state") not in {"STARTING", "ERROR"} and health["repository"].get("ok") and sources_ready
                self._send(200 if ready else 503, _envelope({"ready": ready, "health": health}, request_id)); return
            if method == "GET" and path == "/metrics":
                self._send(200, self.runtime.metrics(), text=True); return
            self._authorize(path)
            params = _query_params(self.path)
            repo = self.runtime.agent.repository
            if method == "POST" and path == "/internal/ops/debug/chat/stream":
                body = self._body()
                message = body.get("message", body.get("text", ""))
                context = body.get("context")
                self._send_sse_headers()
                try:
                    async def stream_events() -> None:
                        async for event in self.runtime.agent.debug_chat_stream(message, context):
                            self._send_sse(event)
                    asyncio.run(stream_events())
                except BrokenPipeError:
                    return
                except Exception:
                    try:
                        # Do not expose adapter, SQL or provider exception
                        # details over the service boundary. They may contain
                        # credentials or internal topology.
                        self._send_sse({"type": "error", "text": "Agent 调试流暂时不可用", "readOnly": True, "actionTaken": False})
                    except BrokenPipeError:
                        return
                # This endpoint has no content-length; close after the end
                # event so fetch/readers can observe stream completion.
                self.close_connection = True
                return
            if method == "POST" and path == "/internal/ops/debug/chat":
                body = self._body()
                result = asyncio.run(self.runtime.agent.debug_chat(body.get("message", body.get("text", "")), body.get("context")))
                self._send(200, _envelope(result, request_id)); return
            if method == "GET" and path == "/internal/ops/incidents":
                rows = repo.list_incidents(status=params.get("status"), service=params.get("service"), severity=params.get("severity"), limit=_limit(params))
                self._send(200, _envelope({"items": rows, "total": len(repo.incidents)}, request_id)); return
            if method == "GET" and path == "/internal/ops/check-runs":
                rows = repo.list_check_runs(limit=_limit(params))
                self._send(200, _envelope({"items": rows, "total": len(repo.check_runs)}, request_id)); return
            if method == "GET" and path.startswith("/internal/ops/incidents/"):
                segments = path.split("/")
                incident_id = segments[4] if len(segments) > 4 else ""
                incident = repo.get_incident(incident_id)
                if not incident:
                    raise LookupError("Incident 不存在")
                if len(segments) == 6 and segments[5] == "timeline":
                    self._send(200, _envelope({"incidentId": incident_id, "items": self.runtime.agent.incidents.timeline(incident_id)}, request_id)); return
                if len(segments) == 6 and segments[5] == "diagnoses":
                    rows = repo.list_diagnoses(incident_id)
                    self._send(200, _envelope({"items": rows, "total": len(rows)}, request_id)); return
                if len(segments) == 5:
                    events = [repo.get_event(event_id) for event_id in incident.get("event_ids", [])]
                    self._send(200, _envelope({**incident, "events": [x for x in events if x], "diagnoses": repo.list_diagnoses(incident_id), "timeline": self.runtime.agent.incidents.timeline(incident_id)}, request_id)); return
            if method == "GET" and path == "/internal/ops/query/status":
                query = self.runtime.agent.query
                self._send(200, _envelope(query.source_status() if query and hasattr(query, "source_status") else {}, request_id)); return
            if method == "GET" and path == "/internal/ops/query/mysql":
                query = self.runtime.agent.query
                if not query: raise RuntimeError("query client is not configured")
                data = asyncio.run(query.query_mysql(params.get("template", ""), params)); self._send(200, _envelope(data, request_id)); return
            if method == "GET" and path == "/internal/ops/query/logs":
                query = self.runtime.agent.query
                if not query: raise RuntimeError("query client is not configured")
                data = asyncio.run(query.search_logs(params)); self._send(200, _envelope(data, request_id)); return
            if method == "GET" and path == "/internal/ops/query/redis":
                query = self.runtime.agent.query
                if not query: raise RuntimeError("query client is not configured")
                args = json.loads(params.get("args", "[]")); data = asyncio.run(query.read_redis(params.get("command", ""), params.get("key", ""), args)); self._send(200, _envelope(data, request_id)); return
            if method == "POST" and path.startswith("/internal/ops/incidents/"):
                segments = path.split("/")
                incident_id = segments[4] if len(segments) > 4 else ""
                action = segments[5] if len(segments) > 5 else ""
                if action not in {"ack", "resolve"}:
                    raise LookupError("接口不存在")
                idem = str(self.headers.get("idempotency-key", "")).strip()
                if not idem:
                    raise ValueError("写请求必须携带 Idempotency-Key")
                key = f"{action}:{incident_id}:{idem}"
                replay = repo.idempotency.get(key)
                if replay:
                    self._send(replay["status"], replay["body"]); return
                body = self._body()
                if action == "ack":
                    value = self.runtime.agent.incidents.acknowledge(incident_id, body.get("actor", "admin-backend"))
                else:
                    value = self.runtime.agent.incidents.resolve(incident_id, body.get("note", ""), body.get("actor", "admin-backend"))
                response = _envelope(value, request_id); repo.idempotency[key] = {"status": 200, "body": response}; self._send(200, response); return
            raise LookupError("接口不存在")
        except PermissionError as exc:
            status, body = _error(str(exc), 40102, 401, request_id)
        except LookupError as exc:
            status, body = _error(str(exc), 42204 if "Incident" in str(exc) else 40401, 404, request_id)
        except ValueError as exc:
            status, body = _error(str(exc), 42201, 422, request_id)
        except Exception:
            # Keep adapter/driver details inside the agent process; SQL errors
            # can include credentials, topology or query text.
            status, body = _error("内部服务错误", 50001, 500, request_id)
        self._send(status, body)


class AgentServer:
    def __init__(self, agent: OpsMonitorAgent, *, token: str, host: str, port: int):
        self.agent, self.token, self.host, self.port = agent, token, host, port
        self.httpd = ThreadingHTTPServer((host, port), AgentRequestHandler)
        self.httpd.runtime = self  # type: ignore[attr-defined]
        self.host, self.port = self.httpd.server_address
        self._thread: threading.Thread | None = None

    def start(self, background: bool = False) -> None:
        if background:
            self._thread = threading.Thread(target=self.httpd.serve_forever, name="ops-monitor-http", daemon=True); self._thread.start()
        else:
            self.httpd.serve_forever()

    def stop(self) -> None:
        self.httpd.shutdown(); self.httpd.server_close()

    def metrics(self) -> str:
        health = self.agent.health(); state = str(health.get("state", "unknown")); label = state.replace('"', "")
        lines = ["# HELP lumin_ops_agent_ready Agent readiness.", "# TYPE lumin_ops_agent_ready gauge", f'lumin_ops_agent_ready{{state="{label}"}} {1 if state == "READY" else 0}',
                 "# HELP lumin_ops_agent_checks_total Completed checks.", "# TYPE lumin_ops_agent_checks_total counter", f"lumin_ops_agent_checks_total {health.get('runCount', 0)}",
                 "# HELP lumin_ops_agent_pending_outbox Pending notification outbox records.", "# TYPE lumin_ops_agent_pending_outbox gauge", f"lumin_ops_agent_pending_outbox {health.get('repository', {}).get('pendingOutbox', 0)}"]
        return "\n".join(lines) + "\n"


def create_agent_server(*, agent: OpsMonitorAgent, token: str | None = None,
                        host: str | None = None, port: int | None = None) -> AgentServer:
    configured_token = str(token or "").strip()
    if not configured_token or configured_token == "ops-agent-local-dev":
        raise ValueError("OPS_AGENT_SERVICE_TOKEN must be configured")
    return AgentServer(agent, token=configured_token,
                       host=host or "127.0.0.1", port=int(port if port is not None else 19992))


def main() -> None:
    repository_root = Path(__file__).resolve().parents[4]
    configured_path = os.getenv("LUMIN_CONFIG_FILE")
    config_path = Path(configured_path) if configured_path else repository_root / "config/ops_monitor_agent.toml"
    if not config_path.is_absolute():
        config_path = repository_root / config_path
    try:
        with config_path.open("rb") as handle:
            config = tomllib.load(handle)
    except (OSError, tomllib.TOMLDecodeError) as exc:
        raise SystemExit(f"invalid ops-monitor-agent config {config_path}: {exc}") from exc
    os.environ["OPS_AGENT_ENABLE_AI"] = str(bool(config.get("enable_ai", False))).lower()
    os.environ["ANTHROPIC_BASE_URL"] = str(config.get("llm_base_url", os.getenv("ANTHROPIC_BASE_URL", "")))
    os.environ["ANTHROPIC_MODEL"] = str(config.get("llm_model", os.getenv("ANTHROPIC_MODEL", "")))
    os.environ["ANTHROPIC_AUTH_TOKEN"] = str(config.get("llm_auth_token", os.getenv("ANTHROPIC_AUTH_TOKEN", "")))
    os.environ["OPS_AGENT_LLM_TIMEOUT_SECONDS"] = str(config.get("llm_timeout_seconds", 8))
    os.environ["OPS_AGENT_LLM_MAX_TOKENS"] = str(config.get("llm_max_tokens", 300))
    token = str(os.getenv("OPS_AGENT_SERVICE_TOKEN") or config.get("ops_agent_service_token", "")).strip()
    if not token or token == "ops-agent-local-dev":
        raise SystemExit("OPS_AGENT_SERVICE_TOKEN must be configured before starting ops-monitor-agent")
    notifier = AdminBackendNotifier(base_url=str(config.get("admin_backend_url", "http://127.0.0.1:19991")), token=token)
    diagnosis_provider = create_env_diagnosis_provider()
    agent = create_default_agent(notifier=notifier, diagnosis_provider=diagnosis_provider)
    runtime = create_agent_server(agent=agent, token=token, host=str(config.get("host", "127.0.0.1")),
                                  port=int(config.get("port", 19992)))
    runtime.agent.start()
    print(f"ops-monitor-agent listening on http://{runtime.host}:{runtime.port}", flush=True)
    try:
        runtime.start()
    except KeyboardInterrupt:
        runtime.agent.stop(); runtime.stop()


if __name__ == "__main__":
    main()

