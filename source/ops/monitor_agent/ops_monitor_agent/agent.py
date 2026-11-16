from __future__ import annotations

import asyncio
import inspect
import re
import threading
from datetime import datetime
from typing import Any, Awaitable, Callable

from .checks import create_default_check_runners
from .contracts import create_check_run, create_event, iso_now
from .incident import IncidentManager
from .repository import InMemoryOpsRepository
from .scheduler import TradingDayScheduler
from .query import redact, safe_error


async def _maybe(value: Any) -> Any:
    return await value if inspect.isawaitable(value) else value


class OpsMonitorAgent:
    """交易日只读监控运行时。

    The runtime has no control-plane tools.  ``acknowledge`` and ``resolve``
    only update monitoring state through :class:`IncidentManager`.
    """

    def __init__(self, *, repository: Any = None, checks: list[dict[str, Any]] | None = None,
                 query: Any = None, notifier: Any = None, diagnosis_provider: Callable[..., Any] | None = None,
                 calendar: Any = None, scheduler_options: dict[str, Any] | None = None,
                 check_timeout_seconds: float = 2.0):
        self.repository = repository or InMemoryOpsRepository()
        self.query = query
        self.notifier = notifier
        self.diagnosis_provider = diagnosis_provider
        self.check_timeout_seconds = check_timeout_seconds
        self.checks: dict[str, dict[str, Any]] = {}
        for check in checks or []:
            self.register_check(check)
        self.incidents = IncidentManager(self.repository)
        self.status = "STARTING"
        self.last_error: str | None = None
        self.last_check_at: str | None = None
        self.run_count = 0
        self._stop = threading.Event()
        options = dict(scheduler_options or {})
        options.pop("on_due", None)
        options.setdefault("calendar", calendar)
        self.scheduler = TradingDayScheduler(**{key: value for key, value in options.items() if value is not None})
        self._thread: threading.Thread | None = None

    def register_check(self, check: dict[str, Any]) -> dict[str, Any]:
        check_id = check.get("id") or check.get("check_id") or check.get("checkId")
        runner = check.get("run")
        if not check_id or not callable(runner):
            raise TypeError("check requires id and run")
        item = dict(check)
        item["id"] = check_id
        self.checks[check_id] = item
        return item

    def _context(self, check: dict[str, Any], extra: dict[str, Any]) -> dict[str, Any]:
        return {"agent": self, "check": check, "query": self.query, "read": self.query, **extra}

    def _enqueue(self, kind: str, payload: Any, dedupe_key: str) -> None:
        self.repository.enqueue(kind, payload, dedupe_key)

    async def run_check(self, check_id: str, extra: dict[str, Any] | None = None) -> dict[str, Any]:
        check = self.checks.get(check_id)
        if not check:
            raise KeyError(f"检查未登记: {check_id}")
        extra = extra or {}
        started = iso_now()
        error: Exception | None = None
        try:
            timeout = float(check.get("timeout_seconds", check.get("timeout_ms", self.check_timeout_seconds * 1000)) or self.check_timeout_seconds * 1000)
            if timeout > 10:
                timeout /= 1000
            result = await asyncio.wait_for(_maybe(check["run"](self._context(check, extra))), max(0.001, timeout))
        except Exception as exc:
            error = exc
            result = {"state": "FAILED", "findings": [{"severity": check.get("severity", "P2"),
                "service": check.get("service", "ops-monitor-agent"), "message": f"检查失败: {safe_error(exc)}",
                "facts": {"monitoring_degraded": True}}], "data_sources": {check.get("source", "query"): "unavailable"}}
        result = result or {}
        findings = result.get("findings") if isinstance(result, dict) else result if isinstance(result, list) else []
        if not isinstance(findings, list):
            findings = [findings]
        finished = iso_now()
        supplied_run = result.get("check_run") or result.get("checkRun") if isinstance(result, dict) else None
        if supplied_run:
            run_input = {**supplied_run, "check_id": supplied_run.get("check_id", check_id),
                         "started_at": supplied_run.get("started_at", started), "finished_at": supplied_run.get("finished_at", finished),
                         "error": supplied_run.get("error") or (safe_error(error) if error else None)}
        else:
            state = "FAILED" if error else (result.get("state") or ("FAILED" if findings else "PASSED"))
            run_input = {"check_id": check_id, "state": state, "result": result.get("result") or ("violations" if findings else "ok"),
                         "started_at": started, "finished_at": finished,
                         "duration_ms": max(0, _parse_millis(finished) - _parse_millis(started)),
                         "error": safe_error(error) if error else None,
                         "data_sources": result.get("data_sources") or result.get("dataSources") or {}}
        run = create_check_run(run_input)
        self.repository.save_check_run(run)
        self._enqueue("check_run", run, f"check_run:{run['check_run_id']}")
        for finding in findings:
            if not isinstance(finding, dict):
                continue
            event = finding if finding.get("event_id") else create_event({
                **finding, "check_id": check_id, "source": finding.get("source") or check.get("source", "ops-monitor-agent"),
                "service": finding.get("service") or check.get("service"), "severity": finding.get("severity") or check.get("severity"),
                "occurred_at": finding.get("occurred_at") or finished,
                "rule_version": finding.get("rule_version") or finding.get("ruleVersion") or check.get("rule_version", "checks-v1"),
            })
            outcome = self.incidents.ingest(event)
            if outcome.get("duplicate"):
                continue
            self._enqueue("event", outcome["event"], f"event:{outcome['event']['event_id']}")
            if outcome.get("incident"):
                incident = outcome["incident"]
                self._enqueue("incident", incident, f"incident:{incident['incident_id']}:v{incident['version']}")
                await self.try_diagnose(incident, outcome["event"])
        self.last_check_at = finished
        self.run_count += 1
        self.status = "READY"
        self.last_error = safe_error(error) if error else None
        return run

    async def try_diagnose(self, incident: dict[str, Any], event: dict[str, Any]) -> dict[str, Any] | None:
        if not self.diagnosis_provider:
            return None
        try:
            output = await _maybe(self.diagnosis_provider({"incident": incident, "event": event, "repository": self.repository, "query": self.query}))
            if not output:
                return None
            evidence = output.get("evidence_refs") or output.get("evidenceRefs") or event.get("evidence_refs", [])
            diagnosis = self.incidents.attach_diagnosis({**output, "incident_id": incident["incident_id"], "evidence_refs": evidence})
            self._enqueue("diagnosis", diagnosis, f"diagnosis:{diagnosis['diagnosis_id']}:v{diagnosis['version']}")
            return diagnosis
        except Exception as exc:
            self.last_error = f"diagnosis: {safe_error(exc)}"
            return None

    async def debug_chat(self, message: str, context: dict[str, Any] | None = None) -> dict[str, Any]:
        """Answer a read-only debugging question from the admin console.

        This path never creates an Incident and never exposes a control
        operation.  When an LLM provider is configured it receives the
        question plus a bounded health snapshot; otherwise the agent returns
        a deterministic capability/health response for local development.
        """
        prompt = str(message or "").strip()
        if not prompt:
            raise ValueError("消息不能为空")
        if len(prompt) > 4000:
            raise ValueError("消息长度不能超过 4000 个字符")
        context = self._debug_provider_context(prompt, context)
        if self._is_fast_health_prompt(prompt):
            return self._health_debug_result(prompt, context.get("health"))
        if self.diagnosis_provider:
            try:
                output = await _maybe(self.diagnosis_provider({
                    "debug": True,
                    "chat_message": prompt,
                    "incident": {"service": context.get("service", "ops-monitor-agent"), "severity": "P3", "summary": "管理端调试会话"},
                    "event": {"event_type": "debug_chat", "message": prompt, "facts": {"health": context.get("health")}},
                    "repository": self.repository,
                    "query": self.query,
                }))
            except Exception as exc:
                self.last_error = f"debug_chat: {safe_error(exc)}"
                return {"text": "Agent 已收到消息，但当前诊断模型不可用；规则监控仍会继续，未执行任何动作。", "state": "degraded", "mode": "llm", "readOnly": True, "actionTaken": False}
            output = output if isinstance(output, dict) else {"summary": str(output)}
            # Keep the complete diagnosis useful for the console while making
            # the no-action contract explicit even if a provider ignores it.
            diagnosis = redact({**output, "action_taken": False, "actionTaken": False})
            return {
                "text": str(diagnosis.get("summary") or diagnosis.get("text") or "Agent 未返回诊断内容"),
                "state": "acknowledged",
                "mode": "llm",
                "readOnly": True,
                "actionTaken": False,
                "modelName": diagnosis.get("model_name") or diagnosis.get("modelName"),
                "modelVersion": diagnosis.get("model_version") or diagnosis.get("modelVersion"),
                "diagnosis": diagnosis,
            }
        health = self.health()
        source_count = len(health.get("sources") or {})
        return {
            "text": f"已收到调试消息：{prompt}\nAgent 状态：{health.get('state')}，已运行检查 {health.get('runCount', 0)} 次，已登记 {len(self.checks)} 条规则。当前仅允许只读查询（MySQL、Redis、日志和指标），不会执行交易或基础设施动作。",
            "state": "acknowledged",
            "mode": "rules-only",
            "readOnly": True,
            "actionTaken": False,
            "health": {"state": health.get("state"), "runCount": health.get("runCount", 0), "sources": source_count},
        }

    def _debug_provider_context(self, prompt: str, context: dict[str, Any] | None = None) -> dict[str, Any]:
        health = self.health()
        health_snapshot = {
            "state": health.get("state"),
            "runCount": health.get("runCount", 0),
            "lastCheckAt": health.get("lastCheckAt"),
            "sources": {
                name: {key: source.get(key) for key in ("available", "stale", "latencyMs")}
                for name, source in (health.get("sources") or {}).items()
                if isinstance(source, dict)
            },
        }
        return {**dict(context or {}), "health": health_snapshot, "message": prompt}

    @staticmethod
    def _debug_intent(prompt: str) -> str | None:
        """Classify only explicit, bounded health commands for the fast path.

        The fast path is deliberately narrow: a health/status response must be
        the complete intent of the message.  Broad keyword matching made a
        request such as ``查询网关状态`` look like an Agent health query and
        could silently skip the configured diagnostic provider.  Unknown,
        service-specific, time-windowed, or analytical requests continue to
        the normal read-only provider path.
        """
        text = re.sub(r"\s+", "", str(prompt or "").lower()).strip("。！？!?.,，；;：:")
        if not text:
            return None

        # Anything that asks for explanation, an incident, a time window, or a
        # concrete service is analysis rather than a point-in-time health read.
        if re.search(r"原因|为什么|解释|诊断|分析|建议|检查项|异常|问题|日志|incident|网关|mysql|redis|交易|订单|最近|过去|分钟|小时|today|recent|last|why|explain|diagnos|incident|gateway", text):
            return None

        # Bare canonical commands are useful for keyboard shortcuts and API
        # clients.  Keep this allowlist intentionally small and auditable.
        if text in {"健康", "健康检查", "健康状态", "agent健康", "agent健康状态", "agent状态",
                    "代理健康", "代理健康状态", "代理状态", "health", "healthcheck", "status", "agentstatus"}:
            return "health"

        verb = r"(?:请)?(?:报告|汇报|查看|查询|获取|显示|检查|确认|report|show|check|get)"
        qualifier = r"(?:当前|现在|目前)?"
        agent = r"(?:agent|opsagent|ops-agent|代理)"
        source = r"(?:数据源|数据来源|sources?|datasources?)"
        health = r"(?:健康|健康度|健康状态|状态|ready|health|status|healthcheck)"
        join = r"(?:和|、|及|以及|与|and)"

        # Examples: 检查当前 Agent 是否健康; 查询 Agent 状态和数据源状态.
        if re.fullmatch(rf"{verb}{qualifier}{agent}(?:是否)?{health}", text):
            return "health"
        if re.fullmatch(rf"{verb}{qualifier}{source}{health}", text):
            return "health"
        if re.fullmatch(rf"{verb}{qualifier}{agent}{health}{join}{source}{health}", text):
            return "health"
        if re.fullmatch(rf"{verb}{qualifier}{source}{health}{join}{agent}{health}", text):
            return "health"
        return None

    @staticmethod
    def _is_fast_health_prompt(prompt: str) -> bool:
        """Backward-compatible predicate used by integrations and tests."""
        return OpsMonitorAgent._debug_intent(prompt) == "health"

    def _health_debug_result(self, prompt: str, snapshot: dict[str, Any] | None = None) -> dict[str, Any]:
        health = snapshot or self._debug_provider_context(prompt).get("health") or {}
        sources = health.get("sources") or {}
        source_text = "、".join(
            f"{name}:{'可用' if item.get('available') else '不可用'}"
            for name, item in sources.items() if isinstance(item, dict)
        ) or "未配置数据源"
        last_check = health.get("lastCheckAt") or "暂无"
        text = f"Agent 状态：{health.get('state', 'UNKNOWN')}；已运行检查 {health.get('runCount', 0)} 次；最近检查：{last_check}；数据源：{source_text}。当前为只读监控（只读查询），不会执行交易或基础设施动作。"
        return {
            "text": text,
            "state": "acknowledged",
            "mode": "rules-fast",
            "readOnly": True,
            "actionTaken": False,
            "health": {"state": health.get("state"), "runCount": health.get("runCount", 0), "lastCheckAt": last_check, "sources": sources},
        }

    async def debug_chat_stream(self, message: str, context: dict[str, Any] | None = None):
        """Yield read-only diagnosis events for the admin SSE endpoint."""
        prompt = str(message or "").strip()
        if not prompt:
            raise ValueError("消息不能为空")
        if len(prompt) > 4000:
            raise ValueError("消息长度不能超过 4000 个字符")
        provider_context = self._debug_provider_context(prompt, context)
        if self._is_fast_health_prompt(prompt):
            result = self._health_debug_result(prompt, provider_context.get("health"))
            text = result["text"]
            for index in range(0, len(text), 72):
                yield {"type": "delta", "text": text[index:index + 72], "readOnly": True, "actionTaken": False}
            yield {"type": "done", **result, "type": "done"}
            return
        if self.diagnosis_provider and callable(getattr(self.diagnosis_provider, "stream", None)):
            provider_input = {
                "debug": True,
                "chat_message": prompt,
                "incident": {"service": provider_context.get("service", "ops-monitor-agent"), "severity": "P3", "summary": "管理端调试会话"},
                "event": {"event_type": "debug_chat", "message": prompt, "facts": {"health": provider_context.get("health")}},
                "repository": self.repository,
                "query": self.query,
            }
            async for event in self.diagnosis_provider.stream(provider_input):
                if event.get("type") == "done":
                    diagnosis = redact(dict(event.get("diagnosis") or {}))
                    diagnosis["action_taken"] = False
                    yield {"type": "done", "text": str(diagnosis.get("summary") or event.get("text") or "Agent 未返回诊断内容"), "modelName": diagnosis.get("model_name") or diagnosis.get("modelName"), "readOnly": True, "actionTaken": False, "diagnosis": diagnosis}
                elif event.get("type") == "error":
                    self.last_error = f"debug_chat: {safe_error(event.get('message'))}"
                    yield {"type": "error", "text": "Agent 已收到消息，但当前诊断模型不可用；规则监控仍会继续，未执行任何动作。", "readOnly": True, "actionTaken": False}
                else:
                    yield {"type": "delta", "text": str(redact(event.get("text") or "")), "readOnly": True, "actionTaken": False}
            return
        result = await self.debug_chat(prompt, context)
        yield {"type": "delta", "text": result.get("text", ""), "readOnly": True, "actionTaken": False}
        yield {"type": "done", **result, "type": "done"}

    async def tick(self, at: datetime | None = None) -> dict[str, Any]:
        result = self.scheduler.tick(at)
        for item in result["due"]:
            for check_id in item["schedule"].get("check_ids", item["schedule"].get("checkIds", [])):
                await self.run_check(check_id, {"session": item["session"], "scheduled_at": item["at"]})
        return result

    async def flush_outbox(self) -> list[dict[str, Any]]:
        return await self.notifier.flush(self.repository) if self.notifier else []

    async def heartbeat(self) -> Any:
        if not self.notifier:
            return {"skipped": True}
        return await self.notifier.heartbeat({"state": self.status, "checks": self.run_count,
                                              "cursor": self.repository.next_cursor(), "lastCheckAt": self.last_check_at})

    async def _run_loop(self) -> None:
        flush_at = heartbeat_at = 0.0
        loop = asyncio.get_running_loop()
        self.status = "RUNNING"
        while not self._stop.is_set():
            now = loop.time()
            try:
                await self.tick()
                if now >= flush_at:
                    await self.flush_outbox(); flush_at = now + 1
                if now >= heartbeat_at:
                    await self.heartbeat(); heartbeat_at = now + 15
            except Exception as exc:
                self.last_error = safe_error(exc); self.status = "ERROR"
            await asyncio.sleep(1)

    def start(self) -> None:
        if self._thread and self._thread.is_alive():
            return
        self._stop.clear()
        self._thread = threading.Thread(target=lambda: asyncio.run(self._run_loop()), name="ops-monitor-agent", daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=2)
        self._thread = None
        self.status = "STOPPED"

    def health(self) -> dict[str, Any]:
        sources = self.query.source_status() if self.query and hasattr(self.query, "source_status") else None
        return {"state": self.status, "lastError": self.last_error, "lastCheckAt": self.last_check_at,
                "runCount": self.run_count, "scheduler": self.scheduler.health(),
                "repository": self.repository.health(), "sources": sources}


