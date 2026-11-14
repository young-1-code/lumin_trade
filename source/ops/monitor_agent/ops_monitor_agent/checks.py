from __future__ import annotations

from typing import Any

from .contracts import create_check_run, create_event, iso_now

MARKET_PHASES = ("CLOSED", "PRE_OPEN", "CONTINUOUS_AM", "LUNCH_BREAK", "CONTINUOUS_PM", "PRE_CLOSE", "POST_CLOSE", "HOLIDAY")

_DEFINITIONS = (
    {"check_id": "gateway.heartbeat_timeout", "metric": "heartbeat_silent_seconds", "operator": "gt", "threshold": 3, "severity": "P1", "schedule": "15s", "market_phases": ["PRE_OPEN", "CONTINUOUS_AM", "CONTINUOUS_PM", "PRE_CLOSE"], "service": "trade_gateway"},
    {"check_id": "gateway.boot_id_changed", "metric": "boot_id_changed", "operator": "truthy", "threshold": True, "severity": "P1", "schedule": "30s", "market_phases": ["PRE_OPEN", "CONTINUOUS_AM", "CONTINUOUS_PM", "PRE_CLOSE"], "service": "trade_gateway"},
    {"check_id": "gateway.seq_gap", "metric": "seq_gap_count", "operator": "gt", "threshold": 0, "severity": "P1", "schedule": "15s", "market_phases": ["CONTINUOUS_AM", "CONTINUOUS_PM"], "service": "trade_gateway"},
    {"check_id": "replica.redis_lag", "metric": "redis_replica_lag_ms", "operator": "gt", "threshold": 1000, "severity": "P2", "schedule": "30s", "market_phases": list(MARKET_PHASES), "service": "redis"},
    {"check_id": "replica.mysql_lag", "metric": "mysql_replica_lag_ms", "operator": "gt", "threshold": 2000, "severity": "P2", "schedule": "30s", "market_phases": list(MARKET_PHASES), "service": "mysql"},
    {"check_id": "trade.order_ack_latency", "metric": "ack_latency_p99_ms", "operator": "gt", "threshold": 500, "severity": "P1", "schedule": "15s", "market_phases": ["CONTINUOUS_AM", "CONTINUOUS_PM"], "service": "trade_gateway"},
    {"check_id": "trade.unsettled_orders", "metric": "unsettled_orders", "operator": "gte", "threshold": 100, "severity": "P2", "schedule": "30s", "market_phases": ["CONTINUOUS_AM", "CONTINUOUS_PM", "PRE_CLOSE"], "service": "trade_gateway"},
    {"check_id": "account.heartbeat", "metric": "account_heartbeat_ms", "operator": "gt", "threshold": 2000, "severity": "P1", "schedule": "15s", "market_phases": ["PRE_OPEN", "CONTINUOUS_AM", "CONTINUOUS_PM", "PRE_CLOSE"], "service": "broker"},
    {"check_id": "market.quote_stale", "metric": "quote_silence_seconds", "operator": "gt", "threshold": 5, "severity": "P1", "schedule": "15s", "market_phases": ["CONTINUOUS_AM", "CONTINUOUS_PM"], "service": "market_data"},
    {"check_id": "model.signal_stale", "metric": "signal_age_seconds", "operator": "gt", "threshold": 60, "severity": "P2", "schedule": "30s", "market_phases": ["CONTINUOUS_AM", "CONTINUOUS_PM"], "service": "ai_signal"},
    {"check_id": "bff.push_latency", "metric": "push_p99_ms", "operator": "gt", "threshold": 300, "severity": "P2", "schedule": "30s", "market_phases": ["PRE_OPEN", "CONTINUOUS_AM", "CONTINUOUS_PM", "PRE_CLOSE"], "service": "admin-backend"},
    {"check_id": "reconciliation.mismatch", "metric": "reconciliation_mismatch", "operator": "gt", "threshold": 0, "severity": "P1", "schedule": "1m", "market_phases": ["POST_CLOSE", "CLOSED"], "service": "reconciliation"},
)


def _metric(observation: dict[str, Any], name: str) -> Any:
    metrics = observation.get("metrics")
    return metrics.get(name) if isinstance(metrics, dict) and name in metrics else observation.get(name)


def _violated(operator: str, value: Any, threshold: Any) -> bool:
    if operator == "truthy":
        return bool(value) is True
    try:
        if operator == "gte":
            return float(value) >= float(threshold)
        if operator == "lt":
            return float(value) < float(threshold)
        return float(value) > float(threshold)
    except (TypeError, ValueError):
        return False


