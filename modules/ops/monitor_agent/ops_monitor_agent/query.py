"""Read-only data source adapters used by the monitoring agent.

The agent deliberately accepts small injected adapters instead of opening
arbitrary database or shell connections.  Every query is checked before it is
sent to a source and every result is bounded and redacted before it can become
evidence in an incident.
"""
from __future__ import annotations

import asyncio
import inspect
import re
from threading import RLock
from datetime import datetime, timezone
from typing import Any, Awaitable, Callable

DEFAULT_MAX_ROWS = 1000
DEFAULT_TIMEOUT_SECONDS = 2.0

WRITE_COMMANDS = frozenset({
    "SET", "SETEX", "PSETEX", "DEL", "UNLINK", "EXPIRE", "PEXPIRE",
    "PUBLISH", "XADD", "FLUSHDB", "FLUSHALL", "EVAL", "EVALSHA", "MSET",
    "HSET", "LPUSH", "RPUSH", "SADD", "ZADD",
})
READ_COMMANDS = frozenset({
    "GET", "MGET", "HGET", "HMGET", "HGETALL", "LLEN", "SCARD", "ZCARD",
    "XLEN", "XRANGE", "XREVRANGE", "XINFO", "TTL", "PTTL", "SCAN",
})
SENSITIVE_KEY = re.compile(r"(password|passwd|secret|token|authorization|private[_-]?key|api[_-]?key|credential|cookie)", re.I)
SENSITIVE_TEXT = re.compile(r"(bearer\s+)[a-z0-9._-]+|((?:password|token|secret|api[_-]?key)\s*[=:]\s*)[^\s,;]+", re.I)

DEFAULT_MYSQL_TEMPLATES = {
    "order_freshness": {"version": "mysql-order-freshness-v1", "view": "monitor_order_freshness"},
    "fill_reconciliation": {"version": "mysql-fill-reconciliation-v1", "view": "monitor_fill_reconciliation"},
    "account_snapshot": {"version": "mysql-account-snapshot-v1", "view": "monitor_account_snapshot"},
    "config_dispatch": {"version": "mysql-config-dispatch-v1", "view": "monitor_config_dispatch"},
    "audit_lag": {"version": "mysql-audit-lag-v1", "view": "monitor_audit_lag"},
    "strategy_snapshot": {"version": "mysql-strategy-snapshot-v1", "view": "monitor_strategy_snapshot"},
    "model_health": {"version": "mysql-model-health-v1", "view": "monitor_model_health"},
}


def _utc_window(query: dict[str, Any] | None, max_rows: int) -> dict[str, Any]:
    query = query or {}
    raw_from = query.get("from", query.get("from_at"))
    raw_to = query.get("to", query.get("to_at"))
    if not raw_from or not raw_to:
        raise TypeError("query requires a valid UTC time window")

    def parse(value: Any) -> datetime:
        text = str(value)
        if text.endswith("Z"):
            text = text[:-1] + "+00:00"
        try:
            parsed = datetime.fromisoformat(text)
        except ValueError as exc:
            raise TypeError("query requires a valid UTC time window") from exc
        if parsed.tzinfo is None or parsed.utcoffset() is None:
            raise TypeError("query time must include UTC timezone")
        if parsed.utcoffset().total_seconds() != 0:
            raise TypeError("query time must be UTC")
        return parsed.astimezone(timezone.utc)

    start, end = parse(raw_from), parse(raw_to)
    if end <= start:
        raise TypeError("query requires a valid UTC time window")
    requested = query.get("limit", max_rows)
    try:
        requested_int = int(requested)
    except (TypeError, ValueError):
        requested_int = max_rows
    return {
        "from": start.isoformat(timespec="milliseconds").replace("+00:00", "Z"),
        "to": end.isoformat(timespec="milliseconds").replace("+00:00", "Z"),
        "limit": max(1, min(max_rows, requested_int)),
    }


def _safe_view(view: str) -> str:
    if not re.fullmatch(r"monitor_[a-z0-9_]+", str(view)):
        raise TypeError("mysql view is not allowlisted")
    return str(view)


def build_mysql_query(template: Any, query: dict[str, Any] | None, max_rows: int) -> dict[str, Any]:
    window = _utc_window(query, max_rows)
    if callable(template):
        built = template(window)
        if inspect.isawaitable(built):
            raise TypeError("mysql template must be synchronous")
        return built
    config = {"sql": template, "version": "custom-v1"} if isinstance(template, str) else dict(template or {})
    if not config.get("sql") and config.get("view"):
        view = _safe_view(config["view"])
        return {
            "sql": f"SELECT * FROM {view} WHERE observed_at >= ? AND observed_at < ? LIMIT ?",
            "args": [window["from"], window["to"], window["limit"]],
            "version": config.get("version", "view-v1"),
        }
    if not config.get("sql"):
        raise TypeError("mysql template must provide sql")
    sql = str(config["sql"]).strip()
    normalized = sql.lower()
    if (not re.match(r"^(select|with)\b", normalized)
            or re.search(r";|--|/\*|\b(insert|update|delete|replace|alter|drop|truncate|grant|revoke|call)\b", normalized)):
        raise TypeError("only single-statement read-only SQL is allowed")
    if config.get("view"):
        _safe_view(config["view"])
    return {"sql": sql, "args": [window["from"], window["to"], window["limit"]], "version": config.get("version", "custom-v1")}


