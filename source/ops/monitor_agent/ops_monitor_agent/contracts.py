from __future__ import annotations
import hashlib, json, uuid
from datetime import datetime, timezone
from typing import Any

SEVERITIES = ("P1", "P2", "P3")
CHECK_STATES = ("RUNNING", "PASSED", "FAILED", "DEGRADED", "SKIPPED")

def iso_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")

def stable_json(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), default=str)

def sha(value: Any) -> str:
    raw = value if isinstance(value, str) else stable_json(value)
    return hashlib.sha256(raw.encode()).hexdigest()

def _severity(value: str | None) -> str:
    return value if value in SEVERITIES else "P2"

def event_fingerprint(*, fingerprint=None, check_id=None, source=None, service=None, entity_refs=None, facts=None) -> str:
    return fingerprint or sha({"checkId": check_id, "source": source, "service": service, "entityRefs": entity_refs or {}, "facts": facts or {}})[:32]

def create_event(data: dict[str, Any], occurred_at: str | None = None) -> dict[str, Any]:
    check_id = data.get("check_id") or data.get("checkId")
    if not check_id: raise TypeError("check_id is required")
    source = data.get("source") or "ops-monitor-agent"
    service = data.get("service") or source
    when = data.get("occurred_at") or data.get("occurredAt") or occurred_at or iso_now()
    return {"event_id": data.get("event_id") or data.get("eventId") or f"evt-{uuid.uuid4()}", "check_id": check_id, "occurred_at": when, "source": source, "service": service, "severity": _severity(data.get("severity")), "fingerprint": event_fingerprint(fingerprint=data.get("fingerprint"), check_id=check_id, source=source, service=service, entity_refs=data.get("entity_refs") or data.get("entityRefs"), facts=data.get("facts")), "trace_id": data.get("trace_id") or data.get("traceId"), "entity_refs": data.get("entity_refs") or data.get("entityRefs") or {}, "facts": data.get("facts") or {}, "evidence_refs": data.get("evidence_refs") or data.get("evidenceRefs") or [], "rule_version": data.get("rule_version") or data.get("ruleVersion") or "checks-v1", "event_type": data.get("event_type") or data.get("eventType") or "rule_violation", "message": data.get("message"), "version": int(data.get("version", 1))}

def create_check_run(data: dict[str, Any]) -> dict[str, Any]:
    check_id = data.get("check_id") or data.get("checkId")
    if not check_id: raise TypeError("check_id is required")
    started = data.get("started_at") or data.get("startedAt") or iso_now()
    finished = data.get("finished_at") or data.get("finishedAt") or started
    state = data.get("state") if data.get("state") in CHECK_STATES else ("FAILED" if data.get("error") else "PASSED")
    return {"check_run_id": data.get("check_run_id") or data.get("checkRunId") or f"run-{uuid.uuid4()}", "check_id": check_id, "state": state, "result": data.get("result"), "started_at": started, "finished_at": finished, "duration_ms": int(data.get("duration_ms", data.get("durationMs", 0)) or 0), "error": data.get("error"), "data_sources": data.get("data_sources") or data.get("dataSources") or {}, "version": int(data.get("version", 1))}

def incident_from_event(event: dict[str, Any]) -> dict[str, Any]:
    when = event.get("occurred_at") or iso_now(); event_id = event["event_id"]
    return {"incident_id": event.get("incident_id") or f"inc-{uuid.uuid4()}", "status": "DETECTED", "severity": _severity(event.get("severity")), "service": event.get("service"), "summary": event.get("message") or f"{event.get('service')} 检查异常 ({event.get('check_id')})", "description": event.get("message"), "first_seen_at": when, "last_seen_at": when, "occurred_at": when, "event_ids": [event_id], "events": [event_id], "affected_services": [event["service"]] if event.get("service") else [], "assignee": None, "resolution_note": None, "version": 1}

def create_diagnosis(data: dict[str, Any]) -> dict[str, Any]:
    incident_id = data.get("incident_id") or data.get("incidentId")
    if not incident_id: raise TypeError("incident_id is required")
    return {"diagnosis_id": data.get("diagnosis_id") or data.get("diagnosisId") or f"diag-{uuid.uuid4()}", "incident_id": incident_id, "summary": data.get("summary") or "insufficient_evidence", "impact": data.get("impact") or [], "hypotheses": data.get("hypotheses") or [], "recommended_checks": data.get("recommended_checks") or data.get("recommendedChecks") or [], "action_taken": False, "model_name": data.get("model_name") or data.get("modelName") or "rules-only", "model_version": data.get("model_version") or data.get("modelVersion") or "v1", "evidence_refs": data.get("evidence_refs") or data.get("evidenceRefs") or [], "created_at": data.get("created_at") or data.get("createdAt") or iso_now(), "version": int(data.get("version", 1))}

def terminal(status: str | None) -> bool: return status in {"RESOLVED", "SUPPRESSED"}