def evaluate_check(definition: dict[str, Any], observation: dict[str, Any] | None = None, *, occurred_at: str | None = None) -> dict[str, Any]:
    observation = observation or {}
    observed_at = observation.get("observed_at") or observation.get("observedAt") or occurred_at or iso_now()
    source_status = observation.get("source_status") or observation.get("sourceStatus") or {}
    unavailable = observation.get("available") is False or observation.get("stale") is True or any(
        source.get("available") is False or source.get("stale") is True
        for source in source_status.values() if isinstance(source, dict)
    )
    if unavailable:
        event = create_event({
            "check_id": definition["check_id"], "occurred_at": observed_at,
            "source": "ops-monitor-agent", "service": definition.get("service"), "severity": "P2",
            "event_type": "monitoring_degraded", "message": f"{definition['check_id']} 数据源不可用或已陈旧",
            "facts": {"sourceStatus": source_status, "stale": True},
            "entity_refs": observation.get("entity_refs") or observation.get("entityRefs") or {},
            "rule_version": definition.get("rule_version", "checks-v1"),
        })
        return {"violated": False, "degraded": True, "value": None, "event": event}
    value = _metric(observation, definition["metric"])
    if value is None or (isinstance(value, (int, float)) and value != value):
        return {"violated": False, "degraded": True, "value": None, "event": None}
    if not _violated(definition["operator"], value, definition["threshold"]):
        return {"violated": False, "degraded": False, "value": value, "event": None}
    event = create_event({
        "check_id": definition["check_id"], "occurred_at": observed_at,
        "source": "ops-monitor-agent", "service": definition.get("service"), "severity": definition.get("severity"),
        "event_type": "rule_violation", "message": f"{definition['metric']} {definition['operator']} {definition['threshold']}",
        "facts": {"metric": definition["metric"], "operator": definition["operator"], "observed": value, "threshold": definition["threshold"]},
        "entity_refs": observation.get("entity_refs") or observation.get("entityRefs") or {},
        "evidence_refs": observation.get("evidence_refs") or observation.get("evidenceRefs") or [],
        "rule_version": definition.get("rule_version", "checks-v1"),
    })
    return {"violated": True, "degraded": False, "value": value, "event": event}


def run_check(definition: dict[str, Any], observation: dict[str, Any] | None = None) -> dict[str, Any]:
    observation = observation or {}
    result = evaluate_check(definition, observation)
    state = "DEGRADED" if result["degraded"] else "FAILED" if result["violated"] else "PASSED"
    run = create_check_run({
        "check_id": definition["check_id"], "state": state,
        "result": {"metric": definition["metric"], "observed": result["value"], "threshold": definition["threshold"], "violated": result["violated"]},
        "started_at": observation.get("started_at") or observation.get("startedAt"),
        "finished_at": observation.get("finished_at") or observation.get("finishedAt"),
        "error": "data_source_unavailable" if result["degraded"] else None,
        "data_sources": observation.get("source_status") or observation.get("sourceStatus") or {},
    })
    return {"check_run": run, "event": result["event"], "result": result}


def create_default_checks() -> list[dict[str, Any]]:
    return [{**definition, "id": definition["check_id"], "timeout_ms": 2000, "cooldown_seconds": 60,
             "dedup_window_seconds": 120, "enabled": True, "rule_version": "checks-v1"} for definition in _DEFINITIONS]


def create_default_check_runners(observe: Any = None) -> list[dict[str, Any]]:
    observe = observe or (lambda *_args, **_kwargs: {"available": False, "stale": True, "source_status": {"observation": {"available": False, "stale": True}}})
    runners: list[dict[str, Any]] = []
    for definition in create_default_checks():
        item = dict(definition)
        async def run(context: dict[str, Any] | None = None, *, _definition=item) -> dict[str, Any]:
            import inspect
            observation = observe(_definition, context or {})
            if inspect.isawaitable(observation):
                observation = await observation
            output = run_check(_definition, observation)
            return {"state": output["check_run"]["state"], "result": output["check_run"]["result"],
                    "data_sources": output["check_run"]["data_sources"], "findings": [output["event"]] if output["event"] else []}
        item["run"] = run
        runners.append(item)
    return runners


DEFAULT_CHECKS = tuple(create_default_checks())