def _normalize_rows(value: Any, max_rows: int) -> tuple[list[Any], bool]:
    rows: Any
    if isinstance(value, tuple) and len(value) == 2 and isinstance(value[0], (list, tuple)):
        rows = value[0]
    elif isinstance(value, list):
        rows = value
    elif isinstance(value, dict) and isinstance(value.get("rows"), list):
        rows = value["rows"]
    elif isinstance(value, dict) and isinstance(value.get("items"), list):
        rows = value["items"]
    else:
        rows = []
    rows = list(rows)
    return rows[:max_rows], len(rows) > max_rows


def redact(value: Any) -> Any:
    if isinstance(value, str):
        def replacement(match: re.Match[str]) -> str:
            return f"{match.group(1) or match.group(2) or ''}[REDACTED]"
        return SENSITIVE_TEXT.sub(replacement, value)
    if isinstance(value, list):
        return [redact(item) for item in value]
    if isinstance(value, tuple):
        return [redact(item) for item in value]
    if isinstance(value, dict):
        return {key: "[REDACTED]" if SENSITIVE_KEY.search(str(key)) else redact(item) for key, item in value.items()}
    return value


def safe_error(value: Any, limit: int = 240) -> str:
    """Return bounded diagnostic text without credentials or long SQL payloads."""
    text = str(value or "").replace("\x00", " ").strip()
    return str(redact(text))[:limit] or "query_failed"


async def _call_with_timeout(operation: Callable[[], Any | Awaitable[Any]], timeout: float) -> Any:
    async def invoke() -> Any:
        # Adapters are allowed to expose synchronous clients (most MySQL and
        # Redis drivers do). Run those calls off the event loop so a slow
        # socket cannot block the scheduler or an SSE debug response.
        result = await asyncio.to_thread(operation)
        return await result if inspect.isawaitable(result) else result
    return await asyncio.wait_for(invoke(), timeout=max(0.001, timeout))