def _parse_millis(value: str) -> int:
    try:
        return int(datetime.fromisoformat(value.replace("Z", "+00:00")).timestamp() * 1000)
    except (TypeError, ValueError):
        return 0


def create_default_agent(*, observe: Callable[..., Any] | None = None, checks: list[dict[str, Any]] | None = None, **options: Any) -> OpsMonitorAgent:
    if observe is None and options.get("query") is not None:
        configured_query = options["query"]
        if isinstance(configured_query, dict) and callable(configured_query.get("observe")):
            observe = configured_query["observe"]
        elif callable(getattr(configured_query, "observe", None)):
            observe = configured_query.observe
        else:
            observe = _query_observer(configured_query)
    runners = checks if checks is not None else create_default_check_runners(observe=observe)
    return OpsMonitorAgent(checks=runners, **options)


def _query_observer(query: Any) -> Callable[..., Awaitable[dict[str, Any]]]:
    """Build the default read-only observation bridge.

    Deployments can inject a richer observer when their monitor views expose
    additional fields.  The built-in bridge only calls the allowlisted query
    methods and maps the first row into the metric expected by a rule.
    """
    mysql_templates = {
        "replica.mysql_lag": "audit_lag", "gateway.heartbeat_timeout": "order_freshness",
        "gateway.boot_id_changed": "order_freshness", "gateway.seq_gap": "order_freshness",
        "trade.order_ack_latency": "order_freshness", "trade.unsettled_orders": "order_freshness",
        "account.heartbeat": "account_snapshot", "market.quote_stale": "strategy_snapshot",
        "model.signal_stale": "model_health", "bff.push_latency": "config_dispatch",
        "reconciliation.mismatch": "fill_reconciliation",
    }

    async def observe(check: dict[str, Any], context: dict[str, Any] | None = None) -> dict[str, Any]:
        import datetime as dt
        check_id = check.get("id") or check.get("check_id")
        metric = check.get("metric")
        now = dt.datetime.now(dt.timezone.utc)
        query_window = {"from": (now - dt.timedelta(minutes=2)).isoformat().replace("+00:00", "Z"),
                        "to": now.isoformat().replace("+00:00", "Z"), "limit": 100}
        try:
            source_name = "redis" if check_id == "replica.redis_lag" else "mysql"
            all_status = query.source_status() if hasattr(query, "source_status") else {}
            relevant_status = {source_name: all_status.get(source_name)} if source_name in all_status else all_status
            if check_id == "replica.redis_lag":
                value = await query.read_redis("GET", "monitor:redis_replica_lag_ms")
                metrics = {metric: float(value)}
            elif check_id in mysql_templates and hasattr(query, "query_mysql"):
                result = await query.query_mysql(mysql_templates[check_id], query_window)
                row = result.get("rows", [])[0] if result.get("rows") else {}
                metrics = {metric: row.get(metric) if isinstance(row, dict) else None}
                if isinstance(row, dict):
                    metrics.update(row)
            else:
                return {"available": False, "stale": True, "source_status": relevant_status}
            return {"available": True, "stale": False, "metrics": metrics,
                    "observed_at": now.isoformat(timespec="milliseconds").replace("+00:00", "Z"),
                    "source_status": relevant_status}
        except Exception:
            return {"available": False, "stale": True,
                    "source_status": relevant_status if "relevant_status" in locals() else {}}
    return observe