class ReadOnlyQueryClient:
    """Bounded MySQL, Redis and log backup queries.

    Adapters may expose sync or async ``execute``/``query``, ``read``/
    ``send_command`` and ``search``/``request`` methods.  The client never
    accepts a caller supplied write endpoint or unregistered query template.
    """

    def __init__(self, *, mysql: Any = None, redis: Any = None, logs: Any = None,
                 mysql_templates: dict[str, Any] | None = None,
                 max_rows: int = DEFAULT_MAX_ROWS, timeout_seconds: float = DEFAULT_TIMEOUT_SECONDS):
        self.mysql_source, self.redis_source, self.logs_source = mysql, redis, logs
        self.mysql_templates = dict(mysql_templates or DEFAULT_MYSQL_TEMPLATES)
        self.max_rows = max(1, int(max_rows))
        self.timeout_seconds = max(0.001, float(timeout_seconds))
        self._status_lock = RLock()
        self._status: dict[str, dict[str, Any]] = {
            name: {"source": name, "available": bool(source), "stale": not bool(source), "observedAt": None,
                   "latencyMs": None, "error": None if source else "not_configured"}
            for name, source in (("mysql", mysql), ("redis", redis), ("logs", logs))
        }

    def _set_status(self, name: str, available: bool, started: float, **details: Any) -> None:
        import time
        with self._status_lock:
            self._status[name] = {"source": name, "available": available, "stale": not available,
                                  "observedAt": datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z"),
                                  "latencyMs": int((time.monotonic() - started) * 1000), **details}

    async def query_mysql(self, template_id: str, query: dict[str, Any] | None = None) -> dict[str, Any]:
        import time
        if not self.mysql_source:
            raise RuntimeError("mysql read source is not configured")
        if template_id not in self.mysql_templates:
            raise RuntimeError(f"mysql template {template_id} is not allowlisted")
        built = build_mysql_query(self.mysql_templates[template_id], query, self.max_rows)
        started = time.monotonic()
        try:
            if hasattr(self.mysql_source, "execute"):
                operation = lambda: self.mysql_source.execute(built["sql"], built.get("args", []))
            elif hasattr(self.mysql_source, "query"):
                operation = lambda: self.mysql_source.query(built["sql"], built.get("args", []))
            elif isinstance(self.mysql_source, dict) and callable(self.mysql_source.get("execute")):
                operation = lambda: self.mysql_source["execute"](built["sql"], built.get("args", []))
            elif isinstance(self.mysql_source, dict) and callable(self.mysql_source.get("query")):
                operation = lambda: self.mysql_source["query"](built["sql"], built.get("args", []))
            else:
                raise TypeError("mysql source must expose execute or query")
            rows, truncated = _normalize_rows(await _call_with_timeout(operation, self.timeout_seconds), self.max_rows)
            self._set_status("mysql", True, started, rows=len(rows))
            return {"template": template_id, "version": built.get("version", "v1"), "rows": [redact(row) for row in rows],
                    "truncated": truncated, "durationMs": int((time.monotonic() - started) * 1000)}
        except Exception as exc:
            self._set_status("mysql", False, started, error=safe_error(exc))
            raise

    async def read_redis(self, command: str, key: str, args: list[Any] | None = None) -> Any:
        import time
        verb = str(command or "").upper()
        if verb not in READ_COMMANDS or verb in WRITE_COMMANDS:
            raise RuntimeError(f"redis command {verb or '<empty>'} is not read-only allowlisted")
        if not isinstance(key, str) or not key:
            raise TypeError("redis key is required")
        args = list(args or [])
        if len(args) > 16 or any(len(str(item)) > 512 for item in args):
            raise RuntimeError("redis arguments are too large")
        if isinstance(self.redis_source, dict):
            prefixes = list(self.redis_source.get("keyPrefixes") or self.redis_source.get("key_prefixes") or [])
        else:
            prefixes = list(getattr(self.redis_source, "key_prefixes", None)
                            or getattr(self.redis_source, "keyPrefixes", None) or [])
        if not prefixes:
            prefixes = ["lumin:", "monitor:", "ops:"]
        if verb == "SCAN":
            if not re.fullmatch(r"\d+", key):
                raise RuntimeError("redis SCAN cursor must be numeric")
            upper = [str(item).upper() for item in args]
            try:
                pattern = str(args[upper.index("MATCH") + 1])
                count = int(args[upper.index("COUNT") + 1])
            except (ValueError, IndexError):
                raise RuntimeError("redis SCAN must be bounded by an allowlisted prefix and COUNT")
            if not pattern or not any(pattern.startswith(f"{prefix}*") for prefix in prefixes) or not (1 <= count <= 1000):
                raise RuntimeError("redis SCAN must be bounded by an allowlisted prefix and COUNT")
        elif not any(key.startswith(prefix) for prefix in prefixes):
            raise RuntimeError("redis key prefix is not allowlisted")
        if not self.redis_source:
            raise RuntimeError("redis read source is not configured")
        started = time.monotonic()
        try:
            if hasattr(self.redis_source, "read"):
                operation = lambda: self.redis_source.read(verb, key, args)
            elif hasattr(self.redis_source, "send_command"):
                operation = lambda: self.redis_source.send_command([verb, key, *args])
            elif hasattr(self.redis_source, verb.lower()):
                operation = lambda: getattr(self.redis_source, verb.lower())(key, *args)
            elif isinstance(self.redis_source, dict) and callable(self.redis_source.get("read")):
                operation = lambda: self.redis_source["read"](verb, key, args)
            else:
                raise TypeError("redis source must expose read, send_command or a read method")
            value = await _call_with_timeout(operation, self.timeout_seconds)
            self._set_status("redis", True, started)
            return redact(value)
        except Exception as exc:
            self._set_status("redis", False, started, error=safe_error(exc))
            raise

    async def search_logs(self, query: dict[str, Any] | None = None) -> dict[str, Any]:
        import time
        if not self.logs_source:
            raise RuntimeError("log backup source is not configured")
        query = dict(query or {})
        window = _utc_window(query, min(500, self.max_rows))
        if (not isinstance(query.get("service"), str)
                or not re.fullmatch(r"[A-Za-z0-9_.:-]{1,128}", query["service"])):
            raise TypeError("log query requires service")
        request = {**query, **window, "limit": window["limit"]}
        started = time.monotonic()
        try:
            if hasattr(self.logs_source, "search"):
                operation = lambda: self.logs_source.search(request)
            elif hasattr(self.logs_source, "request"):
                operation = lambda: self.logs_source.request(request)
            elif isinstance(self.logs_source, dict) and callable(self.logs_source.get("search")):
                operation = lambda: self.logs_source["search"](request)
            else:
                raise TypeError("log source must expose search or request")
            rows, truncated = _normalize_rows(await _call_with_timeout(operation, self.timeout_seconds), window["limit"])
            self._set_status("logs", True, started, rows=len(rows))
            return {"rows": [redact(row) for row in rows], "truncated": truncated,
                    "durationMs": int((time.monotonic() - started) * 1000)}
        except Exception as exc:
            self._set_status("logs", False, started, error=safe_error(exc))
            raise

    def source_status(self) -> dict[str, dict[str, Any]]:
        with self._status_lock:
            return {key: dict(value) for key, value in self._status.items()}

    # JS-compatible aliases used by integration code.
    queryMySQL = query_mysql
    readRedis = read_redis
    searchLogs = search_logs
    sourceStatus = source_status

